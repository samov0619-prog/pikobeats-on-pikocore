#include "PikoAudioOutput.h"
#include "PikoTiming.h"
#include "PikoSequencer.h"
#include "fake_sdk.h"
#include <cstdio>
#include <cstdlib>

namespace {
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
  check(block.latency_frames == 40, "latency is block plus measured render reserve");
  const uint64_t period = piko_timing::divide_q32(193017, 133 * 32);
  check(block.input_time_q32 == (calls == 0 ? uint64_t(0) - 8 * period : 24 * period),
        "input window moves with guard, including the first partial block");
  check(block.silent_prefix_frames == (calls == 0 ? 8u : 0u), "only pre-stream samples are skipped");
  const uint32_t last_input_us = (block.input_time_q32 + (count - 1) * period) >> 32;
  check(last_input_us <= fake_us, "all input samples are already observable before rendering");
  // First stream edge must have the SAME latency as every later edge.
  for (size_t i = 0; i < count; ++i) pcm[i] = 0;
  cursor.render(transport, block.input_time_q32, period, count,
      [](uint32_t us, piko_sequence::Event& e) { return events.pop_due(us, e); },
      [&](uint8_t, size_t i) { pcm[i] = 12345; },
      [](uint8_t) {}, [](size_t) {}, true, block.silent_prefix_frames);
  check(pcm[calls == 0 ? 8 : 1] == 12345,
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
  fake_us = 1043;
  check(!piko_audio_output_service() && calls == 0, "initial block also waits for its input window");
  fake_us = 1044;
  check(piko_audio_output_service() && calls == 1, "initial partial block commits before first chain");
  fake_us = 1452;
  fake_complete(0);
  fake_irq();
  check(!piko_audio_output_service() && calls == 1, "job waits instead of speculatively rendering future Sync");
  fake_us = 2495;
  check(piko_audio_output_service() && calls == 2, "closed input window renders before its output deadline");
  check(fake_dma.ch[1].busy && !fake_dma.ch[0].busy, "partner keeps playing during deferred foreground render");
  check(piko_audio_output_stats().latency_frames == 40, "reported latency matches actual scheduling");
  piko_audio_output_pause(PIKO_AUDIO_PAUSE_FLASH, true);
  std::puts("PASS: latency can shrink independently of block size, without predicting input");
}
