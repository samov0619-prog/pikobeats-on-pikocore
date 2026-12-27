#pragma once

#include "PikoTiming.h"
#include <stddef.h>
#include <stdint.h>

namespace piko_sequence {

enum class Kind : uint8_t { Analog, MidiClock, MidiStart, Stop, Start, Mode, Note, Tempo };
struct Event {
  uint32_t us;
  Kind kind;
  uint16_t value = 0;
  uint32_t epoch = 0;
};
struct Stats {
  uint32_t input_dropped, late_events, max_late_us, output_dropped, max_output_late_us;
};

inline bool before(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }

// Caller serializes access. Sorted insertion also orders simultaneous producers
// on different cores; equal timestamps retain capture order. No allocation.
template <size_t Capacity>
class Events {
  Event entries[Capacity]{};
  size_t used = 0;
 public:
  bool push(Event event) {
    if (used == Capacity) return false;
    size_t i = used++;
    while (i > 0 && before(event.us, entries[i - 1].us)) {
      entries[i] = entries[i - 1];
      --i;
    }
    entries[i] = event;
    return true;
  }
  bool pop_due(uint32_t us, Event& event) {
    if (used == 0 || before(us, entries[0].us)) return false;
    event = entries[0];
    for (size_t i = 1; i < used; ++i) entries[i - 1] = entries[i];
    --used;
    return true;
  }
  void clear() { used = 0; }
  void retain_epoch(uint32_t epoch) {
    size_t kept = 0;
    for (size_t i = 0; i < used; ++i)
      if (entries[i].epoch == epoch) entries[kept++] = entries[i];
    used = kept;
  }
};

// Render-owned transport. Its clock is the INPUT time of the current output
// sample, not the wall time at which a CPU happens to render its block.
class Transport {
  piko_timing::PhaseClock clock;
  uint8_t phase_ = 63;
  bool have_phase = false, midi_ = false, external_ = false;
  bool enabled = true, playing = false, have_pulse = false;
  uint32_t last_pulse = 0, midi_sum = 0;
  uint16_t midi_ticks = 0;
  uint8_t midi_intervals = 0;
  uint16_t bpm_ = 120;
  static constexpr uint32_t timeout_us = 2000000;

  template <typename Clear>
  void expire(uint32_t us, Clear clear) {
    if (have_pulse && (uint32_t)(us - last_pulse) > timeout_us) {
      playing = have_pulse = false;
      clear();
    }
  }

  template <typename Emit>
  void phase(bool pulse, bool reset, Emit emit) {
    const int16_t next = piko_timing::next_phase(phase_, external_, pulse, reset);
    if (next >= 0) {
      phase_ = next;
      have_phase = true;
      emit(phase_);
    }
  }
 public:
  void reset(uint32_t us, uint16_t bpm, bool midi, bool running, bool wait_external = false) {
    *this = Transport{};
    clock.reset(us);
    set_bpm(bpm);
    midi_ = midi;
    external_ = midi || wait_external;
    enabled = running;
  }
  void set_bpm(uint16_t bpm) { if (bpm >= 50 && bpm <= 305) bpm_ = bpm; }
  uint16_t bpm() const { return bpm_; }
  bool midi() const { return midi_; }
  bool external() const { return external_; }
  bool running() const { return enabled && (!external_ || playing); }

  template <typename Emit, typename Clear>
  void event(Event e, uint32_t effective_us, Emit emit, Clear clear) {
    switch (e.kind) {
      case Kind::Mode:
        clear();
        midi_ = e.value != 0;
        external_ = midi_;
        playing = have_pulse = have_phase = false;
        clock.reset(effective_us);
        return;
      case Kind::Tempo:
        // Account for elapsed time at the old tempo before changing its slope.
        tick(effective_us, emit, clear);
        set_bpm(e.value);
        return;
      case Kind::Start:
      case Kind::MidiStart:
        clear();
        enabled = true;
        external_ = e.kind == Kind::MidiStart;
        playing = have_pulse = have_phase = false;
        clock.reset(effective_us);
        return;
      case Kind::Stop:
        clear();
        enabled = false;
        clock.reset(effective_us);
        return;
      case Kind::Note:
        return;  // the renderer owns note voices
      case Kind::Analog:
        if (midi_) return;
        break;
      case Kind::MidiClock:
        if (!midi_) return;
        break;
    }
    // The returning pulse can land on the very first frame past the
    // deadline, before tick() gets a chance to observe the timeout.
    expire(e.us, clear);
    const uint32_t gap = e.us - last_pulse;
    const bool first = !have_pulse;
    external_ = playing = have_pulse = true;
    last_pulse = e.us;
    bool boundary = true, reset_phase = first;
    if (e.kind == Kind::Analog) {
      if (!first) set_bpm(piko_timing::pulse_bpm(gap, 4));
    } else {
      if (first) {
        midi_ticks = 0;
        midi_sum = 0;
        midi_intervals = 0;
      } else {
        midi_ticks = (midi_ticks + 1) % (24 * 16);
        midi_sum += gap;
        if (++midi_intervals == 32) {
          set_bpm(piko_timing::pulse_bpm(midi_sum, 24, 32));
          midi_sum = 0;
          midi_intervals = 0;
        }
      }
      boundary = midi_ticks % 6 == 0;
      reset_phase = midi_ticks == 0;
    }
    if (boundary) {
      clock.reset(effective_us);
      if (enabled) phase(true, reset_phase || !have_phase, emit);
    }
  }

  template <typename Emit, typename Clear>
  void tick(uint32_t us, Emit emit, Clear clear) {
    expire(us, clear);
    if (!running()) {
      clock.reset(us);
      return;
    }
    if (!have_phase) {
      clock.reset(us);
      phase(false, true, emit);
      return;
    }
    const uint32_t due = clock.advance(us, bpm_);
    for (uint32_t i = 0; i < due; ++i) phase(false, false, emit);
  }
};

struct RenderStats {
  uint32_t late_events = 0, max_late_us = 0;
};

// The production per-sample dispatch loop, shared with host PCM/Sync tests.
// Only Source accesses the capture queue; no DSP runs inside its short lock.
class RenderCursor {
  uint32_t epoch_ = 0, last_us = 0;
 public:
  void reset(uint32_t epoch, uint32_t start_us) { epoch_ = epoch; last_us = start_us; }
  template <typename Source, typename Phase, typename Note, typename Clear, typename Sample>
  RenderStats render(Transport& transport, uint64_t time_q32, uint64_t period_q32,
                     size_t count, Source source, Phase phase, Note note, Clear clear,
                     Sample sample, bool bank_ready = true, size_t silent_prefix = 0) {
    RenderStats stats;
    for (size_t i = 0; i < count; ++i, time_q32 += period_q32) {
      const uint32_t us = time_q32 >> 32;
      if (i < silent_prefix) {
        sample(i);
        continue;
      }
      auto emit = [&](uint8_t p) { phase(p, i); };
      Event event;
      while (source(us, event)) {
        if (event.epoch != epoch_) continue;
        uint32_t effective = event.us;
        if (before(effective, last_us)) {
          const uint32_t late = last_us - effective;
          ++stats.late_events;
          if (late > stats.max_late_us) stats.max_late_us = late;
          effective = us;
        }
        transport.event(event, effective, emit, clear);
        if (event.kind == Kind::Note && transport.running()) note(event.value);
      }
      if (bank_ready) transport.tick(us, emit, clear);
      sample(i);
      last_us = us;
    }
    return stats;
  }
};
}  // namespace piko_sequence
