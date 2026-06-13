#include "Servo_Kpower_I2C.h"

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

namespace {
constexpr const char* kTag = "Servo_Kpower_I2C";

#define SERVO_LOGI(...) ESP_LOGI(kTag, __VA_ARGS__)

#if CONFIG_SERVO_KPOWER_VERBOSE_LOG
#define SERVO_TRACE(...) ESP_LOGD(kTag, __VA_ARGS__)
#else
#define SERVO_TRACE(...) do { } while (0)
#endif

// The servo protocol maps 0~50 degrees to 0~1023.
// Physical 15 degrees is the wing park and idle position.
constexpr uint16_t kServoPhysicalAngleDeg = 50;
constexpr uint16_t kWingParkAngleDeg = 15;
constexpr uint16_t kWingTravelAngleDeg = kServoPhysicalAngleDeg;
constexpr uint16_t kDutyFullScale = 1023;

constexpr uint16_t kDefaultSpeedDps = 90;
constexpr uint16_t kParkSpeedDps = 120;
constexpr uint32_t kDefaultIntervalMs = 350;
constexpr uint32_t kIntervalMinMs = 50;
// Flip the sweep endpoint only when |present - goal| is within this raw range.
constexpr uint16_t kSweepArriveRawEpsilon = 28;
// Force a sweep flip after this timeout if the servo never reports arrival.
constexpr uint32_t kSweepArriveForceFlipMs = 8000;

// I2C protocol register map. Multi-byte registers are little-endian.
constexpr uint8_t kRegServoId = 0x03;
constexpr uint8_t kRegSpeedMode = 0x11;
constexpr uint8_t kRegTorqueEnable = 0x18;
constexpr uint8_t kRegGoalPositionLow = 0x1E;
constexpr uint8_t kRegMovingSpeedLow = 0x20;
constexpr uint8_t kRegPresentPositionLow = 0x24;
constexpr uint8_t kRegStatus = 0x2C;

constexpr int16_t kSpeedLimitDps = 300;

// Reg 0x20~0x21 movement speed uses 0.1 RPM; writing 0 lets the device use default 1000.
constexpr uint16_t kMoveSpeedRegDefault = 0;
constexpr uint16_t kMoveSpeedRegMax = 2000;

constexpr int kI2cTimeoutMs = 200;
// Delay briefly after rm_device before adding a new device on the shared bus.
constexpr uint32_t kI2cReattachDelayMs = 15;
// Power timing tuned in firmware: cold = first assert from off, warm = line already on.
constexpr uint32_t kVddSettleColdMs = 200;
constexpr uint32_t kVddSettleWarmMs = 160;
constexpr uint32_t kPostIdProbeSettleMs = 120;
constexpr uint32_t kPowerSettleRampMs = kVddSettleColdMs;
constexpr uint32_t kPowerSettleShortMs = kVddSettleWarmMs;
constexpr unsigned kIdProbeRetries = 10;
constexpr uint32_t kIdProbeBackoffMs = 40;
// Let rails and stray bus state decay before re-attaching a fresh device handle.
constexpr uint32_t kPowerOffDwellMs = 80;
constexpr uint32_t kI2cStaleHandleRecoveryMs = 50;
constexpr unsigned kI2cXferWarnBurst = 8;
constexpr uint8_t kSpeedModeClosedLoop = 1;

bool RecoverableXferError(esp_err_t err) {
    return err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_STATE;
}

// Map swing-layer speed tiers to the servo move-speed register.
uint16_t SwingSpeedDpsToMoveReg(uint16_t speed_dps) {
    if (speed_dps == 0) {
        return kMoveSpeedRegDefault;
    }
    if (speed_dps <= 70) {
        return 1050;
    }
    if (speed_dps <= 100) {
        return 1150;
    }
    if (speed_dps <= 170) {
        return 1450;
    }
    return kMoveSpeedRegMax;
}
}  // namespace

Servo_Kpower_I2C::Servo_Kpower_I2C(i2c_master_bus_handle_t i2c_bus,
                                   ExtGpioFabric* gpio_fabric,
                                   extgpio_line_id_t int_line,
                                   extgpio_line_id_t vdd_line)
    : i2c_bus_(i2c_bus),
      gpio_fabric_(gpio_fabric),
      int_line_(int_line),
      vdd_line_(vdd_line),
      step_(kDefaultSpeedDps),
      move_speed_reg_(SwingSpeedDpsToMoveReg(kDefaultSpeedDps)),
      interval_ms_(kDefaultIntervalMs) {
    current_duty_ = AngleToDuty(kWingParkAngleDeg);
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
                                                irq_asserted_.store(logical_active, std::memory_order_release);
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
}

Servo_Kpower_I2C::~Servo_Kpower_I2C() {
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (task_handle_ != nullptr) {
            if (task_stack_in_psram_) {
                vTaskDeleteWithCaps(task_handle_);
            } else {
                vTaskDelete(task_handle_);
            }
            task_handle_ = nullptr;
        }
        (void)WriteServoMoveSpeedLocked(kMoveSpeedRegDefault);
        (void)WriteServoTorqueEnableLocked(false);
#if !CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
        SetPowerLocked(false);
#endif
        xSemaphoreGive(mutex_);
    } else if (task_handle_ != nullptr) {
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

void Servo_Kpower_I2C::enable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    SetPowerLocked(true);
    i2c_xfer_warn_count_ = 0;
    SERVO_LOGI("enable: addr=0x%02X speed_dps=%u move_reg=%u current_raw=%u(%u deg) target_raw=%u(%u deg)",
               kDeviceAddress, static_cast<unsigned>(step_), static_cast<unsigned>(move_speed_reg_),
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
    }

    (void)WriteRegisterLocked(kRegSpeedMode, &kSpeedModeClosedLoop, 1);
    (void)WriteServoTorqueEnableLocked(true);
    (void)WriteServoMoveSpeedLocked(move_speed_reg_);
    last_cmd_speed_reg_ = move_speed_reg_;
    (void)WriteGoalPositionLocked(current_duty_);
    last_cmd_goal_raw_ = current_duty_;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::disable() {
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

void Servo_Kpower_I2C::setAngle(uint16_t angle) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    target_duty_ = AngleToDuty(angle);
    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    if (powered_on_) {
        (void)WriteServoTorqueEnableLocked(true);
        (void)WriteServoMoveSpeedLocked(move_speed_reg_);
        last_cmd_speed_reg_ = move_speed_reg_;
        (void)WriteGoalPositionLocked(target_duty_);
        last_cmd_goal_raw_ = target_duty_;
        current_duty_ = target_duty_;
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::setAngleLoop(uint16_t angle) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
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
        CommitSweepEndpointLocked();
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t speed_dps, uint32_t interval_ms) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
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
    SERVO_LOGI("setSweep: start=%u deg(raw=%u) end=%u deg(raw=%u) speed_dps=%u move_reg=%u interval=%u ms",
               static_cast<unsigned>(start_angle), static_cast<unsigned>(sweep_start_duty_),
               static_cast<unsigned>(end_angle), static_cast<unsigned>(sweep_end_duty_),
               static_cast<unsigned>(step_), static_cast<unsigned>(move_speed_reg_),
               static_cast<unsigned>(interval_ms_));

    if (powered_on_ && sweep_enabled_) {
        last_cmd_goal_raw_ = 0xFFFF;
        last_cmd_speed_reg_ = 0xFFFF;
        CommitSweepEndpointLocked();
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::stopSweep() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_waiting_ = false;

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::stopPwm() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;
    target_duty_ = 0;
    current_duty_ = 0;

    if (powered_on_) {
        (void)WriteServoMoveSpeedLocked(kMoveSpeedRegDefault);
        (void)WriteServoTorqueEnableLocked(false);
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::setDuty(uint16_t duty) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    target_duty_ = ClampDuty(duty);
    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    xSemaphoreGive(mutex_);
}

uint16_t Servo_Kpower_I2C::getCurrentDuty() {
    uint16_t duty = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        duty = current_duty_;
        xSemaphoreGive(mutex_);
    }
    return duty;
}

void Servo_Kpower_I2C::stopAndPark() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    sweep_enabled_ = false;
    sweep_chase_miss_ticks_ = 0;
    SetSwingSpeedDpsLocked(kParkSpeedDps);
    target_duty_ = AngleToDuty(kWingParkAngleDeg);
    auto_power_off_ = false;
    auto_power_off_waiting_ = false;

    if (powered_on_) {
        (void)WriteServoTorqueEnableLocked(true);
        (void)WriteServoMoveSpeedLocked(move_speed_reg_);
        last_cmd_speed_reg_ = move_speed_reg_;
        (void)WriteGoalPositionLocked(target_duty_);
        last_cmd_goal_raw_ = target_duty_;
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::setStep(uint16_t speed_dps) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    SetSwingSpeedDpsLocked(speed_dps);
    if (powered_on_) {
        (void)WriteServoMoveSpeedLocked(move_speed_reg_);
        last_cmd_speed_reg_ = move_speed_reg_;
    }

    xSemaphoreGive(mutex_);
}

void Servo_Kpower_I2C::setInterval(uint32_t interval_ms) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return;
    }

    interval_ms_ = (interval_ms < kIntervalMinMs) ? kIntervalMinMs : interval_ms;

    xSemaphoreGive(mutex_);
}

uint16_t Servo_Kpower_I2C::getCurrentAngle() {
    uint16_t angle = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        uint16_t pos = 0;
        if (ReadCurrentPositionLocked(&pos)) {
            present_position_raw_ = ClampDuty(pos);
            current_duty_ = present_position_raw_;
        }
        angle = DutyToAngle(current_duty_);
        xSemaphoreGive(mutex_);
    }
    return angle;
}

bool Servo_Kpower_I2C::readId(uint8_t* id) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    SetPowerLocked(true);
    const bool ok = ReadServoIdLocked(id);
    xSemaphoreGive(mutex_);
    return ok;
}

bool Servo_Kpower_I2C::readStatus(uint8_t* status) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    SetPowerLocked(true);
    const bool ok = ReadStatusLocked(status);
    xSemaphoreGive(mutex_);
    return ok;
}

bool Servo_Kpower_I2C::readCurrentPosition(uint16_t* position_raw) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    SetPowerLocked(true);
    const bool ok = ReadCurrentPositionLocked(position_raw);
    if (ok && position_raw != nullptr) {
        present_position_raw_ = ClampDuty(*position_raw);
    }
    xSemaphoreGive(mutex_);
    return ok;
}

void Servo_Kpower_I2C::ControlTask(void* arg) {
    auto* servo = static_cast<Servo_Kpower_I2C*>(arg);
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

        if (!servo->powered_on_ &&
            (servo->target_duty_ != servo->current_duty_ || servo->sweep_enabled_)) {
            servo->SetPowerLocked(true);
            (void)servo->WriteRegisterLocked(kRegSpeedMode, &kSpeedModeClosedLoop, 1);
            (void)servo->WriteServoTorqueEnableLocked(true);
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

            const uint16_t next = servo->sweep_chase_goal_;
            if (endpoint_changed && servo->powered_on_) {
                servo->CommitSweepEndpointLocked();
            } else {
                servo->current_duty_ = next;
                servo->target_duty_ = next;
            }

            if (have_pos) {
                SERVO_TRACE("sweep tick: chase_raw=%u present_raw=%u err_raw=%u move_reg=%u%s%s",
                            static_cast<unsigned>(chase), static_cast<unsigned>(present),
                            static_cast<unsigned>(err), static_cast<unsigned>(servo->move_speed_reg_),
                            endpoint_changed ? " flip" : "",
                            force_flip ? " (force)" : "");
            }
        } else if (servo->current_duty_ != servo->target_duty_) {
            const uint16_t next = servo->ClampDuty(servo->target_duty_);
            if (servo->powered_on_) {
                (void)servo->WriteServoTorqueEnableLocked(true);
                (void)servo->WriteServoMoveSpeedLocked(servo->move_speed_reg_);
                (void)servo->WriteGoalPositionLocked(next);
                servo->last_cmd_goal_raw_ = next;
            }
            servo->current_duty_ = next;

            SERVO_TRACE("move tick: goal_raw=%u(%u deg) target_raw=%u(%u deg)",
                        static_cast<unsigned>(next), static_cast<unsigned>(servo->DutyToAngle(next)),
                        static_cast<unsigned>(servo->target_duty_),
                        static_cast<unsigned>(servo->DutyToAngle(servo->target_duty_)));
        }

        const uint16_t park_duty = servo->AngleToDuty(kWingParkAngleDeg);
        if (servo->auto_power_off_ && !servo->sweep_enabled_ &&
            servo->current_duty_ == park_duty && servo->target_duty_ == park_duty) {
            if (servo->auto_power_off_waiting_) {
                (void)servo->WriteServoMoveSpeedLocked(kMoveSpeedRegDefault);
                (void)servo->WriteServoTorqueEnableLocked(false);
#if !CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
                servo->SetPowerLocked(false);
#endif
                servo->auto_power_off_ = false;
                servo->auto_power_off_waiting_ = false;
            } else {
                servo->auto_power_off_waiting_ = true;
            }
        }

        if (servo->irq_asserted_.exchange(false, std::memory_order_acq_rel)) {
            uint16_t pos = 0;
            if (servo->ReadCurrentPositionLocked(&pos)) {
                servo->present_position_raw_ = pos;
            }
        }

        xSemaphoreGive(servo->mutex_);
    }
}

bool Servo_Kpower_I2C::EnsureDeviceReady() {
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

void Servo_Kpower_I2C::ReleaseI2cDeviceLocked() {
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

void Servo_Kpower_I2C::LogXferErrorLocked(bool is_write, uint8_t reg_addr, esp_err_t err) {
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

bool Servo_Kpower_I2C::WriteRegisterLocked(uint8_t reg_addr, const uint8_t* data, size_t len) {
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

bool Servo_Kpower_I2C::ReadRegisterLocked(uint8_t reg_addr, uint8_t* data, size_t len) {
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

bool Servo_Kpower_I2C::WriteServoTorqueEnableLocked(bool on) {
    if (!powered_on_) {
        torque_enabled_ = false;
        return false;
    }
    if (torque_enabled_ == on) {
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

void Servo_Kpower_I2C::SetSwingSpeedDpsLocked(uint16_t speed_dps) {
    if (speed_dps < 1) {
        step_ = 1;
    } else if (speed_dps > static_cast<uint16_t>(kSpeedLimitDps)) {
        step_ = static_cast<uint16_t>(kSpeedLimitDps);
    } else {
        step_ = speed_dps;
    }
    move_speed_reg_ = SwingSpeedDpsToMoveReg(step_);
}

void Servo_Kpower_I2C::CommitSweepEndpointLocked() {
    if (!powered_on_) {
        return;
    }

    (void)WriteServoTorqueEnableLocked(true);
    (void)WriteServoMoveSpeedLocked(move_speed_reg_);
    const uint16_t goal = sweep_chase_goal_;
    if (goal != last_cmd_goal_raw_) {
        (void)WriteGoalPositionLocked(goal);
        last_cmd_goal_raw_ = goal;
    }
    current_duty_ = goal;
    target_duty_ = goal;
}

bool Servo_Kpower_I2C::WriteServoMoveSpeedLocked(uint16_t speed_reg) {
    if (!powered_on_) {
        return false;
    }
    if (speed_reg == last_cmd_speed_reg_) {
        return true;
    }

    const uint8_t value[2] = {
        static_cast<uint8_t>(speed_reg & 0xFF),
        static_cast<uint8_t>((speed_reg >> 8) & 0xFF),
    };
    const bool ok = WriteRegisterLocked(kRegMovingSpeedLow, value, sizeof(value));
    if (ok) {
        last_cmd_speed_reg_ = speed_reg;
        SERVO_TRACE("write move speed: reg=0x%02X bytes=%02X %02X reg=%u (0=default1000) swing_dps=%u",
                    kRegMovingSpeedLow, value[0], value[1], static_cast<unsigned>(speed_reg),
                    static_cast<unsigned>(step_));
    }
    return ok;
}

bool Servo_Kpower_I2C::WriteGoalPositionLocked(uint16_t position_raw) {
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

    SERVO_TRACE("write goal pos: reg=0x%02X bytes=%02X %02X raw=%u mapped_deg=%u (scale 0~%u deg -> 0~%u)",
                kRegGoalPositionLow, value[0], value[1], static_cast<unsigned>(position_raw),
                static_cast<unsigned>(DutyToAngle(position_raw)),
                static_cast<unsigned>(kServoPhysicalAngleDeg), static_cast<unsigned>(kDutyFullScale));
    return true;
}

bool Servo_Kpower_I2C::WarmupProbeServoIdLocked(uint8_t* id) {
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

bool Servo_Kpower_I2C::ReadServoIdLocked(uint8_t* id) {
    if (id == nullptr) {
        return false;
    }
    return ReadRegisterLocked(kRegServoId, id, 1);
}

bool Servo_Kpower_I2C::ReadStatusLocked(uint8_t* status) {
    if (status == nullptr) {
        return false;
    }
    return ReadRegisterLocked(kRegStatus, status, 1);
}

bool Servo_Kpower_I2C::ReadCurrentPositionLocked(uint16_t* position_raw) {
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

void Servo_Kpower_I2C::SetPowerLocked(bool on) {
#if CONFIG_SERVO_KPOWER_KEEP_VDD_ON_BOOT
    if (!on && gpio_fabric_ != nullptr && vdd_line_ != EXTGPIO_LINE_INVALID) {
        torque_enabled_ = false;
        return;
    }
#endif

    if (gpio_fabric_ == nullptr || vdd_line_ == EXTGPIO_LINE_INVALID) {
        powered_on_ = on;
        if (!on) {
            torque_enabled_ = false;
            ReleaseI2cDeviceLocked();
        }
        return;
    }

    const bool was_asserted = vdd_hw_asserted_;
    if (gpio_fabric_->WriteLine(vdd_line_, on)) {
        powered_on_ = on;
        vdd_hw_asserted_ = on;
        if (on) {
            const uint32_t delay_ms = was_asserted ? kPowerSettleShortMs : kPowerSettleRampMs;
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        } else {
            torque_enabled_ = false;
            ReleaseI2cDeviceLocked();
            vTaskDelay(pdMS_TO_TICKS(kPowerOffDwellMs));
        }
    } else {
        ESP_LOGW(kTag, "set VDD line failed, on=%d", on);
    }
}

uint16_t Servo_Kpower_I2C::AngleToDuty(uint16_t angle) const {
    if (angle > kWingTravelAngleDeg) {
        angle = kWingTravelAngleDeg;
    }
    return static_cast<uint16_t>(
        static_cast<uint32_t>(angle) * kDutyFullScale / kServoPhysicalAngleDeg);
}

uint16_t Servo_Kpower_I2C::DutyToAngle(uint16_t duty) const {
    duty = ClampDuty(duty);
    uint16_t angle = static_cast<uint16_t>(
        static_cast<uint32_t>(duty) * kServoPhysicalAngleDeg / kDutyFullScale);
    if (angle > kWingTravelAngleDeg) {
        angle = kWingTravelAngleDeg;
    }
    return angle;
}

uint16_t Servo_Kpower_I2C::ClampDuty(uint16_t duty) const {
    return std::min<uint16_t>(duty, kDutyFullScale);
}
