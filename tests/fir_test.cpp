#include "PikoAudioOutput.h"
#include "fake_sdk.h"

#include <cassert>
#include <cmath>
#include <complex>
#include <cstdio>

namespace {
void check_tone(unsigned hz) {
  // Measure both spectral lines on the actual fixed-point interpolator.
  // Skip startup and integrate an integer number of cycles.
  constexpr double tau = 6.283185307179586;
  const double step = tau * hz / 44100;
  piko_pcm::Fir2x fir;
  std::complex<double> tone{}, image{};
  for (int i = -32; i < 22050; ++i) {
    const auto sample = int16_t(std::lround(16000 * std::sin(2 * step * i)));
    const auto pair = fir.push(sample);
    if (i < 0) continue;
    const auto a = double(pair.even) * std::polar(1.0, -step * (2 * i));
    const auto b = double(pair.odd) * std::polar(1.0, -step * (2 * i + 1));
    tone += a + b;
    image += a - b;
  }
  const double gain = std::abs(tone) / (22050 * 16000);
  assert(std::abs(20 * std::log10(gain)) < 0.05);
  assert(std::abs(image) < std::abs(tone) * 0.0057);  // below -44.88 dBc
}

unsigned calls = 0;
void render(int16_t* pcm, size_t count, const PikoAudioBlock& block) {
  assert(!fake_lock.held && count == 32);
  assert(block.latency_frames == 74);
  for (size_t i = 0; i < count; ++i) pcm[i] = 0;
  if (calls == 1 || calls == 3) pcm[31] = 16384;
  ++calls;
}

void refill(uint index) {
  fake_us += 1452;
  fake_complete(index);
  fake_irq();
  fake_dma.ch[index ^ 1].transfer_count = 31;
  assert(piko_audio_output_service());
  assert(fake_dma.ch[index].reload == 64);
}
}  // namespace

int main() {
  for (unsigned hz : {100, 1000, 5000, 8000, 9000, 9700}) check_tone(hz);
  for (int level : {-32768, -1, 0, 1, 32767}) {
    piko_pcm::Fir2x fir;
    for (int i = 0; i < 80; ++i) {
      const auto pair = fir.push(level);
      if (i >= 19) assert(pair.even == level && pair.odd == level);
    }
  }

  piko_audio_output_init(20, 22050, render);
  assert(!piko_audio_output_service() && piko_audio_output_service());
  for (const auto& ch : fake_dma.ch) {
    assert(ch.ring_bits == 8 && ch.reload == 64);
    assert(reinterpret_cast<uintptr_t>(ch.read_addr) % 256 == 0);
    const auto& pacer = fake_pwm.slice[ch.dreq - 24];
    assert(pacer.wrap == 3015 && pacer.ctr == fake_pwm.slice[2].ctr + 128);
  }
  refill(0);
  refill(1);
  // The pulse at input index 31 peaks ten frames later, across the DMA
  // boundary. Its adjacent half-samples must match on either side.
  const auto* out = fake_dma.ch[1].read_addr;
  assert(out[18] == piko_pcm::to_pwm(16384, 3015));
  assert(out[17] == out[19] && out[17] > 1508 && out[17] < out[18]);
  assert(out[16] == 1508 && out[20] == 1508);
  const auto stats = piko_audio_output_stats();
  assert(stats.min_remaining_us == 31 * 3016 / 133 && stats.latency_frames == 74);
  assert(stats.sample_rate_millihz == 22049071 && stats.pwm_hz == 44098);
  refill(0);
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, true);
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, false);
  assert(!piko_audio_output_service() && piko_audio_output_service());
  for (int i = 0; i < 64; ++i) assert(fake_dma.ch[1].read_addr[i] == 1508);
  std::puts("PASS: FIR passband, images, DC, DMA stride, block continuity and pause reset");
}
