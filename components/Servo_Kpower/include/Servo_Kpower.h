// Servo_Kpower.h
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "servo/servo.h"

class Servo_Kpower : public Servo {
public:
    Servo_Kpower(uint16_t pwm_pin, uint16_t vdd_pin);
    ~Servo_Kpower();

    void enable();                                           // 开启供电并恢复控制输出
    void disable();                                          // 停止往复，回到停止档并断电（异步）

    void setAngle(uint16_t angle);                           // 运行到指定档位角（按脉宽表映射）
    void setGearAngle(uint16_t angle);                       // setAngle 别名，语义更明确
    void setAngleLoop(uint16_t angle);                       // 从当前档位到目标档位往复
    void setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t pulse_step_us, uint32_t interval_ms);
    void startStopTo10Loop(uint32_t interval_ms = 250);      // 0~10 度往复
    void start10To45Loop(uint32_t interval_ms = 250);        // 10~45 度往复
    void stopSweep();                                        // 仅停止往复，不改当前位置
    void stopPwm();                                          // 停止脉宽输出（不改供电）
    void setStep(uint16_t pulse_step_us);
    void setInterval(uint32_t interval_ms);
    uint16_t getCurrentAngle();
    uint16_t getCurrentDuty();                              // 兼容接口，单位改为脉宽us
    uint16_t getCurrentPulseUs();
    void setDuty(uint16_t duty);                            // 兼容接口，等同 setPulseUs
    void setPulseUs(uint16_t pulse_us);
    void stopAndPark();                                      // 等同于 disable()

private:
    static void controlTask(void *arg);

    void setPower(bool on);
    bool ensureServoReadyLocked();
    void writePulseLocked(uint16_t pulse_us);
    uint16_t angleToPulseUs(uint16_t angle) const;
    uint16_t pulseUsToAngle(uint16_t pulse_us) const;
    float pulseUsToServoApiAngle(uint16_t pulse_us) const;
    uint16_t normalizePulseUs(uint16_t pulse_us) const;

    uint16_t pwm_pin_;
    uint16_t vdd_pin_;
    uint16_t current_pulse_us_;
    uint16_t target_pulse_us_;
    uint16_t pulse_step_us_;
    uint32_t interval_ms_;
    bool sweep_enabled_;
    uint16_t sweep_start_pulse_us_;
    uint16_t sweep_end_pulse_us_;
    bool sweep_forward_;
    bool power_on_;
    bool auto_power_off_;
    bool servo_ready_;
    bool servo_missing_warned_;
    TaskHandle_t task_handle_;
    SemaphoreHandle_t mutex_;
};

#ifdef __cplusplus
}
#endif
