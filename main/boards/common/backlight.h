#pragma once

#include <cstdint>

namespace dualeye::backlight {

struct TransitionState {
    uint8_t current_brightness = 0;
    uint8_t target_brightness = 0;
};

constexpr bool ShouldAcceptBrightnessRequest(const TransitionState& state, uint8_t requested_brightness) {
    return state.target_brightness != requested_brightness;
}

}  // namespace dualeye::backlight

#ifndef BACKLIGHT_HOST_TEST_ONLY

#include <functional>
#include <driver/gpio.h>
#include <esp_timer.h>


class Backlight {
public:
    Backlight();
    ~Backlight();

    void RestoreBrightness();
    void SetBrightness(uint8_t brightness, bool permanent = false);
    inline uint8_t brightness() const { return brightness_; }

protected:
    void OnTransitionTimer();
    virtual void SetBrightnessImpl(uint8_t brightness) = 0;

    esp_timer_handle_t transition_timer_ = nullptr;
    uint8_t brightness_ = 0;
    uint8_t target_brightness_ = 0;
    uint8_t step_ = 1;
};


class PwmBacklight : public Backlight {
public:
    PwmBacklight(gpio_num_t pin, bool output_invert = false, uint32_t freq_hz = 25000);
    ~PwmBacklight();

    void SetBrightnessImpl(uint8_t brightness) override;
};

#endif
