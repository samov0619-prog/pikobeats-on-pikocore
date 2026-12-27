#pragma once

#include "PikoPcm.h"
#include "doth/drumpatterns.h"

namespace piko_panel {

// Keep the full chord for pickup: changing even one held key relocks the pots.
constexpr uint16_t shift = 0x100;
constexpr uint16_t master = shift | 1;
constexpr uint16_t clock = shift | 2;

// Discrete selectors have equal-width bins, including the last position.
// The RP2040 ADC returns 0..4095. An empty bank has no selectable slot.
constexpr uint16_t select(uint16_t adc, uint16_t count) {
  return (static_cast<uint32_t>(adc) * count) >> 12;
}

struct Track {
  uint8_t pattern_idx;
  uint8_t phase;
  uint16_t trigger;

  void pattern(uint8_t index) {
    pattern_idx = index;
    trigger = drumpatterns[index];
    phase = 0;
  }

  bool triggers(uint8_t at, const piko_pcm::Voice& voice, uint32_t count) const {
    if (voice.sample >= count) return false;
    const uint8_t shifted = (at - phase) & 63;
    return (shifted & 3) == 0 && (trigger & (0x8000u >> (shifted / 4)));
  }
};

template <typename Knob, typename SetTempo, typename SetClock>
void update(uint16_t chord, Knob (&knobs)[3], uint32_t count, uint8_t& selected,
            Track (&tracks)[8], piko_pcm::Voice (&voices)[8], uint16_t& volume,
            SetTempo set_tempo, SetClock set_clock) {
  auto& prg = knobs[0];
  auto& a = knobs[1];
  auto& b = knobs[2];
  if (chord & shift) {
    switch (chord) {
      case shift:
        if (prg.Changed()) set_tempo(50 + prg.Value() * 255u / 4095);
        if (a.Changed()) voices[selected].sampleincrement = 2048 + a.Value() * 6144u / 4095;
        if (b.Changed()) voices[selected].level = b.Value() * piko_pcm::kLevelOne / 4095;
        break;
      case master:
        if (prg.Changed()) volume = prg.Value() * piko_pcm::kMasterOne / 4095;
        break;
      case clock:
        if (prg.Changed()) set_clock(prg.Value() >= 2048);
        break;
    }
    return;  // Unassigned SHIFT chords must not edit a track or the tempo.
  }
  for (uint8_t i = 0; i < 8; ++i) {
    if (!(chord & (1u << i))) continue;
    selected = i;
    if (count && prg.Changed()) voices[i].sample = select(prg.Value(), count);
    if (a.Changed()) tracks[i].pattern(select(a.Value(), NUMPATTERNS));
    // Core rotates by whole sixteenth-note steps, as in PikoBeats.
    // Keep the shared transport's four-phases-per-step representation.
    if (b.Changed()) tracks[i].phase = select(b.Value(), 16) * 4;
  }
}

}  // namespace piko_panel
