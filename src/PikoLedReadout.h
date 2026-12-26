#pragma once

#include <cstdint>

// Wall-clock lifetime: UI work, audio blocks and BPM do not extend a readout.
class PikoLedReadout {
 public:
  static constexpr uint32_t kTempoMs = 750;
  static constexpr uint32_t kFeedbackMs = 500;
  static constexpr uint32_t kHeldPageMs = 8;  // Refreshed by the 4 ms control poll.

  void show(uint8_t value, uint64_t now_us, uint32_t duration_ms) {
    value_ = value;
    until_us_ = now_us + uint64_t(duration_ms) * 1000;
  }
  bool active(uint64_t now_us) const { return now_us < until_us_; }
  uint8_t value() const { return value_; }

 private:
  uint64_t until_us_ = 0;
  uint8_t value_ = 0;
};
