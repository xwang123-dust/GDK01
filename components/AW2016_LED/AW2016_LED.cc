#include "AW2016_LED.h"
#include <string.h>

#define TAG "AW2016_LED"

AW2016Led::AW2016Led(i2c_master_bus_handle_t i2c_bus)
    : i2c_handle_(NULL), i2c_addr_(AW2016_I2C_ADDR)
{
    i2c_device_config_t i2c_device_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = i2c_addr_,
        .scl_speed_hz = 400 * 1000,
        .scl_wait_us = 0,
        .flags = {
            .disable_ack_check = 0,
        },
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus, &i2c_device_cfg, &i2c_handle_));

    memset(current_pwm_, 0, sizeof(current_pwm_));
    memset(current_mode_, 0, sizeof(current_mode_));

    // 复位芯片
    write_reg(AW2016_REG_RESET, AW2016_CHIP_RESET_MASK);
    vTaskDelay(pdMS_TO_TICKS(6));

    // 使能芯片（充电禁用，芯片使能）
    write_reg(AW2016_REG_GCR1, AW2016_CHARGE_DISABLE_MASK | AW2016_CHIP_ENABLE_MASK);
    vTaskDelay(pdMS_TO_TICKS(3));
    write_reg(AW2016_REG_GCR2, AW2016_IMAX);

    ESP_LOGI(TAG, "AW2016 initialized at address 0x%02x", i2c_addr_);

    setBreathTiming(AW2016_CHANNEL_G, 8, 4, 8, 4, 0);
}

AW2016Led::~AW2016Led()
{
    off();
    // 关闭芯片
    write_reg(AW2016_REG_GCR1, AW2016_CHARGE_DISABLE_MASK | AW2016_CHIP_DISABLE_MASK);
    ESP_LOGI(TAG, "AW2016 deinitialized");
}

// ---------- 私有I2C函数 ----------
esp_err_t AW2016Led::write_reg(uint8_t reg, uint8_t data)
{
    return write_regs(reg, &data, 1);
}

esp_err_t AW2016Led::write_regs(uint8_t start_reg, const uint8_t *data, size_t len)
{
    uint8_t *buf = (uint8_t*)malloc(len + 1);
    if (!buf) return ESP_ERR_NO_MEM;
    buf[0] = start_reg;
    memcpy(buf + 1, data, len);

    esp_err_t ret = i2c_master_transmit(i2c_handle_, buf, len + 1, 100);
    free(buf);
    return ret;
}

esp_err_t AW2016Led::read_reg(uint8_t reg, uint8_t *data)
{
    return i2c_master_transmit_receive(i2c_handle_, &reg, 1, data, 1, 100);
}

// ---------- 应用通道配置 ----------
esp_err_t AW2016Led::apply_channel(uint8_t ch, uint8_t mode, uint8_t pwm, const aw2016_timing_t *timing)
{
    if (ch > 2) return ESP_ERR_INVALID_ARG;

    uint8_t lcfg_reg = AW2016_REG_LCFG1 + ch;
    uint8_t pwm_reg = AW2016_REG_PWM1 + ch;
    uint8_t leden = 0;

    // 读取当前LEDEN
    esp_err_t ret = read_reg(AW2016_REG_LEDEN, &leden);
    if (ret != ESP_OK) return ret;

    if (mode == 0 && pwm == 0) {  // 关闭该通道
        leden &= ~(1 << ch);
        ret = write_reg(AW2016_REG_LEDEN, leden);
        current_mode_[ch] = 0;
        current_pwm_[ch] = 0;
        return ret;
    }

    // 配置模式寄存器
    uint8_t lcfg = AW2016_LED_CURRENT;  // 默认电流
    if (mode == AW2016_LED_MANUAL_MODE) {
        lcfg |= AW2016_LED_MANUAL_MODE;
    } else if (mode == AW2016_LED_BREATH_MODE) {
        lcfg |= AW2016_LED_BREATH_MODE;
        // 呼吸模式下，如果需要渐入渐出，可添加标志
        lcfg |= AW2016_LED_FADEIN_MASK | AW2016_LED_FADEOUT_MASK;
    }
    ret = write_reg(lcfg_reg, lcfg);
    if (ret != ESP_OK) return ret;

    // 设置PWM亮度
    ret = write_reg(pwm_reg, pwm);
    if (ret != ESP_OK) return ret;

    // 如果提供了时间参数，写入时间寄存器
    if (timing) {
        uint8_t t0_reg = AW2016_REG_LED1T0 + ch * 3;
        uint8_t t1_reg = AW2016_REG_LED1T1 + ch * 3;
        uint8_t t2_reg = AW2016_REG_LED1T2 + ch * 3;
        uint8_t t0 = (timing->rise << 4) | timing->hold;
        uint8_t t1 = (timing->fall << 4) | timing->off;
        uint8_t t2 = timing->repeat;
        ret = write_reg(t0_reg, t0);
        if (ret != ESP_OK) return ret;
        ret = write_reg(t1_reg, t1);
        if (ret != ESP_OK) return ret;
        ret = write_reg(t2_reg, t2);
        if (ret != ESP_OK) return ret;
    }

    // 使能该通道
    leden |= (1 << ch);
    ret = write_reg(AW2016_REG_LEDEN, leden);
    if (ret == ESP_OK) {
        current_mode_[ch] = mode;
        current_pwm_[ch] = pwm;
    }
    return ret;
}

// ---------- 公共接口 ----------
esp_err_t AW2016Led::setChannel(aw2016_channel_t ch, uint8_t brightness, uint8_t mode, const aw2016_timing_t *timing)
{
    if (ch == AW2016_CHANNEL_ALL) {
        esp_err_t ret;
        for (int i = 0; i < 3; i++) {
            ret = apply_channel(i, mode, brightness, timing);
            if (ret != ESP_OK) return ret;
        }
        return ESP_OK;
    } else {
        return apply_channel((uint8_t)ch, mode, brightness, timing);
    }
}

esp_err_t AW2016Led::setColor(aw2016_color_t color, uint8_t brightness)
{
    uint8_t r = 0, g = 0, b = 0;
    switch (color) {
        case AW2016_COLOR_RED:    r = brightness; break;
        case AW2016_COLOR_GREEN:  g = brightness; break;
        case AW2016_COLOR_BLUE:   b = brightness; break;
        case AW2016_COLOR_YELLOW: r = brightness; g = brightness; break;
        case AW2016_COLOR_CYAN:   g = brightness; b = brightness; break;
        case AW2016_COLOR_MAGENTA:r = brightness; b = brightness; break;
        case AW2016_COLOR_WHITE:  r = brightness; g = brightness; b = brightness; break;
        case AW2016_COLOR_OFF:    break;
        default: return ESP_ERR_INVALID_ARG;
    }
    return setRGB(r, g, b);
}

esp_err_t AW2016Led::setRGB(uint8_t r, uint8_t g, uint8_t b)
{
    esp_err_t ret;
    ret = apply_channel(0, AW2016_LED_MANUAL_MODE, r, nullptr);
    if (ret != ESP_OK) return ret;
    ret = apply_channel(1, AW2016_LED_MANUAL_MODE, g, nullptr);
    if (ret != ESP_OK) return ret;
    ret = apply_channel(2, AW2016_LED_MANUAL_MODE, b, nullptr);
    return ret;
}

esp_err_t AW2016Led::off()
{
    esp_err_t ret;
    for (int i = 0; i < 3; i++) {
        ret = apply_channel(i, 0, 0, nullptr);
        if (ret != ESP_OK) return ret;
    }
    return ESP_OK;
}

esp_err_t AW2016Led::setBreathTiming(aw2016_channel_t ch, uint8_t rise, uint8_t hold, uint8_t fall, uint8_t off, uint8_t repeat)
{
    aw2016_timing_t timing = { rise, hold, fall, off, repeat };
    return setChannel(ch, current_pwm_[ch] ? current_pwm_[ch] : 128, AW2016_LED_BREATH_MODE, &timing);
}

esp_err_t AW2016Led::setFlashTiming(aw2016_channel_t ch, uint8_t hold, uint8_t off, uint8_t repeat)
{
    // 闪烁模式通常不需要渐变，所以 rise/fall 设为0
    aw2016_timing_t timing = { 0, hold, 0, off, repeat };
    return setChannel(ch, current_pwm_[ch] ? current_pwm_[ch] : 128, AW2016_LED_BREATH_MODE, &timing);
}

// ---------- 系统状态回调 ----------
void AW2016Led::OnStateChanged()
{
    // 根据您的应用状态设置不同效果
    ESP_LOGI(TAG, "AW2016 LED state changed (customize in OnStateChanged)");
}
