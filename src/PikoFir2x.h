#pragma once

#include "PikoPcm.h"

namespace piko_pcm {

// Half-band interpolator. The even phase copies x[n-10]. The odd phase
// estimates x[n-9.5] using symmetric pairs from x[n-19] through x[n].
class Fir2x {
 public:
  static constexpr size_t kDelayFrames = 10;
  struct Pair { int16_t even, odd; };

  Pair push(int16_t input) {
    // Mirrored history keeps the dot product contiguous without moving it.
    history[next] = history[next + kLength] = input;
    if (++next == kLength) next = 0;
    const int16_t* x = history + next;
    int32_t sum = 0;
    for (size_t i = 0; i < kDelayFrames; ++i)
      sum += weights[i] * (int32_t(x[i]) + x[kLength - 1 - i]);
    return {x[kDelayFrames - 1], clip(divide_nearest(sum, 16384))};
  }

 private:
  static constexpr size_t kLength = 2 * kDelayFrames;
  // Q14 minimax fractional delay, equal weights over 0..9700 Hz at
  // 22050 Hz, constrained to unity DC. Twice the coefficient sum is
  // 16384; worst-case |sum| <= 38644 * 32768, including negative peaks.
  static constexpr int16_t weights[kDelayFrames] =
      {-143, 183, -261, 413, -579, 855, -1228, 1906, -3354, 10400};
  int16_t history[2 * kLength]{};
  size_t next = 0;
};

}  // namespace piko_pcm
