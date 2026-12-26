#include "PikoUsbControl.h"

#include <cassert>
#include <cstring>

namespace {
struct Track {
  uint8_t pattern_idx = 0, phase = 0;
  uint16_t trigger = 0;
};
Track patterns[8];
piko_pcm::Voice voices[8]{};
uint16_t tempo = 120, master = 1024;
piko_control::Snapshot snapshot{};
bool run(const piko_control::Request& r, bool external = false) {
  return piko_control::apply(r, 4, external, tempo, master, voices, patterns, snapshot);
}

// Host endpoint for the Python client; only the transport is substituted.
void serve() {
  for (int c; (c = getchar()) != EOF;) {
    if (c == 'X') {
      puts("SYNC");
    } else {
      piko_control::Request request;
      uint8_t data[piko_control::payload_size];
      if (c == '!') {
        assert(fread(data, 1, sizeof(data), stdin) == sizeof(data));
        assert(piko_control::decode(data, request));
      } else {
        assert(c == '?');
      }
      assert(run(request));
      piko_control::Reply text;
      const auto n = piko_control::format(snapshot, text);
      assert(n && fwrite(text, 1, n, stdout) == n);
    }
    fflush(stdout);
  }
}
}  // namespace

int main(int argc, char** argv) {
  for (auto& v : voices) v = {0, 250, 1234, 4096, true};
  if (argc == 2 && !strcmp(argv[1], "--stdio")) {
    serve();
    return 0;
  }
  using namespace piko_control;
  assert(run({0, 3, 53, 63, 8192, 1000, 305, 1024}));
  for (size_t i = 0; i < tracks; ++i) {
    assert(patterns[i].trigger == 0xffff && patterns[i].phase == 63);
    assert(voices[i].sampleincrement == 8192 && voices[i].sample == 3);
    assert(voices[i].sampleindex == 1234 && voices[i].isPlaying);
  }
  assert(run({8, keep, 15}));
  assert(patterns[7].phase == 0 && patterns[7].trigger == 0x8888 && patterns[6].phase == 63);
  assert(run({1, 0, 0, 1, 2048, 0, 50, 0}));
  assert(master == 0 && tempo == 50 && patterns[0].phase == 1 && voices[0].level == 0);
  assert(!run({0, 2, 15, 2, 4096, 250, 120, 1025}));
  assert(!run({0, 2, 15, 2, 4096, 250, 120, 1024}, true));
  assert(!run({9}) && !run({1, 4}) && !run({1, 0, 54}) && !run({1, 0, 0, 64}));
  assert(!run({1, 0, 0, 0, 8193}) && !run({1, 0, 0, 0, 2047}));
  assert(!run({1, 0, 0, 0, 4096, 1001}) && !run({0, 0, 0, 0, 4096, 0, 306}));
  assert(run({}));
  assert(snapshot.bpm == 50 && snapshot.master == 0 && snapshot.track[0].phase == 1);
  assert(snapshot.track[7].pattern == 15 && snapshot.track[6].sample == 3);
  uint8_t payload[payload_size];
  memset(payload, '0', sizeof(payload));
  Request request;
  assert(!decode(payload, request));
  payload[payload_size - 1] = '\n';
  payload[19] = 'W';
  assert(!decode(payload, request));
}
