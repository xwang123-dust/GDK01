#ifndef __AW95XX_GPIO_H__
#define __AW95XX_GPIO_H__

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <functional>
#include <atomic>
#include "extgpio/ext_gpio.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "audio_codec_gpio_if.h"

// 默认I2C地址（7位地址）
#define AW95XX_I2C_ADDR_DEFAULT (0x24)

// 寄存器地址定义
#define AW95XX_REG_INPUT_PORT_0     0x00
#define AW95XX_REG_INPUT_PORT_1     0x01
#define AW95XX_REG_OUTPUT_PORT_0    0x02
#define AW95XX_REG_OUTPUT_PORT_1    0x03
#define AW95XX_REG_POL_INV_PORT_0   0x04
#define AW95XX_REG_POL_INV_PORT_1   0x05
#define AW95XX_REG_CONFIG_PORT_0    0x06
#define AW95XX_REG_CONFIG_PORT_1    0x07

// I2C 通信参数
#define AW95XX_I2C_RETRIES     3
#define AW95XX_I2C_TIMEOUT_MS  100

// 端口定义
typedef enum {
    AW95XX_PORT_0 = 0,
    AW95XX_PORT_1,
} aw95xx_port_t;

// 引脚定义
typedef enum {
    AW95XX_PIN_0 = 0,
    AW95XX_PIN_1,
    AW95XX_PIN_2,
    AW95XX_PIN_3,
    AW95XX_PIN_4,
    AW95XX_PIN_5,
    AW95XX_PIN_6,
    AW95XX_PIN_7,
} aw95xx_pin_t;

// 统一引脚编号（0~15）
typedef enum {
    AW9535_PIN_P0_0 = 0,
    AW9535_PIN_P0_1,
    AW9535_PIN_P0_2,
    AW9535_PIN_P0_3,
    AW9535_PIN_P0_4,
    AW9535_PIN_P0_5,
    AW9535_PIN_P0_6,
    AW9535_PIN_P0_7,
    AW9535_PIN_P1_0,
    AW9535_PIN_P1_1,
    AW9535_PIN_P1_2,
    AW9535_PIN_P1_3,
    AW9535_PIN_P1_4,
    AW9535_PIN_P1_5,
    AW9535_PIN_P1_6,
    AW9535_PIN_P1_7,
    AW95XX_PIN_COUNT,   // 总引脚数
} aw9535_gpio_t;

// 方向定义
typedef enum {
    AW95XX_DIR_OUTPUT = 0,
    AW95XX_DIR_INPUT  = 1,
} aw95xx_dir_t;

// 引脚状态
typedef enum {
    AW95XX_PIN_LOW  = 0,
    AW95XX_PIN_HIGH = 1,
} aw95xx_pin_state_t;

// 极性反转状态
typedef enum {
    AW95XX_POL_INV_DISABLE = 0,
    AW95XX_POL_INV_ENABLE  = 1,
} aw95xx_pol_inv_t;

// 引脚初始化配置：-1 表示不初始化
typedef struct {
    int8_t dir;    // -1: skip, 0: output, 1: input
    int8_t level;  // -1: skip, 0: low, 1: high
    int8_t inv;    // -1: skip, 0: normal, 1: inversion
} aw95xx_pin_init_t;

typedef struct {
    aw95xx_pin_init_t pins[AW95XX_PIN_COUNT];
} aw95xx_init_config_t;

// 中断回调函数类型：参数为引脚状态 (true=高, false=低)
using Aw95xxInterruptCallback = std::function<void(bool)>;

class Aw95xxGpioExpander : public GpioExt {
public:
    /**
     * @brief 构造函数（由单例管理，不建议外部直接调用）
     */
    Aw95xxGpioExpander(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin = GPIO_NUM_NC);
    ~Aw95xxGpioExpander();

    /**
     * @brief 检查设备是否存在
     */
    bool probe();

    // -------------------- 原有基于 port/pin 的接口 --------------------
    bool setDirection(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_dir_t dir);
    bool getDirection(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_dir_t *dir);
    bool writePin(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pin_state_t state);
    bool readOutputPin(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pin_state_t *state);
    bool readInputPin(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pin_state_t *state);
    bool setPolarityInversion(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pol_inv_t inv);
    bool getPolarityInversion(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pol_inv_t *inv);
    bool writePort(aw95xx_port_t port, uint8_t data);
    bool readPort(aw95xx_port_t port, uint8_t *data);
    bool setInterruptHandler(aw95xx_port_t port, aw95xx_pin_t pin, Aw95xxInterruptCallback callback);

    // -------------------- 新增基于统一引脚编号的接口 --------------------
    bool setDirection(aw9535_gpio_t pin, aw95xx_dir_t dir);
    bool getDirection(aw9535_gpio_t pin, aw95xx_dir_t *dir);
    bool writePin(aw9535_gpio_t pin, aw95xx_pin_state_t state);
    bool readOutputPin(aw9535_gpio_t pin, aw95xx_pin_state_t *state);
    bool readInputPin(aw9535_gpio_t pin, aw95xx_pin_state_t *state);
    bool setPolarityInversion(aw9535_gpio_t pin, aw95xx_pol_inv_t inv);
    bool getPolarityInversion(aw9535_gpio_t pin, aw95xx_pol_inv_t *inv);
    bool setInterruptHandler(aw9535_gpio_t pin, Aw95xxInterruptCallback callback);
    bool applyInitConfig(const aw95xx_init_config_t& cfg);

    /**
     * @brief 将统一引脚号转换为端口和引脚（公有静态方法，方便外部使用）
     */
    static inline void decodePin(uint8_t pin, aw95xx_port_t &port, aw95xx_pin_t &pin_num) {
        port = (pin < 8) ? AW95XX_PORT_0 : AW95XX_PORT_1;
        pin_num = (aw95xx_pin_t)(pin % 8);
    }

private:
    i2c_master_dev_handle_t i2c_handle_;
    uint8_t i2c_addr_;
    gpio_num_t int_pin_;
    TaskHandle_t interrupt_task_handle_;
    SemaphoreHandle_t callback_mutex_;
    std::atomic<bool> interrupt_enabled_;
    Aw95xxInterruptCallback callbacks_[16];
    uint16_t last_input_state_;
    uint8_t output_reg_cache_[2] = {0, 0};
    bool output_reg_cache_valid_[2] = {false, false};

    // I2C读写基本操作（带重试）
    bool writeReg(uint8_t reg, uint8_t data);
    bool readReg(uint8_t reg, uint8_t *data);
    bool writeBit(uint8_t reg, uint8_t bit, bool value);
    bool readBit(uint8_t reg, uint8_t bit, uint8_t *value);
    bool getOutputCacheIndex(uint8_t reg, size_t* index) const;
    bool readOutputRegCached(uint8_t reg, uint8_t* data);
    void updateOutputRegCache(uint8_t reg, uint8_t data);

    // 辅助：获取寄存器地址
    bool getOutputReg(aw95xx_port_t port, uint8_t *reg);
    bool getConfigReg(aw95xx_port_t port, uint8_t *reg);
    bool getInputReg(aw95xx_port_t port, uint8_t *reg);
    bool getPolInvReg(aw95xx_port_t port, uint8_t *reg);

    // 设备验证
    bool verifyDevice();

    // 中断处理
    static void IRAM_ATTR isrHandler(void *arg);
    static void interruptTask(void *arg);
    void processInterrupt();
    bool readInputSnapshotWithRetry(uint16_t* state);
    bool isInterruptActive() const;
};

/**
 * @brief 获取 GpioExt* 指针（供板级驱动使用）
 * @param bus_handle I2C总线句柄
 * @param int_pin    ESP32侧中断引脚（可选）
 * @return GpioExt* 指针，永远有效
 */
GpioExt* aw95xx_get_gpio_ext(void);

/**
 * @brief 初始化 AW9535 并返回 audio_codec_gpio_if_t 接口（供音频驱动使用）
 * @param bus_handle I2C总线句柄
 * @param int_pin    ESP32侧中断引脚（可选）
 * @return 指向静态接口结构体的指针，永远有效
 */
audio_codec_gpio_if_t *aw95xx_extgpio_init(i2c_master_bus_handle_t bus_handle,
                                           gpio_num_t int_pin = GPIO_NUM_NC,
                                           const aw95xx_init_config_t* init_cfg = nullptr);

audio_codec_gpio_if_t* aw95xx_get_codec_gpio(void);

#endif // __AW95XX_GPIO_H__
