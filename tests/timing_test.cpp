#include "PikoTiming.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
void check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}
}

int main() {
  for (uint16_t bpm : {50, 120, 170, 305}) {
    piko_timing::PhaseClock clock;
    clock.reset(0);
    uint32_t phases = 0;
    // One minute has BPM quarter notes, each quarter has 16 timing phases.
    for (uint32_t now = 250; now <= 60000000; now += 250) phases += clock.advance(now, bpm);
    check(phases == bpm * 16u && clock.fraction == 0, "one minute exact tempo");
  }
  piko_timing::PhaseClock clock;
  clock.reset(0xfffffff0);
  check(clock.advance(0x10, 120) == 0, "microsecond timer wrap");
  check(clock.fraction == 32u * 120 * 4, "wrap retains elapsed fraction");
  clock.reset(123);
  check(clock.fraction == 0 && clock.advance(123, 305) == 0, "reset and paused time");
  clock.reset(0);
  check(clock.advance(1000000, 120) == 32, "delayed tick reports all due phases");
  check(piko_timing::pulse_bpm(125000, 4) == 120, "analog pulse is one 16th");
  check(piko_timing::pulse_bpm(20833, 24) == 120, "MIDI 24 ppqn");
  check(piko_timing::pulse_bpm(300000, 4) == 50, "slow analog clock");
  check(piko_timing::pulse_bpm(49180, 4) == 305, "fast analog clock");
  check(piko_timing::pulse_bpm(0, 24) == 0, "zero interval");
  check(piko_timing::pulse_bpm(1000, 0) == 0, "zero ppqn");
  check(piko_timing::pulse_bpm(0, 24, 32) == 0, "zero MIDI aggregate");
  check(piko_timing::pulse_bpm(666667, 24, 32) == 120, "32 MIDI intervals without clock multiplier");
  for (uint8_t phase = 0; phase < 64; ++phase) {
    check(piko_timing::next_phase(phase, false, false, false) == (phase + 1) % 64,
          "internal clock preserves all 64 B phases");
    check(piko_timing::next_phase(phase, true, true, false) == ((phase / 4 + 1) * 4) % 64,
          "external pulse advances exactly one 16th");
    check(piko_timing::next_phase(phase, true, true, true) == 0, "reset wins over pulse");
  }
  uint8_t phase = 0;
  for (uint32_t pulse = 1; pulse <= 4096; ++pulse) {
    // Alternate early pulses and late pulses (up to six internal ticks).
    for (uint32_t i = 0; i < pulse % 7; ++i) {
      const int16_t next = piko_timing::next_phase(phase, true, false, false);
      if (next >= 0) phase = next;
    }
    phase = piko_timing::next_phase(phase, true, true, false);
    check(phase == (pulse * 4) % 64, "external clock never duplicates a step under jitter");
  }
  for (uint32_t hz : {133000000u, 248000000u}) {
    const auto rate = piko_timing::dma_rate(hz, 22050);
    const double actual = double(hz) * rate.numerator / rate.denominator;
    check(std::abs(actual - 22050) / 22050 < 0.000004, "DMA rate error below four ppm");
  }
  const auto reference = piko_timing::dma_rate(133000000, 22050);
  check(reference.numerator == 4 && reference.denominator == 24127, "133 MHz DMA fraction");
  check(piko_timing::dma_rate(0, 22050).numerator == 0, "invalid CPU frequency");
  check(piko_timing::refill_safe(false, true, false), "free buffer with active partner");
  check(!piko_timing::refill_safe(true, true, false), "never refill active buffer");
  check(!piko_timing::refill_safe(false, false, false), "stalled chain needs restart");
  check(!piko_timing::refill_safe(false, true, true), "two completions are an underrun");
  std::puts("PASS: elapsed tempo, Sync intervals, DMA rate and refill ownership");
}
