#include "cit_unity_app_main.h"

#include "../command/cit_unity_command_runner.h"
#include "../env/cit_unity_board_env.h"
#include "../../config.h"

#include <inttypes.h>
#include <cstdio>
#include <esp_chip_info.h>
#include <esp_log.h>

namespace {
constexpr const char* TAG = "cit_unity_app";

void cit_unity_app_print_banner() {
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "DualEye CIT Unity Firmware");
    ESP_LOGI(TAG, "========================================");
}

void cit_unity_app_log_profile() {
    esp_chip_info_t chip_info = {};
    esp_chip_info(&chip_info);

    ESP_LOGI(TAG,
             "Board=waveshare-s3-dualeye-lcd-1.28 evt=%d menu=enabled soc_only=%d button=%d",
             BOARD_DUALEYE_EVT2 ? 2 : 1,
             BOARD_CIT_UNITY_SOC_ONLY,
             BOARD_CIT_UNITY_BUTTON_ENABLE);
    ESP_LOGI(TAG,
             "Chip model=%d revision=%u cores=%u features=0x%" PRIx32,
             static_cast<int>(chip_info.model),
             static_cast<unsigned>(chip_info.revision),
             static_cast<unsigned>(chip_info.cores),
             chip_info.features);
}
}  // namespace

extern "C" void setUp(void) {
}

extern "C" void tearDown(void) {
}

extern "C" void cit_unity_app_main(void) {
    cit_unity_app_print_banner();
    cit_unity_app_log_profile();
    if (!BOARD_CIT_UNITY_SOC_ONLY) {
        dualeye_cit_unity::cit_unity_board_env_init();
    }
    dualeye_cit_unity::cit_unity_command_runner_start();
}
