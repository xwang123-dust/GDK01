#include "bmm350_dump_test.h"

#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
#include <esp_log.h>
#include <utility>

#include "bmm350_sensor.h"

namespace dualeye_test {

namespace {

constexpr const char* TAG = "dualeye_bmm350_test";

}  // namespace

Bmm350DumpTest::Bmm350DumpTest(SensorGetter sensor_getter) : sensor_getter_(std::move(sensor_getter)) {
    static_assert(BOARD_TEST_MODE_SENSOR_DUMP_HZ > 0, "BOARD_TEST_MODE_SENSOR_DUMP_HZ must be > 0");
    BaseType_t ret = xTaskCreate(TaskEntry, "bmm350_dump", 4096, this, 5, &task_handle_);
    if (ret != pdPASS) {
        task_handle_ = nullptr;
        ESP_LOGE(TAG, "Create BMM350 dump task failed");
    } else {
        ESP_LOGI(TAG, "BMM350 dump task ready");
    }
}

Bmm350DumpTest::~Bmm350DumpTest() {
    if (task_handle_ != nullptr) {
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
    }
}

void Bmm350DumpTest::Toggle() {
    const bool next = !enabled_.load(std::memory_order_relaxed);
    enabled_.store(next, std::memory_order_relaxed);
    ESP_LOGI(TAG, "BMM350 dump %s", next ? "enabled" : "disabled");
}

void Bmm350DumpTest::TaskEntry(void* arg) {
    static_cast<Bmm350DumpTest*>(arg)->TaskLoop();
}

void Bmm350DumpTest::TaskLoop() {
    constexpr TickType_t kPeriodTicks = pdMS_TO_TICKS(1000 / BOARD_TEST_MODE_SENSOR_DUMP_HZ);
    const TickType_t period = (kPeriodTicks > 0) ? kPeriodTicks : 1;

    while (true) {
        if (enabled_.load(std::memory_order_relaxed)) {
            Bmm350Sensor* sensor = sensor_getter_ ? sensor_getter_() : nullptr;
            if (sensor == nullptr) {
                ESP_LOGW(TAG, "BMM350 sensor is not available");
            } else {
                Bmm350RawData raw = {};
                Bmm350Data data = {};
                uint8_t drdy_status = 0;
                const bool raw_ok = sensor->readRawData(raw);
                const bool data_ok = sensor->readData(data);
                const bool status_ok = sensor->readInterruptStatus(drdy_status);
                const bool irq_latched = sensor->consumeDataReadyFlag();
                if (!raw_ok || !data_ok || !status_ok) {
                    ESP_LOGW(TAG,
                             "BMM350 read failed raw_ok=%d data_ok=%d status_ok=%d",
                             raw_ok,
                             data_ok,
                             status_ok);
                } else {
                    ESP_LOGI(TAG,
                             "BMM350 raw=%ld,%ld,%ld,temp=%ld ut=%.3f,%.3f,%.3f temp=%.3fC drdy=%u irq=%d",
                             static_cast<long>(raw.x),
                             static_cast<long>(raw.y),
                             static_cast<long>(raw.z),
                             static_cast<long>(raw.temperature),
                             static_cast<double>(data.x_ut),
                             static_cast<double>(data.y_ut),
                             static_cast<double>(data.z_ut),
                             static_cast<double>(data.temperature_c),
                             static_cast<unsigned>(drdy_status),
                             irq_latched);
                }
            }
        }
        vTaskDelay(period);
    }
}

}  // namespace dualeye_test
#else

namespace dualeye_test {

Bmm350DumpTest::Bmm350DumpTest(SensorGetter sensor_getter) : sensor_getter_(std::move(sensor_getter)) {
}

Bmm350DumpTest::~Bmm350DumpTest() = default;

void Bmm350DumpTest::Toggle() {
}

void Bmm350DumpTest::TaskEntry(void* /*arg*/) {
}

void Bmm350DumpTest::TaskLoop() {
}

}  // namespace dualeye_test
#endif
