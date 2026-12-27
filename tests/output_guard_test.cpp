#include "PikoAudioOutput.h"
#include "PikoTiming.h"
#include "PikoSequencer.h"
#include "fake_sdk.h"
#include <cstdio>
#include <cstdlib>

namespace {
#if PIKO_FIR_2X
constexpr uint guard = 22, latency = 64, first_ready = 409, second_ready = 1860;
#else
constexpr uint guard = 8, latency = 40, first_ready = 1044, second_ready = 2495;
#endif
uint calls = 0;
piko_sequence::Transport transport;
piko_sequence::RenderCursor cursor;
piko_sequence::Events<4> events;
void check(bool value, const char* message) {
  if (!value) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}
void render(int16_t* pcm, size_t count, const PikoAudioBlock& block) {
  check(!fake_lock.held, "short-guard render has IRQs enabled");
  check(block.latency_frames == latency, "latency includes guard and filter delay");
  const uint64_t period = piko_timing::divide_q32(6032, 133);
  check(block.input_time_q32 == (calls == 0 ? uint64_t(0) - guard * period : (32 - guard) * period),
        "input window moves with guard, including the first partial block");
  check(block.silent_prefix_frames == (calls == 0 ? guard : 0u), "only pre-stream samples are skipped");
  const uint32_t last_input_us = (block.input_time_q32 + (count - 1) * period) >> 32;
  check(last_input_us <= fake_us, "all input samples are already observable before rendering");
  // First stream edge must have the SAME latency as every later edge.
  for (size_t i = 0; i < count; ++i) pcm[i] = 0;
  cursor.render(transport, block.input_time_q32, period, count,
      [](uint32_t us, piko_sequence::Event& e) { return events.pop_due(us, e); },
      [&](uint8_t, size_t i) { pcm[i] = 12345; },
      [](uint8_t) {}, [] {}, [](size_t) {}, true, block.silent_prefix_frames);
  // The second edge at 1100 us falls on input frame 25.
  check(pcm[calls == 0 ? guard : guard + 25 - 32] == 12345,
        "first and subsequent captured edges select the expected DMA frame");
  fake_us += 50;
  ++calls;
}
}
int main() {
  transport.reset(0, 120, false, true, true);
  cursor.reset(1, 0);
  events.push({0, piko_sequence::Kind::Analog, 0, 1});
  events.push({1100, piko_sequence::Kind::Analog, 0, 1});
  piko_audio_output_init(20, 22050, render);
  piko_audio_output_service();
  fake_us = first_ready - 1;
  check(!piko_audio_output_service() && calls == 0, "initial block also waits for its input window");
  fake_us = first_ready;
  check(piko_audio_output_service() && calls == 1, "initial partial block commits before first chain");
  fake_us = 1452;
  fake_complete(0);
  fake_irq();
  fake_us = second_ready - 1;
  check(!piko_audio_output_service() && calls == 1, "job waits instead of speculatively rendering future Sync");
  fake_us = second_ready;
  check(piko_audio_output_service() && calls == 2, "closed input window renders before its output deadline");
  check(fake_dma.ch[1].busy && !fake_dma.ch[0].busy, "partner keeps playing during deferred foreground render");
  check(piko_audio_output_stats().latency_frames == latency, "reported latency matches actual scheduling");
#if PIKO_FIR_2X
  // Block zero is silent. Both impulse centres must reach the third DMA
  // block at frames 64 and 89, including FIR history from the partial block.
  const auto* out = fake_dma.ch[0].read_addr;
  const auto peak = piko_pcm::to_pwm(12345, 3015);
  check(out[0] == peak && out[50] == peak, "FIR G22 preserves first and subsequent G32 bypass deadlines");
#endif
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, true);
  std::puts("PASS: latency can shrink independently of block size, without predicting input");
}
