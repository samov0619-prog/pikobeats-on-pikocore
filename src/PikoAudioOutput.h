#pragma once

#include <stddef.h>
#include <stdint.h>

#if PIKO_FIR_2X
#include "PikoFir2x.h"
constexpr size_t PIKO_AUDIO_FILTER_DELAY = piko_pcm::Fir2x::kDelayFrames;
#else
constexpr size_t PIKO_AUDIO_FILTER_DELAY = 0;
#endif

constexpr size_t PIKO_AUDIO_BLOCK_FRAMES = 32;
#ifndef PIKO_AUDIO_RENDER_GUARD_FRAMES
#define PIKO_AUDIO_RENDER_GUARD_FRAMES 32
#endif
static_assert(PIKO_AUDIO_RENDER_GUARD_FRAMES >= 0 &&
              PIKO_AUDIO_RENDER_GUARD_FRAMES <= PIKO_AUDIO_BLOCK_FRAMES,
              "Render guard must fit the two-buffer pipeline");
constexpr size_t PIKO_AUDIO_LATENCY_FRAMES =
    PIKO_AUDIO_BLOCK_FRAMES + PIKO_AUDIO_RENDER_GUARD_FRAMES + PIKO_AUDIO_FILTER_DELAY;

enum PikoAudioPause : uint32_t {
  PIKO_AUDIO_PAUSE_BANK = 1,
  PIKO_AUDIO_PAUSE_FLASH = 2,
};

struct PikoAudioOutputStats {
  uint32_t sample_rate_millihz;
  uint32_t pwm_hz;
  uint32_t block_us;
  uint32_t blocks;
  uint32_t underruns;
  uint32_t max_render_us;
  uint32_t min_remaining_us;
  uint32_t pauses;
  uint32_t latency_frames;
  uint32_t max_irq_us;
  uint32_t max_service_delay_us;
};

struct PikoAudioBlock {
  uint32_t epoch;
  // Q32 microseconds, wrapping with time_us_32(). latency_frames includes
  // the filter's group delay, in input frames, for output event deadlines.
  uint64_t input_time_q32;
  uint64_t us_per_frame_q32;
  uint32_t latency_frames;
  uint32_t silent_prefix_frames;  // initial input times before stream start
};

using PikoAudioRender = void (*)(int16_t* frames, size_t count, const PikoAudioBlock& block);
// Called under output_lock: hardware cleanup only, no output/state APIs.
using PikoAudioStopped = void (*)();
// Snapshot caller's initial control state before publishing a new stream epoch.
// Same lock/IRQ restrictions as PikoAudioStopped; no rendering or output APIs.
using PikoAudioStarted = void (*)();

// Init/service/render run on core0, render with IRQs enabled and no output lock.
// Pause may run on either core; it stops DMA and waits for an in-flight render
// before returning, so callers may then change/erase its flash-backed bank.
void piko_audio_output_init(unsigned pin, uint32_t sample_rate, PikoAudioRender render,
                            PikoAudioStopped stopped = nullptr,
                            PikoAudioStarted started = nullptr);
// True only when a rendered block was committed; publish its side effects then.
bool piko_audio_output_service();
void piko_audio_output_pause(PikoAudioPause reason, bool paused);
bool piko_audio_output_paused();
// Zero while stopped; scheduled GPIO/MIDI events must check their stream epoch.
uint32_t piko_audio_output_running_epoch();
PikoAudioOutputStats piko_audio_output_stats();
