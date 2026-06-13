// Servo_SinoWealth.h
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <driver/ledc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "servo/servo.h"

class Servo_SinoWealth : public Servo
{
public:
    Servo_SinoWealth(uint16_t pwm_pin, uint16_t vdd_pin);
    ~Servo_SinoWealth();

    void enable();                                           // 开启供电，恢复PWM输出
    void disable();                                          // 停止往复，归位并断电（异步）

    void setAngle(uint16_t angle);                           // 角度0归位（占空比0），角度1~10映射到60%~80%
    void setAngleLoop(uint16_t angle);                       // 从当前角度到指定角度来回（0归位）
    void setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t duty_step, uint32_t interval_ms);
    void stopSweep();                                        // 仅停止往复，不移动位置
    void stopPwm();                                          // 立即停止PWM输出（不改变供电）
    void setStep(uint16_t duty_step);
    void setInterval(uint32_t interval_ms);
    uint16_t getCurrentAngle();
    uint16_t getCurrentDuty();
    void setDuty(uint16_t duty);
    void stopAndPark();                                      // 等同于 disable()

private:
    static void controlTask(void *arg);
    void updatePwm(uint16_t duty);
    uint16_t angleToDuty(uint16_t angle) const;
    uint16_t dutyToAngle(uint16_t duty) const;
    void setPower(bool on);                                  // 控制VDD引脚电平

    uint16_t pwm_pin_;
    uint16_t vdd_pin_;
    ledc_timer_t timer_num_;
    ledc_channel_t channel_num_;
    uint16_t current_duty_;
    uint16_t target_duty_;
    uint16_t duty_step_;
    uint32_t interval_ms_;
    bool sweep_enabled_;
    uint16_t sweep_start_duty_;
    uint16_t sweep_end_duty_;
    bool sweep_forward_;
    bool power_on_;                  // 当前供电状态
    bool auto_power_off_;            // 是否在归零后自动断电
    TaskHandle_t task_handle_;
    SemaphoreHandle_t mutex_;
};

#ifdef __cplusplus
}
#endif
