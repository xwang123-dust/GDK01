#include "aw9320x_dump_test.h"

#include <esp_log.h>
#include <utility>

#include "aw93208_touch.h"
#include "aw933xx_touch.h"

namespace dualeye_test {

namespace {
constexpr const char* TAG = "dualeye_aw9320x_test";
constexpr size_t kAw93208BufferSize = 8;
constexpr size_t kAw933xxBufferSize = 12;
}

Aw9320xDumpTest::Aw9320xDumpTest(TouchpadGetter touchpad_getter)
    : touchpad_getter_(std::move(touchpad_getter)) {
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    static_assert(BOARD_TEST_MODE_TOUCH_DUMP_HZ > 0, "BOARD_TEST_MODE_TOUCH_DUMP_HZ must be > 0");
    BaseType_t ret = xTaskCreate(TaskEntry, "aw9320x_dump", 2048, this, 5, &task_handle_);
    if (ret != pdPASS) {
        task_handle_ = nullptr;
        ESP_LOGE(TAG, "Create touch dump task failed");
    } else {
        ESP_LOGI(TAG, "Touch dump task ready");
    }
#endif
}

Aw9320xDumpTest::~Aw9320xDumpTest() {
    if (task_handle_ != nullptr) {
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
    }
}

void Aw9320xDumpTest::Toggle() {
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    bool next = !enabled_.load(std::memory_order_relaxed);
    enabled_.store(next, std::memory_order_relaxed);
    ESP_LOGI(TAG, "Touch dump %s", next ? "enabled" : "disabled");
#else
    ESP_LOGI(TAG, "Touch dump is disabled at build time");
#endif
}

void Aw9320xDumpTest::TaskEntry(void* arg) {
    auto* self = static_cast<Aw9320xDumpTest*>(arg);
    self->TaskLoop();
}

void Aw9320xDumpTest::TaskLoop() {
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    constexpr TickType_t kPeriodTicks = pdMS_TO_TICKS(1000 / BOARD_TEST_MODE_TOUCH_DUMP_HZ);
    const TickType_t period = (kPeriodTicks > 0) ? kPeriodTicks : 1;

    while (true) {
        if (enabled_.load(std::memory_order_relaxed)) {
            Touchpad* touchpad = touchpad_getter_ ? touchpad_getter_() : nullptr;
            if (auto* aw9320x = dynamic_cast<Aw93208Touch*>(touchpad)) {
                uint32_t diff[kAw93208BufferSize] = {0};
                aw9320x->aw93208_diff_get(diff);
                uint32_t raw[kAw93208BufferSize] = {0};
                aw9320x->aw93208_raw_get(raw);
                ESP_LOGI(TAG, "AW93208 diff: %ld %ld %ld %ld %ld %ld %ld %ld",
                         static_cast<long>(diff[0]), static_cast<long>(diff[1]),
                         static_cast<long>(diff[2]), static_cast<long>(diff[3]),
                         static_cast<long>(diff[4]), static_cast<long>(diff[5]),
                         static_cast<long>(diff[6]), static_cast<long>(diff[7]));
                ESP_LOGI(TAG, "AW93208 raw: %ld %ld %ld %ld %ld %ld %ld %ld",
                         static_cast<long>(raw[0]), static_cast<long>(raw[1]),
                         static_cast<long>(raw[2]), static_cast<long>(raw[3]),
                         static_cast<long>(raw[4]), static_cast<long>(raw[5]),
                         static_cast<long>(raw[6]), static_cast<long>(raw[7]));
            } else if (auto* aw933xx = dynamic_cast<Aw933xxTouch*>(touchpad)) {
                int32_t diff[kAw933xxBufferSize] = {0};
                int32_t base[kAw933xxBufferSize] = {0};
                bool diff_ok = aw933xx->readDiff(diff, kAw933xxBufferSize);
                bool base_ok = aw933xx->readBase(base, kAw933xxBufferSize);
                if (!diff_ok || !base_ok) {
                    ESP_LOGW(TAG, "AW933XX read failed: diff_ok=%d base_ok=%d", diff_ok, base_ok);
                } else {
                    ESP_LOGI(TAG, "AW933XX diff: %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld",
                             static_cast<long>(diff[0]), static_cast<long>(diff[1]),
                             static_cast<long>(diff[2]), static_cast<long>(diff[3]),
                             static_cast<long>(diff[4]), static_cast<long>(diff[5]),
                             static_cast<long>(diff[6]), static_cast<long>(diff[7]),
                             static_cast<long>(diff[8]), static_cast<long>(diff[9]),
                             static_cast<long>(diff[10]), static_cast<long>(diff[11]));
                    ESP_LOGI(TAG, "AW933XX base: %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld %ld",
                             static_cast<long>(base[0]), static_cast<long>(base[1]),
                             static_cast<long>(base[2]), static_cast<long>(base[3]),
                             static_cast<long>(base[4]), static_cast<long>(base[5]),
                             static_cast<long>(base[6]), static_cast<long>(base[7]),
                             static_cast<long>(base[8]), static_cast<long>(base[9]),
                             static_cast<long>(base[10]), static_cast<long>(base[11]));
                }
            } else {
                ESP_LOGW(TAG, "Touchpad is neither AW93208 nor AW933XX");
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
