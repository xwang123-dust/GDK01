#ifndef ZB25QXX_FLASH_DEVICE_H_
#define ZB25QXX_FLASH_DEVICE_H_

#include <functional>

#include "driver/spi_common.h"
#include "flash/external_flash.h"
#include "zb25qxx_flash.h"

class Zb25qxxFlash : public ExternalFlash {
public:
    Zb25qxxFlash(spi_host_device_t host_id,
                 int sclk_io_num,
                 int mosi_io_num,
                 int miso_io_num,
                 int cs_io_num,
                 int freq_mhz,
                 std::function<bool(bool)> wp_ctrl = nullptr,
                 std::function<bool(bool)> hold_ctrl = nullptr,
                 bool write_protect_enable = false);
    ~Zb25qxxFlash() override;

    bool IsReady() const override;
    uint32_t GetJedecId() const override;
    uint32_t GetCapacityBytes() const override;

    esp_err_t Read(uint32_t addr, void *dst, size_t len) override;
    esp_err_t Write(uint32_t addr, const void *src, size_t len) override;
    esp_err_t WriteWithErase(uint32_t addr, const void *src, size_t len) override;
    esp_err_t EraseRange(uint32_t addr, size_t len) override;
    esp_err_t EraseSector(uint32_t addr) override;
    esp_err_t EraseChip() override;

private:
    esp_err_t Init();

    spi_host_device_t host_id_;
    int sclk_io_num_;
    int mosi_io_num_;
    int miso_io_num_;
    int cs_io_num_;
    int freq_mhz_;
    std::function<bool(bool)> wp_ctrl_;
    std::function<bool(bool)> hold_ctrl_;
    bool write_protect_enable_;

    zb25qxx_flash_t *handle_;
    uint32_t jedec_id_;
    uint32_t capacity_bytes_;
    esp_err_t last_err_;
};

#endif // ZB25QXX_FLASH_DEVICE_H_
