#pragma once

#include <cstdint>
#include <functional>

namespace dualeye_test {

class DeepSleepTest {
public:
    enum class Mode : uint8_t {
        kModemSleep = 0,
        kLightSleep,
        kDeepSleep,
        kModeCount,
    };

    using EnterModeFn = std::function<void(Mode mode, const char* reason)>;

    explicit DeepSleepTest(EnterModeFn enter_mode_fn);
    void OnClick();
    const char* GetModeName() const;
    bool IsSleepActive() const { return sleep_active_; }
    void ResetToStart();

private:
    static const char* ModeToName(Mode mode);
    static const char* ModeToReason(Mode mode);
    Mode NextMode(Mode current) const;
    void AdvanceMode();

    EnterModeFn enter_mode_fn_;
    Mode mode_ = Mode::kModemSleep;
    bool sleep_active_ = false;
};

}  // namespace dualeye_test
