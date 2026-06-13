#pragma once

#include <stdint.h>
#include <atomic>
#include <stddef.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <driver/i2c_master.h>

#include "extgpio/gpio_fabric.h"
#include "servo/servo.h"

class Servo_Kpower_I2C : public Servo {
public:
    // The protocol uses servo ID as the 7-bit I2C address.
    static constexpr uint8_t kDeviceAddress = 0x01;

    Servo_Kpower_I2C(i2c_master_bus_handle_t i2c_bus,
                     ExtGpioFabric* gpio_fabric,
                     extgpio_line_id_t int_line,
                     extgpio_line_id_t vdd_line);
    ~Servo_Kpower_I2C();

    void enable();
    void disable();

    void setAngle(uint16_t angle);
    void setAngleLoop(uint16_t angle);
    void setSweep(uint16_t start_angle, uint16_t end_angle, uint16_t speed_dps, uint32_t interval_ms);
    void stopSweep();
    void stopPwm();
    uint16_t getCurrentDuty();
    void setDuty(uint16_t duty);
    void stopAndPark();

    void setStep(uint16_t speed_dps);
    void setInterval(uint32_t interval_ms);
    uint16_t getCurrentAngle();
    bool readId(uint8_t* id);
    bool readStatus(uint8_t* status);
    bool readCurrentPosition(uint16_t* position_raw);

private:
    static void ControlTask(void* arg);

    bool EnsureDeviceReady();
    void ReleaseI2cDeviceLocked();
    void LogXferErrorLocked(bool is_write, uint8_t reg_addr, esp_err_t err);

    bool WriteRegisterLocked(uint8_t reg_addr, const uint8_t* data, size_t len);
    bool ReadRegisterLocked(uint8_t reg_addr, uint8_t* data, size_t len);
    bool WriteServoTorqueEnableLocked(bool on);
    bool WriteServoMoveSpeedLocked(uint16_t speed_reg);
    bool WriteGoalPositionLocked(uint16_t position_raw);
    void SetSwingSpeedDpsLocked(uint16_t speed_dps);
    void CommitSweepEndpointLocked();
    bool ReadServoIdLocked(uint8_t* id);
    bool ReadStatusLocked(uint8_t* status);
    bool ReadCurrentPositionLocked(uint16_t* position_raw);
    void SetPowerLocked(bool on);
    bool WarmupProbeServoIdLocked(uint8_t* id);
    uint16_t AngleToDuty(uint16_t angle) const;
    uint16_t DutyToAngle(uint16_t duty) const;
    uint16_t ClampDuty(uint16_t duty) const;

    i2c_master_bus_handle_t i2c_bus_;
    i2c_master_dev_handle_t i2c_dev_ = nullptr;

    ExtGpioFabric* gpio_fabric_ = nullptr;
    extgpio_line_id_t int_line_ = EXTGPIO_LINE_INVALID;
    extgpio_line_id_t vdd_line_ = EXTGPIO_LINE_INVALID;

    std::atomic<bool> irq_asserted_ = false;
    bool i2c_ready_ = false;
    // Count consecutive transfer failures for log throttling.
    unsigned i2c_xfer_warn_count_ = 0;
    bool powered_on_ = false;
    bool torque_enabled_ = false;
    // Track the last successful servo VDD line level.
    bool vdd_hw_asserted_ = false;
    uint16_t present_position_raw_ = 0;

    uint16_t current_duty_ = 0;
    uint16_t target_duty_ = 0;
    uint16_t sweep_start_duty_ = 0;
    uint16_t sweep_end_duty_ = 0;
    uint16_t step_ = 1;
    // Reg 0x20~0x21 uses 0.1 RPM units; the device treats 0 as default 1000.
    uint16_t move_speed_reg_ = 0;
    uint16_t last_cmd_goal_raw_ = 0xFFFF;
    uint16_t last_cmd_speed_reg_ = 0xFFFF;
    uint32_t interval_ms_ = 20;
    bool sweep_enabled_ = false;
    bool sweep_forward_ = true;
    // Flip the endpoint only after the present position is close enough.
    uint16_t sweep_chase_goal_ = 0;
    uint16_t sweep_chase_miss_ticks_ = 0;
    bool auto_power_off_ = false;
    bool auto_power_off_waiting_ = false;
    bool task_stack_in_psram_ = false;

    TaskHandle_t task_handle_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;
};
