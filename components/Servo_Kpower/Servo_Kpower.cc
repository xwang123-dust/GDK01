// Servo_Kpower.cc
#include "Servo_Kpower.h"

#include <algorithm>
#include <esp_err.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include <driver/ledc.h>

#if __has_include("iot_servo.h")
#include "iot_servo.h"
#define SERVO_KPOWER_HAS_IOT_SERVO 1
#else
#define SERVO_KPOWER_HAS_IOT_SERVO 0
#endif

#define TAG "Servo_Kpower"

namespace {
constexpr ledc_mode_t kServoSpeedMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kServoTimer = LEDC_TIMER_0;
constexpr ledc_channel_t kServoChannel = LEDC_CHANNEL_0;
constexpr uint8_t kServoChannelIndex = 0;
constexpr uint32_t kServoFreqHz = 50;

constexpr uint16_t kPulseMinUs = 500;
constexpr uint16_t kPulseMaxUs = 2500;
constexpr uint16_t kServoApiMaxAngle = 180;

constexpr uint16_t kPulseStopUs = 900;
constexpr uint16_t kPulse10Us = 1200;
constexpr uint16_t kPulse20Us = 1500;
constexpr uint16_t kPulse35Us = 1800;
constexpr uint16_t kPulse45Us = 2100;

constexpr uint16_t kDefaultStepUs = 20;
constexpr uint32_t kDefaultIntervalMs = 20;
constexpr uint32_t kMinIntervalMs = 5;
}  // namespace

Servo_Kpower::Servo_Kpower(uint16_t pwm_pin, uint16_t vdd_pin)
    : pwm_pin_(pwm_pin),
      vdd_pin_(vdd_pin),
      current_pulse_us_(kPulseStopUs),
      target_pulse_us_(kPulseStopUs),
      pulse_step_us_(kDefaultStepUs),
      interval_ms_(kDefaultIntervalMs),
      sweep_enabled_(false),
      sweep_start_pulse_us_(kPulseStopUs),
      sweep_end_pulse_us_(kPulse10Us),
      sweep_forward_(true),
      power_on_(false),
      auto_power_off_(false),
      servo_ready_(false),
      servo_missing_warned_(false),
      task_handle_(nullptr),
      mutex_(nullptr) {
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << vdd_pin_);
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    gpio_set_level((gpio_num_t)vdd_pin_, 0);

    mutex_ = xSemaphoreCreateMutex();
    if (mutex_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return;
    }

#if SERVO_KPOWER_HAS_IOT_SERVO
    servo_config_t servo_cfg = {
        .max_angle = kServoApiMaxAngle,
        .min_width_us = kPulseMinUs,
        .max_width_us = kPulseMaxUs,
        .freq = kServoFreqHz,
        .timer_number = kServoTimer,
        .channels = {
            .servo_pin = { static_cast<gpio_num_t>(pwm_pin_) },
            .ch = { kServoChannel },
        },
        .channel_number = 1,
    };
    esp_err_t err = iot_servo_init(kServoSpeedMode, &servo_cfg);
    if (err == ESP_OK) {
        servo_ready_ = true;
        writePulseLocked(current_pulse_us_);
    } else {
        ESP_LOGE(TAG, "iot_servo_init failed: %s", esp_err_to_name(err));
    }
#else
    ESP_LOGW(TAG, "iot_servo.h not found, pulse output is disabled");
    (void)pwm_pin_;
#endif

    BaseType_t ret = xTaskCreate(controlTask, "servo_kp_ctrl", 2048, this, 5, &task_handle_);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create control task");
    }
}

Servo_Kpower::~Servo_Kpower() {
    if (task_handle_ != nullptr) {
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
    }

    if (mutex_ != nullptr && xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
#if SERVO_KPOWER_HAS_IOT_SERVO
        if (servo_ready_) {
            iot_servo_deinit(kServoSpeedMode);
            servo_ready_ = false;
        }
#endif
        xSemaphoreGive(mutex_);
    }

    gpio_set_level((gpio_num_t)vdd_pin_, 0);
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

bool Servo_Kpower::ensureServoReadyLocked() {
#if SERVO_KPOWER_HAS_IOT_SERVO
    if (servo_ready_) {
        return true;
    }

    servo_config_t servo_cfg = {
        .max_angle = kServoApiMaxAngle,
        .min_width_us = kPulseMinUs,
        .max_width_us = kPulseMaxUs,
        .freq = kServoFreqHz,
        .timer_number = kServoTimer,
        .channels = {
            .servo_pin = { static_cast<gpio_num_t>(pwm_pin_) },
            .ch = { kServoChannel },
        },
        .channel_number = 1,
    };
    esp_err_t err = iot_servo_init(kServoSpeedMode, &servo_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "iot_servo_init(reinit) failed: %s", esp_err_to_name(err));
        return false;
    }
    servo_ready_ = true;
    return true;
#else
    if (!servo_missing_warned_) {
        ESP_LOGW(TAG, "iot_servo component missing, skip pulse update");
        servo_missing_warned_ = true;
    }
    return false;
#endif
}

void Servo_Kpower::setPower(bool on) {
    gpio_set_level((gpio_num_t)vdd_pin_, on ? 1 : 0);
    power_on_ = on;
}

uint16_t Servo_Kpower::normalizePulseUs(uint16_t pulse_us) const {
    uint16_t value = std::max<uint16_t>(pulse_us, kPulseStopUs);
    value = std::min<uint16_t>(value, kPulse45Us);
    return value;
}

float Servo_Kpower::pulseUsToServoApiAngle(uint16_t pulse_us) const {
    uint16_t clamped = std::max<uint16_t>(pulse_us, kPulseMinUs);
    clamped = std::min<uint16_t>(clamped, kPulseMaxUs);
    const float ratio = static_cast<float>(clamped - kPulseMinUs) /
                        static_cast<float>(kPulseMaxUs - kPulseMinUs);
    return ratio * static_cast<float>(kServoApiMaxAngle);
}

void Servo_Kpower::writePulseLocked(uint16_t pulse_us) {
    if (!power_on_) {
        return;
    }
    if (!ensureServoReadyLocked()) {
        return;
    }

#if SERVO_KPOWER_HAS_IOT_SERVO
    const float servo_angle = pulseUsToServoApiAngle(pulse_us);
    esp_err_t err = iot_servo_write_angle(kServoSpeedMode, kServoChannelIndex, servo_angle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "iot_servo_write_angle failed: %s", esp_err_to_name(err));
    }
#endif
}

uint16_t Servo_Kpower::angleToPulseUs(uint16_t angle) const {
    if (angle == 0) {
        return kPulseStopUs;
    }
    if (angle <= 10) {
        return kPulse10Us;
    }
    if (angle <= 20) {
        return kPulse20Us;
    }
    if (angle < 35) {
        return kPulse35Us;
    }
    return kPulse45Us;
}

uint16_t Servo_Kpower::pulseUsToAngle(uint16_t pulse_us) const {
    if (pulse_us < (kPulseStopUs + kPulse10Us) / 2) {
        return 0;
    }
    if (pulse_us < (kPulse10Us + kPulse20Us) / 2) {
        return 10;
    }
    if (pulse_us < (kPulse20Us + kPulse35Us) / 2) {
        return 20;
    }
    if (pulse_us < (kPulse35Us + kPulse45Us) / 2) {
        return 35;
    }
    return 45;
}

void Servo_Kpower::enable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (!power_on_) {
            setPower(true);
        }
        writePulseLocked(current_pulse_us_);
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::disable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        sweep_enabled_ = false;
        target_pulse_us_ = kPulseStopUs;
        auto_power_off_ = true;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::stopAndPark() {
    disable();
}

void Servo_Kpower::setAngle(uint16_t angle) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        target_pulse_us_ = angleToPulseUs(angle);
        sweep_enabled_ = false;
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::setGearAngle(uint16_t angle) {
    setAngle(angle);
}

void Servo_Kpower::setAngleLoop(uint16_t angle) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        sweep_start_pulse_us_ = current_pulse_us_;
        sweep_end_pulse_us_ = angleToPulseUs(angle);
        if (sweep_start_pulse_us_ == sweep_end_pulse_us_) {
            sweep_enabled_ = false;
            target_pulse_us_ = sweep_end_pulse_us_;
        } else {
            sweep_forward_ = (sweep_start_pulse_us_ < sweep_end_pulse_us_);
            target_pulse_us_ = sweep_forward_ ? sweep_end_pulse_us_ : sweep_start_pulse_us_;
            sweep_enabled_ = true;
        }
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t pulse_step_us, uint32_t interval_ms) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        pulse_step_us_ = (pulse_step_us == 0) ? 1 : pulse_step_us;
        interval_ms_ = (interval_ms < kMinIntervalMs) ? kMinIntervalMs : interval_ms;
        sweep_start_pulse_us_ = angleToPulseUs(start_angle);
        sweep_end_pulse_us_ = angleToPulseUs(end_angle);

        if (sweep_start_pulse_us_ == sweep_end_pulse_us_) {
            sweep_enabled_ = false;
            target_pulse_us_ = sweep_end_pulse_us_;
        } else {
            sweep_forward_ = (current_pulse_us_ < sweep_end_pulse_us_);
            target_pulse_us_ = sweep_forward_ ? sweep_end_pulse_us_ : sweep_start_pulse_us_;
            sweep_enabled_ = true;
        }
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::startStopTo10Loop(uint32_t interval_ms) {
    setSweep(0, 10, pulse_step_us_, interval_ms);
}

void Servo_Kpower::start10To45Loop(uint32_t interval_ms) {
    setSweep(10, 45, pulse_step_us_, interval_ms);
}

void Servo_Kpower::stopSweep() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        sweep_enabled_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::stopPwm() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
#if SERVO_KPOWER_HAS_IOT_SERVO
        if (servo_ready_) {
            iot_servo_deinit(kServoSpeedMode);
            servo_ready_ = false;
        }
#endif
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::setStep(uint16_t pulse_step_us) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        pulse_step_us_ = (pulse_step_us == 0) ? 1 : pulse_step_us;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::setInterval(uint32_t interval_ms) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        interval_ms_ = (interval_ms < kMinIntervalMs) ? kMinIntervalMs : interval_ms;
        xSemaphoreGive(mutex_);
    }
}

uint16_t Servo_Kpower::getCurrentAngle() {
    uint16_t angle = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        angle = pulseUsToAngle(current_pulse_us_);
        xSemaphoreGive(mutex_);
    }
    return angle;
}

uint16_t Servo_Kpower::getCurrentPulseUs() {
    uint16_t pulse = kPulseStopUs;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        pulse = current_pulse_us_;
        xSemaphoreGive(mutex_);
    }
    return pulse;
}

uint16_t Servo_Kpower::getCurrentDuty() {
    return getCurrentPulseUs();
}

void Servo_Kpower::setDuty(uint16_t duty) {
    setPulseUs(duty);
}

void Servo_Kpower::setPulseUs(uint16_t pulse_us) {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        target_pulse_us_ = normalizePulseUs(pulse_us);
        sweep_enabled_ = false;
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_Kpower::controlTask(void *arg) {
    Servo_Kpower *servo = static_cast<Servo_Kpower *>(arg);
    TickType_t last_wake_time = xTaskGetTickCount();

    while (true) {
        uint32_t interval_ms = servo->interval_ms_;
        if (interval_ms < kMinIntervalMs) {
            interval_ms = kMinIntervalMs;
        }
        vTaskDelayUntil(&last_wake_time, pdMS_TO_TICKS(interval_ms));

        if (xSemaphoreTake(servo->mutex_, portMAX_DELAY) == pdTRUE) {
            if (servo->current_pulse_us_ != servo->target_pulse_us_) {
                int32_t step = (servo->target_pulse_us_ > servo->current_pulse_us_)
                    ? static_cast<int32_t>(servo->pulse_step_us_)
                    : -static_cast<int32_t>(servo->pulse_step_us_);
                int32_t next = static_cast<int32_t>(servo->current_pulse_us_) + step;
                if ((step > 0 && next >= servo->target_pulse_us_) ||
                    (step < 0 && next <= servo->target_pulse_us_)) {
                    next = servo->target_pulse_us_;
                }
                servo->current_pulse_us_ = servo->normalizePulseUs(static_cast<uint16_t>(next));
                servo->writePulseLocked(servo->current_pulse_us_);
            } else if (servo->sweep_enabled_) {
                if (servo->sweep_forward_) {
                    servo->target_pulse_us_ = servo->sweep_start_pulse_us_;
                } else {
                    servo->target_pulse_us_ = servo->sweep_end_pulse_us_;
                }
                servo->sweep_forward_ = !servo->sweep_forward_;
            }

            if (servo->auto_power_off_ &&
                servo->current_pulse_us_ == kPulseStopUs &&
                servo->target_pulse_us_ == kPulseStopUs) {
#if SERVO_KPOWER_HAS_IOT_SERVO
                if (servo->servo_ready_) {
                    iot_servo_deinit(kServoSpeedMode);
                    servo->servo_ready_ = false;
                }
#endif
                servo->setPower(false);
                servo->auto_power_off_ = false;
            }
            xSemaphoreGive(servo->mutex_);
        }
    }
}
