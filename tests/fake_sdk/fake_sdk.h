#pragma once

// Host model of the SDK calls used by PikoAudioOutput.cpp. This exercises the
// production driver's control flow, not RP2040 bus timing, PWM latching or USB.
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <array>

using uint = unsigned;
constexpr uint clk_sys = 0;
constexpr uint GPIO_FUNC_PWM = 1;
constexpr uint GPIO_OUT = 1;
constexpr uint DMA_SIZE_32 = 2;
constexpr uint DMA_IRQ_0 = 0;
constexpr uint32_t DMA_CH0_CTRL_TRIG_EN_BITS = 1;

struct FakeIrq {
  uint32_t bits = 0;
  operator uint32_t() const { return bits; }
  void operator=(uint32_t ack) { bits &= ~ack; }
};
struct FakeChannel {
  uint32_t ctrl_trig = 0;
  uint32_t al1_ctrl = 0;
  uint32_t transfer_count = 0;
  uint32_t reload = 0;
  uint32_t* read_addr = nullptr;
  volatile void* write_addr = nullptr;
  uint partner = 0;
  uint ring_bits = 0;
  uint dreq = 0;
  bool busy = false;
  bool irq_enabled = false;
  bool read_increment = false;
  bool write_increment = true;
  uint data_size = 0;
};
struct FakeDma {
  FakeChannel ch[2];
  FakeIrq ints0;
};
struct FakePwm {
  struct Slice { uint32_t cc = 0; uint16_t wrap = 0; bool enabled = false; uint16_t ctr = 0; } slice[8];
  uint32_t en = 0;
};
inline FakeDma fake_dma;
inline FakePwm fake_pwm;
inline auto* dma_hw = &fake_dma;
inline auto* pwm_hw = &fake_pwm;
inline uint32_t fake_us = 0;
inline void (*fake_irq)() = nullptr;
inline uint fake_channels_claimed = 0;

struct spin_lock_t { bool held = false; std::mutex mutex; };
inline spin_lock_t fake_lock;
inline uint spin_lock_claim_unused(bool) { return 0; }
inline spin_lock_t* spin_lock_instance(uint) { return &fake_lock; }
inline uint32_t spin_lock_blocking(spin_lock_t* lock) {
  lock->mutex.lock();
  assert(!lock->held);
  lock->held = true;
  return 0;
}
inline void spin_unlock(spin_lock_t* lock, uint32_t) {
  assert(lock->held);
  lock->held = false;
  lock->mutex.unlock();
}
inline void (*fake_wait_hook)() = nullptr;
inline void tight_loop_contents() { if (fake_wait_hook) fake_wait_hook(); }
inline thread_local bool fake_masked = false;
inline uint32_t save_and_disable_interrupts() {
  const bool old = fake_masked;
  fake_masked = true;
  return old;
}
inline void restore_interrupts(uint32_t old) { fake_masked = old; }
inline uint32_t time_us_32() { return fake_us; }
inline uint32_t clock_get_hz(uint) { return 133000000; }
inline void hard_assert(bool value) { assert(value); }
inline void __dmb() {}
inline void gpio_set_function(uint, uint) {}
inline uint pwm_gpio_to_slice_num(uint pin) { return pin / 2 % 8; }
inline uint pwm_gpio_to_channel(uint pin) { return pin % 2; }
struct pwm_config { uint16_t wrap = 0; };
inline pwm_config pwm_get_default_config() { return {}; }
inline void pwm_config_set_wrap(pwm_config* config, uint16_t wrap) { config->wrap = wrap; }
inline void pwm_set_gpio_level(uint pin, uint16_t value) {
  auto& slice = fake_pwm.slice[pwm_gpio_to_slice_num(pin)];
  const uint shift = pwm_gpio_to_channel(pin) * 16;
  slice.cc = (slice.cc & ~(0xffffu << shift)) | (uint32_t(value) << shift);
}
inline void pwm_set_enabled(uint slice, bool enabled) {
  fake_pwm.slice[slice].enabled = enabled;
  if (enabled) fake_pwm.en |= 1u << slice;
  else fake_pwm.en &= ~(1u << slice);
}
inline void pwm_init(uint slice, const pwm_config* config, bool enabled) {
  fake_pwm.slice[slice].wrap = config->wrap;
  fake_pwm.slice[slice].ctr = 0;
  pwm_set_enabled(slice, enabled);
}
inline uint pwm_get_dreq(uint slice) { return 24 + slice; }
inline void pwm_set_counter(uint slice, uint16_t value) { fake_pwm.slice[slice].ctr = value; }
inline int dma_claim_unused_channel(bool) {
  assert(fake_channels_claimed < 2);
  return fake_channels_claimed++;
}
struct dma_channel_config {
  uint data_size = 0, partner = 0, ring_bits = 0, dreq = 0;
  bool read_increment = false, write_increment = true;
};
inline dma_channel_config dma_channel_get_default_config(uint) { return {}; }
inline void channel_config_set_transfer_data_size(dma_channel_config* c, uint value) { c->data_size = value; }
inline void channel_config_set_read_increment(dma_channel_config* c, bool value) { c->read_increment = value; }
inline void channel_config_set_write_increment(dma_channel_config* c, bool value) { c->write_increment = value; }
inline void channel_config_set_dreq(dma_channel_config* c, uint value) { c->dreq = value; }
inline void channel_config_set_chain_to(dma_channel_config* c, uint value) { c->partner = value; }
inline void channel_config_set_ring(dma_channel_config* c, bool write, uint bits) {
  assert(!write);
  c->ring_bits = bits;
}
inline void dma_channel_configure(uint channel, const dma_channel_config* c, volatile void* write,
                                  const volatile void* read, uint count, bool trigger) {
  assert(!trigger);
  auto& ch = fake_dma.ch[channel];
  ch = {};
  ch.ctrl_trig = DMA_CH0_CTRL_TRIG_EN_BITS;
  ch.read_addr = const_cast<uint32_t*>(static_cast<const volatile uint32_t*>(read));
  ch.write_addr = write;
  ch.reload = ch.transfer_count = count;
  ch.partner = c->partner;
  ch.ring_bits = c->ring_bits;
  ch.read_increment = c->read_increment;
  ch.write_increment = c->write_increment;
  ch.data_size = c->data_size;
  ch.dreq = c->dreq;
}
inline void dma_channel_start(uint channel) {
  auto& ch = fake_dma.ch[channel];
  if (!(ch.ctrl_trig & DMA_CH0_CTRL_TRIG_EN_BITS)) return;
  ch.transfer_count = ch.reload;
  ch.busy = ch.transfer_count != 0;
}
inline void dma_channel_set_trans_count(uint channel, uint32_t count, bool trigger) {
  fake_dma.ch[channel].reload = count;
  if (trigger) dma_channel_start(channel);
}
inline bool dma_channel_is_busy(uint channel) { return fake_dma.ch[channel].busy; }
inline void dma_channel_abort(uint channel) {
  fake_dma.ch[channel].busy = false;
  fake_dma.ints0.bits |= 1u << channel;  // possible E13 completion on abort
}
inline void dma_set_irq0_channel_mask_enabled(uint32_t mask, bool enabled) {
  for (uint i = 0; i < 2; ++i) if (mask & (1u << i)) fake_dma.ch[i].irq_enabled = enabled;
}
inline void irq_set_exclusive_handler(uint, void (*handler)()) { fake_irq = handler; }
inline void irq_set_priority(uint, uint) {}
inline void irq_set_enabled(uint, bool) {}
inline void fake_ctrl_write(uint32_t* address, uint32_t mask, bool set) {
  if (address == &fake_pwm.en) {
    for (uint i = 0; i < 8; ++i) if (mask & (1u << i)) pwm_set_enabled(i, set);
    return;
  }
  for (uint i = 0; i < 2; ++i) {
    auto& ch = fake_dma.ch[i];
    if (address != &ch.ctrl_trig && address != &ch.al1_ctrl) continue;
    if (set) ch.ctrl_trig |= mask;
    else ch.ctrl_trig &= ~mask;
    ch.al1_ctrl = ch.ctrl_trig;
    if (address == &ch.ctrl_trig) dma_channel_start(i);
    return;
  }
  assert(false);
}
inline void hw_clear_bits(uint32_t* address, uint32_t mask) { fake_ctrl_write(address, mask, false); }
inline void hw_set_bits(uint32_t* address, uint32_t mask) { fake_ctrl_write(address, mask, true); }

inline void fake_complete(uint channel) {
  auto& ch = fake_dma.ch[channel];
  assert(ch.busy);
  ch.transfer_count = 0;
  ch.busy = false;
  fake_dma.ints0.bits |= 1u << channel;
  dma_channel_start(ch.partner);
}

using alarm_id_t = int32_t;
using absolute_time_t = uint64_t;
using alarm_callback_t = int64_t (*)(alarm_id_t, void*);
struct FakeAlarm {
  bool used = false;
  uint64_t due = 0;
  alarm_callback_t callback = nullptr;
  void* data = nullptr;
};
inline std::array<FakeAlarm, 64> fake_alarms;
inline uint64_t fake_wall_us = 0;
inline bool fake_alarm_fail = false;
inline bool fake_gpio[32]{};
inline void gpio_init(uint) {}
inline void gpio_set_dir(uint, uint) {}
inline void gpio_put(uint pin, bool value) { fake_gpio[pin] = value; }
inline absolute_time_t get_absolute_time() { return fake_wall_us; }
inline uint64_t to_us_since_boot(absolute_time_t t) { return t; }
inline absolute_time_t delayed_by_us(absolute_time_t t, uint64_t delay) { return t + delay; }
inline alarm_id_t add_alarm_at(absolute_time_t due, alarm_callback_t callback, void* data, bool) {
  if (fake_alarm_fail) return -1;
  for (size_t i = 0; i < fake_alarms.size(); ++i) if (!fake_alarms[i].used) {
    fake_alarms[i] = {true, due, callback, data};
    return i + 1;
  }
  return -1;
}
inline void fake_advance_to(uint64_t until) {
  for (uint iterations = 0; iterations < 256; ++iterations) {
    size_t index = fake_alarms.size();
    for (size_t i = 0; i < fake_alarms.size(); ++i)
      if (fake_alarms[i].used && fake_alarms[i].due <= until &&
          (index == fake_alarms.size() || fake_alarms[i].due < fake_alarms[index].due)) index = i;
    if (index == fake_alarms.size()) {
      fake_wall_us = until;
      fake_us = until;
      return;
    }
    auto& a = fake_alarms[index];
    fake_wall_us = a.due;
    fake_us = a.due;
    const int64_t repeat = a.callback(index + 1, a.data);
    if (repeat == 0) a.used = false;
    else a.due = repeat < 0 ? a.due - repeat : fake_wall_us + repeat;
  }
  assert(false && "alarm callback failed to make progress");
}
