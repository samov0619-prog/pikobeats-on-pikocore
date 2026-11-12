// Delay time derived from the Sync IN clock.
//
// The echo is one quarter note. Analog Sync IN sends one pulse per 16th-note
// step and MIDI clock sends 24 pulses per quarter, so the quarter-note length
// is measured directly from the interval between pulses. Unlike the sequencer
// BPM estimate (which counts main-loop ticks and is biased by loop workload),
// this uses time_us_32() and therefore follows the incoming clock exactly.
#pragma once

#include <stdint.h>

static inline uint32_t delay_quarter_samples(uint32_t quarter_us,
                                             uint32_t sample_rate) {
  return (uint32_t)(((uint64_t)quarter_us * sample_rate) / 1000000u);
}

// Reject gaps that cannot be a supported quarter note (unplugged cable, the
// first pulse after a pause), so the delay never lurches to an absurd length.
// Microsecond rounding can move the derived tempo by a fraction of a BPM, so
// the check is done on the tempo, not on a microsecond bound.
static inline bool delay_quarter_from_interval(uint32_t interval_us,
                                               uint8_t pulses_per_quarter,
                                               uint32_t sample_rate,
                                               uint16_t min_bpm,
                                               uint16_t max_bpm,
                                               uint32_t *samples) {
  const uint64_t quarter_us = (uint64_t)interval_us * pulses_per_quarter;
  const uint32_t bpm = quarter_us ? (uint32_t)(60000000ull / quarter_us) : 0;
  if (bpm < min_bpm || bpm > max_bpm) return false;
  *samples = delay_quarter_samples((uint32_t)quarter_us, sample_rate);
  return true;
}

// Move a quarter of the way to the measured length on every clock pulse: the
// echo chases tempo changes without jumping the read pointer by a whole step
// at once (which would click), and pulse-to-pulse jitter is averaged out.
static inline uint32_t delay_smooth_quarter(uint32_t current,
                                            uint32_t target) {
  const uint32_t diff = current > target ? current - target : target - current;
  if (diff <= 4) return target;  // integer blend would stall inside its own dead band
  return (current * 3u + target + 2u) / 4u;
}
