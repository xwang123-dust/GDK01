#ifndef __EXTERNAL_FLASH_H__
#define __EXTERNAL_FLASH_H__

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

class ExternalFlash {
public:
    virtual ~ExternalFlash() = default;

    virtual bool IsReady() const = 0;
    virtual uint32_t GetJedecId() const = 0;
    virtual uint32_t GetCapacityBytes() const = 0;

    virtual esp_err_t Read(uint32_t addr, void *dst, size_t len) = 0;
    virtual esp_err_t Write(uint32_t addr, const void *src, size_t len) = 0;
    virtual esp_err_t WriteWithErase(uint32_t addr, const void *src, size_t len) = 0;
    virtual esp_err_t EraseRange(uint32_t addr, size_t len) = 0;
    virtual esp_err_t EraseSector(uint32_t addr) = 0;
    virtual esp_err_t EraseChip() = 0;
};

class NoExternalFlash : public ExternalFlash {
public:
    bool IsReady() const override { return false; }
    uint32_t GetJedecId() const override { return 0; }
    uint32_t GetCapacityBytes() const override { return 0; }

    esp_err_t Read(uint32_t, void *, size_t) override { return ESP_ERR_NOT_SUPPORTED; }
    esp_err_t Write(uint32_t, const void *, size_t) override { return ESP_ERR_NOT_SUPPORTED; }
    esp_err_t WriteWithErase(uint32_t, const void *, size_t) override { return ESP_ERR_NOT_SUPPORTED; }
    esp_err_t EraseRange(uint32_t, size_t) override { return ESP_ERR_NOT_SUPPORTED; }
    esp_err_t EraseSector(uint32_t) override { return ESP_ERR_NOT_SUPPORTED; }
    esp_err_t EraseChip() override { return ESP_ERR_NOT_SUPPORTED; }
};

#endif // __EXTERNAL_FLASH_H__
