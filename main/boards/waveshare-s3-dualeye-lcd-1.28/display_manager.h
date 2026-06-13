#pragma once
#include <cstddef>
#include <cstdint>

namespace dualeye::display {

struct SleepFlushGateState {
    bool flush_blocked = false;
    uint32_t in_flight_flushes = 0;
};

constexpr bool CanSubmitSleepManagedFlush(const SleepFlushGateState& state) {
    return !state.flush_blocked;
}

constexpr bool CanEnterSleepWithFlushState(const SleepFlushGateState& state) {
    return state.flush_blocked && state.in_flight_flushes == 0;
}

constexpr bool CanActivatePatchSwitch(size_t bound_display_count, size_t target_display_count) {
    return target_display_count > 0 && bound_display_count == target_display_count;
}

constexpr bool IsPatchBufferRegionValid(uint16_t canvas_width,
                                        uint16_t canvas_height,
                                        size_t full_size,
                                        uint16_t x,
                                        uint16_t y,
                                        uint16_t width,
                                        uint16_t height) {
    if (canvas_width == 0 || canvas_height == 0 || full_size == 0 || width == 0 || height == 0) {
        return false;
    }
    if (x >= canvas_width || y >= canvas_height) {
        return false;
    }
    if ((static_cast<size_t>(x) + width) > canvas_width || (static_cast<size_t>(y) + height) > canvas_height) {
        return false;
    }

    const size_t stride = static_cast<size_t>(canvas_width) * 2;
    const size_t last_row_offset = static_cast<size_t>(y + height - 1) * stride;
    const size_t last_pixel_end = (static_cast<size_t>(x) + width) * 2;
    return (last_row_offset + last_pixel_end) <= full_size;
}

}  // namespace dualeye::display

#ifndef DISPLAY_MANAGER_HOST_TEST_ONLY

#include "display.h"
#include "display/lcd_display.h"
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
#include "display/lvgl_display/avi/lvgl_avi.h"
#endif
#include "display/lvgl_display/jpg/lvgl_jpg_sequence.h"
#include <freertos/semphr.h>
#include <vector>
#include <memory>

class DisplayManager : public Display {
private:
    static std::vector<Display*> displays_;
    static Display* primary_display_;
    static SemaphoreHandle_t state_mutex_;
    static void timer_cb(lv_timer_t* timer);
    void onTimer();
    lv_timer_t* unified_timer_ = nullptr;

    // 静态成员：共享 AVI 控制器、使用计数、当前表情名称
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    static std::unique_ptr<LvglAvi> shared_avi_;
    static std::unique_ptr<LvglAvi> shared_left_avi_;
    static std::unique_ptr<LvglAvi> shared_right_avi_;
    static int shared_avi_users_;
    static std::string shared_emotion_;
    static bool shared_dual_independent_mode_;
    static bool shared_dual_split_mode_;
    static std::vector<lv_img_dsc_t> shared_frame_views_;
    static std::vector<uint32_t> shared_frame_x_offsets_;
#endif
    struct JpgSequenceState {
        std::vector<LvglJpgSequence::FrameData> frames;
        uint32_t fps = 15;
        int32_t loop_count = 0;
        int32_t remaining_loops = 0;
        bool loop_infinite = true;
        size_t current_frame = 0;
        int64_t last_frame_time_us = 0;
        int64_t frame_interval_us = 66667;
        uint16_t width = 0;
        uint16_t height = 0;
        bool valid = false;
    };
    struct JpgDisplayBufferSet {
        uint8_t* buffers[2] = {nullptr, nullptr};
        int front_index = 0;
        int back_index = 1;
        lv_img_dsc_t image_dsc = {};
        uint16_t width = 0;
        uint16_t height = 0;
        size_t buffer_size = 0;
        uint16_t capacity_width = 0;
        uint16_t capacity_height = 0;
        size_t capacity_size = 0;
    };
    struct JpgPatchAnimationState {
        JpgPatchAnimationDescriptor animation;
        int32_t remaining_loops = 0;
        bool loop_infinite = true;
        size_t current_frame = 0;
        int64_t last_frame_time_us = 0;
        int64_t frame_interval_us = 66667;
        bool completed = false;
        bool valid = false;
    };
    struct JpgPatchDisplayBuffers {
        uint8_t* front_full = nullptr;
        uint8_t* back_full = nullptr;
        uint8_t* patch_scratch = nullptr;
        size_t full_size = 0;
        size_t patch_scratch_size = 0;
        uint16_t width = 0;
        uint16_t height = 0;
        uint16_t capacity_width = 0;
        uint16_t capacity_height = 0;
        size_t capacity_full_size = 0;
        size_t capacity_patch_scratch_size = 0;
    };
    static bool shared_jpg_same_mode_;
    static bool shared_jpg_dual_mode_;
    static JpgSequenceState shared_same_jpg_state_;
    static JpgSequenceState shared_left_jpg_state_;
    static JpgSequenceState shared_right_jpg_state_;
    static std::vector<JpgDisplayBufferSet> shared_jpg_buffers_;
    static bool shared_jpg_patch_same_mode_;
    static bool shared_jpg_patch_dual_mode_;
    static JpgPatchAnimationState shared_same_patch_state_;
    static JpgPatchAnimationState shared_left_patch_state_;
    static JpgPatchAnimationState shared_right_patch_state_;
    enum class PendingPatchSwitchKind : uint8_t {
        kNone = 0,
        kSharedSame,
        kSharedDual,
    };
    struct PendingPatchSwitchRequest {
        PendingPatchSwitchKind kind = PendingPatchSwitchKind::kNone;
        uint64_t primary_signature = 0;
        uint64_t secondary_signature = 0;
        int64_t queued_at_us = 0;
    };
    static PendingPatchSwitchRequest pending_patch_switch_request_;
    static JpgPatchAnimationState pending_same_patch_state_;
    static JpgPatchAnimationState pending_left_patch_state_;
    static JpgPatchAnimationState pending_right_patch_state_;
    static std::vector<JpgPatchDisplayBuffers> shared_patch_buffers_;
    static void ClearPendingPatchSwitch();
    static bool PendingPatchSwitchMatches(PendingPatchSwitchKind kind,
                                          uint64_t primary_signature,
                                          uint64_t secondary_signature = 0);
    static bool ResolveDualEmotionNames(const char* emotion, std::string& left_emotion, std::string& right_emotion);
    static bool TrySetSharedEmotion(const char* emotion);
    static void ExitSharedJpgMode();
    static void ExitSharedJpgPatchMode();
    static void ResetJpgSequenceState(JpgSequenceState& state);
    static void ResetJpgPatchAnimationState(JpgPatchAnimationState& state);
    static bool PrepareJpgSequenceState(JpgSequenceState& state, const JpgSequenceDescriptor& sequence);
    static bool PrepareJpgPatchAnimationState(JpgPatchAnimationState& state, const JpgPatchAnimationDescriptor& animation);
    static bool PreallocateDisplayJpgBuffers(size_t display_index);
    static bool PreallocatePatchDisplayBuffers(size_t display_index);
    static bool EnsureDisplayJpgBuffers(size_t display_index, uint16_t width, uint16_t height);
    static void FreeDisplayJpgBuffers(JpgDisplayBufferSet& buffer_set);
    static bool EnsurePatchDisplayBuffers(size_t display_index, uint16_t width, uint16_t height, size_t patch_scratch_size);
    static void FreePatchDisplayBuffers(JpgPatchDisplayBuffers& buffer_set);
    static bool DecodeSharedJpgFrame(JpgSequenceState& state, int64_t now_us);
    static bool DecodeDualJpgFrame(JpgSequenceState& state, size_t display_index, int64_t now_us);
    static bool AdvanceJpgSequence(JpgSequenceState& state, int64_t now_us);
    static const lv_img_dsc_t* GetDisplayJpgFrame(size_t display_index);
    static bool PreparePatchAnimationDisplay(size_t display_index, const JpgPatchAnimationState& state);
    static bool ApplyPendingPatchSwitch(int64_t now_us);
    static bool ApplyPatchFrameToDisplay(size_t display_index, const JpgPatchFrame& frame);
    static bool ApplySharedPatchFrameToDisplays(const JpgPatchFrame& frame);
    static bool CommitPatchAreaToDisplay(size_t display_index, const JpgPatchRect& rect);
    static bool StepPatchAnimationFrame(JpgPatchAnimationState& state, size_t display_index, int64_t now_us);
    static bool AdvancePatchAnimationState(JpgPatchAnimationState& state, int64_t now_us);
    static void EnsureStateMutex();
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    static void RebuildSharedFrameViews();
    static const lv_img_dsc_t* GetDisplaySharedFrame(size_t display_index, const lv_img_dsc_t* base_frame);
#endif
    static void ExitSharedMode();

public:
    static void AddDisplay(Display* display);
    
    static void RemoveDisplay(Display* display);
    
    static size_t GetDisplayCount();
    
    static Display* GetPrimaryDisplay();
    
    static const std::vector<Display*>& GetAllDisplays();

    //The Display interface implementation is applied to all screens    
    virtual void SetStatus(const char* status) override;
    virtual void ShowNotification(const char* message, int duration_ms) override;
    virtual void ShowNotification(const std::string& notification, int duration_ms) override;
    virtual void SetEmotion(const char* emotion) override;
    virtual void SetSharedEmotion(const char* emotion) override;
    virtual void SetSharedJpgSequence(const JpgSequenceDescriptor& sequence) override;
    virtual void SetDualJpgSequence(const JpgSequenceDescriptor& left, const JpgSequenceDescriptor& right) override;
    virtual void SetSharedJpgPatchAnimation(const JpgPatchAnimationDescriptor& animation) override;
    virtual void SetDualJpgPatchAnimation(const JpgPatchAnimationDescriptor& left, const JpgPatchAnimationDescriptor& right) override;
    virtual void SetChatMessage(const char* role, const char* content) override;   
    virtual void SetTheme(Theme* theme) override;
    virtual Theme* GetTheme() override;
    virtual void UpdateStatusBar(bool update_all = false) override;   
    virtual void SetPowerSaveMode(bool on) override;
    void SetPanelPower(bool on);
    bool PrepareForLightSleep(uint32_t timeout_ms);
    void RestoreAfterLightSleep();
    
    virtual bool Lock(int timeout_ms = 0) override;
    virtual void Unlock() override;
    void InitUnifiedTimer();

private:
    static void SetSharedEmotionStatic(const char* emotion);
    static void SetSharedJpgSequenceStatic(const JpgSequenceDescriptor& sequence);
    static void SetDualJpgSequenceStatic(const JpgSequenceDescriptor& left, const JpgSequenceDescriptor& right);
    static void SetSharedJpgPatchAnimationStatic(const JpgPatchAnimationDescriptor& animation);
    static void SetDualJpgPatchAnimationStatic(const JpgPatchAnimationDescriptor& left, const JpgPatchAnimationDescriptor& right);
};
//SPI LCD display extended
class SpiLcdDisplayExtended : public LcdDisplay {
public:
    SpiLcdDisplayExtended(esp_lcd_panel_io_handle_t panel_io, 
                         esp_lcd_panel_handle_t panel,
                         int width, int height, 
                         int offset_x, int offset_y,
                         bool mirror_x, bool mirror_y, 
                         bool swap_xy,
                         const lcd_flush_sync_cfg_t* sync_cfg = nullptr
                        ); 
    ~SpiLcdDisplayExtended() override;
    bool BlockFlushAndWaitIdle(uint32_t timeout_ms);
    void ResumeFlush();

private:
    struct FlushContext;
    FlushContext* flush_ctx_ = nullptr;

    static bool OnColorTransDone(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t* edata, void* user_ctx);
    static void FlushCallback(lv_display_t* drv, const lv_area_t* area, uint8_t* color_map);

};

#endif  // DISPLAY_MANAGER_HOST_TEST_ONLY
