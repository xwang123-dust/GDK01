// Servo_SinoWealth.cc
#include <stdio.h>
#include "Servo_SinoWealth.h"
#include <esp_log.h>
#include <driver/gpio.h>
#include "esp_heap_caps.h"

#define TAG "Servo_SinoWealth"

// 舵机参数：频率333Hz，分辨率10位（0~1023）
#define SERVO_FREQ_HZ       333
#define SERVO_DUTY_RES      LEDC_TIMER_10_BIT
#define SERVO_DUTY_MIN      614   // 60% 占空比对应角度1
#define SERVO_DUTY_MAX      818   // 80% 占空比对应角度10
#define ANGLE_RANGE         9
#define DUTY_RANGE          (SERVO_DUTY_MAX - SERVO_DUTY_MIN)

// 选择与背光不冲突的定时器和通道
#define SERVO_TIMER         LEDC_TIMER_1
#define SERVO_CHANNEL       LEDC_CHANNEL_1
#define SERVO_SPEED_MODE    LEDC_LOW_SPEED_MODE

Servo_SinoWealth::Servo_SinoWealth(uint16_t pwm_pin, uint16_t vdd_pin)
    : pwm_pin_(pwm_pin), vdd_pin_(vdd_pin),
      timer_num_(SERVO_TIMER), channel_num_(SERVO_CHANNEL),
      current_duty_(0), target_duty_(0), duty_step_(10),
      interval_ms_(20), sweep_enabled_(false),
      sweep_start_duty_(0), sweep_end_duty_(0),
      sweep_forward_(true), power_on_(false), auto_power_off_(false),
      task_handle_(nullptr), mutex_(nullptr)
{
    // 配置 VDD 引脚为输出，初始为低（供电关闭）
    gpio_config_t io_conf = {};
    io_conf.pin_bit_mask = (1ULL << vdd_pin_);
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.intr_type = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    gpio_set_level((gpio_num_t)vdd_pin_, 0);  // 初始断电

    // 配置 LEDC 定时器（PWM 资源准备，但不输出）
    ledc_timer_config_t timer_conf = {
        .speed_mode = SERVO_SPEED_MODE,
        .duty_resolution = SERVO_DUTY_RES,
        .timer_num = timer_num_,
        .freq_hz = SERVO_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_conf));

    // 配置 LEDC 通道（初始占空比0，但未使能输出）
    ledc_channel_config_t channel_conf = {
        .gpio_num = pwm_pin_,
        .speed_mode = SERVO_SPEED_MODE,
        .channel = channel_num_,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = timer_num_,
        .duty = 0,
        .hpoint = 0,
        .flags = {
            .output_invert = false,
        }
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel_conf));

    // 创建互斥锁
    mutex_ = xSemaphoreCreateMutex();
    if (mutex_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return;
    }

    // 创建控制任务
    BaseType_t ret = xTaskCreate(controlTask, "servo_ctrl", 1024, this, 5, &task_handle_);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create control task");
        return;
    }

    ESP_LOGI(TAG, "Servo object created (power off)");
}

Servo_SinoWealth::~Servo_SinoWealth()
{
    if (task_handle_) {
        vTaskDelete(task_handle_);
        // 注意：静态任务栈和TCB需要手动释放，这里简化，实际应保存指针
    }
    ledc_stop(SERVO_SPEED_MODE, channel_num_, 0);
    gpio_set_level((gpio_num_t)vdd_pin_, 0);
    if (mutex_) vSemaphoreDelete(mutex_);
    ESP_LOGI(TAG, "Servo destroyed");
}

void Servo_SinoWealth::setPower(bool on) {
    gpio_set_level((gpio_num_t)vdd_pin_, on ? 1 : 0);
    if (on && !power_on_) {
        // 供电刚开启，确保 PWM 输出为当前占空比
        updatePwm(current_duty_);
    }
    power_on_ = on;
}

void Servo_SinoWealth::enable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (!power_on_) {
            setPower(true);
            // 恢复 PWM 输出（如果之前因为断电而停止，需重新启动 LEDC）
            ledc_set_duty(SERVO_SPEED_MODE, channel_num_, current_duty_);
            ledc_update_duty(SERVO_SPEED_MODE, channel_num_);
        }
        auto_power_off_ = false;   // 清除自动断电标志
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::disable() {
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        sweep_enabled_ = false;          // 停止往复
        target_duty_ = 0;                // 目标占空比设为0
        auto_power_off_ = true;          // 标记到达0后自动断电
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::stopAndPark() {
    disable();  // 复用 disable 逻辑
}

// 角度映射占空比：0→0，1→SERVO_DUTY_MIN，10→SERVO_DUTY_MAX
uint16_t Servo_SinoWealth::angleToDuty(uint16_t angle) const
{
    if (angle == 0) return 0;
    if (angle < 1) angle = 1;
    if (angle > 10) angle = 10;
    return SERVO_DUTY_MIN + (angle - 1) * DUTY_RANGE / ANGLE_RANGE;
}

// 占空比映射角度：0→0，≤ SERVO_DUTY_MIN→1，≥ SERVO_DUTY_MAX→10
uint16_t Servo_SinoWealth::dutyToAngle(uint16_t duty) const
{
    if (duty == 0) return 0;
    if (duty <= SERVO_DUTY_MIN) return 1;
    if (duty >= SERVO_DUTY_MAX) return 10;
    return 1 + (duty - SERVO_DUTY_MIN) * ANGLE_RANGE / DUTY_RANGE;
}

void Servo_SinoWealth::updatePwm(uint16_t duty)
{
    if (power_on_) {
        ledc_set_duty(SERVO_SPEED_MODE, channel_num_, duty);
        ledc_update_duty(SERVO_SPEED_MODE, channel_num_);
    }
}

void Servo_SinoWealth::setAngle(uint16_t angle)
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        target_duty_ = angleToDuty(angle);
        sweep_enabled_ = false;
        auto_power_off_ = false;   // 用户手动设置角度，取消自动断电
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::setAngleLoop(uint16_t angle)
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        uint16_t current_angle = dutyToAngle(current_duty_);
        uint16_t end = (angle > 10) ? 10 : angle;
        sweep_start_duty_ = angleToDuty(current_angle);
        sweep_end_duty_   = angleToDuty(end);
        sweep_forward_ = true;
        sweep_enabled_ = true;
        target_duty_ = sweep_forward_ ? sweep_end_duty_ : sweep_start_duty_;
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t duty_step, uint32_t interval_ms)
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (start_angle > 10) start_angle = 10;
        if (end_angle > 10) end_angle = 10;
        if (duty_step < 1) duty_step = 1;
        if (duty_step > 1023) duty_step = 1023;
        if (interval_ms < 5) interval_ms = 5;

        sweep_start_duty_ = angleToDuty(start_angle);
        sweep_end_duty_   = angleToDuty(end_angle);
        duty_step_   = duty_step;
        interval_ms_ = interval_ms;

        sweep_forward_ = (current_duty_ < sweep_end_duty_);
        sweep_enabled_ = true;
        target_duty_ = sweep_forward_ ? sweep_end_duty_ : sweep_start_duty_;
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::stopSweep()
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        sweep_enabled_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::setStep(uint16_t duty_step)
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (duty_step < 1) duty_step = 1;
        if (duty_step > 1023) duty_step = 1023;
        duty_step_ = duty_step;
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::setInterval(uint32_t interval_ms)
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (interval_ms < 5) interval_ms = 5;
        interval_ms_ = interval_ms;
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::setDuty(uint16_t duty)
{
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        if (duty > 1023) duty = 1023;
        target_duty_ = duty;
        sweep_enabled_ = false;
        auto_power_off_ = false;
        xSemaphoreGive(mutex_);
    }
}

void Servo_SinoWealth::stopPwm()
{
    ledc_stop(SERVO_SPEED_MODE, channel_num_, 0);
}

uint16_t Servo_SinoWealth::getCurrentAngle()
{
    uint16_t angle = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        angle = dutyToAngle(current_duty_);
        xSemaphoreGive(mutex_);
    }
    return angle;
}

uint16_t Servo_SinoWealth::getCurrentDuty()
{
    uint16_t duty = 0;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE) {
        duty = current_duty_;
        xSemaphoreGive(mutex_);
    }
    return duty;
}

void Servo_SinoWealth::controlTask(void *arg)
{
    Servo_SinoWealth *servo = static_cast<Servo_SinoWealth*>(arg);
    TickType_t last_wake_time = xTaskGetTickCount();

    while (1) {
        vTaskDelayUntil(&last_wake_time, pdMS_TO_TICKS(servo->interval_ms_));

        bool need_update = false;
        uint16_t new_duty = servo->current_duty_;

        if (xSemaphoreTake(servo->mutex_, portMAX_DELAY) == pdTRUE) {
            // 1. 向目标占空比移动
            if (servo->current_duty_ != servo->target_duty_) {
                int16_t delta = (servo->target_duty_ > servo->current_duty_) ? (int16_t)servo->duty_step_ : -(int16_t)servo->duty_step_;
                int16_t next = servo->current_duty_ + delta;
                if ((delta > 0 && next >= servo->target_duty_) ||
                    (delta < 0 && next <= servo->target_duty_)) {
                    next = servo->target_duty_;
                }
                new_duty = next;
                need_update = true;
            }

            // 2. 往复运动
            if (servo->sweep_enabled_ && !need_update) {
                bool at_start = (servo->current_duty_ == servo->sweep_start_duty_);
                bool at_end   = (servo->current_duty_ == servo->sweep_end_duty_);
                if (servo->sweep_forward_ && at_end) {
                    servo->sweep_forward_ = false;
                    servo->target_duty_ = servo->sweep_start_duty_;
                } else if (!servo->sweep_forward_ && at_start) {
                    servo->sweep_forward_ = true;
                    servo->target_duty_ = servo->sweep_end_duty_;
                }
                if (servo->current_duty_ != servo->target_duty_) {
                    int16_t delta = (servo->target_duty_ > servo->current_duty_) ? (int16_t)servo->duty_step_ : -(int16_t)servo->duty_step_;
                    int16_t next = servo->current_duty_ + delta;
                    if ((delta > 0 && next >= servo->target_duty_) ||
                        (delta < 0 && next <= servo->target_duty_)) {
                        next = servo->target_duty_;
                    }
                    new_duty = next;
                    need_update = true;
                }
            }

            // 3. 自动断电处理：当前占空比为0，且已标记自动断电
            if (servo->auto_power_off_ && servo->current_duty_ == 0 && servo->target_duty_ == 0) {
                if (servo->power_on_) {
                    servo->stopPwm();                 // 关闭PWM输出
                    servo->setPower(false);           // 关闭VDD供电
                }
                servo->auto_power_off_ = false;       // 清除标志
            }

            if (need_update) {
                servo->current_duty_ = new_duty;
            }
            xSemaphoreGive(servo->mutex_);
        }

        if (need_update) {
            servo->updatePwm(servo->current_duty_);
        }
    }
}
