#include "test_mode_manager.h"

#include <esp_log.h>
#include <utility>

namespace dualeye_test {

namespace {
constexpr const char* TAG = "dualeye_test_mode";
}

TestModeManager::TestModeManager(Handlers handlers) : handlers_(std::move(handlers)) {
}

bool TestModeManager::IsModeEnabled(Mode mode) {
    switch (mode) {
    case Mode::kNormal:
        return true;
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
    case Mode::kAvi:
        return true;
#endif
#if BOARD_TEST_MODE_JPG_SHARED_ENABLE == 1
    case Mode::kJpgShared:
        return true;
#endif
#if BOARD_TEST_MODE_JPG_DUAL_ENABLE == 1
    case Mode::kJpgDual:
        return true;
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
    case Mode::kServo:
        return true;
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
    case Mode::kDisplay:
        return true;
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    case Mode::kMc34x9Dump:
        return true;
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
    case Mode::kBmm350Dump:
        return true;
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    case Mode::kAw9320xDump:
        return true;
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
    case Mode::kAudioHttpDump:
        return true;
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
    case Mode::kBatteryInfo:
        return true;
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
    case Mode::kSn:
        return true;
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
    case Mode::kDeepSleep:
        return true;
#endif
    case Mode::kModeCount:
        return false;
    }

    return false;
}

const char* TestModeManager::ModeToName(Mode mode) {
    switch (mode) {
    case Mode::kNormal:
        return "NORMAL";
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
    case Mode::kAvi:
        return "TEST_AVI";
#endif
#if BOARD_TEST_MODE_JPG_SHARED_ENABLE == 1
    case Mode::kJpgShared:
        return "TEST_JPG_SHARED";
#endif
#if BOARD_TEST_MODE_JPG_DUAL_ENABLE == 1
    case Mode::kJpgDual:
        return "TEST_JPG_DUAL";
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
    case Mode::kServo:
        return "TEST_SERVO";
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
    case Mode::kDisplay:
        return "TEST_DISPLAY";
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    case Mode::kMc34x9Dump:
        return "TEST_MC34X9_DUMP";
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
    case Mode::kBmm350Dump:
        return "TEST_BMM350_DUMP";
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    case Mode::kAw9320xDump:
        return "TEST_AW9320X_DUMP";
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
    case Mode::kAudioHttpDump:
        return "TEST_AUDIO_HTTP_DUMP";
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
    case Mode::kBatteryInfo:
        return "TEST_BATTERY_INFO";
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
    case Mode::kSn:
        return "TEST_SN";
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
    case Mode::kDeepSleep:
        return "TEST_DEEP_SLEEP";
#endif
    case Mode::kModeCount:
        return "UNKNOWN";
    }

    return "UNKNOWN";
}

TestModeManager::Mode TestModeManager::NextMode(Mode current) const {
    const int count = static_cast<int>(Mode::kModeCount);
    const int start = static_cast<int>(current);
    for (int step = 1; step < count; ++step) {
        Mode candidate = static_cast<Mode>((start + step) % count);
        if (IsModeEnabled(candidate)) {
            return candidate;
        }
    }
    return current;
}

void TestModeManager::RunCurrentModeAction() {
    switch (mode_) {
    case Mode::kNormal:
        if (handlers_.on_normal_click) {
            handlers_.on_normal_click();
        }
        break;
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
    case Mode::kAvi:
        if (handlers_.on_avi_click) {
            handlers_.on_avi_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_JPG_SHARED_ENABLE == 1
    case Mode::kJpgShared:
        if (handlers_.on_jpg_shared_click) {
            handlers_.on_jpg_shared_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_JPG_DUAL_ENABLE == 1
    case Mode::kJpgDual:
        if (handlers_.on_jpg_dual_click) {
            handlers_.on_jpg_dual_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
    case Mode::kServo:
        if (handlers_.on_servo_click) {
            handlers_.on_servo_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
    case Mode::kDisplay:
        if (handlers_.on_display_click) {
            handlers_.on_display_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
    case Mode::kMc34x9Dump:
        if (handlers_.on_mc34x9_dump_click) {
            handlers_.on_mc34x9_dump_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
    case Mode::kBmm350Dump:
        if (handlers_.on_bmm350_dump_click) {
            handlers_.on_bmm350_dump_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
    case Mode::kAw9320xDump:
        if (handlers_.on_aw9320x_dump_click) {
            handlers_.on_aw9320x_dump_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
    case Mode::kAudioHttpDump:
        if (handlers_.on_audio_http_dump_click) {
            handlers_.on_audio_http_dump_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
    case Mode::kBatteryInfo:
        if (handlers_.on_battery_click) {
            handlers_.on_battery_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
    case Mode::kSn:
        if (handlers_.on_sn_click) {
            handlers_.on_sn_click();
        }
        break;
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
    case Mode::kDeepSleep:
        if (handlers_.on_deep_sleep_click) {
            handlers_.on_deep_sleep_click();
        }
        break;
#endif
    case Mode::kModeCount:
        break;
    }
}

void TestModeManager::HandleSingleClick() {
    RunCurrentModeAction();
}

void TestModeManager::HandleLongPress() {
    Mode next = NextMode(mode_);
    if (next == mode_) {
        return;
    }

    mode_ = next;
    if (handlers_.on_mode_changed) {
        handlers_.on_mode_changed(mode_, ModeToName(mode_));
    } else {
        ESP_LOGI(TAG, "Mode switched to %s", ModeToName(mode_));
    }

}

void TestModeManager::SetMode(Mode mode) {
    if (!IsModeEnabled(mode) || mode == mode_) {
        return;
    }
    mode_ = mode;
    if (handlers_.on_mode_changed) {
        handlers_.on_mode_changed(mode_, ModeToName(mode_));
    } else {
        ESP_LOGI(TAG, "Mode switched to %s", ModeToName(mode_));
    }
}

const char* TestModeManager::GetModeName() const {
    return ModeToName(mode_);
}

}  // namespace dualeye_test
