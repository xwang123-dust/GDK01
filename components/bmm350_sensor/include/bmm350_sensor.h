#ifndef BMM350_SENSOR_H
#define BMM350_SENSOR_H

#include <atomic>
#include <stdint.h>

#include "bmm350.h"
#include "driver/i2c_master.h"
#include "extgpio/gpio_fabric.h"
#include "sensor/sensor.h"

struct Bmm350Data {
    float x_ut = 0.0f;
    float y_ut = 0.0f;
    float z_ut = 0.0f;
    float temperature_c = 0.0f;
};

struct Bmm350RawData {
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
    int32_t temperature = 0;
};

class Bmm350Sensor : public Sensor {
public:
    explicit Bmm350Sensor(i2c_master_bus_handle_t bus_handle,
                          ExtGpioFabric* gpio_fabric = nullptr,
                          extgpio_line_id_t irq_line = EXTGPIO_LINE_INVALID,
                          uint8_t i2c_addr = BMM350_I2C_ADSEL_SET_LOW);
    ~Bmm350Sensor() override = default;

    bool probe();
    bool init();
    bool enable();
    bool disable();
    bool readData(Bmm350Data& data);
    bool readRawData(Bmm350RawData& data);
    bool readInterruptStatus(uint8_t& drdy_status);

    bool isInitialized() const { return initialized_; }
    bool consumeDataReadyFlag();
    void clearDataReadyFlag();
    uint8_t chipId() const { return chip_id_; }
    uint8_t trimRevisionId() const { return trim_revision_id_; }
    uint8_t variantId() const { return variant_id_; }
    uint8_t i2cAddress() const { return i2c_addr_; }

private:
    static int8_t ReadCallback(uint8_t reg_addr, uint8_t* reg_data, uint32_t len, void* intf_ptr);
    static int8_t WriteCallback(uint8_t reg_addr, const uint8_t* reg_data, uint32_t len, void* intf_ptr);
    static void DelayUsCallback(uint32_t period_us, void* intf_ptr);

    bool configureDefault();
    bool attachInterrupt();
    bool readRegisterRaw(uint8_t reg_addr, uint8_t& reg_data);
    bool readRegistersRaw(uint8_t reg_addr, uint8_t* reg_data, size_t len);
    bool writeRegistersRaw(uint8_t reg_addr, const uint8_t* reg_data, size_t len);
    void logIdentityFromConstructor();

    i2c_master_dev_handle_t i2c_handle_ = nullptr;
    ExtGpioFabric* gpio_fabric_ = nullptr;
    extgpio_line_id_t irq_line_ = EXTGPIO_LINE_INVALID;
    uint8_t i2c_addr_ = BMM350_I2C_ADSEL_SET_LOW;
    uint8_t chip_id_ = 0;
    uint8_t trim_revision_id_ = 0;
    uint8_t variant_id_ = 0;
    bool initialized_ = false;
    bool interrupt_attached_ = false;
    std::atomic<bool> data_ready_{false};
    bmm350_dev dev_ = {};
};

#endif  // BMM350_SENSOR_H
