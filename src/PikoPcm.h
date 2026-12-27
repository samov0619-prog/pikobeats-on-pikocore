#pragma once

#include <stddef.h>
#include <stdint.h>

namespace piko_pcm {

constexpr uint32_t kPhaseOne = 4096;
constexpr uint16_t kLevelOne = 1000;
constexpr uint16_t kMasterOne = 1024;
constexpr size_t kMaxVoices = 8;

struct Voice {
  uint16_t sample;
  uint16_t level;
  // A 32-bit 20:12 cursor wraps on long samples. Flash banks can exceed that
  // range; retain the fractional pitch without limiting samples to 2^20 frames.
  uint64_t sampleindex;
  uint16_t sampleincrement;
  bool isPlaying;
};

template <size_t N>
inline void stop_voices(Voice (&voices)[N]) {
  for (auto& voice : voices) {
    voice.isPlaying = false;
    voice.sampleindex = 0;
  }
}

inline int32_t divide_nearest(int32_t value, int32_t divisor) {
  // All callers have bounded values strictly inside INT32_MIN..INT32_MAX.
  return value >= 0 ? (value + divisor / 2) / divisor
                    : -((-value + divisor / 2) / divisor);
}

inline int16_t interpolate(int16_t first, int16_t second, uint16_t fraction) {
  const int32_t frac = fraction & (kPhaseOne - 1);
  // The weighted sum fits int32 even for -32768 and +32767. In particular,
  // never store (second - first) in int16.
  const int32_t weighted = static_cast<int32_t>(first) * (static_cast<int32_t>(kPhaseOne) - frac) +
                           static_cast<int32_t>(second) * frac;
  return static_cast<int16_t>(divide_nearest(weighted, kPhaseOne));
}

// Bank exposes count(), length(sample) and read(sample, frame) -> signed PCM16.
// The same renderer runs against the flash adapter and host-test sample data.
template <typename Bank>
inline int16_t render_voice(Voice& voice, const Bank& bank) {
  if (!voice.isPlaying) return 0;
  if (voice.sample >= bank.count() || voice.sampleincrement == 0) {
    voice.isPlaying = false;
    return 0;
  }
  const uint32_t length = bank.length(voice.sample);
  const uint64_t frame = voice.sampleindex >> 12;
  if (frame >= length) {
    voice.isPlaying = false;
    return 0;
  }
  const uint32_t index = static_cast<uint32_t>(frame);
  // Hold the final sample through its last fractional interval. Do not drop
  // it, wrap to the start, or read a nonexistent interpolation neighbour.
  const uint32_t next = index + 1 < length ? index + 1 : index;
  const int16_t output = interpolate(bank.read(voice.sample, index),
                                     bank.read(voice.sample, next),
                                     voice.sampleindex & (kPhaseOne - 1));
  voice.sampleindex += voice.sampleincrement;
  if ((voice.sampleindex >> 12) >= length) voice.isPlaying = false;
  return output;
}

// Return a wide, unclipped PCM sum for optional later processing. Clip only at
// the output boundary, not after each voice. Eight full-scale voices and all
// legal gain settings fit int32 throughout this function.
// Keep register allocation in the voice loop independent of the sequencer's
// event payload (including optional MIDI). One call per mixed frame.
template <size_t N, typename Bank>
[[gnu::noinline]] int32_t render_mix(Voice (&voices)[N], const Bank& bank, uint16_t master) {
  static_assert(N <= kMaxVoices, "Mixer range proof covers up to eight voices");
  int32_t weighted_sum = 0;
  for (auto& voice : voices) {
    const uint16_t level = voice.level > kLevelOne ? kLevelOne : voice.level;
    weighted_sum += static_cast<int32_t>(render_voice(voice, bank)) * level;
  }
  const int32_t mix = divide_nearest(weighted_sum, kLevelOne);
  const uint16_t gain = master > kMasterOne ? kMasterOne : master;
  return divide_nearest(mix * gain, kMasterOne);
}

inline int16_t clip(int32_t value) {
  if (value > 32767) return 32767;
  if (value < -32768) return -32768;
  return static_cast<int16_t>(value);
}

inline uint16_t to_pwm(int16_t value, uint16_t wrap) {
  const uint32_t unsigned_sample = static_cast<int32_t>(value) + 32768;
  return (unsigned_sample * (static_cast<uint32_t>(wrap) + 1)) >> 16;
}

}  // namespace piko_pcm
