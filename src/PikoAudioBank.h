#pragma once

#include <stdbool.h>
#include <stdint.h>

static constexpr uint32_t PIKO_BANK_MAGIC = 0x4f4b4950u;  // "PIKO"
#if PIKO_CLEAN_AUDIO
static constexpr uint32_t PIKO_BANK_VERSION = 3u;
static constexpr uint32_t PIKO_BANK_SAMPLE_RATE = 22050u;
static constexpr uint32_t PIKO_BANK_FRAME_BYTES = 2u;
#else
static constexpr uint32_t PIKO_BANK_VERSION = 2u;
static constexpr uint32_t PIKO_BANK_SAMPLE_RATE = 24000u;
static constexpr uint32_t PIKO_BANK_FRAME_BYTES = 1u;
#endif
static constexpr uint32_t PIKO_BANK_HEADER_SIZE = 12288u;
static constexpr uint32_t PIKO_BANK_MAX_SAMPLES = 128u;
static constexpr uint32_t PIKO_FLASH_SECTOR_SIZE = 4096u;

#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (16u * 1024u * 1024u)
#endif

#ifndef PIKO_FIRMWARE_RESERVE
#define PIKO_FIRMWARE_RESERVE (512u * 1024u)
#endif

static constexpr uint32_t PIKO_COMPILED_FLASH_TOTAL_BYTES =
    static_cast<uint32_t>(PICO_FLASH_SIZE_BYTES);
static constexpr uint32_t PIKO_SETTINGS_FLASH_OFFSET =
    PIKO_FIRMWARE_RESERVE - PIKO_FLASH_SECTOR_SIZE;
static constexpr uint32_t PIKO_AUDIO_FLASH_OFFSET = PIKO_FIRMWARE_RESERVE;

struct PikoAudioSample {
  uint32_t offset;
  uint32_t frame_count;
  uint16_t source_bpm;
  uint16_t beat_count;
  uint8_t peak;
  uint8_t flags;
  char name[48];
};

struct PikoBankSampleRecord {
  uint32_t offset;
  uint32_t frame_count;
  uint16_t source_bpm;
  uint16_t beat_count;
  uint8_t peak;
  uint8_t flags;
  char name[48];
};

struct PikoBankHeader {
  uint32_t magic;
  uint32_t version;
  uint32_t header_size;
  uint32_t sample_rate;
  uint32_t sample_count;
  uint32_t audio_bytes;
  uint32_t capacity_bytes;
  uint32_t reserved0;
  PikoBankSampleRecord samples[PIKO_BANK_MAX_SAMPLES];
};

static_assert(sizeof(PikoBankSampleRecord) == 64u,
              "Pikocore bank sample records must stay 64 bytes");
static_assert(sizeof(PikoBankHeader) <= PIKO_BANK_HEADER_SIZE,
              "Pikocore bank header must fit in the reserved header space");
static_assert(PIKO_BANK_HEADER_SIZE % PIKO_FLASH_SECTOR_SIZE == 0u,
              "Pikocore bank header must stay flash-sector aligned");
static_assert(PIKO_FIRMWARE_RESERVE >= 2u * PIKO_FLASH_SECTOR_SIZE,
              "Firmware reserve must leave room for settings and audio header");

// Offsets and capacities are bytes; frame_count is mono audio frames.
// Divide the remaining bytes instead of multiplying an untrusted frame_count.
inline bool piko_bank_record_valid(const PikoBankSampleRecord& record,
                                   uint32_t audio_bytes) {
  return record.frame_count != 0 && record.source_bpm != 0 &&
         record.beat_count != 0 && record.offset % PIKO_BANK_FRAME_BYTES == 0 &&
         record.offset <= audio_bytes &&
         record.frame_count <= (audio_bytes - record.offset) / PIKO_BANK_FRAME_BYTES;
}

inline bool piko_bank_header_valid(const PikoBankHeader& header, uint32_t capacity) {
  if (header.magic != PIKO_BANK_MAGIC || header.version != PIKO_BANK_VERSION ||
      header.header_size != PIKO_BANK_HEADER_SIZE ||
      header.sample_rate != PIKO_BANK_SAMPLE_RATE ||
      header.sample_count > PIKO_BANK_MAX_SAMPLES ||
      header.audio_bytes % PIKO_BANK_FRAME_BYTES != 0 ||
      header.audio_bytes > header.capacity_bytes ||
      header.capacity_bytes > capacity) return false;
  for (uint32_t i = 0; i < header.sample_count; ++i) {
    if (!piko_bank_record_valid(header.samples[i], header.audio_bytes)) return false;
  }
  return true;
}

inline int16_t piko_decode_pcm16_le(const uint8_t* bytes) {
  const int32_t value = static_cast<uint32_t>(bytes[0]) |
                        (static_cast<uint32_t>(bytes[1]) << 8);
  return static_cast<int16_t>(value >= 32768 ? value - 65536 : value);
}

// sample must come from a validated header. Keep the end check here so host
// tests exercise the exact frame addressing used for flash playback.
inline int16_t piko_bank_pcm_read(const uint8_t* audio,
                                  const PikoAudioSample& sample, uint32_t frame) {
  if (frame >= sample.frame_count) return 0;
  const uint32_t offset = sample.offset + frame * PIKO_BANK_FRAME_BYTES;
#if PIKO_CLEAN_AUDIO
  return piko_decode_pcm16_le(audio + offset);
#else
  return (static_cast<int32_t>(audio[offset]) - 128) * 256;
#endif
}

void piko_audio_bank_init();
void piko_audio_bank_rescan();
bool piko_audio_bank_valid();
bool piko_audio_bank_mutating();
void piko_audio_bank_set_mutating(bool mutating);
uint32_t piko_flash_write_begin();
void piko_flash_write_end(uint32_t interrupt_state);
uint32_t piko_audio_sample_count();
uint32_t piko_audio_audio_bytes();
uint32_t piko_audio_capacity_bytes();
uint32_t piko_flash_total_bytes();
uint32_t piko_audio_flash_offset();
uint32_t piko_settings_flash_offset();
const PikoAudioSample& piko_audio_sample(uint32_t index);
uint8_t piko_audio_read_byte(uint32_t offset);

uint8_t piko_raw_val(uint32_t sample_index, uint32_t frame_index);
int16_t piko_pcm_val(uint32_t sample_index, uint32_t frame_index);
uint32_t piko_raw_len(uint32_t sample_index);
uint32_t piko_raw_beats(uint32_t sample_index);
