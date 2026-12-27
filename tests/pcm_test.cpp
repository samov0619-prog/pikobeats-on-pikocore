#include "PikoPcm.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

void check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

struct Bank {
  std::vector<std::vector<int16_t>> samples;
  mutable size_t reads = 0;
  uint32_t count() const { return samples.size(); }
  uint32_t length(uint16_t sample) const { return samples.at(sample).size(); }
  int16_t read(uint16_t sample, uint32_t frame) const {
    ++reads;
    return samples.at(sample).at(frame);
  }
};

piko_pcm::Voice playing(uint16_t level = 1000, uint16_t increment = 4096) {
  return {0, level, 0, increment, true};
}

void interpolation() {
  using piko_pcm::interpolate;
  check(interpolate(-32768, 32767, 0) == -32768, "negative PCM endpoint");
  check(interpolate(-32768, 32767, 2048) == -1, "full-range interpolation delta");
  check(interpolate(32767, -32768, 2048) == -1, "reverse full-range interpolation");
  check(interpolate(1, 1, 3333) == 1, "one-LSB signal is not gated");
  for (int frac = 0; frac < 4096; ++frac) {
    check(interpolate(-32768, -32768, frac) == -32768, "constant negative full scale");
    check(interpolate(32767, 32767, frac) == 32767, "constant positive full scale");
    check(interpolate(-10000, 20000, frac) == -interpolate(10000, -20000, frac),
          "rounding must be symmetric");
  }
}

void one_shots() {
  Bank bank{{{100, 200, 300}}};
  auto v = playing();
  check(piko_pcm::render_voice(v, bank) == 100, "first frame");
  check(piko_pcm::render_voice(v, bank) == 200, "second frame");
  check(piko_pcm::render_voice(v, bank) == 300, "last frame must not be dropped");
  check(!v.isPlaying, "voice stops at end");
  const auto reads = bank.reads;
  check(piko_pcm::render_voice(v, bank) == 0 && bank.reads == reads, "no read after end");

  Bank short_bank{{{123}, {}}};
  v = playing(1000, 2048);
  check(piko_pcm::render_voice(v, short_bank) == 123, "one-frame sample at half pitch");
  check(piko_pcm::render_voice(v, short_bank) == 123, "hold last fractional frame");
  check(!v.isPlaying, "one-frame sample has finite length");
  v = playing();
  v.sample = 1;
  check(piko_pcm::render_voice(v, short_bank) == 0 && !v.isPlaying, "empty sample");
  v = playing();
  // Keep the invalid-index guard a runtime test. GCC 15 -O3 otherwise warns
  // about speculative inlining into an unreachable vector::at(2) below it.
  volatile uint16_t invalid_sample = 2;
  v.sample = invalid_sample;
  check(piko_pcm::render_voice(v, short_bank) == 0 && !v.isPlaying, "invalid sample index");
  v = playing(1000, 0);
  check(piko_pcm::render_voice(v, bank) == 0 && !v.isPlaying, "invalid zero increment");

  v = playing(1000, 2048);
  const int16_t half_pitch[] = {100, 150, 200, 250, 300, 300};
  for (auto value : half_pitch)
    check(piko_pcm::render_voice(v, bank) == value, "half-pitch interpolation");
  check(!v.isPlaying, "half pitch duration");
  v = playing(1000, 8192);
  check(piko_pcm::render_voice(v, bank) == 100, "double pitch first frame");
  check(piko_pcm::render_voice(v, bank) == 300 && !v.isPlaying, "double pitch last frame");
}

void long_sample() {
  // Procedural bank avoids allocating multi-megabyte data in this test. Only
  // the source is synthetic; cursor and interpolation are production code.
  struct LongBank {
    uint32_t count() const { return 1; }
    uint32_t length(uint16_t) const { return (1u << 20) + 2; }
    int16_t read(uint16_t, uint32_t) const { return 77; }
  };
  auto v = playing();
  v.sampleindex = (uint64_t{1} << 32) - 4096;
  check(piko_pcm::render_voice(v, LongBank{}) == 77, "before 20:12 boundary");
  check(v.sampleindex == (uint64_t{1} << 32), "cursor does not wrap at 2^32");
  check(piko_pcm::render_voice(v, LongBank{}) == 77, "past 20:12 boundary");
}

void mixer() {
  Bank bank{{{32767, -32768}}};
  piko_pcm::Voice voices[8];
  for (auto& v : voices) v = playing();
  check(piko_pcm::render_mix(voices, bank, 1024) == 8 * 32767, "wide positive sum");
  check(piko_pcm::render_mix(voices, bank, 1024) == -8 * 32768, "wide negative sum");
  check(piko_pcm::render_mix(voices, bank, 1024) == 0, "silence after all voices end");

  Bank quiet{{{4, -4}}};
  for (auto& v : voices) v = playing(250);
  check(piko_pcm::render_mix(voices, quiet, 1024) == 8, "track level is one quarter");
  check(piko_pcm::render_mix(voices, quiet, 512) == -4, "master is one half");

  Bank fine{{{1, -1}}};
  for (auto& v : voices) v = playing(250);
  check(piko_pcm::render_mix(voices, fine, 1024) == 2, "sum before rounding quiet voices");
  check(piko_pcm::render_mix(voices, fine, 1024) == -2, "quiet negative sum");

  for (auto& v : voices) v = playing(0);
  check(piko_pcm::render_mix(voices, bank, 1024) == 0, "zero track gain");
  for (auto& v : voices) v = playing();
  check(piko_pcm::render_mix(voices, bank, 0) == 0, "master zero");
  check(voices[0].sampleindex == 4096, "mute still advances voices");
  for (auto& v : voices) v = playing(65535);
  check(piko_pcm::render_mix(voices, bank, 65535) == 8 * 32767, "invalid gains clamp safely");

  Bank opposing{{{32767}, {-32768}}};
  for (size_t i = 0; i < 8; ++i) {
    voices[i] = playing();
    voices[i].sample = i < 4 ? 0 : 1;
  }
  check(piko_pcm::render_mix(voices, opposing, 1024) == -4, "opposite sums cancel before clipping");

  Bank empty;
  for (auto& v : voices) v = playing();
  check(piko_pcm::render_mix(voices, empty, 1024) == 0 && empty.reads == 0,
        "empty bank never reads PCM");
}

void signals() {
  // A quiet tone and a decaying transient must survive the renderer without
  // noise gates or quantization to PCM8.
  Bank bank;
  bank.samples.emplace_back();
  for (int i = 0; i < 2048; ++i) {
    bank.samples[0].push_back(static_cast<int16_t>(
        std::lround(31 * std::sin(i * 0.1) * std::exp(-i / 512.0))));
  }
  piko_pcm::Voice voice[1] = {playing()};
  for (auto expected : bank.samples[0])
    check(piko_pcm::render_mix(voice, bank, 1024) == expected, "native PCM16 quiet transient");
  check(piko_pcm::render_mix(voice, bank, 1024) == 0, "no tail after source ends");

  Bank ramp;
  ramp.samples.emplace_back();
  for (int value = -32768; value <= 32767; ++value)
    ramp.samples[0].push_back(static_cast<int16_t>(value));
  voice[0] = playing();
  for (auto expected : ramp.samples[0])
    check(piko_pcm::render_mix(voice, ramp, 1024) == expected, "all PCM16 levels survive");
}

void output() {
  check(piko_pcm::clip(262136) == 32767, "positive clipping, not wraparound");
  check(piko_pcm::clip(-262144) == -32768, "negative clipping, not wraparound");
  check(piko_pcm::clip(1) == 1, "clip preserves low-level signal");
  for (uint16_t wrap : std::array<uint16_t, 5>{250, 2770, 3015, 5166, 65535}) {
    uint16_t previous = 0;
    for (int value = -32768; value <= 32767; ++value) {
      const auto pwm = piko_pcm::to_pwm(value, wrap);
      check(pwm <= wrap && pwm >= previous, "PWM is bounded and monotonic");
      previous = pwm;
    }
    check(piko_pcm::to_pwm(-32768, wrap) == 0, "PWM negative endpoint");
    check(piko_pcm::to_pwm(32767, wrap) == wrap, "PWM positive endpoint");
    check(piko_pcm::to_pwm(0, wrap) == (uint32_t{wrap} + 1) / 2, "PWM midpoint");
  }
}

}  // namespace

int main(int argc, char** argv) {
  struct Case {
    const char* name;
    void (*run)();
  };
  const Case cases[] = {{"interpolation", interpolation}, {"one_shots", one_shots},
                        {"long_sample", long_sample}, {"mixer", mixer},
                        {"signals", signals}, {"output", output}};
  bool matched = false;
  for (const auto& test : cases) {
    if (argc == 1 || (argc == 2 && std::strcmp(argv[1], test.name) == 0)) {
      test.run();
      std::printf("PASS: %s\n", test.name);
      matched = true;
    }
  }
  check(matched, "unknown test case");
}
