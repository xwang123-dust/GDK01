#ifndef __AW2016_LED_H__
#define __AW2016_LED_H__

#include "led/led.h"
#include <driver/i2c_master.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// 寄存器地址（从您提供的驱动中复制）
#define AW2016_REG_RESET    0x00
#define AW2016_REG_GCR1     0x01
#define AW2016_REG_STATUS   0x02
#define AW2016_REG_PATST    0x03
#define AW2016_REG_GCR2     0x04
#define AW2016_REG_LEDEN    0x30
#define AW2016_REG_LCFG1    0x31
#define AW2016_REG_LCFG2    0x32
#define AW2016_REG_LCFG3    0x33
#define AW2016_REG_PWM1     0x34
#define AW2016_REG_PWM2     0x35
#define AW2016_REG_PWM3     0x36
#define AW2016_REG_LED1T0   0x37
#define AW2016_REG_LED1T1   0x38
#define AW2016_REG_LED1T2   0x39
#define AW2016_REG_LED2T0   0x3A
#define AW2016_REG_LED2T1   0x3B
#define AW2016_REG_LED2T2   0x3C
#define AW2016_REG_LED3T0   0x3D
#define AW2016_REG_LED3T1   0x3E
#define AW2016_REG_LED3T2   0x3F

// 位定义（从您提供的驱动中复制）
#define AW2016_CHIPID              0x09
#define AW2016_CHIP_RESET_MASK     0x55
#define AW2016_CHIP_ENABLE_MASK    0x01
#define AW2016_CHIP_DISABLE_MASK   0x00
#define AW2016_CHARGE_DISABLE_MASK 0x02
#define AW2016_IMAX                2       // 最大电流设置（寄存器值）
#define AW2016_LED_CURRENT         3       // 默认电流

// LED模式
#define AW2016_LED_MANUAL_MODE     0x00    // 手动模式（常亮）
#define AW2016_LED_BREATH_MODE     0x10    // 呼吸模式
#define AW2016_LED_FADEIN_MASK     0x20    // 渐入
#define AW2016_LED_FADEOUT_MASK    0x40    // 渐出

// 固定设备地址（根据您的硬件修改，通常为 0x64）
#define AW2016_I2C_ADDR 0x64

// 通道枚举
typedef enum {
    AW2016_CHANNEL_R = 0,   // 红色（对应LED1）
    AW2016_CHANNEL_G = 1,   // 绿色（对应LED2）
    AW2016_CHANNEL_B = 2,   // 蓝色（对应LED3）
    AW2016_CHANNEL_ALL = 3
} aw2016_channel_t;

// 颜色枚举
typedef enum {
    AW2016_COLOR_RED,
    AW2016_COLOR_GREEN,
    AW2016_COLOR_BLUE,
    AW2016_COLOR_YELLOW,    // 红+绿
    AW2016_COLOR_CYAN,      // 绿+蓝
    AW2016_COLOR_MAGENTA,   // 红+蓝
    AW2016_COLOR_WHITE,     // 红+绿+蓝
    AW2016_COLOR_OFF
} aw2016_color_t;

// 呼吸/闪烁时间参数（原始寄存器值，每个字段占4位，0-15）
typedef struct {
    uint8_t rise : 4;   // 上升时间（0-15）
    uint8_t hold : 4;   // 亮保持时间
    uint8_t fall : 4;   // 下降时间
    uint8_t off  : 4;   // 灭保持时间
    uint8_t repeat;     // 重复次数：0=无限，1-15=次数
} aw2016_timing_t;

class AW2016Led : public Led
{
private:
    // i2c_master_bus_handle_t i2c_handle_;
    i2c_master_dev_handle_t i2c_handle_;
    uint8_t i2c_addr_;
    uint8_t current_pwm_[3];
    uint8_t current_mode_[3];

    // 写单个寄存器
    esp_err_t write_reg(uint8_t reg, uint8_t data);
    // 读单个寄存器
    esp_err_t read_reg(uint8_t reg, uint8_t *data);
    // 批量写寄存器
    esp_err_t write_regs(uint8_t start_reg, const uint8_t *data, size_t len);

    // 应用一个通道的配置
    esp_err_t apply_channel(uint8_t ch, uint8_t mode, uint8_t pwm, const aw2016_timing_t *timing);

public:
    /**
     * @param i2c_master_handle I2C总线句柄
     * @param addr 设备I2C地址（通常为0x64）
     */
    AW2016Led(i2c_master_bus_handle_t i2c_master_handle);
    ~AW2016Led();

    // 实现基类接口
    void OnStateChanged() override;

    // ---------- 基本控制 ----------
    /** 设置单个通道的模式、亮度和时间参数（呼吸/闪烁时需提供timing） */
    esp_err_t setChannel(aw2016_channel_t ch, uint8_t brightness, uint8_t mode, const aw2016_timing_t *timing = nullptr);

    /** 设置颜色（常亮模式） */
    esp_err_t setColor(aw2016_color_t color, uint8_t brightness = 128);

    /** 设置RGB三通道独立亮度（常亮模式） */
    esp_err_t setRGB(uint8_t r, uint8_t g, uint8_t b);

    /** 关闭所有通道 */
    esp_err_t off();

    // ---------- 高级控制：直接设置时间参数（原始寄存器值） ----------
    /** 设置呼吸模式的时间参数（每个字段0-15） */
    esp_err_t setBreathTiming(aw2016_channel_t ch, uint8_t rise, uint8_t hold, uint8_t fall, uint8_t off, uint8_t repeat);

    /** 设置闪烁模式的时间参数（通常只需要hold（亮时间）和off（灭时间），rise/fall设为0） */
    esp_err_t setFlashTiming(aw2016_channel_t ch, uint8_t hold, uint8_t off, uint8_t repeat);

    // 如果需要毫秒转换，请根据数据手册实现以下宏，并调用上面的函数
    // #define MS_TO_REG(ms)  (((ms) * 2) - 1)  // 示例，需根据实际步长调整
};

#endif