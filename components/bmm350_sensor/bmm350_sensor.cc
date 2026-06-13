#include "bmm350_sensor.h"

#include <cstring>

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {

constexpr const char* TAG = "BMM350";
constexpr uint32_t kI2cSpeedHz = 400 * 1000;
constexpr int kI2cRetries = 3;
constexpr int kI2cTimeoutMs = 100;
constexpr uint8_t kPadDrive = 4;

}  // namespace

Bmm350Sensor::Bmm350Sensor(i2c_master_bus_handle_t bus_handle,
                           ExtGpioFabric* gpio_fabric,
                           extgpio_line_id_t irq_line,
                           uint8_t i2c_addr)
    : gpio_fabric_(gpio_fabric), irq_line_(irq_line), i2c_addr_(i2c_addr) {
    i2c_device_config_t i2c_device_cfg = {};
    i2c_device_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    i2c_device_cfg.device_address = i2c_addr_;
    i2c_device_cfg.scl_speed_hz = kI2cSpeedHz;
    i2c_device_cfg.scl_wait_us = 0;
    i2c_device_cfg.flags.disable_ack_check = 0;

    esp_err_t err = i2c_master_bus_add_device(bus_handle, &i2c_device_cfg, &i2c_handle_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add I2C device addr=0x%02X err=%s", i2c_addr_, esp_err_to_name(err));
        return;
    }

    logIdentityFromConstructor();
    if (!init()) {
        ESP_LOGE(TAG, "BMM350 init failed");
    }
}

bool Bmm350Sensor::probe() {
    uint8_t chip_id = 0;
    return readRegisterRaw(BMM350_REG_CHIP_ID, chip_id) && chip_id == BMM350_CHIP_ID;
}

bool Bmm350Sensor::init() {
    if (initialized_) {
        return true;
    }
    if (i2c_handle_ == nullptr) {
        return false;
    }

    std::memset(&dev_, 0, sizeof(dev_));
    dev_.intf_ptr = this;
    dev_.read = ReadCallback;
    dev_.write = WriteCallback;
    dev_.delay_us = DelayUsCallback;

    bmm350_version api_version = {};
    (void)bmm350_api_version(&api_version);

    int8_t rslt = bmm350_init(&dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_init failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    chip_id_ = dev_.chip_id;
    variant_id_ = dev_.var_id;

    if (!configureDefault()) {
        return false;
    }

    initialized_ = true;
    ESP_LOGI(TAG,
             "Init done addr=0x%02X chip_id=0x%02X trim_rev=0x%02X variant=0x%02X api=%u.%u.%u",
             i2c_addr_,
             chip_id_,
             trim_revision_id_,
             variant_id_,
             static_cast<unsigned>(api_version.major),
             static_cast<unsigned>(api_version.minor),
             static_cast<unsigned>(api_version.bugfix));

    Bmm350Data data = {};
    if (readData(data)) {
        ESP_LOGI(TAG,
                 "Post-init mag x=%.3f uT y=%.3f uT z=%.3f uT temp=%.3f C",
                 static_cast<double>(data.x_ut),
                 static_cast<double>(data.y_ut),
                 static_cast<double>(data.z_ut),
                 static_cast<double>(data.temperature_c));
    } else {
        ESP_LOGW(TAG, "Post-init readData failed");
    }
    return true;
}

bool Bmm350Sensor::enable() {
    if (!initialized_ && !init()) {
        return false;
    }
    const int8_t rslt = bmm350_set_powermode(BMM350_NORMAL_MODE, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "Enable failed rslt=%d", static_cast<int>(rslt));
        return false;
    }
    return true;
}

bool Bmm350Sensor::disable() {
    if (!initialized_ && !init()) {
        return false;
    }
    const int8_t rslt = bmm350_set_powermode(BMM350_SUSPEND_MODE, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "Disable failed rslt=%d", static_cast<int>(rslt));
        return false;
    }
    clearDataReadyFlag();
    return true;
}

bool Bmm350Sensor::readData(Bmm350Data& data) {
    if (!initialized_ && !init()) {
        return false;
    }

    bmm350_mag_temp_data sensor_data = {};
    const int8_t rslt = bmm350_get_compensated_mag_xyz_temp_data(&sensor_data, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "readData failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    data.x_ut = sensor_data.x;
    data.y_ut = sensor_data.y;
    data.z_ut = sensor_data.z;
    data.temperature_c = sensor_data.temperature;
    return true;
}

bool Bmm350Sensor::readRawData(Bmm350RawData& data) {
    if (!initialized_ && !init()) {
        return false;
    }

    bmm350_raw_mag_data raw_data = {};
    const int8_t rslt = bmm350_read_uncomp_mag_temp_data(&raw_data, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "readRawData failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    data.x = raw_data.raw_xdata;
    data.y = raw_data.raw_ydata;
    data.z = raw_data.raw_zdata;
    data.temperature = raw_data.raw_data_t;
    return true;
}

bool Bmm350Sensor::readInterruptStatus(uint8_t& drdy_status) {
    if (!initialized_ && !init()) {
        return false;
    }

    drdy_status = 0;
    const int8_t rslt = bmm350_get_interrupt_status(&drdy_status, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "readInterruptStatus failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    if (drdy_status != 0) {
        data_ready_.store(true, std::memory_order_relaxed);
    }
    return true;
}

bool Bmm350Sensor::consumeDataReadyFlag() {
    return data_ready_.exchange(false, std::memory_order_relaxed);
}

void Bmm350Sensor::clearDataReadyFlag() {
    data_ready_.store(false, std::memory_order_relaxed);
}

int8_t Bmm350Sensor::ReadCallback(uint8_t reg_addr, uint8_t* reg_data, uint32_t len, void* intf_ptr) {
    auto* self = static_cast<Bmm350Sensor*>(intf_ptr);
    if (self == nullptr || reg_data == nullptr || len == 0) {
        return BMM350_E_NULL_PTR;
    }
    return self->readRegistersRaw(reg_addr, reg_data, len) ? BMM350_INTF_RET_SUCCESS : BMM350_E_COM_FAIL;
}

int8_t Bmm350Sensor::WriteCallback(uint8_t reg_addr, const uint8_t* reg_data, uint32_t len, void* intf_ptr) {
    auto* self = static_cast<Bmm350Sensor*>(intf_ptr);
    if (self == nullptr || reg_data == nullptr || len == 0) {
        return BMM350_E_NULL_PTR;
    }
    return self->writeRegistersRaw(reg_addr, reg_data, len) ? BMM350_INTF_RET_SUCCESS : BMM350_E_COM_FAIL;
}

void Bmm350Sensor::DelayUsCallback(uint32_t period_us, void* /*intf_ptr*/) {
    if (period_us >= 1000) {
        const TickType_t delay_ticks = pdMS_TO_TICKS((period_us + 999) / 1000);
        vTaskDelay(delay_ticks > 0 ? delay_ticks : 1);
    } else if (period_us > 0) {
        esp_rom_delay_us(period_us);
    }
}

bool Bmm350Sensor::configureDefault() {
    int8_t rslt = bmm350_set_pad_drive(kPadDrive, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_set_pad_drive failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    rslt = bmm350_enable_axes(BMM350_X_EN, BMM350_Y_EN, BMM350_Z_EN, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_enable_axes failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    rslt = bmm350_set_odr_performance(BMM350_DATA_RATE_50HZ, BMM350_AVERAGING_4, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_set_odr_performance failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    rslt = bmm350_configure_interrupt(BMM350_PULSED, BMM350_ACTIVE_LOW, BMM350_INTR_PUSH_PULL, BMM350_MAP_TO_PIN, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_configure_interrupt failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    rslt = bmm350_enable_interrupt(BMM350_ENABLE_INTERRUPT, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_enable_interrupt failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    if (!attachInterrupt()) {
        ESP_LOGW(TAG, "Interrupt attach skipped line=%u", static_cast<unsigned>(irq_line_));
    }

    rslt = bmm350_set_powermode(BMM350_NORMAL_MODE, &dev_);
    if (rslt != BMM350_OK) {
        ESP_LOGE(TAG, "bmm350_set_powermode failed rslt=%d", static_cast<int>(rslt));
        return false;
    }

    return true;
}

bool Bmm350Sensor::attachInterrupt() {
    if (interrupt_attached_ || gpio_fabric_ == nullptr || irq_line_ == EXTGPIO_LINE_INVALID) {
        return false;
    }

    (void)gpio_fabric_->SetLineDirection(irq_line_, ExtGpioDirection::kInput);
    const bool ok = gpio_fabric_->AttachInterrupt(irq_line_, ExtGpioInterruptEdge::kFalling, [this](bool active) {
        if (active) {
            data_ready_.store(true, std::memory_order_relaxed);
        }
    });
    interrupt_attached_ = ok;
    return ok;
}

bool Bmm350Sensor::readRegisterRaw(uint8_t reg_addr, uint8_t& reg_data) {
    return readRegistersRaw(reg_addr, &reg_data, 1);
}

bool Bmm350Sensor::readRegistersRaw(uint8_t reg_addr, uint8_t* reg_data, size_t len) {
    if (i2c_handle_ == nullptr || reg_data == nullptr || len == 0) {
        return false;
    }

    for (int attempt = 0; attempt < kI2cRetries; ++attempt) {
        const esp_err_t err =
            i2c_master_transmit_receive(i2c_handle_, &reg_addr, 1, reg_data, len, kI2cTimeoutMs);
        if (err == ESP_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    ESP_LOGE(TAG, "I2C read failed reg=0x%02X len=%u", reg_addr, static_cast<unsigned>(len));
    return false;
}

bool Bmm350Sensor::writeRegistersRaw(uint8_t reg_addr, const uint8_t* reg_data, size_t len) {
    if (i2c_handle_ == nullptr || reg_data == nullptr || len == 0) {
        return false;
    }

    uint8_t buffer[16] = {0};
    if ((len + 1) > sizeof(buffer)) {
        ESP_LOGE(TAG, "Write buffer too small len=%u", static_cast<unsigned>(len));
        return false;
    }

    buffer[0] = reg_addr;
    std::memcpy(buffer + 1, reg_data, len);
    for (int attempt = 0; attempt < kI2cRetries; ++attempt) {
        const esp_err_t err = i2c_master_transmit(i2c_handle_, buffer, len + 1, kI2cTimeoutMs);
        if (err == ESP_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    ESP_LOGE(TAG, "I2C write failed reg=0x%02X len=%u", reg_addr, static_cast<unsigned>(len));
    return false;
}

void Bmm350Sensor::logIdentityFromConstructor() {
    vTaskDelay(pdMS_TO_TICKS(3));

    uint8_t chip_id = 0;
    uint8_t trim_rev_id = 0;
    const bool chip_ok = readRegisterRaw(BMM350_REG_CHIP_ID, chip_id);
    const bool rev_ok = readRegisterRaw(BMM350_REG_TRSDCR_REV_ID, trim_rev_id);

    if (chip_ok) {
        chip_id_ = chip_id;
    }
    if (rev_ok) {
        trim_revision_id_ = trim_rev_id;
    }

    ESP_LOGI(TAG,
             "Constructor identity addr=0x%02X chip_id=0x%02X chip_ok=%d trim_rev=0x%02X trim_ok=%d irq_line=%u",
             i2c_addr_,
             chip_id,
             chip_ok,
             trim_rev_id,
             rev_ok,
             static_cast<unsigned>(irq_line_));
}
