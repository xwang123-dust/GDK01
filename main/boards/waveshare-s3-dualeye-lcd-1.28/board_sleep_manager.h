#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace dualeye::sleep {

enum class SleepPowerState : uint8_t {
    kNormal = 0,
    kModemSleep,
    kLightSleep,
    kDeepSleep,
};

enum class SleepTrigger : uint8_t {
    kIdleTimer = 0,
    kManualPowerKey,
    kTestMode,
    kSystemRequest,
};

struct SleepWakeSnapshot {
    bool valid = false;
    bool woke_from_sleep = false;
    SleepPowerState current_state = SleepPowerState::kNormal;
    SleepPowerState previous_state = SleepPowerState::kNormal;
    SleepTrigger trigger = SleepTrigger::kSystemRequest;
    int wakeup_cause = -1;
};

struct BoardSleepManagerConfig {
    const char* log_tag = nullptr;
    uint64_t light_sleep_timer_wakeup_us = 30000000ULL;
    int light_sleep_gpio_wakeup_gpio = -1;
    int light_sleep_gpio_wakeup_level = 0;
    int deep_sleep_ext0_gpio = -1;
    int deep_sleep_ext0_level = 0;
};

struct BoardSleepHooks {
    std::function<bool()> can_enter_sleep;
    std::function<void(bool enabled)> set_modem_sleep_enabled;
    std::function<bool()> prepare_light_sleep;
    std::function<void(int wakeup_cause)> restore_light_sleep;
    std::function<void()> prepare_deep_sleep;
};

class BoardSleepManager {
public:
    using StateChangedCallback = std::function<void(const SleepWakeSnapshot&)>;
    struct Impl;

    BoardSleepManager(BoardSleepManagerConfig config, BoardSleepHooks hooks);
    ~BoardSleepManager();

    void Initialize();
    bool RequestModemSleep(SleepTrigger trigger, const char* reason);
    bool RequestLightSleep(SleepTrigger trigger, const char* reason);
    bool RequestDeepSleep(SleepTrigger trigger, const char* reason);
    bool TryGetSnapshot(SleepWakeSnapshot& snapshot) const;
    void AddStateChangedCallback(StateChangedCallback callback);

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace dualeye::sleep
