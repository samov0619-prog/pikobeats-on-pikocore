#include "PikoSyncOutput.h"

#if PIKO_CLEAN_AUDIO
#include "PikoAudioOutput.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"

namespace {
struct Slot {
  PikoSyncEvent event{};
  bool used = false, off = false;
  uint32_t token = 0;
};
Slot slots[16];
spin_lock_t* lock;
unsigned pin;
uint32_t pulse_token = 0;
uint32_t dropped = 0, max_late_us = 0;
PikoSyncFired on_fired;

int64_t alarm(alarm_id_t, void* data) {
  auto& slot = *static_cast<Slot*>(data);
  const uint32_t ints = spin_lock_blocking(lock);
  bool fired = false;
  int64_t repeat = 0;
  if (slot.off) {
    if (slot.token == pulse_token) gpio_put(pin, 0);
  } else if (piko_audio_output_running_epoch() == slot.event.epoch) {
    const int32_t late = static_cast<int32_t>(time_us_32() - slot.event.due_us);
    if (late > 0 && static_cast<uint32_t>(late) >
        __atomic_load_n(&max_late_us, __ATOMIC_RELAXED))
      __atomic_store_n(&max_late_us, static_cast<uint32_t>(late), __ATOMIC_RELAXED);
    fired = true;
    if (slot.event.phase % 4 == 0) {
      gpio_put(pin, 1);
      slot.token = ++pulse_token;
      slot.off = true;
      repeat = -10000;  // SDK: relative to the scheduled alarm, not callback entry
    }
  }
  spin_unlock(lock, ints);
  if (fired) on_fired(slot.event);
  // Scheduling and alarm execution share core0. Keep the slot occupied until
  // its callback has finished consuming the note/velocity payload.
  if (repeat == 0) slot.used = false;
  return repeat;
}
}  // namespace

void piko_sync_output_init(unsigned output_pin, PikoSyncFired fired) {
  pin = output_pin;
  on_fired = fired;
  lock = spin_lock_instance(spin_lock_claim_unused(true));
  gpio_init(pin);
  gpio_set_dir(pin, GPIO_OUT);
  gpio_put(pin, 0);
}

void piko_sync_output_schedule(const PikoSyncEvent& event) {
  if (event.epoch == 0 || piko_audio_output_running_epoch() != event.epoch) return;
  Slot* selected = nullptr;
  const uint32_t ints = save_and_disable_interrupts();
  for (auto& slot : slots) if (!slot.used) {
    selected = &slot;
    slot = {event, true, false, 0};
    break;
  }
  restore_interrupts(ints);
  if (selected == nullptr) {
    __atomic_fetch_add(&dropped, 1, __ATOMIC_RELAXED);
    return;
  }
  const absolute_time_t now = get_absolute_time();
  const int32_t wait = static_cast<int32_t>(event.due_us - static_cast<uint32_t>(to_us_since_boot(now)));
  if (add_alarm_at(delayed_by_us(now, wait > 0 ? wait : 0), alarm, selected, true) < 0) {
    selected->used = false;
    __atomic_fetch_add(&dropped, 1, __ATOMIC_RELAXED);
  }
}

void piko_sync_output_stop() {
  const uint32_t ints = spin_lock_blocking(lock);
  ++pulse_token;
  gpio_put(pin, 0);
  spin_unlock(lock, ints);
}

PikoSyncStats piko_sync_output_stats() {
  return {__atomic_load_n(&dropped, __ATOMIC_RELAXED),
          __atomic_load_n(&max_late_us, __ATOMIC_RELAXED)};
}
#endif
