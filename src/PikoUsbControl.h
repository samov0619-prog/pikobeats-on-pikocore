#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "PikoPcm.h"
#include "doth/drumpatterns.h"

namespace piko_control {
constexpr uint16_t keep = 0xffff;
constexpr size_t tracks = piko_pcm::kMaxVoices;

struct Request {
  uint16_t target = 0;  // 0 = all, 1..8 = one track
  uint16_t sample = keep, pattern = keep, phase = keep, pitch = keep, level = keep;
  uint16_t bpm = keep, master = keep;
};

struct Snapshot {
  uint16_t count, bpm, master;
  struct Track {
    uint16_t sample, pattern, phase, pitch, level;
  } track[tracks];
};

// Lowercase hex cannot become an uppercase bank/boot command if a transfer
// times out halfway through. Require the complete frame before publishing.
constexpr size_t payload_size = 8 * 4 + 1;
inline bool decode(const uint8_t (&data)[payload_size], Request& out) {
  if (data[payload_size - 1] != '\n') return false;
  uint16_t fields[8]{};
  size_t i = 0;
  for (auto& field : fields) {
    for (int digit = 0; digit < 4; ++digit) {
      const uint8_t c = data[i++];
      if (c >= '0' && c <= '9') field = field * 16 + c - '0';
      else if (c >= 'a' && c <= 'f') field = field * 16 + c - 'a' + 10;
      else return false;
    }
  }
  out = {fields[0], fields[1], fields[2], fields[3], fields[4], fields[5], fields[6], fields[7]};
  return true;
}

// Only core 0 touches the live voices. Check the entire request before the
// first edit; no render can intervene between tracks or during the snapshot.
template <typename Track>
bool apply(const Request& r, uint16_t count, bool external, uint16_t& bpm, uint16_t& master,
           piko_pcm::Voice (&voices)[tracks], Track (&patterns)[tracks], Snapshot& result) {
  if (r.target > tracks || (r.sample != keep && r.sample >= count) ||
      (r.pattern != keep && r.pattern >= NUMPATTERNS) ||
      (r.phase != keep && r.phase >= 64) ||
      (r.pitch != keep && (r.pitch < 2048 || r.pitch > 8192)) ||
      (r.level != keep && r.level > piko_pcm::kLevelOne) ||
      (r.bpm != keep && (external || r.bpm < 50 || r.bpm > 305)) ||
      (r.master != keep && r.master > piko_pcm::kMasterOne)) return false;

  if (r.bpm != keep) bpm = r.bpm;
  if (r.master != keep) master = r.master;
  result.count = count;
  result.bpm = bpm;
  result.master = master;
  for (size_t i = 0; i < tracks; ++i) {
    auto& v = voices[i];
    auto& t = patterns[i];
    if (r.target == 0 || r.target == i + 1) {
      if (r.sample != keep) v.sample = r.sample;
      if (r.pattern != keep) {
        t.pattern_idx = r.pattern;
        t.trigger = drumpatterns[r.pattern];
        t.phase = 0;
      }
      if (r.phase != keep) t.phase = r.phase;
      if (r.pitch != keep) v.sampleincrement = r.pitch;
      if (r.level != keep) v.level = r.level;
    }
    result.track[i] = {v.sample, t.pattern_idx, t.phase, v.sampleincrement, v.level};
  }
  return true;
}

using Reply = char[288];  // 43 uint16 values with spaces, prefix, newline and NUL
inline size_t format(const Snapshot& s, Reply& text) {
  int used = snprintf(text, sizeof(text), "CTRL1 %u %u %u", s.count, s.bpm, s.master);
  for (const auto& t : s.track) {
    if (used < 0 || static_cast<size_t>(used) >= sizeof(text)) return 0;
    const int n = snprintf(text + used, sizeof(text) - used, " %u %u %u %u %u",
                           t.sample, t.pattern, t.phase, t.pitch, t.level);
    if (n < 0) return 0;
    used += n;
  }
  if (static_cast<size_t>(used) >= sizeof(text)) return 0;
  text[used++] = '\n';
  return used;
}

// One synchronous CDC client. Release/acquire transfers ownership of both
// buffers; the USB core continues servicing TinyUSB while awaiting a reply.
struct Mailbox {
  Request request;
  Snapshot result;
  uint32_t deadline_us = 0;
  bool accepted = false;
  bool pending = false;
  bool waiting() const { return __atomic_load_n(&pending, __ATOMIC_ACQUIRE); }
  void publish(bool value) { __atomic_store_n(&pending, value, __ATOMIC_RELEASE); }
};
inline Mailbox box;
}  // namespace piko_control
