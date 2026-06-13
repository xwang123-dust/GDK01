#ifndef MC34X9_SENSOR_H
#define MC34X9_SENSOR_H

#include <stdint.h>
#include <stdbool.h>
#include "driver/i2c_master.h"
#include "sensor/sensor.h"

// 默认 I2C 地址（7位）
#define MC34X9_I2C_ADDR_DEFAULT 0x4C

// 芯片 ID 期望值
#define MC34X9_CHIP_ID_VAL 0xA4

// 灵敏度（根据量程选择）
#define MC34X9_2G_SENSITIVITY  16384
#define MC34X9_4G_SENSITIVITY  8192
#define MC34X9_8G_SENSITIVITY  4096
#define MC34X9_12G_SENSITIVITY 2730
#define MC34X9_16G_SENSITIVITY 2048

// 量程枚举
typedef enum {
    MC34X9_RANGE_2G = 0,
    MC34X9_RANGE_4G = 1,
    MC34X9_RANGE_8G = 2,
    MC34X9_RANGE_16G = 3,
    MC34X9_RANGE_12G = 4,
} mc34x9_range_t;

// 输出数据率枚举（部分值）
typedef enum {
    MC34X9_ODR_50HZ   = 0x08,
    MC34X9_ODR_100HZ  = 0x09,
    MC34X9_ODR_125HZ  = 0x0A,
    MC34X9_ODR_200HZ  = 0x0B,
    MC34X9_ODR_250HZ  = 0x0C,
    MC34X9_ODR_500HZ  = 0x0D,
    MC34X9_ODR_1000HZ = 0x0E,
    MC34X9_ODR_2000HZ = 0x0F,
} mc34x9_odr_t;

// 工作模式
typedef enum {
    MC34X9_MODE_SLEEP = 0,
    MC34X9_MODE_WAKE  = 1,
    MC34X9_MODE_STANDBY = 3,
} mc34x9_mode_t;

// 中断事件结构
typedef struct {
    bool tilt;
    bool flip;
    bool anymotion;
    bool shake;
    bool tilt35;
    bool fifo;
    bool resv;
    bool acq;
} mc34x9_int_event_t;

class Mc34x9Sensor : public Sensor
{
public:
    /**
     * @brief 构造函数
     * @param bus_handle I2C 总线句柄
     * @param addr 设备7位I2C地址（默认0x4C）
     */
    Mc34x9Sensor(i2c_master_bus_handle_t bus_handle);
    ~Mc34x9Sensor();

    /**
     * @brief 检测设备是否存在
     * @return true 设备正常响应且ID正确
     */
    bool probe();

    /**
     * @brief 初始化传感器（复位、配置默认参数）
     * @return true 成功
     */
    bool init();

    /**
     * @brief 使能传感器（进入唤醒模式）
     */
    bool enable();

    /**
     * @brief 禁用传感器（进入休眠模式）
     */
    bool disable();

    /**
     * @brief 设置工作模式
     */
    bool setMode(mc34x9_mode_t mode);

    /**
     * @brief 设置量程
     */
    bool setRange(mc34x9_range_t range);

    /**
     * @brief 设置输出数据率
     */
    bool setODR(mc34x9_odr_t odr);

    /**
     * @brief 读取原始加速度数据（16位）
     */
    bool readRawData(int16_t &x, int16_t &y, int16_t &z);

    /**
     * @brief 读取并转换为物理单位（g）
     */
    bool readData(float &x, float &y, float &z);

    /**
     * @brief 读取中断状态
     */
    mc34x9_int_event_t readInterruptStatus();

    /**
     * @brief 清除中断
     */
    void clearInterrupt();

    // 如果需要更详细的配置，可以继续添加方法

private:
i2c_master_dev_handle_t i2c_handle_;
    uint8_t i2c_addr_;
    mc34x9_range_t current_range_;

    // I2C 底层操作
    bool writeReg(uint8_t reg, uint8_t data);
    bool readReg(uint8_t reg, uint8_t *data);
    bool readMultiReg(uint8_t reg, uint8_t *data, size_t len);

    // 内部辅助
    bool softReset();
    bool checkId();
    bool configureDefault();
};

#endif // MC34X9_SENSOR_H
