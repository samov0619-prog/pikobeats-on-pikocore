#include "PikoAudioBank.h"
#include "PikoPcm.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <vector>

namespace {

void check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

PikoBankHeader valid_header() {
  PikoBankHeader h{};
  h.magic = PIKO_BANK_MAGIC;
  h.version = PIKO_BANK_VERSION;
  h.header_size = PIKO_BANK_HEADER_SIZE;
  h.sample_rate = PIKO_BANK_SAMPLE_RATE;
  h.sample_count = 1;
  h.audio_bytes = 4 * PIKO_BANK_FRAME_BYTES;
  h.capacity_bytes = 1024;
  h.samples[0] = {0, 4, 170, 8, 255, 0, "test"};
  return h;
}

void validation() {
  auto h = valid_header();
  check(piko_bank_header_valid(h, 1024), "valid bank");
  check(!piko_bank_header_valid(h, 1023), "declared capacity exceeds board");
  h.capacity_bytes = h.audio_bytes - 1;
  check(!piko_bank_header_valid(h, 1024), "audio exceeds declared capacity");
  h = valid_header();
  h.version = PIKO_BANK_VERSION == 3 ? 2 : 3;
  check(!piko_bank_header_valid(h, 1024), "incompatible version");
  h = valid_header();
  h.sample_rate++;
  check(!piko_bank_header_valid(h, 1024), "incorrect sample rate");
  h = valid_header();
  h.header_size = 4096;
  check(!piko_bank_header_valid(h, 1024), "old header size");
  h = valid_header();
  h.magic = 0;
  check(!piko_bank_header_valid(h, 1024), "incorrect magic");
  h = valid_header();
  h.sample_count = 129;
  check(!piko_bank_header_valid(h, 1024), "record overflow");
  h = valid_header();
  h.samples[0].frame_count = 0xffffffff;
  check(!piko_bank_header_valid(h, 1024), "frame size cannot overflow to fit");
  h = valid_header();
  h.samples[0].offset = 0xfffffffe;
  check(!piko_bank_header_valid(h, 1024), "offset beyond audio");
  h = valid_header();
  h.samples[0].offset = h.audio_bytes;
  check(!piko_bank_header_valid(h, 1024), "no frames after audio end");
  h = valid_header();
  h.samples[0].frame_count = 0;
  check(!piko_bank_header_valid(h, 1024), "empty sample");
  h = valid_header();
  h.samples[0].source_bpm = 0;
  check(!piko_bank_header_valid(h, 1024), "invalid BPM");
  h = valid_header();
  h.samples[0].beat_count = 0;
  check(!piko_bank_header_valid(h, 1024), "invalid beat count");
#if PIKO_CLEAN_AUDIO
  h = valid_header();
  h.samples[0].offset = 1;
  h.samples[0].frame_count = 1;
  check(!piko_bank_header_valid(h, 1024), "unaligned PCM16 sample");
  h = valid_header();
  h.audio_bytes--;
  check(!piko_bank_header_valid(h, 1024), "odd PCM16 audio size");
#endif
  h = valid_header();
  h.sample_count = 0;
  h.audio_bytes = 0;
  h.capacity_bytes = 0;
  check(piko_bank_header_valid(h, 0), "empty bank");
  h = valid_header();
  h.sample_count = 128;
  for (auto& sample : h.samples) sample = h.samples[0];
  check(piko_bank_header_valid(h, 1024), "maximum sample count");
}

void reads() {
  for (int32_t expected = -32768; expected <= 32767; ++expected) {
    const uint16_t bits = static_cast<uint16_t>(expected);
    const uint8_t bytes[] = {static_cast<uint8_t>(bits), static_cast<uint8_t>(bits >> 8)};
    check(piko_decode_pcm16_le(bytes) == expected, "all PCM16 levels decode exactly");
  }
  const uint8_t audio[] = {0, 128, 255, 255, 0, 0, 1, 0, 255, 127};
  const PikoAudioSample sample = {2, 4, 170, 8, 255, 0, "offset"};
#if PIKO_CLEAN_AUDIO
  const int16_t expected[] = {-1, 0, 1, 32767};
#else
  const int16_t expected[] = {32512, 32512, -32768, -32768};
#endif
  for (uint32_t i = 0; i < 4; ++i)
    check(piko_bank_pcm_read(audio, sample, i) == expected[i], "byte offset vs frame address");
  check(piko_bank_pcm_read(audio, sample, 4) == 0, "end is silence, not wraparound");
  check(piko_bank_pcm_read(audio, sample, 0xffffffff) == 0, "invalid frame is silence");
}

// Optional cross-language test: stdin is a real bank built by web/src/bank.ts,
// containing one ascending ramp (every PCM16 level, or every PCM8 byte).
void web_fixture() {
  std::vector<uint8_t> blob((std::istreambuf_iterator<char>(std::cin)), {});
  check(blob.size() >= PIKO_BANK_HEADER_SIZE, "web fixture header exists");
  PikoBankHeader h;
  std::memcpy(&h, blob.data(), sizeof(h));
  check(piko_bank_header_valid(h, h.capacity_bytes), "firmware accepts web header");
  check(blob.size() == PIKO_BANK_HEADER_SIZE + h.audio_bytes, "web fixture length");
  const uint32_t frames = PIKO_CLEAN_AUDIO ? 65536 : 256;
  check(h.sample_count == 1 && h.samples[0].frame_count == frames, "web fixture frame count");
  const auto& r = h.samples[0];
  const PikoAudioSample sample = {r.offset, r.frame_count, r.source_bpm,
                                 r.beat_count, r.peak, r.flags, "fixture"};
  struct Bank {
    const uint8_t* audio;
    const PikoAudioSample& sample;
    uint32_t count() const { return 1; }
    uint32_t length(uint16_t) const { return sample.frame_count; }
    int16_t read(uint16_t, uint32_t frame) const {
      return piko_bank_pcm_read(audio, sample, frame);
    }
  };
  const Bank bank{blob.data() + PIKO_BANK_HEADER_SIZE, sample};
  piko_pcm::Voice voices[1] = {{0, 1000, 0, 4096, true}};
  for (uint32_t i = 0; i < frames; ++i) {
    const int32_t expected = PIKO_CLEAN_AUDIO ? static_cast<int32_t>(i) - 32768
                                            : (static_cast<int32_t>(i) - 128) * 256;
    check(piko_pcm::render_mix(voices, bank, 1024) == expected, "web PCM -> firmware reader -> mixer");
  }
  check(!voices[0].isPlaying, "web fixture stops at last frame");
}

}  // namespace

int main(int argc, char** argv) {
  validation();
  reads();
  if (argc == 2 && std::strcmp(argv[1], "--stdin") == 0) web_fixture();
  std::printf("PASS: bank v%u validation and PCM reads\n", PIKO_BANK_VERSION);
}
