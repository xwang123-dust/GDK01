#include "mc34x9_dump_test.h"

#include <esp_log.h>
#include <utility>

namespace dualeye_test {

namespace {

constexpr const char* TAG = "dualeye_mc34x9_test";

}  // namespace

Mc34x9DumpTest::Mc34x9DumpTest(SensorGetter sensor_getter) : sensor_getter_(std::move(sensor_getter)) {
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    static_assert(BOARD_TEST_MODE_SENSOR_DUMP_HZ > 0, "BOARD_TEST_MODE_SENSOR_DUMP_HZ must be > 0");
    BaseType_t ret = xTaskCreate(TaskEntry, "mc34x9_dump", 3072, this, 5, &task_handle_);
    if (ret != pdPASS) {
        task_handle_ = nullptr;
        ESP_LOGE(TAG, "Create MC34X9 dump task failed");
    } else {
        ESP_LOGI(TAG, "MC34X9 dump task ready");
    }
#endif
}

Mc34x9DumpTest::~Mc34x9DumpTest() {
    if (task_handle_ != nullptr) {
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
    }
}

void Mc34x9DumpTest::Toggle() {
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    const bool next = !enabled_.load(std::memory_order_relaxed);
    enabled_.store(next, std::memory_order_relaxed);
    ESP_LOGI(TAG, "MC34X9 dump %s", next ? "enabled" : "disabled");
#else
    ESP_LOGI(TAG, "MC34X9 dump is disabled at build time");
#endif
}

void Mc34x9DumpTest::TaskEntry(void* arg) {
    static_cast<Mc34x9DumpTest*>(arg)->TaskLoop();
}

void Mc34x9DumpTest::TaskLoop() {
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    constexpr TickType_t kPeriodTicks = pdMS_TO_TICKS(1000 / BOARD_TEST_MODE_SENSOR_DUMP_HZ);
    const TickType_t period = (kPeriodTicks > 0) ? kPeriodTicks : 1;

    while (true) {
        if (enabled_.load(std::memory_order_relaxed)) {
            Mc34x9Sensor* sensor = sensor_getter_ ? sensor_getter_() : nullptr;
            if (sensor == nullptr) {
                ESP_LOGW(TAG, "MC34X9 sensor is not available");
            } else {
                int16_t raw_x = 0;
                int16_t raw_y = 0;
                int16_t raw_z = 0;
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                const bool raw_ok = sensor->readRawData(raw_x, raw_y, raw_z);
                const bool data_ok = sensor->readData(x, y, z);
                const mc34x9_int_event_t event = sensor->readInterruptStatus();
                if (!raw_ok || !data_ok) {
                    ESP_LOGW(TAG, "MC34X9 read failed raw_ok=%d data_ok=%d", raw_ok, data_ok);
                } else {
                    ESP_LOGI(TAG,
                             "MC34X9 raw=%d,%d,%d g=%.3f,%.3f,%.3f shake=%d anymotion=%d flip=%d tilt=%d",
                             static_cast<int>(raw_x),
                             static_cast<int>(raw_y),
                             static_cast<int>(raw_z),
                             static_cast<double>(x),
                             static_cast<double>(y),
                             static_cast<double>(z),
                             event.shake,
                             event.anymotion,
                             event.flip,
                             event.tilt);
                }
            }
        }
        vTaskDelay(period);
    }
#else
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
#endif
}

}  // namespace dualeye_test
