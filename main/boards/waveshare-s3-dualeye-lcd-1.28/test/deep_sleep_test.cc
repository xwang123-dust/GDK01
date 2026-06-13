#include "deep_sleep_test.h"

#include <utility>

namespace dualeye_test {

DeepSleepTest::DeepSleepTest(EnterModeFn enter_mode_fn)
    : enter_mode_fn_(std::move(enter_mode_fn)) {
}

const char* DeepSleepTest::ModeToName(Mode mode) {
    switch (mode) {
    case Mode::kModemSleep:
        return "MODEM_SLEEP";
    case Mode::kLightSleep:
        return "LIGHT_SLEEP";
    case Mode::kDeepSleep:
        return "DEEP_SLEEP";
    case Mode::kModeCount:
        return "UNKNOWN";
    }
    return "UNKNOWN";
}

const char* DeepSleepTest::ModeToReason(Mode mode) {
    switch (mode) {
    case Mode::kModemSleep:
        return "test_mode_modem_sleep";
    case Mode::kLightSleep:
        return "test_mode_light_sleep";
    case Mode::kDeepSleep:
        return "test_mode_deep_sleep";
    case Mode::kModeCount:
        return "test_mode_unknown";
    }
    return "test_mode_unknown";
}

DeepSleepTest::Mode DeepSleepTest::NextMode(Mode current) const {
    const int next = (static_cast<int>(current) + 1) % static_cast<int>(Mode::kModeCount);
    return static_cast<Mode>(next);
}

void DeepSleepTest::AdvanceMode() {
    mode_ = NextMode(mode_);
}

void DeepSleepTest::ResetToStart() {
    mode_ = Mode::kModemSleep;
    sleep_active_ = false;
}

void DeepSleepTest::OnClick() {
    if (!sleep_active_) {
        if (enter_mode_fn_) {
            enter_mode_fn_(mode_, ModeToReason(mode_));
        }
        sleep_active_ = true;
        return;
    }

    sleep_active_ = false;
    AdvanceMode();
}

const char* DeepSleepTest::GetModeName() const {
    return ModeToName(mode_);
}

}  // namespace dualeye_test
