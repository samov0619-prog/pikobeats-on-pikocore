#include "PikoMidiOutput.h"

#include <array>
#include <cassert>
#include <deque>
#include <vector>

namespace {
using Packet = std::array<uint8_t, 4>;
Packet on(uint8_t n) { return {9, 0x90, n, 31}; }
Packet off(uint8_t n) { return {8, 0x80, n, 0}; }

struct Port {
  piko_midi::Output output;
  std::deque<piko_midi::Hit> hits;
  std::vector<Packet> sent;
  uint32_t epoch = 1;

  void hit(uint8_t note, uint32_t due) { hits.push_back({note, 31, epoch, due}); }
  void run(uint32_t now, unsigned space = 16, bool mounted = true) {
    output.service(mounted, [&](piko_midi::Hit& h) {
      if (hits.empty()) return false;
      h = hits.front();
      hits.pop_front();
      return true;
    }, [&](const uint8_t* p) {
      if (!space) return false;
      --space;
      sent.push_back({p[0], p[1], p[2], p[3]});
      return true;
    }, [&] { return now; }, [&] { return epoch; });
  }
};
}  // namespace

int main() {
  Port chord;
  for (uint8_t note = 36; note < 44; ++note) chord.hit(note, 0xfffffff0);
  chord.run(0xfffffff0);
  chord.run(0xfffffff0u + 9999);
  assert(chord.sent.size() == 15);
  chord.run(0xfffffff0u + 10000, 0);
  chord.run(0xfffffff0u + 12000);
  chord.run(0xfffffff0u + 30000);
  assert(chord.sent.size() == 16);
  for (uint8_t i = 0; i < 8; ++i) {
    assert(chord.sent[2 * i] == on(36 + i));
    assert(chord.sent[2 * i + 1] == off(36 + i));
  }

  // A full endpoint cannot hold a pending start alive. Drain a whole
  // software backlog in bounded passes, including across timer wrap.
  Port closed;
  closed.hit(36, 0xfffffff0);
  closed.run(0, 0);
  for (int i = 0; i < 128; ++i) closed.hit(37, 10);
  closed.run(10010, 0);
  assert(closed.output.expired == 16);
  for (int i = 0; i < 8; ++i) closed.run(20000, 0);
  closed.run(1000000);
  assert(closed.sent.empty() && closed.output.expired == 129);
  closed.hit(38, 1000000);
  closed.run(1009999);
  assert(closed.sent == std::vector<Packet>{on(38)});

  // Even when the next start has expired, its predecessor must be released.
  Port blocked;
  blocked.hit(40, 100);
  blocked.run(100);
  blocked.hit(44, 500);
  blocked.run(500, 0);
  blocked.run(10500, 0);
  blocked.run(15000);
  assert((blocked.sent == std::vector<Packet>{on(40), off(40)}));
  assert(blocked.output.expired == 1);
  blocked.hit(45, 16000);
  blocked.hit(46, 16000);
  blocked.run(16000, 2);  // Off accepted but next On refused
  blocked.run(26000);
  assert((blocked.sent == std::vector<Packet>{on(40), off(40), on(45), off(45)}));
  assert(blocked.output.expired == 2);

  Port reset;
  reset.hit(40, 0);
  reset.run(0);
  reset.hit(41, 100);
  reset.run(100, 0);
  ++reset.epoch;
  reset.hit(42, 200);
  reset.run(200);
  assert((reset.sent == std::vector<Packet>{on(40), off(40), on(42)}));
  reset.hit(43, 300);
  reset.run(300, 0);
  reset.hit(44, 400);
  reset.run(400, 0, false);
  reset.run(500);
  assert(reset.sent.size() == 3 && reset.output.expired == 0);
}
