#include "wifi_board.h"
#include "codecs/box_audio_codec.h"
#include "codecs/es8311_audio_codec.h"
#include "display/lcd_display.h"
#include "system_info.h"
#include "system_reset.h"
#include "application.h"
#include "board_power_manager.h"
#include "board_sleep_manager.h"
#include "button.h"
#include "config.h"

#include <esp_log.h>
#include "i2c_device.h"
#include <inttypes.h>
#include <driver/i2c.h>
#include <driver/ledc.h>
#include <wifi_station.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include "esp_io_expander_tca95xx_16bit.h"
#include <driver/spi_common.h>
#include "display_manager.h"
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <driver/sdmmc_host.h>
#include <driver/sdspi_host.h>
#include "driver/sdmmc_host.h"
#include <freertos/idf_additions.h>

#include <esp_lcd_gc9a01.h>
#include <esp_lvgl_port.h>
#include <esp_attr.h>
#include "AW2016_LED.h"
#include "aw95xx_gpio.h"
#include "et6408_gpio.h"
#if BOARD_BMM350_ENABLE
#include "bmm350_sensor.h"
#endif
#include "mc34x9_sensor.h"
#include "aw93208_touch.h"
#include "aw933xx_touch.h"
#include "nv3006a_lcd.h"
#include "Servo_Kpower_I2C.h"
#include "Servo_Kpower_I2C_V2.h"
#include "Servo_SinoWealth.h"
#include <esp_system.h>
#include "test/test_mode_manager.h"
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
#include "test/avi_test.h"
#endif
#include "test/servo_test.h"
#include "test/mc34x9_dump_test.h"
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
#include "test/bmm350_dump_test.h"
#endif
#include "test/aw9320x_dump_test.h"
#include "test/audio_http_dump_test.h"
#include "test/battery_info_test.h"
#include "test/sn_test.h"
#include "test/deep_sleep_test.h"
#include "test/display_test.h"

#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include <memory>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "zb25qxx_flash_device.h"
#include "hw_watchdog_pulse.h"
#include "fm17622.h"

#define TAG "waveshare_s3_dualeye_lcd_1_28"
#define MCU_IO_START_DELAY_US         (2750 * 1000)         //mcu start delay
#define MCU_IO_ASSERT_DELAY_US         (1500 * 1000)        //mcu close delay
#define DISPLAY_SLEEP_DRAIN_TIMEOUT_MS 200

namespace {
RTC_DATA_ATTR bool g_resume_deep_sleep_test_to_start = false;

const char* WifiPsTypeName(wifi_ps_type_t type) {
    switch (type) {
    case WIFI_PS_NONE:
        return "WIFI_PS_NONE";
    case WIFI_PS_MIN_MODEM:
        return "WIFI_PS_MIN_MODEM";
    case WIFI_PS_MAX_MODEM:
        return "WIFI_PS_MAX_MODEM";
    default:
        return "WIFI_PS_UNKNOWN";
    }
}

class Aw95xxProviderAdapter : public ExtGpioProvider {
public:
    void Bind(Aw95xxGpioExpander* dev) { dev_ = dev; }
    const char* Name() const override { return "aw95xx"; }

    bool SetDirection(uint8_t pin, ExtGpioDirection dir) override {
        if (dev_ == nullptr || pin >= AW95XX_PIN_COUNT) {
            return false;
        }
        return dev_->setDirection(static_cast<aw9535_gpio_t>(pin),
                                  dir == ExtGpioDirection::kOutput ? AW95XX_DIR_OUTPUT : AW95XX_DIR_INPUT);
    }

    bool Write(uint8_t pin, bool physical_high) override {
        if (dev_ == nullptr || pin >= AW95XX_PIN_COUNT) {
            return false;
        }
        return dev_->writePin(static_cast<aw9535_gpio_t>(pin), physical_high ? AW95XX_PIN_HIGH : AW95XX_PIN_LOW);
    }

    bool Read(uint8_t pin, bool* physical_high) override {
        if (dev_ == nullptr || physical_high == nullptr || pin >= AW95XX_PIN_COUNT) {
            return false;
        }
        aw95xx_pin_state_t state = AW95XX_PIN_LOW;
        if (!dev_->readInputPin(static_cast<aw9535_gpio_t>(pin), &state)) {
            return false;
        }
        *physical_high = (state == AW95XX_PIN_HIGH);
        return true;
    }

    bool SetPolarityInversion(uint8_t pin, bool enable) override {
        if (dev_ == nullptr || pin >= AW95XX_PIN_COUNT) {
            return false;
        }
        return dev_->setPolarityInversion(static_cast<aw9535_gpio_t>(pin),
                                          enable ? AW95XX_POL_INV_ENABLE : AW95XX_POL_INV_DISABLE);
    }

    bool SetInterrupt(uint8_t pin, ExtGpioInterruptEdge edge, InterruptCallback callback) override {
        if (dev_ == nullptr || pin >= AW95XX_PIN_COUNT) {
            return false;
        }
        if (edge == ExtGpioInterruptEdge::kNone || !callback) {
            return dev_->setInterruptHandler(static_cast<aw9535_gpio_t>(pin), nullptr);
        }
        auto filtered_cb = [edge, callback = std::move(callback)](bool level_high) {
            if (!callback) {
                return;
            }
            if (edge == ExtGpioInterruptEdge::kBoth ||
                (edge == ExtGpioInterruptEdge::kRising && level_high) ||
                (edge == ExtGpioInterruptEdge::kFalling && !level_high)) {
                callback(level_high);
            }
        };
        return dev_->setInterruptHandler(static_cast<aw9535_gpio_t>(pin), std::move(filtered_cb));
    }

private:
    Aw95xxGpioExpander* dev_ = nullptr;
};

class Et6408ProviderAdapter : public ExtGpioProvider {
public:
    void Bind(Et6408GpioExpander* dev) { dev_ = dev; }
    const char* Name() const override { return "et6408"; }

    bool SetDirection(uint8_t pin, ExtGpioDirection dir) override {
        if (dev_ == nullptr || pin >= ET6408_PIN_COUNT) {
            return false;
        }
        return dev_->setDirection(static_cast<et6408_gpio_t>(pin),
                                  dir == ExtGpioDirection::kOutput ? ET6408_DIR_OUTPUT : ET6408_DIR_INPUT);
    }

    bool Write(uint8_t pin, bool physical_high) override {
        if (dev_ == nullptr || pin >= ET6408_PIN_COUNT) {
            return false;
        }
        return dev_->writePin(static_cast<et6408_gpio_t>(pin), physical_high ? ET6408_PIN_HIGH : ET6408_PIN_LOW);
    }

    bool Read(uint8_t pin, bool* physical_high) override {
        if (dev_ == nullptr || physical_high == nullptr || pin >= ET6408_PIN_COUNT) {
            return false;
        }
        et6408_pin_state_t state = ET6408_PIN_LOW;
        if (!dev_->readInputPin(static_cast<et6408_gpio_t>(pin), &state)) {
            return false;
        }
        *physical_high = (state == ET6408_PIN_HIGH);
        return true;
    }

    bool SetPolarityInversion(uint8_t pin, bool enable) override {
        if (dev_ == nullptr || pin >= ET6408_PIN_COUNT) {
            return false;
        }
        return dev_->setPolarityInversion(static_cast<et6408_gpio_t>(pin),
                                          enable ? ET6408_POL_INV_ENABLE : ET6408_POL_INV_DISABLE);
    }

    bool SetInterrupt(uint8_t pin, ExtGpioInterruptEdge edge, InterruptCallback callback) override {
        if (dev_ == nullptr || pin >= ET6408_PIN_COUNT) {
            return false;
        }
        if (edge == ExtGpioInterruptEdge::kNone || !callback) {
            return dev_->setInterruptHandler(static_cast<et6408_gpio_t>(pin), nullptr);
        }
        auto filtered_cb = [edge, callback = std::move(callback)](bool level_high) {
            if (!callback) {
                return;
            }
            if (edge == ExtGpioInterruptEdge::kBoth ||
                (edge == ExtGpioInterruptEdge::kRising && level_high) ||
                (edge == ExtGpioInterruptEdge::kFalling && !level_high)) {
                callback(level_high);
            }
        };
        return dev_->setInterruptHandler(static_cast<et6408_gpio_t>(pin), std::move(filtered_cb));
    }

private:
    Et6408GpioExpander* dev_ = nullptr;
};

enum class LineInitDir : int8_t {
    kSkip = -1,
    kOutput = 0,
    kInput = 1,
};

enum class LineInitLevel : int8_t {
    kSkip = -1,
    kInactive = 0,
    kActive = 1,
};

enum class LineInitInv : int8_t {
    kSkip = -1,
    kDisable = 0,
    kEnable = 1,
};

#define EXT_LINE_LIST(X) \
    X(NFC_IRQ)           \
    X(NFC_SLEEP)         \
    X(LCD_PWR)           \
    X(SERVO_KPOWER_I2C_VDD) \
    X(SERVO_KPOWER_I2C_INT) \
    X(LCD_CS1)           \
    X(LCD_CS2)           \
    X(PA_CTRL)           \
    X(LED_CTRL)          \
    X(WDI)               \
    X(STA1)              \
    X(STA2)              \
    X(LCD_RST1)          \
    X(LCD_RST2)          \
    X(IOPORT_RST)        \
    X(ET_ACC_INT1)       \
    X(ET_USB_DET)        \
    X(ET_MAGNETIC_INTN)  \
    X(ET_TOUCH_VCC_EN)   \
    X(ET_SPIFLASH_WP)    \
    X(ET_SPIFLASH_HOLD)

#define MAKE_LINE_BINDING(name) \
    {EXT_LINE_##name, EXT_LINE_##name##_PROVIDER, static_cast<uint8_t>(EXT_LINE_##name##_PIN), EXT_LINE_##name##_ACTIVE_HIGH != 0},

static const extgpio_line_binding_t kLineBindings[] = {
    EXT_LINE_LIST(MAKE_LINE_BINDING)
};

#undef MAKE_LINE_BINDING
#undef EXT_LINE_LIST

static const extgpio_line_init_entry_t kLineInitTable[] = {
    {EXT_LINE_NFC_IRQ,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_NFC_SLEEP,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_LCD_PWR,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_SERVO_KPOWER_I2C_VDD,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_SERVO_KPOWER_I2C_INT,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_LCD_CS1,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_LCD_CS2,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_PA_CTRL,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_LED_CTRL,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_WDI,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_STA1,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_STA2,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_LCD_RST1,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_LCD_RST2,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kInactive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_IOPORT_RST,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kActive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_ET_ACC_INT1,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_ET_USB_DET,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_ET_MAGNETIC_INTN,
     static_cast<int8_t>(LineInitDir::kInput),
     static_cast<int8_t>(LineInitLevel::kSkip),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_ET_TOUCH_VCC_EN,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kActive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_ET_SPIFLASH_WP,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kActive),
     static_cast<int8_t>(LineInitInv::kDisable)},
    {EXT_LINE_ET_SPIFLASH_HOLD,
     static_cast<int8_t>(LineInitDir::kOutput),
     static_cast<int8_t>(LineInitLevel::kActive),
     static_cast<int8_t>(LineInitInv::kDisable)},
};

} // namespace

class CustomBoard : public WifiBoard {
private:
    static CustomBoard* active_instance_;

    struct LcdCsContext {
        CustomBoard* board = nullptr;
        extgpio_line_id_t line_id = EXTGPIO_LINE_INVALID;
    };

    struct LcdTeSyncContext {
        bool enabled = false;
        bool simulated = false;
        gpio_num_t te_pin = GPIO_NUM_NC;
        SemaphoreHandle_t te_v_sync_sem = nullptr;
        SemaphoreHandle_t te_catch_sem = nullptr;
        TaskHandle_t sync_task = nullptr;
        esp_timer_handle_t sim_timer = nullptr;
    };

    Button boot_button_;
    Button pwr_button_;
    i2c_master_bus_handle_t i2c0_bus_, i2c1_bus_;
    LcdDisplay* display_ = nullptr;
    LcdDisplay* display2_ = nullptr;
    DisplayManager display_manager_;
    ExtGpioFabric gpio_fabric_;
    Aw95xxProviderAdapter aw95xx_provider_;
    Et6408ProviderAdapter et6408_provider_;
    LcdCsContext lcd1_cs_ctx_;
    LcdCsContext lcd2_cs_ctx_;
    LcdTeSyncContext lcd1_te_sync_;
    LcdTeSyncContext lcd2_te_sync_;
    Nfc* nfc_ = nullptr;
    std::unique_ptr<dualeye::power::BoardPowerManager> power_manager_;
    std::unique_ptr<dualeye::sleep::BoardSleepManager> sleep_manager_;
    bool ledoff_after_shutdown_ = false;

    static constexpr bool kUsePwmBacklight = (DISPLAY_BACKLIGHT_CTRL_MODE == DISPLAY_BACKLIGHT_CTRL_PWM);
    static constexpr bool kUseQspiLcd = (DISPLAY_LCD_BUS_MODE == DISPLAY_LCD_BUS_QSPI);
    static constexpr bool kUseHardwareLcdTe = (DISPLAY_TE_ENABLE != 0);
    static constexpr bool kUseSimulatedLcdTe = (DISPLAY_TE_SIMULATE_ENABLE != 0);
    static constexpr bool kEnableLcdTeSync = (DISPLAY_TE_SYNC_ENABLE != 0);
    static constexpr bool kAudioCodecPaInverted = (AUDIO_CODEC_PA_INVERTED != 0);
#if BOARD_TEST_MODE_ENABLE == 1
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
    dualeye_test::AviTest avi_test_;
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
    dualeye_test::ServoTest servo_test_;
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
    std::unique_ptr<dualeye_test::DisplayTest> display_test_;
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    std::unique_ptr<dualeye_test::Mc34x9DumpTest> mc34x9_dump_test_;
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
    std::unique_ptr<dualeye_test::Bmm350DumpTest> bmm350_dump_test_;
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    std::unique_ptr<dualeye_test::Aw9320xDumpTest> aw9320x_dump_test_;
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
    std::unique_ptr<dualeye_test::AudioHttpDumpTest> audio_http_dump_test_;
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
    std::unique_ptr<dualeye_test::BatteryInfoTest> battery_info_test_;
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
    std::unique_ptr<dualeye_test::SnTest> sn_test_;
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
    std::unique_ptr<dualeye_test::DeepSleepTest> deep_sleep_test_;
#endif
    std::unique_ptr<dualeye_test::TestModeManager> test_mode_manager_;
#endif

    void ConfigureLogOutput() {
        // Suppress known-noisy and low-value logs on this board.
        esp_log_level_set("i2c.master", ESP_LOG_ERROR);
        esp_log_level_set("nv3006a", ESP_LOG_ERROR);
        esp_log_level_set("avifile", ESP_LOG_WARN);
    }

    void LogPeripheralProfile() {
        ESP_LOGI(TAG,
                 "DualEye profile: EVT%d, lcd_bus=%s, te=%d, lcd_pwr_ctrl=%d, backlight=%s",
                 BOARD_DUALEYE_EVT2 ? 2 : 1,
                 kUseQspiLcd ? "QSPI" : "SPI",
                 DISPLAY_TE_SYNC_ENABLE,
                 LCD_POWER_CTRL_MODE == LCD_POWER_CTRL_EXTGPIO,
                 kUsePwmBacklight ? "PWM" : "GPIO");
        if (kUseSimulatedLcdTe) {
            ESP_LOGI(TAG, "DualEye TE source: simulated (%d ms period)", DISPLAY_TE_SIMULATE_PERIOD_MS);
        }
        ESP_LOGI(TAG,
                 "Peripheral load: codec=%s, servo=%s, touch=%s, aw95xx=%d, et6408=%d, flash=%d, watchdog=%d, nfc=%d, bmm350=%d",
                 BOARD_CODEC_USE_ES7210ES8311 ? "ES7210+ES8311" : "ES8311",
                 BOARD_SERVO_USE_KPOWER_I2C_V2 ? "KPOWER_I2C_V2"
                     : (BOARD_SERVO_USE_KPOWER_I2C ? "KPOWER_I2C" : "SINOWEALTH"),
                 BOARD_TOUCH_USE_AW933XX ? "AW933XX" : "AW93208",
                 AW95XX_ENABLE,
                 ET6408_ENABLE,
                 EXTERNAL_FLASH_ENABLE,
                 HW_WATCHDOG_ENABLE,
                 FM17622_ENABLE,
                 BOARD_BMM350_ENABLE);
    }

    void SetBacklightGpio(bool on) {
        gpio_set_level(DISPLAY_BACKLIGHT_PIN, on ? 1 : 0);
    }

    void SetBacklightPower(bool on) {
        if (!kUsePwmBacklight) {
            SetBacklightGpio(on);
            return;
        }

        auto* backlight = GetBacklight();
        if (backlight == nullptr) {
            ESP_LOGW(TAG, "PWM backlight is not available");
            return;
        }

        if (on) {
            uint8_t restore = backlight->brightness();
            if (restore == 0) {
                restore = 100;
            }
            backlight->SetBrightness(restore);
        } else {
            backlight->SetBrightness(0);
        }
    }

    void SetDisplayPanelPower(bool on) {
#if !BOARD_LCD_ENABLE
        (void)on;
        return;
#else
        auto* display = GetDisplay();
        auto* manager = static_cast<DisplayManager*>(display);
        if (manager == nullptr) {
            return;
        }

        if (on) {
            manager->SetPanelPower(true);
            manager->SetPowerSaveMode(false);
            manager->UpdateStatusBar(true);
        } else {
            manager->SetPowerSaveMode(true);
            manager->SetPanelPower(false);
        }
#endif
    }

    bool SetLcdPowerRail(bool on) {
#if LCD_POWER_CTRL_MODE == LCD_POWER_CTRL_EXTGPIO
        if (!gpio_fabric_.HasLine(EXT_LINE_LCD_PWR)) {
            ESP_LOGW(TAG, "LCD power line is not registered");
            return false;
        }
        if (!gpio_fabric_.WriteLine(EXT_LINE_LCD_PWR, on)) {
            ESP_LOGW(TAG, "Write LCD power line failed, on=%d", on);
            return false;
        }
        return true;
#else
        (void)on;
        return true;
#endif
    }

    static esp_err_t Nv3006aPowerCtrl(bool on, void* user_ctx) {
        auto* self = static_cast<CustomBoard*>(user_ctx);
        if (self == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }
        return self->SetLcdPowerRail(on) ? ESP_OK : ESP_FAIL;
    }

    static int EncodeLcdIoCommand(uint8_t cmd) {
#if DISPLAY_LCD_BUS_MODE == DISPLAY_LCD_BUS_QSPI
        return (DISPLAY_QSPI_CMD_OPCODE << 24) | (cmd << 8);
#else
        return cmd;
#endif
    }

    static esp_err_t TxPanelIoParamWithOptionalCs(esp_lcd_panel_io_handle_t panel_io,
                                                  LcdCsContext* cs_ctx,
                                                  int cmd,
                                                  const void* data,
                                                  size_t len) {
        if (panel_io == nullptr) {
            return ESP_ERR_INVALID_ARG;
        }

        esp_err_t cs_assert_err = ESP_OK;
        if (cs_ctx != nullptr) {
            if (cs_ctx->board == nullptr || cs_ctx->line_id == EXTGPIO_LINE_INVALID) {
                return ESP_ERR_INVALID_ARG;
            }
            cs_assert_err = cs_ctx->board->SetLcdCsLine(cs_ctx->line_id, true) ? ESP_OK : ESP_FAIL;
            if (cs_assert_err != ESP_OK) {
                return cs_assert_err;
            }
        }

        esp_err_t tx_err = esp_lcd_panel_io_tx_param(panel_io, cmd, data, len);
        esp_err_t cs_release_err = ESP_OK;
        if (cs_ctx != nullptr) {
            cs_release_err = cs_ctx->board->SetLcdCsLine(cs_ctx->line_id, false) ? ESP_OK : ESP_FAIL;
        }

        if (tx_err != ESP_OK) {
            return tx_err;
        }
        return cs_release_err;
    }

    static void ConfigureLcdTeMode(esp_lcd_panel_io_handle_t panel_io, bool enable, LcdCsContext* cs_ctx) {
        if (panel_io == nullptr) {
            return;
        }
        const char* action = enable ? "Enable" : "Disable";
        if (enable) {
            const uint8_t te_mode = 0x00;
            esp_err_t err = TxPanelIoParamWithOptionalCs(panel_io, cs_ctx, EncodeLcdIoCommand(0x35), &te_mode, 1);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "%s TE mode failed: %s", action, esp_err_to_name(err));
            }
        } else {
            esp_err_t err = TxPanelIoParamWithOptionalCs(panel_io, cs_ctx, EncodeLcdIoCommand(0x34), nullptr, 0);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "%s TE mode failed: %s", action, esp_err_to_name(err));
            }
        }
        ESP_LOGI(TAG, "TE mode configured: %s", enable ? "enabled" : "disabled");
    }

    static bool WaitForLcdTe(void* user_ctx) {
        auto* ctx = static_cast<LcdTeSyncContext*>(user_ctx);
        if (ctx == nullptr || !ctx->enabled || ctx->te_v_sync_sem == nullptr) {
            return true;
        }

        if (ctx->te_catch_sem != nullptr) {
            xSemaphoreGive(ctx->te_catch_sem);
        }
        return xSemaphoreTake(ctx->te_v_sync_sem, pdMS_TO_TICKS(DISPLAY_TE_WAIT_TIMEOUT_MS)) == pdTRUE;
    }

    static void LcdTeSyncTask(void* arg) {
        auto* ctx = static_cast<LcdTeSyncContext*>(arg);
        if (ctx == nullptr) {
            return;
        }

        const TickType_t catch_timeout_ticks = pdMS_TO_TICKS(DISPLAY_TE_CATCH_TIMEOUT_MS);
        while (true) {
            if (ctx->te_catch_sem == nullptr || ctx->te_v_sync_sem == nullptr) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            if (xSemaphoreTake(ctx->te_catch_sem, catch_timeout_ticks) != pdTRUE) {
                xSemaphoreTake(ctx->te_v_sync_sem, 0);
            }
        }
    }

    static void SimulatedLcdTeTimerCallback(void* arg) {
        auto* ctx = static_cast<LcdTeSyncContext*>(arg);
        if (ctx == nullptr || ctx->te_v_sync_sem == nullptr) {
            return;
        }

        (void)xSemaphoreGive(ctx->te_v_sync_sem);
    }

    static void LcdTeIsrHandler(void* arg) {
        auto* ctx = static_cast<LcdTeSyncContext*>(arg);
        if (ctx == nullptr || ctx->te_v_sync_sem == nullptr) {
            return;
        }

        BaseType_t task_woken = pdFALSE;
        xSemaphoreGiveFromISR(ctx->te_v_sync_sem, &task_woken);
        if (task_woken == pdTRUE) {
            portYIELD_FROM_ISR();
        }
    }

    static gpio_int_type_t GetTeInterruptType() {
        return kUseQspiLcd ? GPIO_INTR_NEGEDGE : GPIO_INTR_POSEDGE;
    }

    bool InitializeLcdTeSync(LcdTeSyncContext& ctx, gpio_num_t te_pin, const char* name) {
        ctx = {};
        ctx.te_pin = te_pin;
        if (!kEnableLcdTeSync) {
            ESP_LOGI(TAG, "%s TE sync bypassed", name);
            return false;
        }

        ctx.te_v_sync_sem = xSemaphoreCreateCounting(1, 0);
        if (ctx.te_v_sync_sem == nullptr) {
            ESP_LOGE(TAG, "%s create te_v_sync_sem failed", name);
            return false;
        }
        ctx.te_catch_sem = xSemaphoreCreateCounting(1, 0);
        if (ctx.te_catch_sem == nullptr) {
            ESP_LOGE(TAG, "%s create te_catch_sem failed", name);
            vSemaphoreDelete(ctx.te_v_sync_sem);
            ctx.te_v_sync_sem = nullptr;
            return false;
        }

        if (kUseSimulatedLcdTe) {
            esp_timer_create_args_t timer_args = {
                .callback = SimulatedLcdTeTimerCallback,
                .arg = &ctx,
                .dispatch_method = ESP_TIMER_TASK,
                .name = "lcd_te_sim",
                .skip_unhandled_events = true,
            };
            esp_err_t err = esp_timer_create(&timer_args, &ctx.sim_timer);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "%s create simulated TE timer failed: %s", name, esp_err_to_name(err));
                vSemaphoreDelete(ctx.te_catch_sem);
                vSemaphoreDelete(ctx.te_v_sync_sem);
                ctx.te_catch_sem = nullptr;
                ctx.te_v_sync_sem = nullptr;
                return false;
            }
            ESP_ERROR_CHECK(esp_timer_start_periodic(ctx.sim_timer,
                                                     static_cast<uint64_t>(DISPLAY_TE_SIMULATE_PERIOD_MS) * 1000ULL));
            ctx.simulated = true;
        } else {
            if (te_pin == GPIO_NUM_NC) {
                ESP_LOGE(TAG, "%s TE pin is NC", name);
                vSemaphoreDelete(ctx.te_catch_sem);
                vSemaphoreDelete(ctx.te_v_sync_sem);
                ctx.te_catch_sem = nullptr;
                ctx.te_v_sync_sem = nullptr;
                return false;
            }

            gpio_config_t io_conf = {};
            io_conf.pin_bit_mask = (1ULL << te_pin);
            io_conf.mode = GPIO_MODE_INPUT;
            io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
            io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
            io_conf.intr_type = GetTeInterruptType();
            ESP_ERROR_CHECK(gpio_config(&io_conf));

            esp_err_t err = gpio_install_isr_service(0);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGE(TAG, "%s install GPIO ISR service failed: %s", name, esp_err_to_name(err));
                vSemaphoreDelete(ctx.te_catch_sem);
                vSemaphoreDelete(ctx.te_v_sync_sem);
                ctx.te_catch_sem = nullptr;
                ctx.te_v_sync_sem = nullptr;
                return false;
            }

            ESP_ERROR_CHECK(gpio_isr_handler_add(te_pin, LcdTeIsrHandler, &ctx));
        }

        BaseType_t task_ret = pdFAIL;
#if CONFIG_SPIRAM
        task_ret = xTaskCreateWithCaps([](void* arg) {
            LcdTeSyncTask(arg);
            vTaskDeleteWithCaps(nullptr);
        }, "lcd_te_sync", 2048, &ctx, 6, &ctx.sync_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (task_ret != pdPASS) {
            ESP_LOGW(TAG, "%s TE sync PSRAM stack allocation failed, fallback to internal stack", name);
        }
#endif
        if (task_ret != pdPASS) {
            task_ret = xTaskCreate([](void* arg) {
                LcdTeSyncTask(arg);
                vTaskDelete(nullptr);
            }, "lcd_te_sync", 2048, &ctx, 6, &ctx.sync_task);
        }
        if (task_ret != pdPASS) {
            ESP_LOGE(TAG, "%s create TE sync task failed", name);
            if (ctx.sim_timer != nullptr) {
                esp_timer_stop(ctx.sim_timer);
                esp_timer_delete(ctx.sim_timer);
                ctx.sim_timer = nullptr;
            } else if (te_pin != GPIO_NUM_NC) {
                ESP_ERROR_CHECK(gpio_isr_handler_remove(te_pin));
            }
            vSemaphoreDelete(ctx.te_catch_sem);
            vSemaphoreDelete(ctx.te_v_sync_sem);
            ctx.te_catch_sem = nullptr;
            ctx.te_v_sync_sem = nullptr;
            return false;
        }

        ctx.enabled = true;
        if (ctx.simulated) {
            ESP_LOGI(TAG, "%s TE sync configured: simulated, period=%dms", name, DISPLAY_TE_SIMULATE_PERIOD_MS);
        } else {
            ESP_LOGI(TAG, "%s TE pin configured: GPIO%d, intr=%s", name, static_cast<int>(te_pin),
                     kUseQspiLcd ? "negedge" : "posedge");
        }
        return true;
    }

    bool SetLcdCsLine(extgpio_line_id_t line_id, bool active) {
        if (!gpio_fabric_.HasLine(line_id)) {
            ESP_LOGW(TAG, "LCD CS line not registered: line=%u", static_cast<unsigned>(line_id));
            return false;
        }
        if (!gpio_fabric_.WriteLine(line_id, active)) {
            ESP_LOGW(TAG, "LCD CS write failed: line=%u active=%d", static_cast<unsigned>(line_id), active);
            return false;
        }
        return true;
    }

    bool HasPaCtrlPath() const {
#if BOARD_AUDIO_CODEC_POWER_CTRL_ENABLE
#if BOARD_AUDIO_CODEC_PA_CTRL_USE_EXTGPIO
        return gpio_fabric_.HasLine(EXT_LINE_PA_CTRL);
#else
        return AUDIO_CODEC_PA_PIN != GPIO_NUM_NC;
#endif
#else
        return false;
#endif
    }

    bool SetPaCtrlPhysicalLevel(bool high) {
#if BOARD_AUDIO_CODEC_POWER_CTRL_ENABLE
        bool ok = false;
#if BOARD_AUDIO_CODEC_PA_CTRL_USE_EXTGPIO
        ok = WriteExtLine(EXT_LINE_PA_CTRL, high);
#else
        if (AUDIO_CODEC_PA_PIN == GPIO_NUM_NC) {
            return false;
        }
        ok = (gpio_set_level(AUDIO_CODEC_PA_PIN, high ? 1 : 0) == ESP_OK);
#endif
        if (!ok) {
            return false;
        }
        if (AUDIO_CODEC_PA_PULSE_GPIO == GPIO_NUM_NC) {
            return true;
        }

        gpio_config_t io_conf = {};
        io_conf.intr_type = GPIO_INTR_DISABLE;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pin_bit_mask = (1ULL << AUDIO_CODEC_PA_PULSE_GPIO);
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        esp_err_t err = gpio_config(&io_conf);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PA pulse gpio config failed: gpio=%d err=%s",
                     static_cast<int>(AUDIO_CODEC_PA_PULSE_GPIO), esp_err_to_name(err));
            return false;
        }
        err = gpio_set_level(AUDIO_CODEC_PA_PULSE_GPIO, 0);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PA pulse gpio set low failed: gpio=%d err=%s",
                     static_cast<int>(AUDIO_CODEC_PA_PULSE_GPIO), esp_err_to_name(err));
            return false;
        }
        esp_rom_delay_us(5000);
        for (int i = 0; i < 7; ++i) {
            err = gpio_set_level(AUDIO_CODEC_PA_PULSE_GPIO, 1);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "PA pulse gpio set high failed: gpio=%d err=%s",
                         static_cast<int>(AUDIO_CODEC_PA_PULSE_GPIO), esp_err_to_name(err));
                return false;
            }
            esp_rom_delay_us(4);
            err = gpio_set_level(AUDIO_CODEC_PA_PULSE_GPIO, 0);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "PA pulse gpio set low failed: gpio=%d err=%s",
                         static_cast<int>(AUDIO_CODEC_PA_PULSE_GPIO), esp_err_to_name(err));
                return false;
            }
            esp_rom_delay_us(4);
        }
        err = gpio_set_level(AUDIO_CODEC_PA_PULSE_GPIO, 1);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PA pulse gpio final high failed: gpio=%d err=%s",
                     static_cast<int>(AUDIO_CODEC_PA_PULSE_GPIO), esp_err_to_name(err));
            return false;
        }
        return true;
#else
        (void)high;
        return false;
#endif
    }

    bool SetPaCtrlIdleLevel() {
        return SetPaCtrlPhysicalLevel(kAudioCodecPaInverted ? true : false);
    }

    static esp_err_t Nv3006aCsCtrl(bool active, void* user_ctx) {
        auto* ctx = static_cast<LcdCsContext*>(user_ctx);
        if (ctx == nullptr || ctx->board == nullptr || ctx->line_id == EXTGPIO_LINE_INVALID) {
            return ESP_ERR_INVALID_ARG;
        }
        return ctx->board->SetLcdCsLine(ctx->line_id, active) ? ESP_OK : ESP_FAIL;
    }

    void FillLcdPanelIoConfig(esp_lcd_panel_io_spi_config_t& io_config, int cs_pin, bool use_ext_cs) {
        io_config = {};
        io_config.cs_gpio_num = use_ext_cs ? GPIO_NUM_NC : static_cast<gpio_num_t>(cs_pin);
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = DISPLAY_SPI_SCLK_HZ;
        // Reduce queued SPI transactions to lower transient DMA/internal SRAM pressure.
        io_config.trans_queue_depth = 2;

        if (kUseQspiLcd) {
            io_config.dc_gpio_num = GPIO_NUM_NC;
            io_config.lcd_cmd_bits = 32;
            io_config.lcd_param_bits = 8;
            io_config.flags.dc_low_on_data = 0;
            io_config.flags.octal_mode = 0;
            io_config.flags.quad_mode = 1;
            io_config.flags.sio_mode = 0;
            io_config.flags.lsb_first = 0;
            io_config.flags.cs_high_active = 0;
        } else {
            io_config.dc_gpio_num = DISPLAY_SPI_DC_PIN;
            io_config.lcd_cmd_bits = 8;
            io_config.lcd_param_bits = 8;
        }
    }

    void FillLcdPanelDevConfig(esp_lcd_panel_dev_config_t& panel_config, gpio_num_t reset_pin,
                               nv3006a_vendor_config_t& vendor_config, LcdCsContext* cs_ctx) {
        vendor_config = {};
        vendor_config.flags.use_qspi_interface = kUseQspiLcd ? 1 : 0;
        // vendor_config.qspi_cmd_code = DISPLAY_QSPI_CMD_OPCODE;
        // vendor_config.qspi_color_code = DISPLAY_QSPI_COLOR_OPCODE;
#if LCD_POWER_CTRL_MODE == LCD_POWER_CTRL_EXTGPIO
        vendor_config.power_ctrl = Nv3006aPowerCtrl;
        vendor_config.power_user_ctx = this;
        vendor_config.power_on_delay_ms = LCD_POWER_ON_DELAY_MS;
        vendor_config.power_off_delay_ms = LCD_POWER_OFF_DELAY_MS;
#endif
        if (cs_ctx != nullptr) {
            vendor_config.cs_ctrl = Nv3006aCsCtrl;
            vendor_config.cs_user_ctx = cs_ctx;
        }

        panel_config = {};
        panel_config.reset_gpio_num = reset_pin;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;
        panel_config.vendor_config = &vendor_config;
    }

    void LogSleepWakeSnapshot(const char* source) {
        if (sleep_manager_ == nullptr) {
            return;
        }
        dualeye::sleep::SleepWakeSnapshot snapshot = {};
        if (!sleep_manager_->TryGetSnapshot(snapshot)) {
            return;
        }
        ESP_LOGI(TAG,
                 "[%s] sleep_state=%d previous=%d woke=%d trigger=%d cause=%d",
                 source,
                 static_cast<int>(snapshot.current_state),
                 static_cast<int>(snapshot.previous_state),
                 snapshot.woke_from_sleep,
                 static_cast<int>(snapshot.trigger),
                 snapshot.wakeup_cause);
    }

    static void ShutdownPrepareHandler() {
        if (active_instance_ != nullptr) {
            active_instance_->HoldMcuIoCtrlForCriticalTransition("esp_shutdown_handler");
        }
    }

    void HoldMcuIoCtrlForCriticalTransition(const char* source) {
        gpio_set_direction(MCU_IO_CTRL, GPIO_MODE_OUTPUT);
        gpio_set_level(MCU_IO_CTRL, 1);
        esp_err_t hold_err = gpio_hold_en(MCU_IO_CTRL);
        gpio_deep_sleep_hold_en();
        ESP_LOGI(TAG,
                 "MCU_IO_CTRL hold high: source=%s hold_err=%s",
                 source != nullptr ? source : "unknown",
                 esp_err_to_name(hold_err));
    }

    void ReleaseMcuIoCtrlHoldForShutdown() {
        gpio_set_direction(MCU_IO_CTRL, GPIO_MODE_OUTPUT);
        gpio_set_level(MCU_IO_CTRL, 1);
        (void)gpio_hold_dis(MCU_IO_CTRL);
        gpio_deep_sleep_hold_dis();
    }

    bool PrepareForBoardLightSleep() {
        HoldMcuIoCtrlForCriticalTransition("light_sleep");
        auto* display = GetDisplay();
        auto* manager = static_cast<DisplayManager*>(display);
        if (manager != nullptr) {
            const bool drained = manager->PrepareForLightSleep(DISPLAY_SLEEP_DRAIN_TIMEOUT_MS);
            ESP_LOGI(TAG,
                     "Light sleep display drain: drained=%d timeout_ms=%d",
                     drained,
                     DISPLAY_SLEEP_DRAIN_TIMEOUT_MS);
            if (!drained) {
                manager->RestoreAfterLightSleep();
                return false;
            }
            manager->SetPanelPower(false);
            const bool rail_off = SetLcdPowerRail(false);
            ESP_LOGI(TAG, "Light sleep LCD power rail off: ok=%d", rail_off);
            if (!rail_off) {
                manager->SetPanelPower(true);
                manager->RestoreAfterLightSleep();
                return false;
            }
            vTaskDelay(pdMS_TO_TICKS(LCD_POWER_OFF_DELAY_MS));
        }
        SetBacklightPower(false);
        if (auto* touch = dynamic_cast<Aw93208Touch*>(GetTouchpad())) {
            touch->setActiveMode(false);
        } else if (auto* touch = dynamic_cast<Aw933xxTouch*>(GetTouchpad())) {
            touch->setActiveMode(false);
        }
        return true;
    }

    void RestoreFromBoardLightSleep(int wakeup_cause) {
        auto* display = GetDisplay();
        auto* manager = static_cast<DisplayManager*>(display);
        if (manager != nullptr) {
            const bool rail_on = SetLcdPowerRail(true);
            ESP_LOGI(TAG, "Light sleep LCD power rail on: ok=%d", rail_on);
            vTaskDelay(pdMS_TO_TICKS(LCD_POWER_ON_DELAY_MS));
            manager->SetPanelPower(true);
        }
        SetBacklightPower(true);
        if (manager != nullptr) {
            manager->RestoreAfterLightSleep();
            manager->SetPowerSaveMode(false);
            manager->UpdateStatusBar(true);
        }
        if (auto* touch = dynamic_cast<Aw93208Touch*>(GetTouchpad())) {
            (void)touch->setActiveMode(true);
        } else if (auto* touch = dynamic_cast<Aw933xxTouch*>(GetTouchpad())) {
            (void)touch->setActiveMode(true);
        }
        ESP_LOGI(TAG, "Restore from light sleep: wakeup_cause=%d", wakeup_cause);
    }

    void PrepareForBoardDeepSleep() {
        HoldMcuIoCtrlForCriticalTransition("deep_sleep");
        auto& audio_service = Application::GetInstance().GetAudioService();
        audio_service.EnableVoiceProcessing(false);
        audio_service.EnableWakeWordDetection(false);

        if (auto* codec = GetAudioCodec()) {
            codec->EnableInput(false);
            codec->EnableOutput(false);
        }

        SetBacklightPower(false);
        SetDisplayPanelPower(false);
        LedoffAfterShutdown();

        if (auto* sensor = dynamic_cast<Mc34x9Sensor*>(GetSensor())) {
            sensor->disable();
        }
#if BOARD_BMM350_ENABLE
        if (auto* sensor = GetBmm350Sensor()) {
            sensor->disable();
        }
#endif

        if (auto* touch = dynamic_cast<Aw93208Touch*>(GetTouchpad())) {
            touch->setActiveMode(false);
        } else if (auto* touch = dynamic_cast<Aw933xxTouch*>(GetTouchpad())) {
            touch->setActiveMode(false);
        }

        if (auto* nfc = GetNfc(); nfc != nullptr && nfc->IsReady()) {
            nfc->SetCarrierWave(false);
        }
    }

    void ShutdownBoard(const char* reason) {
        ESP_LOGI(TAG, "Shutting down: %s", reason != nullptr ? reason : "unknown");
        esp_rom_delay_us(MCU_IO_ASSERT_DELAY_US);
        SetBacklightPower(false);
        SetDisplayPanelPower(false);
        bool ok = WriteExtLine(EXT_LINE_LCD_PWR, false);
        ESP_LOGI(TAG, "display power off: %s", ok ? "ok" : "failed");
        if (HasPaCtrlPath()) {
            bool pa_ok = SetPaCtrlIdleLevel();
            ESP_LOGI(TAG, "PA_CTRL set idle: %s", pa_ok ? "ok" : "failed");
        }
        audio_codec_gpio_if_t* codec_gpio = aw95xx_get_codec_gpio();
        if (codec_gpio != nullptr && AUDIO_CODEC_POWER_PIN >= 0) {
            int ret = codec_gpio->set(static_cast<int16_t>(AUDIO_CODEC_POWER_PIN), false);
            ESP_LOGI(TAG, "CODEC_3V3_EN set low via AW9535: %s", ret == 0 ? "ok" : "failed");
        }
        LedoffAfterShutdown();
        ReleaseMcuIoCtrlHoldForShutdown();
        gpio_set_level(MCU_IO_CTRL, 0);
    }

    bool IsUsbConnectedBeforeShutdown() {
        if (power_manager_ == nullptr) {
            return false;
        }
        for (int attempt = 0; attempt < 3; ++attempt) {
            bool usb_connected = false;
            if (power_manager_->TryIsUsbConnected(usb_connected)) {
                ESP_LOGI(TAG, "PWR shutdown USB check: attempt=%d usb_connected=%d", attempt + 1, usb_connected);
                if (usb_connected) {
                    return true;
                }
            } else {
                ESP_LOGW(TAG, "PWR shutdown USB check failed: attempt=%d", attempt + 1);
            }
            if (attempt < 2) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        }
        return false;
    }

    bool RequestBoardDeepSleep(dualeye::sleep::SleepTrigger trigger, const char* reason) {
        if (sleep_manager_ == nullptr) {
            return false;
        }
        return sleep_manager_->RequestDeepSleep(trigger, reason);
    }

    bool RequestBoardLightSleep(dualeye::sleep::SleepTrigger trigger, const char* reason) {
        if (sleep_manager_ == nullptr) {
            return false;
        }
        return sleep_manager_->RequestLightSleep(trigger, reason);
    }

    bool RequestBoardModemSleep(dualeye::sleep::SleepTrigger trigger, const char* reason) {
        if (sleep_manager_ == nullptr) {
            return false;
        }
        return sleep_manager_->RequestModemSleep(trigger, reason);
    }

    void RestoreDeepSleepTestModeIfNeeded() {
#if BOARD_TEST_MODE_ENABLE == 1 && BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
        if (!g_resume_deep_sleep_test_to_start) {
            return;
        }
        g_resume_deep_sleep_test_to_start = false;
        if (deep_sleep_test_ != nullptr) {
            deep_sleep_test_->ResetToStart();
        }
        if (test_mode_manager_ != nullptr) {
            test_mode_manager_->SetMode(dualeye_test::TestModeManager::Mode::kDeepSleep);
        }
        ESP_LOGI(TAG, "Deep sleep test restored to start mode -> MODEM_SLEEP");
#endif
    }

    void EnterDeepSleep(const char* reason) {
        (void)RequestBoardDeepSleep(dualeye::sleep::SleepTrigger::kSystemRequest, reason);
    }

    void InitializeBoardSleepManager() {
        dualeye::sleep::BoardSleepManagerConfig config = {};
        config.log_tag = TAG;
        config.light_sleep_timer_wakeup_us = 30000000ULL;
        config.light_sleep_gpio_wakeup_gpio = BOOT_BUTTON_GPIO;
        config.light_sleep_gpio_wakeup_level = 0;
        config.deep_sleep_ext0_gpio = PWR_BUTTON_GPIO;
        config.deep_sleep_ext0_level = 0;

        dualeye::sleep::BoardSleepHooks hooks = {};
        hooks.can_enter_sleep = []() {
            return Application::GetInstance().CanEnterSleepMode();
        };
        hooks.set_modem_sleep_enabled = [this](bool enabled) {
            WifiBoard::SetPowerSaveMode(enabled);
            wifi_ps_type_t actual = WIFI_PS_NONE;
            esp_err_t err = esp_wifi_get_ps(&actual);
            if (err == ESP_OK) {
                ESP_LOGI(TAG,
                         "Modem sleep ps state: requested=%s actual=%s",
                         enabled ? "WIFI_PS_MIN_MODEM" : "WIFI_PS_NONE",
                         WifiPsTypeName(actual));
            } else {
                ESP_LOGW(TAG,
                         "Modem sleep ps readback failed: requested=%s err=%s",
                         enabled ? "WIFI_PS_MIN_MODEM" : "WIFI_PS_NONE",
                         esp_err_to_name(err));
            }
        };
        hooks.prepare_light_sleep = [this]() -> bool {
            return PrepareForBoardLightSleep();
        };
        hooks.restore_light_sleep = [this](int wakeup_cause) {
            RestoreFromBoardLightSleep(wakeup_cause);
        };
        hooks.prepare_deep_sleep = [this]() {
            PrepareForBoardDeepSleep();
        };

        sleep_manager_ = std::make_unique<dualeye::sleep::BoardSleepManager>(config, std::move(hooks));
        sleep_manager_->AddStateChangedCallback([this](const dualeye::sleep::SleepWakeSnapshot& snapshot) {
            if (snapshot.woke_from_sleep) {
                LogSleepWakeSnapshot("sleep_resume");
            }
        });
        sleep_manager_->Initialize();
    }

    void InitializeMCUIO(){
        gpio_config_t io_conf = {};
        io_conf.intr_type = GPIO_INTR_DISABLE;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pin_bit_mask = (1ULL << (MCU_IO_CTRL));
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        gpio_config(&io_conf);
        //添加延时，保证mcu在en上电后再拉高mcu_io_ctrl
        esp_rom_delay_us(MCU_IO_START_DELAY_US);
        gpio_set_level(MCU_IO_CTRL, 1);
        HoldMcuIoCtrlForCriticalTransition("boot_init");

        // 在屏幕初始化之前, 保持背光关闭
        io_conf.intr_type = GPIO_INTR_DISABLE;
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pin_bit_mask = (1ULL << (DISPLAY_BACKLIGHT_PIN));
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        gpio_config(&io_conf);
        gpio_set_level(DISPLAY_BACKLIGHT_PIN, 0);


        // 如果有ES8311_ES7210_VDD, 则拉高
        if (AUDIO_ES8311_ES7210_VDD != GPIO_NUM_NC) {
            io_conf.intr_type = GPIO_INTR_DISABLE;
            io_conf.mode = GPIO_MODE_OUTPUT;
            io_conf.pin_bit_mask = (1ULL << AUDIO_ES8311_ES7210_VDD);
            io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
            io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
            gpio_config(&io_conf);
            gpio_set_level(AUDIO_ES8311_ES7210_VDD, 1);
        }

#if BOARD_AUDIO_CODEC_POWER_CTRL_ENABLE && (BOARD_AUDIO_CODEC_PA_CTRL_USE_EXTGPIO == 0)
        if (AUDIO_CODEC_PA_PIN != GPIO_NUM_NC) {
            io_conf.intr_type = GPIO_INTR_DISABLE;
            io_conf.mode = GPIO_MODE_OUTPUT;
            io_conf.pin_bit_mask = (1ULL << AUDIO_CODEC_PA_PIN);
            io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
            io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
            gpio_config(&io_conf);
            gpio_set_level(AUDIO_CODEC_PA_PIN, kAudioCodecPaInverted ? 1 : 0);
            ESP_LOGI(TAG, "PA CTRL configured on direct GPIO%d", static_cast<int>(AUDIO_CODEC_PA_PIN));
        }
#endif
    };

    void InitializeI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c0_bus_cfg = {
            .i2c_port = (i2c_port_t)0,
            .sda_io_num = I2C0_SDA_IO,
            .scl_io_num = I2C0_SCL_IO,
            .clk_source = I2C_CLK_SRC_DEFAULT,
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c0_bus_cfg, &i2c0_bus_));

        i2c_master_bus_config_t i2c1_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
            .sda_io_num = I2C1_SDA_IO,
            .scl_io_num = I2C1_SCL_IO,
            .clk_source = I2C_CLK_SRC_DEFAULT,
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c1_bus_cfg, &i2c1_bus_));
    }

    template <typename InitFn>
    void InitializeExtGpioChip(bool enabled, const char* chip_name, InitFn&& init_fn) {
        if (!enabled) {
            ESP_LOGI(TAG, "%s disabled by config", chip_name);
            return;
        }
        init_fn();
    }

    template <typename AdapterT, typename DeviceT>
    void RegisterProviderInstance(bool enabled, const char* provider_name, extgpio_provider_id_t provider_id,
                                  AdapterT& adapter, DeviceT* device) {
        if (!enabled) {
            return;
        }
        if (device == nullptr) {
            ESP_LOGW(TAG, "%s instance not ready", provider_name);
            return;
        }

        adapter.Bind(device);
        if (!gpio_fabric_.RegisterProvider(provider_id, &adapter)) {
            ESP_LOGW(TAG, "RegisterProvider failed: provider=%s id=%u", provider_name, static_cast<unsigned>(provider_id));
            return;
        }
    }

    void RegisterLineBindings() {
        for (const auto& binding : kLineBindings) {
            if (gpio_fabric_.GetProvider(binding.provider_id) == nullptr) {
                continue;
            }
            if (!gpio_fabric_.RegisterLine(binding)) {
                ESP_LOGW(TAG, "RegisterLine failed: line=%u provider=%u pin=%u",
                         static_cast<unsigned>(binding.line_id), static_cast<unsigned>(binding.provider_id),
                         static_cast<unsigned>(binding.pin));
            }
        }
    }

    bool WriteExtLine(extgpio_line_id_t line_id, bool logical_active) {
        if (line_id == EXTGPIO_LINE_INVALID || !gpio_fabric_.HasLine(line_id)) {
            return false;
        }
        return gpio_fabric_.WriteLine(line_id, logical_active);
    }

    bool ReadExtLine(extgpio_line_id_t line_id, bool& logical_active) {
        if (line_id == EXTGPIO_LINE_INVALID || !gpio_fabric_.HasLine(line_id)) {
            return false;
        }
        return gpio_fabric_.ReadLine(line_id, &logical_active);
    }

    bool ResetEt6408ByAw95xx() {
#if AW95XX_ENABLE && ET6408_ENABLE
        auto* aw = dynamic_cast<Aw95xxGpioExpander*>(aw95xx_get_gpio_ext());
        if (aw == nullptr) {
            ESP_LOGW(TAG, "AW95xx instance is null, skip ET6408 reset");
            return false;
        }
        if (!aw->setDirection(AW9535_IOPORT_RST_PIN, AW95XX_DIR_OUTPUT)) {
            ESP_LOGW(TAG, "Set IOPORT_RST direction failed");
            return false;
        }
        // ET6408 RESET is driven by AW9535 P1_4 (IOPORT_RST). Pulse low then high.
        if (!aw->writePin(AW9535_IOPORT_RST_PIN, AW95XX_PIN_LOW)) {
            ESP_LOGW(TAG, "Assert IOPORT_RST failed");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
        if (!aw->writePin(AW9535_IOPORT_RST_PIN, AW95XX_PIN_HIGH)) {
            ESP_LOGW(TAG, "Deassert IOPORT_RST failed");
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
        ESP_LOGI(TAG, "ET6408 reset done via AW9535 IOPORT_RST");
        return true;
#else
        return false;
#endif
    }

    void ApplyBoardLineDefaults() {
        if (WriteExtLine(EXT_LINE_LED_CTRL, true)) {
            ESP_LOGI(TAG, "LED_CTRL set high at board init");
        }
    }

    bool PulseLcdReset(extgpio_line_id_t line_id, const char* panel_name) {
        if (!gpio_fabric_.HasLine(line_id)) {
            return false;
        }
        bool ok = WriteExtLine(line_id, true);
        vTaskDelay(pdMS_TO_TICKS(10));
        ok = WriteExtLine(line_id, false) && ok;
        vTaskDelay(pdMS_TO_TICKS(10));
        ESP_LOGI(TAG, "%s reset via ext line: %s", panel_name, ok ? "ok" : "failed");
        return ok;
    }

    void LedoffAfterShutdown() {
        ledoff_after_shutdown_ = true;
        if (auto* led = dynamic_cast<AW2016Led*>(GetLed())) {
            (void)led->off();
        }
    }

    void ApplyChargeIndicatorForSnapshot(const dualeye::power::PowerStatusSnapshot& snapshot) {
        auto* led = dynamic_cast<AW2016Led*>(GetLed());
        if (led == nullptr) {
            return;
        }
        if (ledoff_after_shutdown_) {
            (void)led->off();
            return;
        }
        if (!snapshot.charge_state_valid) {
            (void)led->off();
            return;
        }
        const int level = snapshot.has_level ? snapshot.level_percent : 100;
        esp_err_t err = ESP_OK;
        if (!snapshot.usb_connected) {
            err = led->setColor(AW2016_COLOR_RED, 96);
        } else if (snapshot.has_level && (level < 90)) {
            err = led->setColor(AW2016_COLOR_BLUE, 96);
        } else {
            err = led->setColor(AW2016_COLOR_GREEN, 96);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Update charge indicator failed: %s", esp_err_to_name(err));
        }
    }

    void RefreshChargeIndicatorFromPowerManager() {
        if (power_manager_ == nullptr) {
            return;
        }
        dualeye::power::PowerStatusSnapshot snapshot = {};
        if (!power_manager_->TryGetSnapshot(snapshot)) {
            if (auto* led = dynamic_cast<AW2016Led*>(GetLed())) {
                (void)led->off();
            }
            return;
        }
        ApplyChargeIndicatorForSnapshot(snapshot);
    }

    void InitializeExtGpioFabric() {
        // 1) 统一进行芯片级初始化
        InitializeExtGpioChip(static_cast<bool>(AW95XX_ENABLE), "AW95xx", [this]() {
            (void)aw95xx_extgpio_init(i2c0_bus_, AW9535_GPIO_INT, nullptr);
        });
        (void)ResetEt6408ByAw95xx();
        InitializeExtGpioChip(static_cast<bool>(ET6408_ENABLE), "ET6408", [this]() {
            (void)et6408_extgpio_init(i2c0_bus_, ET6408_GPIO_INT, nullptr);
        });

        // 2) 统一注册 provider
        auto* aw_device = AW95XX_ENABLE ? dynamic_cast<Aw95xxGpioExpander*>(aw95xx_get_gpio_ext()) : nullptr;
        auto* et_device = ET6408_ENABLE ? dynamic_cast<Et6408GpioExpander*>(et6408_get_gpio_ext()) : nullptr;
        RegisterProviderInstance(static_cast<bool>(AW95XX_ENABLE), "AW95xx", EXT_PROVIDER_AW95XX,
                                 aw95xx_provider_,
                                 aw_device);
        RegisterProviderInstance(static_cast<bool>(ET6408_ENABLE), "ET6408", EXT_PROVIDER_ET6408,
                                 et6408_provider_,
                                 et_device);

        // 3) 统一注册 line 映射并应用 line init table
        RegisterLineBindings();
        (void)gpio_fabric_.ApplyLineInitTable(kLineInitTable, sizeof(kLineInitTable) / sizeof(kLineInitTable[0]));
        ApplyBoardLineDefaults();
    }

    void LogBatteryAndTempSnapshot(const char* source) {
        if (power_manager_ != nullptr) {
            power_manager_->LogSnapshot(source);
        }
    }

    void InitializeBoardPowerManager() {
        dualeye::power::BoardPowerManagerConfig config = {};
        config.log_tag = TAG;
        config.battery_adc_gpio = BATTERY_ADC_GPIO;
        config.battery_ntc_adc_gpio = BATTERY_NTC_ADC_GPIO;
        config.battery_charge_detect_pin = BATTERY_CHARGE_DETECT_PIN;
        config.battery_adc_channel = static_cast<int>(ADC_CHANNEL_0);
        config.battery_ntc_adc_channel = static_cast<int>(ADC_CHANNEL_8);
        config.battery_upper_resistor = BATTERY_DIVIDER_UPPER_RESISTOR;
        config.battery_lower_resistor = BATTERY_DIVIDER_LOWER_RESISTOR;
        config.ntc_series_resistor = BATTERY_NTC_SERIES_RESISTOR;
        config.ntc_nominal_resistance = BATTERY_NTC_NOMINAL_RESISTOR;
        config.ntc_nominal_temperature_milli_c = BATTERY_NTC_NOMINAL_TEMP_C_X1000;
        config.ntc_beta = BATTERY_NTC_BETA;
        config.adc_max_raw = 4095;
        config.battery_sta1_ext_line = static_cast<int>(BATTERY_STA1_EXT_LINE);
        config.battery_sta2_ext_line = static_cast<int>(BATTERY_STA2_EXT_LINE);
        config.battery_usb_det_ext_line = static_cast<int>(BATTERY_USB_DET_EXT_LINE);
        config.battery_low_mv = 3400;
        config.battery_high_mv = 4200;
        config.battery_hysteresis_mv = 200;

        power_manager_ = std::make_unique<dualeye::power::BoardPowerManager>(
            config,
            [this](int line_id, bool& logical_active) {
                return ReadExtLine(static_cast<extgpio_line_id_t>(line_id), logical_active);
            });
        power_manager_->Initialize();
        auto register_power_scene = [this](dualeye::power::PowerEvent event) {
            power_manager_->AddEventCallback(event, [this](dualeye::power::PowerEvent /*event*/,
                                                           const dualeye::power::PowerStatusSnapshot& snapshot) {
                ApplyChargeIndicatorForSnapshot(snapshot);
            });
        };
        register_power_scene(dualeye::power::PowerEvent::kBatteryCritical);
        register_power_scene(dualeye::power::PowerEvent::kBatteryLow);
        register_power_scene(dualeye::power::PowerEvent::kBatteryNormal);
        register_power_scene(dualeye::power::PowerEvent::kBatteryHigh);
        register_power_scene(dualeye::power::PowerEvent::kUsbBatteryCritical);
        register_power_scene(dualeye::power::PowerEvent::kUsbBatteryLow);
        register_power_scene(dualeye::power::PowerEvent::kUsbBatteryNormal);
        register_power_scene(dualeye::power::PowerEvent::kUsbBatteryHigh);
        power_manager_->AddEventCallback(dualeye::power::PowerEvent::kTemperatureLow,
                                         [](dualeye::power::PowerEvent /*event*/,
                                            const dualeye::power::PowerStatusSnapshot& snapshot) {
            ESP_LOGI(TAG,
                     "Temperature low scene entered: temp=%" PRId32 "mC level=%d usb=%d",
                     snapshot.temperature_milli_c,
                     snapshot.level_percent,
                     snapshot.usb_connected);
        });
        power_manager_->AddEventCallback(dualeye::power::PowerEvent::kTemperatureNormal,
                                         [](dualeye::power::PowerEvent /*event*/,
                                            const dualeye::power::PowerStatusSnapshot& snapshot) {
            ESP_LOGI(TAG,
                     "Temperature normal scene entered: temp=%" PRId32 "mC level=%d usb=%d",
                     snapshot.temperature_milli_c,
                     snapshot.level_percent,
                     snapshot.usb_connected);
        });
        power_manager_->AddEventCallback(dualeye::power::PowerEvent::kTemperatureHigh,
                                         [](dualeye::power::PowerEvent /*event*/,
                                            const dualeye::power::PowerStatusSnapshot& snapshot) {
            ESP_LOGW(TAG,
                     "High temperature scene entered: temp=%" PRId32 "mC level=%d usb=%d",
                     snapshot.temperature_milli_c,
                     snapshot.level_percent,
                     snapshot.usb_connected);
        });
        power_manager_->AddEventCallback(dualeye::power::PowerEvent::kUsbConnected,
                                         [this](dualeye::power::PowerEvent /*event*/,
                                                const dualeye::power::PowerStatusSnapshot& snapshot) {
            ApplyChargeIndicatorForSnapshot(snapshot);
        });
        power_manager_->AddEventCallback(dualeye::power::PowerEvent::kUsbDisconnected,
                                         [this](dualeye::power::PowerEvent /*event*/,
                                                const dualeye::power::PowerStatusSnapshot& snapshot) {
            ApplyChargeIndicatorForSnapshot(snapshot);
        });
        if (BATTERY_USB_DET_EXT_LINE != EXTGPIO_LINE_INVALID) {
            (void)gpio_fabric_.AttachInterrupt(BATTERY_USB_DET_EXT_LINE, ExtGpioInterruptEdge::kBoth,
                                               [this](bool usb_det_raw) {
                if (power_manager_ != nullptr) {
                    power_manager_->HandleUsbDetInterrupt(usb_det_raw);
                }
            });
        }
        RefreshChargeIndicatorFromPowerManager();
    }


    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        if (kUseQspiLcd) {
            buscfg.sclk_io_num = DISPLAY_QSPI_SCLK_PIN;

            buscfg.data0_io_num = DISPLAY_QSPI_DATA0_PIN;
            buscfg.data1_io_num = DISPLAY_QSPI_DATA1_PIN;
            buscfg.data2_io_num = DISPLAY_QSPI_DATA2_PIN;
            buscfg.data3_io_num = DISPLAY_QSPI_DATA3_PIN;
            buscfg.flags = SPICOMMON_BUSFLAG_QUAD;
        } else {
            buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
            buscfg.miso_io_num = DISPLAY_SPI_MISO_PIN;
            buscfg.sclk_io_num = DISPLAY_SPI_SCLK_PIN;
            buscfg.quadwp_io_num = GPIO_NUM_NC;
            buscfg.quadhd_io_num = GPIO_NUM_NC;
        }
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config;
        FillLcdPanelIoConfig(io_config, DISPLAY_CS_PIN, DISPLAY_CS_USE_EXTGPIO != 0);
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片
        ESP_LOGD(TAG, "Install LCD driver");
        nv3006a_vendor_config_t vendor_config;
        esp_lcd_panel_dev_config_t panel_config;
        FillLcdPanelDevConfig(panel_config, DISPLAY_RESET_PIN, vendor_config,
                              (DISPLAY_CS_USE_EXTGPIO != 0) ? &lcd1_cs_ctx_ : nullptr);
        // ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(panel_io, &panel_config, &panel));
        ESP_ERROR_CHECK(esp_lcd_new_panel_nv3006a(panel_io, &panel_config, &panel));

        bool te_sync_enabled = InitializeLcdTeSync(lcd1_te_sync_, DISPLAY1_TE_PIN, "LCD1");
        (void)PulseLcdReset(EXT_LINE_LCD_RST1, "LCD1");
        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        ConfigureLcdTeMode(panel_io, te_sync_enabled,
                           (DISPLAY_CS_USE_EXTGPIO != 0) ? &lcd1_cs_ctx_ : nullptr);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);

        lcd_flush_sync_cfg_t sync_cfg = {
            .enabled = te_sync_enabled,
            .wait_cb = WaitForLcdTe,
            .user_ctx = &lcd1_te_sync_,
        };
        display_ = new SpiLcdDisplayExtended(panel_io, panel,
                                    DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY,
                                    &sync_cfg
                                    );
    }

    void InitializeLcdDisplay_2() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config;
        FillLcdPanelIoConfig(io_config, DISPLAY2_CS_PIN, DISPLAY2_CS_USE_EXTGPIO != 0);
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片
        ESP_LOGD(TAG, "Install LCD driver");
        nv3006a_vendor_config_t vendor_config;
        esp_lcd_panel_dev_config_t panel_config;
        FillLcdPanelDevConfig(panel_config, DISPLAY2_RESET_PIN, vendor_config,
                              (DISPLAY2_CS_USE_EXTGPIO != 0) ? &lcd2_cs_ctx_ : nullptr);
        ESP_ERROR_CHECK(esp_lcd_new_panel_nv3006a(panel_io, &panel_config, &panel));    

        bool te_sync_enabled = InitializeLcdTeSync(lcd2_te_sync_, DISPLAY2_TE_PIN, "LCD2");
        (void)PulseLcdReset(EXT_LINE_LCD_RST2, "LCD2");
        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        ConfigureLcdTeMode(panel_io, te_sync_enabled,
                           (DISPLAY2_CS_USE_EXTGPIO != 0) ? &lcd2_cs_ctx_ : nullptr);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY2_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY2_MIRROR_X, DISPLAY2_MIRROR_Y);

        lcd_flush_sync_cfg_t sync_cfg = {
            .enabled = te_sync_enabled,
            .wait_cb = WaitForLcdTe,
            .user_ctx = &lcd2_te_sync_,
        };
        display2_ = new SpiLcdDisplayExtended(panel_io, panel,
                                    DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY2_MIRROR_X, DISPLAY2_MIRROR_Y, DISPLAY2_SWAP_XY,
                                    &sync_cfg
                                    );
    }

    void InitializeButtons() {
#if BOARD_TEST_MODE_ENABLE == 1
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
        mc34x9_dump_test_ = std::make_unique<dualeye_test::Mc34x9DumpTest>([this]() {
            return GetMc34x9Sensor();
        });
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
        bmm350_dump_test_ = std::make_unique<dualeye_test::Bmm350DumpTest>([this]() {
            return GetBmm350Sensor();
        });
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
        aw9320x_dump_test_ = std::make_unique<dualeye_test::Aw9320xDumpTest>([this]() {
            return GetTouchpad();
        });
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
        audio_http_dump_test_ = std::make_unique<dualeye_test::AudioHttpDumpTest>([this](bool enabled) {
            Application::GetInstance().GetAudioService().SetAudioDebugEnabled(enabled);
        });
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
        battery_info_test_ = std::make_unique<dualeye_test::BatteryInfoTest>([this](const char* source) {
            LogBatteryAndTempSnapshot(source);
        });
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
        sn_test_ = std::make_unique<dualeye_test::SnTest>();
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
        deep_sleep_test_ = std::make_unique<dualeye_test::DeepSleepTest>(
            [this](dualeye_test::DeepSleepTest::Mode mode, const char* reason) {
                switch (mode) {
                case dualeye_test::DeepSleepTest::Mode::kModemSleep:
                    (void)RequestBoardModemSleep(dualeye::sleep::SleepTrigger::kTestMode, reason);
                    break;
                case dualeye_test::DeepSleepTest::Mode::kLightSleep:
                    (void)RequestBoardLightSleep(dualeye::sleep::SleepTrigger::kTestMode, reason);
                    break;
                case dualeye_test::DeepSleepTest::Mode::kDeepSleep:
                    g_resume_deep_sleep_test_to_start = true;
                    (void)RequestBoardDeepSleep(dualeye::sleep::SleepTrigger::kTestMode, reason);
                    break;
                case dualeye_test::DeepSleepTest::Mode::kModeCount:
                    break;
                }
        });
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
        display_test_ = std::make_unique<dualeye_test::DisplayTest>(
            kUsePwmBacklight,
            [this](bool on) {
                SetDisplayPanelPower(on);
            },
            [this](bool on) {
                SetBacklightGpio(on);
            },
            [this]() -> Backlight* {
                return GetBacklight();
            });
#endif
        dualeye_test::TestModeManager::Handlers handlers = {};
        handlers.on_normal_click = [this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        };
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
        handlers.on_avi_click = [this]() {
            avi_test_.OnClick();
        };
#endif
#if BOARD_TEST_MODE_JPG_SHARED_ENABLE == 1
        handlers.on_jpg_shared_click = [this]() {
            Application::GetInstance().PlayJpgSharedNext();
        };
#endif
#if BOARD_TEST_MODE_JPG_DUAL_ENABLE == 1
        handlers.on_jpg_dual_click = [this]() {
            Application::GetInstance().PlayJpgDualNext();
        };
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
        handlers.on_servo_click = [this]() {
            servo_test_.OnClick(GetServo());
        };
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
        handlers.on_display_click = [this]() {
            if (display_test_ != nullptr) {
                display_test_->OnClick();
            }
        };
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
        handlers.on_mc34x9_dump_click = [this]() {
            if (mc34x9_dump_test_ != nullptr) {
                mc34x9_dump_test_->Toggle();
            }
        };
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
        handlers.on_bmm350_dump_click = [this]() {
            if (bmm350_dump_test_ != nullptr) {
                bmm350_dump_test_->Toggle();
            }
        };
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
        handlers.on_aw9320x_dump_click = [this]() {
            if (aw9320x_dump_test_ != nullptr) {
                aw9320x_dump_test_->Toggle();
            }
        };
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
        handlers.on_audio_http_dump_click = [this]() {
            if (audio_http_dump_test_ != nullptr) {
                audio_http_dump_test_->Toggle();
            }
        };
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
        handlers.on_battery_click = [this]() {
            if (battery_info_test_ != nullptr) {
                battery_info_test_->OnClick();
            }
        };
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
        handlers.on_sn_click = [this]() {
            if (sn_test_ != nullptr) {
                sn_test_->OnClick();
            }
        };
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
        handlers.on_deep_sleep_click = [this]() {
            if (deep_sleep_test_ != nullptr) {
                deep_sleep_test_->OnClick();
            }
        };
#endif
        handlers.on_mode_changed = [this, servo_mode_active = false](dualeye_test::TestModeManager::Mode mode,
                                                                     const char* mode_name) mutable {
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
            const bool next_servo_mode_active = (mode == dualeye_test::TestModeManager::Mode::kServo);
            if (next_servo_mode_active || servo_mode_active) {
                servo_test_.OnModeActiveChanged(next_servo_mode_active, GetServo());
            }
            servo_mode_active = next_servo_mode_active;
#else
            (void)mode;
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
            if (mode == dualeye_test::TestModeManager::Mode::kSn && sn_test_ != nullptr) {
                sn_test_->LogCurrentSn("mode_enter");
            }
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
            if (mode == dualeye_test::TestModeManager::Mode::kDeepSleep && deep_sleep_test_ != nullptr) {
                ESP_LOGI(TAG, "Deep sleep test next mode -> %s", deep_sleep_test_->GetModeName());
            }
#endif
            ESP_LOGI(TAG, "BOOT long press switch mode -> %s", mode_name);
        };

        test_mode_manager_ = std::make_unique<dualeye_test::TestModeManager>(handlers);
        RestoreDeepSleepTestModeIfNeeded();

        boot_button_.OnClick([this]() {
            if (test_mode_manager_ != nullptr) {
                test_mode_manager_->HandleSingleClick();
                if (test_mode_manager_->GetMode() == dualeye_test::TestModeManager::Mode::kDeepSleep &&
                    deep_sleep_test_ != nullptr && !deep_sleep_test_->IsSleepActive()) {
                    ESP_LOGI(TAG, "Deep sleep test next mode -> %s", deep_sleep_test_->GetModeName());
                }
            }
        });

        boot_button_.OnLongPress([this]() {
            if (test_mode_manager_ != nullptr) {
                test_mode_manager_->HandleLongPress();
            }
        });
#else
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        });

        boot_button_.OnDoubleClick([this]() {
            LogBatteryAndTempSnapshot("boot_double_click_test");
        });
#endif

        pwr_button_.OnLongPress([this]() {
            ESP_LOGI(TAG, "Power button long press");
            if (IsUsbConnectedBeforeShutdown()) {
                ESP_LOGI(TAG, "Get Power button long press, but usb is connect! EXIT...");
            }
            else {
                ShutdownBoard("power_button_long_press");
            }
        });
    }

public:
    CustomBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        pwr_button_(PWR_BUTTON_GPIO),
        lcd1_cs_ctx_{this, EXT_LINE_LCD_CS1},
        lcd2_cs_ctx_{this, EXT_LINE_LCD_CS2} {
        active_instance_ = this;
        ConfigureLogOutput();
        LogPeripheralProfile();
        InitializeMCUIO();
        InitializeI2c();
        InitializeExtGpioFabric();
        (void)esp_register_shutdown_handler(&CustomBoard::ShutdownPrepareHandler);
        InitializeBoardPowerManager();
#if BOARD_BMM350_ENABLE
        (void)GetBmm350Sensor();
#endif
#if BOARD_LCD_ENABLE
        InitializeSpi();
        InitializeLcdDisplay();
        InitializeLcdDisplay_2();
#else
        ESP_LOGI(TAG, "LCD disabled by config");
#endif
        InitializeBoardSleepManager();
        InitializeButtons();
#if BOARD_LCD_ENABLE
        if (display_ != nullptr) {
            DisplayManager::AddDisplay(display_);
        }
        if (display2_ != nullptr) {
            DisplayManager::AddDisplay(display2_);
        }
        if (display_ != nullptr || display2_ != nullptr) {
            display_manager_.InitUnifiedTimer();
            SystemInfo::StartDisplayPerfReporter();
            if (kUsePwmBacklight) {
                auto* backlight = GetBacklight();
                if (backlight != nullptr) {
                    backlight->SetBrightness(100);
                }
            } else {
                SetBacklightGpio(true);
            }
        }
#endif
        (void)GetHardwareWatchdog();
        LogBatteryAndTempSnapshot("boot_ready");
#if FM17622_ENABLE
        static Fm17622 fm17622(
            i2c1_bus_, &gpio_fabric_, EXT_LINE_NFC_IRQ, EXT_LINE_NFC_SLEEP,
            [](const Fm17622::PiccAInfo& info) {
                ESP_LOGI(TAG,
                         "NFC TAG detected: UID=%02" PRIX8 "%02" PRIX8 "%02" PRIX8 "%02" PRIX8
                         " ATQA=%02" PRIX8 "%02" PRIX8 " SAK=%02" PRIX8 " BCC=%02" PRIX8,
                         info.uid[0], info.uid[1], info.uid[2], info.uid[3], info.atqa[0], info.atqa[1], info.sak,
                         info.bcc);
            });
        nfc_ = &fm17622;
        if (fm17622.IsReady()) {
            ESP_LOGI(TAG, "FM17622 init success");
        } else {
            ESP_LOGE(TAG, "FM17622 init failed");
        }
#endif
    }

    GpioExt* GetExtGpio() override {
#if AW95XX_ENABLE
        auto* ext = aw95xx_get_gpio_ext();
        if (ext != nullptr) {
            return ext;
        }
#endif
#if ET6408_ENABLE
        auto* et_ext = et6408_get_gpio_ext();
        if (et_ext != nullptr) {
            return et_ext;
        }
#endif
        return Board::GetExtGpio();
    }

    ExtGpioFabric* GetGpioFabric() override {
        return &gpio_fabric_;
    }

    Nfc* GetNfc() override {
        if (nfc_ != nullptr) {
            return nfc_;
        }
        return Board::GetNfc();
    }

    virtual AudioCodec* GetAudioCodec() override {
#if BOARD_CODEC_USE_ES7210ES8311
        static BoxAudioCodec audio_codec(i2c1_bus_, 
                                         AUDIO_INPUT_SAMPLE_RATE,
                                         AUDIO_OUTPUT_SAMPLE_RATE,
                                         AUDIO_I2S_GPIO_MCLK,
                                         AUDIO_I2S_GPIO_BCLK,
                                         AUDIO_I2S_GPIO_WS,
                                         AUDIO_I2S_GPIO_DOUT,
                                         AUDIO_I2S_GPIO_DIN,
                                         (gpio_num_t)AUDIO_CODEC_PA_PIN,
                                         AUDIO_CODEC_ES8311_ADDR,
                                         AUDIO_CODEC_ES7210_ADDR,
                                         AUDIO_INPUT_REFERENCE);
#else
        audio_codec_gpio_if_t* gpio_if_aw9535 = nullptr;
#if AW95XX_ENABLE
        gpio_if_aw9535 = aw95xx_get_codec_gpio();
#endif
        gpio_num_t pa_pin_for_codec = GPIO_NUM_NC;
        int16_t power_pin_for_codec = AUDIO_CODEC_POWER_PIN;
        audio_codec_gpio_if_t* codec_gpio_if = gpio_if_aw9535;
        std::function<bool(bool)> pa_ctrl_cb = nullptr;
        if (HasPaCtrlPath()) {
            pa_ctrl_cb = [this](bool high) {
                return SetPaCtrlPhysicalLevel(high);
            };
        } else if (BOARD_AUDIO_CODEC_POWER_CTRL_ENABLE) {
            ESP_LOGW(TAG, "PA CTRL path is unavailable, codec PA toggling will be skipped");
        }
        if (BOARD_AUDIO_CODEC_POWER_CTRL_ENABLE && gpio_if_aw9535 == nullptr) {
            ESP_LOGE(TAG, "AW9535 codec gpio interface is null, disable codec power control");
            power_pin_for_codec = -1;
            codec_gpio_if = nullptr;
        }
        static Es8311AudioCodec audio_codec(i2c1_bus_,
                                            I2C_NUM_1,
                                            AUDIO_INPUT_SAMPLE_RATE,
                                            AUDIO_OUTPUT_SAMPLE_RATE,
                                            AUDIO_I2S_GPIO_MCLK,
                                            AUDIO_I2S_GPIO_BCLK,
                                            AUDIO_I2S_GPIO_WS,
                                            AUDIO_I2S_GPIO_DOUT,
                                            AUDIO_I2S_GPIO_DIN,
                                            pa_pin_for_codec,
                                            AUDIO_CODEC_ES8311_ADDR,
                                            true,
                                            kAudioCodecPaInverted,
                                            AUDIO_INPUT_REFERENCE,
#if BOARD_AUDIO_CODEC_POWER_CTRL_ENABLE
                                            codec_gpio_if,
                                            power_pin_for_codec,
                                            true,
                                            5,
                                            pa_ctrl_cb
#else
                                            nullptr,
                                            -1,
                                            true,
                                            5,
                                            nullptr
#endif
                                            );
#endif
        return &audio_codec;
    }
    virtual Display* GetDisplay() override {
#if BOARD_LCD_ENABLE
        return &display_manager_;
#else
        static NoDisplay no_display;
        return &no_display;
#endif
    }

    virtual Backlight* GetBacklight() override {
#if DISPLAY_BACKLIGHT_CTRL_MODE == DISPLAY_BACKLIGHT_CTRL_PWM
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT, DISPLAY_BACKLIGHT_PWM_FREQ);
        return &backlight;
#else
        return nullptr;
#endif
    }
    Servo* GetServo() override {
#if BOARD_SERVO_USE_KPOWER_I2C_V2
        static Servo_Kpower_I2C_V2 servo(i2c1_bus_, &gpio_fabric_, SERVO_KPOWER_I2C_INT_EXT_LINE, SERVO_KPOWER_I2C_VDD_EXT_LINE);
        return &servo;
#elif BOARD_SERVO_USE_KPOWER_I2C
        static Servo_Kpower_I2C servo(i2c1_bus_, &gpio_fabric_, SERVO_KPOWER_I2C_INT_EXT_LINE, SERVO_KPOWER_I2C_VDD_EXT_LINE);
        return &servo;
#elif BOARD_SERVO_USE_SINOWEALTH
        static NoServo no_servo;
        if (SERVO_SINOWEALTH_PWM_PIN < 0 || SERVO_SINOWEALTH_VDD_PIN < 0) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                ESP_LOGW(TAG, "Servo_SinoWealth gpio is invalid, pwm=%d vdd=%d",
                         SERVO_SINOWEALTH_PWM_PIN, SERVO_SINOWEALTH_VDD_PIN);
            }
            return &no_servo;
        }
        static Servo_SinoWealth servo((uint16_t)SERVO_SINOWEALTH_PWM_PIN, (uint16_t)SERVO_SINOWEALTH_VDD_PIN);
        return &servo;
#else
        static NoServo no_servo;
        return &no_servo;
#endif
    }

    Led* GetLed() override {
        static AW2016Led aw2016_led(i2c0_bus_);
        return &aw2016_led;
    }

    Mc34x9Sensor* GetMc34x9Sensor() {
        return dynamic_cast<Mc34x9Sensor*>(GetSensor());
    }

#if BOARD_BMM350_ENABLE
    Bmm350Sensor* GetBmm350Sensor() {
        static Bmm350Sensor bmm350_sensor(i2c1_bus_, &gpio_fabric_, EXT_LINE_ET_MAGNETIC_INTN);
        return &bmm350_sensor;
    }
#else
    void* GetBmm350Sensor() {
        return nullptr;
    }
#endif

    Sensor* GetSensor() override {
        static Mc34x9Sensor mx34x9_sen(i2c0_bus_);
        return &mx34x9_sen;
    }

    Touchpad* GetTouchpad() override {
#if BOARD_TOUCH_USE_AW933XX
        static Aw933xxTouch touchpad(i2c0_bus_, TOUCHPAD_INT,
                                     [this](bool on) {
                                         return WriteExtLine(EXT_LINE_ET_TOUCH_VCC_EN, on);
                                     });
        return &touchpad;
#else
        static Aw93208Touch touchpad(i2c0_bus_, TOUCHPAD_INT);
        return &touchpad;
#endif
    }

    ExternalFlash* GetExternalFlash() override {
        static NoExternalFlash no_external_flash;
        ESP_LOGI(TAG, "External flash is  ready and enabled.");

#if EXTERNAL_FLASH_ENABLE
        static Zb25qxxFlash external_flash(
            EXTERNAL_FLASH_HOST,
            EXTERNAL_FLASH_SCLK_PIN,
            EXTERNAL_FLASH_MOSI_PIN,
            EXTERNAL_FLASH_MISO_PIN,
            EXTERNAL_FLASH_CS_PIN,
            EXTERNAL_FLASH_FREQ_MHZ,
            [this](bool on) {
                return WriteExtLine(EXTERNAL_FLASH_WP_EXT_LINE, on);
            },
            [this](bool on) {
                return WriteExtLine(EXTERNAL_FLASH_HOLD_EXT_LINE, on);
            },
            EXTERNAL_FLASH_WRITE_PROTECT_ENABLE != 0);
        if (external_flash.IsReady()) {
            return &external_flash;
        }
#endif
        ESP_LOGI(TAG, "External flash is not ready or not enabled.");
        return &no_external_flash;
    }

    HardwareWatchdog* GetHardwareWatchdog() override {
        static NoHardwareWatchdog no_watchdog;

#if HW_WATCHDOG_ENABLE
        if (HW_WATCHDOG_GPIO == GPIO_NUM_NC || HW_WATCHDOG_GPIO < 0) {
            static bool warned = false;
            if (!warned) {
                warned = true;
                ESP_LOGW(TAG, "Hardware watchdog enabled but gpio is invalid (%d), skip", static_cast<int>(HW_WATCHDOG_GPIO));
            }
            return &no_watchdog;
        }

        static HardwareWatchdogPulse hardware_watchdog(
            HW_WATCHDOG_GPIO,
            HW_WATCHDOG_PERIOD_MS,
            HW_WATCHDOG_HIGH_TIME_MS,
            HW_WATCHDOG_DEFAULT_HIGH);
        if (hardware_watchdog.IsReady()) {
            return &hardware_watchdog;
        }
#endif

        return &no_watchdog;
    }

    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        if (power_manager_ == nullptr) {
            return false;
        }
        const bool ok = power_manager_->GetBatteryLevel(level, charging, discharging);
        RefreshChargeIndicatorFromPowerManager();
        return ok;
    }

    bool GetTemperature(float& esp32temp) override {
        if (power_manager_ == nullptr) {
            return false;
        }
        return power_manager_->GetTemperature(esp32temp);
    }
};

CustomBoard* CustomBoard::active_instance_ = nullptr;

DECLARE_BOARD(CustomBoard);
