#ifndef __ET6408_GPIO_H__
#define __ET6408_GPIO_H__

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

// 默认 I2C 地址（7 位）
#define ET6408_I2C_ADDR_DEFAULT      (0x20)
#define ET6408_OUTPUT_MODE_DEFAULT   (1)

// 寄存器地址定义（参考 et6408.c）
#define ET6408_REG_INPUT_PORT        0x00
#define ET6408_REG_OUTPUT_PORT       0x01
#define ET6408_REG_POL_INV_PORT      0x02
#define ET6408_REG_CONFIG_PORT       0x03
#define ET6408_REG_40                0x40
#define ET6408_REG_41                0x41
#define ET6408_REG_42                0x42
#define ET6408_REG_43                0x43
#define ET6408_REG_44                0x44
#define ET6408_REG_45                0x45
#define ET6408_REG_46                0x46
#define ET6408_REG_OUTPUT_MODE       0x4F

// I2C 通信参数
#define ET6408_I2C_RETRIES           3
#define ET6408_I2C_TIMEOUT_MS        100

// ET6408 只有一个 8bit 端口
typedef enum {
    ET6408_PORT_0 = 0,
} et6408_port_t;

typedef enum {
    ET6408_PIN_0 = 0,
    ET6408_PIN_1,
    ET6408_PIN_2,
    ET6408_PIN_3,
    ET6408_PIN_4,
    ET6408_PIN_5,
    ET6408_PIN_6,
    ET6408_PIN_7,
    ET6408_PIN_COUNT,
} et6408_pin_t;

// 统一引脚编号（0~7）
typedef enum {
    ET6408_GPIO_0 = 0,
    ET6408_GPIO_1,
    ET6408_GPIO_2,
    ET6408_GPIO_3,
    ET6408_GPIO_4,
    ET6408_GPIO_5,
    ET6408_GPIO_6,
    ET6408_GPIO_7,
} et6408_gpio_t;

typedef enum {
    ET6408_DIR_OUTPUT = 0,
    ET6408_DIR_INPUT  = 1,
} et6408_dir_t;

typedef enum {
    ET6408_PIN_LOW  = 0,
    ET6408_PIN_HIGH = 1,
} et6408_pin_state_t;

typedef enum {
    ET6408_POL_INV_DISABLE = 0,
    ET6408_POL_INV_ENABLE  = 1,
} et6408_pol_inv_t;

// 引脚初始化配置：-1 表示不初始化
typedef struct {
    int8_t dir;    // -1: skip, 0: output, 1: input
    int8_t level;  // -1: skip, 0: low, 1: high
    int8_t inv;    // -1: skip, 0: normal, 1: inversion
} et6408_pin_init_t;

typedef struct {
    et6408_pin_init_t pins[ET6408_PIN_COUNT];
} et6408_init_config_t;

using Et6408InterruptCallback = std::function<void(bool)>;

class Et6408GpioExpander : public GpioExt {
public:
    Et6408GpioExpander(i2c_master_bus_handle_t bus_handle,
                       gpio_num_t int_pin = GPIO_NUM_NC,
                       gpio_num_t reset_pin = GPIO_NUM_NC,
                       uint8_t i2c_addr = ET6408_I2C_ADDR_DEFAULT,
                       uint8_t output_mode = ET6408_OUTPUT_MODE_DEFAULT);
    ~Et6408GpioExpander();

    bool probe();
    bool setOutputMode(uint8_t output_mode);

    // 基于 port/pin 的接口（兼容 aw95xx 风格）
    bool setDirection(et6408_port_t port, et6408_pin_t pin, et6408_dir_t dir);
    bool getDirection(et6408_port_t port, et6408_pin_t pin, et6408_dir_t *dir);
    bool writePin(et6408_port_t port, et6408_pin_t pin, et6408_pin_state_t state);
    bool readOutputPin(et6408_port_t port, et6408_pin_t pin, et6408_pin_state_t *state);
    bool readInputPin(et6408_port_t port, et6408_pin_t pin, et6408_pin_state_t *state);
    bool setPolarityInversion(et6408_port_t port, et6408_pin_t pin, et6408_pol_inv_t inv);
    bool getPolarityInversion(et6408_port_t port, et6408_pin_t pin, et6408_pol_inv_t *inv);
    bool writePort(et6408_port_t port, uint8_t data);
    bool readPort(et6408_port_t port, uint8_t *data);
    bool setInterruptHandler(et6408_port_t port, et6408_pin_t pin, Et6408InterruptCallback callback);

    // 基于统一引脚编号的接口
    bool setDirection(et6408_gpio_t pin, et6408_dir_t dir);
    bool getDirection(et6408_gpio_t pin, et6408_dir_t *dir);
    bool writePin(et6408_gpio_t pin, et6408_pin_state_t state);
    bool readOutputPin(et6408_gpio_t pin, et6408_pin_state_t *state);
    bool readInputPin(et6408_gpio_t pin, et6408_pin_state_t *state);
    bool setPolarityInversion(et6408_gpio_t pin, et6408_pol_inv_t inv);
    bool getPolarityInversion(et6408_gpio_t pin, et6408_pol_inv_t *inv);
    bool setInterruptHandler(et6408_gpio_t pin, Et6408InterruptCallback callback);
    bool applyInitConfig(const et6408_init_config_t& cfg);

    static inline void decodePin(uint8_t pin, et6408_port_t &port, et6408_pin_t &pin_num) {
        port = ET6408_PORT_0;
        pin_num = static_cast<et6408_pin_t>(pin % ET6408_PIN_COUNT);
    }

private:
    i2c_master_dev_handle_t i2c_handle_;
    uint8_t i2c_addr_;
    uint8_t output_mode_;
    gpio_num_t int_pin_;
    gpio_num_t reset_pin_;
    TaskHandle_t interrupt_task_handle_;
    SemaphoreHandle_t callback_mutex_;
    std::atomic<bool> interrupt_enabled_;
    Et6408InterruptCallback callbacks_[ET6408_PIN_COUNT];
    uint8_t last_input_state_;

    bool writeReg(uint8_t reg, uint8_t data);
    bool readReg(uint8_t reg, uint8_t *data);
    bool writeBit(uint8_t reg, uint8_t bit, bool value);
    bool readBit(uint8_t reg, uint8_t bit, uint8_t *value);

    bool verifyDevice();
    bool hardwareInit();
    bool softReset();
    bool validatePortAndPin(et6408_port_t port, et6408_pin_t pin) const;

    static void IRAM_ATTR isrHandler(void *arg);
    static void interruptTask(void *arg);
    void processInterrupt();
    bool readInputSnapshotWithRetry(uint8_t* state);
    bool isInterruptActive() const;
};

GpioExt* et6408_get_gpio_ext(void);

audio_codec_gpio_if_t *et6408_extgpio_init(i2c_master_bus_handle_t bus_handle,
                                           gpio_num_t int_pin = GPIO_NUM_NC,
                                           const et6408_init_config_t* init_cfg = nullptr,
                                           gpio_num_t reset_pin = GPIO_NUM_NC,
                                           uint8_t i2c_addr = ET6408_I2C_ADDR_DEFAULT,
                                           uint8_t output_mode = ET6408_OUTPUT_MODE_DEFAULT);

audio_codec_gpio_if_t* et6408_get_codec_gpio(void);

#endif // __ET6408_GPIO_H__
