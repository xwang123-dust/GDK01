#pragma once

#include <stdint.h>

namespace dualeye_cit_unity {

struct CitUnityChargeSnapshot {
    int battery_level = -1;
    bool charging = false;
    bool discharging = false;
    bool has_temperature = false;
    float temperature_c = 0.0f;
};

struct CitUnityNfcSnapshot {
    bool ready = false;
    bool tag_detected = false;
    char uid_hex[16] = {0};
    uint8_t sak = 0;
};

struct CitUnityTouchSnapshot {
    bool detected = false;
    char detail[32] = {0};
};

struct CitUnityMotionSnapshot {
    bool detected = false;
    bool shake = false;
    bool anymotion = false;
    float x_g = 0.0f;
    float y_g = 0.0f;
    float z_g = 0.0f;
};

struct CitUnitySleepWakeRestore {
    bool pending = false;
    uint16_t item_id = 0;
    bool wakeup_ok = false;
    int wakeup_cause = -1;
};

bool cit_unity_board_env_init();
bool cit_unity_board_env_show_charge_snapshot(CitUnityChargeSnapshot* snapshot);
bool cit_unity_board_env_cycle_backlight(uint8_t* brightness_after);
bool cit_unity_board_env_show_lcd_pattern();
bool cit_unity_board_env_run_rgb_led_pattern();
bool cit_unity_board_env_run_nfc_scan(CitUnityNfcSnapshot* snapshot, uint32_t timeout_ms);
bool cit_unity_board_env_run_touchpad_test(CitUnityTouchSnapshot* snapshot, uint32_t timeout_ms);
bool cit_unity_board_env_run_motion_test(CitUnityMotionSnapshot* snapshot, uint32_t timeout_ms);
bool cit_unity_board_env_run_servo_test();
bool cit_unity_board_env_run_sleep_wake_test(uint16_t item_id);
bool cit_unity_board_env_take_sleep_wake_restore(CitUnitySleepWakeRestore* restore);
void cit_unity_board_env_log_version_summary();
void cit_unity_board_env_log_version_gd();

}  // namespace dualeye_cit_unity
