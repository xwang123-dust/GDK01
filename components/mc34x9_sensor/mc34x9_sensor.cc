#include "mc34x9_sensor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define TAG "MC34X9"

// 寄存器地址（从原始驱动中提取）
#define REG_INTR_STAT       0x14
#define REG_CHIP_ID         0x18
#define REG_RESET           0x1C
#define REG_MODE            0x07
#define REG_SAMPLE_RATE     0x08
#define REG_RANGE           0x20
#define REG_XOUT_EX_L       0x0D
#define REG_XOUT_EX_H       0x0E
#define REG_YOUT_EX_L       0x0F
#define REG_YOUT_EX_H       0x10
#define REG_ZOUT_EX_L       0x11
#define REG_ZOUT_EX_H       0x12

// 复位值
#define RESET_RELOAD_OTP    0x40

// I2C 重试次数
#define MC34x9_I2C_RETRIES         3
#define MC34x9_I2C_TIMEOUT_MS      100

Mc34x9Sensor::Mc34x9Sensor(i2c_master_bus_handle_t bus_handle)
    : i2c_handle_(NULL), i2c_addr_(MC34X9_I2C_ADDR_DEFAULT), current_range_(MC34X9_RANGE_16G)
{
    ESP_LOGI(TAG, "Initializing MC34X9 sensor at address 0x%02x", i2c_addr_);
    i2c_device_config_t i2c_device_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = i2c_addr_,
        .scl_speed_hz = 400 * 1000,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = 0,
        },
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus_handle, &i2c_device_cfg, &i2c_handle_));

    init();
}

Mc34x9Sensor::~Mc34x9Sensor()
{
}

// ---------- 私有 I2C 操作 ----------
bool Mc34x9Sensor::writeReg(uint8_t reg, uint8_t data)
{
    uint8_t write_buf[2] = {reg, data};
    for (int i = 0; i < MC34x9_I2C_RETRIES; i++) {
        esp_err_t err = i2c_master_transmit(i2c_handle_, write_buf, 2, MC34x9_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            ESP_LOGD(TAG, "write reg 0x%02x = 0x%02x", reg, data);
            return true;
        }
        ESP_LOGW(TAG, "i2c write retry %d, error: %s", i, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "i2c write failed after %d retries", MC34x9_I2C_RETRIES);
    return false;
}

bool Mc34x9Sensor::readReg(uint8_t reg, uint8_t *data)
{
    for (int i = 0; i < MC34x9_I2C_RETRIES; i++) {
        esp_err_t err = i2c_master_transmit_receive(i2c_handle_, &reg, 1, data, 1, MC34x9_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            ESP_LOGD(TAG, "read reg 0x%02x = 0x%02x", reg, *data);
            return true;
        }
        ESP_LOGW(TAG, "i2c read retry %d, error: %s", i, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "i2c read failed after %d retries", MC34x9_I2C_RETRIES);
    return false;
}

bool Mc34x9Sensor::readMultiReg(uint8_t reg, uint8_t *data, size_t len)
{
    for (int i = 0; i < MC34x9_I2C_RETRIES; i++) {
        esp_err_t err = i2c_master_transmit_receive(i2c_handle_, &reg, 1, data, len, MC34x9_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            return true;
        }
        ESP_LOGW(TAG, "i2c multi-read retry %d, error: %s", i, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "i2c multi-read failed after %d retries", MC34x9_I2C_RETRIES);
    return false;
}

// ---------- 私有辅助 ----------
bool Mc34x9Sensor::checkId()
{
    uint8_t id;
    if (!readReg(REG_CHIP_ID, &id)) return false;
    ESP_LOGI(TAG, "Chip ID: 0x%02x", id);
    return (id == MC34X9_CHIP_ID_VAL);
}

bool Mc34x9Sensor::softReset()
{
    // 写入 0x40 到复位寄存器，重新加载 OTP
    if (!writeReg(REG_RESET, RESET_RELOAD_OTP)) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
    return true;
}

bool Mc34x9Sensor::configureDefault()
{
    // 根据原始驱动中的默认配置
    // 1. 进入 standby 模式
    if (!setMode(MC34X9_MODE_STANDBY)) return false;

    // 2. 设置基本 ODR 为 2000Hz（后续可通过 setODR 调整）
    if (!writeReg(REG_SAMPLE_RATE, MC34X9_ODR_2000HZ)) return false;

    // 3. 设置量程为 16G，开启 LPF（LPF 系数设为 16fc）
    uint8_t range_val = (MC34X9_RANGE_16G << 4) | (1 << 3) | 5; // 5 = 16fc
    if (!writeReg(REG_RANGE, range_val)) return false;
    current_range_ = MC34X9_RANGE_16G;

    // 4. 清除中断
    clearInterrupt();

    return true;
}

// ---------- 公共方法 ----------
bool Mc34x9Sensor::probe()
{
    return checkId();
}

bool Mc34x9Sensor::init()
{
    if (!checkId()) {
        ESP_LOGE(TAG, "Invalid chip ID");
        return false;
    }

    if (!softReset()) {
        ESP_LOGE(TAG, "Soft reset failed");
        return false;
    }

    if (!configureDefault()) {
        ESP_LOGE(TAG, "Default configuration failed");
        return false;
    }

    // 最后进入唤醒模式
    if (!setMode(MC34X9_MODE_WAKE)) {
        return false;
    }

    // 唤醒后稍作等待再读首组数据，避免寄存器尚未稳定
    vTaskDelay(pdMS_TO_TICKS(5));
    float ax = 0.0f, ay = 0.0f, az = 0.0f;
    if (readData(ax, ay, az)) {
        ESP_LOGI(TAG, "post-init accel: x=%.3f g y=%.3f g z=%.3f g", ax, ay, az);
    } else {
        ESP_LOGW(TAG, "post-init readData failed");
    }
    return true;
}

bool Mc34x9Sensor::enable()
{
    return setMode(MC34X9_MODE_WAKE);
}

bool Mc34x9Sensor::disable()
{
    return setMode(MC34X9_MODE_SLEEP);
}

bool Mc34x9Sensor::setMode(mc34x9_mode_t mode)
{
    uint8_t val = (uint8_t)mode;
    return writeReg(REG_MODE, val);
}

bool Mc34x9Sensor::setRange(mc34x9_range_t range)
{
    // 需要先进入 standby 模式？根据数据手册，部分寄存器只能在 standby 下修改
    // 此处简化，不自动切换模式，调用者需确保在 standby 下调用
    uint8_t reg;
    if (!readReg(REG_RANGE, &reg)) return false;
    reg = (reg & 0x0F) | ((uint8_t)range << 4);
    if (!writeReg(REG_RANGE, reg)) return false;
    current_range_ = range;
    return true;
}

bool Mc34x9Sensor::setODR(mc34x9_odr_t odr)
{
    return writeReg(REG_SAMPLE_RATE, (uint8_t)odr);
}

bool Mc34x9Sensor::readRawData(int16_t &x, int16_t &y, int16_t &z)
{
    uint8_t buf[6];
    if (!readMultiReg(REG_XOUT_EX_L, buf, 6)) return false;

    x = (int16_t)((uint16_t)buf[1] << 8 | buf[0]);
    y = (int16_t)((uint16_t)buf[3] << 8 | buf[2]);
    z = (int16_t)((uint16_t)buf[5] << 8 | buf[4]);
    return true;
}

bool Mc34x9Sensor::readData(float &x, float &y, float &z)
{
    int16_t raw_x, raw_y, raw_z;
    if (!readRawData(raw_x, raw_y, raw_z)) return false;

    float sensitivity;
    switch (current_range_) {
        case MC34X9_RANGE_2G:  sensitivity = MC34X9_2G_SENSITIVITY; break;
        case MC34X9_RANGE_4G:  sensitivity = MC34X9_4G_SENSITIVITY; break;
        case MC34X9_RANGE_8G:  sensitivity = MC34X9_8G_SENSITIVITY; break;
        case MC34X9_RANGE_12G: sensitivity = MC34X9_12G_SENSITIVITY; break;
        case MC34X9_RANGE_16G: sensitivity = MC34X9_16G_SENSITIVITY; break;
        default: sensitivity = MC34X9_16G_SENSITIVITY;
    }

    x = (float)raw_x / sensitivity;
    y = (float)raw_y / sensitivity;
    z = (float)raw_z / sensitivity;
    return true;
}

mc34x9_int_event_t Mc34x9Sensor::readInterruptStatus()
{
    uint8_t reg;
    mc34x9_int_event_t evt = {0};
    if (readReg(REG_INTR_STAT, &reg)) {
        evt.tilt       = (reg >> 0) & 0x01;
        evt.flip       = (reg >> 1) & 0x01;
        evt.anymotion  = (reg >> 2) & 0x01;
        evt.shake      = (reg >> 3) & 0x01;
        evt.tilt35     = (reg >> 4) & 0x01;
        evt.fifo       = (reg >> 5) & 0x01;
        evt.resv       = (reg >> 6) & 0x01;
        evt.acq        = (reg >> 7) & 0x01;
    }
    return evt;
}

void Mc34x9Sensor::clearInterrupt()
{
    // 向中断状态寄存器写入 0 可清除中断
    writeReg(REG_INTR_STAT, 0x00);
}