#include "servo_test.h"

#include <array>
#include <esp_log.h>

#include "Servo_Kpower_I2C.h"
#include "Servo_Kpower_I2C_V2.h"
#include "Servo_SinoWealth.h"
#include "../config.h"

namespace dualeye_test {

namespace {
constexpr const char* TAG = "dualeye_servo_test";

struct SweepProfile {
    uint16_t start_angle;
    uint16_t end_angle;
    // Kpower uses real speed_dps; SinoWealth keeps legacy step values.
    uint16_t speed_dps;
    uint32_t interval_ms;
};

#if BOARD_SERVO_USE_KPOWER_I2C_V2
constexpr std::array<SweepProfile, ServoTest::kProfileCount> kSweepProfiles = {{
    {0, 20, 100, 50},
    {0, 20, 300, 50},
    {0, 20, 500, 50},
    {0, 20, 1000, 50},
    {0, 35, 100, 50},
    {0, 35, 1500, 50},
    {0, 45, 100, 50},
    {0, 45, 1500, 50},
    {0, 50, 100, 50},
    {0, 50, 1500, 50},
}};
#else
constexpr std::array<SweepProfile, ServoTest::kProfileCount> kSweepProfiles = {{
    {0, 18, 5, 50},
    {2, 24, 7, 60},
    {0, 28, 9, 70},
    {4, 32, 11, 80},
    {0, 36, 13, 90},
    {6, 40, 15, 110},
    {0, 42, 18, 130},
    {8, 45, 22, 150},
    {0, 48, 26, 170},
    {10, 50, 30, 190},
}};
#endif

#if BOARD_SERVO_USE_KPOWER_I2C_V2
using ActiveServo = Servo_Kpower_I2C_V2;
constexpr const char* kServoTypeName = "Servo_Kpower_I2C_V2";
#elif BOARD_SERVO_USE_KPOWER_I2C
using ActiveServo = Servo_Kpower_I2C;
constexpr const char* kServoTypeName = "Servo_Kpower_I2C";
#elif BOARD_SERVO_USE_SINOWEALTH
using ActiveServo = Servo_SinoWealth;
constexpr const char* kServoTypeName = "Servo_SinoWealth";
#endif

template <typename ServoImpl>
void StartProfile(ServoImpl* servo, const SweepProfile& profile) {
    servo->enable();
    servo->setSweep(profile.start_angle, profile.end_angle, profile.speed_dps, profile.interval_ms);
}

template <typename ServoImpl>
void StopProfile(ServoImpl* servo) {
    servo->stopAndPark();
}

#if BOARD_SERVO_USE_KPOWER_I2C || BOARD_SERVO_USE_KPOWER_I2C_V2 || BOARD_SERVO_USE_SINOWEALTH
ActiveServo* ResolveServo(Servo* servo_base) {
    if (servo_base == nullptr) {
        ESP_LOGW(TAG, "Servo is null");
        return nullptr;
    }

    auto* servo = dynamic_cast<ActiveServo*>(servo_base);
    if (servo == nullptr) {
        ESP_LOGW(TAG, "Servo type is not %s", kServoTypeName);
        return nullptr;
    }
    return servo;
}
#endif
}

void ServoTest::OnClick(Servo* servo_base) {
#if BOARD_SERVO_USE_KPOWER_I2C || BOARD_SERVO_USE_KPOWER_I2C_V2 || BOARD_SERVO_USE_SINOWEALTH
    auto* servo = ResolveServo(servo_base);
    if (servo == nullptr) {
        return;
    }

    if (!mode_active_) {
        mode_active_ = true;
        running_ = false;
        profile_index_ = 0;
        ESP_LOGW(TAG, "Servo mode state was not primed, force reset to profile 0");
    }

    if (!running_) {
#if BOARD_SERVO_USE_KPOWER_I2C_V2
        if (servo->IsFaultLatched()) {
            const bool cleared = servo->ClearFaultAndRearm();
            ESP_LOGI(TAG, "Servo fault clear %s, next action profile %u",
                     cleared ? "ok, click again to start" : "failed, click again to retry clear",
                     static_cast<unsigned>(profile_index_));
            running_ = false;
            return;
        }
#endif
        const auto& profile = kSweepProfiles[profile_index_];
        StartProfile(servo, profile);
#if BOARD_SERVO_USE_KPOWER_I2C_V2
        if (servo->IsFaultLatched()) {
            running_ = false;
            ESP_LOGW(TAG, "Servo profile %u blocked by latched fault",
                     static_cast<unsigned>(profile_index_));
            return;
        }
#endif
        running_ = true;
        ESP_LOGI(TAG, "Servo profile %u start: setSweep(%u, %u, %u, %lu)",
                 static_cast<unsigned>(profile_index_),
                 static_cast<unsigned>(profile.start_angle),
                 static_cast<unsigned>(profile.end_angle),
                 static_cast<unsigned>(profile.speed_dps),
                 static_cast<unsigned long>(profile.interval_ms));
    } else {
        const size_t stopped_profile = profile_index_;
        StopProfile(servo);
        running_ = false;
        profile_index_ = (profile_index_ + 1) % kSweepProfiles.size();
        ESP_LOGI(TAG, "Servo profile %u stop, next profile %u",
                 static_cast<unsigned>(stopped_profile),
                 static_cast<unsigned>(profile_index_));
    }
#else
    ESP_LOGW(TAG, "No servo driver enabled");
#endif
}

void ServoTest::OnModeActiveChanged(bool active, Servo* servo_base) {
#if BOARD_SERVO_USE_KPOWER_I2C || BOARD_SERVO_USE_KPOWER_I2C_V2 || BOARD_SERVO_USE_SINOWEALTH
    if (active) {
        if (!mode_active_) {
            mode_active_ = true;
            running_ = false;
            profile_index_ = 0;
            ESP_LOGI(TAG, "Servo mode entered: reset to profile 0 and stay stopped");
        }
        return;
    }

    if (!mode_active_) {
        return;
    }

    if (running_) {
        auto* servo = ResolveServo(servo_base);
        if (servo != nullptr) {
            StopProfile(servo);
        }
        ESP_LOGI(TAG, "Servo mode exited: stopped active profile %u",
                 static_cast<unsigned>(profile_index_));
    } else {
        ESP_LOGI(TAG, "Servo mode exited: already stopped at profile %u",
                 static_cast<unsigned>(profile_index_));
    }

    running_ = false;
    mode_active_ = false;
    profile_index_ = 0;
#else
    (void)active;
    (void)servo_base;
#endif
}

}  // namespace dualeye_test
