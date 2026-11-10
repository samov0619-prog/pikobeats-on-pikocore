// Symmetric soft-clip curve for the global distortion stage.
//
// The knob is mapped to an exponential pre-gain (1.0x .. 32x, one equal ratio
// step per unit) instead of the previous linear 1.25x .. 8.5x ramp. With a hard
// clipper the waveform stayed linear until the driven peaks reached full scale,
// so the first part of the knob travel only raised the level and the timbre
// jumped as soon as the peaks were flattened. A cubic soft knee rounds the peaks
// as soon as the drive passes them, and the curve is normalised with
// tanh(drive) so full-scale content keeps its level: the knob changes character
// instead of mostly volume.
//
// Everything here is integer math. main.cpp rebuilds the 256-entry transfer
// table on the control core whenever the knob, FAT or a session load changes the
// stage, so the audio IRQ only indexes the table (no divide in the IRQ).
#pragma once

#include <stdint.h>

static constexpr uint8_t DISTORTION_MAX = 30;
// Low-level tails stay out of the drive, but the threshold is faded in with a
// smoothstep instead of being subtracted from every sample: a constant
// subtraction bends the waveform right at the first knob step (crossover
// distortion), which is what made low settings sound like an on/off switch.
static constexpr int32_t DISTORTION_GATE = 4;
static constexpr int32_t DISTORTION_GATE_TOP = 12;

// Q8 pre-gain per knob step: 256 * 2^(step / 6) -> 1.0x .. 32x.
static constexpr uint16_t DISTORTION_DRIVE_Q8[DISTORTION_MAX + 1] = {
    256,  287,  323,  362,  406,  456,  512,  575,  645,  724,  813,
    912,  1024, 1149, 1290, 1448, 1625, 1825, 2048, 2299, 2580, 2896,
    3251, 3649, 4096, 4598, 5161, 5793, 6502, 7298, 8192};

// tanh in Q8 (256 == 1.0) with |t| clamped to 3.0. The rational approximation
// t * (27 + t^2) / (27 + 9 * t^2) is monotone and matches tanh within ~2%,
// which is plenty for a waveshape and keeps the table build division-cheap.
static inline int32_t distortion_tanh_q8(int32_t t) {
  const int32_t sign = t < 0 ? -1 : 1;
  if (t < 0) t = -t;
  if (t >= 3 * 256) return sign * 256;
  const int32_t t2 = t * t;  // Q16
  const int32_t den = 27 * 65536 + 9 * t2;
  const int32_t num = t * (27 * 65536 + t2);
  return sign * ((num + den / 2) / den);
}

// Smoothstep gate: zero below DISTORTION_GATE, unity above DISTORTION_GATE_TOP,
// and C1 continuous at both ends, so the transfer curve has no kink that would
// add its own grit at low drive settings.
static inline int32_t distortion_gate(int32_t x) {
  const int32_t sign = x < 0 ? -1 : 1;
  const int32_t u = x < 0 ? -x : x;
  if (u <= DISTORTION_GATE) return 0;
  if (u >= DISTORTION_GATE_TOP) return x;
  const int32_t s_q8 = ((u - DISTORTION_GATE) << 8) /
                       (DISTORTION_GATE_TOP - DISTORTION_GATE);
  const int32_t s2 = (s_q8 * s_q8) >> 8;
  const int32_t fade_q8 = 3 * s2 - ((2 * s2 * s_q8) >> 8);  // 3s^2 - 2s^3
  return sign * ((u * fade_q8) >> 8);
}

// Fill `curve` with the 8-bit transfer function for the requested amount/FAT.
static inline void distortion_build_curve(uint8_t curve[256], uint8_t amount,
                                          uint8_t fat) {
  if (amount > DISTORTION_MAX) amount = DISTORTION_MAX;
  if (amount == 0) {
    for (int32_t i = 0; i < 256; ++i) curve[i] = (uint8_t)i;
    return;
  }
  // FAT multiplies the drive by up to ~4.2x on a saturating curve.
  const uint32_t fat_q8 = 256u + (uint32_t)fat * 1024u / ((uint32_t)fat + 64u);
  const int32_t drive_q8 = ((int32_t)DISTORTION_DRIVE_Q8[amount] * (int32_t)fat_q8) >> 8;
  const int32_t norm_q16 = ((int32_t)127 << 16) / distortion_tanh_q8(drive_q8);

  for (int32_t i = 0; i < 256; ++i) {
    const int32_t x = distortion_gate(i - 128);
    // u = x / 128 in Q8, then t = drive * u. Signed rounding keeps the two
    // halves of the curve symmetric.
    const int32_t half = x < 0 ? -128 : 128;
    const int32_t t_q8 = (drive_q8 * (x << 1) + half) / 256;
    int32_t out = (distortion_tanh_q8(t_q8) * norm_q16) / 65536;
    if (out > 127) out = 127;
    if (out < -127) out = -127;
    curve[i] = (uint8_t)(128 + out);
  }
}
