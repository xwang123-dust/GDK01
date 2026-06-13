#pragma once

#include <cstdint>
#include <functional>

#include <lvgl.h>

class FrameAnimation {
public:
    virtual ~FrameAnimation() = default;

    virtual bool IsLoaded() const = 0;
    virtual bool IsPlaying() const = 0;
    virtual uint16_t width() const = 0;
    virtual uint16_t height() const = 0;
    virtual const lv_img_dsc_t* image_dsc() const = 0;

    virtual void Start() = 0;
    virtual void Pause() = 0;
    virtual void Resume() = 0;
    virtual void Stop() = 0;

    virtual void SetLoopCount(int32_t count) = 0;
    virtual int32_t GetLoopCount() const = 0;
    virtual void SetFrameCallback(std::function<void()> callback) = 0;

    virtual bool Update() = 0;
    virtual bool TickAt(int64_t now_us) = 0;
    virtual bool StepAt(int64_t now_us) = 0;
    virtual void SyncClock(int64_t now_us) = 0;
};
