#include "hw_watchdog_pulse.h"

#include <inttypes.h>
#include <stdio.h>

#include "esp_err.h"
#include "esp_log.h"

namespace {
constexpr const char *kTag = "HW_WDOG_PULSE";
constexpr uint32_t kTaskPriority = 5;
constexpr uint32_t kTaskStackSize = 1024;
constexpr uint32_t kHeartbeatJitterMs = 500;
}

HardwareWatchdogPulse::HardwareWatchdogPulse(gpio_num_t gpio_pin,
                                             uint32_t period_ms,
                                             uint32_t high_time_ms,
                                             bool default_high_level,
                                             ExtGpioFabric *gpio_fabric,
                                             extgpio_line_id_t ext_line_id)
    : gpio_pin_(gpio_pin),
      gpio_fabric_(gpio_fabric),
      ext_line_id_(ext_line_id),
      period_ms_(period_ms),
      high_time_ms_(high_time_ms),
      default_high_level_(default_high_level),
      default_level_(default_high_level ? 1 : 0),
      available_core_mask_(0),
      heartbeat_window_ms_(period_ms * 2),
      core_task_args_{},
      core_task_handles_{},
      feed_timer_(nullptr),
      pulse_off_timer_(nullptr),
      core_last_beat_us_{},
      core_started_mask_(0),
      expected_core_slot_(0),
      fault_latched_(false),
      running_(false),
      ready_(false) {
    const uint32_t used_cores = (portNUM_PROCESSORS < kMaxCores) ? portNUM_PROCESSORS : kMaxCores;
    available_core_mask_ = (used_cores == 0) ? 0 : ((1U << used_cores) - 1U);

    for (uint32_t i = 0; i < kMaxCores; ++i) {
        core_last_beat_us_[i].store(0, std::memory_order_relaxed);
    }

    ready_ = Init();
}

HardwareWatchdogPulse::~HardwareWatchdogPulse() {
    Shutdown(true);
}

bool HardwareWatchdogPulse::Init() {
    auto fail_init = [this]() {
        Shutdown(true);
        return false;
    };

    if (available_core_mask_ == 0) {
        ESP_LOGE(kTag, "no available CPU core");
        return fail_init();
    }
    const bool use_ext_line = (gpio_fabric_ != nullptr && ext_line_id_ != EXTGPIO_LINE_INVALID);
    const bool use_mcu_gpio = (gpio_pin_ != GPIO_NUM_NC && gpio_pin_ >= 0);
    if (!use_ext_line && !use_mcu_gpio) {
        ESP_LOGE(kTag, "invalid watchdog output, gpio=%d ext_line=%d",
                 static_cast<int>(gpio_pin_),
                 static_cast<int>(ext_line_id_));
        return fail_init();
    }
    if (period_ms_ == 0) {
        ESP_LOGE(kTag, "period_ms must be > 0");
        return fail_init();
    }
    if (high_time_ms_ == 0) {
        ESP_LOGE(kTag, "high_time_ms must be > 0");
        return fail_init();
    }
    if (high_time_ms_ >= period_ms_) {
        ESP_LOGW(kTag, "high_time_ms(%" PRIu32 ") >= period_ms(%" PRIu32 "), pulse may overlap",
                 high_time_ms_, period_ms_);
    }

    if (use_ext_line) {
        if (!gpio_fabric_->SetLineDirection(ext_line_id_, ExtGpioDirection::kOutput)) {
            ESP_LOGE(kTag, "SetLineDirection failed, ext_line=%d", static_cast<int>(ext_line_id_));
            return fail_init();
        }
    } else {
        gpio_config_t io_conf = {};
        io_conf.intr_type = GPIO_INTR_DISABLE;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pin_bit_mask = (1ULL << gpio_pin_);
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        esp_err_t gpio_err = gpio_config(&io_conf);
        if (gpio_err != ESP_OK) {
            ESP_LOGE(kTag, "gpio_config failed: %s", esp_err_to_name(gpio_err));
            return fail_init();
        }
    }
    if (!WritePulseLineLevel(default_level_)) {
        ESP_LOGE(kTag, "set default watchdog level failed");
        return fail_init();
    }

    esp_timer_create_args_t feed_timer_args = {
        .callback = &HardwareWatchdogPulse::FeedTimerCallback,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "hw_wdog_feed",
        .skip_unhandled_events = true,
    };
    esp_err_t err = esp_timer_create(&feed_timer_args, &feed_timer_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_timer_create(feed) failed: %s", esp_err_to_name(err));
        return fail_init();
    }

    esp_timer_create_args_t pulse_off_timer_args = {
        .callback = &HardwareWatchdogPulse::PulseOffTimerCallback,
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "hw_wdog_off",
        .skip_unhandled_events = true,
    };
    err = esp_timer_create(&pulse_off_timer_args, &pulse_off_timer_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_timer_create(off) failed: %s", esp_err_to_name(err));
        return fail_init();
    }

    running_.store(true, std::memory_order_release);

    for (uint32_t core_id = 0; core_id < kMaxCores; ++core_id) {
        if ((available_core_mask_ & (1U << core_id)) == 0) {
            continue;
        }

        core_task_args_[core_id].self = this;
        core_task_args_[core_id].core_id = core_id;
        core_task_args_[core_id].startup_delay_ms = (core_id == 0) ? 0 : period_ms_;

        char task_name[16];
        snprintf(task_name, sizeof(task_name), "hw_wdog_c%" PRIu32, core_id);
        BaseType_t ok = xTaskCreatePinnedToCore(&HardwareWatchdogPulse::CoreBeatTask,
                                                task_name,
                                                kTaskStackSize,
                                                &core_task_args_[core_id],
                                                kTaskPriority,
                                                &core_task_handles_[core_id],
                                                static_cast<BaseType_t>(core_id));
        if (ok != pdPASS) {
            ESP_LOGE(kTag, "xTaskCreatePinnedToCore failed for core %" PRIu32, core_id);
            return fail_init();
        }
    }

    err = esp_timer_start_periodic(feed_timer_, static_cast<uint64_t>(period_ms_) * 1000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_timer_start_periodic failed: %s", esp_err_to_name(err));
        return fail_init();
    }

    ESP_LOGI(kTag,
             "watchdog pulse started gpio=%d period=%" PRIu32 "ms high=%" PRIu32 "ms default=%d window=%" PRIu32 "ms",
             static_cast<int>(gpio_pin_),
             period_ms_,
             high_time_ms_,
             default_level_,
             heartbeat_window_ms_);
    return true;
}

bool HardwareWatchdogPulse::IsReady() const {
    return ready_;
}

bool HardwareWatchdogPulse::IsFaultLatched() const {
    return fault_latched_.load(std::memory_order_acquire);
}

uint32_t HardwareWatchdogPulse::GetPeriodMs() const {
    return period_ms_;
}

uint32_t HardwareWatchdogPulse::GetHighTimeMs() const {
    return high_time_ms_;
}

bool HardwareWatchdogPulse::GetDefaultHighLevel() const {
    return default_high_level_;
}

bool HardwareWatchdogPulse::IsCoreAlive(uint32_t core_id, int64_t now_us) const {
    if ((available_core_mask_ & (1U << core_id)) == 0) {
        return true;
    }

    if ((core_started_mask_.load(std::memory_order_acquire) & (1U << core_id)) == 0) {
        return false;
    }

    const int64_t last = core_last_beat_us_[core_id].load(std::memory_order_acquire);
    const int64_t age_us = now_us - last;
    const uint64_t alive_limit_us =
        static_cast<uint64_t>(heartbeat_window_ms_ + kHeartbeatJitterMs) * 1000ULL;
    return age_us >= 0 && static_cast<uint64_t>(age_us) <= alive_limit_us;
}

void HardwareWatchdogPulse::RecordCoreBeat(uint32_t core_id) {
    if (core_id >= kMaxCores) {
        return;
    }
    core_last_beat_us_[core_id].store(esp_timer_get_time(), std::memory_order_release);
    core_started_mask_.fetch_or((1U << core_id), std::memory_order_release);
}
 
void HardwareWatchdogPulse::EmitPulse() {
    if (!running_.load(std::memory_order_acquire)) {
        return;
    }

    const bool pulse_active = (default_level_ == 0);
    const int pulse_level = pulse_active ? 1 : 0;
    if (!WritePulseLineLevel(pulse_level)) {
        LatchFault("set pulse level failed", expected_core_slot_.load(std::memory_order_relaxed), -1);
        return;
    }

    esp_timer_stop(pulse_off_timer_);
    esp_err_t err = esp_timer_start_once(pulse_off_timer_, static_cast<uint64_t>(high_time_ms_) * 1000ULL);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_timer_start_once(off) failed: %s", esp_err_to_name(err));
        RestoreDefaultLevel();
        LatchFault("pulse_off timer failed", expected_core_slot_.load(std::memory_order_relaxed), -1);
    }
}

void HardwareWatchdogPulse::RestoreDefaultLevel() {
    (void)WritePulseLineLevel(default_level_);
}

bool HardwareWatchdogPulse::WritePulseLineLevel(int level) {
    if (gpio_fabric_ != nullptr && ext_line_id_ != EXTGPIO_LINE_INVALID) {
        gpio_fabric_->SetLineDirection(ext_line_id_, ExtGpioDirection::kOutput);
        return gpio_fabric_->WriteLine(ext_line_id_, level != 0);
    }
    if (gpio_pin_ == GPIO_NUM_NC || gpio_pin_ < 0) {
        return false;
    }
    return gpio_set_level(gpio_pin_, level) == ESP_OK;
}

void HardwareWatchdogPulse::Shutdown(bool restore_gpio_level) {
    running_.store(false, std::memory_order_release);

    if (feed_timer_ != nullptr) {
        esp_timer_stop(feed_timer_);
        esp_timer_delete(feed_timer_);
        feed_timer_ = nullptr;
    }

    if (pulse_off_timer_ != nullptr) {
        esp_timer_stop(pulse_off_timer_);
        esp_timer_delete(pulse_off_timer_);
        pulse_off_timer_ = nullptr;
    }

    for (uint32_t i = 0; i < kMaxCores; ++i) {
        if (core_task_handles_[i] != nullptr) {
            vTaskDelete(core_task_handles_[i]);
            core_task_handles_[i] = nullptr;
        }
    }

    if (restore_gpio_level) {
        (void)WritePulseLineLevel(default_level_);
    }
}

void HardwareWatchdogPulse::LatchFault(const char *reason, uint32_t core_id, int64_t age_us) {
    bool expected = false;
    if (!fault_latched_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel, std::memory_order_acquire)) {
        return;
    }

    running_.store(false, std::memory_order_release);
    esp_timer_stop(feed_timer_);
    esp_timer_stop(pulse_off_timer_);
    RestoreDefaultLevel();

    if (age_us >= 0) {
        ESP_LOGE(kTag, "FAULT: %s core=%" PRIu32 " age=%" PRId64 "us, stop feeding",
                 reason, core_id, age_us);
    } else {
        ESP_LOGE(kTag, "FAULT: %s, stop feeding", reason);
    }
}

void HardwareWatchdogPulse::CoreBeatTask(void *arg) {
    CoreTaskArg *task_arg = static_cast<CoreTaskArg *>(arg);
    HardwareWatchdogPulse *self = task_arg->self;
    const uint32_t core_id = task_arg->core_id;
    const TickType_t startup_delay_ticks = pdMS_TO_TICKS(task_arg->startup_delay_ms);
    TickType_t interval_ticks = pdMS_TO_TICKS(self->heartbeat_window_ms_);
    if (interval_ticks == 0) {
        interval_ticks = 1;
    }

    if (startup_delay_ticks > 0) {
        vTaskDelay(startup_delay_ticks);
    }

    TickType_t last_wake = xTaskGetTickCount();
    while (self->running_.load(std::memory_order_acquire)) {
        self->RecordCoreBeat(core_id);
        vTaskDelayUntil(&last_wake, interval_ticks);
    }

    vTaskSuspend(nullptr);
}

void HardwareWatchdogPulse::FeedTimerCallback(void *arg) {
    HardwareWatchdogPulse *self = static_cast<HardwareWatchdogPulse *>(arg);
    if (!self->running_.load(std::memory_order_acquire) ||
        self->fault_latched_.load(std::memory_order_acquire)) {
        return;
    }

    if ((self->core_started_mask_.load(std::memory_order_acquire) & self->available_core_mask_) !=
        self->available_core_mask_) {
        return; // warm-up: wait until all core beat tasks have started.
    }

    const int64_t now_us = esp_timer_get_time();
    const uint32_t slot = self->expected_core_slot_.load(std::memory_order_relaxed);
    const int64_t last_us = self->core_last_beat_us_[slot].load(std::memory_order_acquire);
    const int64_t age_us = now_us - last_us;

    if (!self->IsCoreAlive(slot, now_us)) {
        self->LatchFault("core heartbeat timeout", slot, age_us);
        return;
    }

    self->EmitPulse();

    if (self->available_core_mask_ == 0x3U) {
        self->expected_core_slot_.store((slot == 0) ? 1 : 0, std::memory_order_relaxed);
    } else {
        self->expected_core_slot_.store(0, std::memory_order_relaxed);
    }
}

void HardwareWatchdogPulse::PulseOffTimerCallback(void *arg) {
    HardwareWatchdogPulse *self = static_cast<HardwareWatchdogPulse *>(arg);
    if (!self->running_.load(std::memory_order_acquire)) {
        return;
    }
    self->RestoreDefaultLevel();
}
