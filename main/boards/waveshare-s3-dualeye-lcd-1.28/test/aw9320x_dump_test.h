#pragma once

#include <atomic>
#include <functional>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "touchpad/touchpad.h"
#include "../config.h"

namespace dualeye_test {

class Aw9320xDumpTest {
public:
    using TouchpadGetter = std::function<Touchpad*()>;

    explicit Aw9320xDumpTest(TouchpadGetter touchpad_getter);
    ~Aw9320xDumpTest();

    void Toggle();

private:
    static void TaskEntry(void* arg);
    void TaskLoop();

    TouchpadGetter touchpad_getter_;
    std::atomic<bool> enabled_{false};
    TaskHandle_t task_handle_ = nullptr;
};

}  // namespace dualeye_test

