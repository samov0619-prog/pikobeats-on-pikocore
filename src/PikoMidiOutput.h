#pragma once

#include <stdint.h>

namespace piko_midi {

struct Hit {
  uint8_t note, velocity;
  uint32_t epoch, due_us;
};

// Core 1 only. Epoch zero denotes an empty slot. The two deadlines serve
// different purposes: drop late starts, but always retry a required release.
class Output {
  static constexpr int32_t kMaxAgeUs = 10000;
  static constexpr uint32_t kGateUs = 10000;
  Hit pending{};
  uint32_t active_epoch = 0, started_us = 0;
  uint8_t active_note = 0;
  bool releasing = false;

 public:
  uint32_t expired = 0;

  template <typename Pop, typename Write, typename Clock, typename Epoch>
  void service(bool mounted, Pop pop, Write write, Clock now_us, Epoch epoch) {
    if (!mounted) {
      while (pop(pending)) {}
      pending.epoch = active_epoch = 0;
      releasing = false;
      return;
    }

    // At most eight Off/On pairs per call. Recheck age after every write,
    // including the case where Off succeeded but On met a full endpoint.
    for (unsigned work = 0; work < 16; ++work) {
      if (!pending.epoch) pop(pending);
      if (!pending.epoch && !active_epoch) return;
      const uint32_t now = now_us();
      const uint32_t current = epoch();
      if (pending.epoch != current) pending.epoch = 0;
      if (pending.epoch && static_cast<int32_t>(now - pending.due_us) >= kMaxAgeUs) {
        ++expired;
        pending.epoch = 0;
      }

      if (active_epoch) {
        if (pending.epoch || active_epoch != current || now - started_us >= kGateUs)
          releasing = true;
        if (!releasing) return;
        const uint8_t off[] = {0x08, 0x80, active_note, 0};
        if (!write(off)) return;
        active_epoch = 0;
        releasing = false;
        continue;
      }
      if (!pending.epoch) continue;
      const uint8_t on[] = {0x09, 0x90, pending.note, pending.velocity};
      if (!write(on)) return;
      // Velocity zero is already a release in MIDI.
      if (pending.velocity) {
        active_note = pending.note;
        active_epoch = pending.epoch;
        started_us = now;
      }
      pending.epoch = 0;
    }
  }
};

}  // namespace piko_midi
