#pragma once

#include <cstdint>
#include <functional>

#include "../config.h"

namespace dualeye_test {

class TestModeManager {
public:
    enum class Mode : uint8_t {
        kNormal = 0,
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
        kAvi,
#endif
#if BOARD_TEST_MODE_JPG_SHARED_ENABLE == 1
        kJpgShared,
#endif
#if BOARD_TEST_MODE_JPG_DUAL_ENABLE == 1
        kJpgDual,
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
        kServo,
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
        kDisplay,
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
        kMc34x9Dump,
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
        kBmm350Dump,
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
        kAw9320xDump,
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
        kAudioHttpDump,
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
        kBatteryInfo,
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
        kSn,
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
        // Keep TEST_DEEP_SLEEP as the last test mode. Do not reorder.
        kDeepSleep,
#endif
        kModeCount,
    };

    struct Handlers {
        std::function<void()> on_normal_click;
#if BOARD_TEST_MODE_AVI_ENABLE == 1 && !defined(XIAOZHI_DISABLE_GIF_AVI)
        std::function<void()> on_avi_click;
#endif
#if BOARD_TEST_MODE_JPG_SHARED_ENABLE == 1
        std::function<void()> on_jpg_shared_click;
#endif
#if BOARD_TEST_MODE_JPG_DUAL_ENABLE == 1
        std::function<void()> on_jpg_dual_click;
#endif
#if BOARD_TEST_MODE_SERVO_ENABLE == 1
        std::function<void()> on_servo_click;
#endif
#if BOARD_TEST_MODE_DISPLAY_ENABLE == 1
        std::function<void()> on_display_click;
#endif
#if BOARD_TEST_MODE_MC34X9_DUMP_ENABLE == 1
        std::function<void()> on_mc34x9_dump_click;
#endif
#if BOARD_TEST_MODE_BMM350_DUMP_ENABLE == 1
        std::function<void()> on_bmm350_dump_click;
#endif
#if BOARD_TEST_MODE_TOUCH_DUMP_ENABLE == 1
        std::function<void()> on_aw9320x_dump_click;
#endif
#if BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE == 1
        std::function<void()> on_audio_http_dump_click;
#endif
#if BOARD_TEST_MODE_BATTERY_ENABLE == 1
        std::function<void()> on_battery_click;
#endif
#if BOARD_TEST_MODE_SN_ENABLE == 1
        std::function<void()> on_sn_click;
#endif
#if BOARD_TEST_MODE_DEEP_SLEEP_ENABLE == 1
        std::function<void()> on_deep_sleep_click;
#endif
        std::function<void(Mode mode, const char* mode_name)> on_mode_changed;
    };

    explicit TestModeManager(Handlers handlers);

    void HandleSingleClick();
    void HandleLongPress();
    void SetMode(Mode mode);

    Mode GetMode() const { return mode_; }
    const char* GetModeName() const;

private:
    static bool IsModeEnabled(Mode mode);
    static const char* ModeToName(Mode mode);
    Mode NextMode(Mode current) const;
    void RunCurrentModeAction();

    Handlers handlers_;
    Mode mode_ = Mode::kNormal;
};

}  // namespace dualeye_test
