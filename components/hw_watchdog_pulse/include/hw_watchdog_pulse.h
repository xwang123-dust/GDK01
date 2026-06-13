#ifndef HW_WATCHDOG_PULSE_H_
#define HW_WATCHDOG_PULSE_H_

#include <atomic>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_timer.h"
#include "extgpio/gpio_fabric.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "watchdog/hardware_watchdog.h"

class HardwareWatchdogPulse : public HardwareWatchdog {
public:
    HardwareWatchdogPulse(gpio_num_t gpio_pin,
                          uint32_t period_ms,
                          uint32_t high_time_ms,
                          bool default_high_level,
                          ExtGpioFabric *gpio_fabric = nullptr,
                          extgpio_line_id_t ext_line_id = EXTGPIO_LINE_INVALID);
    ~HardwareWatchdogPulse() override;

    bool IsReady() const override;
    bool IsFaultLatched() const override;
    uint32_t GetPeriodMs() const override;
    uint32_t GetHighTimeMs() const override;
    bool GetDefaultHighLevel() const override;

private:
    static constexpr uint32_t kMaxCores = 2;

    struct CoreTaskArg {
        HardwareWatchdogPulse *self;
        uint32_t core_id;
        uint32_t startup_delay_ms;
    };

    bool Init();
    void Shutdown(bool restore_gpio_level);
    bool IsCoreAlive(uint32_t core_id, int64_t now_us) const;
    void RecordCoreBeat(uint32_t core_id);
    void EmitPulse();
    void RestoreDefaultLevel();
    bool WritePulseLineLevel(int level);
    void LatchFault(const char *reason, uint32_t core_id, int64_t age_us);

    static void CoreBeatTask(void *arg);
    static void FeedTimerCallback(void *arg);
    static void PulseOffTimerCallback(void *arg);

    gpio_num_t gpio_pin_;
    ExtGpioFabric *gpio_fabric_;
    extgpio_line_id_t ext_line_id_ = EXTGPIO_LINE_INVALID;
    uint32_t period_ms_;
    uint32_t high_time_ms_;
    bool default_high_level_;
    int default_level_;
    uint32_t available_core_mask_;
    uint32_t heartbeat_window_ms_;

    CoreTaskArg core_task_args_[kMaxCores];
    TaskHandle_t core_task_handles_[kMaxCores];

    esp_timer_handle_t feed_timer_;
    esp_timer_handle_t pulse_off_timer_;

    std::atomic<int64_t> core_last_beat_us_[kMaxCores];
    std::atomic<uint32_t> core_started_mask_;
    std::atomic<uint32_t> expected_core_slot_;
    std::atomic<bool> fault_latched_;
    std::atomic<bool> running_;
    bool ready_;
};

#endif // HW_WATCHDOG_PULSE_H_
