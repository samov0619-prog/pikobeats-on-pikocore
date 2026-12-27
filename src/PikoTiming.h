#pragma once

#include <stdint.h>

namespace piko_timing {

// 64 phases/bar, four phases per 16th. Microsecond elapsed time, not IRQ
// counts, drives this accumulator. Retain the fraction across BPM changes.
struct PhaseClock {
  uint32_t last_us = 0;
  uint32_t fraction = 0;

  void reset(uint32_t now) {
    last_us = now;
    fraction = 0;
  }

  uint32_t advance(uint32_t now, uint16_t bpm) {
    const uint32_t elapsed = now - last_us;  // also crosses time_us_32 wrap
    last_us = now;
    const uint64_t units = fraction + static_cast<uint64_t>(elapsed) * bpm * 4;
    if (units < 15000000u) {
      fraction = static_cast<uint32_t>(units);
      return 0;  // common per-sample path: no software 64-bit divide on Cortex-M0+
    }
    fraction = units % 15000000u;
    return units / 15000000u;
  }
};

inline uint16_t pulse_bpm(uint32_t interval_us, uint8_t ppqn, uint16_t intervals = 1) {
  if (interval_us == 0 || ppqn == 0 || intervals == 0) return 0;
  const uint64_t denominator = static_cast<uint64_t>(interval_us) * ppqn;
  const uint64_t bpm = (60000000ull * intervals + denominator / 2) / denominator;
  return bpm <= 65535 ? static_cast<uint16_t>(bpm) : 0;
}

// External pulses own 16th-note boundaries. Internal ticks interpolate only
// the three intermediate B phases, then wait: a slightly late external pulse
// must not advance a second step after a free-running boundary.
inline int16_t next_phase(uint8_t phase, bool external, bool pulse, bool reset) {
  if (reset) return 0;
  if (pulse) return ((phase / 4 + 1) * 4) & 63;
  if (external && (phase & 3) == 3) return -1;
  return (phase + 1) & 63;
}

// Initialization only. Long division avoids overflowing numerator << 32.
inline uint64_t divide_q32(uint64_t numerator, uint64_t denominator) {
  if (denominator == 0) return 0;
  uint64_t value = (numerator / denominator) << 32;
  uint64_t remainder = numerator % denominator;
  for (int bit = 31; bit >= 0; --bit) {
    remainder *= 2;
    if (remainder >= denominator) {
      remainder -= denominator;
      value |= 1ull << bit;
    }
  }
  return value;
}

// Two pending completions or an already-running "free" channel mean the CPU
// missed ownership of that buffer. Never refill memory being read by DMA.
inline bool refill_safe(bool completed_busy, bool partner_busy, bool both_pending) {
  return !completed_busy && partner_busy && !both_pending;
}

}  // namespace piko_timing
