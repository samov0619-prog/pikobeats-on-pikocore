#include "PikoSyncOutput.h"
#include "fake_sdk.h"
#include <cstdio>
#include <cstdlib>

namespace {
uint32_t epoch = 1, fired = 0;
uint64_t last_fired_us = 0;
void check(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}
void schedule(uint32_t us, uint8_t phase = 0, uint32_t stream = 1) {
  PikoSyncEvent e{stream, us, phase};
  e.mask = 0x81;
  e.velocities[0] = 31;
  e.velocities[7] = 125;
  piko_sync_output_schedule(e);
}
}
uint32_t piko_audio_output_running_epoch() { return epoch; }

int main() {
  piko_sync_output_init(21, [](const PikoSyncEvent& e) {
    check(!fake_lock.held && !fake_masked, "phase callback is outside output lock / IRQ mask");
    check(e.epoch == epoch, "only the active stream may update the display");
    check(e.mask == 0x81 && e.velocities[0] == 31 && e.velocities[7] == 125,
          "both track hits and their captured levels survive until the deadline");
    ++fired;
    last_fired_us = fake_wall_us;
  });
  schedule(2902);
  fake_advance_to(2901);
  check(!fake_gpio[21] && fired == 0, "outputs do not fire when a block is rendered");
  fake_advance_to(2902);
  check(fake_gpio[21] && fired == 1 && last_fired_us == 2902, "pulse and display fire at audio deadline");
  fake_advance_to(12901);
  check(fake_gpio[21], "pulse lasts the full ten milliseconds");
  fake_advance_to(12902);
  check(!fake_gpio[21], "pulse off uses elapsed time, not UI loop counts");
  schedule(13000, 1);
  fake_advance_to(13000);
  check(!fake_gpio[21] && fired == 2, "intermediate B phase updates display without a step pulse");
  schedule(14000);
  fake_advance_to(14000);
  epoch = 0;
  piko_sync_output_stop();
  check(!fake_gpio[21], "pause immediately lowers an active pulse");
  epoch = 2;
  schedule(15000, 0, 2);
  fake_advance_to(24000);
  check(fake_gpio[21], "old pulse-off alarm cannot truncate a restarted pulse");
  fake_advance_to(25000);
  check(!fake_gpio[21], "new pulse expires normally");
  schedule(26000, 0, 2);
  epoch = 0;
  piko_sync_output_stop();
  fake_advance_to(26000);
  check(!fake_gpio[21] && fired == 4, "pause invalidates pending phase and step alarms");
  epoch = 3;
  fake_alarm_fail = true;
  schedule(27000, 0, 3);
  check(piko_sync_output_stats().dropped == 1, "alarm allocation failure is reported");
  fake_alarm_fail = false;
  for (uint i = 0; i < 16; ++i) schedule(28000, 1, 3);
  schedule(28000, 1, 3);
  check(piko_sync_output_stats().dropped == 2, "pool is bounded without overwriting events");
  fake_advance_to(28000);
  check(fired == 20, "failed alarm did not leak a slot; all sixteen payloads fire");
  fake_advance_to(29000);
  schedule(28900, 1, 3);
  fake_advance_to(29000);
  check(piko_sync_output_stats().max_late_us == 100, "late output dispatch is measured");
  fake_advance_to(0xfffffff0ull);
  schedule(0x10, 0, 3);
  fake_advance_to(0x10000000full);
  check(!fake_gpio[21], "wrapped deadline does not fire early");
  fake_advance_to(0x100000010ull);
  check(fake_gpio[21], "alarm scheduling crosses time_us_32 wrap");
  fake_advance_to(0x100002720ull);
  check(!fake_gpio[21], "wrapped pulse also expires");
  std::puts("PASS: production Sync deadlines, pulse width, pause epochs, overflow and wrap");
}
