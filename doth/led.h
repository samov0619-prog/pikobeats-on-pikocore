#if PIKO_CLEAN_AUDIO
#include "hardware/pwm.h"
#endif

class LED {
  uint8_t gpio;
  uint8_t state;
  uint8_t dim;
  uint8_t dim_i;

 public:
  void Init(uint8_t gpio_) {
    gpio = gpio_;
#if PIKO_CLEAN_AUDIO
    // GPIO12..19 use slices 6,7,0,1; audio GPIO20 uses slice 2.
    // 8-bit PWM runs at clk_sys / 256 (~520 kHz), without an IRQ.
    gpio_set_function(gpio, GPIO_FUNC_PWM);
    pwm_config config = pwm_get_default_config();
    pwm_config_set_wrap(&config, 255);
    pwm_init(pwm_gpio_to_slice_num(gpio), &config, true);
#else
    gpio_init(gpio);
    gpio_set_dir(gpio, GPIO_OUT);
#endif
    state = 0;
    dim = 0;
    dim_i = 0;
    Set(false);
  }

  uint8_t Val() { return dim; }

  void Update() {
#if PIKO_CLEAN_AUDIO
    // 255 means fully on, not a one-tick dark notch on every PWM cycle.
    pwm_set_gpio_level(gpio, dim == 255 ? 256 : dim);
#else
    dim_i++;
    if (dim_i < dim) {
      gpio_put(gpio, 1);
    } else {
      gpio_put(gpio, 0);
    }
#endif
  }

  void Set(bool on) {
#if PIKO_CLEAN_AUDIO
    pwm_set_gpio_level(gpio, on ? 256 : 0);
#else
    if (on) {
      gpio_put(gpio, 1);
    } else {
      gpio_put(gpio, 0);
    }
#endif
  }

  void SetDim(uint16_t dim_) {
    if (dim_ < 255) {
      dim = dim_;
    } else {
      dim = 255;
    }
  }
};
