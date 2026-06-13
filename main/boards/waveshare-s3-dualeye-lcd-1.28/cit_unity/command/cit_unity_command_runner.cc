#include "cit_unity_command_runner.h"

#include "../core/cit_unity_hcit_registry.h"
#include "../core/cit_unity_result_store.h"
#include "../core/cit_unity_test_actions.h"
#include "../env/cit_unity_board_env.h"
#include "../../config.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_system_console.h>
#include <esp_rom_uart.h>
#ifdef __cplusplus
extern "C" {
#endif
#include <unity_test_runner.h>
#ifdef __cplusplus
}
#endif
#include <cctype>
#include <cstring>
#include <cstdio>
#include <cstdlib>

namespace dualeye_cit_unity {

namespace {
constexpr const char* TAG = "cit_unity_cmd";
constexpr uint32_t kMenuTaskStackSize = 6144;
constexpr UBaseType_t kMenuTaskPriority = 5;
constexpr uint32_t kSpeakerLoopbackRecordMs = 3000;
constexpr uint32_t kPeripheralDetectTimeoutMs = 6000;

enum class ManualResult {
    kNone = 0,
    kPass,
    kFail,
};

void cit_unity_command_runner_trim(char* text) {
    if (text == nullptr) {
        return;
    }

    size_t len = std::strlen(text);
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' ' || text[len - 1] == '\t')) {
        text[--len] = '\0';
    }

    size_t start = 0;
    while (text[start] == ' ' || text[start] == '\t') {
        ++start;
    }
    if (start > 0) {
        std::memmove(text, text + start, len - start + 1);
    }
}

bool cit_unity_command_runner_read_line(char* buffer, size_t size) {
    if (buffer == nullptr || size == 0) {
        return false;
    }

    size_t index = 0;
    buffer[0] = '\0';
    while (true) {
        uint8_t c = 0;
        if (esp_rom_output_rx_one_char(&c) != 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (c == '\r' || c == '\n') {
            esp_system_console_put_char('\r');
            esp_system_console_put_char('\n');
            buffer[index] = '\0';
            cit_unity_command_runner_trim(buffer);
            return true;
        }

        if ((c == '\b' || c == 0x7f) && index > 0) {
            --index;
            buffer[index] = '\0';
            esp_system_console_put_char('\b');
            esp_system_console_put_char(' ');
            esp_system_console_put_char('\b');
            continue;
        }

        if (!std::isprint(static_cast<unsigned char>(c))) {
            continue;
        }

        if (index + 1 >= size) {
            continue;
        }

        buffer[index++] = static_cast<char>(c);
        buffer[index] = '\0';
        esp_system_console_put_char(static_cast<char>(c));
    }
}

bool cit_unity_command_runner_read_line_with_timeout(char* buffer, size_t size, size_t* inout_index, uint32_t timeout_ms) {
    if (buffer == nullptr || size == 0) {
        return false;
    }
    if (inout_index == nullptr) {
        return false;
    }

    size_t index = *inout_index;
    if (index >= size) {
        index = 0;
        buffer[0] = '\0';
    }
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);

    while (xTaskGetTickCount() < deadline) {
        uint8_t c = 0;
        if (esp_rom_output_rx_one_char(&c) != 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (c == '\r' || c == '\n') {
            esp_system_console_put_char('\r');
            esp_system_console_put_char('\n');
            buffer[index] = '\0';
            cit_unity_command_runner_trim(buffer);
            *inout_index = 0;
            return true;
        }

        if ((c == '\b' || c == 0x7f) && index > 0) {
            --index;
            buffer[index] = '\0';
            *inout_index = index;
            esp_system_console_put_char('\b');
            esp_system_console_put_char(' ');
            esp_system_console_put_char('\b');
            continue;
        }

        if (!std::isprint(static_cast<unsigned char>(c))) {
            continue;
        }

        if (index + 1 >= size) {
            continue;
        }

        buffer[index++] = static_cast<char>(c);
        buffer[index] = '\0';
        *inout_index = index;
        esp_system_console_put_char(static_cast<char>(c));
    }

    return false;
}

void cit_unity_command_runner_to_lower(char* text) {
    if (text == nullptr) {
        return;
    }
    for (size_t i = 0; text[i] != '\0'; ++i) {
        text[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
    }
}

bool cit_unity_command_runner_parse_number(const char* text, int* out_value) {
    if (text == nullptr || out_value == nullptr || text[0] == '\0') {
        return false;
    }
    for (size_t i = 0; text[i] != '\0'; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) {
            return false;
        }
    }
    *out_value = std::atoi(text);
    return true;
}

void cit_unity_command_runner_print_main_menu() {
    ESP_LOGI(TAG, "Factory HCIT Menu");
    ESP_LOGI(TAG, "  1. PCBA Main");
    ESP_LOGI(TAG, "  2. SubBoard B1");
    ESP_LOGI(TAG, "  3. LCD Precheck");
    ESP_LOGI(TAG, "  4. ASSY Main");
    ESP_LOGI(TAG, "  5. Version");
    ESP_LOGI(TAG, "  6. USB Mode");
    ESP_LOGI(TAG, "  7. Diagnostics");
    ESP_LOGI(TAG, "  8. Help");
    ESP_LOGI(TAG, "  9. Unit Tests");
    ESP_LOGI(TAG, "  0. Exit");
}

void cit_unity_command_runner_print_help() {
    ESP_LOGI(TAG, "Help");
    ESP_LOGI(TAG, "  Select an HCIT profile, then choose AUTO TEST or a single item.");
    ESP_LOGI(TAG, "  Ready items can run now. Planned items are placeholders from the HCIT spec.");
    ESP_LOGI(TAG, "  Version prints current P/F/U matrix and USB mode.");
    ESP_LOGI(TAG, "  USB Mode toggles between TEST_MODE and USER_MODE.");
    ESP_LOGI(TAG, "  Diagnostics keeps current SOC and BOOT checks available.");
    ESP_LOGI(TAG, "  Unit Tests opens Unity registered cases.");
    ESP_LOGI(TAG, "  Supported commands: 0-9, help, unity, exit.");
}

const char* cit_unity_command_runner_result_label(HcitItemId id) {
    static char mark[2] = {'U', '\0'};
    mark[0] = cit_unity_result_store().GetItemResultMark(id);
    return mark;
}

CitTestResult cit_unity_command_runner_apply_result(HcitItemId id, bool ok) {
    const CitTestResult result = ok ? CitTestResult::kPass : CitTestResult::kFail;
    cit_unity_result_store().SetItemResult(id, result);
    ESP_LOGI(TAG, "Result %s -> %c", cit_unity_hcit_item_title(id), cit_unity_result_store().GetItemResultMark(id));
    return result;
}

bool cit_unity_command_runner_prompt_manual_confirm(const char* item_title) {
    while (true) {
        ESP_LOGI(TAG, "Manual confirm for %s: enter y/pass or n/fail.", item_title);
        char line[32] = {0};
        if (!cit_unity_command_runner_read_line(line, sizeof(line))) {
            ESP_LOGW(TAG, "Failed to read manual confirm input.");
            continue;
        }
        cit_unity_command_runner_to_lower(line);
        if (std::strcmp(line, "y") == 0 || std::strcmp(line, "yes") == 0 || std::strcmp(line, "p") == 0 || std::strcmp(line, "pass") == 0) {
            return true;
        }
        if (std::strcmp(line, "n") == 0 || std::strcmp(line, "no") == 0 || std::strcmp(line, "f") == 0 || std::strcmp(line, "fail") == 0) {
            return false;
        }
        ESP_LOGW(TAG, "Unsupported manual confirm input: %s", line);
    }
}

ManualResult cit_unity_command_runner_read_manual_result() {
    char line[32] = {0};
    if (!cit_unity_command_runner_read_line(line, sizeof(line))) {
        return ManualResult::kNone;
    }
    cit_unity_command_runner_to_lower(line);
    if (std::strcmp(line, "y") == 0 || std::strcmp(line, "yes") == 0 || std::strcmp(line, "p") == 0 || std::strcmp(line, "pass") == 0) {
        return ManualResult::kPass;
    }
    if (std::strcmp(line, "n") == 0 || std::strcmp(line, "no") == 0 || std::strcmp(line, "f") == 0 || std::strcmp(line, "fail") == 0) {
        return ManualResult::kFail;
    }
    return ManualResult::kNone;
}

ManualResult cit_unity_command_runner_parse_manual_result_text(const char* line) {
    if (line == nullptr) {
        return ManualResult::kNone;
    }
    if (std::strcmp(line, "y") == 0 || std::strcmp(line, "yes") == 0 || std::strcmp(line, "p") == 0 || std::strcmp(line, "pass") == 0) {
        return ManualResult::kPass;
    }
    if (std::strcmp(line, "n") == 0 || std::strcmp(line, "no") == 0 || std::strcmp(line, "f") == 0 || std::strcmp(line, "fail") == 0) {
        return ManualResult::kFail;
    }
    return ManualResult::kNone;
}

ManualResult cit_unity_command_runner_wait_result_command(const char* item_title) {
    while (true) {
        ESP_LOGI(TAG, "%s is running. Enter y/yes/p/pass or n/no/f/fail.", item_title);
        const ManualResult result = cit_unity_command_runner_read_manual_result();
        if (result != ManualResult::kNone) {
            return result;
        }
        ESP_LOGW(TAG, "Unsupported result command");
    }
}

ManualResult cit_unity_command_runner_run_loopback_interaction(const char* item_title) {
    size_t line_index = 0;
    while (true) {
        const CitUnityAudioLoopbackPhase phase = cit_unity_get_speaker_loopback_phase();
        if (phase == CitUnityAudioLoopbackPhase::kRecording) {
            ESP_LOGI(TAG, "%s recording. Enter t/next to switch, or n/no/f/fail to fail.", item_title);
            char line[32] = {0};
            if (!cit_unity_command_runner_read_line_with_timeout(line, sizeof(line), &line_index, 100)) {
                continue;
            }
            cit_unity_command_runner_to_lower(line);

            const ManualResult result = cit_unity_command_runner_parse_manual_result_text(line);
            if (result == ManualResult::kFail) {
                return ManualResult::kFail;
            }
            if (result == ManualResult::kPass) {
                ESP_LOGW(TAG, "PASS is not allowed during recording phase.");
                continue;
            }
            if (std::strcmp(line, "t") == 0 || std::strcmp(line, "next") == 0) {
                if (!cit_unity_advance_speaker_loopback_phase()) {
                    ESP_LOGW(TAG, "Failed to advance loopback phase");
                }
                continue;
            }
            ESP_LOGW(TAG, "Unsupported loopback command during recording: %s", line);
            continue;
        }

        if (phase == CitUnityAudioLoopbackPhase::kPlayback) {
            return cit_unity_command_runner_wait_result_command(item_title);
        }

        ESP_LOGW(TAG, "%s loopback exited unexpectedly before confirmation.", item_title);
        return ManualResult::kFail;
    }
}

void cit_unity_command_runner_restore_sleep_wake_result() {
    CitUnitySleepWakeRestore restore = {};
    if (!cit_unity_board_env_take_sleep_wake_restore(&restore)) {
        return;
    }

    const HcitItemId item_id = static_cast<HcitItemId>(restore.item_id);
    if (cit_unity_hcit_find_item(item_id) == nullptr) {
        ESP_LOGW(TAG, "Ignore unknown Sleep/Wake restore item: %u", static_cast<unsigned>(restore.item_id));
        return;
    }

    cit_unity_result_store().SetItemResult(
        item_id, restore.wakeup_ok ? CitTestResult::kPass : CitTestResult::kFail);
    ESP_LOGI(TAG,
             "Sleep/Wake restore %s -> %c (cause=%d)",
             cit_unity_hcit_item_title(item_id),
             cit_unity_result_store().GetItemResultMark(item_id),
             restore.wakeup_cause);
}

void cit_unity_command_runner_print_profile_menu(const HcitProfile& profile) {
    ESP_LOGI(TAG, "%s", profile.title);
    for (size_t i = 0; i < profile.item_count; ++i) {
        const HcitMenuItem* item = cit_unity_hcit_find_item(profile.items[i]);
        if (item == nullptr) {
            continue;
        }
        if (item->show_result) {
            ESP_LOGI(TAG,
                     "  %02u. %s [%s] [%s]",
                     static_cast<unsigned>(i + 1),
                     item->title,
                     cit_unity_hcit_availability_label(item->availability),
                     cit_unity_command_runner_result_label(item->id));
        } else {
            ESP_LOGI(TAG,
                     "  %02u. %s [%s]",
                     static_cast<unsigned>(i + 1),
                     item->title,
                     cit_unity_hcit_availability_label(item->availability));
        }
    }
    ESP_LOGI(TAG, "  list : show this menu again");
    ESP_LOGI(TAG, "  back : return to previous menu");
    ESP_LOGI(TAG, "  help : show help");
}

CitTestResult cit_unity_command_runner_run_item_action(HcitItemId item_id) {
    bool ok = false;
    switch (item_id) {
    case HcitItemId::kPcbaSleepWake:
    case HcitItemId::kAssySleepWake:
        ok = cit_unity_run_sleep_wake_test(static_cast<uint16_t>(item_id));
        if (ok) {
            return CitTestResult::kUntested;
        }
        break;
    case HcitItemId::kPcbaSpeaker:
    case HcitItemId::kAssySpeaker:
        ok = cit_unity_start_speaker_test();
        if (!ok) {
            return cit_unity_command_runner_apply_result(item_id, false);
        }
        {
            const ManualResult result = cit_unity_command_runner_wait_result_command(cit_unity_hcit_item_title(item_id));
            cit_unity_stop_speaker_test();
            return cit_unity_command_runner_apply_result(item_id, result == ManualResult::kPass);
        }
    case HcitItemId::kPcbaMicLoopback:
    case HcitItemId::kAssyMicLoopback:
        ok = cit_unity_start_speaker_loopback_test(kSpeakerLoopbackRecordMs);
        if (!ok) {
            return cit_unity_command_runner_apply_result(item_id, false);
        }
        {
            const ManualResult result = cit_unity_command_runner_run_loopback_interaction(cit_unity_hcit_item_title(item_id));
            cit_unity_stop_speaker_loopback_test();
            return cit_unity_command_runner_apply_result(item_id, result == ManualResult::kPass);
        }
    case HcitItemId::kPcbaKeyPad:
    case HcitItemId::kAssyKeyPad:
        ok = cit_unity_run_keypad_boot_and_pwr(BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS);
        break;
    case HcitItemId::kSubBoardKeyPad:
        ok = cit_unity_run_pwr_single_click(BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS);
        break;
    case HcitItemId::kPcbaChargeTest:
    case HcitItemId::kSubBoardChargeTest:
    case HcitItemId::kAssyChargeTest: {
        CitUnityChargeSnapshot snapshot = {};
        ok = cit_unity_run_charge_test(&snapshot);
        break;
    }
    case HcitItemId::kPcbaLcdBacklight:
    case HcitItemId::kLcdPrecheckBacklight:
    case HcitItemId::kAssyLcdBacklight: {
        uint8_t brightness_after = 0;
        ok = cit_unity_run_lcd_backlight_test(&brightness_after);
        break;
    }
    case HcitItemId::kPcbaLcd:
    case HcitItemId::kLcdPrecheckLcd:
    case HcitItemId::kAssyLcd:
        ok = cit_unity_run_lcd_pattern_test();
        break;
    case HcitItemId::kPcbaNfc:
    case HcitItemId::kAssyNfc: {
        CitUnityNfcSnapshot snapshot = {};
        ok = cit_unity_run_nfc_test(&snapshot, kPeripheralDetectTimeoutMs);
        break;
    }
    case HcitItemId::kPcbaCapacitiveSensor:
    case HcitItemId::kAssyCapacitiveSensorCalibration:
    case HcitItemId::kAssyCapacitiveSensor: {
        CitUnityTouchSnapshot snapshot = {};
        ok = cit_unity_run_touchpad_test(&snapshot, kPeripheralDetectTimeoutMs);
        break;
    }
    case HcitItemId::kPcbaAccelerationSensor:
    case HcitItemId::kAssyAccelerationSensorCalibration:
    case HcitItemId::kAssyAccelerationSensor: {
        CitUnityMotionSnapshot snapshot = {};
        ok = cit_unity_run_motion_sensor_test(&snapshot, kPeripheralDetectTimeoutMs);
        break;
    }
    case HcitItemId::kPcbaMcuWingTest:
    case HcitItemId::kAssyMcuWingTest:
        ok = cit_unity_run_servo_test();
        break;
    case HcitItemId::kPcbaRgbLed:
    case HcitItemId::kSubBoardRgbLed:
    case HcitItemId::kAssyRgbLed:
        ok = cit_unity_run_rgb_led_test();
        break;
    case HcitItemId::kPcbaWlan:
    case HcitItemId::kAssyWlan: {
        CitUnityWifiScanSummary summary = {};
        ok = cit_unity_run_wlan_scan_test(&summary);
        break;
    }
    case HcitItemId::kPcbaBluetooth:
    case HcitItemId::kAssyBluetooth: {
        CitUnityBleScanSummary summary = {};
        ok = cit_unity_run_ble_scan_test(&summary);
        break;
    }
    case HcitItemId::kDiagSocSmoke:
        ok = cit_unity_run_soc_smoke();
        break;
    case HcitItemId::kDiagBootSingle:
        ok = cit_unity_run_boot_single_click(BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS);
        break;
    case HcitItemId::kDiagBootDouble:
        ok = cit_unity_run_boot_double_click(BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS);
        break;
    case HcitItemId::kDiagBootLong:
        ok = cit_unity_run_boot_long_press(
            BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS,
            BOARD_CIT_UNITY_BUTTON_LONG_PRESS_MS);
        break;
    default:
        ESP_LOGW(TAG, "Item is not executable in current firmware: %s", cit_unity_hcit_item_title(item_id));
        return CitTestResult::kUntested;
    }

    if (!ok) {
        return cit_unity_command_runner_apply_result(item_id, false);
    }
    if (cit_unity_hcit_item_requires_manual_confirm(item_id)) {
        return cit_unity_command_runner_apply_result(
            item_id,
            cit_unity_command_runner_prompt_manual_confirm(cit_unity_hcit_item_title(item_id)));
    }
    return cit_unity_command_runner_apply_result(item_id, true);
}

void cit_unity_command_runner_run_profile_auto_test(const HcitProfile& profile) {
    ESP_LOGI(TAG, "Run AUTO TEST for %s", profile.title);
    for (size_t i = 0; i < profile.item_count; ++i) {
        const HcitMenuItem* item = cit_unity_hcit_find_item(profile.items[i]);
        if (item == nullptr || !item->include_in_autotest) {
            continue;
        }
        if (item->availability != HcitItemAvailability::kReady) {
            ESP_LOGI(TAG, "Skip planned item: %s", item->title);
            continue;
        }

        ESP_LOGI(TAG, "Run item: %s", item->title);
        const CitTestResult result = cit_unity_command_runner_run_item_action(item->id);
        if (result == CitTestResult::kFail) {
            ESP_LOGW(TAG, "AUTO TEST stopped on failed item: %s", item->title);
            break;
        }
    }
    ESP_LOGI(TAG, "AUTO TEST summary for %s -> %c", profile.title, cit_unity_result_store().GetProfileSummaryMark(profile.id));
}

void cit_unity_command_runner_print_version_page() {
    ESP_LOGI(TAG, "Version");
    ESP_LOGI(TAG, "  USB mode: %s", cit_unity_result_store().GetUsbModeName());
    ESP_LOGI(TAG, "  10th-char placeholder: P=pass F=fail U=untested");
    cit_unity_board_env_log_version_summary();

    size_t profile_count = 0;
    const HcitProfile* profiles = cit_unity_hcit_get_profiles(&profile_count);
    for (size_t i = 0; i < profile_count; ++i) {
        const HcitProfile& profile = profiles[i];
        if (!profile.show_in_version) {
            continue;
        }
        ESP_LOGI(TAG, "  %s AUTO TEST -> %c", profile.title, cit_unity_result_store().GetProfileSummaryMark(profile.id));
        for (size_t item_index = 0; item_index < profile.item_count; ++item_index) {
            const HcitMenuItem* item = cit_unity_hcit_find_item(profile.items[item_index]);
            if (item == nullptr || !item->show_result) {
                continue;
            }
            ESP_LOGI(TAG, "    %s = %c", item->title, cit_unity_result_store().GetItemResultMark(item->id));
        }
    }
}

void cit_unity_command_runner_print_version_gd_page() {
    ESP_LOGI(TAG, "Version_GD");
    cit_unity_board_env_log_version_gd();
}

void cit_unity_command_runner_handle_version_menu() {
    while (true) {
        ESP_LOGI(TAG, "Version Menu");
        ESP_LOGI(TAG, "  1. Version");
        ESP_LOGI(TAG, "  2. Version_GD");
        ESP_LOGI(TAG, "  0. Back");

        char line[32] = {0};
        if (!cit_unity_command_runner_read_line(line, sizeof(line))) {
            ESP_LOGW(TAG, "Failed to read version menu input.");
            continue;
        }

        cit_unity_command_runner_to_lower(line);
        int selection = -1;
        cit_unity_command_runner_parse_number(line, &selection);

        if (selection == 0 || std::strcmp(line, "back") == 0) {
            return;
        }
        if (selection == 1 || std::strcmp(line, "version") == 0) {
            cit_unity_command_runner_print_version_page();
            continue;
        }
        if (selection == 2 || std::strcmp(line, "gd") == 0 || std::strcmp(line, "version_gd") == 0) {
            cit_unity_command_runner_print_version_gd_page();
            continue;
        }

        ESP_LOGW(TAG, "Invalid version menu input: %s", line);
    }
}

void cit_unity_command_runner_handle_profile_menu(const HcitProfile& profile) {
    while (true) {
        cit_unity_command_runner_print_profile_menu(profile);
        ESP_LOGI(TAG, "Enter a %s item index and press Enter.", profile.title);

        char line[32] = {0};
        if (!cit_unity_command_runner_read_line(line, sizeof(line))) {
            ESP_LOGW(TAG, "Failed to read input for %s.", profile.title);
            continue;
        }

        cit_unity_command_runner_to_lower(line);

        if (line[0] == '\0') {
            cit_unity_command_runner_print_profile_menu(profile);
            continue;
        }

        if (std::strcmp(line, "back") == 0 || std::strcmp(line, "b") == 0 || std::strcmp(line, "0") == 0) {
            ESP_LOGI(TAG, "Return to previous menu from %s.", profile.title);
            return;
        }
        if (std::strcmp(line, "help") == 0 || std::strcmp(line, "h") == 0) {
            cit_unity_command_runner_print_profile_menu(profile);
            continue;
        }
        if (std::strcmp(line, "list") == 0 || std::strcmp(line, "l") == 0) {
            cit_unity_command_runner_print_profile_menu(profile);
            continue;
        }

        int selection = -1;
        if (!cit_unity_command_runner_parse_number(line, &selection)) {
            ESP_LOGW(TAG, "Invalid input for %s: %s", profile.title, line);
            continue;
        }
        if (selection < 1 || selection > static_cast<int>(profile.item_count)) {
            ESP_LOGW(TAG, "Invalid selection for %s: %d", profile.title, selection);
            continue;
        }

        const HcitItemId item_id = profile.items[selection - 1];
        const HcitMenuItem* item = cit_unity_hcit_find_item(item_id);
        if (item == nullptr) {
            ESP_LOGW(TAG, "Invalid item metadata for selection %d", selection);
            continue;
        }

        if (item_id == HcitItemId::kPcbaAutoTest || item_id == HcitItemId::kSubBoardAutoTest || item_id == HcitItemId::kAssyAutoTest) {
            cit_unity_command_runner_run_profile_auto_test(profile);
            continue;
        }
        if (item->availability != HcitItemAvailability::kReady) {
            ESP_LOGI(TAG, "Planned item not available yet: %s", item->title);
            continue;
        }
        ESP_LOGI(TAG, "Run item: %s", item->title);
        cit_unity_command_runner_run_item_action(item_id);
    }
}

void cit_unity_command_runner_handle_usb_mode_menu() {
    while (true) {
        ESP_LOGI(TAG, "USB Mode");
        ESP_LOGI(TAG, "  current: %s", cit_unity_result_store().GetUsbModeName());
        ESP_LOGI(TAG, "  1. Set TEST_MODE");
        ESP_LOGI(TAG, "  2. Set USER_MODE");
        ESP_LOGI(TAG, "  3. Toggle");
        ESP_LOGI(TAG, "  0. Back");

        char line[32] = {0};
        if (!cit_unity_command_runner_read_line(line, sizeof(line))) {
            ESP_LOGW(TAG, "Failed to read USB mode input.");
            continue;
        }
        cit_unity_command_runner_to_lower(line);
        int selection = -1;
        if (!cit_unity_command_runner_parse_number(line, &selection)) {
            if (std::strcmp(line, "test") == 0) {
                selection = 1;
            } else if (std::strcmp(line, "user") == 0) {
                selection = 2;
            } else if (std::strcmp(line, "toggle") == 0) {
                selection = 3;
            }
        }

        if (selection == 0 || std::strcmp(line, "back") == 0) {
            return;
        }
        if (selection == 1) {
            cit_unity_result_store().SetUsbMode(CitUsbMode::kTestMode);
            ESP_LOGI(TAG, "USB mode set to %s", cit_unity_result_store().GetUsbModeName());
            continue;
        }
        if (selection == 2) {
            cit_unity_result_store().SetUsbMode(CitUsbMode::kUserMode);
            ESP_LOGI(TAG, "USB mode set to %s", cit_unity_result_store().GetUsbModeName());
            continue;
        }
        if (selection == 3) {
            cit_unity_result_store().ToggleUsbMode();
            ESP_LOGI(TAG, "USB mode toggled to %s", cit_unity_result_store().GetUsbModeName());
            continue;
        }

        ESP_LOGW(TAG, "Invalid USB mode input: %s", line);
    }
}

void cit_unity_command_runner_handle_unity_menu() {
    ESP_LOGI(TAG, "Enter Unity test menu");
    unity_run_menu();
}

void cit_unity_command_runner_task(void* /*arg*/) {
    vTaskDelay(pdMS_TO_TICKS(300));
    cit_unity_result_store().Reset();
    cit_unity_command_runner_restore_sleep_wake_result();
    cit_unity_command_runner_print_help();
    cit_unity_command_runner_print_main_menu();

    while (true) {
        ESP_LOGI(TAG, "Select a menu item and press Enter.");
        char line[32] = {0};
        if (!cit_unity_command_runner_read_line(line, sizeof(line))) {
            ESP_LOGW(TAG, "Failed to read menu input.");
            continue;
        }

        cit_unity_command_runner_to_lower(line);

        if (line[0] == '\0') {
            cit_unity_command_runner_print_main_menu();
            continue;
        }

        int selection = -1;
        cit_unity_command_runner_parse_number(line, &selection);

        if (selection >= 1 && selection <= 4) {
            const HcitProfileId profile_id = static_cast<HcitProfileId>(selection - 1);
            const HcitProfile* profile = cit_unity_hcit_find_profile(profile_id);
            if (profile != nullptr) {
                cit_unity_command_runner_handle_profile_menu(*profile);
            }
            cit_unity_command_runner_print_main_menu();
            continue;
        }
        if (selection == 5 || std::strcmp(line, "version") == 0) {
            cit_unity_command_runner_handle_version_menu();
            cit_unity_command_runner_print_main_menu();
            continue;
        }
        if (selection == 6 || std::strcmp(line, "usb") == 0) {
            cit_unity_command_runner_handle_usb_mode_menu();
            cit_unity_command_runner_print_main_menu();
            continue;
        }
        if (selection == 7 || std::strcmp(line, "diag") == 0 || std::strcmp(line, "diagnostics") == 0) {
            const HcitProfile* profile = cit_unity_hcit_find_profile(HcitProfileId::kDiagnostics);
            if (profile != nullptr) {
                cit_unity_command_runner_handle_profile_menu(*profile);
            }
            cit_unity_command_runner_print_main_menu();
            continue;
        }
        if (selection == 8 || std::strcmp(line, "help") == 0) {
            cit_unity_command_runner_print_help();
            cit_unity_command_runner_print_main_menu();
            continue;
        }
        if (selection == 9 || std::strcmp(line, "unity") == 0 || std::strcmp(line, "tests") == 0) {
            cit_unity_command_runner_handle_unity_menu();
            cit_unity_command_runner_print_main_menu();
            continue;
        }
        if (std::strcmp(line, "exit") == 0 || std::strcmp(line, "quit") == 0 || selection == 0) {
            ESP_LOGI(TAG, "Exit factory menu");
            vTaskDelete(nullptr);
        }

        ESP_LOGW(TAG, "Invalid menu input: %s", line);
        ESP_LOGW(TAG, "Supported commands: 0-9, version, usb, diag, help, unity, exit.");
    }
}

}  // namespace

void cit_unity_command_runner_start() {
    BaseType_t created = xTaskCreate(
        cit_unity_command_runner_task,
        "cit_menu",
        kMenuTaskStackSize,
        nullptr,
        kMenuTaskPriority,
        nullptr);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create CIT menu task");
    }
}

}  // namespace dualeye_cit_unity
