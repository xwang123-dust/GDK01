#include "zb25qxx_flash_device.h"

#include <inttypes.h>
#include <utility>

#include "esp_log.h"

namespace {
constexpr const char *kTag = "ZB25QXX_FLASH_DEV";
}

Zb25qxxFlash::Zb25qxxFlash(spi_host_device_t host_id,
                           int sclk_io_num,
                           int mosi_io_num,
                           int miso_io_num,
                           int cs_io_num,
                           int freq_mhz,
                           std::function<bool(bool)> wp_ctrl,
                           std::function<bool(bool)> hold_ctrl,
                           bool write_protect_enable)
    : host_id_(host_id),
      sclk_io_num_(sclk_io_num),
      mosi_io_num_(mosi_io_num),
      miso_io_num_(miso_io_num),
      cs_io_num_(cs_io_num),
      freq_mhz_(freq_mhz),
      wp_ctrl_(std::move(wp_ctrl)),
      hold_ctrl_(std::move(hold_ctrl)),
      write_protect_enable_(write_protect_enable),
      handle_(nullptr),
      jedec_id_(0),
      capacity_bytes_(0),
      last_err_(ESP_OK) {
    if (wp_ctrl_) {
        bool low_ok = wp_ctrl_(false);
        // Conservative default for common WP#/HOLD# wiring: release to high after one low pulse.
        bool high_ok = wp_ctrl_(true);
        ESP_LOGI(kTag, "SPIFLASH_WP boot pulse low->high in ctor: low=%s high=%s",
                 low_ok ? "ok" : "failed", high_ok ? "ok" : "failed");
    }
    if (hold_ctrl_) {
        bool low_ok = hold_ctrl_(false);
        bool high_ok = hold_ctrl_(true);
        ESP_LOGI(kTag, "SPIFLASH_HOLD boot pulse low->high in ctor: low=%s high=%s",
                 low_ok ? "ok" : "failed", high_ok ? "ok" : "failed");
    }
    last_err_ = Init();
}

Zb25qxxFlash::~Zb25qxxFlash() {
    if (handle_ != nullptr) {
        zb25qxx_flash_delete(handle_);
        handle_ = nullptr;
    }
}

esp_err_t Zb25qxxFlash::Init() {
    if (handle_ != nullptr) {
        return ESP_OK;
    }

    if (sclk_io_num_ < 0 || mosi_io_num_ < 0 || cs_io_num_ < 0) {
        ESP_LOGE(kTag, "invalid SPI pin config sclk=%d mosi=%d miso=%d cs=%d",
                 sclk_io_num_, mosi_io_num_, miso_io_num_, cs_io_num_);
        return ESP_ERR_INVALID_ARG;
    }

    zb25qxx_flash_config_t cfg;
    zb25qxx_flash_default_config(&cfg);
    cfg.host_id = host_id_;
    cfg.bus_config.sclk_io_num = sclk_io_num_;
    cfg.bus_config.mosi_io_num = mosi_io_num_;
    cfg.bus_config.miso_io_num = miso_io_num_;
    cfg.bus_config.quadwp_io_num = -1;
    cfg.bus_config.quadhd_io_num = -1;
    cfg.cs_io_num = cs_io_num_;
    cfg.freq_mhz = freq_mhz_;
    cfg.io_mode = SPI_FLASH_SLOWRD;

    esp_err_t err = zb25qxx_flash_new(&cfg, &handle_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "zb25qxx_flash_new failed: %s", esp_err_to_name(err));
        return err;
    }

    zb25qxx_flash_info_t info;
    err = zb25qxx_flash_get_info(handle_, &info);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "zb25qxx_flash_get_info failed: %s", esp_err_to_name(err));
        zb25qxx_flash_delete(handle_);
        handle_ = nullptr;
        return err;
    }

    jedec_id_ = info.jedec_id;
    capacity_bytes_ = info.capacity_bytes;
    ESP_LOGI(kTag, "external flash ready JEDEC=0x%08" PRIx32 " size=%" PRIu32,
             jedec_id_, capacity_bytes_);

    err = zb25qxx_flash_set_write_protect(handle_, write_protect_enable_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "set write protect(%d) failed: %s", write_protect_enable_, esp_err_to_name(err));
        zb25qxx_flash_delete(handle_);
        handle_ = nullptr;
        return err;
    }

    bool wp_enabled = false;
    err = zb25qxx_flash_get_write_protect(handle_, &wp_enabled);
    if (err == ESP_OK) {
        ESP_LOGI(kTag, "write protect state: %d", wp_enabled);
    }
    return ESP_OK;
}

bool Zb25qxxFlash::IsReady() const {
    return handle_ != nullptr;
}

uint32_t Zb25qxxFlash::GetJedecId() const {
    return jedec_id_;
}

uint32_t Zb25qxxFlash::GetCapacityBytes() const {
    return capacity_bytes_;
}

esp_err_t Zb25qxxFlash::Read(uint32_t addr, void *dst, size_t len) {
    if (handle_ == nullptr) {
        return (last_err_ == ESP_OK) ? ESP_ERR_INVALID_STATE : last_err_;
    }
    return zb25qxx_flash_read(handle_, addr, dst, len);
}

esp_err_t Zb25qxxFlash::Write(uint32_t addr, const void *src, size_t len) {
    if (handle_ == nullptr) {
        return (last_err_ == ESP_OK) ? ESP_ERR_INVALID_STATE : last_err_;
    }
    return zb25qxx_flash_write(handle_, addr, src, len);
}

esp_err_t Zb25qxxFlash::WriteWithErase(uint32_t addr, const void *src, size_t len) {
    if (handle_ == nullptr) {
        return (last_err_ == ESP_OK) ? ESP_ERR_INVALID_STATE : last_err_;
    }
    return zb25qxx_flash_write_with_erase(handle_, addr, src, len);
}

esp_err_t Zb25qxxFlash::EraseRange(uint32_t addr, size_t len) {
    if (handle_ == nullptr) {
        return (last_err_ == ESP_OK) ? ESP_ERR_INVALID_STATE : last_err_;
    }
    return zb25qxx_flash_erase_range(handle_, addr, len);
}

esp_err_t Zb25qxxFlash::EraseSector(uint32_t addr) {
    if (handle_ == nullptr) {
        return (last_err_ == ESP_OK) ? ESP_ERR_INVALID_STATE : last_err_;
    }
    return zb25qxx_flash_erase_sector(handle_, addr);
}

esp_err_t Zb25qxxFlash::EraseChip() {
    if (handle_ == nullptr) {
        return (last_err_ == ESP_OK) ? ESP_ERR_INVALID_STATE : last_err_;
    }
    return zb25qxx_flash_erase_chip(handle_);
}
