#pragma once

#include <cstddef>

#include "servo/servo.h"

namespace dualeye_test {

class ServoTest {
public:
    static constexpr size_t kProfileCount = 10;

    void OnClick(Servo* servo_base);
    void OnModeActiveChanged(bool active, Servo* servo_base);

private:
    bool running_ = false;
    bool mode_active_ = false;
    size_t profile_index_ = 0;
};

}  // namespace dualeye_test
