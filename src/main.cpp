// Pikobeats-on-pikocore
// =====================
// Rich Heslip's "PikoBeats" 8-voice one-shot drum machine (github.com/rheslip/PikoBeats,
// MIT) rebuilt on the *official* pikocore C++/Pico-SDK base (github.com/schollz/pikocore).
//
// FAITHFUL to PikoBeats:
//   - 8 voices, one-shot sample playback, 8 independent 16-step trigger sequencers
//   - the original 54-pattern table (drumpatterns.h), MSB-first, ordered by density
//   - real SHIFT button (USR, GPIO 24) with the original pot layout (see CONTROLS)
//   - level 0..1000, pitch -1..+1 octave, BPM 50..305 with binary LED readout
//   - the original interpolating mixer loudness, step clock OUT on GPIO 21
//
// TIMING BACKENDS:
//   - legacy: 248 MHz / PWM wrap=250 / clkdiv=1 -> PWM IRQ ~988 kHz
//   - experimental clean: 133 MHz, PWM-paced DMA, two carrier periods per PCM frame
//   - SYNC IN: legacy empirical formula; clean microsecond clock intervals
//   - SYNC OUT: legacy TriggerOut; clean 10 ms deadline on TRIGO_PIN(21)
//   - PikoAudioBank/PikoSampleManager as the drum kit (USB-loadable, up to 128 samples)
//
// Core: master volume, clock source and optional USB-MIDI OUT.
// Legacy only: effects and flash sessions.
//
// CONTROLS
//   Hold a track button (0..7) -> that track is selected; with it held:
//       knob0 = sample (drum)     knob1 = pattern      knob2 = rotation
//       Core: 16 whole-step positions; legacy: 64-phase groove shift.
//   Hold SHIFT (USR/GPIO24):
//       knob0 = BPM (LED readout)  knob1 = pitch(cur trk)  knob2 = level(cur trk)
//   SHIFT + button0 : knob0 = master vol
//   SHIFT + button1 : knob0 = clock source (internal/analog or GPIO MIDI-in)
//   LEDs: each LED i lights when track i triggers on the current step.

#include <stdio.h>
#include <stdlib.h>
#include <cmath>

#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "pico/binary_info.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "tusb.h"

#include "PikoAudioBank.h"
#include "PikoAudioOutput.h"
#include "PikoPcm.h"
#include "PikoSampleManager.h"
#include "PikoTiming.h"
#include "PikoSequencer.h"
#include "PikoSyncOutput.h"
#include "PikoLedReadout.h"
#if PIKO_USB_CONTROL
#include "PikoUsbControl.h"
#endif
#include "doth/button.h"
#if PIKO_CLEAN_AUDIO
#include "PikoCorePanel.h"
#else
#include "doth/delaytime.h"
#include "doth/distortion.h"
#include "doth/drumpatterns.h"
#include "doth/filter.h"
#endif
#include "doth/knob.h"
#include "doth/led.h"
#include "doth/ledarray.h"
#if !PIKO_CLEAN_AUDIO
#include "doth/midi_out.h"
#endif
#include "doth/onewiremidi.h"
#include "doth/runningavg.h"
#include "doth/trigger_out.h"

#if WS2812_ENABLED == 1
#include "doth/WS2812.hpp"
#endif

// ------------------------------------------------------------------ constants
#if PIKO_CLEAN_AUDIO
#define CLOCK_RATE 133000
#else
#define CLOCK_RATE 248000  // legacy sync calibration depends on this clock
#endif
#define NUM_BUTTONS 8
#define NUM_KNOBS 3
#define NUM_VOICES 8
#define NUM_STEPS 16
#define NUM_PHASES 64
#define PHASES_PER_STEP (NUM_PHASES / NUM_STEPS)
#define AUDIO_PIN 20
#define CLOCK_PIN 22   // sync IN  (also one-wire MIDI)
#define TRIGO_PIN 21   // sync OUT (PikoBeats CLOCKOUT)
#define SHIFT_PIN 24   // USR button on VCC-GND board (PikoBeats SHIFT)
#define MAIN_LOOP_HZ 4
#define MAIN_LOOP_DELAY 50
#define LEVEL_MAX 1000     // PikoBeats level range
#define MASTER_MAX 1024    // master volume (shift>>10)
#define PITCH_MIN 2048     // -1 octave
#define PITCH_NATIVE 4096
#define PITCH_MAX 8192     // +1 octave
#define BPM_MIN 50
#define BPM_MAX 305
#ifdef PICO_DEFAULT_LED_PIN
#define LED_PIN PICO_DEFAULT_LED_PIN
#endif

// PWM IRQ ~ 248MHz/(wrap+1=251) = 988047 Hz. Audio render every AUDIO_DIV-th IRQ
// -> ~24.1 kHz, decoupled from BPM (one-shots play at fixed pitch).
static constexpr uint32_t PWM_IRQ_HZ = 988047u;
static constexpr uint32_t AUDIO_DIV = 41u;
static constexpr uint64_t STEP_IRQ_NUM = (uint64_t)PWM_IRQ_HZ * 15ull;  // 16th = *60/4
#if !PIKO_CLEAN_AUDIO
static constexpr int64_t SHIFT_DOUBLE_TAP_US = 500000;
static constexpr int64_t HOLD_ACTION_US = 1000000;
static constexpr uint8_t FX_SEND_DEAD_ZONE = 8;
static constexpr int32_t FX_TAIL_GATE = 8;
static constexpr int32_t FX_LOWCUT_DEAD_ZONE = 9;

// ------------------------------------------------------------------ flash map
#define SAVE_BPM 0       // 2 bytes
#define SAVE_MASTER 2    // 1 byte (master>>3)
#define SAVE_FILTER 3    // 1 byte
#define SAVE_DIST 4      // 1 byte
#define SAVE_CLOCKMODE 5 // 1 byte
#define SAVE_FAT 6       // 1 byte
#define SAVE_TRACKS 16   // 8 * 7 = 56 -> 16..71
#define TRACK_STRIDE 7
#define TOFF_SAMPLE 0
#define TOFF_PATTERN 1
#define TOFF_PHASE 2
#define TOFF_LEVEL 3     // level>>2 (0..250)
#define TOFF_PITCH 4     // sampleincrement>>5 (64..256)
#define TOFF_REVERB 5
#define TOFF_DELAY 6
#define SAVE_FORMAT 80
#define SAVE_CHECKSUM 81
#define SAVE_MAGIC 252
#define SAVE_FORMAT_VERSION 3
#define SESSION_SLOT_COUNT NUM_VOICES
#define SESSION_META_PAGE 0
#define SESSION_SLOT_PAGE 1
#define META_MAGIC 0
#define META_VERSION 4
#define META_OCCUPIED 5
#define META_CHECKSUM 6

const uint8_t *flash_target_contents =
    (const uint8_t *)(XIP_BASE + PIKO_SETTINGS_FLASH_OFFSET);
uint8_t session_flash[FLASH_SECTOR_SIZE] = {};
uint8_t return_draft[FLASH_PAGE_SIZE] = {};
uint8_t save_source[FLASH_PAGE_SIZE] = {};
bool has_return_draft = false;
int8_t preview_slot = -1;

MidiOut *midiout;
#endif
#if !PIKO_CLEAN_AUDIO || PIKO_USB_MIDI_OUT
constexpr uint8_t midi_notes_set[NUM_VOICES] = {36, 38, 40, 41, 43, 45, 47, 48};
#endif

// ------------------------------------------------------------------ I/O
Button input_button[NUM_BUTTONS];
Button input_shift;
Knob input_knob[NUM_KNOBS];
LEDArray ledarray;
TriggerOut output_trigger;  // SYNC OUT
Onewiremidi *onewiremidi;

// ------------------------------------------------------------------ voices
#if PIKO_CLEAN_AUDIO
using voice_t = piko_pcm::Voice;
#else
struct voice_t {
  uint16_t sample;
  uint16_t level;            // 0..1000
  uint32_t sampleindex;      // 20:12 fixed point (legacy path)
  uint16_t sampleincrement;  // 1:12 fixed point (4096 = native)
  bool isPlaying;
};
#endif
voice_t voice[NUM_VOICES];

// ------------------------------------------------------------------ tracks
#if PIKO_CLEAN_AUDIO
using track_t = piko_panel::Track;
#else
struct track_t {
  uint8_t pattern_idx;
  uint8_t phase;     // 0..63; multiples of 4 are the original 16-step rotation
  uint16_t trigger;  // source 16-bit pattern (MSB-first)
  // Per-track sends for the shared FX bus. Session persistence is tested separately.
  uint8_t reverb_amount;
  uint8_t delay_amount;
};
#endif
track_t track[NUM_VOICES];
uint8_t current_track = 0;
uint8_t step = 0;
uint8_t substep = 0;

// ------------------------------------------------------------------ global fx
uint16_t master_volume = MASTER_MAX;
#if !PIKO_CLEAN_AUDIO
uint8_t filter_fc = LPF_MAX + 10;  // > LPF_MAX => bypassed
uint8_t filter_q = 0;
uint8_t distortion = 0;
uint8_t distortion_fat = 0;
// 8-bit transfer table for the distortion stage. The control loop rebuilds it
// whenever the knob, FAT or a session load changes the stage, so the audio IRQ
// only indexes it. The inactive table stays readable while the next one is
// being filled.
uint8_t distortion_curve[2][256] = {};
volatile uint8_t distortion_curve_active = 0;
uint16_t distortion_curve_source = 0xffff;
uint16_t distortion_makeup_q8 = 256;

// Three mutually different delays prevent a single metallic echo. The 250 Hz
// low-cut keeps kick and sub out of the feedback path.
static constexpr uint16_t REVERB_DELAY_A = 2053;
static constexpr uint16_t REVERB_DELAY_B = 2741;
static constexpr uint16_t REVERB_DELAY_C = 3511;
static constexpr int32_t REVERB_FEEDBACK = 160;
int16_t reverb_a[REVERB_DELAY_A] = {};
int16_t reverb_b[REVERB_DELAY_B] = {};
int16_t reverb_c[REVERB_DELAY_C] = {};
uint16_t reverb_a_pos = 0, reverb_b_pos = 0, reverb_c_pos = 0;
int32_t reverb_low_state = 0;
static constexpr uint16_t DELAY_BUFFER_SIZE = 30000;
static constexpr int32_t DELAY_FEEDBACK = 140;
// Sync-in delay timing: the quarter-note length is measured from the clock
// pulses instead of the BPM estimate, so the echo follows the incoming tempo.
// 0 samples means no recent clock, and the delay uses bpm_set again.
static constexpr uint32_t DELAY_SYNC_TIMEOUT_US = 2000000;
static constexpr uint8_t SYNC_PULSES_PER_QUARTER = 4;   // analog: pulse = 16th
static constexpr uint8_t MIDI_PULSES_PER_QUARTER = 24;  // MIDI clock: 24 ppqn
static volatile uint32_t delay_sync_samples = 0;
static volatile uint32_t delay_sync_us = 0;
int16_t delay_buffer[DELAY_BUFFER_SIZE] = {};
uint16_t delay_pos = 0;
int32_t delay_low_state = 0;

static void reset_fx_buffers() {
  for (uint16_t i = 0; i < REVERB_DELAY_A; i++) reverb_a[i] = 0;
  for (uint16_t i = 0; i < REVERB_DELAY_B; i++) reverb_b[i] = 0;
  for (uint16_t i = 0; i < REVERB_DELAY_C; i++) reverb_c[i] = 0;
  for (uint16_t i = 0; i < DELAY_BUFFER_SIZE; i++) delay_buffer[i] = 0;
  reverb_a_pos = reverb_b_pos = reverb_c_pos = 0;
  delay_pos = 0;
  reverb_low_state = 0;
  delay_low_state = 0;
}
#endif

// ------------------------------------------------------------------ transport
uint16_t bpm_set = 120;
uint32_t beat_thresh = 1;
uint32_t beat_counter = 0;
uint32_t beat_num_total = 0;
bool beat_led = 0;
bool btn_reset = 0;
bool soft_sync = 0;
bool is_syncing = false;
bool do_sync_play = false;
uint8_t syncing_clicks = 0;
bool do_mute = false;

uint32_t audio_div = 0;
uint8_t audio_now = 128;
static constexpr uint8_t AUDIO_SILENCE = 128;  // legacy backend only

#define CLOCK_INPUT_CLOCK 0
#define CLOCK_INPUT_MIDI 1
volatile bool clock_input_ittybittymidi = false;
spin_lock_t *state_lock;

#if PIKO_CLEAN_AUDIO
spin_lock_t* clean_input_lock;
piko_sequence::Events<64> clean_inputs;
piko_sequence::Transport clean_transport;
bool clean_requested_mute = false, clean_requested_midi = false;
uint16_t clean_stream_bpm = 120;
bool clean_stream_mute = false, clean_stream_midi = false;
uint32_t clean_input_dropped = 0, clean_late_events = 0;
uint32_t clean_max_late_us = 0, clean_output_dropped = 0;
bool clean_input_overflow = false;

static void capture_clean(piko_sequence::Kind kind, uint16_t value = 0) {
  const uint32_t epoch = piko_audio_output_running_epoch();
  const piko_sequence::Event event{time_us_32(), kind, value, epoch};
  if (clean_input_lock == nullptr || epoch == 0) return;
  const uint32_t ints = spin_lock_blocking(clean_input_lock);
  if (!clean_inputs.push(event)) {
    __atomic_fetch_add(&clean_input_dropped, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&clean_input_overflow, true, __ATOMIC_RELEASE);
  }
  spin_unlock(clean_input_lock, ints);
}

static void clean_audio_started() {
  clean_stream_bpm = bpm_set;
  clean_stream_mute = __atomic_load_n(&clean_requested_mute, __ATOMIC_ACQUIRE);
  clean_stream_midi = __atomic_load_n(&clean_requested_midi, __ATOMIC_ACQUIRE);
}

static void clean_gpio_irq(uint gpio, uint32_t events) {
  if (gpio == CLOCK_PIN && (events & GPIO_IRQ_EDGE_FALL) &&
      !__atomic_load_n(&clean_requested_midi, __ATOMIC_ACQUIRE) &&
      piko_audio_output_running_epoch() != 0)
    capture_clean(piko_sequence::Kind::Analog);
}

static void clean_midi_irq() {
  // Timestamp each decoded byte in the RX IRQ, not in the UI polling loop.
  // The byte completion itself follows the MIDI wire start by its fixed baud time.
  while (!pio_sm_is_rx_fifo_empty(onewiremidi->pio, onewiremidi->sm)) {
    if (__atomic_load_n(&clean_requested_midi, __ATOMIC_ACQUIRE) &&
        piko_audio_output_running_epoch() != 0)
      Onewiremidi_receive(onewiremidi);
    else pio_sm_get(onewiremidi->pio, onewiremidi->sm);
  }
}

PikoSyncEvent clean_pending_out[64];
size_t clean_pending_out_count = 0;

static void clean_out_fired(const PikoSyncEvent& out) {
  step = out.phase / PHASES_PER_STEP;
  substep = out.phase % PHASES_PER_STEP;
  if (substep == 0) {
    beat_num_total++;
    beat_led = 1 - beat_led;
    gpio_put(LED_PIN, beat_led);
  }
#if PIKO_USB_MIDI_OUT
  for (uint8_t v = 0; v < NUM_VOICES; ++v)
    if (out.mask & (1u << v))
      piko_sample_manager_midi_note(midi_notes_set[v], out.velocities[v], out.epoch, out.due_us);
#endif
}

static void stage_clean_out(const PikoSyncEvent& out) {
  if (clean_pending_out_count == 64) {
    __atomic_fetch_add(&clean_output_dropped, 1, __ATOMIC_RELAXED);
    return;
  }
  clean_pending_out[clean_pending_out_count++] = out;
}

#endif

// =====================================================================
// HELPERS
// =====================================================================
#if !PIKO_CLEAN_AUDIO
static inline void recompute_track(uint8_t t) {
  uint8_t idx = track[t].pattern_idx;
  if (idx >= NUMPATTERNS) idx = NUMPATTERNS - 1;
  track[t].trigger = drumpatterns[idx];
}

static inline bool track_triggers_at(uint8_t t, uint8_t phase) {
  const uint8_t shifted_phase = (uint8_t)((phase - track[t].phase) & (NUM_PHASES - 1));
  if (shifted_phase & (PHASES_PER_STEP - 1)) return false;
  const uint8_t bit = (uint8_t)(NUM_STEPS - 1 - shifted_phase / PHASES_PER_STEP);
  return (track[t].trigger >> bit) & 1u;
}

static inline int16_t clamp_i16(int32_t value) {
  // Remove low-level fixed-point feedback loops after their audible tail.
  if (value >= -FX_TAIL_GATE && value <= FX_TAIL_GATE) return 0;
  if (value > 32767) return 32767;
  if (value < -32768) return -32768;
  return (int16_t)value;
}

static inline int32_t render_reverb_wet(int32_t input) {
  reverb_low_state += ((input - reverb_low_state) * 26) >> 8;  // ~250 Hz low-pass
  if (reverb_low_state >= -FX_LOWCUT_DEAD_ZONE && reverb_low_state <= FX_LOWCUT_DEAD_ZONE)
    reverb_low_state = 0;
  const int32_t send = input - reverb_low_state;
  const int32_t feedback = REVERB_FEEDBACK;

  const int32_t tap_a = reverb_a[reverb_a_pos];
  const int32_t tap_b = reverb_b[reverb_b_pos];
  const int32_t tap_c = reverb_c[reverb_c_pos];
  reverb_a[reverb_a_pos] = clamp_i16(send + ((tap_a * feedback) >> 8));
  reverb_b[reverb_b_pos] = clamp_i16(send + ((tap_b * feedback) >> 8));
  reverb_c[reverb_c_pos] = clamp_i16(send + ((tap_c * feedback) >> 8));
  if (++reverb_a_pos == REVERB_DELAY_A) reverb_a_pos = 0;
  if (++reverb_b_pos == REVERB_DELAY_B) reverb_b_pos = 0;
  if (++reverb_c_pos == REVERB_DELAY_C) reverb_c_pos = 0;

  return (tap_a + tap_b + tap_c) / 3;
}

// Fold a measured clock gap into the delay length. Called from the analog
// clock edge and from every MIDI clock tick; the audio IRQ only reads the
// result. An implausible gap (missing pulse, first pulse after a pause) is
// ignored so one glitch cannot move the echo; the timeout in the control loop
// returns the delay to the internally set tempo when the clock really stops.
static void delay_update_sync(uint32_t interval_us, uint8_t pulses_per_quarter) {
  uint32_t target = 0;
  if (!delay_quarter_from_interval(interval_us, pulses_per_quarter,
                                   PWM_IRQ_HZ / AUDIO_DIV, BPM_MIN, BPM_MAX,
                                   &target)) {
    return;
  }
  delay_sync_samples =
      delay_sync_samples ? delay_smooth_quarter(delay_sync_samples, target)
                         : target;
}

static inline int32_t render_delay_wet(int32_t input) {
  delay_low_state += ((input - delay_low_state) * 26) >> 8;  // ~250 Hz low-pass
  if (delay_low_state >= -FX_LOWCUT_DEAD_ZONE && delay_low_state <= FX_LOWCUT_DEAD_ZONE)
    delay_low_state = 0;
  const int32_t send = input - delay_low_state;
  // Sync input wins while it keeps arriving; otherwise use the internal BPM.
  uint32_t samples = delay_sync_samples;
  if (samples == 0) samples = ((uint32_t)PWM_IRQ_HZ / AUDIO_DIV) * 60u / bpm_set;
  if (samples >= DELAY_BUFFER_SIZE) samples = DELAY_BUFFER_SIZE - 1;
  const uint16_t read_pos = (uint16_t)((delay_pos + DELAY_BUFFER_SIZE - samples) % DELAY_BUFFER_SIZE);
  const int32_t tap = delay_buffer[read_pos];
  const int32_t feedback = DELAY_FEEDBACK;
  delay_buffer[delay_pos] = clamp_i16(send + ((tap * feedback) >> 8));
  if (++delay_pos == DELAY_BUFFER_SIZE) delay_pos = 0;
  return tap;
}

static inline void trigger_voice(uint8_t v) {
  voice[v].sampleindex = 0;
  voice[v].isPlaying = true;
  MidiOut_on(midiout, midi_notes_set[v], (uint8_t)(voice[v].level >> 3));  // 0..125
}
#endif

void param_set_bpm(uint16_t bpm) {
  if (bpm < BPM_MIN) bpm = BPM_MIN;
  if (bpm > BPM_MAX) bpm = BPM_MAX;
  bpm_set = bpm;
#if PIKO_CLEAN_AUDIO
  capture_clean(piko_sequence::Kind::Tempo, bpm);
#endif
  beat_thresh = (uint32_t)(STEP_IRQ_NUM / bpm / PHASES_PER_STEP);
  if (beat_thresh == 0) beat_thresh = 1;
}

#if !PIKO_CLEAN_AUDIO
static inline uint16_t pitch_from_code(uint8_t code) {
  uint16_t inc = (uint16_t)code << 5;
  if (inc < PITCH_MIN) inc = PITCH_MIN;
  if (inc > PITCH_MAX) inc = PITCH_MAX;
  return inc;
}
static inline uint8_t pitch_to_code(uint16_t inc) { return (uint8_t)(inc >> 5); }

static uint8_t save_checksum(const uint8_t *data) {
  uint8_t checksum = 0;
  for (uint32_t i = 0; i < SAVE_CHECKSUM; ++i) checksum += data[i];
  return checksum;
}

// map a knob (0..ValueMax) to [lo..hi] inclusive
static inline uint32_t kmap(uint8_t ki, uint32_t lo, uint32_t hi) {
  uint32_t v = input_knob[ki].Value();
  uint32_t vmax = input_knob[ki].ValueMax();
  if (vmax == 0) return lo;
  if (v > vmax) v = vmax;
  return lo + v * (hi - lo) / vmax;
}

static inline uint8_t normalize_fx_send(uint8_t amount) {
  return amount <= FX_SEND_DEAD_ZONE ? 0 : amount;
}

static inline uint8_t reverse_bits(uint8_t value) {
  value = (uint8_t)((value >> 4) | (value << 4));
  value = (uint8_t)(((value & 0xcc) >> 2) | ((value & 0x33) << 2));
  return (uint8_t)(((value & 0xaa) >> 1) | ((value & 0x55) << 1));
}

// Derive the distortion stage from the current knob and FAT values. Both are
// absolute-mapped, so comparing them every main-loop pass also covers session
// load and settings reset without extra calls.
static void update_distortion_stage() {
  const uint16_t source = (uint16_t)distortion | ((uint16_t)distortion_fat << 8);
  if (source == distortion_curve_source) return;
  distortion_curve_source = source;
  distortion_makeup_q8 =
      (distortion > 0 && distortion_fat > 0)
          ? (uint16_t)(256 + ((int32_t)distortion_fat * 32 / 255))
          : 256;
  if (distortion == 0) return;  // bypassed: the table is not read
  const uint8_t next = (uint8_t)(distortion_curve_active ^ 1u);
  distortion_build_curve(distortion_curve[next], distortion, distortion_fat);
  distortion_curve_active = next;
}

// Identity tables so the audio IRQ can never read the zero-initialized buffer
// (all-zero would be a full-scale DC offset) before the first build below.
static void init_distortion_tables() {
  for (int32_t i = 0; i < 256; ++i) {
    distortion_curve[0][i] = (uint8_t)i;
    distortion_curve[1][i] = (uint8_t)i;
  }
}
#endif

// =====================================================================
// AUDIO RENDER: buffered PCM16 in clean builds, legacy PWM IRQ +FX otherwise.
// =====================================================================
#if PIKO_CLEAN_AUDIO
static void render_pcm_block(int16_t* frames, size_t count, const PikoAudioBlock& block) {
  clean_pending_out_count = 0;
  // Native PCM16 adapter. No legacy FX or FX state can enter this path.
  struct Bank {
    uint32_t slots;
    uint32_t count() const { return slots; }
    uint32_t length(uint16_t sample) const { return piko_raw_len(sample); }
    int16_t read(uint16_t sample, uint32_t frame) const {
      return piko_pcm_val(sample, frame);
    }
  };
  static_assert(NUM_VOICES == piko_pcm::kMaxVoices, "Update mixer range proof");
  static_assert(LEVEL_MAX == piko_pcm::kLevelOne, "Track gain units must agree");
  static_assert(MASTER_MAX == piko_pcm::kMasterOne, "Master gain units must agree");
  static uint32_t epoch = 0;
  static piko_sequence::RenderCursor cursor;
  auto clear = [] { piko_pcm::stop_voices(voice); };
  const bool reset = epoch != block.epoch;
  if (reset) {
    epoch = block.epoch;
    const uint32_t ints = spin_lock_blocking(clean_input_lock);
    clean_inputs.retain_epoch(epoch);
    spin_unlock(clean_input_lock, ints);
    const uint32_t stream_start_us = (block.input_time_q32 +
        block.us_per_frame_q32 * block.silent_prefix_frames) >> 32;
    cursor.reset(epoch, stream_start_us);
    const bool was_external = clean_transport.external();
    clean_transport.reset(stream_start_us, clean_stream_bpm,
        clean_stream_midi, !clean_stream_mute, was_external);
    clear();
  }
  // Voice/track configuration and cursors have a single owner: core0 foreground.
  // No state lock or IRQ mask covers PCM reads, mixing or block conversion.
  const Bank bank{piko_audio_bank_mutating() ? 0u : piko_audio_sample_count()};
  const bool bank_ready = bank.count() != 0;
  if (__atomic_exchange_n(&clean_input_overflow, false, __ATOMIC_ACQ_REL)) {
    const uint32_t ints = spin_lock_blocking(clean_input_lock);
    clean_inputs.clear();
    spin_unlock(clean_input_lock, ints);
    const uint32_t now = block.input_time_q32 >> 32;
    clean_transport.event({now, piko_sequence::Kind::Stop}, now, [](uint8_t) {}, clear);
    __atomic_store_n(&clean_requested_mute, true, __ATOMIC_RELEASE);
  }
  auto emit = [&](uint8_t phase, size_t i) {
    if (!bank_ready) return;
    const uint32_t output_us =
        (block.input_time_q32 + block.us_per_frame_q32 * (i + block.latency_frames)) >> 32;
    PikoSyncEvent out{block.epoch, output_us, phase};
    for (uint8_t v = 0; v < NUM_VOICES; ++v) {
      if (!track[v].triggers(phase, voice[v], bank.count())) continue;
      voice[v].sampleindex = 0;
      voice[v].isPlaying = true;
#if PIKO_USB_MIDI_OUT
      // Capture gain at render time; the panel may change before the alarm.
      out.mask |= 1u << v;
      out.velocities[v] = voice[v].level >> 3;
#endif
    }
    stage_clean_out(out);
  };
  auto source = [&](uint32_t us, piko_sequence::Event& event) {
    const uint32_t ints = spin_lock_blocking(clean_input_lock);
    const bool found = clean_inputs.pop_due(us, event);
    spin_unlock(clean_input_lock, ints);
    return found;
  };
  auto note = [&](uint8_t index) {
    auto& v = voice[index % NUM_VOICES];
    v.sampleindex = 0;
    v.isPlaying = true;
  };
  const auto timing = cursor.render(clean_transport, block.input_time_q32,
      block.us_per_frame_q32, count, source, emit, note, clear, [&](size_t i) {
    frames[i] = i >= block.silent_prefix_frames && bank_ready && clean_transport.running()
        ? piko_pcm::clip(piko_pcm::render_mix(voice, bank, master_volume)) : 0;
  }, bank_ready, block.silent_prefix_frames);
  __atomic_fetch_add(&clean_late_events, timing.late_events, __ATOMIC_RELAXED);
  if (timing.max_late_us > __atomic_load_n(&clean_max_late_us, __ATOMIC_RELAXED))
    __atomic_store_n(&clean_max_late_us, timing.max_late_us, __ATOMIC_RELAXED);
  bpm_set = clean_transport.bpm();
  clock_input_ittybittymidi = clean_transport.midi();
  is_syncing = clean_transport.external();
  do_sync_play = clean_transport.running();
}
#else
static inline void render_audio_frame() {
  const uint32_t count = piko_audio_sample_count();
  int32_t mix = 0;
  int32_t reverb_send = 0;
  int32_t delay_send = 0;

  for (uint8_t v = 0; v < NUM_VOICES; v++) {
    if (!voice[v].isPlaying) continue;
    uint16_t s = voice[v].sample;
    if (s >= count) { voice[v].isPlaying = false; continue; }
    uint32_t len = piko_raw_len(s);
    uint32_t idx = voice[v].sampleindex >> 12;
    if (idx + 1 >= len) { voice[v].isPlaying = false; continue; }
    int32_t s0 = (int32_t)piko_raw_val(s, idx) - 128;       // -128..127
    int32_t s1 = (int32_t)piko_raw_val(s, idx + 1) - 128;
    int32_t frac = (int32_t)(voice[v].sampleindex & 0x0fff);
    int32_t interp = s0 + (((s1 - s0) * frac) >> 12);
    const int32_t contribution = interp * (int32_t)voice[v].level;
    mix += contribution;
    reverb_send += (contribution * track[v].reverb_amount) >> 8;
    delay_send += (contribution * track[v].delay_amount) >> 8;
    voice[v].sampleindex += voice[v].sampleincrement;
  }

  mix >>= 10;                                  // ~/1024 -> matches PikoBeats loudness
  reverb_send >>= 10;
  delay_send >>= 10;
  mix = (mix * (int32_t)master_volume) >> 10;  // master 0..1024
  reverb_send = (reverb_send * (int32_t)master_volume) >> 10;
  delay_send = (delay_send * (int32_t)master_volume) >> 10;
  if (master_volume == 0) {
    filter_lpf_reset();
    audio_now = 128;
    return;
  }
  mix += render_reverb_wet(reverb_send);
  mix += render_delay_wet(delay_send);
  if (mix > 127) mix = 127;
  if (mix < -127) mix = -127;

  uint8_t a = (uint8_t)(128 + mix);

  if (distortion > 0) {
    // Gate + drive + soft clip, built by the control loop (see distortion.h).
    a = distortion_curve[distortion_curve_active][a];
  }
  if (filter_fc <= LPF_MAX) {
    a = filter_lpf_fat((int32_t)a, filter_fc);
  } else {
    // Keep the filter state warm while bypassed to avoid a stale-state click on entry.
    (void)filter_lpf_fat((int32_t)a, LPF_MAX);
  }

  int32_t output = (int32_t)a - 128;
  if (distortion_makeup_q8 != 256) {
    // Mild post-FX makeup keeps maximum FAT from sounding quieter than FAT zero.
    output = (output * (int32_t)distortion_makeup_q8) >> 8;
  }
  if (output > 127) output = 127;
  if (output < -127) output = -127;

  audio_now = (uint8_t)(128 + output);
}
#endif

// One musical phase. Both timing backends use the same patterns and B mapping.
#if !PIKO_CLEAN_AUDIO
static void sequence_phase(bool resync, bool reset_step) {
  bool on_step = false;
  if (reset_step) {
    step = 0;
    substep = 0;
    beat_num_total = 0;
    on_step = true;
  } else if (resync) {
    step = (uint8_t)((step + 1) & (NUM_STEPS - 1));
    substep = 0;
    on_step = true;
  } else {
    substep++;
    if (substep == PHASES_PER_STEP) {
      substep = 0;
      step = (uint8_t)((step + 1) & (NUM_STEPS - 1));
      on_step = true;
    }
  }
  if (on_step) {
    if (reset_step) beat_led = 1;
    else {
      beat_num_total++;
      beat_led = 1 - beat_led;
    }
    gpio_put(LED_PIN, beat_led);
    output_trigger.Trigger();
  }
  const uint8_t phase = (uint8_t)(step * PHASES_PER_STEP + substep);
  for (uint8_t v = 0; v < NUM_VOICES; v++)
    if (track_triggers_at(v, phase)) trigger_voice(v);
}
#endif

// =====================================================================
// PWM INTERRUPT - 64 timing phases per bar. Sync OUT remains one pulse per
// original 16th-note step, while each track can trigger between those pulses.
// =====================================================================
#if !PIKO_CLEAN_AUDIO
void pwm_interrupt_handler() {
  pwm_clear_irq(pwm_gpio_to_slice_num(AUDIO_PIN));

  const uint32_t interrupt_state = spin_lock_blocking(state_lock);

  if (piko_audio_bank_mutating() || piko_audio_sample_count() == 0) {
    pwm_set_gpio_level(AUDIO_PIN, AUDIO_SILENCE);
    spin_unlock(state_lock, interrupt_state);
    return;
  }
  if ((!do_sync_play && is_syncing) || do_mute) {
    pwm_set_gpio_level(AUDIO_PIN, AUDIO_SILENCE);
    spin_unlock(state_lock, interrupt_state);
    return;
  }

  beat_counter++;
  if (beat_counter >= beat_thresh || btn_reset || soft_sync) {
    const bool resync = soft_sync;
    soft_sync = false;
    beat_counter = 0;
    const bool reset_step = btn_reset;
    btn_reset = false;
    sequence_phase(resync, reset_step);
  }

  audio_div++;
  if (audio_div >= AUDIO_DIV) {
    audio_div = 0;
    render_audio_frame();
    pwm_set_gpio_level(AUDIO_PIN, audio_now);
  }
  spin_unlock(state_lock, interrupt_state);
}
#endif

// =====================================================================
// transport + MIDI sync-in callbacks (kept from official)
// =====================================================================
#if !PIKO_CLEAN_AUDIO
static void stop_transport_locked() { do_mute = true; }
static void start_transport_locked() {
  is_syncing = false;
  syncing_clicks = 0;
  btn_reset = true;
  do_mute = false;
}
void do_stop_everything() {
  stop_transport_locked();
}
void do_start_everything() {
  start_transport_locked();
}

uint32_t midi_last_time = 0;
uint32_t midi_delta_sum = 0;
uint32_t midi_delta_count = 0;
#define MIDI_DELTA_COUNT_MAX 32
uint32_t midi_timing_count = 0;
const uint8_t midi_timing_modulus = 24;

void midi_note_off(uint8_t note) { (void)note; }
void midi_note_on(uint8_t note, uint8_t velocity) {
  const uint32_t interrupt_state = spin_lock_blocking(state_lock);
#if MIDI_NOTE_KEY == 1
  (void)velocity;
  trigger_voice(note % NUM_BUTTONS);
#else
  (void)note; (void)velocity;
#endif
  spin_unlock(state_lock, interrupt_state);
}
void midi_start() {
  const uint32_t interrupt_state = spin_lock_blocking(state_lock);
  start_transport_locked();
  soft_sync = false; btn_reset = false;
  midi_timing_count = 24 * MIDI_RESET_EVERY_BEAT - 1;
  spin_unlock(state_lock, interrupt_state);
}
void midi_continue() { midi_start(); }
void midi_stop() {
  const uint32_t interrupt_state = spin_lock_blocking(state_lock);
  stop_transport_locked();
  soft_sync = false; btn_reset = false;
  midi_timing_count = 24 * MIDI_RESET_EVERY_BEAT - 1;
  spin_unlock(state_lock, interrupt_state);
}
void midi_timing() {
  const uint32_t interrupt_state = spin_lock_blocking(state_lock);
  midi_timing_count++;
  if (midi_timing_count % (24 * MIDI_RESET_EVERY_BEAT) == 0) {
    btn_reset = true;
  } else if (midi_timing_count % (midi_timing_modulus / MIDI_CLOCK_MULTIPLIER) == 0) {
    soft_sync = true;
  }
  uint32_t now_time = time_us_32();
  if (midi_last_time > 0) {
    const uint32_t delta = now_time - midi_last_time;
    midi_delta_sum += delta;
    midi_delta_count++;
    if (midi_delta_count == MIDI_DELTA_COUNT_MAX) {
      uint32_t bpm_input = (uint32_t)round(1250000.0 * MIDI_CLOCK_MULTIPLIER *
                                           MIDI_DELTA_COUNT_MAX / (double)(midi_delta_sum));
      if (bpm_input - 7 != bpm_set) param_set_bpm(bpm_input - 7);
      midi_delta_count = 0;
      midi_delta_sum = 0;
    }
    delay_update_sync(delta, MIDI_PULSES_PER_QUARTER);
  }
  delay_sync_us = now_time;
  midi_last_time = now_time;
  spin_unlock(state_lock, interrupt_state);
}
#else
void do_stop_everything() {
  __atomic_store_n(&clean_requested_mute, true, __ATOMIC_RELEASE);
  capture_clean(piko_sequence::Kind::Stop);
}
void do_start_everything() {
  __atomic_store_n(&clean_requested_mute, false, __ATOMIC_RELEASE);
  capture_clean(piko_sequence::Kind::Start);
}
void midi_note_off(uint8_t) {}
void midi_note_on(uint8_t note, uint8_t velocity) {
  (void)note; (void)velocity;
#if MIDI_NOTE_KEY == 1
  capture_clean(piko_sequence::Kind::Note, note % NUM_VOICES);
#endif
}
void midi_start() {
  __atomic_store_n(&clean_requested_mute, false, __ATOMIC_RELEASE);
  capture_clean(piko_sequence::Kind::MidiStart);
}
void midi_continue() { midi_start(); }
void midi_stop() { do_stop_everything(); }
void midi_timing() { capture_clean(piko_sequence::Kind::MidiClock); }
#endif

#if !PIKO_CLEAN_AUDIO
void reset_clock_input_state() {
  syncing_clicks = 0;
  is_syncing = false;
  do_sync_play = false;
  soft_sync = false;
  btn_reset = true;
  delay_sync_samples = 0;
  delay_sync_us = 0;
  midi_last_time = 0;
  midi_delta_sum = 0;
  midi_delta_count = 0;
  midi_timing_count = 24 * MIDI_RESET_EVERY_BEAT - 1;
}
#endif

bool piko_clock_input_ittybittymidi() {
#if PIKO_CLEAN_AUDIO
  return __atomic_load_n(&clean_requested_midi, __ATOMIC_ACQUIRE);
#else
  return clock_input_ittybittymidi;
#endif
}

#if PIKO_CLEAN_AUDIO
piko_sequence::Stats piko_sequence_stats() {
  const auto output = piko_sync_output_stats();
  return {__atomic_load_n(&clean_input_dropped, __ATOMIC_RELAXED),
          __atomic_load_n(&clean_late_events, __ATOMIC_RELAXED),
          __atomic_load_n(&clean_max_late_us, __ATOMIC_RELAXED),
          __atomic_load_n(&clean_output_dropped, __ATOMIC_RELAXED) + output.dropped,
          output.max_late_us};
}
#endif

bool piko_set_clock_input_ittybittymidi(bool enabled) {
#if PIKO_CLEAN_AUDIO
  if (__atomic_exchange_n(&clean_requested_midi, enabled, __ATOMIC_ACQ_REL) != enabled)
    capture_clean(piko_sequence::Kind::Mode, enabled);
#else
  const uint32_t interrupt_state = spin_lock_blocking(state_lock);
  if (clock_input_ittybittymidi != enabled) {
    clock_input_ittybittymidi = enabled;
    reset_clock_input_state();
  }
  spin_unlock(state_lock, interrupt_state);
#endif
  return true;
}

// =====================================================================
// flash save / load
#if !PIKO_CLEAN_AUDIO
// =====================================================================
static void pack_save(uint8_t *save_data) {
  for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) save_data[i] = 0;
  save_data[SAVE_BPM] = (uint8_t)(bpm_set >> 8);
  save_data[SAVE_BPM + 1] = (uint8_t)bpm_set;
  save_data[SAVE_MASTER] = (uint8_t)(master_volume >> 3);
  save_data[SAVE_FILTER] = filter_fc;
  save_data[SAVE_DIST] = distortion;
  save_data[SAVE_CLOCKMODE] = piko_clock_input_ittybittymidi() ? CLOCK_INPUT_MIDI : CLOCK_INPUT_CLOCK;
  save_data[SAVE_FAT] = distortion_fat;
  for (uint8_t t = 0; t < NUM_VOICES; t++) {
    uint16_t b = SAVE_TRACKS + t * TRACK_STRIDE;
    save_data[b + TOFF_SAMPLE] = (uint8_t)voice[t].sample;
    save_data[b + TOFF_PATTERN] = track[t].pattern_idx;
    save_data[b + TOFF_PHASE] = track[t].phase;
    save_data[b + TOFF_LEVEL] = (uint8_t)(voice[t].level >> 2);
    save_data[b + TOFF_PITCH] = pitch_to_code(voice[t].sampleincrement);
    save_data[b + TOFF_REVERB] = track[t].reverb_amount;
    save_data[b + TOFF_DELAY] = track[t].delay_amount;
  }
  save_data[SAVE_FORMAT] = SAVE_FORMAT_VERSION;
  save_data[SAVE_CHECKSUM] = save_checksum(save_data);
  save_data[SAVE_MAGIC + 0] = 'P';
  save_data[SAVE_MAGIC + 1] = 'B';
  save_data[SAVE_MAGIC + 2] = 'S';
  save_data[SAVE_MAGIC + 3] = '1';
}

static bool session_page_valid(const uint8_t *d) {
  if (!(d[SAVE_MAGIC + 0] == 'P' && d[SAVE_MAGIC + 1] == 'B' &&
         d[SAVE_MAGIC + 2] == 'S' && d[SAVE_MAGIC + 3] == '1' &&
         d[SAVE_FORMAT] == SAVE_FORMAT_VERSION &&
         d[SAVE_CHECKSUM] == save_checksum(d))) {
    return false;
  }
  return true;
}

static bool unpack_load(const uint8_t *d) {
  if (!session_page_valid(d)) return false;
  param_set_bpm((uint16_t)(d[SAVE_BPM] << 8) + d[SAVE_BPM + 1]);
  master_volume = (uint16_t)d[SAVE_MASTER] << 3;
  if (master_volume > MASTER_MAX) master_volume = MASTER_MAX;
  filter_fc = d[SAVE_FILTER];
  distortion = d[SAVE_DIST] > DISTORTION_MAX ? DISTORTION_MAX : d[SAVE_DIST];
  distortion_fat = d[SAVE_FAT];
  clock_input_ittybittymidi = (d[SAVE_CLOCKMODE] == CLOCK_INPUT_MIDI);
  uint32_t count = piko_audio_sample_count();
  for (uint8_t t = 0; t < NUM_VOICES; t++) {
    uint16_t b = SAVE_TRACKS + t * TRACK_STRIDE;
    voice[t].sample = count ? (d[b + TOFF_SAMPLE] % count) : 0;
    track[t].pattern_idx = (uint8_t)(d[b + TOFF_PATTERN] % NUMPATTERNS);
    track[t].phase = d[b + TOFF_PHASE] & (NUM_PHASES - 1);
    voice[t].level = (uint16_t)d[b + TOFF_LEVEL] << 2;
    if (voice[t].level > LEVEL_MAX) voice[t].level = LEVEL_MAX;
    voice[t].sampleincrement = pitch_from_code(d[b + TOFF_PITCH]);
    track[t].reverb_amount = normalize_fx_send(d[b + TOFF_REVERB]);
    track[t].delay_amount = normalize_fx_send(d[b + TOFF_DELAY]);
    recompute_track(t);
  }
  return true;
}

static uint8_t meta_checksum(const uint8_t *d) {
  uint8_t checksum = 0;
  for (uint8_t i = 0; i < META_CHECKSUM; i++) checksum += d[i];
  return checksum;
}

static bool session_meta_valid(const uint8_t *d) {
  return d[META_MAGIC + 0] == 'P' && d[META_MAGIC + 1] == 'B' &&
         d[META_MAGIC + 2] == 'S' && d[META_MAGIC + 3] == '3' &&
         d[META_VERSION] == SAVE_FORMAT_VERSION && d[META_CHECKSUM] == meta_checksum(d);
}

static uint8_t *slot_page(uint8_t slot) {
  return session_flash + (SESSION_SLOT_PAGE + slot) * FLASH_PAGE_SIZE;
}
#endif

// =====================================================================
// MAIN
// =====================================================================
int main(void) {
  set_sys_clock_khz(CLOCK_RATE, true);
  tusb_init();
  irq_set_priority(USBCTRL_IRQ, PIKO_CLEAN_AUDIO ? 0x80 : 0x00);
  piko_audio_bank_init();
#if PIKO_CLEAN_AUDIO
  clean_input_lock = spin_lock_instance(spin_lock_claim_unused(true));
#else
  state_lock = spin_lock_instance(spin_lock_claim_unused(true));
#endif
  stdio_init_all();
  sleep_ms(100);

#if !PIKO_CLEAN_AUDIO
  uint32_t count0 = piko_audio_sample_count();
#endif
  for (uint8_t v = 0; v < NUM_VOICES; v++) {
#if PIKO_CLEAN_AUDIO
    // Keep slot identities even if the device starts with a short or empty kit.
    voice[v].sample = v;
    track[v].pattern(v == 0 ? 15 : 0);
#else
    voice[v].sample = count0 ? (v % count0) : 0;
    track[v].pattern_idx = v == 0 ? 15 : 0;
    recompute_track(v);
#endif
    voice[v].level = 250;  // PikoBeats default
    voice[v].sampleindex = 0;
    voice[v].sampleincrement = PITCH_NATIVE;
    voice[v].isPlaying = false;
  }
  param_set_bpm(120);

  ledarray.Init();

  {
    const absolute_time_t deadline = make_timeout_time_ms(1500);
    while (!time_reached(deadline)) {
      tud_task();
      if (tud_mounted()) break;
      sleep_ms(1);
    }
  }
#if PIKO_CLEAN_AUDIO && PIKO_USB_MIDI_OUT
  piko_sample_manager_init_midi();
#endif
  multicore_launch_core1(piko_sample_manager_core);

  // Keep the legacy backend untouched as a control build.
#if !PIKO_CLEAN_AUDIO
  gpio_set_function(AUDIO_PIN, GPIO_FUNC_PWM);
  int audio_pin_slice = pwm_gpio_to_slice_num(AUDIO_PIN);
  pwm_clear_irq(audio_pin_slice);
  irq_set_priority(PWM_IRQ_WRAP, 0xc0);
  irq_set_exclusive_handler(PWM_IRQ_WRAP, pwm_interrupt_handler);
  pwm_set_irq_enabled(audio_pin_slice, false);
  irq_set_enabled(PWM_IRQ_WRAP, false);
  pwm_config config = pwm_get_default_config();
  pwm_config_set_clkdiv(&config, 1.0f);
  pwm_config_set_wrap(&config, 250);
  pwm_init(audio_pin_slice, &config, true);
  pwm_set_gpio_level(AUDIO_PIN, PIKO_CLEAN_AUDIO ? AUDIO_SILENCE : 0);
#endif

  gpio_init(LED_PIN);
  gpio_set_dir(LED_PIN, GPIO_OUT);
  gpio_init(CLOCK_PIN);
  gpio_set_dir(CLOCK_PIN, GPIO_IN);
  gpio_pull_down(CLOCK_PIN);
  gpio_init(23);
  gpio_pull_up(23);
  gpio_set_dir(23, GPIO_OUT);
  gpio_put(23, 0);

  for (uint8_t i = 0; i < NUM_BUTTONS; i++) input_button[i].Init(i + 4, 10);
  input_shift.Init(SHIFT_PIN, 10);  // USR button

  adc_init();
  for (uint8_t i = 0; i < NUM_KNOBS; i++) input_knob[i].Init(i, 50);

#if !PIKO_CLEAN_AUDIO
  midiout = MidiOut_malloc(0, true);
#endif
  output_trigger.Init(TRIGO_PIN, 10, MAIN_LOOP_HZ);  // SYNC OUT

  onewiremidi = Onewiremidi_new(pio1, 0, CLOCK_PIN, midi_note_on, midi_note_off,
                                midi_start, midi_continue, midi_stop, midi_timing);

#if WS2812_ENABLED == 1
  WS2812 ledStrip(23, 1, pio0, 0, WS2812::FORMAT_GRB);
#endif

#if PIKO_CLEAN_AUDIO
  piko_sync_output_init(TRIGO_PIN, clean_out_fired);
  piko_audio_output_init(AUDIO_PIN, PIKO_BANK_SAMPLE_RATE, render_pcm_block,
                         piko_sync_output_stop, clean_audio_started);
  onewiremidi->last_time = time_us_32();
  gpio_set_irq_enabled_with_callback(CLOCK_PIN, GPIO_IRQ_EDGE_FALL, true, clean_gpio_irq);
  irq_set_priority(IO_IRQ_BANK0, 0x00);
  irq_set_exclusive_handler(PIO1_IRQ_0, clean_midi_irq);
  pio_set_irq0_source_enabled(pio1, pis_sm0_rx_fifo_not_empty, true);
  irq_set_priority(PIO1_IRQ_0, 0x00);
  irq_set_enabled(PIO1_IRQ_0, true);
#else
  init_distortion_tables();
  pwm_clear_irq(audio_pin_slice);
  pwm_set_irq_enabled(audio_pin_slice, true);
  irq_set_enabled(PWM_IRQ_WRAP, true);
#endif
  piko_sample_manager_set_ready();

  // ---- control-loop state ----
  uint16_t shift_ctx_last = 0xffff;
#if PIKO_CLEAN_AUDIO
  PikoLedReadout binary_readout;
  uint32_t next_ui_tick_us = time_us_32();
  uint32_t last_controls_us = next_ui_tick_us;
#else
  uint32_t clock_ms = 0;
  uint32_t clock_sync_ms = 0;
  uint32_t clock_hits = 0;
  uint32_t bpm_input = 120;
  uint8_t clock_pin_last = 0;
  bool first_time = true;
  uint32_t debounce_saving = 0;
  uint32_t ledarray_binary_debounce = 0;
  uint8_t ledarray_binary = 0;
  auto show_binary = [&](uint8_t value, uint32_t duration_ms, uint32_t legacy_ticks) {
    ledarray_binary = value;
    ledarray_binary_debounce = legacy_ticks;
    (void)duration_ms;
  };
  absolute_time_t shift_tap_started_at;
  absolute_time_t shift_tap_released_at;
  bool shift_tap_armed = false;
  bool per_track_fx_mode = false;
  absolute_time_t save_started_at;
  bool save_button_was_held = false;
  bool save_completed_for_press = false;
  bool session_write_pending = false;
  absolute_time_t reset_started_at;
  bool reset_button_was_held = false;
  bool reset_completed_for_press = false;
  bool reset_settings_pending = false;
  enum picker_t { PICKER_NONE, PICKER_LOAD, PICKER_SAVE } picker = PICKER_NONE;
  uint8_t picker_indicator = 0;
  absolute_time_t picker_indicator_until = make_timeout_time_ms(0);
  uint8_t snapshot_trace_indicator = 0;
  absolute_time_t snapshot_trace_at = make_timeout_time_ms(0);
  absolute_time_t snapshot_trace_until = make_timeout_time_ms(0);
  int8_t picker_slot = -1;
  absolute_time_t picker_slot_started_at;
  bool picker_slot_cancelled = false;
  RunningAverage ra;
  ra.Init(5);

  auto reset_clock_timing = [&]() {
    clock_sync_ms = 0; clock_hits = 0; clock_pin_last = 0;
    ra.Init(5); reset_clock_input_state();
  };
  auto write_sessions = [&]() {
    uint32_t ints = piko_flash_write_begin();
    flash_range_erase(PIKO_SETTINGS_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(PIKO_SETTINGS_FLASH_OFFSET, session_flash, FLASH_SECTOR_SIZE);
    piko_flash_write_end(ints);
  };
  auto reset_settings = [&]() {
    const uint32_t count = piko_audio_sample_count();
    param_set_bpm(120);
    master_volume = MASTER_MAX;
    filter_fc = LPF_MAX + 10;
    filter_q = 0;
    distortion = 0;
    distortion_fat = 0;
    reset_fx_buffers();
    clock_input_ittybittymidi = CLOCK_INPUT_CLOCK;
    reset_clock_input_state();
    current_track = 0;
    for (uint8_t v = 0; v < NUM_VOICES; v++) {
      voice[v].sample = count ? (v % count) : 0;
      voice[v].level = 250;
      voice[v].sampleindex = 0;
      voice[v].sampleincrement = PITCH_NATIVE;
      voice[v].isPlaying = false;
      track[v].pattern_idx = v == 0 ? 15 : 0;
      track[v].phase = 0;
      track[v].reverb_amount = 0;
      track[v].delay_amount = 0;
      recompute_track(v);
    }
  };
  auto init_sessions = [&]() {
    for (uint32_t i = 0; i < FLASH_SECTOR_SIZE; i++) session_flash[i] = 0xff;
    session_flash[META_MAGIC + 0] = 'P';
    session_flash[META_MAGIC + 1] = 'B';
    session_flash[META_MAGIC + 2] = 'S';
    session_flash[META_MAGIC + 3] = '3';
    session_flash[META_VERSION] = SAVE_FORMAT_VERSION;
    session_flash[META_OCCUPIED] = 0;
    session_flash[META_CHECKSUM] = meta_checksum(session_flash);
  };
  auto update_session_meta = [&]() {
    session_flash[META_CHECKSUM] = meta_checksum(session_flash);
  };
  auto trace_snapshot = [&](uint8_t source, const uint8_t *snapshot, uint32_t delay_ms = 0) {
    // The high nibble names the exact buffer; the low nibble fingerprints its packed payload.
    snapshot_trace_indicator = (uint8_t)((source << 4) | (save_checksum(snapshot) & 0x0f));
    snapshot_trace_at = make_timeout_time_ms(delay_ms);
    snapshot_trace_until = make_timeout_time_ms(delay_ms + 1500);
  };
  auto slot_occupied = [&](uint8_t slot) {
    return session_flash[META_OCCUPIED] & (uint8_t)(1u << slot);
  };
  auto capture_return_draft = [&]() {
    if (!has_return_draft) {
      pack_save(return_draft);
      has_return_draft = true;
      trace_snapshot(1, return_draft, 500);
    }
  };
  auto load_slot = [&](uint8_t slot) {
    capture_return_draft();
    if (slot_occupied(slot)) {
      unpack_load(slot_page(slot));
      trace_snapshot(2, slot_page(slot));
      preview_slot = slot;
    } else {
      reset_settings();
      preview_slot = -1;
    }
  };
  auto clear_working = [&]() {
    if (preview_slot >= 0) {
      for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) slot_page((uint8_t)preview_slot)[i] = 0xff;
      session_flash[META_OCCUPIED] &= (uint8_t)~(1u << preview_slot);
      update_session_meta();
      session_write_pending = true;
    }
    reset_settings();
    has_return_draft = false;
    preview_slot = -1;
    picker = PICKER_NONE;
  };
  for (uint32_t i = 0; i < FLASH_SECTOR_SIZE; i++) session_flash[i] = flash_target_contents[i];
  if (!session_meta_valid(session_flash)) init_sessions();
#endif

  // =================== CONTROL LOOP ===================
  while (1) {
#if PIKO_CLEAN_AUDIO
    const bool audio_committed = piko_audio_output_service();
    if (audio_committed) {
      for (size_t i = 0; i < clean_pending_out_count; ++i)
        if (piko_audio_output_running_epoch() == clean_pending_out[i].epoch)
          piko_sync_output_schedule(clean_pending_out[i]);
    }
    clean_pending_out_count = 0;
    const uint32_t ui_now = time_us_32();
    if ((int32_t)(ui_now - next_ui_tick_us) < 0) {
      sleep_us(50);  // bounded service wait; capture IRQs remain enabled
      continue;
    }
    next_ui_tick_us = ui_now + 250;
#else
    __wfi();
    clock_ms++;
    clock_sync_ms++;
    if (clock_input_ittybittymidi) Onewiremidi_receive(onewiremidi);  // SYNC IN (MIDI)

    if (debounce_saving > 0) {
      debounce_saving--;
      if (debounce_saving == 0) session_write_pending = true;
    }
    if (session_write_pending && !piko_audio_bank_mutating()) {
      write_sessions();
      session_write_pending = false;
    }
    if (reset_settings_pending) reset_settings_pending = false;

    // ---------- legacy calibrated analog Sync IN ----------
    {
      const uint32_t interrupt_state = spin_lock_blocking(state_lock);
      if (!clock_input_ittybittymidi) {
        uint8_t clock_pin = 1 - gpio_get(CLOCK_PIN);
        if (clock_pin == 1 && clock_pin_last == 0) {
          if (syncing_clicks < 10) { syncing_clicks++; is_syncing = true; }
          do_sync_play = true;
          const uint32_t now_us = time_us_32();
          if (delay_sync_us != 0) {
            delay_update_sync(now_us - delay_sync_us, SYNC_PULSES_PER_QUARTER);
          }
          delay_sync_us = now_us;
          if (clock_sync_ms > 10000) {
            btn_reset = true; clock_hits = 0;
          } else {
            bpm_input = 512508000 / ((935 * clock_sync_ms + 31900));
            ra.Update(bpm_input);
            bpm_input = ra.Value();
            if (bpm_input != bpm_set) param_set_bpm(bpm_input - 7);
            clock_hits++;
            soft_sync = true;  // one pulse = one step
          }
          clock_sync_ms = 0;
        }
        if (is_syncing && clock_sync_ms > 10000) do_sync_play = false;
        clock_pin_last = clock_pin;
      }
      spin_unlock(state_lock, interrupt_state);
    }

    // The delay follows the sync clock only while it keeps arriving; otherwise
    // it returns to the internally set tempo.
    if (delay_sync_samples != 0 &&
        (uint32_t)(time_us_32() - delay_sync_us) >= DELAY_SYNC_TIMEOUT_US) {
      delay_sync_samples = 0;
    }

    // ---------- SYNC OUT ----------
    output_trigger.Update();
#endif

    // ---------- LEDs : groove display (MSB-first) ----------
#if PIKO_CLEAN_AUDIO
    if (binary_readout.active(time_us_64())) {
      ledarray.SetBinary(binary_readout.value());
    } else {
      const uint32_t slots = piko_audio_sample_count();
      const uint8_t first = step * PHASES_PER_STEP;
      ledarray.Clear();
      for (uint8_t v = 0; v < NUM_VOICES; ++v)
        for (uint8_t s = 0; s < PHASES_PER_STEP; ++s)
          if (track[v].triggers(first + s, voice[v], slots)) ledarray.Set(v, 600);
    }
#else
    if (time_reached(snapshot_trace_at) && !time_reached(snapshot_trace_until)) {
      ledarray.SetBinary(snapshot_trace_indicator);
    } else if (picker != PICKER_NONE && !time_reached(picker_indicator_until)) {
      ledarray.SetBinary(picker_indicator);
    } else if (ledarray_binary_debounce > 0) {
      ledarray_binary_debounce--;
      ledarray.SetBinary(ledarray_binary);
    } else {
      ledarray.Clear();
      for (uint8_t v = 0; v < NUM_VOICES; v++)
        for (uint8_t s = 0; s < PHASES_PER_STEP; s++)
          if (track_triggers_at(v, (uint8_t)(step * PHASES_PER_STEP + s))) ledarray.Set(v, 600);
    }
#endif
    ledarray.Update();

    // ---------- buttons + knobs (~250 Hz) ----------
#if PIKO_CLEAN_AUDIO
    const bool poll_controls = (uint32_t)(ui_now - last_controls_us) >= 4000;
    if (poll_controls) {
      last_controls_us = ui_now;
#if PIKO_USB_CONTROL
      auto& box = piko_control::box;
      if (box.waiting()) {
        // Change the internal tempo at the same block boundary as the voices.
        // External pulses remain authoritative; the physical UI stays live.
        uint16_t tempo = clean_transport.bpm();
        box.accepted = static_cast<int32_t>(time_us_32() - box.deadline_us) < 0 &&
            piko_control::apply(box.request, piko_audio_sample_count(), clean_transport.external(),
                                tempo, master_volume, voice, track, box.result);
        if (box.accepted && box.request.bpm != piko_control::keep) {
          clean_transport.set_bpm(tempo);
          bpm_set = tempo;
        }
        box.publish(false);
      }
#endif
#else
    if (clock_ms % 16 == 0) {
#endif
      input_shift.Read();
      for (uint8_t i = 0; i < NUM_BUTTONS; i++) input_button[i].Read();
      for (uint8_t k = 0; k < NUM_KNOBS; k++) input_knob[k].Read();

#if PIKO_CLEAN_AUDIO
      uint16_t chord = input_shift.On() ? piko_panel::shift : 0;
      for (uint8_t i = 0; i < NUM_BUTTONS; ++i)
        if (input_button[i].On()) chord |= 1u << i;
      if (chord != shift_ctx_last) {
        for (auto& knob : input_knob) knob.Capture();
        shift_ctx_last = chord;
      }
      piko_panel::update(chord, input_knob, piko_audio_sample_count(), current_track,
          track, voice, master_volume, [&](uint16_t tempo) {
            if (tempo == bpm_set) return;
            param_set_bpm(tempo);
            binary_readout.show(tempo - BPM_MIN, time_us_64(), PikoLedReadout::kTempoMs);
          }, piko_set_clock_input_ittybittymidi);
#else
      const bool shift_down = input_shift.On();
      bool shift = shift_down;
      const absolute_time_t now = get_absolute_time();
      if (input_shift.Rising()) {
        if (shift_tap_armed &&
            absolute_time_diff_us(shift_tap_released_at, now) <= SHIFT_DOUBLE_TAP_US) {
          per_track_fx_mode = true;
          shift_tap_armed = false;
        } else {
          per_track_fx_mode = false;
          shift_tap_armed = false;
          shift_tap_started_at = now;
        }
      }
      if (input_shift.Falling()) {
        if (per_track_fx_mode) {
          per_track_fx_mode = false;
        } else if (absolute_time_diff_us(shift_tap_started_at, now) <= SHIFT_DOUBLE_TAP_US) {
          shift_tap_released_at = now;
          shift_tap_armed = true;
        } else {
          shift_tap_armed = false;
        }
      }
      if (shift_tap_armed &&
          absolute_time_diff_us(shift_tap_released_at, now) > SHIFT_DOUBLE_TAP_US) {
        shift_tap_armed = false;
      }
      // Pickers stay active after releasing the modifier; their buttons are slots.
      if (picker != PICKER_NONE) shift = true;
      // pot-relock on context change (mirrors PikoBeats lockpots)
      int held = -1;
      for (uint8_t i = 0; i < NUM_BUTTONS; i++)
        if (input_button[i].On()) held = i;
      uint16_t ctx = held >= 0 ? (uint16_t)held : 0x1ff;
      if (shift) {
        if (per_track_fx_mode && input_button[0].On()) ctx = 0x200;
        else if (input_button[0].On()) ctx = 0x101;
        else if (input_button[1].On()) ctx = 0x102;
        else if (per_track_fx_mode && input_button[4].On()) ctx = 0x204;
        else if (per_track_fx_mode && input_button[5].On()) ctx = 0x205;
        else if (input_button[7].On()) ctx = 0x107;
        else ctx = 0x100;
      }
      if (ctx != shift_ctx_last) {
        for (uint8_t k = 0; k < NUM_KNOBS; k++) input_knob[k].Capture();
        shift_ctx_last = ctx;
      }
      bool changed = false;
      const uint32_t interrupt_state = spin_lock_blocking(state_lock);

      if (shift) {
        if (picker != PICKER_NONE) {
          show_binary(reverse_bits(session_flash[META_OCCUPIED]), PikoLedReadout::kHeldPageMs, 32);
          if (shift_down && input_button[6].On()) {
            if (!reset_button_was_held) {
              reset_started_at = get_absolute_time();
              reset_button_was_held = true;
              reset_completed_for_press = false;
            } else if (!reset_completed_for_press &&
                       absolute_time_diff_us(reset_started_at, get_absolute_time()) >= HOLD_ACTION_US) {
              if (per_track_fx_mode) {
                clear_working();
              } else if (has_return_draft) {
                unpack_load(return_draft);
                trace_snapshot(3, return_draft);
                has_return_draft = false;
                preview_slot = -1;
                picker = PICKER_NONE;
              }
              reset_completed_for_press = true;
            }
          } else if (picker == PICKER_SAVE && input_button[7].On() && input_shift.Rising()) {
            for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) return_draft[i] = save_source[i];
            has_return_draft = true;
            unpack_load(save_source);
            trace_snapshot(4, save_source, 500);
            picker = PICKER_LOAD;
            picker_indicator = 0x55;
            picker_indicator_until = make_timeout_time_ms(500);
            picker_slot = -1;
          } else {
            for (uint8_t i = 0; i < SESSION_SLOT_COUNT; i++) {
              if (!input_button[i].Rising()) continue;
              picker_slot = i;
              picker_slot_started_at = get_absolute_time();
              picker_slot_cancelled = false;
            }
            if (picker_slot >= 0) {
              for (uint8_t i = 0; i < SESSION_SLOT_COUNT; i++)
                if (i != picker_slot && input_button[i].On()) picker_slot_cancelled = true;
              if (shift_down) picker_slot_cancelled = true;
              if (input_button[picker_slot].Falling()) {
                const bool long_hold = absolute_time_diff_us(picker_slot_started_at, get_absolute_time()) >= HOLD_ACTION_US;
                const uint8_t slot = (uint8_t)picker_slot;
                if (!picker_slot_cancelled && picker == PICKER_LOAD) {
                  load_slot(slot);  // Short release auditions; long release accepts.
                  if (long_hold) picker = PICKER_NONE;
                } else if (!picker_slot_cancelled && long_hold) {
                  for (uint32_t i = 0; i < FLASH_PAGE_SIZE; i++) slot_page(slot)[i] = save_source[i];
                  session_flash[META_OCCUPIED] |= (uint8_t)(1u << slot);
                  update_session_meta();
                  session_write_pending = true;
                  unpack_load(save_source);
                  trace_snapshot(4, save_source);
                  preview_slot = slot;
                  has_return_draft = false;
                  picker = PICKER_NONE;
                } else if (!picker_slot_cancelled && slot_occupied(slot)) {
                  unpack_load(slot_page(slot));  // Short save-picker release auditions.
                  trace_snapshot(2, slot_page(slot));
                  preview_slot = slot;
                } else if (!picker_slot_cancelled) {
                  reset_settings();
                  preview_slot = -1;
                }
                picker_slot = -1;
              }
            }
          }
        } else if (per_track_fx_mode && input_button[7].On()) {  // SAVE picker
          if (input_button[7].Rising()) {
            pack_save(save_source);
            trace_snapshot(4, save_source, 500);
            picker = PICKER_SAVE;
            picker_indicator = 0xaa;
            picker_indicator_until = make_timeout_time_ms(500);
            picker_slot = -1;
          }
        } else if (per_track_fx_mode && input_button[0].On()) {  // FAT page
          show_binary(distortion_fat, PikoLedReadout::kHeldPageMs, 32);
          if (input_knob[2].Changed()) { distortion_fat = (uint8_t)kmap(2, 0, 255); changed = true; }
        } else if (input_button[0].On()) {     // TONE page
          if (input_knob[0].Changed()) { master_volume = kmap(0, 0, MASTER_MAX); changed = true; }
          if (input_knob[1].Changed()) { filter_fc = kmap(1, 0, LPF_MAX + 1); changed = true; }
          if (input_knob[2].Changed()) { distortion = kmap(2, 0, DISTORTION_MAX); changed = true; }
        } else if (input_button[1].On()) {     // CLOCK source
          if (input_knob[0].Changed()) {
            bool want_midi = input_knob[0].Value() > (input_knob[0].ValueMax() / 2);
            if (want_midi != piko_clock_input_ittybittymidi()) {
              clock_input_ittybittymidi = want_midi;
              reset_clock_timing();
              changed = true;
            }
          }
        } else if (per_track_fx_mode && input_button[4].On()) {  // REVERB page
          show_binary(track[current_track].reverb_amount, PikoLedReadout::kHeldPageMs, 32);
          if (input_knob[1].Changed()) {
            track[current_track].reverb_amount = normalize_fx_send((uint8_t)kmap(1, 0, 255));
            changed = true;
          }
        } else if (per_track_fx_mode && input_button[5].On()) {  // DELAY page
          show_binary(track[current_track].delay_amount, PikoLedReadout::kHeldPageMs, 32);
          if (input_knob[1].Changed()) {
            track[current_track].delay_amount = normalize_fx_send((uint8_t)kmap(1, 0, 255));
            changed = true;
          }
        } else if (per_track_fx_mode && input_button[6].On()) {  // CLEAR current
          if (!reset_button_was_held) {
            reset_started_at = get_absolute_time();
            reset_button_was_held = true;
            reset_completed_for_press = false;
          } else if (!reset_completed_for_press &&
                     absolute_time_diff_us(reset_started_at, get_absolute_time()) >= HOLD_ACTION_US) {
            clear_working();
            reset_completed_for_press = true;
            show_binary(0xff, PikoLedReadout::kFeedbackMs, 16000);
          }
        } else if (input_button[6].On()) {     // RETURN draft
          if (!reset_button_was_held) {
            reset_started_at = get_absolute_time();
            reset_button_was_held = true;
            reset_completed_for_press = false;
          } else if (!reset_completed_for_press &&
                     absolute_time_diff_us(reset_started_at, get_absolute_time()) >= HOLD_ACTION_US) {
            if (has_return_draft) {
              unpack_load(return_draft);
              trace_snapshot(3, return_draft);
              has_return_draft = false;
              preview_slot = -1;
            }
            reset_completed_for_press = true;
          }
        } else if (input_button[7].On()) {     // LOAD picker (hold)
          if (!save_button_was_held) {
            save_started_at = get_absolute_time();
            save_button_was_held = true;
            save_completed_for_press = false;
          } else if (!save_completed_for_press &&
                     absolute_time_diff_us(save_started_at, get_absolute_time()) >= HOLD_ACTION_US) {
            capture_return_draft();
            picker = PICKER_LOAD;
            picker_indicator = 0x55;
            picker_indicator_until = make_timeout_time_ms(500);
            save_completed_for_press = true;
            show_binary(0xff, PikoLedReadout::kFeedbackMs, 16000);
          }
        } else if (!input_button[4].On() && !input_button[5].On()) {
                                                // BPM / pitch / level (original shift)
          if (input_knob[0].Changed()) {
            uint16_t b = kmap(0, BPM_MIN, BPM_MAX);
            if (b != bpm_set) {
              param_set_bpm(b);
              show_binary((uint8_t)((bpm_set - BPM_MIN) & 0xff), PikoLedReadout::kTempoMs, 48000);
              changed = true;
            }
          }
          if (input_knob[1].Changed()) { voice[current_track].sampleincrement = kmap(1, PITCH_MIN, PITCH_MAX); changed = true; }
          if (input_knob[2].Changed()) { voice[current_track].level = kmap(2, 0, LEVEL_MAX); changed = true; }
        }
        if (!input_button[7].On()) {
          save_button_was_held = false;
          save_completed_for_press = false;
        }
        if (!input_button[6].On()) {
          reset_button_was_held = false;
          reset_completed_for_press = false;
        }
      } else {
        save_button_was_held = false;
        save_completed_for_press = false;
        uint32_t count = piko_audio_sample_count();
        for (uint8_t i = 0; i < NUM_BUTTONS; i++) {  // track edit (multi-hold ok)
          if (!input_button[i].On()) continue;
          current_track = i;
          if (input_knob[1].Changed()) {
            track[i].pattern_idx = (uint8_t)kmap(1, 0, NUMPATTERNS - 1);
            track[i].phase = 0;
            recompute_track(i);
            changed = true;
          }
          if (input_knob[2].Changed()) { track[i].phase = (uint8_t)kmap(2, 0, NUM_PHASES - 1); changed = true; }
          if (count && input_knob[0].Changed()) { voice[i].sample = (uint16_t)kmap(0, 0, count - 1); changed = true; }
        }
      }

      if (changed && clock_ms > 4000) debounce_saving = 0;  // (explicit save only)
      spin_unlock(state_lock, interrupt_state);
      (void)first_time;
#endif
    }

#if !PIKO_CLEAN_AUDIO
    update_distortion_stage();
    sleep_us(MAIN_LOOP_DELAY);
#endif
  }
}
