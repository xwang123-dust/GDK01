#include "cit_unity_button_env.h"

#include "../../config.h"
#include "button.h"

#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <esp_log.h>
#include <memory>

namespace dualeye_cit_unity {

namespace {
constexpr const char* TAG = "cit_button_env";
constexpr EventBits_t kBootSingleClickBit = BIT0;
constexpr EventBits_t kBootDoubleClickBit = BIT1;
constexpr EventBits_t kBootLongPressBit = BIT2;
constexpr EventBits_t kPwrSingleClickBit = BIT3;
constexpr EventBits_t kButtonAllEventBits = kBootSingleClickBit | kBootDoubleClickBit | kBootLongPressBit | kPwrSingleClickBit;

class CitUnityBootButtonEnv {
public:
    void Initialize() {
        if (initialized_) {
            return;
        }

        events_ = xEventGroupCreate();
        if (events_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create button event group");
            return;
        }

        boot_button_ = std::make_unique<Button>(BOOT_BUTTON_GPIO, false, BOARD_CIT_UNITY_BUTTON_LONG_PRESS_MS, 0, false);
        boot_button_->OnClick([this]() {
            xEventGroupSetBits(events_, kBootSingleClickBit);
        });
        boot_button_->OnDoubleClick([this]() {
            xEventGroupSetBits(events_, kBootDoubleClickBit);
        });
        boot_button_->OnLongPress([this]() {
            xEventGroupSetBits(events_, kBootLongPressBit);
        });

        pwr_button_ = std::make_unique<Button>(PWR_BUTTON_GPIO, false, BOARD_CIT_UNITY_BUTTON_LONG_PRESS_MS, 0, false);
        pwr_button_->OnClick([this]() {
            xEventGroupSetBits(events_, kPwrSingleClickBit);
        });

        initialized_ = true;
        ESP_LOGI(TAG,
                 "Button env ready boot_gpio=%d pwr_gpio=%d",
                 static_cast<int>(BOOT_BUTTON_GPIO),
                 static_cast<int>(PWR_BUTTON_GPIO));
    }

    void ResetEvents() {
        if (events_ != nullptr) {
            xEventGroupClearBits(events_, kButtonAllEventBits);
        }
    }

    bool WaitFor(EventBits_t bit, uint32_t timeout_ms) {
        if (!initialized_ || events_ == nullptr) {
            return false;
        }

        const EventBits_t result = xEventGroupWaitBits(
            events_, bit, pdTRUE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
        return (result & bit) != 0;
    }

private:
    std::unique_ptr<Button> boot_button_;
    std::unique_ptr<Button> pwr_button_;
    EventGroupHandle_t events_ = nullptr;
    bool initialized_ = false;
};

CitUnityBootButtonEnv& button_gpio_boot_env() {
    static CitUnityBootButtonEnv env;
    return env;
}
}  // namespace

void button_gpio_init() {
    button_gpio_boot_env().Initialize();
}

void button_gpio_reset_events() {
    button_gpio_boot_env().ResetEvents();
}

bool button_gpio_boot_wait_single_click(uint32_t timeout_ms) {
    return button_gpio_boot_env().WaitFor(kBootSingleClickBit, timeout_ms);
}

bool button_gpio_boot_wait_double_click(uint32_t timeout_ms) {
    return button_gpio_boot_env().WaitFor(kBootDoubleClickBit, timeout_ms);
}

bool button_gpio_boot_wait_long_press(uint32_t timeout_ms) {
    return button_gpio_boot_env().WaitFor(kBootLongPressBit, timeout_ms);
}

bool button_gpio_pwr_wait_single_click(uint32_t timeout_ms) {
    return button_gpio_boot_env().WaitFor(kPwrSingleClickBit, timeout_ms);
}

}  // namespace dualeye_cit_unity
