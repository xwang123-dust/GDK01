#include "Servo_Kpower_I2C_V2.h"

#include "servo_kpower_i2c_v2_internal.h"

#include <array>
#include <cstdio>

#include <esp_log.h>

#include "sdkconfig.h"

using namespace servo_kpower_i2c_v2_internal;

#define SERVO_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#define SERVO_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)

#if CONFIG_SERVO_KPOWER_VERBOSE_LOG
#define SERVO_TRACE(...) ESP_LOGD(kTag, __VA_ARGS__)
#else
#define SERVO_TRACE(...) do { } while (0)
#endif

bool Servo_Kpower_I2C_V2::IsFaultLatched() {
    bool latched = false;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        latched = fault_latched_;
        xSemaphoreGive(mutex_);
    }
    return latched;
}

bool Servo_Kpower_I2C_V2::ClearFaultAndRearm() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }

    if (!fault_latched_) {
        SERVO_LOGI("servo manual clear skipped: no latched fault");
        xSemaphoreGive(mutex_);
        return true;
    }

    SERVO_LOGW("servo manual clear start: latched_status=0x%02X consecutive_alarm=%u recovery_attempts=%u",
               static_cast<unsigned>(latched_fault_status_),
               static_cast<unsigned>(consecutive_alarm_count_),
               static_cast<unsigned>(recovery_attempt_count_));

    bool recovered = false;
    for (unsigned attempt = 1; attempt <= kMaxManualRecoveryAttempts; ++attempt) {
        SERVO_LOGW("servo manual clear attempt=%u/%u",
                   static_cast<unsigned>(attempt),
                   static_cast<unsigned>(kMaxManualRecoveryAttempts));
        const ReinitializeResult result = ReinitializeServoLocked("manual clear", true);
        if (result == ReinitializeResult::kRecovered) {
            recovered = true;
            break;
        }
        if (result != ReinitializeResult::kRetryableFailure || attempt == kMaxManualRecoveryAttempts) {
            SERVO_LOGW("servo manual clear stop: attempt=%u/%u result=%s",
                       static_cast<unsigned>(attempt),
                       static_cast<unsigned>(kMaxManualRecoveryAttempts),
                       result == ReinitializeResult::kTerminalFailure ? "terminal_failure" : "retryable_failure");
            break;
        }
        SERVO_LOGW("servo manual clear retry: attempt=%u/%u delay_ms=%u",
                   static_cast<unsigned>(attempt),
                   static_cast<unsigned>(kMaxManualRecoveryAttempts),
                   static_cast<unsigned>(kManualRecoveryRetryDelayMs));
        vTaskDelay(pdMS_TO_TICKS(kManualRecoveryRetryDelayMs));
    }
    if (recovered) {
        fault_latched_ = false;
        latched_fault_status_ = 0;
        consecutive_alarm_count_ = 0;
        recovery_attempt_count_ = 0;
        invalid_state_streak_ = 0;
        recovery_pending_ = false;
    } else if (powered_on_) {
        (void)WriteServoMoveSpeedLocked(kMoveSpeedStopDps);
        force_torque_refresh_ = false;
        (void)WriteServoTorqueEnableLocked(false, true);
    }

    if (!recovered) {
        DumpRegistersLocked("manual-clear-failed");
    }
    xSemaphoreGive(mutex_);
    return recovered;
}

void Servo_Kpower_I2C_V2::IrqTask(void* arg) {
    auto* servo = static_cast<Servo_Kpower_I2C_V2*>(arg);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (servo == nullptr || servo->mutex_ == nullptr) {
            continue;
        }
        while (servo->irq_asserted_.exchange(false, std::memory_order_acq_rel)) {
            if (xSemaphoreTake(servo->mutex_, pdMS_TO_TICKS(20)) != pdTRUE) {
                servo->irq_asserted_.store(true, std::memory_order_release);
                vTaskDelay(pdMS_TO_TICKS(1));
                continue;
            }
            if (servo->powered_on_) {
                servo->SampleInterruptStateLocked();
            }
            xSemaphoreGive(servo->mutex_);
        }
    }
}

bool Servo_Kpower_I2C_V2::RecoverFromFaultLocked() {
    if (!recovery_pending_) {
        return false;
    }
    if (fault_latched_) {
        recovery_pending_ = false;
        return false;
    }
    if (recovery_attempt_count_ >= kMaxAutoRecoveryAttempts) {
        LatchFaultLocked("recovery_budget_exhausted", last_status_);
        return false;
    }

    SERVO_LOGW("servo recovery start: invalid_state_streak=%u status_valid=%d status=0x%02X",
               static_cast<unsigned>(invalid_state_streak_), status_valid_ ? 1 : 0,
               static_cast<unsigned>(last_status_));

    recovery_pending_ = false;
    invalid_state_streak_ = 0;
    ++recovery_attempt_count_;
    const bool recovered = ReinitializeServoLocked("recovery", false) == ReinitializeResult::kRecovered;
    if (!recovered) {
        DumpRegistersLocked("recovery-failed");
    }
    return recovered;
}

Servo_Kpower_I2C_V2::ReinitializeResult Servo_Kpower_I2C_V2::ReinitializeServoLocked(const char* source,
                                                                                      bool require_status_clear) {
    if (!PulsePowerResetLocked(source)) {
        return ReinitializeResult::kRetryableFailure;
    }

    i2c_xfer_warn_count_ = 0;
    invalid_state_streak_ = 0;
    recovery_pending_ = false;

    uint8_t servo_id = 0;
    if (!WarmupProbeServoIdLocked(&servo_id)) {
        SERVO_LOGW("servo %s probe failed", source);
        return ReinitializeResult::kRetryableFailure;
    }
    SERVO_TRACE("servo %s probe ok: servo_id=0x%02X", source, static_cast<unsigned>(servo_id));

    const bool speed_mode_ok = WriteRegisterLocked(kRegSpeedMode, &kSpeedModeClosedLoop, 1);
    const uint8_t clear_status = 0;
    const bool clear_status_ok = WriteRegisterLocked(kRegStatus, &clear_status, 1);
    SERVO_TRACE("servo %s clear status reg before torque rearm: ok=%d reg=0x%02X value=0x%02X",
                source,
                clear_status_ok ? 1 : 0,
                static_cast<unsigned>(kRegStatus),
                static_cast<unsigned>(clear_status));
    force_torque_refresh_ = true;
    const bool torque_ok = WriteServoTorqueEnableLocked(true, true);
    if (torque_ok) {
        force_torque_refresh_ = false;
    }

    const bool speed_ok = WriteServoMoveSpeedLocked(kMoveSpeedStopDps);
    last_cmd_speed_reg_ = kMoveSpeedStopDps;

    const uint16_t hold_goal = ClampDuty(target_duty_);
    const bool goal_ok = WriteGoalPositionLocked(hold_goal);
    if (goal_ok) {
        last_cmd_goal_raw_ = hold_goal;
    }

    uint16_t position_raw = 0;
    if (ReadCurrentPositionLocked(&position_raw)) {
        present_position_raw_ = ClampDuty(position_raw);
        current_duty_ = present_position_raw_;
    } else {
        current_duty_ = hold_goal;
    }
    target_duty_ = hold_goal;
    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    uint8_t status = 0;
    status_valid_ = false;
    const bool have_status = ReadStatusLocked(&status);
    if (have_status) {
        last_status_ = status;
        status_valid_ = true;
        SERVO_TRACE("servo %s status=0x%02X", source, static_cast<unsigned>(status));
    }

    const bool status_cleared = have_status && status == 0;
    const bool config_ok = speed_mode_ok && clear_status_ok && torque_ok && speed_ok && goal_ok;
    const bool recovered = config_ok && (!require_status_clear || status_cleared);
    if (!recovered) {
        SERVO_LOGW("servo %s failed: speed_mode_ok=%d clear_status_ok=%d torque_ok=%d speed_ok=%d goal_ok=%d have_status=%d status=0x%02X require_status_clear=%d",
                   source,
                   speed_mode_ok ? 1 : 0,
                   clear_status_ok ? 1 : 0,
                   torque_ok ? 1 : 0,
                   speed_ok ? 1 : 0,
                   goal_ok ? 1 : 0,
                   have_status ? 1 : 0,
                   static_cast<unsigned>(have_status ? status : last_status_),
                   require_status_clear ? 1 : 0);
        const bool retryable = !config_ok || !have_status || (require_status_clear && !status_cleared);
        return retryable ? ReinitializeResult::kRetryableFailure
                         : ReinitializeResult::kTerminalFailure;
    }

    if (have_status) {
        UpdateAlarmStateLocked(status, source);
    }
    return ReinitializeResult::kRecovered;
}

bool Servo_Kpower_I2C_V2::PulsePowerResetLocked(const char* source) {
    if (gpio_fabric_ == nullptr || vdd_line_ == EXTGPIO_LINE_INVALID) {
        SERVO_LOGW("servo %s power reset fallback: no VDD line, use default power sequence", source);
        SetPowerLocked(false);
        SetPowerLocked(true);
        return powered_on_;
    }

    ReleaseI2cDeviceLocked();
    torque_enabled_ = false;
    force_torque_refresh_ = false;
    InvalidateCommandCacheLocked();

    if (!gpio_fabric_->WriteLine(vdd_line_, false)) {
        SERVO_LOGW("servo %s power reset low failed", source);
        return false;
    }
    powered_on_ = false;
    vdd_hw_asserted_ = false;
    SERVO_TRACE("servo %s power reset low: hold_ms=%u",
                source, static_cast<unsigned>(kRecoveryPowerResetLowMs));
    vTaskDelay(pdMS_TO_TICKS(kRecoveryPowerResetLowMs));

    if (!gpio_fabric_->WriteLine(vdd_line_, true)) {
        SERVO_LOGW("servo %s power reset high failed", source);
        return false;
    }
    powered_on_ = true;
    vdd_hw_asserted_ = true;
    InvalidateCommandCacheLocked();
    SERVO_TRACE("servo %s power reset high: settle_ms=%u",
                source, static_cast<unsigned>(kRecoveryPowerResetHighSettleMs));
    vTaskDelay(pdMS_TO_TICKS(kRecoveryPowerResetHighSettleMs));

    return true;
}

void Servo_Kpower_I2C_V2::LogXferErrorLocked(bool is_write, uint8_t reg_addr, esp_err_t err) {
    if (err == ESP_ERR_INVALID_STATE) {
        ++invalid_state_streak_;
        if (!recovery_pending_ && invalid_state_streak_ >= kInvalidStateRecoveryThreshold) {
            recovery_pending_ = true;
            ESP_LOGW(kTag, "schedule servo recovery after %u invalid-state failures",
                     static_cast<unsigned>(invalid_state_streak_));
        }
    } else {
        invalid_state_streak_ = 0;
    }

    ++i2c_xfer_warn_count_;
    const unsigned count = i2c_xfer_warn_count_;
    if (count <= kI2cXferWarnBurst) {
        ESP_LOGW(kTag, "%s reg 0x%02X failed: addr=0x%02X err=%s",
                 is_write ? "write" : "read", reg_addr, kDeviceAddress, esp_err_to_name(err));
        return;
    }
    if (count == kI2cXferWarnBurst + 1) {
        ESP_LOGW(kTag, "continued i2c failures (%s); suppressing transfer logs until next success",
                 esp_err_to_name(err));
    }
}

void Servo_Kpower_I2C_V2::DumpRegistersLocked(const char* reason) {
    if (!powered_on_) {
        SERVO_LOGW("skip register dump: reason=%s power=0", reason);
        return;
    }

    std::array<uint8_t, kDumpChunkSize> reg_buf = {};
    char line_buf[kDumpChunkSize * 3] = {};
    for (uint8_t reg = kDumpRegStart; reg <= kDumpRegEnd; reg = static_cast<uint8_t>(reg + kDumpChunkSize)) {
        const size_t remaining = static_cast<size_t>(kDumpRegEnd - reg + 1);
        const size_t chunk = std::min(kDumpChunkSize, remaining);
        if (!ReadRegisterLocked(reg, reg_buf.data(), chunk)) {
            SERVO_LOGW("register dump failed: reason=%s reg=0x%02X", reason, reg);
            return;
        }

        size_t offset = 0;
        line_buf[0] = '\0';
        for (size_t i = 0; i < chunk; ++i) {
            const int written = std::snprintf(&line_buf[offset], sizeof(line_buf) - offset,
                                              "%02X%s",
                                              static_cast<unsigned>(reg_buf[i]),
                                              (i + 1 < chunk) ? " " : "");
            if (written <= 0) {
                break;
            }
            offset += static_cast<size_t>(written);
            if (offset >= sizeof(line_buf)) {
                break;
            }
        }

        SERVO_LOGI("register dump reason=%s reg=0x%02X data=%s", reason, reg, line_buf);
    }
}

void Servo_Kpower_I2C_V2::UpdateAlarmStateLocked(uint8_t status, const char* source) {
    last_status_ = status;
    status_valid_ = true;
    if (status == 0) {
        consecutive_alarm_count_ = 0;
        recovery_attempt_count_ = 0;
        return;
    }

    ++consecutive_alarm_count_;
    SERVO_LOGW("servo alarm: source=%s status=0x%02X consecutive=%u",
               source, static_cast<unsigned>(status), static_cast<unsigned>(consecutive_alarm_count_));
    if (consecutive_alarm_count_ >= kConsecutiveAlarmLatchThreshold) {
        LatchFaultLocked("consecutive_alarm", status);
    }
}

void Servo_Kpower_I2C_V2::LatchFaultLocked(const char* reason, uint8_t status) {
    if (fault_latched_) {
        return;
    }

    fault_latched_ = true;
    latched_fault_status_ = status;
    recovery_pending_ = false;
    sweep_enabled_ = false;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;
    target_duty_ = current_duty_;

    SERVO_LOGW("servo fault latched: reason=%s status=0x%02X recovery_attempts=%u",
               reason, static_cast<unsigned>(status), static_cast<unsigned>(recovery_attempt_count_));
    DumpRegistersLocked("fault-latch");

    if (powered_on_) {
        (void)WriteServoMoveSpeedLocked(kMoveSpeedStopDps);
        force_torque_refresh_ = false;
        (void)WriteServoTorqueEnableLocked(false, true);
    }
}

bool Servo_Kpower_I2C_V2::IsMotionBlockedLocked(const char* action) {
    if (!fault_latched_) {
        return false;
    }

    SERVO_LOGW("servo motion blocked: action=%s status=0x%02X consecutive_alarm=%u recovery_attempts=%u",
               action, static_cast<unsigned>(latched_fault_status_),
               static_cast<unsigned>(consecutive_alarm_count_),
               static_cast<unsigned>(recovery_attempt_count_));
    return true;
}

void Servo_Kpower_I2C_V2::SampleInterruptStateLocked() {
    uint16_t position_raw = 0;
    const bool have_pos = ReadCurrentPositionLocked(&position_raw);
    if (have_pos) {
        present_position_raw_ = ClampDuty(position_raw);
        current_duty_ = present_position_raw_;
    }

    uint8_t runtime_status = 0;
    const bool have_status = ReadStatusLocked(&runtime_status);
    if (have_status) {
        UpdateAlarmStateLocked(runtime_status, "irq");
    }
    force_torque_refresh_ = true;

    if (have_pos || have_status) {
        SERVO_LOGI("irq sampled: present_raw=%u status=0x%02X",
                   static_cast<unsigned>(have_pos ? present_position_raw_ : current_duty_),
                   static_cast<unsigned>(have_status ? runtime_status : last_status_));
    }
    if (have_status && runtime_status != 0) {
        DumpRegistersLocked("irq-alarm");
    }
}
