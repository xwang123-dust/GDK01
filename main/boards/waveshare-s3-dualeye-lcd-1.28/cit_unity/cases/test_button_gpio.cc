#include "../core/cit_unity_test_actions.h"
#include "../../config.h"

#include <unity.h>
#include <esp_log.h>

#if BOARD_CIT_UNITY_BUTTON_ENABLE == 1

namespace {
constexpr const char* TAG = "cit_button_case";
}  // namespace

TEST_CASE("button gpio boot single click", "[cit][button][boot][single]") {
    TEST_ASSERT_TRUE_MESSAGE(
        dualeye_cit_unity::cit_unity_run_boot_single_click(BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS),
        "Timed out waiting for BOOT single click");
}

TEST_CASE("button gpio boot double click", "[cit][button][boot][double]") {
    TEST_ASSERT_TRUE_MESSAGE(
        dualeye_cit_unity::cit_unity_run_boot_double_click(BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS),
        "Timed out waiting for BOOT double click");
}

TEST_CASE("button gpio boot long press", "[cit][button][boot][long]") {
    ESP_LOGI(TAG,
             "Long press threshold is %u ms",
             static_cast<unsigned>(BOARD_CIT_UNITY_BUTTON_LONG_PRESS_MS));
    TEST_ASSERT_TRUE_MESSAGE(
        dualeye_cit_unity::cit_unity_run_boot_long_press(
            BOARD_CIT_UNITY_BUTTON_TIMEOUT_MS,
            BOARD_CIT_UNITY_BUTTON_LONG_PRESS_MS),
        "Timed out waiting for BOOT long press");
}

#endif
