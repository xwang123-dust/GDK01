#include "board_sleep_manager.h"

#include <utility>
#include <vector>

#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <esp_attr.h>
#include <esp_log.h>
#include <esp_sleep.h>

namespace dualeye::sleep {

namespace {

constexpr uint32_t kSleepResumeMagic = 0x534C5031U;

RTC_DATA_ATTR uint32_t g_sleep_resume_magic = 0;
RTC_DATA_ATTR int g_sleep_resume_previous_state = static_cast<int>(SleepPowerState::kNormal);
RTC_DATA_ATTR int g_sleep_resume_trigger = static_cast<int>(SleepTrigger::kSystemRequest);

const char* GetLogTag(const BoardSleepManagerConfig& config) {
    return config.log_tag != nullptr ? config.log_tag : "board_sleep_manager";
}

const char* SleepPowerStateName(SleepPowerState state) {
    switch (state) {
    case SleepPowerState::kNormal:
        return "normal";
    case SleepPowerState::kModemSleep:
        return "modem_sleep";
    case SleepPowerState::kLightSleep:
        return "light_sleep";
    case SleepPowerState::kDeepSleep:
        return "deep_sleep";
    }
    return "unknown";
}

const char* SleepTriggerName(SleepTrigger trigger) {
    switch (trigger) {
    case SleepTrigger::kIdleTimer:
        return "idle_timer";
    case SleepTrigger::kManualPowerKey:
        return "manual_power_key";
    case SleepTrigger::kTestMode:
        return "test_mode";
    case SleepTrigger::kSystemRequest:
        return "system_request";
    }
    return "unknown";
}

}  // namespace

struct BoardSleepManager::Impl {
    explicit Impl(BoardSleepManagerConfig cfg, BoardSleepHooks hook_set)
        : config(std::move(cfg)), hooks(std::move(hook_set)) {
    }

    BoardSleepManagerConfig config;
    BoardSleepHooks hooks;
    std::vector<StateChangedCallback> callbacks;
    SleepWakeSnapshot snapshot = {};
};

namespace {

void NotifyStateChanged(BoardSleepManager::Impl& impl) {
    for (const auto& callback : impl.callbacks) {
        if (callback) {
            callback(impl.snapshot);
        }
    }
}

bool CanEnterSleepNow(const BoardSleepManager::Impl& impl) {
    return !impl.hooks.can_enter_sleep || impl.hooks.can_enter_sleep();
}

void EnterModemSleep(BoardSleepManager::Impl& impl, SleepTrigger trigger) {
    if (impl.snapshot.current_state != SleepPowerState::kNormal) {
        return;
    }

    if (impl.hooks.set_modem_sleep_enabled) {
        impl.hooks.set_modem_sleep_enabled(true);
    }
    impl.snapshot.valid = true;
    impl.snapshot.previous_state = SleepPowerState::kNormal;
    impl.snapshot.current_state = SleepPowerState::kModemSleep;
    impl.snapshot.trigger = trigger;
    impl.snapshot.woke_from_sleep = false;
    impl.snapshot.wakeup_cause = -1;
    ESP_LOGI(GetLogTag(impl.config), "Enter modem sleep");
    NotifyStateChanged(impl);
}

void RestoreFromLightSleep(BoardSleepManager::Impl& impl, int wakeup_cause) {
    if (impl.hooks.set_modem_sleep_enabled) {
        impl.hooks.set_modem_sleep_enabled(false);
    }
    if (impl.hooks.restore_light_sleep) {
        impl.hooks.restore_light_sleep(wakeup_cause);
    }

    impl.snapshot.valid = true;
    impl.snapshot.woke_from_sleep = true;
    impl.snapshot.previous_state = SleepPowerState::kLightSleep;
    impl.snapshot.current_state = SleepPowerState::kNormal;
    impl.snapshot.wakeup_cause = wakeup_cause;
    ESP_LOGI(GetLogTag(impl.config), "Wake from light sleep: cause=%d", wakeup_cause);
    NotifyStateChanged(impl);
}

bool EnterLightSleep(BoardSleepManager::Impl& impl, SleepTrigger trigger) {
    if (!CanEnterSleepNow(impl)) {
        ESP_LOGW(GetLogTag(impl.config), "Reject light sleep: application is not ready");
        return false;
    }
    if (impl.hooks.prepare_light_sleep && !impl.hooks.prepare_light_sleep()) {
        ESP_LOGW(GetLogTag(impl.config), "Abort light sleep: board prepare failed");
        return false;
    }

    impl.snapshot.valid = true;
    impl.snapshot.previous_state = impl.snapshot.current_state;
    impl.snapshot.current_state = SleepPowerState::kLightSleep;
    impl.snapshot.trigger = trigger;
    impl.snapshot.woke_from_sleep = false;
    impl.snapshot.wakeup_cause = -1;
    ESP_LOGI(GetLogTag(impl.config), "Enter light sleep");
    NotifyStateChanged(impl);
    if (impl.config.light_sleep_gpio_wakeup_gpio >= 0) {
        ESP_ERROR_CHECK(gpio_wakeup_enable(static_cast<gpio_num_t>(impl.config.light_sleep_gpio_wakeup_gpio),
                                           impl.config.light_sleep_gpio_wakeup_level == 0 ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL));
        ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());
    }
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(impl.config.light_sleep_timer_wakeup_us));
    esp_light_sleep_start();
    if (impl.config.light_sleep_gpio_wakeup_gpio >= 0) {
        (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
    }
    RestoreFromLightSleep(impl, static_cast<int>(esp_sleep_get_wakeup_cause()));
    return true;
}

}  // namespace

BoardSleepManager::BoardSleepManager(BoardSleepManagerConfig config, BoardSleepHooks hooks)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(hooks))) {
}

BoardSleepManager::~BoardSleepManager() {
    if (!impl_) {
        return;
    }
}

void BoardSleepManager::Initialize() {
    if (g_sleep_resume_magic == kSleepResumeMagic) {
        impl_->snapshot.valid = true;
        impl_->snapshot.woke_from_sleep = true;
        impl_->snapshot.previous_state = static_cast<SleepPowerState>(g_sleep_resume_previous_state);
        impl_->snapshot.current_state = SleepPowerState::kNormal;
        impl_->snapshot.trigger = static_cast<SleepTrigger>(g_sleep_resume_trigger);
        impl_->snapshot.wakeup_cause = static_cast<int>(esp_sleep_get_wakeup_cause());
        ESP_LOGI(GetLogTag(impl_->config),
                 "Restore sleep resume: previous=%s trigger=%s cause=%d",
                 SleepPowerStateName(impl_->snapshot.previous_state),
                 SleepTriggerName(impl_->snapshot.trigger),
                 impl_->snapshot.wakeup_cause);
        g_sleep_resume_magic = 0;
        g_sleep_resume_previous_state = static_cast<int>(SleepPowerState::kNormal);
        g_sleep_resume_trigger = static_cast<int>(SleepTrigger::kSystemRequest);
        NotifyStateChanged(*impl_);
    }
}

bool BoardSleepManager::RequestModemSleep(SleepTrigger trigger, const char* reason) {
    if (!CanEnterSleepNow(*impl_)) {
        ESP_LOGW(GetLogTag(impl_->config), "Reject modem sleep: application is not ready");
        return false;
    }
    ESP_LOGI(GetLogTag(impl_->config),
             "Request modem sleep: trigger=%s reason=%s",
             SleepTriggerName(trigger),
             reason != nullptr ? reason : "unknown");
    EnterModemSleep(*impl_, trigger);
    return true;
}

bool BoardSleepManager::RequestLightSleep(SleepTrigger trigger, const char* reason) {
    ESP_LOGI(GetLogTag(impl_->config),
             "Request light sleep: trigger=%s reason=%s",
             SleepTriggerName(trigger),
             reason != nullptr ? reason : "unknown");
    return EnterLightSleep(*impl_, trigger);
}

bool BoardSleepManager::RequestDeepSleep(SleepTrigger trigger, const char* reason) {
    if (!CanEnterSleepNow(*impl_)) {
        ESP_LOGW(GetLogTag(impl_->config), "Reject deep sleep: application is not ready");
        return false;
    }
    impl_->snapshot.valid = true;
    impl_->snapshot.trigger = trigger;
    impl_->snapshot.previous_state = impl_->snapshot.current_state;
    impl_->snapshot.current_state = SleepPowerState::kDeepSleep;
    impl_->snapshot.woke_from_sleep = false;
    impl_->snapshot.wakeup_cause = -1;
    ESP_LOGI(GetLogTag(impl_->config),
             "Request deep sleep: trigger=%s reason=%s",
             SleepTriggerName(trigger),
             reason != nullptr ? reason : "unknown");
    NotifyStateChanged(*impl_);

    g_sleep_resume_magic = kSleepResumeMagic;
    g_sleep_resume_previous_state = static_cast<int>(SleepPowerState::kDeepSleep);
    g_sleep_resume_trigger = static_cast<int>(trigger);

    if (impl_->hooks.prepare_deep_sleep) {
        impl_->hooks.prepare_deep_sleep();
    }

    if (impl_->config.deep_sleep_ext0_gpio >= 0) {
        esp_err_t err = esp_sleep_enable_ext0_wakeup(static_cast<gpio_num_t>(impl_->config.deep_sleep_ext0_gpio),
                                                     impl_->config.deep_sleep_ext0_level);
        if (err != ESP_OK) {
            ESP_LOGW(GetLogTag(impl_->config),
                     "esp_sleep_enable_ext0_wakeup failed: %s",
                     esp_err_to_name(err));
        } else if (impl_->config.deep_sleep_ext0_level == 0) {
            (void)rtc_gpio_pullup_en(static_cast<gpio_num_t>(impl_->config.deep_sleep_ext0_gpio));
            (void)rtc_gpio_pulldown_dis(static_cast<gpio_num_t>(impl_->config.deep_sleep_ext0_gpio));
        } else {
            (void)rtc_gpio_pulldown_en(static_cast<gpio_num_t>(impl_->config.deep_sleep_ext0_gpio));
            (void)rtc_gpio_pullup_dis(static_cast<gpio_num_t>(impl_->config.deep_sleep_ext0_gpio));
        }
    }

    esp_deep_sleep_start();
    return true;
}

bool BoardSleepManager::TryGetSnapshot(SleepWakeSnapshot& snapshot) const {
    snapshot = impl_->snapshot;
    return snapshot.valid;
}

void BoardSleepManager::AddStateChangedCallback(StateChangedCallback callback) {
    if (callback) {
        impl_->callbacks.push_back(std::move(callback));
    }
}

}  // namespace dualeye::sleep
