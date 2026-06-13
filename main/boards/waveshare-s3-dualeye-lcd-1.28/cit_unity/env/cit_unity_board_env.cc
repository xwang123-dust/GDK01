#include "cit_unity_board_env.h"

#include "../../display_manager.h"
#include "../../config.h"
#include "application.h"
#include "audio_codec.h"
#include "AW2016_LED.h"
#include "aw93208_touch.h"
#include "aw933xx_touch.h"
#include "board.h"
#include "fm17622.h"
#include "mc34x9_sensor.h"
#include "Servo_Kpower_I2C.h"
#include "Servo_Kpower_I2C_V2.h"
#include "Servo_SinoWealth.h"
#include "display.h"
#include "backlight.h"
#include "system_info.h"

#include <esp_app_desc.h>
#include <esp_log.h>
#include <esp_sleep.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <driver/rtc_io.h>
#include <lvgl.h>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace dualeye_cit_unity {

namespace {
constexpr const char* TAG = "cit_board_env";
constexpr uint32_t kNfcPollIntervalMs = 120;
constexpr uint32_t kTouchPollDefaultMs = 6000;
constexpr uint32_t kMotionPollIntervalMs = 120;
constexpr uint32_t kServoPreviewMs = 1200;
constexpr uint16_t kServoPreviewStartAngle = 0;
constexpr uint16_t kServoPreviewEndAngle = 45;
constexpr uint16_t kServoPreviewSpeedDps = 120;
constexpr uint32_t kServoPreviewIntervalMs = 100;
constexpr EventBits_t kTouchDetectedBit = BIT0;
constexpr uint32_t kSleepWakeMagic = 0x43575432;

struct LcdPatternStep {
    const char* name;
    uint32_t color_hex;
    uint32_t text_color_hex;
};

constexpr LcdPatternStep kLcdPatternSteps[] = {
    {"RED", 0xFF0000, 0xFFFFFF},
    {"GREEN", 0x00FF00, 0x000000},
    {"BLUE", 0x0000FF, 0xFFFFFF},
    {"GRAY", 0x808080, 0xFFFFFF},
    {"BLACK", 0x000000, 0xFFFFFF},
    {"WHITE", 0xFFFFFF, 0x000000},
};

struct TouchEventWaitContext {
    EventGroupHandle_t event_group = nullptr;
    char detail[32] = {0};
};

bool cit_unity_board_env_initialized = false;
CitUnitySleepWakeRestore cit_unity_board_env_sleep_wake_restore = {};
RTC_DATA_ATTR uint32_t cit_unity_board_env_sleep_wake_magic = 0;
RTC_DATA_ATTR uint16_t cit_unity_board_env_sleep_wake_item_id = 0;

Display* cit_unity_board_env_get_display() {
    return Board::GetInstance().GetDisplay();
}

AW2016Led* cit_unity_board_env_get_rgb_led() {
    return dynamic_cast<AW2016Led*>(Board::GetInstance().GetLed());
}

Aw93208Touch* cit_unity_board_env_get_aw93208_touch() {
    return dynamic_cast<Aw93208Touch*>(Board::GetInstance().GetTouchpad());
}

Aw933xxTouch* cit_unity_board_env_get_aw933xx_touch() {
    return dynamic_cast<Aw933xxTouch*>(Board::GetInstance().GetTouchpad());
}

Mc34x9Sensor* cit_unity_board_env_get_mc34x9_sensor() {
    return dynamic_cast<Mc34x9Sensor*>(Board::GetInstance().GetSensor());
}

void cit_unity_board_env_show_notification(const char* text, int duration_ms) {
    Display* display = cit_unity_board_env_get_display();
    if (display == nullptr) {
        return;
    }
    display->ShowNotification(text, duration_ms);
}

void cit_unity_board_env_record_touch_detail(TouchEventWaitContext* ctx, const char* detail) {
    if (ctx == nullptr || detail == nullptr) {
        return;
    }
    std::snprintf(ctx->detail, sizeof(ctx->detail), "%s", detail);
    if (ctx->event_group != nullptr) {
        xEventGroupSetBits(ctx->event_group, kTouchDetectedBit);
    }
}

const char* cit_unity_board_env_aw93208_event_label(const aw93208_event_t& event) {
    if (event.single_click) {
        return "single_click";
    }
    if (event.double_click) {
        return "double_click";
    }
    if (event.triple_click) {
        return "triple_click";
    }
    if (event.long_press) {
        return "long_press";
    }
    if (event.super_long_press) {
        return "super_long_press";
    }
    if (event.left_wareds) {
        return "left";
    }
    if (event.right_wareds) {
        return "right";
    }
    if (event.up_wareds) {
        return "up";
    }
    if (event.down_wareds) {
        return "down";
    }
    if (event.wear) {
        return "wear";
    }
    if (event.wear_out) {
        return "wear_out";
    }
    if (event.press) {
        return "press";
    }
    return "triggered";
}

const char* cit_unity_board_env_aw933xx_event_label(const aw933xx_event_t& event) {
    if (event.single_click) {
        return "single_click";
    }
    if (event.double_click) {
        return "double_click";
    }
    if (event.triple_click) {
        return "triple_click";
    }
    if (event.long_press) {
        return "long_press";
    }
    if (event.super_long_press) {
        return "super_long_press";
    }
    if (event.left_wareds) {
        return "left";
    }
    if (event.right_wareds) {
        return "right";
    }
    if (event.up_wareds) {
        return "up";
    }
    if (event.down_wareds) {
        return "down";
    }
    if (event.wear_in) {
        return "wear_in";
    }
    if (event.wear_out) {
        return "wear_out";
    }
    if (event.press) {
        return "press";
    }
    if (event.approach_near_mask != 0) {
        return "approach_near";
    }
    if (event.approach_far_mask != 0) {
        return "approach_far";
    }
    return "triggered";
}

void cit_unity_board_env_aw93208_touch_callback(const aw93208_event_t& event, void* user_ctx) {
    TouchEventWaitContext* ctx = static_cast<TouchEventWaitContext*>(user_ctx);
    cit_unity_board_env_record_touch_detail(ctx, cit_unity_board_env_aw93208_event_label(event));
}

void cit_unity_board_env_aw933xx_touch_callback(const aw933xx_event_t& event, void* user_ctx) {
    TouchEventWaitContext* ctx = static_cast<TouchEventWaitContext*>(user_ctx);
    cit_unity_board_env_record_touch_detail(ctx, cit_unity_board_env_aw933xx_event_label(event));
}

}  // namespace

bool cit_unity_board_env_init() {
    if (cit_unity_board_env_initialized) {
        return true;
    }

    Board& board = Board::GetInstance();
    Display* display = board.GetDisplay();
    if (display != nullptr) {
        display->UpdateStatusBar(true);
        display->SetStatus("HCIT");
        cit_unity_board_env_show_notification("HCIT board ready", 1500);
    }

    if (cit_unity_board_env_sleep_wake_magic == kSleepWakeMagic) {
        const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
        cit_unity_board_env_sleep_wake_restore.pending = true;
        cit_unity_board_env_sleep_wake_restore.item_id = cit_unity_board_env_sleep_wake_item_id;
        cit_unity_board_env_sleep_wake_restore.wakeup_cause = static_cast<int>(cause);
        cit_unity_board_env_sleep_wake_restore.wakeup_ok = (cause == ESP_SLEEP_WAKEUP_EXT0);
        cit_unity_board_env_sleep_wake_magic = 0;
        cit_unity_board_env_sleep_wake_item_id = 0;
        ESP_LOGI(TAG,
                 "Sleep/Wake resume item=%u wakeup_cause=%d ok=%d",
                 static_cast<unsigned>(cit_unity_board_env_sleep_wake_restore.item_id),
                 cit_unity_board_env_sleep_wake_restore.wakeup_cause,
                 cit_unity_board_env_sleep_wake_restore.wakeup_ok);
    }

    cit_unity_board_env_initialized = true;
    ESP_LOGI(TAG, "Board env initialized for %s", board.GetBoardType().c_str());
    return true;
}

bool cit_unity_board_env_show_charge_snapshot(CitUnityChargeSnapshot* snapshot) {
    if (!cit_unity_board_env_init() || snapshot == nullptr) {
        return false;
    }

    Board& board = Board::GetInstance();
    if (!board.GetBatteryLevel(snapshot->battery_level, snapshot->charging, snapshot->discharging)) {
        ESP_LOGE(TAG, "Battery level is not available");
        return false;
    }

    float temperature_c = 0.0f;
    if (board.GetTemperature(temperature_c)) {
        snapshot->has_temperature = true;
        snapshot->temperature_c = temperature_c;
    } else {
        snapshot->has_temperature = false;
    }

    if (snapshot->has_temperature) {
        ESP_LOGI(TAG,
                 "Charge snapshot level=%d%% charging=%d discharging=%d temp=%.2fC",
                 snapshot->battery_level,
                 snapshot->charging,
                 snapshot->discharging,
                 static_cast<double>(snapshot->temperature_c));
    } else {
        ESP_LOGI(TAG,
                 "Charge snapshot level=%d%% charging=%d discharging=%d temp=unavailable",
                 snapshot->battery_level,
                 snapshot->charging,
                 snapshot->discharging);
    }

    char message[128] = {};
    if (snapshot->has_temperature) {
        std::snprintf(message,
                      sizeof(message),
                      "BAT=%d%% CHG=%d DIS=%d TMP=%.1fC",
                      snapshot->battery_level,
                      snapshot->charging ? 1 : 0,
                      snapshot->discharging ? 1 : 0,
                      static_cast<double>(snapshot->temperature_c));
    } else {
        std::snprintf(message,
                      sizeof(message),
                      "BAT=%d%% CHG=%d DIS=%d TMP=N/A",
                      snapshot->battery_level,
                      snapshot->charging ? 1 : 0,
                      snapshot->discharging ? 1 : 0);
    }
    cit_unity_board_env_show_notification(message, 4000);
    return true;
}

bool cit_unity_board_env_cycle_backlight(uint8_t* brightness_after) {
    if (!cit_unity_board_env_init()) {
        return false;
    }

    Backlight* backlight = Board::GetInstance().GetBacklight();
    if (backlight == nullptr) {
        ESP_LOGE(TAG, "Backlight is not available");
        return false;
    }

    const uint8_t current = backlight->brightness();
    uint8_t next = 100;
    if (current >= 100) {
        next = 60;
    } else if (current >= 60) {
        next = 20;
    } else if (current >= 20) {
        next = 5;
    }

    backlight->SetBrightness(next);
    if (brightness_after != nullptr) {
        *brightness_after = next;
    }

    ESP_LOGI(TAG, "Backlight brightness %u%% -> %u%%", current, next);

    char message[64] = {};
    std::snprintf(message, sizeof(message), "Backlight=%u%%", static_cast<unsigned>(next));
    cit_unity_board_env_show_notification(message, 2500);
    return true;
}

bool cit_unity_board_env_show_lcd_pattern() {
    if (!cit_unity_board_env_init()) {
        return false;
    }

    Display* display = cit_unity_board_env_get_display();
    if (display == nullptr) {
        ESP_LOGE(TAG, "Display is not available");
        return false;
    }

    DisplayLockGuard lock(display);
    lv_obj_t* screen = lv_screen_active();
    if (screen == nullptr) {
        ESP_LOGE(TAG, "LVGL active screen is null");
        return false;
    }

    lv_obj_t* overlay = lv_obj_create(screen);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_align(overlay, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t* label = lv_label_create(overlay);
    lv_obj_center(label);

    for (const auto& step : kLcdPatternSteps) {
        lv_obj_set_style_bg_color(overlay, lv_color_hex(step.color_hex), 0);
        lv_obj_set_style_text_color(label, lv_color_hex(step.text_color_hex), 0);
        lv_label_set_text(label, step.name);
        lv_obj_center(label);
        lv_refr_now(nullptr);
        vTaskDelay(pdMS_TO_TICKS(700));
    }

    lv_obj_del(overlay);
    lv_refr_now(nullptr);
    display->UpdateStatusBar(true);
    cit_unity_board_env_show_notification("LCD pattern done", 2000);
    ESP_LOGI(TAG, "LCD pattern preview finished");
    return true;
}

bool cit_unity_board_env_run_rgb_led_pattern() {
    if (!cit_unity_board_env_init()) {
        return false;
    }

    AW2016Led* led = cit_unity_board_env_get_rgb_led();
    if (led == nullptr) {
        ESP_LOGE(TAG, "RGB LED is not available");
        return false;
    }

    struct LedPatternStep {
        aw2016_color_t color;
        const char* name;
    };
    constexpr LedPatternStep kPattern[] = {
        {AW2016_COLOR_RED, "RED"},
        {AW2016_COLOR_GREEN, "GREEN"},
        {AW2016_COLOR_BLUE, "BLUE"},
        {AW2016_COLOR_WHITE, "WHITE"},
    };

    for (const auto& step : kPattern) {
        if (led->setColor(step.color, 128) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set RGB LED color: %s", step.name);
            led->off();
            return false;
        }
        ESP_LOGI(TAG, "RGB LED -> %s", step.name);
        cit_unity_board_env_show_notification(step.name, 700);
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    led->off();
    cit_unity_board_env_show_notification("RGB LED pattern done", 1500);
    return true;
}

bool cit_unity_board_env_run_nfc_scan(CitUnityNfcSnapshot* snapshot, uint32_t timeout_ms) {
    if (!cit_unity_board_env_init() || snapshot == nullptr) {
        return false;
    }

    Nfc* nfc = Board::GetInstance().GetNfc();
    if (nfc == nullptr || !nfc->IsReady()) {
        ESP_LOGE(TAG, "NFC is not available");
        return false;
    }

    snapshot->ready = true;
    snapshot->tag_detected = false;
    snapshot->uid_hex[0] = '\0';
    snapshot->sak = 0;

    if (!nfc->HardReset()) {
        ESP_LOGE(TAG, "NFC hard reset failed");
        return false;
    }
    nfc->InitialReaderA();
    cit_unity_board_env_show_notification("Present NFC tag", static_cast<int>(timeout_ms));

    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (xTaskGetTickCount() < deadline) {
        if (nfc->ReaderAWakeup() && nfc->ReaderAAntiColl() && nfc->ReaderASelect() && nfc->ReaderACardActivate()) {
            const Nfc::PiccAInfo& info = nfc->GetPiccAInfo();
            snapshot->tag_detected = true;
            snapshot->sak = info.sak;
            std::snprintf(snapshot->uid_hex,
                          sizeof(snapshot->uid_hex),
                          "%02X%02X%02X%02X",
                          info.uid[0],
                          info.uid[1],
                          info.uid[2],
                          info.uid[3]);
            ESP_LOGI(TAG, "NFC tag detected uid=%s sak=0x%02X", snapshot->uid_hex, snapshot->sak);
            cit_unity_board_env_show_notification(snapshot->uid_hex, 2000);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kNfcPollIntervalMs));
    }

    ESP_LOGW(TAG, "NFC scan timed out");
    return false;
}

bool cit_unity_board_env_run_touchpad_test(CitUnityTouchSnapshot* snapshot, uint32_t timeout_ms) {
    if (!cit_unity_board_env_init() || snapshot == nullptr) {
        return false;
    }

    EventGroupHandle_t event_group = xEventGroupCreate();
    if (event_group == nullptr) {
        ESP_LOGE(TAG, "Failed to create touch event group");
        return false;
    }

    TouchEventWaitContext ctx = {};
    ctx.event_group = event_group;
    bool armed = false;

    if (Aw93208Touch* touch = cit_unity_board_env_get_aw93208_touch()) {
        touch->setGlobalEventCallback(cit_unity_board_env_aw93208_touch_callback, &ctx);
        armed = touch->setActiveMode(true);
    } else if (Aw933xxTouch* touch = cit_unity_board_env_get_aw933xx_touch()) {
        touch->setGlobalEventCallback(cit_unity_board_env_aw933xx_touch_callback, &ctx);
        armed = touch->setActiveMode(true);
    } else {
        ESP_LOGE(TAG, "Touchpad is not available");
    }

    if (!armed) {
        if (Aw93208Touch* touch = cit_unity_board_env_get_aw93208_touch()) {
            touch->setGlobalEventCallback(nullptr, nullptr);
        }
        if (Aw933xxTouch* touch = cit_unity_board_env_get_aw933xx_touch()) {
            touch->setGlobalEventCallback(nullptr, nullptr);
        }
        vEventGroupDelete(event_group);
        return false;
    }

    const uint32_t effective_timeout_ms = timeout_ms > 0 ? timeout_ms : kTouchPollDefaultMs;
    cit_unity_board_env_show_notification("Touch sensor waiting", static_cast<int>(effective_timeout_ms));
    const EventBits_t bits = xEventGroupWaitBits(
        event_group, kTouchDetectedBit, pdTRUE, pdFALSE, pdMS_TO_TICKS(effective_timeout_ms));

    if (Aw93208Touch* touch = cit_unity_board_env_get_aw93208_touch()) {
        touch->setGlobalEventCallback(nullptr, nullptr);
    }
    if (Aw933xxTouch* touch = cit_unity_board_env_get_aw933xx_touch()) {
        touch->setGlobalEventCallback(nullptr, nullptr);
    }

    snapshot->detected = ((bits & kTouchDetectedBit) != 0);
    std::snprintf(snapshot->detail,
                  sizeof(snapshot->detail),
                  "%s",
                  snapshot->detected ? ctx.detail : "timeout");
    vEventGroupDelete(event_group);

    if (!snapshot->detected) {
        ESP_LOGW(TAG, "Touchpad test timed out");
        return false;
    }

    ESP_LOGI(TAG, "Touchpad event=%s", snapshot->detail);
    cit_unity_board_env_show_notification(snapshot->detail, 1500);
    return true;
}

bool cit_unity_board_env_run_motion_test(CitUnityMotionSnapshot* snapshot, uint32_t timeout_ms) {
    if (!cit_unity_board_env_init() || snapshot == nullptr) {
        return false;
    }

    Mc34x9Sensor* sensor = cit_unity_board_env_get_mc34x9_sensor();
    if (sensor == nullptr) {
        ESP_LOGE(TAG, "Acceleration sensor is not available");
        return false;
    }
    if (!sensor->enable()) {
        ESP_LOGE(TAG, "Failed to enable acceleration sensor");
        return false;
    }

    sensor->clearInterrupt();

    float baseline_x = 0.0f;
    float baseline_y = 0.0f;
    float baseline_z = 0.0f;
    if (!sensor->readData(baseline_x, baseline_y, baseline_z)) {
        ESP_LOGE(TAG, "Failed to read acceleration baseline");
        return false;
    }

    cit_unity_board_env_show_notification("Move device now", static_cast<int>(timeout_ms));
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (xTaskGetTickCount() < deadline) {
        mc34x9_int_event_t event = sensor->readInterruptStatus();
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
        if (!sensor->readData(x, y, z)) {
            vTaskDelay(pdMS_TO_TICKS(kMotionPollIntervalMs));
            continue;
        }

        snapshot->x_g = x;
        snapshot->y_g = y;
        snapshot->z_g = z;
        snapshot->shake = event.shake;
        snapshot->anymotion = event.anymotion;

        const float delta = std::fmax(
            std::fmax(std::fabs(x - baseline_x), std::fabs(y - baseline_y)),
            std::fabs(z - baseline_z));
        if (event.shake || event.anymotion || delta >= 0.35f) {
            snapshot->detected = true;
            sensor->clearInterrupt();
            ESP_LOGI(TAG,
                     "Motion detected x=%.3f y=%.3f z=%.3f shake=%d anymotion=%d delta=%.3f",
                     static_cast<double>(x),
                     static_cast<double>(y),
                     static_cast<double>(z),
                     event.shake,
                     event.anymotion,
                     static_cast<double>(delta));
            cit_unity_board_env_show_notification("Motion detected", 1500);
            return true;
        }

        vTaskDelay(pdMS_TO_TICKS(kMotionPollIntervalMs));
    }

    sensor->clearInterrupt();
    ESP_LOGW(TAG, "Motion test timed out");
    return false;
}

bool cit_unity_board_env_run_servo_test() {
    if (!cit_unity_board_env_init()) {
        return false;
    }

    Servo* servo_base = Board::GetInstance().GetServo();
    if (servo_base == nullptr) {
        ESP_LOGE(TAG, "Servo is not available");
        return false;
    }

#if BOARD_SERVO_USE_KPOWER_I2C_V2
    Servo_Kpower_I2C_V2* servo = dynamic_cast<Servo_Kpower_I2C_V2*>(servo_base);
    if (servo == nullptr) {
        ESP_LOGE(TAG, "Servo type is not Servo_Kpower_I2C_V2");
        return false;
    }
#elif BOARD_SERVO_USE_KPOWER_I2C
    Servo_Kpower_I2C* servo = dynamic_cast<Servo_Kpower_I2C*>(servo_base);
    if (servo == nullptr) {
        ESP_LOGE(TAG, "Servo type is not Servo_Kpower_I2C");
        return false;
    }
#elif BOARD_SERVO_USE_SINOWEALTH
    Servo_SinoWealth* servo = dynamic_cast<Servo_SinoWealth*>(servo_base);
    if (servo == nullptr) {
        ESP_LOGE(TAG, "Servo type is not Servo_SinoWealth");
        return false;
    }
#else
    ESP_LOGE(TAG, "No servo driver is enabled");
    return false;
#endif

    servo->enable();
    servo->setSweep(kServoPreviewStartAngle,
                    kServoPreviewEndAngle,
                    kServoPreviewSpeedDps,
                    kServoPreviewIntervalMs);
    ESP_LOGI(TAG, "Servo sweep preview started");
    cit_unity_board_env_show_notification("Servo sweep", 1200);
    vTaskDelay(pdMS_TO_TICKS(kServoPreviewMs));
    servo->stopAndPark();
    ESP_LOGI(TAG, "Servo sweep preview stopped");
    return true;
}

bool cit_unity_board_env_run_sleep_wake_test(uint16_t item_id) {
    if (!cit_unity_board_env_init()) {
        return false;
    }

    cit_unity_board_env_sleep_wake_magic = kSleepWakeMagic;
    cit_unity_board_env_sleep_wake_item_id = item_id;

    ESP_LOGI(TAG, "Entering deep sleep for Sleep/Wake test, item=%u", static_cast<unsigned>(item_id));

    AudioService& audio_service = Application::GetInstance().GetAudioService();
    audio_service.EnableVoiceProcessing(false);
    audio_service.EnableWakeWordDetection(false);

    AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    if (codec != nullptr) {
        codec->EnableInput(false);
        codec->EnableOutput(false);
    }

    if (Backlight* backlight = Board::GetInstance().GetBacklight()) {
        backlight->SetBrightness(0);
    }
    if (Display* display = cit_unity_board_env_get_display()) {
        display->SetPowerSaveMode(true);
    }
    if (AW2016Led* led = cit_unity_board_env_get_rgb_led()) {
        led->off();
    }
    if (Mc34x9Sensor* sensor = cit_unity_board_env_get_mc34x9_sensor()) {
        sensor->disable();
    }
    if (Aw93208Touch* touch = cit_unity_board_env_get_aw93208_touch()) {
        touch->setActiveMode(false);
    }
    if (Aw933xxTouch* touch = cit_unity_board_env_get_aw933xx_touch()) {
        touch->setActiveMode(false);
    }
    if (Nfc* nfc = Board::GetInstance().GetNfc(); nfc != nullptr && nfc->IsReady()) {
        nfc->SetCarrierWave(false);
    }

    cit_unity_board_env_show_notification("Entering sleep", 800);
    vTaskDelay(pdMS_TO_TICKS(200));

    esp_err_t err = esp_sleep_enable_ext0_wakeup(PWR_BUTTON_GPIO, 0);
    if (err != ESP_OK) {
        cit_unity_board_env_sleep_wake_magic = 0;
        cit_unity_board_env_sleep_wake_item_id = 0;
        ESP_LOGE(TAG, "Failed to enable PWR wakeup: %s", esp_err_to_name(err));
        return false;
    }

    (void)rtc_gpio_pullup_en(PWR_BUTTON_GPIO);
    (void)rtc_gpio_pulldown_dis(PWR_BUTTON_GPIO);
    esp_deep_sleep_start();
    return true;
}

bool cit_unity_board_env_take_sleep_wake_restore(CitUnitySleepWakeRestore* restore) {
    if (restore == nullptr || !cit_unity_board_env_sleep_wake_restore.pending) {
        return false;
    }
    *restore = cit_unity_board_env_sleep_wake_restore;
    cit_unity_board_env_sleep_wake_restore = {};
    return true;
}

void cit_unity_board_env_log_version_summary() {
    cit_unity_board_env_init();

    Board& board = Board::GetInstance();
    const esp_app_desc_t* app_desc = esp_app_get_description();

    ESP_LOGI(TAG, "Version Summary");
    ESP_LOGI(TAG, "  Board type: %s", board.GetBoardType().c_str());
    ESP_LOGI(TAG, "  App version: %s", app_desc != nullptr ? app_desc->version : "unknown");
    ESP_LOGI(TAG, "  Project name: %s", app_desc != nullptr ? app_desc->project_name : "unknown");
    ESP_LOGI(TAG, "  MAC: %s", SystemInfo::GetMacAddress().c_str());
    ESP_LOGI(TAG, "  Chip: %s", SystemInfo::GetChipModelName().c_str());
    ESP_LOGI(TAG, "  Flash: %u", static_cast<unsigned>(SystemInfo::GetFlashSize()));
    ESP_LOGI(TAG, "  Free heap: %u", static_cast<unsigned>(SystemInfo::GetFreeHeapSize()));
    ESP_LOGI(TAG, "  User agent: %s", SystemInfo::GetUserAgent().c_str());
}

void cit_unity_board_env_log_version_gd() {
    cit_unity_board_env_init();

    Board& board = Board::GetInstance();
    ESP_LOGI(TAG, "Version_GD");
    ESP_LOGI(TAG, "  Board JSON: %s", board.GetBoardJson().c_str());
    ESP_LOGI(TAG, "  Device JSON: %s", board.GetDeviceStatusJson().c_str());
}

}  // namespace dualeye_cit_unity
