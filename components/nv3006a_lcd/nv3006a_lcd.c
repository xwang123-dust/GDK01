/*
 * SPDX-FileCopyrightText: 2021-2023 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <sys/cdefs.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_commands.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_check.h"

#include "nv3006a_lcd.h"

static const char *TAG = "nv3006a";
static const uint8_t kQspiCmdCodeDefault = 0x02;
static const uint8_t kQspiColorCodeDefault = 0x32;
static const uint16_t kPowerOnDelayDefaultMs = 10;
static const uint16_t kPowerOffDelayDefaultMs = 120;

static esp_err_t panel_nv3006a_del(esp_lcd_panel_t *panel);
static esp_err_t panel_nv3006a_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_nv3006a_init(esp_lcd_panel_t *panel);
static esp_err_t panel_nv3006a_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end, const void *color_data);
static esp_err_t panel_nv3006a_invert_color(esp_lcd_panel_t *panel, bool invert_color_data);
static esp_err_t panel_nv3006a_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_nv3006a_swap_xy(esp_lcd_panel_t *panel, bool swap_axes);
static esp_err_t panel_nv3006a_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_nv3006a_disp_on_off(esp_lcd_panel_t *panel, bool off);

typedef struct
{
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t fb_bits_per_pixel;
    uint8_t madctl_val; // save current value of LCD_CMD_MADCTL register
    uint8_t colmod_val; // save current value of LCD_CMD_COLMOD register
    const nv3006a_lcd_init_cmd_t *init_cmds;
    uint16_t init_cmds_size;
    bool use_qspi_interface;
    uint8_t qspi_cmd_code;
    uint8_t qspi_color_code;
    esp_err_t (*cs_ctrl_cb)(bool active, void *user_ctx);
    void *cs_user_ctx;
    esp_err_t (*power_ctrl_cb)(bool on, void *user_ctx);
    void *power_user_ctx;
    uint16_t power_on_delay_ms;
    uint16_t power_off_delay_ms;
    bool power_enabled;
    bool in_sleep_mode;
} nv3006a_panel_t;

static esp_err_t panel_nv3006a_send_init_sequence(nv3006a_panel_t *nv3006a);
static esp_err_t panel_nv3006a_enter_sleep(nv3006a_panel_t *nv3006a);
static esp_err_t panel_nv3006a_set_power(nv3006a_panel_t *nv3006a, bool on);
static esp_err_t panel_nv3006a_set_cs(nv3006a_panel_t *nv3006a, bool active);
static esp_err_t panel_nv3006a_io_tx_param(nv3006a_panel_t *nv3006a, uint8_t cmd, const void *param, size_t param_size);
static esp_err_t panel_nv3006a_io_tx_color(nv3006a_panel_t *nv3006a, uint8_t cmd, const void *color, size_t color_size);
static esp_err_t panel_nv3006a_io_drain(esp_lcd_panel_io_handle_t io);

esp_err_t esp_lcd_new_panel_nv3006a(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *panel_dev_config, esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = ESP_OK;
    nv3006a_panel_t *nv3006a = NULL;
    gpio_config_t io_conf = {0};

    ESP_GOTO_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");
    nv3006a = (nv3006a_panel_t *)calloc(1, sizeof(nv3006a_panel_t));
    ESP_GOTO_ON_FALSE(nv3006a, ESP_ERR_NO_MEM, err, TAG, "no mem for nv3006a panel");

    if (panel_dev_config->reset_gpio_num >= 0)
    {
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pin_bit_mask = 1ULL << panel_dev_config->reset_gpio_num;
        ESP_GOTO_ON_ERROR(gpio_config(&io_conf), err, TAG, "configure GPIO for RST line failed");
    }

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
    switch (panel_dev_config->color_space)
    {
    case ESP_LCD_COLOR_SPACE_RGB:
        nv3006a->madctl_val = 0;
        break;
    case ESP_LCD_COLOR_SPACE_BGR:
        nv3006a->madctl_val |= LCD_CMD_BGR_BIT;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported color space");
        break;
    }
#else
    switch (panel_dev_config->rgb_endian)
    {
    case LCD_RGB_ENDIAN_RGB:
        nv3006a->madctl_val = 0;
        break;
    case LCD_RGB_ENDIAN_BGR:
        nv3006a->madctl_val |= LCD_CMD_BGR_BIT;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported rgb endian");
        break;
    }
#endif

    switch (panel_dev_config->bits_per_pixel)
    {
    case 16: // RGB565
        nv3006a->colmod_val = 0x55;
        nv3006a->fb_bits_per_pixel = 16;
        break;
    case 18: // RGB666
        nv3006a->colmod_val = 0x66;
        // each color component (R/G/B) should occupy the 6 high bits of a byte, which means 3 full bytes are required for a pixel
        nv3006a->fb_bits_per_pixel = 24;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported pixel width");
        break;
    }

    nv3006a->io = io;
    nv3006a->reset_gpio_num = panel_dev_config->reset_gpio_num;
    nv3006a->reset_level = panel_dev_config->flags.reset_active_high;
    nv3006a->qspi_cmd_code = kQspiCmdCodeDefault;
    nv3006a->qspi_color_code = kQspiColorCodeDefault;
    nv3006a->power_on_delay_ms = kPowerOnDelayDefaultMs;
    nv3006a->power_off_delay_ms = kPowerOffDelayDefaultMs;
    if (panel_dev_config->vendor_config) {
        const nv3006a_vendor_config_t *vendor_cfg = (const nv3006a_vendor_config_t *)panel_dev_config->vendor_config;
        nv3006a->init_cmds = vendor_cfg->init_cmds;
        nv3006a->init_cmds_size = vendor_cfg->init_cmds_size;
        nv3006a->use_qspi_interface = (vendor_cfg->flags.use_qspi_interface != 0);
        if (vendor_cfg->qspi_cmd_code != 0) {
            nv3006a->qspi_cmd_code = vendor_cfg->qspi_cmd_code;
        }
        if (vendor_cfg->qspi_color_code != 0) {
            nv3006a->qspi_color_code = vendor_cfg->qspi_color_code;
        }
        nv3006a->cs_ctrl_cb = vendor_cfg->cs_ctrl;
        nv3006a->cs_user_ctx = vendor_cfg->cs_user_ctx;
        nv3006a->power_ctrl_cb = vendor_cfg->power_ctrl;
        nv3006a->power_user_ctx = vendor_cfg->power_user_ctx;
        if (vendor_cfg->power_on_delay_ms != 0) {
            nv3006a->power_on_delay_ms = vendor_cfg->power_on_delay_ms;
        }
        if (vendor_cfg->power_off_delay_ms != 0) {
            nv3006a->power_off_delay_ms = vendor_cfg->power_off_delay_ms;
        }
    }
    nv3006a->base.del = panel_nv3006a_del;
    nv3006a->base.reset = panel_nv3006a_reset;
    nv3006a->base.init = panel_nv3006a_init;
    nv3006a->base.draw_bitmap = panel_nv3006a_draw_bitmap;
    nv3006a->base.invert_color = panel_nv3006a_invert_color;
    nv3006a->base.set_gap = panel_nv3006a_set_gap;
    nv3006a->base.mirror = panel_nv3006a_mirror;
    nv3006a->base.swap_xy = panel_nv3006a_swap_xy;
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
    nv3006a->base.disp_off = panel_nv3006a_disp_on_off;
#else
    nv3006a->base.disp_on_off = panel_nv3006a_disp_on_off;
#endif
    *ret_panel = &(nv3006a->base);
    ESP_LOGD(TAG, "new nv3006a panel @%p", nv3006a);

    ESP_LOGI(TAG, "LCD panel create success");

    return ESP_OK;

err:
    if (nv3006a)
    {
        if (panel_dev_config->reset_gpio_num >= 0)
        {
            gpio_reset_pin(panel_dev_config->reset_gpio_num);
        }
        free(nv3006a);
    }
    return ret;
}

static esp_err_t panel_nv3006a_del(esp_lcd_panel_t *panel)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    (void)panel_nv3006a_set_power(nv3006a, false);

    if (nv3006a->reset_gpio_num >= 0)
    {
        gpio_reset_pin(nv3006a->reset_gpio_num);
    }
    ESP_LOGD(TAG, "del nv3006a panel @%p", nv3006a);
    free(nv3006a);
    return ESP_OK;
}

static esp_err_t panel_nv3006a_reset(esp_lcd_panel_t *panel)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    ESP_RETURN_ON_ERROR(panel_nv3006a_set_power(nv3006a, true), TAG, "set panel power on failed");

    // perform hardware reset
    if (nv3006a->reset_gpio_num >= 0)
    {
        gpio_set_level(nv3006a->reset_gpio_num, nv3006a->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(nv3006a->reset_gpio_num, !nv3006a->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    else
    { // perform software reset
        ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_SWRESET, NULL, 0), TAG, "send command failed");
        vTaskDelay(pdMS_TO_TICKS(20)); // spec, wait at least 5ms before sending new command
    }

    return ESP_OK;
}

#if 1
static const nv3006a_lcd_init_cmd_t vendor_specific_init_default[] = {
    // Parsed from NV3006A+truly1.09(240X240)-20241128-for联睿微48hz.txt
    {0xff, (uint8_t[]){0xa5}, 1, 0},
    {0x9a, (uint8_t[]){0x28}, 1, 0},
    {0x9b, (uint8_t[]){0x28}, 1, 0},
    {0x9c, (uint8_t[]){0xb0}, 1, 0},
    {0x9d, (uint8_t[]){0x16}, 1, 0},
    {0x9e, (uint8_t[]){0xc2}, 1, 0},
    {0x84, (uint8_t[]){0xc0}, 1, 0},
    {0x83, (uint8_t[]){0x4f}, 1, 0},
    {0x85, (uint8_t[]){0x40}, 1, 0},
    {0x8f, (uint8_t[]){0x33, 0x04}, 2, 0},
    {0x50, (uint8_t[]){0x02}, 1, 0},
    {0x52, (uint8_t[]){0x78}, 1, 0},
    {0x53, (uint8_t[]){0x04}, 1, 0},
    {0x54, (uint8_t[]){0x04}, 1, 0},
    {0x55, (uint8_t[]){0x68}, 1, 0},
    {0x56, (uint8_t[]){0x68}, 1, 0},
    {0x59, (uint8_t[]){0x11}, 1, 0},
    {0x6e, (uint8_t[]){0x0f}, 1, 0},
    {0x7e, (uint8_t[]){0x0f}, 1, 0},
    {0x60, (uint8_t[]){0x03}, 1, 0},
    {0x70, (uint8_t[]){0x0a}, 1, 0},
    {0x6d, (uint8_t[]){0x34}, 1, 0},
    {0x7d, (uint8_t[]){0x34}, 1, 0},
    {0x61, (uint8_t[]){0x0c}, 1, 0},
    {0x71, (uint8_t[]){0x0c}, 1, 0},
    {0x6c, (uint8_t[]){0x2f}, 1, 0},
    {0x7c, (uint8_t[]){0x2f}, 1, 0},
    {0x62, (uint8_t[]){0x11}, 1, 0},
    {0x72, (uint8_t[]){0x11}, 1, 0},
    {0x66, (uint8_t[]){0x34}, 1, 0},
    {0x76, (uint8_t[]){0x3a}, 1, 0},
    {0x68, (uint8_t[]){0x48}, 1, 0},
    {0x78, (uint8_t[]){0x4f}, 1, 0},
    {0x6b, (uint8_t[]){0x0f}, 1, 0},
    {0x7b, (uint8_t[]){0x1b}, 1, 0},
    {0x63, (uint8_t[]){0x0b}, 1, 0},
    {0x73, (uint8_t[]){0x0b}, 1, 0},
    {0x6a, (uint8_t[]){0x13}, 1, 0},
    {0x7a, (uint8_t[]){0x16}, 1, 0},
    {0x64, (uint8_t[]){0x0b}, 1, 0},
    {0x74, (uint8_t[]){0x0b}, 1, 0},
    {0x69, (uint8_t[]){0x03}, 1, 0},
    {0x79, (uint8_t[]){0x0f}, 1, 0},
    {0x65, (uint8_t[]){0x07}, 1, 0},
    {0x75, (uint8_t[]){0x0a}, 1, 0},
    {0x67, (uint8_t[]){0x12}, 1, 0},
    {0x77, (uint8_t[]){0x65}, 1, 0},
    {0x6f, (uint8_t[]){0x00}, 1, 0},
    {0x7f, (uint8_t[]){0x00}, 1, 0},
    {0xa0, (uint8_t[]){0x2a, 0x24, 0x00}, 3, 0},
    {0xa1, (uint8_t[]){0x83}, 1, 0},
    {0xa2, (uint8_t[]){0x84}, 1, 0},
    {0xa8, (uint8_t[]){0x34}, 1, 0},
    {0xa9, (uint8_t[]){0x14}, 1, 0},
    {0xaa, (uint8_t[]){0x00}, 1, 0},
    {0xab, (uint8_t[]){0x01, 0xea}, 2, 0},
    {0xac, (uint8_t[]){0x01, 0xee}, 2, 0},
    {0xad, (uint8_t[]){0x01, 0xe9}, 2, 0},
    {0xae, (uint8_t[]){0x01, 0xed}, 2, 0},
    {0xb6, (uint8_t[]){0x32}, 1, 0},
    {0xb7, (uint8_t[]){0x14}, 1, 0},
    {0xb8, (uint8_t[]){0x00}, 1, 0},
    {0xb0, (uint8_t[]){0x04, 0x04, 0x04, 0x03}, 4, 0},
    {0x87, (uint8_t[]){0x0f, 0x01, 0x14}, 3, 0},
    {0xb9, (uint8_t[]){0x82}, 1, 0},
    {0xba, (uint8_t[]){0x83}, 1, 0},
    {0xbb, (uint8_t[]){0x00}, 1, 0},
    {0xbc, (uint8_t[]){0x81}, 1, 0},
    {0xbd, (uint8_t[]){0x02}, 1, 0},
    {0xbe, (uint8_t[]){0x01}, 1, 0},
    {0xbf, (uint8_t[]){0x04}, 1, 0},
    {0xc0, (uint8_t[]){0x03}, 1, 0},
    {0xc4, (uint8_t[]){0x33}, 1, 0},
    {0xc5, (uint8_t[]){0x14}, 1, 0},
    {0xc6, (uint8_t[]){0xe6}, 1, 0},
    {0xc7, (uint8_t[]){0x01}, 1, 0},
    {0xc8, (uint8_t[]){0x11, 0x11}, 2, 0},
    {0xc9, (uint8_t[]){0xe3}, 1, 0},
    {0xca, (uint8_t[]){0xe2}, 1, 0},
    {0xcb, (uint8_t[]){0xe5}, 1, 0},
    {0xcc, (uint8_t[]){0xe4}, 1, 0},
    {0xcd, (uint8_t[]){0x11, 0x11}, 2, 0},
    {0xce, (uint8_t[]){0xe7}, 1, 0},
    {0xcf, (uint8_t[]){0xe6}, 1, 0},
    {0xd0, (uint8_t[]){0xe9}, 1, 0},
    {0xd1, (uint8_t[]){0xe8}, 1, 0},
    {0xe0, (uint8_t[]){0x00}, 1, 0},
    {0xe1, (uint8_t[]){0x03, 0x0a}, 2, 0},
    {0xe2, (uint8_t[]){0x04}, 1, 0},
    {0xe3, (uint8_t[]){0x01}, 1, 0},
    {0xe4, (uint8_t[]){0x0e}, 1, 0},
    {0xe5, (uint8_t[]){0x01}, 1, 0},
    {0xe6, (uint8_t[]){0x19}, 1, 0},
    {0xe7, (uint8_t[]){0x10}, 1, 0},
    {0xe8, (uint8_t[]){0x10}, 1, 0},
    {0xea, (uint8_t[]){0x12}, 1, 0},
    {0xeb, (uint8_t[]){0xf8}, 1, 0},
    {0xec, (uint8_t[]){0x04}, 1, 0},
    {0xed, (uint8_t[]){0x07}, 1, 0},
    {0xee, (uint8_t[]){0x07}, 1, 0},
    {0xef, (uint8_t[]){0x09}, 1, 0},
    {0xf0, (uint8_t[]){0xf8}, 1, 0},
    {0xf1, (uint8_t[]){0x0e}, 1, 0},
    {0xf9, (uint8_t[]){0x57}, 1, 0},
    {0xf2, (uint8_t[]){0x2e, 0x1b, 0x0b, 0x20}, 4, 0},
    {0xe9, (uint8_t[]){0x21}, 1, 0},
    {0xec, (uint8_t[]){0x04}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x44, (uint8_t[]){0x00, 0x01}, 2, 0},
    {0x46, (uint8_t[]){0x11}, 1, 0},
    {0x47, (uint8_t[]){0x00, 0x00, 0x00, 0x01}, 4, 0},
    {0xff, (uint8_t[]){0x00}, 1, 0},
    {0x3a, (uint8_t[]){0x05}, 1, 0},
    {0x11, NULL, 0, 150},
    {0x29, NULL, 0, 50},
};
#else
static const nv3006a_lcd_init_cmd_t vendor_specific_init_default[] = {
    // 根据 Truly1.09 初始化序列整理
    {0xff, (uint8_t []){0xa5}, 1, 0},
    {0x9a, (uint8_t []){0x28}, 1, 0},
    {0x9b, (uint8_t []){0x28}, 1, 0},
    {0x9c, (uint8_t []){0xb0}, 1, 0},
    {0x9d, (uint8_t []){0x16}, 1, 0},
    {0x9e, (uint8_t []){0xc2}, 1, 0},
    {0x84, (uint8_t []){0xc0}, 1, 0},
    {0x83, (uint8_t []){0x4f}, 1, 0},
    {0x85, (uint8_t []){0x40}, 1, 0},
    {0x8f, (uint8_t []){0x33, 0x04}, 2, 0},
    {0x50, (uint8_t []){0x02}, 1, 0},
    {0x52, (uint8_t []){0x78}, 1, 0},
    {0x53, (uint8_t []){0x04}, 1, 0},
    {0x54, (uint8_t []){0x04}, 1, 0},
    {0x55, (uint8_t []){0x41}, 1, 0},
    {0x56, (uint8_t []){0x41}, 1, 0},
    {0x59, (uint8_t []){0x11}, 1, 0},
    {0x6e, (uint8_t []){0x0f}, 1, 0},
    {0x7e, (uint8_t []){0x0f}, 1, 0},
    {0x60, (uint8_t []){0x03}, 1, 0},
    {0x70, (uint8_t []){0x0a}, 1, 0},
    {0x6d, (uint8_t []){0x34}, 1, 0},
    {0x7d, (uint8_t []){0x34}, 1, 0},
    {0x61, (uint8_t []){0x0c}, 1, 0},
    {0x71, (uint8_t []){0x0c}, 1, 0},
    {0x6c, (uint8_t []){0x2f}, 1, 0},
    {0x7c, (uint8_t []){0x2f}, 1, 0},
    {0x62, (uint8_t []){0x11}, 1, 0},
    {0x72, (uint8_t []){0x11}, 1, 0},
    {0x66, (uint8_t []){0x34}, 1, 0},
    {0x76, (uint8_t []){0x3a}, 1, 0},
    {0x68, (uint8_t []){0x48}, 1, 0},
    {0x78, (uint8_t []){0x4f}, 1, 0},
    {0x6b, (uint8_t []){0x0f}, 1, 0},
    {0x7b, (uint8_t []){0x1b}, 1, 0},
    {0x63, (uint8_t []){0x0b}, 1, 0},
    {0x73, (uint8_t []){0x0b}, 1, 0},
    {0x6a, (uint8_t []){0x13}, 1, 0},
    {0x7a, (uint8_t []){0x16}, 1, 0},
    {0x64, (uint8_t []){0x0b}, 1, 0},
    {0x74, (uint8_t []){0x0b}, 1, 0},
    {0x69, (uint8_t []){0x03}, 1, 0},
    {0x79, (uint8_t []){0x0f}, 1, 0},
    {0x65, (uint8_t []){0x07}, 1, 0},
    {0x75, (uint8_t []){0x0a}, 1, 0},
    {0x67, (uint8_t []){0x12}, 1, 0},
    {0x77, (uint8_t []){0x65}, 1, 0},
    {0x6f, (uint8_t []){0x00}, 1, 0},
    {0x7f, (uint8_t []){0x00}, 1, 0},
    {0xa0, (uint8_t []){0x2a, 0x24, 0x00}, 3, 0},
    {0xa1, (uint8_t []){0x83}, 1, 0},
    {0xa2, (uint8_t []){0x84}, 1, 0},
    {0xa8, (uint8_t []){0x34}, 1, 0},
    {0xa9, (uint8_t []){0x14}, 1, 0},
    {0xaa, (uint8_t []){0x00}, 1, 0},
    {0xab, (uint8_t []){0x01, 0xea}, 2, 0},
    {0xac, (uint8_t []){0x01, 0xee}, 2, 0},
    {0xad, (uint8_t []){0x01, 0xe9}, 2, 0},
    {0xae, (uint8_t []){0x01, 0xed}, 2, 0},
    {0xb6, (uint8_t []){0x32}, 1, 0},
    {0xb7, (uint8_t []){0x14}, 1, 0},
    {0xb8, (uint8_t []){0x00}, 1, 0},
    {0xb0, (uint8_t []){0x04, 0x04, 0x04, 0x03}, 4, 0},
    {0x87, (uint8_t []){0x0f, 0x01, 0x14}, 3, 0},
    {0xb9, (uint8_t []){0x82}, 1, 0},
    {0xba, (uint8_t []){0x83}, 1, 0},
    {0xbb, (uint8_t []){0x00}, 1, 0},
    {0xbc, (uint8_t []){0x81}, 1, 0},
    {0xbd, (uint8_t []){0x02}, 1, 0},
    {0xbe, (uint8_t []){0x01}, 1, 0},
    {0xbf, (uint8_t []){0x04}, 1, 0},
    {0xc0, (uint8_t []){0x03}, 1, 0},
    {0xc4, (uint8_t []){0x33}, 1, 0},
    {0xc5, (uint8_t []){0x14}, 1, 0},
    {0xc6, (uint8_t []){0xe6}, 1, 0},
    {0xc7, (uint8_t []){0x01}, 1, 0},
    {0xc8, (uint8_t []){0x11, 0x11}, 2, 0},
    {0xc9, (uint8_t []){0xe3}, 1, 0},
    {0xca, (uint8_t []){0xe2}, 1, 0},
    {0xcb, (uint8_t []){0xe5}, 1, 0},
    {0xcc, (uint8_t []){0xe4}, 1, 0},
    {0xcd, (uint8_t []){0x11, 0x11}, 2, 0},
    {0xce, (uint8_t []){0xe7}, 1, 0},
    {0xcf, (uint8_t []){0xe6}, 1, 0},
    {0xd0, (uint8_t []){0xe9}, 1, 0},
    {0xd1, (uint8_t []){0xe8}, 1, 0},
    {0xe0, (uint8_t []){0x00}, 1, 0},
    {0xe1, (uint8_t []){0x03, 0x0a}, 2, 0},
    {0xe2, (uint8_t []){0x04}, 1, 0},
    {0xe3, (uint8_t []){0x01}, 1, 0},
    {0xe4, (uint8_t []){0x0e}, 1, 0},
    {0xe5, (uint8_t []){0x01}, 1, 0},
    {0xe6, (uint8_t []){0x19}, 1, 0},
    {0xe7, (uint8_t []){0x10}, 1, 0},
    {0xe8, (uint8_t []){0x10}, 1, 0},
    {0xea, (uint8_t []){0x12}, 1, 0},
    {0xeb, (uint8_t []){0xf8}, 1, 0},
    {0xec, (uint8_t []){0x04}, 1, 0},
    {0xed, (uint8_t []){0x07}, 1, 0},
    {0xee, (uint8_t []){0x07}, 1, 0},
    {0xef, (uint8_t []){0x09}, 1, 0},
    {0xf0, (uint8_t []){0xf8}, 1, 0},
    {0xf1, (uint8_t []){0x0e}, 1, 0},
    {0xf9, (uint8_t []){0x57}, 1, 0},
    {0xf2, (uint8_t []){0x2e, 0x1b, 0x0b, 0x20}, 4, 0},
    {0xe9, (uint8_t []){0x21}, 1, 0},
    {0xec, (uint8_t []){0x04}, 1, 0},
    {0x35, (uint8_t []){0x00}, 1, 0},
    {0x44, (uint8_t []){0x00, 0x10}, 2, 0},
    {0x46, (uint8_t []){0x10}, 1, 0},
    {0xff, (uint8_t []){0x00}, 1, 0},
    {0x3a, (uint8_t []){0x05}, 1, 0},
    {0x11, NULL, 0, 150},
    {0x29, NULL, 0, 50},
};
#endif

static esp_err_t panel_nv3006a_set_power(nv3006a_panel_t *nv3006a, bool on)
{
    if (!nv3006a->power_ctrl_cb) {
        nv3006a->power_enabled = on;
        return ESP_OK;
    }
    if (nv3006a->power_enabled == on) {
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(nv3006a->power_ctrl_cb(on, nv3006a->power_user_ctx), TAG, "panel power callback failed");
    vTaskDelay(pdMS_TO_TICKS(on ? nv3006a->power_on_delay_ms : nv3006a->power_off_delay_ms));
    nv3006a->power_enabled = on;
    return ESP_OK;
}

static esp_err_t panel_nv3006a_set_cs(nv3006a_panel_t *nv3006a, bool active)
{
    if (!nv3006a->cs_ctrl_cb) {
        return ESP_OK;
    }
    return nv3006a->cs_ctrl_cb(active, nv3006a->cs_user_ctx);
}

static esp_err_t panel_nv3006a_io_tx_param(nv3006a_panel_t *nv3006a, uint8_t cmd, const void *param, size_t param_size)
{
    ESP_RETURN_ON_ERROR(panel_nv3006a_set_cs(nv3006a, true), TAG, "assert CS failed");
    int lcd_cmd = cmd;
    if (nv3006a->use_qspi_interface) {
        lcd_cmd = (nv3006a->qspi_cmd_code << 24) | (cmd << 8);
    }
    esp_err_t ret = esp_lcd_panel_io_tx_param(nv3006a->io, lcd_cmd, param, param_size);
    esp_err_t cs_ret = panel_nv3006a_set_cs(nv3006a, false);
    if (ret != ESP_OK) {
        return ret;
    }
    return cs_ret;
}

static esp_err_t panel_nv3006a_io_tx_color(nv3006a_panel_t *nv3006a, uint8_t cmd, const void *color, size_t color_size)
{
    ESP_RETURN_ON_ERROR(panel_nv3006a_set_cs(nv3006a, true), TAG, "assert CS failed");
    int lcd_cmd = cmd;
    if (nv3006a->use_qspi_interface) {
        lcd_cmd = (nv3006a->qspi_color_code << 24) | (cmd << 8);
    }
    esp_err_t ret = esp_lcd_panel_io_tx_color(nv3006a->io, lcd_cmd, color, color_size);
    if (ret == ESP_OK && (nv3006a->cs_ctrl_cb != NULL || nv3006a->use_qspi_interface)) {
        // External CS and QSPI panel IO both need an explicit drain here to keep
        // the CASET/RASET/RAMWR sequence serialized and avoid queue exhaustion.
        // EVT1 native 1-bit SPI keeps using the direct fast path below.
        ret = panel_nv3006a_io_drain(nv3006a->io);
    }
    esp_err_t cs_ret = panel_nv3006a_set_cs(nv3006a, false);
    if (ret != ESP_OK) {
        return ret;
    }
    return cs_ret;
}

static esp_err_t panel_nv3006a_io_drain(esp_lcd_panel_io_handle_t io)
{
    return esp_lcd_panel_io_tx_param(io, -1, NULL, 0);
}

static esp_err_t panel_nv3006a_send_init_sequence(nv3006a_panel_t *nv3006a)
{
    const nv3006a_lcd_init_cmd_t *init_cmds = NULL;
    uint16_t init_cmds_size = 0;

    ESP_RETURN_ON_ERROR(panel_nv3006a_set_power(nv3006a, true), TAG, "set panel power on failed");

    // LCD goes into sleep mode and display will be turned off after power on reset, exit sleep mode first
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_SLPOUT, NULL, 0), TAG, "send command failed");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_MADCTL, (uint8_t[]){
                                                                          nv3006a->madctl_val,
                                                                      },
                                                  1),
                        TAG, "send command failed");
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_COLMOD, (uint8_t[]){
                                                                          nv3006a->colmod_val,
                                                                      },
                                                  1),
                        TAG, "send command failed");

    if (nv3006a->init_cmds)
    {
        init_cmds = nv3006a->init_cmds;
        init_cmds_size = nv3006a->init_cmds_size;
    }
    else
    {
        init_cmds = vendor_specific_init_default;
        init_cmds_size = sizeof(vendor_specific_init_default) / sizeof(nv3006a_lcd_init_cmd_t);
    }

    bool is_cmd_overwritten = false;
    for (int i = 0; i < init_cmds_size; i++)
    {
        // Check if the command has been used or conflicts with the internal
        switch (init_cmds[i].cmd)
        {
        case LCD_CMD_MADCTL:
            is_cmd_overwritten = true;
            nv3006a->madctl_val = ((uint8_t *)init_cmds[i].data)[0];
            break;
        case LCD_CMD_COLMOD:
            is_cmd_overwritten = true;
            nv3006a->colmod_val = ((uint8_t *)init_cmds[i].data)[0];
            break;
        default:
            is_cmd_overwritten = false;
            break;
        }

        if (is_cmd_overwritten)
        {
            ESP_LOGW(TAG, "The %02Xh command has been used and will be overwritten by external initialization sequence", init_cmds[i].cmd);
        }

        ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, (uint8_t)init_cmds[i].cmd, init_cmds[i].data, init_cmds[i].data_bytes), TAG, "send command failed");
        vTaskDelay(pdMS_TO_TICKS(init_cmds[i].delay_ms));
    }

    nv3006a->in_sleep_mode = false;
    ESP_LOGD(TAG, "send init commands success");

    return ESP_OK;
}

static esp_err_t panel_nv3006a_init(esp_lcd_panel_t *panel)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    return panel_nv3006a_send_init_sequence(nv3006a);
}

static esp_err_t panel_nv3006a_enter_sleep(nv3006a_panel_t *nv3006a)
{
    if (nv3006a->in_sleep_mode)
    {
        ESP_RETURN_ON_ERROR(panel_nv3006a_set_power(nv3006a, false), TAG, "set panel power off failed");
        return ESP_OK;
    }

    // Keep explicit display-off before sleep to reduce visual artifacts.
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, 0x28, NULL, 0), TAG, "send command failed");
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, 0x10, NULL, 0), TAG, "send command failed");
    vTaskDelay(pdMS_TO_TICKS(120));
    nv3006a->in_sleep_mode = true;
    ESP_RETURN_ON_ERROR(panel_nv3006a_set_power(nv3006a, false), TAG, "set panel power off failed");
    return ESP_OK;
}

static esp_err_t panel_nv3006a_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end, const void *color_data)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    assert((x_start < x_end) && (y_start < y_end) && "start position must be smaller than end position");

    x_start += nv3006a->x_gap;
    x_end += nv3006a->x_gap;
    y_start += nv3006a->y_gap;
    y_end += nv3006a->y_gap;

    // EVT1 board_lcd uses native HW CS and 1-bit SPI. Keep the verified direct
    // panel_io path, but force an explicit drain around RAMWR. The evt1 path
    // submits CASET + RASET + RAMWR back-to-back on a queue depth of 2, so
    // wake-word dual-patch bursts can otherwise leave no slot for the color
    // transaction and stall on ESP_ERR_NO_MEM.
    if (nv3006a->cs_ctrl_cb == NULL && !nv3006a->use_qspi_interface) {
        esp_lcd_panel_io_handle_t io = nv3006a->io;
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_CASET, (uint8_t[]){
                                                                         (x_start >> 8) & 0xFF,
                                                                         x_start & 0xFF,
                                                                         ((x_end - 1) >> 8) & 0xFF,
                                                                         (x_end - 1) & 0xFF,},
                                                4),
                        TAG, "send command failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_RASET, (uint8_t[]){
                                                (y_start >> 8) & 0xFF,
                                                y_start & 0xFF,
                                                ((y_end - 1) >> 8) & 0xFF,
                                                (y_end - 1) & 0xFF,},
                                                4),
                        TAG, "send command failed");
        size_t len = (x_end - x_start) * (y_end - y_start) * nv3006a->fb_bits_per_pixel / 8;
        ESP_RETURN_ON_ERROR(panel_nv3006a_io_drain(io), TAG, "drain command queue failed");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, "send color failed");
        return panel_nv3006a_io_drain(io);
    }

    // define an area of frame memory where MCU can access
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_CASET, (uint8_t[]){
                                                                         (x_start >> 8) & 0xFF,
                                                                         x_start & 0xFF,
                                                                         ((x_end - 1) >> 8) & 0xFF,
                                                                         (x_end - 1) & 0xFF,},
                                                4),
                        TAG, "send command failed");
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_RASET, (uint8_t[]){
                                                (y_start >> 8) & 0xFF,
                                                y_start & 0xFF,
                                                ((y_end - 1) >> 8) & 0xFF,
                                                (y_end - 1) & 0xFF,},
                                                4),
                        TAG, "send command failed");
    // transfer frame buffer
    size_t len = (x_end - x_start) * (y_end - y_start) * nv3006a->fb_bits_per_pixel / 8;
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_color(nv3006a, LCD_CMD_RAMWR, color_data, len), TAG, "send color failed");

    return ESP_OK;
}

static esp_err_t panel_nv3006a_invert_color(esp_lcd_panel_t *panel, bool invert_color_data)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    int command = 0;
    if (invert_color_data)
    {
        command = LCD_CMD_INVON;
    }
    else
    {
        command = LCD_CMD_INVOFF;
    }
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, (uint8_t)command, NULL, 0), TAG, "send command failed");
    return ESP_OK;
}

static esp_err_t panel_nv3006a_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    if (mirror_x)
    {
        nv3006a->madctl_val |= LCD_CMD_MX_BIT;
    }
    else
    {
        nv3006a->madctl_val &= ~LCD_CMD_MX_BIT;
    }
    if (mirror_y)
    {
        nv3006a->madctl_val |= LCD_CMD_MY_BIT;
    }
    else
    {
        nv3006a->madctl_val &= ~LCD_CMD_MY_BIT;
    }
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_MADCTL, (uint8_t[]){nv3006a->madctl_val}, 1), TAG, "send command failed");
    return ESP_OK;
}

static esp_err_t panel_nv3006a_swap_xy(esp_lcd_panel_t *panel, bool swap_axes)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    if (swap_axes)
    {
        nv3006a->madctl_val |= LCD_CMD_MV_BIT;
    }
    else
    {
        nv3006a->madctl_val &= ~LCD_CMD_MV_BIT;
    }
    ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_MADCTL, (uint8_t[]){nv3006a->madctl_val}, 1), TAG, "send command failed");
    return ESP_OK;
}

static esp_err_t panel_nv3006a_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);
    nv3006a->x_gap = x_gap;
    nv3006a->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_nv3006a_disp_on_off(esp_lcd_panel_t *panel, bool on_off)
{
    nv3006a_panel_t *nv3006a = __containerof(panel, nv3006a_panel_t, base);

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 0, 0)
    on_off = !on_off;
#endif

    if (on_off)
    {
        ESP_RETURN_ON_ERROR(panel_nv3006a_set_power(nv3006a, true), TAG, "set panel power on failed");
        if (nv3006a->in_sleep_mode)
        {
            // Current board flow uses sleep-in for "off", so wake-up must rerun vendor init.
            ESP_RETURN_ON_ERROR(panel_nv3006a_send_init_sequence(nv3006a), TAG, "wake up and init panel failed");
        } else {
            ESP_RETURN_ON_ERROR(panel_nv3006a_io_tx_param(nv3006a, LCD_CMD_DISPON, NULL, 0), TAG, "send command failed");
        }
        return ESP_OK;
    }

    return panel_nv3006a_enter_sleep(nv3006a);
}
