#include "Servo_Kpower_I2C_V2.h"
#include "servo_kpower_i2c_v2_internal.h"

#include <algorithm>
#include <array>
#include <cstring>

#include <esp_err.h>
#include <esp_log.h>
#include <freertos/idf_additions.h>

#include "sdkconfig.h"

#ifndef CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
#define CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT 0
#endif

#ifndef CONFIG_SERVO_KPOWER_VERBOSE_LOG
#define CONFIG_SERVO_KPOWER_VERBOSE_LOG 1
#endif

using namespace servo_kpower_i2c_v2_internal;

#define SERVO_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)
#define SERVO_LOGW(...) ESP_LOGW(kTag, __VA_ARGS__)

#if CONFIG_SERVO_KPOWER_VERBOSE_LOG
#define SERVO_TRACE(...) ESP_LOGD(kTag, __VA_ARGS__)
#else
#define SERVO_TRACE(...) do { } while (0)
#endif

static_assert(AngleToRaw(kBusinessAngleMaxDeg) == kRawFullScale);
static_assert(RawToAngle(kRawFullScale) == kBusinessAngleMaxDeg);
static_assert(ClampSpeedDps(kSpeedMaxDps + 1) == kSpeedMaxDps);
static_assert(BuildMoveSpeedReg(120) == 120);

Servo_Kpower_I2C_V2::Servo_Kpower_I2C_V2(i2c_master_bus_handle_t i2c_bus,
                                         ExtGpioFabric* gpio_fabric,
                                         extgpio_line_id_t int_line,
                                         extgpio_line_id_t vdd_line)
    : i2c_bus_(i2c_bus),
      gpio_fabric_(gpio_fabric),
      int_line_(int_line),
      vdd_line_(vdd_line),
      step_(kDefaultSpeedDps),
      interval_ms_(kDefaultIntervalMs) {
    current_duty_ = AngleToDuty(kWingParkAngleDeg);
    present_position_raw_ = current_duty_;
    target_duty_ = current_duty_;

    mutex_ = xSemaphoreCreateMutex();
    if (mutex_ == nullptr) {
        ESP_LOGE(kTag, "Create mutex failed");
        return;
    }

    if (gpio_fabric_ != nullptr && vdd_line_ != EXTGPIO_LINE_INVALID) {
        (void)gpio_fabric_->SetLineDirection(vdd_line_, ExtGpioDirection::kOutput);
#if CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
        // Bring-up option: keep the servo rail on after ext-GPIO fabric is ready.
        if (gpio_fabric_->WriteLine(vdd_line_, true)) {
            powered_on_ = true;
            vdd_hw_asserted_ = true;
            vTaskDelay(pdMS_TO_TICKS(kPowerSettleRampMs));
            ESP_LOGW(kTag,
                     "SERVO_KPOWER_KEEP_VDD_ON_BOOT enabled: VDD stays on at init and park will not power off");
        }
#else
        if (gpio_fabric_->WriteLine(vdd_line_, false)) {
            powered_on_ = false;
            vdd_hw_asserted_ = false;
        }
#endif
    }

    if (gpio_fabric_ != nullptr && int_line_ != EXTGPIO_LINE_INVALID) {
        (void)gpio_fabric_->SetLineDirection(int_line_, ExtGpioDirection::kInput);
        (void)gpio_fabric_->AttachInterrupt(int_line_, ExtGpioInterruptEdge::kBoth,
                                            [this](bool logical_active) {
                                                (void)logical_active;
                                                // Latch the irq event so short pulses are not overwritten by the next edge.
                                                irq_asserted_.store(true, std::memory_order_release);
                                                if (irq_task_handle_ != nullptr) {
                                                    xTaskNotifyGive(irq_task_handle_);
                                                }
                                            });
    }

    BaseType_t ret = pdFAIL;
#if CONFIG_SPIRAM
    ret = xTaskCreateWithCaps(ControlTask, "servo_kp_i2c", 4096, this, 5, &task_handle_, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ret == pdPASS) {
        task_stack_in_psram_ = true;
    } else {
        ESP_LOGW(kTag, "Servo control PSRAM stack allocation failed, fallback to internal stack");
    }
#endif
    if (ret != pdPASS) {
        ret = xTaskCreate(ControlTask, "servo_kp_i2c", 4096, this, 5, &task_handle_);
        task_stack_in_psram_ = false;
    }
    if (ret != pdPASS) {
        ESP_LOGE(kTag, "Create task failed");
        task_handle_ = nullptr;
    }

    BaseType_t irq_ret = xTaskCreate(IrqTask, "servo_kp_irq", 2048, this, 6, &irq_task_handle_);
    if (irq_ret != pdPASS) {
        ESP_LOGE(kTag, "Create irq task failed");
        irq_task_handle_ = nullptr;
    }
}

Servo_Kpower_I2C_V2::~Servo_Kpower_I2C_V2() {
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (irq_task_handle_ != nullptr) {
            vTaskDelete(irq_task_handle_);
            irq_task_handle_ = nullptr;
        }
        if (task_handle_ != nullptr) {
            if (task_stack_in_psram_) {
                vTaskDeleteWithCaps(task_handle_);
            } else {
                vTaskDelete(task_handle_);
            }
            task_handle_ = nullptr;
        }
        (void)WriteServoMoveSpeedLocked(0);
        (void)WriteServoTorqueEnableLocked(false, true);
#if !CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
        SetPowerLocked(false);
#endif
        xSemaphoreGive(mutex_);
    } else if (task_handle_ != nullptr) {
        if (irq_task_handle_ != nullptr) {
            vTaskDelete(irq_task_handle_);
            irq_task_handle_ = nullptr;
        }
        if (task_stack_in_psram_) {
            vTaskDeleteWithCaps(task_handle_);
        } else {
            vTaskDelete(task_handle_);
        }
        task_handle_ = nullptr;
    }

    if (gpio_fabric_ != nullptr && int_line_ != EXTGPIO_LINE_INVALID) {
        (void)gpio_fabric_->AttachInterrupt(int_line_, ExtGpioInterruptEdge::kNone, nullptr);
    }

    if (i2c_dev_ != nullptr) {
        (void)i2c_master_bus_rm_device(i2c_dev_);
        i2c_dev_ = nullptr;
    }

    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

void Servo_Kpower_I2C_V2::enable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("enable")) {
        xSemaphoreGive(mutex_);
        return;
    }

    SetPowerLocked(true);
    i2c_xfer_warn_count_ = 0;
    SERVO_LOGI("enable: addr=0x%02X speed_dps=%u current_raw=%u(%u deg) target_raw=%u(%u deg)",
               kDeviceAddress, static_cast<unsigned>(step_),
               static_cast<unsigned>(current_duty_), static_cast<unsigned>(DutyToAngle(current_duty_)),
               static_cast<unsigned>(target_duty_), static_cast<unsigned>(DutyToAngle(target_duty_)));

    uint8_t servo_id = 0;
    bool probe_ok = WarmupProbeServoIdLocked(&servo_id);
    if (!probe_ok) {
        ESP_LOGW(kTag,
                 "servo ID probe failed after %u tries; detaching stale i2c device handle",
                 static_cast<unsigned>(kIdProbeRetries));
        ReleaseI2cDeviceLocked();
        vTaskDelay(pdMS_TO_TICKS(kI2cStaleHandleRecoveryMs));
        probe_ok = WarmupProbeServoIdLocked(&servo_id);
    }
    if (probe_ok) {
        SERVO_LOGI("i2c communication ok: servo_id=0x%02X", servo_id);
        vTaskDelay(pdMS_TO_TICKS(kPostIdProbeSettleMs));
    } else {
        ESP_LOGW(kTag,
                 "servo unreachable after re-probe; check VDD and I2C1, or enable CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT");
#if !CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
        SetPowerLocked(false);
#endif
        xSemaphoreGive(mutex_);
        return;
    }

    uint8_t status = 0;
    if (ReadStatusLocked(&status)) {
        SERVO_LOGI("servo status=0x%02X", status);
        if (status != 0) {
            SERVO_LOGW("servo enable saw nonzero status=0x%02X, trigger auto recovery",
                       static_cast<unsigned>(status));
            const ReinitializeResult recovery_result = ReinitializeServoLocked("enable auto recovery", true);
            if (recovery_result == ReinitializeResult::kRecovered) {
                invalid_state_streak_ = 0;
                recovery_pending_ = false;
                auto_power_off_ = false;
                auto_power_off_waiting_ = false;
                xSemaphoreGive(mutex_);
                return;
            }
            SERVO_LOGW("servo enable auto recovery failed: status=0x%02X result=%s",
                       static_cast<unsigned>(status),
                       recovery_result == ReinitializeResult::kTerminalFailure ? "terminal_failure" : "retryable_failure");
            LatchFaultLocked("enable_status_recovery_failed", status);
            xSemaphoreGive(mutex_);
            return;
        }
        UpdateAlarmStateLocked(status, "enable");
        if (fault_latched_) {
            xSemaphoreGive(mutex_);
            return;
        }
    }

    (void)WriteRegisterLocked(kRegSpeedMode, &kSpeedModeClosedLoop, 1);
    force_torque_refresh_ = true;
    if (WriteServoTorqueEnableLocked(true, true)) {
        force_torque_refresh_ = false;
    }
    (void)WriteServoMoveSpeedLocked(kMoveSpeedStopDps);
    last_cmd_speed_reg_ = kMoveSpeedStopDps;
    (void)WriteGoalPositionLocked(current_duty_);
    last_cmd_goal_raw_ = current_duty_;
    invalid_state_streak_ = 0;
    recovery_pending_ = false;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::disable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    SetSwingSpeedDpsLocked(kParkSpeedDps);
    target_duty_ = AngleToDuty(kWingParkAngleDeg);
    auto_power_off_ = true;
    auto_power_off_waiting_ = false;

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::setAngle(uint16_t angle) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("setAngle")) {
        xSemaphoreGive(mutex_);
        return;
    }

    target_duty_ = AngleToDuty(angle);
    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;
    InvalidateCommandCacheLocked();

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::setAngleLoop(uint16_t angle) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("setAngleLoop")) {
        xSemaphoreGive(mutex_);
        return;
    }

    sweep_start_duty_ = current_duty_;
    sweep_end_duty_ = AngleToDuty(angle);
    if (sweep_start_duty_ == sweep_end_duty_) {
        sweep_enabled_ = false;
        target_duty_ = sweep_end_duty_;
    } else {
        sweep_enabled_ = true;
        sweep_forward_ = sweep_start_duty_ < sweep_end_duty_;
        sweep_chase_goal_ = sweep_forward_ ? sweep_end_duty_ : sweep_start_duty_;
        sweep_chase_miss_ticks_ = 0;
        target_duty_ = sweep_chase_goal_;
    }
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    if (powered_on_ && sweep_enabled_) {
        InvalidateCommandCacheLocked();
        CommitSweepEndpointLocked(true);
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t speed_dps, uint32_t interval_ms) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("setSweep")) {
        xSemaphoreGive(mutex_);
        return;
    }

    sweep_start_duty_ = AngleToDuty(start_angle);
    sweep_end_duty_ = AngleToDuty(end_angle);
    SetSwingSpeedDpsLocked(speed_dps);
    interval_ms_ = (interval_ms < kIntervalMinMs) ? kIntervalMinMs : interval_ms;

    if (sweep_start_duty_ == sweep_end_duty_) {
        sweep_enabled_ = false;
        target_duty_ = sweep_end_duty_;
    } else {
        sweep_enabled_ = true;
        sweep_forward_ = current_duty_ < sweep_end_duty_;
        sweep_chase_goal_ = sweep_forward_ ? sweep_end_duty_ : sweep_start_duty_;
        sweep_chase_miss_ticks_ = 0;
        target_duty_ = sweep_chase_goal_;
    }
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;
    SERVO_LOGI("setSweep: start=%u deg(raw=%u) end=%u deg(raw=%u) speed_dps=%u interval=%u ms",
               static_cast<unsigned>(start_angle), static_cast<unsigned>(sweep_start_duty_),
               static_cast<unsigned>(end_angle), static_cast<unsigned>(sweep_end_duty_),
               static_cast<unsigned>(step_),
               static_cast<unsigned>(interval_ms_));

    if (powered_on_ && sweep_enabled_) {
        InvalidateCommandCacheLocked();
        CommitSweepEndpointLocked(true);
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::stopSweep() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_waiting_ = false;

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::setDuty(uint16_t duty) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("setDuty")) {
        xSemaphoreGive(mutex_);
        return;
    }

    target_duty_ = ClampDuty(duty);
    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;
    InvalidateCommandCacheLocked();

    xSemaphoreGive(mutex_);
}

uint16_t Servo_Kpower_I2C_V2::getCurrentDuty() {
    uint16_t duty = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        duty = current_duty_;
        xSemaphoreGive(mutex_);
    }
    return duty;
}

void Servo_Kpower_I2C_V2::stopAndPark() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("stopAndPark")) {
        xSemaphoreGive(mutex_);
        return;
    }

    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    SetSwingSpeedDpsLocked(kParkSpeedDps);
    target_duty_ = AngleToDuty(kWingParkAngleDeg);
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;
    InvalidateCommandCacheLocked();

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::setStep(uint16_t speed_dps) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    if (IsMotionBlockedLocked("setStep")) {
        xSemaphoreGive(mutex_);
        return;
    }

    SetSwingSpeedDpsLocked(speed_dps);
    last_cmd_speed_reg_ = kInvalidCachedSpeedReg;

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C_V2::setInterval(uint32_t interval_ms) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    interval_ms_ = (interval_ms < kIntervalMinMs) ? kIntervalMinMs : interval_ms;

    xSemaphoreGive(mutex_);
}

uint16_t Servo_Kpower_I2C_V2::getCurrentAngle() {
    uint16_t angle = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        bool restore_power = false;
        if (AcquireReadPowerLocked(&restore_power)) {
            uint16_t pos = 0;
            if (ReadCurrentPositionLocked(&pos)) {
                present_position_raw_ = ClampDuty(pos);
                current_duty_ = present_position_raw_;
            }
            ReleaseReadPowerLocked(restore_power);
        }
        angle = DutyToAngle(current_duty_);
        xSemaphoreGive(mutex_);
    }
    return angle;
}

bool Servo_Kpower_I2C_V2::readId(uint8_t* id) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    bool restore_power = false;
    bool ok = false;
    if (AcquireReadPowerLocked(&restore_power)) {
        ok = ReadServoIdLocked(id);
        ReleaseReadPowerLocked(restore_power);
    }
    xSemaphoreGive(mutex_);
    return ok;
}

bool Servo_Kpower_I2C_V2::readStatus(uint8_t* status) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    bool restore_power = false;
    bool ok = false;
    if (AcquireReadPowerLocked(&restore_power)) {
        ok = ReadStatusLocked(status);
        ReleaseReadPowerLocked(restore_power);
    }
    xSemaphoreGive(mutex_);
    return ok;
}

bool Servo_Kpower_I2C_V2::readCurrentPosition(uint16_t* position_raw) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    bool restore_power = false;
    bool ok = false;
    if (AcquireReadPowerLocked(&restore_power)) {
        ok = ReadCurrentPositionLocked(position_raw);
        if (ok && position_raw != nullptr) {
            present_position_raw_ = ClampDuty(*position_raw);
            current_duty_ = present_position_raw_;
        }
        ReleaseReadPowerLocked(restore_power);
    }
    xSemaphoreGive(mutex_);
    return ok;
}

void Servo_Kpower_I2C_V2::ControlTask(void* arg) {
    auto* servo = static_cast<Servo_Kpower_I2C_V2*>(arg);
    TickType_t last_wake = xTaskGetTickCount();

    while (true) {
        uint32_t wait_ms = servo->interval_ms_;
        if (wait_ms < kIntervalMinMs) {
            wait_ms = kIntervalMinMs;
        }
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(wait_ms));

        if (xSemaphoreTake(servo->mutex_, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (servo->recovery_pending_ && servo->powered_on_) {
            (void)servo->RecoverFromFaultLocked();
        }
        if (servo->fault_latched_) {
            xSemaphoreGive(servo->mutex_);
            continue;
        }

        if (!servo->powered_on_ &&
            (servo->target_duty_ != servo->current_duty_ || servo->sweep_enabled_)) {
            servo->SetPowerLocked(true);
            (void)servo->WriteRegisterLocked(kRegSpeedMode, &kSpeedModeClosedLoop, 1);
            servo->force_torque_refresh_ = true;
            if (servo->WriteServoTorqueEnableLocked(true, true)) {
                servo->force_torque_refresh_ = false;
            }
        }

        if (servo->sweep_enabled_) {
            const uint16_t chase = servo->sweep_chase_goal_;
            uint16_t present = 0;
            const bool have_pos = servo->powered_on_ && servo->ReadCurrentPositionLocked(&present);
            if (have_pos) {
                servo->present_position_raw_ = servo->ClampDuty(present);
            }

            const uint32_t err = have_pos ? (chase >= present ? chase - present : present - chase) : 0xFFFF;
            const bool arrived = have_pos && err <= kSweepArriveRawEpsilon;
            if (!have_pos || !arrived) {
                ++servo->sweep_chase_miss_ticks_;
            }

            const uint32_t poll_ms = servo->interval_ms_ < kIntervalMinMs ? kIntervalMinMs : servo->interval_ms_;
            const uint32_t force_flip_max_ticks = std::max<uint32_t>(20, kSweepArriveForceFlipMs / poll_ms);
            const bool force_flip = servo->sweep_chase_miss_ticks_ >= force_flip_max_ticks;

            bool endpoint_changed = false;
            if (arrived || force_flip) {
                servo->sweep_forward_ = !servo->sweep_forward_;
                servo->sweep_chase_goal_ = servo->sweep_forward_ ? servo->sweep_end_duty_ : servo->sweep_start_duty_;
                servo->sweep_chase_miss_ticks_ = 0;
                endpoint_changed = true;
            }

            servo->target_duty_ = servo->sweep_chase_goal_;
            if (have_pos) {
                servo->current_duty_ = servo->present_position_raw_;
            }

            if (servo->powered_on_ &&
                (endpoint_changed || servo->last_cmd_goal_raw_ != servo->sweep_chase_goal_ ||
                 servo->last_cmd_speed_reg_ == kInvalidCachedSpeedReg)) {
                servo->CommitSweepEndpointLocked(
                    ShouldRefreshSweepPresent(have_pos, endpoint_changed));
            }

            if (have_pos) {
                SERVO_TRACE("sweep tick: chase_raw=%u present_raw=%u err_raw=%u speed_dps=%d%s%s",
                            static_cast<unsigned>(chase), static_cast<unsigned>(present),
                            static_cast<unsigned>(err), static_cast<int>(servo->step_),
                            endpoint_changed ? " flip" : "",
                            force_flip ? " (force)" : "");
            }
        } else if (servo->current_duty_ != servo->target_duty_) {
            uint16_t present = servo->present_position_raw_;
            if (servo->powered_on_ && servo->ReadCurrentPositionLocked(&present)) {
                servo->present_position_raw_ = servo->ClampDuty(present);
                servo->current_duty_ = servo->present_position_raw_;
            }

            const auto decision = BuildDirectMoveDecision(
                servo->current_duty_, servo->target_duty_, static_cast<int16_t>(servo->step_),
                kSweepArriveRawEpsilon);
            if (servo->powered_on_) {
                if (servo->WriteServoTorqueEnableLocked(true, servo->force_torque_refresh_)) {
                    servo->force_torque_refresh_ = false;
                }
                if (ShouldWriteDirectMoveCommand(
                        servo->current_duty_, servo->target_duty_, static_cast<int16_t>(servo->step_),
                        servo->last_cmd_goal_raw_, servo->last_cmd_speed_reg_,
                        kSweepArriveRawEpsilon)) {
                    (void)servo->WriteServoMoveSpeedLocked(decision.speed_reg);
                    (void)servo->WriteGoalPositionLocked(servo->target_duty_);
                    servo->last_cmd_goal_raw_ = servo->target_duty_;
                }
            }
            if (decision.arrived) {
                servo->current_duty_ = servo->target_duty_;
            }

            SERVO_TRACE("move tick: present_raw=%u(%u deg) target_raw=%u(%u deg)",
                        static_cast<unsigned>(servo->current_duty_),
                        static_cast<unsigned>(servo->DutyToAngle(servo->current_duty_)),
                        static_cast<unsigned>(servo->target_duty_),
                        static_cast<unsigned>(servo->DutyToAngle(servo->target_duty_)));
        }

        const uint16_t park_duty = servo->AngleToDuty(kWingParkAngleDeg);
        if (servo->auto_power_off_ && !servo->sweep_enabled_ &&
            servo->current_duty_ == park_duty && servo->target_duty_ == park_duty) {
            if (servo->auto_power_off_waiting_) {
                (void)servo->WriteServoMoveSpeedLocked(kMoveSpeedStopDps);
                (void)servo->WriteServoTorqueEnableLocked(false, true);
#if !CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
                servo->SetPowerLocked(false);
#endif
                servo->auto_power_off_ = false;
                servo->auto_power_off_waiting_ = false;
            } else {
                servo->auto_power_off_waiting_ = true;
            }
        }

        if (servo->irq_task_handle_ == nullptr &&
            servo->irq_asserted_.exchange(false, std::memory_order_acq_rel)) {
            servo->SampleInterruptStateLocked();
        }

        xSemaphoreGive(servo->mutex_);
    }
}

bool Servo_Kpower_I2C_V2::EnsureDeviceReady() {
    if (i2c_ready_ && i2c_dev_ != nullptr) {
        return true;
    }
    if (i2c_bus_ == nullptr) {
        ESP_LOGE(kTag, "i2c bus is null");
        return false;
    }

    i2c_device_config_t cfg = {};
    cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    cfg.device_address = kDeviceAddress;
    cfg.scl_speed_hz = 400 * 1000;
    cfg.scl_wait_us = 0;

    esp_err_t err = i2c_master_bus_add_device(i2c_bus_, &cfg, &i2c_dev_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2c add device failed: addr=0x%02X err=%s", kDeviceAddress, esp_err_to_name(err));
        i2c_dev_ = nullptr;
        return false;
    }

    i2c_ready_ = true;
    ESP_LOGD(kTag, "servo i2c device attached: addr=0x%02X speed=%u", kDeviceAddress, 400000U);
    return true;
}

void Servo_Kpower_I2C_V2::ReleaseI2cDeviceLocked() {
    i2c_ready_ = false;
    i2c_xfer_warn_count_ = 0;
    if (i2c_dev_ == nullptr) {
        return;
    }

    esp_err_t err = i2c_master_bus_rm_device(i2c_dev_);
    i2c_dev_ = nullptr;
    if (err != ESP_OK) {
        ESP_LOGW(kTag, "i2c rm device failed: %s", esp_err_to_name(err));
    }
}

bool Servo_Kpower_I2C_V2::AcquireReadPowerLocked(bool* restore_power) {
    if (restore_power == nullptr) {
        return false;
    }

    *restore_power = false;
    if (powered_on_) {
        return true;
    }

    SetPowerLocked(true);
    if (!powered_on_) {
        SERVO_LOGW("diagnostic read power-on failed");
        return false;
    }

    *restore_power = true;
    return true;
}

void Servo_Kpower_I2C_V2::ReleaseReadPowerLocked(bool restore_power) {
    if (!restore_power) {
        return;
    }

#if CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
    if (gpio_fabric_ != nullptr && vdd_line_ != EXTGPIO_LINE_INVALID) {
        if (!gpio_fabric_->WriteLine(vdd_line_, false)) {
            SERVO_LOGW("diagnostic read power-off restore failed");
            return;
        }
        powered_on_ = false;
        vdd_hw_asserted_ = false;
        torque_enabled_ = false;
        force_torque_refresh_ = false;
        InvalidateCommandCacheLocked();
        ReleaseI2cDeviceLocked();
        vTaskDelay(pdMS_TO_TICKS(kPowerOffDwellMs));
        return;
    }
#endif

    SetPowerLocked(false);
}

void Servo_Kpower_I2C_V2::InvalidateCommandCacheLocked() {
    last_cmd_goal_raw_ = 0xFFFF;
    last_cmd_speed_reg_ = kInvalidCachedSpeedReg;
}

bool Servo_Kpower_I2C_V2::WriteRegisterLocked(uint8_t reg_addr, const uint8_t* data, size_t len) {
    std::array<uint8_t, 8> tx = {};
    if (len + 1 > tx.size()) {
        ESP_LOGE(kTag, "write too long, reg=0x%02X len=%u", reg_addr, static_cast<unsigned>(len));
        return false;
    }

    tx[0] = reg_addr;
    if (len > 0 && data != nullptr) {
        std::memcpy(&tx[1], data, len);
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!EnsureDeviceReady()) {
            return false;
        }

        esp_err_t err = i2c_master_transmit(i2c_dev_, tx.data(), len + 1, kI2cTimeoutMs);
        if (err == ESP_OK) {
            i2c_xfer_warn_count_ = 0;
            invalid_state_streak_ = 0;
            recovery_pending_ = false;
            return true;
        }

        if (attempt == 0 && RecoverableXferError(err)) {
            ESP_LOGD(kTag, "write reg 0x%02X: recover i2c dev after %s", reg_addr, esp_err_to_name(err));
            ReleaseI2cDeviceLocked();
            vTaskDelay(pdMS_TO_TICKS(kI2cReattachDelayMs));
            continue;
        }

        LogXferErrorLocked(true, reg_addr, err);
        return false;
    }
    return false;
}

bool Servo_Kpower_I2C_V2::ReadRegisterLocked(uint8_t reg_addr, uint8_t* data, size_t len) {
    if (data == nullptr || len == 0) {
        return false;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!EnsureDeviceReady()) {
            return false;
        }

        esp_err_t err = i2c_master_transmit_receive(i2c_dev_, &reg_addr, 1, data, len, kI2cTimeoutMs);
        if (err == ESP_OK) {
            i2c_xfer_warn_count_ = 0;
            invalid_state_streak_ = 0;
            recovery_pending_ = false;
            return true;
        }

        if (attempt == 0 && RecoverableXferError(err)) {
            ESP_LOGD(kTag, "read reg 0x%02X: recover i2c dev after %s", reg_addr, esp_err_to_name(err));
            ReleaseI2cDeviceLocked();
            vTaskDelay(pdMS_TO_TICKS(kI2cReattachDelayMs));
            continue;
        }

        LogXferErrorLocked(false, reg_addr, err);
        return false;
    }
    return false;
}

bool Servo_Kpower_I2C_V2::WriteServoTorqueEnableLocked(bool on, bool force) {
    if (!powered_on_) {
        torque_enabled_ = false;
        return false;
    }
    if (!force && torque_enabled_ == on) {
        return true;
    }

    const uint8_t value = on ? 1 : 0;
    if (!WriteRegisterLocked(kRegTorqueEnable, &value, 1)) {
        return false;
    }

    torque_enabled_ = on;
    SERVO_TRACE("write torque enable: reg=0x%02X value=%u", kRegTorqueEnable, static_cast<unsigned>(value));
    return true;
}

void Servo_Kpower_I2C_V2::SetSwingSpeedDpsLocked(uint16_t speed_dps) {
    step_ = static_cast<uint16_t>(
        ClampSpeedDps(static_cast<int16_t>(speed_dps)));
}

void Servo_Kpower_I2C_V2::CommitSweepEndpointLocked(bool refresh_present) {
    if (!powered_on_) {
        return;
    }

    if (WriteServoTorqueEnableLocked(true, force_torque_refresh_)) {
        force_torque_refresh_ = false;
    }

    if (refresh_present) {
        uint16_t present = present_position_raw_;
        if (ReadCurrentPositionLocked(&present)) {
            present_position_raw_ = ClampDuty(present);
            current_duty_ = present_position_raw_;
        }
    }

    target_duty_ = sweep_chase_goal_;
    const auto decision = BuildDirectMoveDecision(
        current_duty_, target_duty_, static_cast<int16_t>(step_), kSweepArriveRawEpsilon);
    if (decision.should_write_goal) {
        (void)WriteServoMoveSpeedLocked(decision.speed_reg);
        (void)WriteGoalPositionLocked(target_duty_);
        last_cmd_goal_raw_ = target_duty_;
    }
}

bool Servo_Kpower_I2C_V2::WriteServoMoveSpeedLocked(int16_t speed_dps) {
    if (!powered_on_) {
        return false;
    }
    if (speed_dps == last_cmd_speed_reg_) {
        return true;
    }

    const uint8_t value[2] = {
        static_cast<uint8_t>(speed_dps & 0xFF),
        static_cast<uint8_t>((speed_dps >> 8) & 0xFF),
    };
    const bool ok = WriteRegisterLocked(kRegMovingSpeedLow, value, sizeof(value));
    if (ok) {
        last_cmd_speed_reg_ = speed_dps;
        SERVO_TRACE("write move speed: reg=0x%02X bytes=%02X %02X move_dps=%d configured_abs_dps=%u",
                    kRegMovingSpeedLow, value[0], value[1], static_cast<int>(speed_dps),
                    static_cast<unsigned>(step_));
    }
    return ok;
}

bool Servo_Kpower_I2C_V2::WriteGoalPositionLocked(uint16_t position_raw) {
    if (!powered_on_) {
        return false;
    }

    position_raw = ClampDuty(position_raw);
    const uint8_t value[2] = {
        static_cast<uint8_t>(position_raw & 0xFF),
        static_cast<uint8_t>((position_raw >> 8) & 0xFF),
    };
    if (!WriteRegisterLocked(kRegGoalPositionLow, value, sizeof(value))) {
        return false;
    }

    SERVO_TRACE("write goal pos: reg=0x%02X bytes=%02X %02X raw=%u mapped_deg=%u",
                kRegGoalPositionLow, value[0], value[1], static_cast<unsigned>(position_raw),
                static_cast<unsigned>(DutyToAngle(position_raw)));
    return true;
}

bool Servo_Kpower_I2C_V2::WarmupProbeServoIdLocked(uint8_t* id) {
    if (id == nullptr) {
        return false;
    }

    for (unsigned attempt = 0; attempt < kIdProbeRetries; ++attempt) {
        if (ReadServoIdLocked(id)) {
            return true;
        }
        if (attempt + 1 < kIdProbeRetries) {
            vTaskDelay(pdMS_TO_TICKS(kIdProbeBackoffMs));
        }
    }
    return false;
}

bool Servo_Kpower_I2C_V2::ReadServoIdLocked(uint8_t* id) {
    if (id == nullptr || !powered_on_) {
        return false;
    }
    return ReadRegisterLocked(kRegServoId, id, 1);
}

bool Servo_Kpower_I2C_V2::ReadStatusLocked(uint8_t* status) {
    if (status == nullptr || !powered_on_) {
        return false;
    }
    return ReadRegisterLocked(kRegStatus, status, 1);
}

bool Servo_Kpower_I2C_V2::ReadCurrentPositionLocked(uint16_t* position_raw) {
    if (position_raw == nullptr || !powered_on_) {
        return false;
    }

    uint8_t value[2] = {0, 0};
    if (!ReadRegisterLocked(kRegPresentPositionLow, value, sizeof(value))) {
        return false;
    }

    *position_raw = static_cast<uint16_t>(value[0]) |
                    static_cast<uint16_t>(value[1] << 8);
    return true;
}

void Servo_Kpower_I2C_V2::SetPowerLocked(bool on) {
#if CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
    if (!on && gpio_fabric_ != nullptr && vdd_line_ != EXTGPIO_LINE_INVALID) {
        torque_enabled_ = false;
        force_torque_refresh_ = false;
        InvalidateCommandCacheLocked();
        return;
    }
#endif

    if (gpio_fabric_ == nullptr || vdd_line_ == EXTGPIO_LINE_INVALID) {
        powered_on_ = on;
        if (!on) {
            torque_enabled_ = false;
            force_torque_refresh_ = false;
            InvalidateCommandCacheLocked();
            ReleaseI2cDeviceLocked();
        } else {
            InvalidateCommandCacheLocked();
        }
        return;
    }

    const bool was_asserted = vdd_hw_asserted_;
    if (gpio_fabric_->WriteLine(vdd_line_, on)) {
        powered_on_ = on;
        vdd_hw_asserted_ = on;
        if (on) {
            const uint32_t delay_ms = was_asserted ? kPowerSettleShortMs : kPowerSettleRampMs;
            InvalidateCommandCacheLocked();
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        } else {
            torque_enabled_ = false;
            force_torque_refresh_ = false;
            InvalidateCommandCacheLocked();
            ReleaseI2cDeviceLocked();
            vTaskDelay(pdMS_TO_TICKS(kPowerOffDwellMs));
        }
    } else {
        ESP_LOGW(kTag, "set VDD line failed, on=%d", on);
    }
}

uint16_t Servo_Kpower_I2C_V2::AngleToDuty(uint16_t angle) const {
    return AngleToRaw(angle);
}

uint16_t Servo_Kpower_I2C_V2::DutyToAngle(uint16_t duty) const {
    return RawToAngle(ClampDuty(duty));
}

uint16_t Servo_Kpower_I2C_V2::ClampDuty(uint16_t duty) const {
    return std::min<uint16_t>(duty, kRawFullScale);
}
