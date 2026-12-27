#include "PikoPcm.h"
#include "PikoSequencer.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
void check(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}
constexpr uint32_t kEpoch = 7;
void no_voices() {}
const uint64_t period = piko_timing::divide_q32(6032, 133);  // two carrier periods per sample
struct ImpulseBank {
  uint32_t count() const { return 1; }
  uint32_t length(uint16_t) const { return 1; }
  int16_t read(uint16_t, uint32_t) const { return 12345; }
};

struct Harness {
  piko_sequence::Transport transport;
  piko_sequence::RenderCursor cursor;
  piko_sequence::Events<64> inputs;
  piko_pcm::Voice voices[8]{};
  uint64_t time = 0;
  size_t rendered = 0;
  uint32_t late = 0;
  std::vector<int16_t> pcm;
  std::vector<size_t> boundaries;
  std::vector<uint8_t> boundary_phases;

  Harness(uint32_t start = 0, bool midi = false) {
    time = uint64_t(start) << 32;
    transport.reset(start, 120, midi, true, true);
    cursor.reset(kEpoch, start);
    voices[0] = {0, 1000, 0, 4096, false};
  }
  void event(uint32_t us, piko_sequence::Kind kind, uint16_t value = 0,
             uint32_t epoch = kEpoch) {
    check(inputs.push({us, kind, value, epoch}), "capture queue has space");
  }
  void block(size_t count = 32) {
    const auto stats = cursor.render(transport, time, period, count,
        [&](uint32_t us, piko_sequence::Event& e) { return inputs.pop_due(us, e); },
        [&](uint8_t phase, size_t i) {
          if (phase % 4 != 0) return;
          boundaries.push_back(rendered + i);
          boundary_phases.push_back(phase);
          voices[0].sampleindex = 0;
          voices[0].isPlaying = true;
        },
        [&](uint8_t note) {
          auto& v = voices[note % 8];
          v.sampleindex = 0;
          v.isPlaying = true;
        },
        [&] { piko_pcm::stop_voices(voices); },
        [&](size_t) {
          pcm.push_back(transport.running()
              ? piko_pcm::clip(piko_pcm::render_mix(voices, ImpulseBank{}, 1024)) : 0);
        });
    late += stats.late_events;
    time += period * count;
    rendered += count;
  }
};

void offsets() {
  // Every integer microsecond across multiple buffer boundaries, including
  // just-before/after the 1451/1452 us boundary. Use the actual PCM mixer.
  for (uint32_t offset = 0; offset < 3000; ++offset) {
    Harness h;
    h.event(offset, piko_sequence::Kind::Analog);
    for (int i = 0; i < 4; ++i) h.block();
    size_t expected = 0;
    while ((period * expected >> 32) < offset) ++expected;
    check(h.boundaries.size() == 1 && h.boundaries[0] == expected,
          "external edge selects its exact sample, never the start of a block");
    for (size_t i = 0; i < h.pcm.size(); ++i)
      check(h.pcm[i] == (i == expected ? 12345 : 0), "PCM attack is at the selected sample");
    const double input_us = double(period) * expected / 4294967296.0;
    const double output_us = double(period) * (expected + 64) / 4294967296.0;
    const double fixed_delay = double(period) * 64 / 4294967296.0;
    check(input_us >= offset && output_us - offset >= fixed_delay &&
          output_us - offset < fixed_delay + 46,
          "two-block latency plus less than one sample, independent of edge offset");
    check(h.late == 0, "ordinary captured edges are not late");
  }
}

void jitter() {
  Harness h;
  std::vector<uint32_t> edges;
  for (uint32_t pulse = 0; pulse < 64; ++pulse) {
    const uint32_t edge = pulse * 125000u + (pulse % 3) * 211u;
    edges.push_back(edge);
    h.event(edge, piko_sequence::Kind::Analog);
  }
  while (uint32_t(h.time >> 32) < edges.back() + 2000) h.block();
  check(h.boundaries.size() == edges.size(), "jitter never duplicates external steps");
  for (size_t i = 0; i < edges.size(); ++i) {
    check(h.boundary_phases[i] == (i * 4) % 64, "external phase order is stable");
    const uint32_t sample_us = period * h.boundaries[i] >> 32;
    check(sample_us >= edges[i] && sample_us - edges[i] < 46, "no accumulating Sync drift");
  }
}

void midi_and_control() {
  Harness h(0, true);
  h.event(0, piko_sequence::Kind::MidiStart);
  size_t pulse = 0;
  // Feed lazily, as the real capture queue does; 24 ppqn, not a BPM multiplier.
  while ((h.time >> 32) < 2010000) {
    while (pulse <= 96 && (60000000ull * pulse / (120 * 24)) < (h.time >> 32) + 1452) {
      h.event(60000000ull * pulse / (120 * 24), piko_sequence::Kind::MidiClock);
      ++pulse;
    }
    h.block();
  }
  check(h.boundaries.size() == 17, "four quarters have sixteen MIDI-clock steps plus initial step");
  check(h.transport.bpm() == 120, "MIDI BPM has no multiplier or empirical correction");
  for (size_t i = 0; i < h.boundaries.size(); ++i) {
    const uint32_t at = period * h.boundaries[i] >> 32;
    check(at >= i * 125000 && at - i * 125000 < 46, "MIDI step accuracy is one sample");
  }
  const uint32_t stopped = h.time >> 32;
  h.event(stopped, piko_sequence::Kind::Stop);
  h.block();
  check(!h.transport.running(), "stop is applied on the input timeline");
  h.event(h.time >> 32, piko_sequence::Kind::Start);
  h.block();
  check(h.transport.running(), "explicit restart recovers");
}

void epochs_wrap_and_late() {
  const uint32_t start = 0xfffffff0u;
  Harness h(start);
  h.event(start + 100, piko_sequence::Kind::Analog, 0, kEpoch - 1);
  h.block();
  check(h.boundaries.empty(), "events from paused/previous streams are discarded");
  h.event(start + 1500, piko_sequence::Kind::Analog);
  h.block();
  check(h.boundaries.size() == 1 && h.boundaries[0] == 34, "timestamp wrap preserves frame offset");
  h.event(start + 1000, piko_sequence::Kind::Analog);  // deliberately late delivery
  h.block();
  check(h.late == 1, "late delivery is explicit and counted");

  // Running beyond half the 32-bit timestamp range must not classify every
  // subsequent edge as older than the stream's start.
  Harness long_running;
  long_running.cursor.reset(kEpoch, 0x80000000u);
  long_running.time = 0x80000000ull << 32;
  long_running.transport.reset(0x80000000u, 120, false, true, true);
  long_running.event(0x80000010u, piko_sequence::Kind::Analog);
  long_running.block();
  check(long_running.boundaries.size() == 1, "long-running stream accepts recent events");

  piko_sequence::Events<2> queue;
  check(queue.push({20, piko_sequence::Kind::Stop}) &&
        queue.push({10, piko_sequence::Kind::Start}), "out-of-order producers can enqueue");
  check(!queue.push({30, piko_sequence::Kind::Analog}), "overflow is reported, not overwritten");
  piko_sequence::Event e;
  check(queue.pop_due(10, e) && e.kind == piko_sequence::Kind::Start, "timestamp-sorted dequeue");
  check(!queue.pop_due(19, e) && queue.pop_due(20, e), "future event stays queued");
  queue.push({0, piko_sequence::Kind::Analog, 0, kEpoch - 1});
  queue.push({0x80000010u, piko_sequence::Kind::Analog, 0, kEpoch});
  queue.retain_epoch(kEpoch);
  check(queue.pop_due(0x80000010u, e) && e.epoch == kEpoch,
        "epoch purge removes stale heads even after a pause beyond half the timestamp range");
}

void tempo_changes_and_modes() {
  Harness h;
  h.transport.reset(0, 120, false, true);
  h.event(10001, piko_sequence::Kind::Tempo, 240);
  while ((h.time >> 32) < 40000) h.block();
  // Quarter phase interval was 31250 us. After 10001 us at 120 BPM,
  // 21249 us of old-tempo progress remain, now taking half as long.
  check(h.transport.bpm() == 240, "timestamped tempo applies inside the block");
  piko_sequence::Transport t;
  t.reset(0, 120, false, true);
  std::vector<uint32_t> phase_us;
  uint32_t current_us = 0;
  auto emit = [&](uint8_t) { phase_us.push_back(current_us); };
  for (; current_us <= 40000; ++current_us) {
    if (current_us == 10001)
      t.event({current_us, piko_sequence::Kind::Tempo, 240}, current_us, emit, no_voices);
    t.tick(current_us, emit, no_voices);
  }
  check(phase_us.size() == 3 && phase_us[1] == 20626 && phase_us[2] == 36251,
        "tempo change retains phase progress and accounts old tempo to its timestamp");
  t.event({40001, piko_sequence::Kind::Mode, 1}, 40001, emit, no_voices);
  check(t.midi() && !t.running(), "selecting MIDI waits for a real clock, not a free-running beat");
  t.tick(60000, emit, no_voices);
  check(phase_us.size() == 3, "no invented phase while waiting for MIDI");
  t.event({61000, piko_sequence::Kind::MidiClock}, 61000, emit, no_voices);
  check(t.running() && phase_us.size() == 4, "MIDI clock re-arms transport");
  t.event({62000, piko_sequence::Kind::Stop}, 62000, emit, no_voices);
  t.event({63000, piko_sequence::Kind::MidiClock}, 63000, emit, no_voices);
  check(!t.running() && phase_us.size() == 4, "clock pulses cannot undo explicit stop");
  t.event({64000, piko_sequence::Kind::Mode, 0}, 64000, emit, no_voices);
  check(!t.running() && !t.midi(), "source change preserves stop state");
  t.event({65000, piko_sequence::Kind::Start}, 65000, emit, no_voices);
  t.tick(65000, emit, no_voices);
  check(t.running() && phase_us.size() == 5, "explicit restart emits phase zero on its sample");
}

void surviving_tails() {
  using namespace piko_sequence;
  struct LongBank {
    uint32_t count() const { return 2; }
    uint32_t length(uint16_t) const { return 100000; }
    int16_t read(uint16_t slot, uint32_t) const { return slot ? 500 : 1000; }
  };
  for (auto source : {Kind::Analog, Kind::MidiClock}) {
    for (uint32_t gap : {2000000u, 2000001u, 2200000u}) {
      Transport transport;
      RenderCursor cursor;
      Events<8> events;
      piko_pcm::Voice voices[2]{{0, 1000, 0, 4096, false}, {1, 1000, 0, 4096, false}};
      transport.reset(0, 120, source == Kind::MidiClock, true, true);
      cursor.reset(kEpoch, 0);
      events.push({0, source, 0, kEpoch});
      events.push({gap, source, 0, kEpoch});
      events.push({gap + 100, Kind::Stop, 0, kEpoch});
      events.push({gap + 100, Kind::Start, 0, kEpoch});
      events.push({gap + 200, Kind::Mode, 1, kEpoch});
      events.push({gap + 200, Kind::MidiClock, 0, kEpoch});
      bool first = true;
      auto frame = [&](uint32_t us) {
        int16_t value = 0;
        cursor.render(transport, uint64_t(us) << 32, period, 1,
            [&](uint32_t now, Event& e) { return events.pop_due(now, e); },
            [&](uint8_t phase, size_t) {
              if (phase != 0) return;
              auto& v = voices[first ? 0 : 1];
              v.sampleindex = 0;
              v.isPlaying = true;
              first = false;
            }, [](uint8_t) {}, [&] { piko_pcm::stop_voices(voices); },
            [&](size_t) {
              if (transport.running()) value = piko_pcm::render_mix(voices, LongBank{}, 1024);
            });
        return value;
      };
      check(frame(0) == 1000 && frame(1999999) == 1000, "tail plays up to the Sync timeout");
      if (gap > 2100000)
        check(frame(2100000) == 0 && !voices[0].isPlaying, "timeout retires rather than freezes the voice");
      check(frame(gap) == (gap == 2000000 ? 1000 : 500), "reset precedes fresh hits even on first frame past timeout");
      voices[0].isPlaying = true;
      check(frame(gap + 100) == 500, "same-frame Stop/Start clears the previous hit");
      voices[0].isPlaying = true;
      check(frame(gap + 200) == 500, "switching source clears voices before a coincident clock");
    }
  }
}

void tempo_and_timeout() {
  for (uint16_t bpm : {50, 120, 170, 305}) {
    piko_sequence::Transport t;
    piko_sequence::RenderCursor cursor;
    cursor.reset(kEpoch, 0);
    t.reset(0, bpm, false, true);
    uint64_t time = 0;
    size_t phases = 0;
    for (uint32_t i = 0; i < 16000; ++i) {
      cursor.render(t, time, period, 32, [](uint32_t, piko_sequence::Event&) { return false; },
          [&](uint8_t phase, size_t frame) {
            check(phase == phases % 64, "all B phases retain their order");
            const uint32_t us = (time + period * frame) >> 32;
            const uint64_t units = uint64_t(us) * bpm * 4;
            const uint64_t target = phases * 15000000ull;
            check(units >= target && units - target < 46ull * bpm * 4,
                  "internal tempo is sample-accurate without block/timer quantization");
            ++phases;
          }, [](uint8_t) {}, no_voices, [](size_t) {});
      time += period * 32;
    }
    check(phases > 300, "tempo test covers multiple bars");
  }
  piko_sequence::Transport t;
  t.reset(0, 120, false, true, true);
  uint32_t steps = 0;
  auto emit = [&](uint8_t p) { if (p % 4 == 0) ++steps; };
  t.event({0, piko_sequence::Kind::Analog}, 0, emit, no_voices);
  for (uint32_t us = 250; us <= 2100000; us += 250) t.tick(us, emit, no_voices);
  check(!t.running() && steps == 1, "missing external clock times out without invented steps");
  t.event({2200000, piko_sequence::Kind::Analog}, 2200000, emit, no_voices);
  check(t.running() && steps == 2, "first pulse after timeout restarts at a clean boundary");
}
}

int main() {
  check(period > (45ull << 32) && period < (46ull << 32), "Q32 frame period did not overflow");
  offsets();
  jitter();
  midi_and_control();
  epochs_wrap_and_late();
  tempo_and_timeout();
  surviving_tails();
  tempo_changes_and_modes();
  std::puts("PASS: production per-sample dispatch, PCM attacks, Sync/MIDI, latency, wrap, epochs and tempo");
}
