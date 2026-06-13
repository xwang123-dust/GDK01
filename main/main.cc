#include <esp_log.h>
#include <esp_err.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <driver/gpio.h>
#include <esp_event.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "application.h"
#include "system_info.h"

#if CONFIG_BOARD_TYPE_WAVESHARE_S3_DUALEYE_LCD_1_28
#include "boards/waveshare-s3-dualeye-lcd-1.28/minimal_runtime.h"
#endif

#if CONFIG_DUALEYE_CIT_UNITY_ENABLE && CONFIG_BOARD_TYPE_WAVESHARE_S3_DUALEYE_LCD_1_28
#include "boards/waveshare-s3-dualeye-lcd-1.28/cit_unity/app/cit_unity_app_main.h"
#endif

#define TAG "main"

namespace {

void InitializeRuntimeServices() {
    esp_err_t ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(ret);
    }

    ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Erasing NVS flash to fix corruption");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
}

}  // namespace

extern "C" void app_main(void)
{
    InitializeRuntimeServices();

#if CONFIG_DUALEYE_CIT_UNITY_ENABLE && CONFIG_BOARD_TYPE_WAVESHARE_S3_DUALEYE_LCD_1_28
    cit_unity_app_main();
    return;
#endif

#if CONFIG_BOARD_TYPE_WAVESHARE_S3_DUALEYE_LCD_1_28 && CONFIG_DUALEYE_MINIMAL_RUNTIME
    dualeye_minimal::Run();
    return;
#endif

    // Launch the application
    auto& app = Application::GetInstance();
    app.Start();
}
