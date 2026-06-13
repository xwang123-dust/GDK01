#include "zb25qxx_flash.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/spi_flash_types.h"

#define TAG "ZB25QXX_FLASH"

#define ZB25X_READ_STATUS_REGISTER1            (0x05)
#define ZB25X_READ_STATUS_REGISTER2            (0x35)
#define ZB25X_READ_STATUS_REGISTER3            (0x15)
#define ZB25X_WRITE_ENABLE                     (0x06)
#define ZB25X_WRITE_DISABLE                    (0x04)
#define ZB25X_WRITE_STATUS_REGISTER1           (0x01)
#define ZB25X_WRITE_STATUS_REGISTER2           (0x31)
#define ZB25X_WRITE_STATUS_REGISTER3           (0x11)
#define ZB25X_READ_MANUFACTURER_DEVICE_ID      (0x90)

#define ZB25QXX_BUSY_WAIT_POLL_US             (200)
#define ZB25QXX_BUSY_WAIT_TIMEOUT_US_DEFAULT  (2000000)

#define ZB25QXX_SR1_BP_MASK                   (0x1CU) /* BP2..BP0 */
#define ZB25QXX_SR1_BP_ALL_PROTECT            (0x1CU)
#define ZB25QXX_SR2_CMP_MASK                  (0x40U)

struct zb25qxx_flash {
    esp_flash_t *chip;
    spi_host_device_t host_id;
    bool owns_bus;
    bool partition_registered;
    const esp_partition_t *partition;
    uint32_t jedec_id;
    uint32_t capacity_bytes;
    uint32_t sector_size;
    uint32_t page_size;
    uint8_t *sector_buf;
    SemaphoreHandle_t lock;
};

static bool zb25qxx_check_range(const zb25qxx_flash_t *h, uint32_t addr, size_t len)
{
    if (h == NULL) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    if (addr >= h->capacity_bytes) {
        return false;
    }
    return len <= (h->capacity_bytes - addr);
}

static bool zb25qxx_is_spi_mode(esp_flash_io_mode_t mode)
{
    return (mode == SPI_FLASH_SLOWRD) || (mode == SPI_FLASH_FASTRD);
}

static esp_err_t zb25qxx_lock(zb25qxx_flash_t *h)
{
    if (h == NULL || h->lock == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->lock, portMAX_DELAY) != pdTRUE) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void zb25qxx_unlock(zb25qxx_flash_t *h)
{
    if (h != NULL && h->lock != NULL) {
        xSemaphoreGive(h->lock);
    }
}

static esp_err_t zb25qxx_common_command_locked(zb25qxx_flash_t *h, spi_flash_trans_t *trans)
{
    if (h == NULL || h->chip == NULL || trans == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (h->chip->host == NULL || h->chip->host->driver == NULL || h->chip->host->driver->common_command == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    esp_err_t ret = ESP_OK;
    if (h->chip->os_func != NULL && h->chip->os_func->start != NULL) {
        ret = h->chip->os_func->start(h->chip->os_func_data, 0);
        if (ret != ESP_OK) {
            return ret;
        }
    }

    ret = h->chip->host->driver->common_command(h->chip->host, trans);

    if (h->chip->os_func != NULL && h->chip->os_func->end != NULL) {
        esp_err_t end_ret = h->chip->os_func->end(h->chip->os_func_data);
        if (ret == ESP_OK) {
            ret = end_ret;
        }
    }

    return ret;
}

static esp_err_t zb25qxx_send_simple_cmd_locked(zb25qxx_flash_t *h, uint8_t command)
{
    spi_flash_trans_t trans = { .command = command };
    return zb25qxx_common_command_locked(h, &trans);
}

static uint8_t zb25qxx_read_status_command(uint8_t regno)
{
    switch (regno) {
        case 1:
            return ZB25X_READ_STATUS_REGISTER1;
        case 2:
            return ZB25X_READ_STATUS_REGISTER2;
        case 3:
            return ZB25X_READ_STATUS_REGISTER3;
        default:
            return 0;
    }
}

static uint8_t zb25qxx_write_status_command(uint8_t regno)
{
    switch (regno) {
        case 1:
            return ZB25X_WRITE_STATUS_REGISTER1;
        case 2:
            return ZB25X_WRITE_STATUS_REGISTER2;
        case 3:
            return ZB25X_WRITE_STATUS_REGISTER3;
        default:
            return 0;
    }
}

static esp_err_t zb25qxx_read_status_locked(zb25qxx_flash_t *handle, uint8_t regno, uint8_t *out_status)
{
    if (out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t cmd = zb25qxx_read_status_command(regno);
    if (cmd == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t rx = 0;
    spi_flash_trans_t trans = {
        .command = cmd,
        .miso_len = 1,
        .miso_data = &rx,
    };

    esp_err_t ret = zb25qxx_common_command_locked(handle, &trans);
    if (ret == ESP_OK) {
        *out_status = rx;
    }
    return ret;
}

static esp_err_t zb25qxx_wait_busy_locked(zb25qxx_flash_t *handle, uint32_t timeout_us)
{
    const uint32_t timeout = (timeout_us == 0) ? ZB25QXX_BUSY_WAIT_TIMEOUT_US_DEFAULT : timeout_us;
    int64_t start_us = esp_timer_get_time();

    while (true) {
        uint8_t sr1 = 0;
        esp_err_t ret = zb25qxx_read_status_locked(handle, 1, &sr1);
        if (ret != ESP_OK) {
            return ret;
        }
        if ((sr1 & 0x01U) == 0) {
            return ESP_OK;
        }
        if ((uint32_t)(esp_timer_get_time() - start_us) >= timeout) {
            return ESP_ERR_TIMEOUT;
        }
        esp_rom_delay_us(ZB25QXX_BUSY_WAIT_POLL_US);
    }
}

static esp_err_t zb25qxx_write_status_locked(zb25qxx_flash_t *handle, uint8_t regno, uint8_t status)
{
    uint8_t cmd = zb25qxx_write_status_command(regno);
    if (cmd == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = zb25qxx_send_simple_cmd_locked(handle, ZB25X_WRITE_ENABLE);
    if (ret != ESP_OK) {
        return ret;
    }

    uint8_t tx = status;
    spi_flash_trans_t trans = {
        .command = cmd,
        .mosi_len = 1,
        .mosi_data = &tx,
    };
    ret = zb25qxx_common_command_locked(handle, &trans);
    if (ret != ESP_OK) {
        return ret;
    }
    return zb25qxx_wait_busy_locked(handle, ZB25QXX_BUSY_WAIT_TIMEOUT_US_DEFAULT);
}

static esp_err_t zb25qxx_write_nocheck_locked(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len)
{
    const uint8_t *input = (const uint8_t *)src;
    uint32_t cur_addr = addr;
    size_t remain = len;

    while (remain > 0) {
        size_t page_remain = handle->page_size - (cur_addr % handle->page_size);
        size_t chunk = (remain < page_remain) ? remain : page_remain;
        esp_err_t ret = esp_flash_write(handle->chip, input, cur_addr, chunk);
        if (ret != ESP_OK) {
            return ret;
        }
        cur_addr += chunk;
        input += chunk;
        remain -= chunk;
    }

    return ESP_OK;
}

void zb25qxx_flash_default_config(zb25qxx_flash_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }

    memset(cfg, 0, sizeof(*cfg));
    cfg->host_id = SPI2_HOST;
    cfg->bus_config.miso_io_num = -1;
    cfg->bus_config.mosi_io_num = -1;
    cfg->bus_config.sclk_io_num = -1;
    cfg->bus_config.quadwp_io_num = -1;
    cfg->bus_config.quadhd_io_num = -1;
    cfg->cs_io_num = -1;
    cfg->cs_id = 0;
    cfg->freq_mhz = 40;
    cfg->io_mode = SPI_FLASH_SLOWRD;
    cfg->input_delay_ns = 0;
    cfg->clock_source = SPI_CLK_SRC_DEFAULT;
    cfg->partition_type = ESP_PARTITION_TYPE_DATA;
    cfg->partition_subtype = ESP_PARTITION_SUBTYPE_DATA_UNDEFINED;
}

esp_err_t zb25qxx_flash_new(const zb25qxx_flash_config_t *cfg, zb25qxx_flash_t **out_handle)
{
    if (cfg == NULL || out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->cs_io_num < 0) {
        ESP_LOGE(TAG, "invalid cs_io_num=%d", cfg->cs_io_num);
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_is_spi_mode(cfg->io_mode)) {
        ESP_LOGE(TAG, "io_mode=%d not supported on SPI-only board, use SPI_FLASH_SLOWRD/SPI_FLASH_FASTRD", cfg->io_mode);
        return ESP_ERR_INVALID_ARG;
    }

    *out_handle = NULL;

    zb25qxx_flash_t *h = (zb25qxx_flash_t *)calloc(1, sizeof(zb25qxx_flash_t));
    if (h == NULL) {
        return ESP_ERR_NO_MEM;
    }
    h->host_id = cfg->host_id;
    h->sector_size = ZB25QXX_DEFAULT_SECTOR_SIZE;
    h->page_size = ZB25QXX_DEFAULT_PAGE_SIZE;
    h->sector_buf = (uint8_t *)malloc(h->sector_size);
    if (h->sector_buf == NULL) {
        free(h);
        return ESP_ERR_NO_MEM;
    }
    h->lock = xSemaphoreCreateMutex();
    if (h->lock == NULL) {
        free(h->sector_buf);
        free(h);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t ret = ESP_OK;
    if (!cfg->bus_already_initialized) {
        ret = spi_bus_initialize(cfg->host_id, &cfg->bus_config, SPI_DMA_CH_AUTO);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
            zb25qxx_flash_delete(h);
            return ret;
        }
        h->owns_bus = true;
    }

    esp_flash_spi_device_config_t flash_cfg = {
        .host_id = cfg->host_id,
        .cs_io_num = cfg->cs_io_num,
        .io_mode = cfg->io_mode,
        .speed = ESP_FLASH_40MHZ,
        .input_delay_ns = cfg->input_delay_ns,
        .cs_id = cfg->cs_id,
        .freq_mhz = cfg->freq_mhz,
        .clock_source = cfg->clock_source,
    };

    ret = spi_bus_add_flash_device(&h->chip, &flash_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_flash_device failed: %s", esp_err_to_name(ret));
        zb25qxx_flash_delete(h);
        return ret;
    }

    ret = esp_flash_init(h->chip);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_flash_init failed: %s", esp_err_to_name(ret));
        zb25qxx_flash_delete(h);
        return ret;
    }

    ret = esp_flash_read_id(h->chip, &h->jedec_id);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_flash_read_id failed: %s", esp_err_to_name(ret));
        zb25qxx_flash_delete(h);
        return ret;
    }

    ret = esp_flash_get_size(h->chip, &h->capacity_bytes);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_flash_get_size failed: %s", esp_err_to_name(ret));
        zb25qxx_flash_delete(h);
        return ret;
    }

    ESP_LOGI(TAG, "flash JEDEC=0x%08" PRIx32 " size=%" PRIu32 " bytes mode=%d", h->jedec_id, h->capacity_bytes, (int)cfg->io_mode);

    if (cfg->register_as_partition) {
        size_t part_size = cfg->partition_size;
        if (part_size == 0) {
            if (cfg->partition_offset >= h->capacity_bytes) {
                ESP_LOGE(TAG, "partition_offset out of range");
                zb25qxx_flash_delete(h);
                return ESP_ERR_INVALID_ARG;
            }
            part_size = h->capacity_bytes - cfg->partition_offset;
        }

        const char *label = cfg->partition_label ? cfg->partition_label : "zb25qxx_ext";
        ret = esp_partition_register_external(h->chip,
                                              cfg->partition_offset,
                                              part_size,
                                              label,
                                              cfg->partition_type,
                                              cfg->partition_subtype,
                                              &h->partition);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "esp_partition_register_external failed: %s", esp_err_to_name(ret));
            zb25qxx_flash_delete(h);
            return ret;
        }
        h->partition_registered = true;
        ESP_LOGI(TAG, "registered partition '%s' offset=0x%08x size=0x%08x",
                 label, (unsigned int)cfg->partition_offset, (unsigned int)part_size);
    }

    *out_handle = h;
    return ESP_OK;
}

void zb25qxx_flash_delete(zb25qxx_flash_t *handle)
{
    if (handle == NULL) {
        return;
    }
    if (handle->partition_registered && handle->partition != NULL) {
        esp_partition_deregister_external(handle->partition);
        handle->partition = NULL;
        handle->partition_registered = false;
    }
    if (handle->chip != NULL) {
        spi_bus_remove_flash_device(handle->chip);
        handle->chip = NULL;
    }
    if (handle->owns_bus) {
        spi_bus_free(handle->host_id);
        handle->owns_bus = false;
    }
    if (handle->lock != NULL) {
        vSemaphoreDelete(handle->lock);
        handle->lock = NULL;
    }
    if (handle->sector_buf != NULL) {
        free(handle->sector_buf);
        handle->sector_buf = NULL;
    }
    free(handle);
}

esp_err_t zb25qxx_flash_get_info(zb25qxx_flash_t *handle, zb25qxx_flash_info_t *out_info)
{
    if (handle == NULL || out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    out_info->jedec_id = handle->jedec_id;
    out_info->manufacturer_id = (uint8_t)((handle->jedec_id >> 16) & 0xFF);
    out_info->model_id = (uint16_t)(handle->jedec_id & 0xFFFF);
    out_info->capacity_bytes = handle->capacity_bytes;
    out_info->sector_size = handle->sector_size;
    out_info->page_size = handle->page_size;
    return ESP_OK;
}

esp_err_t zb25qxx_flash_read_id(zb25qxx_flash_t *handle, uint16_t *out_id)
{
    if (handle == NULL || out_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }

    uint8_t rx[2] = {0};
    spi_flash_trans_t trans = {
        .command = ZB25X_READ_MANUFACTURER_DEVICE_ID,
        .address = 0,
        .address_bitlen = 24,
        .miso_len = sizeof(rx),
        .miso_data = rx,
    };
    ret = zb25qxx_common_command_locked(handle, &trans);
    if (ret == ESP_OK) {
        *out_id = ((uint16_t)rx[0] << 8) | rx[1];
    }

    zb25qxx_unlock(handle);
    return ret;
}

esp_err_t zb25qxx_flash_read_jedec_id(zb25qxx_flash_t *handle, uint32_t *out_jedec_id)
{
    if (handle == NULL || out_jedec_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_jedec_id = handle->jedec_id;
    return ESP_OK;
}

esp_err_t zb25qxx_flash_read_status_reg(zb25qxx_flash_t *handle, uint8_t regno, uint8_t *out_status)
{
    if (handle == NULL || out_status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = zb25qxx_read_status_locked(handle, regno, out_status);
    zb25qxx_unlock(handle);
    return ret;
}

esp_err_t zb25qxx_flash_write_status_reg(zb25qxx_flash_t *handle, uint8_t regno, uint8_t status)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = zb25qxx_write_status_locked(handle, regno, status);
    zb25qxx_unlock(handle);
    return ret;
}

esp_err_t zb25qxx_flash_write_enable(zb25qxx_flash_t *handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = zb25qxx_send_simple_cmd_locked(handle, ZB25X_WRITE_ENABLE);
    zb25qxx_unlock(handle);
    return ret;
}

esp_err_t zb25qxx_flash_write_disable(zb25qxx_flash_t *handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = zb25qxx_send_simple_cmd_locked(handle, ZB25X_WRITE_DISABLE);
    zb25qxx_unlock(handle);
    return ret;
}

esp_err_t zb25qxx_flash_wait_busy(zb25qxx_flash_t *handle, uint32_t timeout_us)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = zb25qxx_wait_busy_locked(handle, timeout_us);
    zb25qxx_unlock(handle);
    return ret;
}

esp_err_t zb25qxx_flash_read(zb25qxx_flash_t *handle, uint32_t addr, void *dst, size_t len)
{
    if (handle == NULL || dst == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_check_range(handle, addr, len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (len == 0) {
        return ESP_OK;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret == ESP_OK) {
        ret = esp_flash_read(handle->chip, dst, addr, len);
        zb25qxx_unlock(handle);
    }
    return ret;
}

esp_err_t zb25qxx_flash_write_page(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len)
{
    if (handle == NULL || src == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_check_range(handle, addr, len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (len == 0) {
        return ESP_OK;
    }
    if (len > handle->page_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint32_t page_off = addr % handle->page_size;
    if ((page_off + len) > handle->page_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret == ESP_OK) {
        ret = esp_flash_write(handle->chip, src, addr, len);
        zb25qxx_unlock(handle);
    }
    return ret;
}

esp_err_t zb25qxx_flash_write_nocheck(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len)
{
    if (handle == NULL || src == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_check_range(handle, addr, len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (len == 0) {
        return ESP_OK;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret == ESP_OK) {
        ret = zb25qxx_write_nocheck_locked(handle, addr, src, len);
        zb25qxx_unlock(handle);
    }
    return ret;
}

esp_err_t zb25qxx_flash_write(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len)
{
    if (handle == NULL || src == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_check_range(handle, addr, len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (len == 0) {
        return ESP_OK;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret == ESP_OK) {
        ret = esp_flash_write(handle->chip, src, addr, len);
        zb25qxx_unlock(handle);
    }
    return ret;
}

esp_err_t zb25qxx_flash_erase_range(zb25qxx_flash_t *handle, uint32_t addr, size_t len)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_check_range(handle, addr, len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (len == 0) {
        return ESP_OK;
    }
    if ((addr % handle->sector_size) != 0 || (len % handle->sector_size) != 0) {
        ESP_LOGE(TAG, "erase addr/len must align to sector(%" PRIu32 ")", handle->sector_size);
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret == ESP_OK) {
        ret = esp_flash_erase_region(handle->chip, addr, len);
        zb25qxx_unlock(handle);
    }
    return ret;
}

esp_err_t zb25qxx_flash_erase_sector(zb25qxx_flash_t *handle, uint32_t addr)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((addr % handle->sector_size) != 0) {
        ESP_LOGE(TAG, "sector erase addr must align to %" PRIu32, handle->sector_size);
        return ESP_ERR_INVALID_ARG;
    }
    return zb25qxx_flash_erase_range(handle, addr, handle->sector_size);
}

esp_err_t zb25qxx_flash_erase_chip(zb25qxx_flash_t *handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = zb25qxx_lock(handle);
    if (ret == ESP_OK) {
        ret = esp_flash_erase_chip(handle->chip);
        zb25qxx_unlock(handle);
    }
    return ret;
}

esp_err_t zb25qxx_flash_write_with_erase(zb25qxx_flash_t *handle, uint32_t addr, const void *src, size_t len)
{
    if (handle == NULL || src == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!zb25qxx_check_range(handle, addr, len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (len == 0) {
        return ESP_OK;
    }

    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }

    const uint8_t *input = (const uint8_t *)src;
    uint32_t cur_addr = addr;
    size_t remain = len;

    while (remain > 0) {
        uint32_t sector_start = (cur_addr / handle->sector_size) * handle->sector_size;
        uint32_t sector_off = cur_addr - sector_start;
        size_t chunk = handle->sector_size - sector_off;
        if (chunk > remain) {
            chunk = remain;
        }

        ret = esp_flash_read(handle->chip, handle->sector_buf, sector_start, handle->sector_size);
        if (ret != ESP_OK) {
            break;
        }

        bool need_erase = false;
        for (size_t i = 0; i < chunk; ++i) {
            uint8_t old_v = handle->sector_buf[sector_off + i];
            uint8_t new_v = input[i];
            if (((~old_v) & new_v) != 0) {
                need_erase = true;
                break;
            }
        }

        if (need_erase) {
            memcpy(handle->sector_buf + sector_off, input, chunk);
            ret = esp_flash_erase_region(handle->chip, sector_start, handle->sector_size);
            if (ret != ESP_OK) {
                break;
            }
            ret = esp_flash_write(handle->chip, handle->sector_buf, sector_start, handle->sector_size);
            if (ret != ESP_OK) {
                break;
            }
        } else {
            ret = zb25qxx_write_nocheck_locked(handle, cur_addr, input, chunk);
            if (ret != ESP_OK) {
                break;
            }
        }

        cur_addr += chunk;
        input += chunk;
        remain -= chunk;
    }

    zb25qxx_unlock(handle);
    return ret;
}

const esp_partition_t *zb25qxx_flash_partition(const zb25qxx_flash_t *handle)
{
    return (handle == NULL) ? NULL : handle->partition;
}

esp_flash_t *zb25qxx_flash_chip(const zb25qxx_flash_t *handle)
{
    return (handle == NULL) ? NULL : handle->chip;
}

esp_err_t zb25qxx_flash_set_write_protect(zb25qxx_flash_t *handle, bool enable)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }

    uint8_t sr1 = 0;
    uint8_t sr2 = 0;
    ret = zb25qxx_read_status_locked(handle, 1, &sr1);
    if (ret == ESP_OK) {
        ret = zb25qxx_read_status_locked(handle, 2, &sr2);
    }
    if (ret != ESP_OK) {
        zb25qxx_unlock(handle);
        return ret;
    }

    uint8_t new_sr1 = (uint8_t)(sr1 & ~ZB25QXX_SR1_BP_MASK);
    uint8_t new_sr2 = (uint8_t)(sr2 & ~ZB25QXX_SR2_CMP_MASK);
    if (enable) {
        new_sr1 = (uint8_t)(new_sr1 | ZB25QXX_SR1_BP_ALL_PROTECT);
    }

    if (new_sr1 != sr1) {
        ret = zb25qxx_write_status_locked(handle, 1, new_sr1);
        if (ret != ESP_OK) {
            zb25qxx_unlock(handle);
            return ret;
        }
    }
    if (new_sr2 != sr2) {
        ret = zb25qxx_write_status_locked(handle, 2, new_sr2);
        if (ret != ESP_OK) {
            zb25qxx_unlock(handle);
            return ret;
        }
    }

    uint8_t verify_sr1 = 0;
    uint8_t verify_sr2 = 0;
    ret = zb25qxx_read_status_locked(handle, 1, &verify_sr1);
    if (ret == ESP_OK) {
        ret = zb25qxx_read_status_locked(handle, 2, &verify_sr2);
    }
    zb25qxx_unlock(handle);
    if (ret != ESP_OK) {
        return ret;
    }

    bool enabled_now = ((verify_sr1 & ZB25QXX_SR1_BP_MASK) != 0) || ((verify_sr2 & ZB25QXX_SR2_CMP_MASK) != 0);
    if (enabled_now != enable) {
        ESP_LOGE(TAG, "set write protect mismatch: expect=%d got=%d (sr1=0x%02x sr2=0x%02x)",
                 enable, enabled_now, verify_sr1, verify_sr2);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "write protect %s (sr1:0x%02x->0x%02x sr2:0x%02x->0x%02x)",
             enable ? "enabled" : "disabled", sr1, verify_sr1, sr2, verify_sr2);
    return ESP_OK;
}

esp_err_t zb25qxx_flash_get_write_protect(zb25qxx_flash_t *handle, bool *out_enabled)
{
    if (handle == NULL || out_enabled == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = zb25qxx_lock(handle);
    if (ret != ESP_OK) {
        return ret;
    }

    uint8_t sr1 = 0;
    uint8_t sr2 = 0;
    ret = zb25qxx_read_status_locked(handle, 1, &sr1);
    if (ret == ESP_OK) {
        ret = zb25qxx_read_status_locked(handle, 2, &sr2);
    }
    zb25qxx_unlock(handle);
    if (ret != ESP_OK) {
        return ret;
    }

    *out_enabled = ((sr1 & ZB25QXX_SR1_BP_MASK) != 0) || ((sr2 & ZB25QXX_SR2_CMP_MASK) != 0);
    return ESP_OK;
}
