#include "PikoAudioBank.h"
#include "PikoCorePanel.h"
#include <algorithm>
#include <cassert>

namespace {
struct Knob {
  int value = -1;
  bool Changed() const { return value >= 0; }
  uint16_t Value() const { return value; }
};

struct Panel {
  Knob knobs[3];
  piko_panel::Track tracks[8]{};
  piko_pcm::Voice voices[8]{};
  uint8_t selected = 0;
  uint16_t master = 1024, bpm = 120;
  bool midi = false;

  void turn(uint16_t chord, uint32_t count, int prg, int a = -1, int b = -1) {
    knobs[0].value = prg;
    knobs[1].value = a;
    knobs[2].value = b;
    piko_panel::update(chord, knobs, count, selected, tracks, voices, master,
        [&](uint16_t tempo) { bpm = tempo; }, [&](bool enabled) { midi = enabled; });
  }
};

void selector() {
  Panel p;
  for (uint32_t count = 1; count <= PIKO_BANK_MAX_SAMPLES; ++count) {
    unsigned widths[PIKO_BANK_MAX_SAMPLES]{};
    uint16_t previous = 0;
    for (int adc = 0; adc < 4096; ++adc) {
      p.turn(1, count, adc);
      const auto slot = p.voices[0].sample;
      assert(slot < count);
      assert(slot >= previous && slot <= previous + 1);
      previous = slot;
      ++widths[slot];
    }
    const auto range = std::minmax_element(widths, widths + count);
    assert(*range.first >= 32 && *range.second - *range.first <= 1);
    assert(p.voices[0].sample == count - 1);
  }
  for (int adc : {0, 100, 1365}) assert(piko_panel::select(adc, 3) == 0);
  for (int adc : {1366, 2048, 2730}) assert(piko_panel::select(adc, 3) == 1);
  for (int adc : {2731, 3995, 4095}) assert(piko_panel::select(adc, 3) == 2);
  unsigned phase_widths[16]{};
  for (int adc = 0; adc < 4096; ++adc) {
    p.turn(1, 22, -1, -1, adc);
    const auto phase = p.tracks[0].phase;
    assert(phase == (adc / 256) * 4);
    ++phase_widths[phase / 4];
  }
  for (auto width : phase_widths) assert(width == 256);
}

void bank_change() {
  Panel p;
  p.turn(4, 22, 3600, 1200);
  auto& v = p.voices[2];
  const auto& t = p.tracks[2];
  assert(v.sample == 19 && t.triggers(0, v, 22));
  assert(!t.triggers(0, v, 4) && !t.triggers(0, v, 0));
  p.turn(4, 0, 0);
  assert(v.sample == 19 && t.triggers(0, v, 22));
  p.turn(4, 4, 4090);
  assert(v.sample == 3 && t.triggers(0, v, 4));
  p.turn(4, 15, 4090);
  assert(v.sample == 14);
  p.turn(4, 15, 10);
  assert(v.sample == 0);
}

void tracks_and_shift() {
  Panel p;
  static_assert(NUMPATTERNS == 54);
  for (uint8_t i = 0; i < 8; ++i) {
    const auto key = 1u << i;
    for (unsigned pattern = 0; pattern < NUMPATTERNS; ++pattern) {
      p.turn(key, 8, i * 512, (2 * pattern + 1) * 2048 / NUMPATTERNS);
      assert(p.selected == i && p.voices[i].sample == i);
      const auto& t = p.tracks[i];
      assert(t.pattern_idx == pattern && t.phase == 0);
      for (int step = 0; step < 16; ++step) {
        const int offset = step * 4;
        p.turn(key, 8, -1, -1, step * 256);
        assert(t.phase == offset);
        // Holding the same position must not accumulate rotations.
        p.turn(key, 8, -1, -1, step * 256 + 255);
        assert(t.phase == offset && t.trigger == drumpatterns[pattern]);
        for (int phase = 0; phase < 64; ++phase) {
          const int at = (phase + offset) % 64;
          const bool hit = phase % 4 == 0 && (drumpatterns[pattern] & (1u << (15 - phase / 4)));
          assert(t.triggers(at, p.voices[i], 8) == hit);
        }
      }
    }
    p.turn(0x100, 8, 4095, 4095, 4095);
    assert(p.bpm == 305 && p.voices[i].sampleincrement == 8192 && p.voices[i].level == 1000);
  }
  p.turn(0x100, 8, 0, 0, 0);
  assert(p.bpm == 50 && p.voices[7].level == 0 && p.voices[7].sampleincrement == 2048);
  p.turn(0x101, 8, 0, 4095, 4095);
  assert(p.master == 0);
  p.turn(0x101, 8, 4095);
  p.turn(0x102, 8, 4095);
  assert(p.master == 1024 && p.midi);
  p.turn(0x102, 8, 0);
  for (uint16_t mask = 3; mask <= 255; ++mask) {
    p.turn(0x100 | mask, 8, 0, 4095, 4095);
    p.turn(0x100 | mask, 8, 4095, 4095, 4095);
  }
  assert(!p.midi && p.master == 1024 && p.bpm == 50 && p.selected == 7);
  assert(p.voices[7].level == 0 && p.voices[7].sampleincrement == 2048);
  p.turn(0x81, 8, 0, 0, 0);
  assert(p.tracks[0].pattern_idx == 0 && p.tracks[7].pattern_idx == 0);
  assert(p.tracks[1].pattern_idx == 53 && p.voices[1].level == 1000);
}
}  // namespace

int main() {
  selector();
  bank_change();
  tracks_and_shift();
}
