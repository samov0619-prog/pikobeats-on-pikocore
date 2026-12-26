#include "PikoSampleManager.h"

#include <stdio.h>
#include <string.h>

#include "PikoAudioBank.h"
#include "PikoAudioOutput.h"
#if PIKO_USB_CONTROL
#include "PikoUsbControl.h"
#endif
#include "hardware/flash.h"
#include "pico/bootrom.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "tusb.h"
#if PIKO_CLEAN_AUDIO
#include "pico/util/queue.h"
#include "PikoSequencer.h"
#endif

void do_stop_everything();
void do_start_everything();
bool piko_clock_input_ittybittymidi();
bool piko_set_clock_input_ittybittymidi(bool enabled);
#if PIKO_CLEAN_AUDIO
piko_sequence::Stats piko_sequence_stats();
#endif

extern "C" void tud_cdc_line_coding_cb(uint8_t itf,
                                       cdc_line_coding_t const* line_coding) {
  if (itf == 0 && line_coding != nullptr && line_coding->bit_rate == 1200) {
    reset_usb_boot(0, 0);
  }
}

#ifndef XIP_BASE
#define XIP_BASE 0x10000000u
#endif

namespace {

static constexpr uint32_t kFlashSectorSize = 4096u;
static constexpr uint32_t kFlashPageSize = 256u;
static constexpr uint32_t kReadChunkSize = 1024u;
static constexpr uint8_t kReadAck = 'A';
static constexpr uint32_t kReadTimeoutMs = 15000u;
static constexpr uint32_t kWriteTimeoutMs = 5000u;
static constexpr uint8_t kCdcInterface = 0;
static constexpr uint32_t kCdcPacketBytes = 64u;
static constexpr uint32_t kCdcSmallWriteThreshold = 512u;

uint8_t header_staging[PIKO_BANK_HEADER_SIZE] __attribute__((aligned(4)));
uint8_t page_buf[kFlashPageSize] __attribute__((aligned(4)));
volatile bool command_interface_ready = false;

#if PIKO_CLEAN_AUDIO
struct MidiHit { uint8_t note; uint8_t velocity; uint32_t epoch; };
queue_t midi_hits;
uint32_t midi_dropped = 0;
int16_t last_midi_note = -1;
MidiHit pending_midi{};
bool have_pending_midi = false;

void service_midi() {
  if (!tud_midi_mounted()) {
    // Do not play historical drum hits on a later USB connection.
    while (queue_try_remove(&midi_hits, &pending_midi)) {}
    have_pending_midi = false;
    last_midi_note = -1;
    return;
  }
  for (uint8_t sent = 0; sent < 16; ++sent) {
    if (!have_pending_midi) have_pending_midi = queue_try_remove(&midi_hits, &pending_midi);
    if (!have_pending_midi) return;
    if (pending_midi.epoch == 0 ||
        pending_midi.epoch != piko_audio_output_running_epoch()) {
      have_pending_midi = false;
      continue;  // flash/underrun invalidates old queued hits as well as alarms
    }
    // Retry endpoint backpressure without waiting in an audio/timing IRQ.
    // Drain a chord together, rather than adding one UI-loop wait per note.
    if (last_midi_note >= 0) {
      const uint8_t off[] = {0x08, 0x80, static_cast<uint8_t>(last_midi_note), 0};
      if (!tud_midi_packet_write(off)) return;
      last_midi_note = -1;
    }
    const uint8_t on[] = {0x09, 0x90, pending_midi.note, pending_midi.velocity};
    if (!tud_midi_packet_write(on)) return;
    last_midi_note = pending_midi.note;
    have_pending_midi = false;
  }
}
#endif

struct ScopedPlaybackMute {
  ScopedPlaybackMute() {
    piko_audio_bank_set_mutating(true);
  }

  ~ScopedPlaybackMute() {
    piko_audio_bank_set_mutating(false);
  }
};

void service_usb() {
  tud_task();
#if PIKO_CLEAN_AUDIO
  service_midi();
#endif
}

bool serial_connected() {
  return tud_ready() && tud_cdc_n_connected(kCdcInterface);
}

int read_byte_timeout(uint32_t timeout_ms) {
  const absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
  while (!time_reached(deadline)) {
    service_usb();
    if (!serial_connected()) {
      return PICO_ERROR_TIMEOUT;
    }
    if (tud_cdc_n_available(kCdcInterface) > 0) {
      uint8_t value = 0;
      if (tud_cdc_n_read(kCdcInterface, &value, 1) == 1) {
        return value;
      }
    }
    sleep_us(100);
  }
  return PICO_ERROR_TIMEOUT;
}

bool read_exact(uint8_t* dst, uint32_t len, uint32_t timeout_ms) {
  for (uint32_t i = 0; i < len; ++i) {
    const int value = read_byte_timeout(timeout_ms);
    if (value == PICO_ERROR_TIMEOUT) {
      return false;
    }
    dst[i] = static_cast<uint8_t>(value);
  }
  return true;
}

void write_bytes(const void* data, uint32_t len) {
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  uint32_t sent = 0;
  while (sent < len) {
    service_usb();
    if (!serial_connected()) {
      return;
    }

    const uint32_t available = tud_cdc_n_write_available(kCdcInterface);
    if (available == 0) {
      tud_cdc_n_write_flush(kCdcInterface);
      sleep_us(100);
      continue;
    }

    const uint32_t limit =
        len <= kCdcSmallWriteThreshold && available > kCdcPacketBytes
            ? kCdcPacketBytes
            : available;
    const uint32_t remaining = len - sent;
    const uint32_t chunk = remaining < limit ? remaining : limit;
    const uint32_t written = tud_cdc_n_write(kCdcInterface, bytes + sent, chunk);
    if (written == 0) {
      sleep_us(100);
      continue;
    }
    sent += written;
    tud_cdc_n_write_flush(kCdcInterface);
    service_usb();
    if (len <= kCdcSmallWriteThreshold) {
      sleep_us(100);
    }
  }
}

void write_u32(uint32_t value) {
  write_bytes(&value, sizeof(value));
}

void write_str(const char* text) {
  write_bytes(text, static_cast<uint32_t>(strlen(text)));
}

void flush_serial() {
  tud_cdc_n_write_flush(kCdcInterface);
  for (uint8_t i = 0; i < 4; ++i) {
    service_usb();
    sleep_us(50);
  }
}

void send_sync() {
  write_str("SYNC\n");
  flush_serial();
}

[[noreturn]] void handle_bootloader_reset() {
  do_stop_everything();
  write_str("OK\n");
  flush_serial();
  sleep_ms(100);
  reset_usb_boot(0, 0);
  while (true) {
    tight_loop_contents();
  }
}

bool validate_header(const PikoBankHeader& header, uint32_t total_len) {
  if (total_len < PIKO_BANK_HEADER_SIZE) {
    return false;
  }
  const uint32_t audio_bytes = total_len - PIKO_BANK_HEADER_SIZE;
  return header.audio_bytes == audio_bytes &&
         piko_bank_header_valid(header, piko_audio_capacity_bytes());
}

void handle_info() {
  char info[256];
  uint32_t used = 0;
  int n = snprintf(info + used, sizeof(info) - used,
                   "PIKO1 FW 2.2 F %lu R %lu S %lu A %lu C %lu U %lu SR %lu N %lu CLOCK_INPUT %s PROTO 1 BANK_VERSION %lu BANK_HEADER_SIZE %lu BANK_MAX_SAMPLES %lu\nEND\n",
                   static_cast<unsigned long>(piko_flash_total_bytes()),
                   static_cast<unsigned long>(PIKO_FIRMWARE_RESERVE),
                   static_cast<unsigned long>(piko_settings_flash_offset()),
                   static_cast<unsigned long>(piko_audio_flash_offset()),
                   static_cast<unsigned long>(piko_audio_capacity_bytes()),
                   static_cast<unsigned long>(piko_audio_audio_bytes()),
                   static_cast<unsigned long>(PIKO_BANK_SAMPLE_RATE),
                   static_cast<unsigned long>(piko_audio_sample_count()),
                   piko_clock_input_ittybittymidi() ? "MIDI" : "CLOCK",
                   static_cast<unsigned long>(PIKO_BANK_VERSION),
                   static_cast<unsigned long>(PIKO_BANK_HEADER_SIZE),
                   static_cast<unsigned long>(PIKO_BANK_MAX_SAMPLES));
  if (n < 0 || static_cast<uint32_t>(n) >= sizeof(info) - used) {
    return;
  }
  used += static_cast<uint32_t>(n);

  write_u32(used);
  write_bytes(info, used);
  flush_serial();
}

#if PIKO_USB_CONTROL
void handle_control(bool edit) {
  auto& box = piko_control::box;
  piko_control::Request request;
  if (edit) {
    uint8_t data[piko_control::payload_size];
    if (!read_exact(data, sizeof(data), 100) || !piko_control::decode(data, request) ||
        piko_audio_output_running_epoch() == 0) {
      write_str("ERR\n");
      return;
    }
  }
  if (box.waiting()) {
    write_str("ERR\n");
    return;
  }
  box.request = request;
  box.deadline_us = time_us_32() + 250000;
  box.publish(true);
  while (box.waiting()) {
    if (static_cast<int32_t>(time_us_32() - box.deadline_us) >= 0) {
      write_str("TIMEOUT\n");
      return;  // core 0 still owns the slot until it acknowledges the request
    }
    service_usb();
    sleep_us(100);
  }
  if (!box.accepted) {
    write_str("ERR\n");
    return;
  }
  piko_control::Reply text;
  const size_t size = piko_control::format(box.result, text);
  if (size) write_bytes(text, size);
  else write_str("ERR\n");
  flush_serial();
}
#endif

void handle_audio_stats() {
#if PIKO_CLEAN_AUDIO
  const auto s = piko_audio_output_stats();
  const auto q = piko_sequence_stats();
  char text[640];
  const int count = snprintf(text, sizeof(text),
      "AUDIO DMA SR_MILLIHZ %lu PWM_HZ %lu BLOCK_FRAMES %u BLOCK_US %lu "
      "BLOCKS %lu UNDERRUNS %lu MAX_RENDER_US %lu MIN_REMAINING_US %lu "
      "PAUSES %lu LATENCY_FRAMES %lu MAX_IRQ_US %lu MAX_SERVICE_DELAY_US %lu "
      "INPUT_DROPPED %lu LATE_EVENTS %lu MAX_LATE_US %lu OUTPUT_DROPPED %lu MAX_OUTPUT_LATE_US %lu MIDI_DROPPED %lu\n",
      static_cast<unsigned long>(s.sample_rate_millihz),
      static_cast<unsigned long>(s.pwm_hz), static_cast<unsigned>(PIKO_AUDIO_BLOCK_FRAMES),
      static_cast<unsigned long>(s.block_us), static_cast<unsigned long>(s.blocks),
      static_cast<unsigned long>(s.underruns), static_cast<unsigned long>(s.max_render_us),
      static_cast<unsigned long>(s.min_remaining_us), static_cast<unsigned long>(s.pauses),
      static_cast<unsigned long>(s.latency_frames),
      static_cast<unsigned long>(s.max_irq_us),
      static_cast<unsigned long>(s.max_service_delay_us),
      static_cast<unsigned long>(q.input_dropped),
      static_cast<unsigned long>(q.late_events),
      static_cast<unsigned long>(q.max_late_us),
      static_cast<unsigned long>(q.output_dropped),
      static_cast<unsigned long>(q.max_output_late_us),
      static_cast<unsigned long>(__atomic_load_n(&midi_dropped, __ATOMIC_RELAXED)));
  if (count > 0 && static_cast<size_t>(count) < sizeof(text)) write_bytes(text, count);
#else
  write_str("AUDIO LEGACY\n");
#endif
  flush_serial();
}

void handle_read() {
  if (!piko_audio_bank_valid()) {
    write_u32(0);
    flush_serial();
    return;
  }

  const uint32_t total_len = PIKO_BANK_HEADER_SIZE + piko_audio_audio_bytes();
  ScopedPlaybackMute playback_mute;
  write_u32(total_len);
  flush_serial();
  const uint8_t* src =
      reinterpret_cast<const uint8_t*>(XIP_BASE + PIKO_AUDIO_FLASH_OFFSET);

  uint32_t sent = 0;
  while (sent < total_len) {
    const uint32_t chunk =
        total_len - sent < kReadChunkSize ? total_len - sent : kReadChunkSize;
    write_bytes(src + sent, chunk);
    flush_serial();
    const int ack = read_byte_timeout(kReadTimeoutMs);
    if (ack != kReadAck) {
      send_sync();
      return;
    }
    sent += chunk;
  }
  write_str("DONE\n");
  flush_serial();
}

void erase_bank_header() {
  piko_audio_bank_set_mutating(true);
  const uint32_t interrupt_state = piko_flash_write_begin();
  flash_range_erase(PIKO_AUDIO_FLASH_OFFSET, PIKO_BANK_HEADER_SIZE);
  piko_flash_write_end(interrupt_state);
  piko_audio_bank_rescan();
  piko_audio_bank_set_mutating(false);
}

void drain_rejected_write(uint32_t remaining) {
  while (remaining > 0) {
    uint8_t scratch[32];
    const uint32_t chunk = remaining < sizeof(scratch) ? remaining : sizeof(scratch);
    if (!read_exact(scratch, chunk, kWriteTimeoutMs)) {
      return;
    }
    remaining -= chunk;
  }
}

void handle_write() {
  uint8_t len_buf[4];
  if (!read_exact(len_buf, sizeof(len_buf), kWriteTimeoutMs)) {
    write_str("TIMEOUT\n");
    flush_serial();
    return;
  }
  uint32_t total_len = 0;
  memcpy(&total_len, len_buf, sizeof(total_len));

  if (total_len < PIKO_BANK_HEADER_SIZE ||
      total_len > PIKO_BANK_HEADER_SIZE + piko_audio_capacity_bytes()) {
    write_str("ERR\n");
    flush_serial();
    drain_rejected_write(total_len);
    return;
  }

  write_str("OK\n");
  flush_serial();

  if (!read_exact(header_staging, PIKO_BANK_HEADER_SIZE, kWriteTimeoutMs)) {
    write_str("TIMEOUT\n");
    flush_serial();
    return;
  }

  const PikoBankHeader* header =
      reinterpret_cast<const PikoBankHeader*>(header_staging);
  if (!validate_header(*header, total_len)) {
    write_str("ERR\n");
    flush_serial();
    drain_rejected_write(total_len - PIKO_BANK_HEADER_SIZE);
    return;
  }

  piko_audio_bank_set_mutating(true);

  {
    const uint32_t interrupt_state = piko_flash_write_begin();
    flash_range_erase(PIKO_AUDIO_FLASH_OFFSET, PIKO_BANK_HEADER_SIZE);
    piko_flash_write_end(interrupt_state);
  }

  uint32_t bytes_written = PIKO_BANK_HEADER_SIZE;
  uint32_t audio_flash_off = PIKO_AUDIO_FLASH_OFFSET + PIKO_BANK_HEADER_SIZE;
  uint32_t next_erase = audio_flash_off;

  while (bytes_written < total_len) {
    const uint32_t remaining = total_len - bytes_written;
    const uint32_t page_fill = remaining < kFlashPageSize ? remaining : kFlashPageSize;
    memset(page_buf, 0xff, sizeof(page_buf));
    if (!read_exact(page_buf, page_fill, kWriteTimeoutMs)) {
      piko_audio_bank_rescan();
      piko_audio_bank_set_mutating(false);
      write_str("TIMEOUT\n");
      flush_serial();
      return;
    }

    const uint32_t page_off = audio_flash_off + (bytes_written - PIKO_BANK_HEADER_SIZE);
    if (page_off >= next_erase) {
      const uint32_t interrupt_state = piko_flash_write_begin();
      flash_range_erase(next_erase, kFlashSectorSize);
      piko_flash_write_end(interrupt_state);
      next_erase += kFlashSectorSize;
    }
    const uint32_t interrupt_state = piko_flash_write_begin();
    flash_range_program(page_off, page_buf, sizeof(page_buf));
    piko_flash_write_end(interrupt_state);
    bytes_written += page_fill;
  }

  memset(page_buf, 0xff, sizeof(page_buf));
  for (uint32_t offset = 0; offset < PIKO_BANK_HEADER_SIZE; offset += kFlashPageSize) {
    memcpy(page_buf, header_staging + offset, kFlashPageSize);
    const uint32_t interrupt_state = piko_flash_write_begin();
    flash_range_program(PIKO_AUDIO_FLASH_OFFSET + offset, page_buf, sizeof(page_buf));
    piko_flash_write_end(interrupt_state);
  }

  piko_audio_bank_rescan();
  piko_audio_bank_set_mutating(false);
  write_str("OK\n");
  flush_serial();
}

void handle_clock_input_mode() {
  const int value = read_byte_timeout(kWriteTimeoutMs);
  if (value == PICO_ERROR_TIMEOUT || (value != 0 && value != 1)) {
    write_str("ERR\n");
    flush_serial();
    return;
  }
  if (!piko_set_clock_input_ittybittymidi(value == 1)) {
    write_str("ERR\n");
    flush_serial();
    return;
  }
  write_str("OK\n");
  flush_serial();
}

}  // namespace

#if PIKO_CLEAN_AUDIO
void piko_sample_manager_init_midi() {
  queue_init(&midi_hits, sizeof(MidiHit), 128);
}

void piko_sample_manager_midi_note(uint8_t note, uint8_t velocity) {
  const MidiHit hit{note, velocity, piko_audio_output_running_epoch()};
  if (hit.epoch == 0) return;
  if (!queue_try_add(&midi_hits, &hit)) __atomic_fetch_add(&midi_dropped, 1, __ATOMIC_RELAXED);
}
#endif

void piko_sample_manager_set_ready() {
  __asm volatile("dmb" ::: "memory");
  command_interface_ready = true;
}

void piko_sample_manager_core() {
  multicore_lockout_victim_init();
  while (true) {
    service_usb();
    if (!serial_connected()) {
#if PIKO_CLEAN_AUDIO
      sleep_us(tud_midi_mounted() ? 50 : 1000);
#else
      sleep_ms(1);
#endif
      continue;
    }
    if (!command_interface_ready) {
      sleep_ms(1);
      continue;
    }

    const int value = read_byte_timeout(1);
    if (value == PICO_ERROR_TIMEOUT) {
      continue;
    }

    switch (value & 0xff) {
#if PIKO_USB_CONTROL
      case '?':
      case '!':
        handle_control(value == '!');
        break;
#endif
      case 'X':
        send_sync();
        break;
      case 'I':
        handle_info();
        break;
      case 'D':
        handle_audio_stats();
        break;
      case 'R':
        handle_read();
        break;
      case 'W':
        handle_write();
        break;
      case 'E':
        erase_bank_header();
        write_str("OK\n");
        flush_serial();
        break;
      case 'S':
        do_stop_everything();
        write_str("OK\n");
        flush_serial();
        break;
      case 'B':
        do_stop_everything();
        handle_info();
        do_start_everything();
        break;
      case 'C':
        handle_clock_input_mode();
        break;
      case 'U':
        handle_bootloader_reset();
        break;
      default:
        break;
    }
  }
}
