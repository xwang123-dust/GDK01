#pragma once

#include <atomic>
#include <functional>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "../config.h"

class Bmm350Sensor;

namespace dualeye_test {

class Bmm350DumpTest {
public:
    using SensorGetter = std::function<Bmm350Sensor*()>;

    explicit Bmm350DumpTest(SensorGetter sensor_getter);
    ~Bmm350DumpTest();

    void Toggle();

private:
    static void TaskEntry(void* arg);
    void TaskLoop();

    SensorGetter sensor_getter_;
    std::atomic<bool> enabled_{false};
    TaskHandle_t task_handle_ = nullptr;
};

}  // namespace dualeye_test
