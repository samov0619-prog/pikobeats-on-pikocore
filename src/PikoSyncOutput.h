#pragma once

#include <stdint.h>

#if PIKO_CLEAN_AUDIO
struct PikoSyncEvent {
  uint32_t epoch = 0, due_us = 0;
  uint8_t phase = 0;
#if PIKO_USB_MIDI_OUT
  uint8_t mask = 0;
  uint8_t velocities[8]{};
#endif
};
struct PikoSyncStats { uint32_t dropped, max_late_us; };
using PikoSyncFired = void (*)(const PikoSyncEvent&);

// Init/schedule and alarm callbacks run on core0; stop may run on either core.
// fired must not schedule/stop output.
void piko_sync_output_init(unsigned pin, PikoSyncFired fired);
void piko_sync_output_schedule(const PikoSyncEvent& event);
void piko_sync_output_stop();
PikoSyncStats piko_sync_output_stats();
#endif
