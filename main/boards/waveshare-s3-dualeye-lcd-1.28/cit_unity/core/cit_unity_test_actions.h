#pragma once

#include "../env/cit_unity_audio_env.h"
#include "../env/cit_unity_board_env.h"
#include "../env/cit_unity_bt_env.h"
#include "../env/cit_unity_wifi_env.h"

#include <stdint.h>

namespace dualeye_cit_unity {

bool cit_unity_run_soc_smoke();
bool cit_unity_run_boot_single_click(uint32_t timeout_ms);
bool cit_unity_run_boot_double_click(uint32_t timeout_ms);
bool cit_unity_run_boot_long_press(uint32_t timeout_ms, uint32_t long_press_ms);
bool cit_unity_run_pwr_single_click(uint32_t timeout_ms);
bool cit_unity_run_keypad_boot_and_pwr(uint32_t timeout_ms);
bool cit_unity_run_sleep_wake_test(uint16_t item_id);
bool cit_unity_run_charge_test(CitUnityChargeSnapshot* snapshot);
bool cit_unity_run_lcd_backlight_test(uint8_t* brightness_after);
bool cit_unity_run_lcd_pattern_test();
bool cit_unity_run_rgb_led_test();
bool cit_unity_run_nfc_test(CitUnityNfcSnapshot* snapshot, uint32_t timeout_ms);
bool cit_unity_run_touchpad_test(CitUnityTouchSnapshot* snapshot, uint32_t timeout_ms);
bool cit_unity_run_motion_sensor_test(CitUnityMotionSnapshot* snapshot, uint32_t timeout_ms);
bool cit_unity_run_servo_test();
bool cit_unity_start_speaker_test();
void cit_unity_stop_speaker_test();
void cit_unity_flush_audio_test_state();
bool cit_unity_start_speaker_loopback_test(uint32_t record_ms);
CitUnityAudioLoopbackPhase cit_unity_get_speaker_loopback_phase();
bool cit_unity_advance_speaker_loopback_phase();
void cit_unity_stop_speaker_loopback_test();
bool cit_unity_run_wlan_scan_test(CitUnityWifiScanSummary* summary);
bool cit_unity_run_ble_scan_test(CitUnityBleScanSummary* summary);

}  // namespace dualeye_cit_unity
