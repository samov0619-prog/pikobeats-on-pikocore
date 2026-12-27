#include "fake_sdk.h"
#include "doth/led.h"
#include "doth/ledarray.h"
#include "PikoLedReadout.h"
#include <cstdio>

static uint16_t level(uint pin) {
  return pwm_hw->slice[pwm_gpio_to_slice_num(pin)].cc >> (16 * pwm_gpio_to_channel(pin));
}

int main() {
  // Sentinel audio slice must survive LED initialization and all updates.
  pwm_config audio = pwm_get_default_config();
  pwm_config_set_wrap(&audio, 3015);
  pwm_init(2, &audio, true);
  pwm_set_gpio_level(20, 1508);
  pwm_config_set_wrap(&audio, 6031);
  pwm_init(3, &audio, true);
  pwm_init(4, &audio, true);
  LEDArray leds;
  leds.Init();
  for (uint pin = 12; pin < 20; ++pin) {
    assert(pwm_gpio_to_slice_num(pin) != 2);
    assert(pwm_hw->slice[pwm_gpio_to_slice_num(pin)].wrap == 255);
    assert(level(pin) == 0);
  }
  leds.Set(0, 600);
  for (uint i = 0; i < 1000; ++i) {
    leds.Update();
    assert(level(12) == 153);  // Constant duty, not a 256-UI-tick envelope.
    for (uint pin = 13; pin < 20; ++pin) assert(level(pin) == 0);
  }
  for (uint mask = 0; mask < 256; ++mask) {
    leds.SetBinary(mask);
    leds.Update();
    for (uint i = 0; i < 8; ++i)
      assert(level(12 + i) == ((mask & (128u >> i)) ? 256 : 0));
  }
  leds.Clear();
  leds.Update();
  for (uint pin = 12; pin < 20; ++pin) assert(level(pin) == 0);
  leds.On(3);
  for (uint pin = 12; pin < 20; ++pin) assert(level(pin) == (pin == 15 ? 256 : 0));
  assert(pwm_hw->slice[2].wrap == 3015 && level(20) == 1508);
  assert(pwm_hw->slice[2].enabled);
  for (uint i = 3; i <= 4; ++i)
    assert(pwm_hw->slice[i].enabled && pwm_hw->slice[i].wrap == 6031);

  PikoLedReadout readout;
  assert(!readout.active(0));
  // Include uptime across the 32-bit microsecond wrap.
  for (uint64_t start : {uint64_t(0), uint64_t(UINT32_MAX) - 1000}) {
    readout.show(42, start, PikoLedReadout::kTempoMs);
    assert(readout.value() == 42);
    for (uint64_t t = start; t < start + 750000; t += 250)
      assert(readout.active(t));
    assert(!readout.active(start + 750000));
    // A real change extends the deadline; checking/skipping UI ticks does not.
    readout.show(43, start + 500000, PikoLedReadout::kTempoMs);
    assert(readout.active(start + 1249999));
    assert(!readout.active(start + 1250000));
    assert(!readout.active(start + 12000000));
    readout.show(255, start, PikoLedReadout::kFeedbackMs);
    assert(readout.active(start + 499999));
    assert(!readout.active(start + 500000));
    readout.show(1, start, PikoLedReadout::kHeldPageMs);
    readout.show(2, start + 4000, PikoLedReadout::kHeldPageMs);
    assert(readout.value() == 2 && readout.active(start + 11999));
    assert(!readout.active(start + 12000));
  }
  std::puts("PASS: steady LED PWM, audio isolation, exact wall-clock readout expiry");
}
