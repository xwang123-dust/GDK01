#include "minimal_runtime.h"

#include "config.h"

#include <inttypes.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "dualeye_minimal"

namespace dualeye_minimal {
namespace {

constexpr uint64_t kHeartbeatPeriodUs = 1000000ULL;

esp_timer_handle_t s_heartbeat_timer = nullptr;
uint32_t s_heartbeat_count = 0;

void ConfigureOutputPin(gpio_num_t pin, int level) {
    if (pin == GPIO_NUM_NC || pin < 0) {
        return;
    }

    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = (1ULL << pin);
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    ESP_ERROR_CHECK(gpio_set_level(pin, level));
}

void InitializeSurvivalPins() {
    ConfigureOutputPin(MCU_IO_CTRL, 1);
    ConfigureOutputPin(DISPLAY_BACKLIGHT_PIN, 0);

    if (AUDIO_ES8311_ES7210_VDD != GPIO_NUM_NC) {
        ConfigureOutputPin(AUDIO_ES8311_ES7210_VDD, 1);
    }

    ESP_LOGI(TAG,
             "Minimal runtime IO ready: mcu_io_ctrl=%d backlight=%d audio_vdd=%d",
             static_cast<int>(MCU_IO_CTRL),
             static_cast<int>(DISPLAY_BACKLIGHT_PIN),
             static_cast<int>(AUDIO_ES8311_ES7210_VDD));
}

void HeartbeatTimerCallback(void* arg) {
    (void)arg;
    ++s_heartbeat_count;
    ESP_LOGI(TAG, "Heartbeat tick=%" PRIu32 " uptime=%" PRIu32 "s", s_heartbeat_count, s_heartbeat_count);
}

void StartHeartbeatTimer() {
    if (s_heartbeat_timer != nullptr) {
        return;
    }

    esp_timer_create_args_t timer_args = {
        .callback = HeartbeatTimerCallback,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "dualeye_hb",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &s_heartbeat_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_heartbeat_timer, kHeartbeatPeriodUs));
}

}  // namespace

void Run() {
    ESP_LOGI(TAG, "Starting EVT2 minimal runtime");
    InitializeSurvivalPins();
    StartHeartbeatTimer();
    ESP_LOGI(TAG, "Minimal runtime started, heartbeat interval=1s");

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

}  // namespace dualeye_minimal
