#pragma once

#include <atomic>
#include <functional>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "mc34x9_sensor.h"
#include "../config.h"

namespace dualeye_test {

class Mc34x9DumpTest {
public:
    using SensorGetter = std::function<Mc34x9Sensor*()>;

    explicit Mc34x9DumpTest(SensorGetter sensor_getter);
    ~Mc34x9DumpTest();

    void Toggle();

private:
    static void TaskEntry(void* arg);
    void TaskLoop();

    SensorGetter sensor_getter_;
    std::atomic<bool> enabled_{false};
    TaskHandle_t task_handle_ = nullptr;
};

}  // namespace dualeye_test
