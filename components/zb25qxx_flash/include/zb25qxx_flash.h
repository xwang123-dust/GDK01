#ifndef ZB25QXX_FLASH_H_
#define ZB25QXX_FLASH_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "driver/spi_common.h"
#include "esp_err.h"
#include "esp_flash.h"
#include "esp_flash_spi_init.h"
#include "esp_partition.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ZB25QXX_DEFAULT_SECTOR_SIZE (4096)
#define ZB25QXX_DEFAULT_PAGE_SIZE   (256)

#define ZB25Q64  (0x5E16)
#define ZB25Q128 (0x5E17)
#define ZB25Q256 (0x5E18)

typedef struct zb25qxx_flash zb25qxx_flash_t;

typedef struct {
    spi_host_device_t host_id;
    spi_bus_config_t bus_config;
    bool bus_already_initialized;

    int cs_io_num;
    int cs_id;
    int freq_mhz;
    esp_flash_io_mode_t io_mode;
    int input_delay_ns;
    spi_clock_source_t clock_source;

    bool register_as_partition;
    const char *partition_label;
    size_t partition_offset;
    size_t partition_size;
    esp_partition_type_t partition_type;
    esp_partition_subtype_t partition_subtype;
} zb25qxx_flash_config_t;

typedef struct {
    uint32_t jedec_id;
    uint8_t manufacturer_id;
    uint16_t model_id;
    uint32_t capacity_bytes;
    uint32_t sector_size;
    uint32_t page_size;
} zb25qxx_flash_info_t;

void zb25qxx_flash_default_config(zb25qxx_flash_config_t *cfg);

esp_err_t zb25qxx_flash_new(const zb25qxx_flash_config_t *cfg, zb25qxx_flash_t **out_handle);
void zb25qxx_flash_delete(zb25qxx_flash_t *handle);

esp_err_t zb25qxx_flash_get_info(zb25qxx_flash_t *handle, zb25qxx_flash_info_t *out_info);
esp_err_t zb25qxx_flash_read_id(zb25qxx_flash_t *handle, uint16_t *out_id);
esp_err_t zb25qxx_flash_read_jedec_id(zb25qxx_flash_t *handle, uint32_t *out_jedec_id);
esp_err_t zb25qxx_flash_read_status_reg(zb25qxx_flash_t *handle, uint8_t regno, uint8_t *out_status);
esp_err_t zb25qxx_flash_write_status_reg(zb25qxx_flash_t *handle, uint8_t regno, uint8_t status);
esp_err_t zb25qxx_flash_write_enable(zb25qxx_flash_t *handle);
esp_err_t zb25qxx_flash_write_disable(zb25qxx_flash_t *handle);
esp_err_t zb25qxx_flash_wait_busy(zb25qxx_flash_t *handle, uint32_t timeout_us);

esp_err_t zb25qxx_flash_read(zb25qxx_flash_t *handle, uint32_t addr, void *dst, size_t len);
esp_err_t zb25qxx_flash_write(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len);
esp_err_t zb25qxx_flash_write_page(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len);
esp_err_t zb25qxx_flash_write_nocheck(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len);
esp_err_t zb25qxx_flash_erase_range(zb25qxx_flash_t *handle, uint32_t addr, size_t len);
esp_err_t zb25qxx_flash_erase_sector(zb25qxx_flash_t *handle, uint32_t addr);
esp_err_t zb25qxx_flash_erase_chip(zb25qxx_flash_t *handle);

esp_err_t zb25qxx_flash_write_with_erase(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len);

/**
 * @brief Enable/disable array write protection using status register block-protect bits.
 *
 * This uses SR1.BP[2:0] + SR2.CMP to switch between full-array protect/unprotect
 * while preserving unrelated status bits (e.g. QE/SRP).
 */
esp_err_t zb25qxx_flash_set_write_protect(zb25qxx_flash_t *handle, bool enable);

/**
 * @brief Query whether array write protection is currently enabled.
 */
esp_err_t zb25qxx_flash_get_write_protect(zb25qxx_flash_t *handle, bool *out_enabled);

const esp_partition_t *zb25qxx_flash_partition(const zb25qxx_flash_t *handle);
esp_flash_t *zb25qxx_flash_chip(const zb25qxx_flash_t *handle);

#ifdef __cplusplus
}
#endif

#endif
