// lvgl_avi.h
#ifndef LVGL_AVI_H
#define LVGL_AVI_H

#include <lvgl.h>
#include <functional>
#include "avi_dec.h"

class LvglAvi {
public:
    // 构造函数添加 loop_count 参数（默认0无限循环）
    LvglAvi(const lv_img_dsc_t* img_dsc, int loop_count = 0);
    ~LvglAvi();

    bool IsLoaded() const;
    bool IsPlaying() const;
    uint16_t width() const;
    uint16_t height() const;
    const lv_img_dsc_t* image_dsc() const;

    // 控制播放（不再创建定时器）
    void Start();          // 开始播放（设置状态和初始时间）
    void Pause();
    void Resume();
    void Stop();

    // 设置循环次数
    void SetLoopCount(int32_t count);
    int32_t GetLoopCount() const;

    // 设置帧回调（用于更新 LVGL 图像）
    void SetFrameCallback(std::function<void()> callback);

    // 由外部定时器调用的更新方法，返回是否仍在播放
    bool Update();

private:
    bool LoadAvi(const void* data, size_t size);
    void NextFrame();   // 实际解码下一帧（内部调用）

    avi_decoder_t* avi_decoder_;
    lv_img_dsc_t img_dsc_;
    bool loaded_;
    bool playing_;
    bool paused_;

    int32_t loop_count_;      // 用户设置的总循环次数（0=无限）
    int32_t remaining_loops_; // 剩余循环次数
    bool loop_infinite_;      // 是否为无限循环

    int current_buffer_index_; // 当前前台缓冲区索引
    std::function<void()> frame_callback_;

    // 新增：时间控制
    int64_t last_frame_time_;      // 上次解码时间（微秒）
    int64_t frame_interval_us_;    // 帧间隔（微秒）
};

#endif // LVGL_AVI_H