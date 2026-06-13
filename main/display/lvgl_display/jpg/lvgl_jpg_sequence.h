#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include <lvgl.h>

#include "display/lvgl_display/animation/frame_animation.h"

class LvglJpgSequence : public FrameAnimation {
public:
    struct FrameData {
        const uint8_t* data = nullptr;
        size_t size = 0;
    };

    LvglJpgSequence(const std::vector<FrameData>& frames, uint32_t fps, int loop_count = 0);
    ~LvglJpgSequence() override;

    bool IsLoaded() const override;
    bool IsPlaying() const override;
    uint16_t width() const override;
    uint16_t height() const override;
    const lv_img_dsc_t* image_dsc() const override;

    void Start() override;
    void Pause() override;
    void Resume() override;
    void Stop() override;

    void SetLoopCount(int32_t count) override;
    int32_t GetLoopCount() const override;
    void SetFrameCallback(std::function<void()> callback) override;

    bool Update() override;
    bool TickAt(int64_t now_us) override;
    bool StepAt(int64_t now_us) override;
    void SyncClock(int64_t now_us) override;

    static bool ProbeFrame(const FrameData& frame, uint16_t& width, uint16_t& height);
    static bool DecodeFrameToBuffer(const FrameData& frame,
                                    uint16_t expected_width,
                                    uint16_t expected_height,
                                    uint8_t* outbuf,
                                    size_t out_size);
    static bool DecodeFrameToBufferWithStride(const FrameData& frame,
                                              uint16_t expected_width,
                                              uint16_t expected_height,
                                              uint8_t* outbuf,
                                              size_t out_size,
                                              size_t out_stride,
                                              uint8_t* scratch_buf = nullptr,
                                              size_t scratch_size = 0,
                                              uint64_t* scatter_copy_us = nullptr);

private:
    bool DecodeFrame(size_t index);
    bool DecodeCurrentFrame();
    bool ValidateFrames();

    std::vector<FrameData> frames_;
    lv_img_dsc_t image_dsc_ = {};
    uint8_t* rgb_buffer_ = nullptr;
    bool loaded_ = false;
    bool playing_ = false;
    bool paused_ = false;
    int32_t loop_count_ = 0;
    int32_t remaining_loops_ = 0;
    bool loop_infinite_ = true;
    size_t current_frame_index_ = 0;
    int64_t last_frame_time_ = 0;
    int64_t frame_interval_us_ = 0;
    std::function<void()> frame_callback_;
};
