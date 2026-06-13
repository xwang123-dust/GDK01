#include "display_test.h"

#include <esp_log.h>
#include <utility>

namespace dualeye_test {

namespace {
constexpr const char* TAG = "dualeye_display_test";
}

DisplayTest::DisplayTest(bool use_pwm_backlight,
                         SetDisplayPowerFn set_display_power_fn,
                         SetBacklightGpioFn set_backlight_gpio_fn,
                         GetPwmBacklightFn get_pwm_backlight_fn)
    : use_pwm_backlight_(use_pwm_backlight),
      set_display_power_fn_(std::move(set_display_power_fn)),
      set_backlight_gpio_fn_(std::move(set_backlight_gpio_fn)),
      get_pwm_backlight_fn_(std::move(get_pwm_backlight_fn)) {
}

void DisplayTest::OnClick() {
    if (!set_display_power_fn_) {
        ESP_LOGW(TAG, "set_display_power_fn is null");
        return;
    }

    if (!use_pwm_backlight_) {
        screen_on_ = !screen_on_;
        if (screen_on_) {
            set_display_power_fn_(true);
            if (set_backlight_gpio_fn_) {
                set_backlight_gpio_fn_(true);
            }
        } else {
            if (set_backlight_gpio_fn_) {
                set_backlight_gpio_fn_(false);
            }
            set_display_power_fn_(false);
        }
        ESP_LOGI(TAG, "GPIO backlight display toggle: %s", screen_on_ ? "ON" : "OFF");
        return;
    }

    if (!get_pwm_backlight_fn_) {
        ESP_LOGW(TAG, "get_pwm_backlight_fn is null");
        return;
    }

    Backlight* backlight = get_pwm_backlight_fn_();
    if (backlight == nullptr) {
        ESP_LOGW(TAG, "PWM backlight is null");
        return;
    }

    const uint8_t current = backlight->brightness();
    if (current == 0) {
        const uint8_t restore = (pwm_restore_brightness_ == 0) ? 100 : pwm_restore_brightness_;
        set_display_power_fn_(true);
        backlight->SetBrightness(restore);
        screen_on_ = true;
        ESP_LOGI(TAG, "PWM backlight restore: 0%% -> %u%%", restore);
        return;
    }

    const uint8_t next = (current > 10) ? static_cast<uint8_t>(current - 10) : 0;
    backlight->SetBrightness(next);
    if (next > 0) {
        pwm_restore_brightness_ = next;
        set_display_power_fn_(true);
        screen_on_ = true;
        ESP_LOGI(TAG, "PWM backlight dim: %u%% -> %u%%", current, next);
    } else {
        pwm_restore_brightness_ = current;
        set_display_power_fn_(false);
        screen_on_ = false;
        ESP_LOGI(TAG, "PWM backlight dim: %u%% -> 0%%, display off", current);
    }
}

}  // namespace dualeye_test
