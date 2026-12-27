#include "PikoAudioOutput.h"

#if PIKO_CLEAN_AUDIO

#include "PikoPcm.h"
#include "PikoTiming.h"
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"

namespace {
#if PIKO_FIR_2X
constexpr uint kWritesPerFrame = 2;
piko_pcm::Fir2x fir;
uint32_t fir_epoch = 0;
#else
constexpr uint kWritesPerFrame = 1;
#endif
constexpr size_t kBlockWords = PIKO_AUDIO_BLOCK_FRAMES * kWritesPerFrame;
constexpr size_t kBufferBytes = kBlockWords * sizeof(uint32_t);
constexpr uint kRingBits = kWritesPerFrame == 2 ? 8 : 7;
static_assert(kBufferBytes == (1u << kRingBits), "DMA ring must match the PWM block");
alignas(kBufferBytes) uint32_t buffers[2][kBlockWords];
int channels[2];
// GPIO20 uses slice 2, the LEDs use 6,7,0,1. Slices 3 and 4 drive no
// pins: give each chained DMA channel its own synchronous wrap DREQ.
constexpr uint kPacer[2] = {3, 4};
constexpr uint32_t kPacerMask = (1u << kPacer[0]) | (1u << kPacer[1]);
constexpr uint32_t kWriteLeadTicks = 128;
uint32_t channel_mask;
uint slice, pin, shift;
uint16_t wrap, midpoint;
spin_lock_t* output_lock = nullptr;
PikoAudioRender renderer;
PikoAudioStopped on_stopped;
PikoAudioStarted on_started;
PikoAudioOutputStats stats{};
uint32_t pause_mask = 0, stream_epoch = 0, running_epoch = 0;
bool initialized = false, rendering = false;
int pending_buffer = -1;
uint32_t pending_since_us = 0;
PikoAudioBlock next_block{};
uint64_t frame_period_q32;

void silence() { pwm_set_gpio_level(pin, midpoint); }

void stop_locked() {
  __atomic_store_n(&running_epoch, 0, __ATOMIC_RELEASE);
  pending_buffer = -1;
  hw_clear_bits(&pwm_hw->en, kPacerMask);
  dma_set_irq0_channel_mask_enabled(channel_mask, false);
  for (int channel : channels)
    hw_clear_bits(&dma_hw->ch[channel].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
  // SDK abort waits for BUSY to clear, including RP2040-E13 in-flight writes.
  for (int channel : channels) dma_channel_abort(channel);
  dma_hw->ints0 = channel_mask;
  silence();
  if (on_stopped) on_stopped();
}

void underrun_locked() {
  ++stats.underruns;
  stats.min_remaining_us = 0;
  stop_locked();
}

void dma_irq() {
  const uint32_t started = time_us_32();
  const uint32_t ints = spin_lock_blocking(output_lock);
  const uint32_t pending = dma_hw->ints0 & channel_mask;
  if (running_epoch != 0 && pending != 0) {
    const uint index = pending & (1u << channels[0]) ? 0 : 1;
    const int completed = channels[index];
    const int partner = channels[index ^ 1u];
    if (pending_buffer >= 0 ||
        !piko_timing::refill_safe(dma_channel_is_busy(completed),
                                 dma_channel_is_busy(partner), pending == channel_mask)) {
      underrun_locked();
    } else {
      hw_clear_bits(&dma_hw->ch[completed].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
      if (dma_channel_is_busy(completed)) underrun_locked();
      else {
        dma_hw->ints0 = 1u << completed;
        pending_buffer = index;
        pending_since_us = started;
      }
    }
  } else {
    dma_hw->ints0 = pending;
  }
  const uint32_t elapsed = time_us_32() - started;
  if (elapsed > stats.max_irq_us) stats.max_irq_us = elapsed;
  spin_unlock(output_lock, ints);
}

void start_locked() {
  // Only block 0 is irrevocable silence. Prepare block 1 in the foreground
  // after its input window closes, including a silent pre-stream prefix.
  // This also preserves latency for the very first edge after start/resume.
  for (uint index = 0; index < 2; ++index) {
    for (auto& frame : buffers[index]) frame = static_cast<uint32_t>(midpoint) << shift;
    dma_channel_config config = dma_channel_get_default_config(channels[index]);
    channel_config_set_transfer_data_size(&config, DMA_SIZE_32);
    channel_config_set_read_increment(&config, true);
    channel_config_set_write_increment(&config, false);
    channel_config_set_dreq(&config, pwm_get_dreq(kPacer[index]));
    channel_config_set_chain_to(&config, channels[index ^ 1u]);
    channel_config_set_ring(&config, false, kRingBits);
    dma_channel_configure(channels[index], &config, &pwm_hw->slice[slice].cc,
                          buffers[index], kBlockWords, false);
  }
  dma_hw->ints0 = channel_mask;
  hw_clear_bits(&dma_hw->ch[channels[1]].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
  pending_buffer = 1;
  if (++stream_epoch == 0) ++stream_epoch;
  dma_set_irq0_channel_mask_enabled(channel_mask, true);
  if (on_started) on_started();
  dma_channel_start(channels[0]);
  // CC is double-buffered. Request each write 128 clk_sys ticks before
  // the carrier latches it. Rephase on every start, retaining the LED mask.
  for (uint pacer : kPacer) pwm_set_counter(pacer, 2u * (wrap + 1u) / kWritesPerFrame - kWriteLeadTicks);
  pwm_set_enabled(slice, false);
  pwm_set_counter(slice, wrap + 1u - 2 * kWriteLeadTicks);
  pending_since_us = time_us_32();
  hw_set_bits(&pwm_hw->en, kPacerMask | (1u << slice));
  next_block = {stream_epoch, (static_cast<uint64_t>(pending_since_us) << 32) -
                    frame_period_q32 * PIKO_AUDIO_RENDER_GUARD_FRAMES,
                frame_period_q32,
                PIKO_AUDIO_LATENCY_FRAMES, PIKO_AUDIO_RENDER_GUARD_FRAMES};
  __atomic_store_n(&running_epoch, stream_epoch, __ATOMIC_RELEASE);
}
}  // namespace

void piko_audio_output_init(uint audio_pin, uint32_t sample_rate, PikoAudioRender render,
                            PikoAudioStopped stopped, PikoAudioStarted started) {
  pin = audio_pin;
  slice = pwm_gpio_to_slice_num(pin);
  shift = pwm_gpio_to_channel(pin) * 16;
  renderer = render;
  on_stopped = stopped;
  on_started = started;
  const uint32_t rate_clock_hz = clock_get_hz(clk_sys);
  hard_assert(sample_rate != 0 && sample_rate < rate_clock_hz / 2);
  hard_assert(!(kPacerMask & ((1u << slice) | pwm_hw->en)));
  const uint32_t period = (rate_clock_hz + sample_rate) / (2 * sample_rate);
  hard_assert(period > 2 * kWriteLeadTicks && period <= 32768);
  const uint32_t ticks = 2 * period;
  frame_period_q32 = piko_timing::divide_q32(1000000ull * ticks, rate_clock_hz);
  wrap = period - 1;
  midpoint = piko_pcm::to_pwm(0, wrap);
  stats.pwm_hz = rate_clock_hz / period;
  stats.sample_rate_millihz = 1000ull * rate_clock_hz / ticks;
  stats.block_us = PIKO_AUDIO_BLOCK_FRAMES * 1000000ull * ticks / rate_clock_hz;
  stats.min_remaining_us = stats.block_us;
  stats.latency_frames = PIKO_AUDIO_LATENCY_FRAMES;
  gpio_set_function(pin, GPIO_FUNC_PWM);
  pwm_config config = pwm_get_default_config();
  pwm_config_set_wrap(&config, wrap);
  pwm_init(slice, &config, false);
  silence();
  pwm_set_enabled(slice, true);
  pwm_config_set_wrap(&config, ticks / kWritesPerFrame - 1);
  for (uint pacer : kPacer) pwm_init(pacer, &config, false);
  output_lock = spin_lock_instance(spin_lock_claim_unused(true));
  channels[0] = dma_claim_unused_channel(true);
  channels[1] = dma_claim_unused_channel(true);
  channel_mask = (1u << channels[0]) | (1u << channels[1]);
  irq_set_exclusive_handler(DMA_IRQ_0, dma_irq);
  irq_set_priority(DMA_IRQ_0, 0x40);
  irq_set_enabled(DMA_IRQ_0, true);
  __atomic_store_n(&initialized, true, __ATOMIC_RELEASE);
}

bool piko_audio_output_service() {
  if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE)) return false;
  uint32_t ints = spin_lock_blocking(output_lock);
  if (pause_mask != 0) {
    spin_unlock(output_lock, ints);
    return false;
  }
  if (running_epoch == 0) {
    start_locked();
    spin_unlock(output_lock, ints);
    return false;
  }
  if (pending_buffer < 0) {
    spin_unlock(output_lock, ints);
    return false;
  }
  const uint32_t last_input_us =
      ((next_block.input_time_q32 + frame_period_q32 * (PIKO_AUDIO_BLOCK_FRAMES - 1)) >> 32) + 1;
  if (static_cast<int32_t>(time_us_32() - last_input_us) < 0) {
    spin_unlock(output_lock, ints);
    return false;  // wait until every integer-microsecond capture bin has closed
  }
  const uint index = pending_buffer;
  const PikoAudioBlock block = next_block;
  // Deliberate waiting for future input is not a service scheduling failure.
  const uint32_t ready_us = static_cast<int32_t>(last_input_us - pending_since_us) > 0
      ? last_input_us : pending_since_us;
  const uint32_t delay = time_us_32() - ready_us;
  if (delay > stats.max_service_delay_us) stats.max_service_delay_us = delay;
  __atomic_store_n(&rendering, true, __ATOMIC_RELEASE);
  spin_unlock(output_lock, ints);

  int16_t pcm[PIKO_AUDIO_BLOCK_FRAMES];
  const uint32_t started = time_us_32();
  renderer(pcm, PIKO_AUDIO_BLOCK_FRAMES, block);
#if PIKO_FIR_2X
  // Only the foreground renderer owns history. A discarded block is
  // always followed by a new epoch, never by a continuation of its tail.
  if (fir_epoch != block.epoch) {
    fir = {};
    fir_epoch = block.epoch;
  }
  for (size_t i = 0; i < PIKO_AUDIO_BLOCK_FRAMES; ++i) {
    const auto pair = fir.push(pcm[i]);
    buffers[index][2 * i] = static_cast<uint32_t>(piko_pcm::to_pwm(pair.even, wrap)) << shift;
    buffers[index][2 * i + 1] = static_cast<uint32_t>(piko_pcm::to_pwm(pair.odd, wrap)) << shift;
  }
#else
  for (size_t i = 0; i < PIKO_AUDIO_BLOCK_FRAMES; ++i)
    buffers[index][i] = static_cast<uint32_t>(piko_pcm::to_pwm(pcm[i], wrap)) << shift;
#endif
  const uint32_t elapsed = time_us_32() - started;

  bool committed = false;
  ints = spin_lock_blocking(output_lock);
  if (elapsed > stats.max_render_us) stats.max_render_us = elapsed;
  if (running_epoch == block.epoch && pause_mask == 0) {
    const int completed = channels[index];
    const int partner = channels[index ^ 1u];
    if (!dma_channel_is_busy(partner) || (dma_hw->ints0 & channel_mask) != 0) {
      underrun_locked();
    } else {
      const uint32_t remaining = dma_hw->ch[partner].transfer_count;
      const uint32_t remaining_us = (frame_period_q32 * remaining / kWritesPerFrame) >> 32;
      if (remaining_us < stats.min_remaining_us) stats.min_remaining_us = remaining_us;
      __dmb();
      dma_channel_set_trans_count(completed, kBlockWords, false);
      // CTRL_TRIG would start now; AL1_CTRL only arms the next chain.
      hw_set_bits(&dma_hw->ch[completed].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
      pending_buffer = -1;
      next_block.input_time_q32 += block.us_per_frame_q32 * PIKO_AUDIO_BLOCK_FRAMES;
      next_block.silent_prefix_frames = 0;
      ++stats.blocks;
      committed = true;
    }
  }
  __atomic_store_n(&rendering, false, __ATOMIC_RELEASE);
  spin_unlock(output_lock, ints);
  return committed;
}

void piko_audio_output_pause(PikoAudioPause reason, bool paused) {
  if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE)) return;
  const uint32_t ints = spin_lock_blocking(output_lock);
  uint32_t next_mask = pause_mask;
  if (paused) next_mask |= reason;
  else next_mask &= ~static_cast<uint32_t>(reason);
  __atomic_store_n(&pause_mask, next_mask, __ATOMIC_RELEASE);
  if (paused && running_epoch != 0) {
    ++stats.pauses;
    stop_locked();
  }
  spin_unlock(output_lock, ints);
  // Never wait while holding output_lock: the renderer needs it to retire.
  if (paused) while (__atomic_load_n(&rendering, __ATOMIC_ACQUIRE)) tight_loop_contents();
}

bool piko_audio_output_paused() {
  return __atomic_load_n(&pause_mask, __ATOMIC_ACQUIRE) != 0;
}
uint32_t piko_audio_output_running_epoch() {
  return __atomic_load_n(&running_epoch, __ATOMIC_ACQUIRE);
}
PikoAudioOutputStats piko_audio_output_stats() {
  if (!__atomic_load_n(&initialized, __ATOMIC_ACQUIRE)) return {};
  const uint32_t ints = spin_lock_blocking(output_lock);
  const auto copy = stats;
  spin_unlock(output_lock, ints);
  return copy;
}
#endif
