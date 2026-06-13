#pragma once

#include <cstdint>
#include <functional>

#include "backlight.h"

namespace dualeye_test {

class DisplayTest {
public:
    using SetDisplayPowerFn = std::function<void(bool on)>;
    using SetBacklightGpioFn = std::function<void(bool on)>;
    using GetPwmBacklightFn = std::function<Backlight*()>;

    DisplayTest(bool use_pwm_backlight,
                SetDisplayPowerFn set_display_power_fn,
                SetBacklightGpioFn set_backlight_gpio_fn,
                GetPwmBacklightFn get_pwm_backlight_fn);

    void OnClick();

private:
    bool use_pwm_backlight_ = false;
    bool screen_on_ = true;
    uint8_t pwm_restore_brightness_ = 100;
    SetDisplayPowerFn set_display_power_fn_;
    SetBacklightGpioFn set_backlight_gpio_fn_;
    GetPwmBacklightFn get_pwm_backlight_fn_;
};

}  // namespace dualeye_test
