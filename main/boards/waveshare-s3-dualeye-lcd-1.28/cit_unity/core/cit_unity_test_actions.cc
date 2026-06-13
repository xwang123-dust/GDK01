#include "cit_unity_test_actions.h"

#include "../env/cit_unity_audio_env.h"
#include "../env/cit_unity_bt_env.h"
#include "../env/cit_unity_board_env.h"
#include "../env/cit_unity_button_env.h"
#include "../env/cit_unity_wifi_env.h"

#include <inttypes.h>
#include <esp_chip_info.h>
#include <esp_log.h>

namespace dualeye_cit_unity {

namespace {
constexpr const char* TAG = "cit_actions";
}

bool cit_unity_run_soc_smoke() {
    esp_chip_info_t chip_info = {};
    esp_chip_info(&chip_info);

    ESP_LOGI(TAG,
             "SOC smoke model=%d revision=%u cores=%u features=0x%" PRIx32,
             static_cast<int>(chip_info.model),
             static_cast<unsigned>(chip_info.revision),
             static_cast<unsigned>(chip_info.cores),
             chip_info.features);

    if (chip_info.model != CHIP_ESP32S3) {
        ESP_LOGE(TAG, "Unexpected chip model: %d", static_cast<int>(chip_info.model));
        return false;
    }
    if (chip_info.cores == 0) {
        ESP_LOGE(TAG, "No CPU core detected");
        return false;
    }
    if ((chip_info.features & CHIP_FEATURE_WIFI_BGN) == 0) {
        ESP_LOGE(TAG, "Wi-Fi feature flag is missing");
        return false;
    }
    return true;
}

bool cit_unity_run_boot_single_click(uint32_t timeout_ms) {
    button_gpio_init();
    button_gpio_reset_events();
    ESP_LOGI(TAG, "Please trigger BOOT single click within %u ms", static_cast<unsigned>(timeout_ms));
    return button_gpio_boot_wait_single_click(timeout_ms);
}

bool cit_unity_run_boot_double_click(uint32_t timeout_ms) {
    button_gpio_init();
    button_gpio_reset_events();
    ESP_LOGI(TAG, "Please trigger BOOT double click within %u ms", static_cast<unsigned>(timeout_ms));
    return button_gpio_boot_wait_double_click(timeout_ms);
}

bool cit_unity_run_boot_long_press(uint32_t timeout_ms, uint32_t long_press_ms) {
    button_gpio_init();
    button_gpio_reset_events();
    ESP_LOGI(TAG,
             "Please trigger BOOT long press within %u ms, threshold=%u ms",
             static_cast<unsigned>(timeout_ms),
             static_cast<unsigned>(long_press_ms));
    return button_gpio_boot_wait_long_press(timeout_ms);
}

bool cit_unity_run_pwr_single_click(uint32_t timeout_ms) {
    button_gpio_init();
    button_gpio_reset_events();
    ESP_LOGI(TAG, "Please trigger PWR single click within %u ms", static_cast<unsigned>(timeout_ms));
    return button_gpio_pwr_wait_single_click(timeout_ms);
}

bool cit_unity_run_keypad_boot_and_pwr(uint32_t timeout_ms) {
    button_gpio_init();
    button_gpio_reset_events();

    ESP_LOGI(TAG,
             "Please trigger BOOT and PWR single click within %u ms",
             static_cast<unsigned>(timeout_ms));

    const bool boot_ok = button_gpio_boot_wait_single_click(timeout_ms);
    const bool pwr_ok = button_gpio_pwr_wait_single_click(timeout_ms);
    if (!boot_ok) {
        ESP_LOGE(TAG, "Timed out waiting for BOOT single click");
    }
    if (!pwr_ok) {
        ESP_LOGE(TAG, "Timed out waiting for PWR single click");
    }
    return boot_ok && pwr_ok;
}

bool cit_unity_run_sleep_wake_test(uint16_t item_id) {
    return cit_unity_board_env_run_sleep_wake_test(item_id);
}

bool cit_unity_run_charge_test(CitUnityChargeSnapshot* snapshot) {
    return cit_unity_board_env_show_charge_snapshot(snapshot);
}

bool cit_unity_run_lcd_backlight_test(uint8_t* brightness_after) {
    return cit_unity_board_env_cycle_backlight(brightness_after);
}

bool cit_unity_run_lcd_pattern_test() {
    return cit_unity_board_env_show_lcd_pattern();
}

bool cit_unity_run_rgb_led_test() {
    return cit_unity_board_env_run_rgb_led_pattern();
}

bool cit_unity_run_nfc_test(CitUnityNfcSnapshot* snapshot, uint32_t timeout_ms) {
    return cit_unity_board_env_run_nfc_scan(snapshot, timeout_ms);
}

bool cit_unity_run_touchpad_test(CitUnityTouchSnapshot* snapshot, uint32_t timeout_ms) {
    return cit_unity_board_env_run_touchpad_test(snapshot, timeout_ms);
}

bool cit_unity_run_motion_sensor_test(CitUnityMotionSnapshot* snapshot, uint32_t timeout_ms) {
    return cit_unity_board_env_run_motion_test(snapshot, timeout_ms);
}

bool cit_unity_run_servo_test() {
    return cit_unity_board_env_run_servo_test();
}

bool cit_unity_start_speaker_test() {
    return cit_unity_audio_env_start_speaker_loop();
}

void cit_unity_stop_speaker_test() {
    cit_unity_audio_env_stop_speaker_loop();
}

void cit_unity_flush_audio_test_state() {
    cit_unity_audio_env_flush_audio_state();
}

bool cit_unity_start_speaker_loopback_test(uint32_t record_ms) {
    return cit_unity_audio_env_start_loopback(record_ms);
}

CitUnityAudioLoopbackPhase cit_unity_get_speaker_loopback_phase() {
    return cit_unity_audio_env_get_loopback_phase();
}

bool cit_unity_advance_speaker_loopback_phase() {
    return cit_unity_audio_env_request_loopback_playback();
}

void cit_unity_stop_speaker_loopback_test() {
    cit_unity_audio_env_stop_loopback();
}

bool cit_unity_run_wlan_scan_test(CitUnityWifiScanSummary* summary) {
    return cit_unity_wifi_env_scan(summary);
}

bool cit_unity_run_ble_scan_test(CitUnityBleScanSummary* summary) {
    return cit_unity_bt_env_scan(summary);
}

}  // namespace dualeye_cit_unity
