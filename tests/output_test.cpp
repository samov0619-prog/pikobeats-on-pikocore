#include "PikoAudioOutput.h"
#include "PikoPcm.h"
#include "fake_sdk.h"

#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <thread>

namespace {
uint render_calls = 0;
uint stopped_calls = 0;
uint started_calls = 0;
bool late_render = false;
bool late_irq = false, pause_in_render = false;
uint64_t last_input_q32 = 0, last_period_q32 = 0;
uint32_t last_epoch = 0;
std::atomic<bool> pause_waiting{false};
std::thread pauser;

void check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

void render(int16_t* frames, size_t count, const PikoAudioBlock& block) {
  check(!fake_lock.held, "renderer must run outside output lock / IRQ mask");
  check(count == PIKO_AUDIO_BLOCK_FRAMES, "block frame count");
  check(started_calls > 0, "initial controls are snapshotted before the first render");
  check(block.latency_frames == 64, "fixed latency comes only from the two DMA blocks");
  if (block.epoch == last_epoch)
    check(block.input_time_q32 == last_input_q32 + last_period_q32 * count,
          "input timeline is continuous across buffer boundaries");
  last_epoch = block.epoch;
  last_input_q32 = block.input_time_q32;
  last_period_q32 = block.us_per_frame_q32;
  ++render_calls;
  for (size_t i = 0; i < count; ++i)
    frames[i] = i < block.silent_prefix_frames ? 0 : i == 0 ? -32768 : i == 1 ? 32767 : 0;
  fake_us += 25;
  if (late_render) {
    late_render = false;
    for (uint i = 0; i < 2; ++i)
      if (fake_dma.ch[i].busy) {
        fake_complete(i);
        if (late_irq) fake_irq();
        break;
      }
  }
  if (pause_in_render) {
    pause_in_render = false;
    pause_waiting = false;
    fake_wait_hook = [] { pause_waiting.store(true, std::memory_order_release); };
    pauser = std::thread([] { piko_audio_output_pause(PIKO_AUDIO_PAUSE_BANK, true); });
    while (!pause_waiting.load(std::memory_order_acquire)) std::this_thread::yield();
    check(!fake_dma.ch[0].busy && !fake_dma.ch[1].busy,
          "pause stops DMA before waiting for render retirement");
  }
}

void check_stopped() {
  check(!fake_dma.ch[0].busy && !fake_dma.ch[1].busy, "both DMA channels stop");
  check(fake_dma.ints0.bits == 0, "abort completion acknowledged");
  check(fake_pwm.slice[2].cc == 1508 && fake_pwm.slice[2].enabled,
        "stop leaves the carrier running at midpoint");
  check(!fake_pwm.slice[3].enabled && !fake_pwm.slice[4].enabled && fake_pwm.slice[7].enabled,
        "stop disables only the audio pacers");
}
void start() {
  const uint before = render_calls;
  check(!piko_audio_output_service(), "start configures DMA, not bank reads");
  check(piko_audio_output_service() && render_calls == before + 1,
        "foreground prepares pre-stream silence before the first chain");
}
}

int main() {
  pwm_set_enabled(7, true);
  piko_audio_output_init(20, 22050, render, [] {
    check(!fake_dma.ch[0].busy && !fake_dma.ch[1].busy, "stop hook runs after DMA retirement");
    ++stopped_calls;
  }, [] {
    check(piko_audio_output_running_epoch() == 0,
          "control snapshot precedes capture of new-stream timestamped commands");
    ++started_calls;
  });
  check(fake_pwm.slice[2].wrap == 3015 && fake_pwm.slice[2].enabled, "44.098 kHz PWM at 133 MHz");
  check(render_calls == 0, "init does not read bank");
  piko_audio_output_service();
  check(fake_pwm.en == 0x9c, "both pacers, audio and pre-existing LED remain enabled");
  check(fake_dma.ch[0].dreq != fake_dma.ch[1].dreq, "each channel has a dedicated DREQ");
  check(render_calls == 0 && fake_dma.ch[0].busy && !fake_dma.ch[1].busy, "prime silence without speculative render");
  for (const auto& ch : fake_dma.ch) {
    check(ch.ring_bits == 7 && reinterpret_cast<uintptr_t>(ch.read_addr) % 128 == 0, "bounded aligned DMA read ring");
    check(ch.data_size == DMA_SIZE_32 && ch.read_increment && !ch.write_increment, "DMA transfer config");
    check(ch.read_addr[0] == 1508 && ch.read_addr[1] == 1508, "startup silence");
    check(ch.dreq == 27 || ch.dreq == 28, "DMA is paced by PWM 3 and 4");
    const auto& pacer = fake_pwm.slice[ch.dreq - 24];
    check(pacer.wrap == 6031 && pacer.wrap - pacer.ctr + 128 ==
          fake_pwm.slice[2].wrap - fake_pwm.slice[2].ctr, "data arrives before every second latch");
  }
  check(piko_audio_output_service() && render_calls == 1, "prime second block in foreground");
  for (uint i = 0; i < 10; ++i) {
    fake_us += 1451;
    fake_complete(i % 2);
    fake_irq();
    check(render_calls == i + 1, "DMA IRQ never runs the renderer");
    fake_us += 10;
    check(piko_audio_output_service(), "foreground commits completed buffer");
    const auto* pcm = fake_dma.ch[i % 2].read_addr;
    check(pcm[0] == 0 && pcm[1] == 3015 && pcm[2] == 1508, "PCM to PWM endpoints and silence");
    check(!fake_dma.ch[i % 2].busy && fake_dma.ch[(i + 1) % 2].busy,
          "refill only arms completed channel; it must not trigger alongside partner");
  }
  auto stats = piko_audio_output_stats();
  check(stats.blocks == 11 && stats.underruns == 0 && render_calls == 11, "alternating buffers are refilled");
  check(stats.max_render_us == 25 && stats.block_us == 1451 && stats.min_remaining_us > 0, "render timing stats");
  check(stats.max_service_delay_us == 10, "foreground service latency is measured separately");
  // Over the clock-probe interval the schedule must track two carrier
  // periods per sample, with no free-running DMA timer correction.
  constexpr uint64_t blocks = 262188 - 7704;
  const double measured_us = blocks * 32 * 2 * (fake_pwm.slice[2].wrap + 1) / 133.0;
  const double scheduled_us = (last_period_q32 * 32 * blocks) / 4294967296.0;
  check(scheduled_us > measured_us - 2 && scheduled_us < measured_us + 2,
        "the sample timeline follows the PWM clock over 369 seconds");
  check(stats.sample_rate_millihz == 22049071, "report the effective frame rate");
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_BANK, true);
  check(piko_audio_output_stats().pauses == 1, "running DMA pause is counted");
  check_stopped();
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, true);
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, false);
  check(piko_audio_output_stats().pauses == 1, "nested pause does not double-count a stop");
  piko_audio_output_service();
  check(piko_audio_output_paused() && render_calls == 11, "nested flash pause cannot resume active bank operation");
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_BANK, false);
  start();
  check(!piko_audio_output_paused() && render_calls == 12, "resume primes fresh silence without stale events");
  // Two completions before one IRQ must not touch the active recycled buffer.
  fake_complete(0);
  fake_complete(1);
  fake_irq();
  check_stopped();
  check(render_calls == 12 && piko_audio_output_stats().underruns == 1, "late IRQ mutes without refilling live RAM");
  start();
  fake_us += 1452;
  fake_complete(0);
  fake_irq();
  late_render = true;
  check(!piko_audio_output_service(), "missed deadline never commits data or side effects");
  check_stopped();
  check(piko_audio_output_stats().underruns == 2, "missed render deadline mutes and records underrun");
  start();
  fake_us += 1452;
  fake_complete(0);
  fake_irq();
  check(piko_audio_output_service(), "recovered service commits");
  check(piko_audio_output_stats().blocks == 15, "recovery returns to normal chain");
  fake_us += 1452;
  fake_complete(1);
  fake_irq();
  late_render = late_irq = true;
  check(!piko_audio_output_service(), "IRQ can preempt renderer and invalidate its job");
  check(piko_audio_output_stats().underruns == 3, "preempting deadline counts only once");
  start();
  fake_us += 1452;
  fake_complete(0);
  fake_irq();
  pause_in_render = true;
  check(!piko_audio_output_service(), "cross-core pause invalidates in-flight render");
  pauser.join();
  fake_wait_hook = nullptr;
  check_stopped();
  check(piko_audio_output_paused(), "pause returns after render has retired");
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_BANK, false);
  piko_audio_output_service();
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, true);
  check(piko_audio_output_stats().pauses == 3, "independent running pauses are counted");
  check_stopped();
  check(stopped_calls == 6, "pause and underrun invalidate synchronized external outputs");
  check(started_calls == 6, "each start/resume takes exactly one initial control snapshot");
  std::puts("PASS: production output driver with fake DMA: buffers, pauses, deadlines and recovery");
}
