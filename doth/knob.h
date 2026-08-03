#include "pico/time.h"

class Knob {
  uint8_t input;
  uint16_t val[2];  // 0 = current value, 1 = last value
  uint16_t val_max;
  uint16_t alpha;
  uint32_t last_sample_us;
  bool locked;
  bool changed;

  static constexpr uint16_t kPickupDelta = 100;  // ~2.5% of the ADC range
  static constexpr uint16_t kChangeDelta = 32;   // ~0.8%, matching PikoBeats
  static constexpr uint32_t kSamplePeriodUs = 30000;

 public:
  void Init(uint8_t input_, uint16_t alpha_) {
    input = input_;  // 0, 1, or 2
    alpha = alpha_;
    adc_gpio_init(input + 26);  // GPIO 26, 27, or 28
    val_max = 4095;
    val[0] = 0;
    val[1] = 0;
    last_sample_us = 0;
    locked = true;
    changed = false;
  }

  void Capture() {
    adc_select_input(input);
    adc_read();  // The mux's first conversion may belong to the previous channel.
    uint32_t total = 0;
    for (uint8_t i = 0; i < 20; ++i) total += 4095 - adc_read();
    val[0] = (uint16_t)(total / 20);
    val[1] = val[0];
    locked = true;
    changed = false;
  }

  uint16_t Value() { return val[1]; }
  uint16_t ValueMax() { return val_max; }
  void Read() {
    const uint32_t now = time_us_32();
    if (now - last_sample_us < kSamplePeriodUs) {
      changed = false;
      return;
    }
    last_sample_us = now;

    adc_select_input(input);
    adc_read();
    uint32_t total = 0;
    for (uint8_t i = 0; i < 20; ++i) total += 4095 - adc_read();
    val[0] = (uint16_t)(total / 20);

    const uint16_t delta = (uint16_t)abs((int)val[0] - (int)val[1]);
    if (locked) {
      changed = delta > kPickupDelta;
      if (changed) locked = false;
    } else {
      changed = delta > kChangeDelta;
    }
    if (changed) {
      val[1] = val[0];
    }
  }
  bool Changed() {
    return changed;
  }
};
