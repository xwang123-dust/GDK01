// lvgl_avi.cc
#include "lvgl_avi.h"
#include "perf_diag.h"
#include "system_info.h"
#include <esp_log.h>
#include <esp_timer.h>
#include <cstring>

#define TAG "LvglAvi"


LvglAvi::LvglAvi(const lv_img_dsc_t* img_dsc, int loop_count)
    : avi_decoder_(nullptr), loaded_(false), playing_(false), paused_(false),
      loop_count_(loop_count), remaining_loops_(loop_count), loop_infinite_(loop_count == 0),
      current_buffer_index_(0),
      last_frame_time_(0), frame_interval_us_(0) 
{
    PerfTimer load_timer;
    ESP_LOGD(TAG, "Initializing AVI from image descriptor");
    if (!img_dsc || !img_dsc->data) {
        ESP_LOGE(TAG, "Invalid image descriptor");
        return;
    }
    avi_decoder_ = avi_open(img_dsc->data, img_dsc->data_size);
    if (!avi_decoder_) {
        ESP_LOGE(TAG, "Failed to open AVI from image descriptor");
        return;
    }
    // 初始化图像描述符
    memset(&img_dsc_, 0, sizeof(img_dsc_));
    img_dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    img_dsc_.header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
    img_dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    img_dsc_.header.w = avi_get_width(avi_decoder_);
    img_dsc_.header.h = avi_get_height(avi_decoder_);
    img_dsc_.header.stride = img_dsc_.header.w * 2;
    img_dsc_.data = nullptr;
    img_dsc_.data_size = avi_get_width(avi_decoder_) * avi_get_height(avi_decoder_) * 2;

    // 计算帧间隔
    uint32_t fps = avi_get_fps(avi_decoder_);
    if (fps > 0) {
        frame_interval_us_ = 1000000 / fps;
    } else {
        frame_interval_us_ = 66667; // default 15 fps
    }

    loaded_ = true;
    const uint64_t elapsed_us = load_timer.ElapsedUs();
    ESP_LOGD(TAG, "AVI loaded: %dx%d, %d fps, elapsed %d us",
             img_dsc_.header.w, img_dsc_.header.h, fps, static_cast<int>(elapsed_us));
}

LvglAvi::~LvglAvi() {
    if (avi_decoder_) {
        avi_close(avi_decoder_);
        avi_decoder_ = nullptr;
        loaded_ = false;
    }
    img_dsc_.data = nullptr;  // 防止外部意外使用
}

bool LvglAvi::LoadAvi(const void* data, size_t size) {
    if (!data || size == 0) return false;
    avi_decoder_ = avi_open(static_cast<const uint8_t*>(data), size);
    if (!avi_decoder_) {
        ESP_LOGE(TAG, "Failed to load AVI");
        return false;
    }
    uint32_t fps = avi_get_fps(avi_decoder_);
    if (fps > 0) {
        frame_interval_us_ = 1000000 / fps;
    } else {
        frame_interval_us_ = 66667; // default 15 fps
    }
    loaded_ = true;
    return true;
}

void LvglAvi::Start() {
    if (!loaded_ || !avi_decoder_) {
        ESP_LOGW(TAG, "AVI not loaded, cannot start");
        return;
    }
    playing_ = true;
    paused_ = false;
    last_frame_time_ = esp_timer_get_time();  // 记录起始时间
    // 立即解码第一帧
    NextFrame();
    ESP_LOGD(TAG, "AVI playback started");
}

void LvglAvi::Pause() {
    paused_ = true;
    playing_ = false;  // 可选：根据需求调整
}

void LvglAvi::Resume() {
    if (!loaded_ || !avi_decoder_) {
        ESP_LOGW(TAG, "AVI not loaded, cannot resume");
        return;
    }
    playing_ = true;
    paused_ = false;
    // 不重置时间，按原间隔继续
}

void LvglAvi::Stop() {
    ESP_LOGD(TAG, "AVI playback stopped");
    playing_ = false;
    paused_ = false;
    NextFrame();
    // if (avi_decoder_) {
    //     // avi_close(avi_decoder_);
    //     avi_decoder_ = nullptr;
    //     loaded_ = false;
    // }
}

bool LvglAvi::IsPlaying() const { return playing_ && !paused_; }
bool LvglAvi::IsLoaded() const { return loaded_; }
const lv_img_dsc_t* LvglAvi::image_dsc() const { return loaded_ ? &img_dsc_ : nullptr; }
uint16_t LvglAvi::width() const { return loaded_ ? avi_get_width(avi_decoder_) : 0; }
uint16_t LvglAvi::height() const { return loaded_ ? avi_get_height(avi_decoder_) : 0; }
void LvglAvi::SetLoopCount(int32_t count) { loop_count_ = count; loop_infinite_ = (count == 0); remaining_loops_ = count; }
int32_t LvglAvi::GetLoopCount() const { return loop_count_; }
void LvglAvi::SetFrameCallback(std::function<void()> callback) { frame_callback_ = callback; }

bool LvglAvi::Update() {
    if (!playing_ || paused_ || !avi_decoder_) return false;

    TickAt(esp_timer_get_time());
    return playing_ && !paused_; // 返回是否仍在活动
}

bool LvglAvi::TickAt(int64_t now_us) {
    if (!playing_ || paused_ || !avi_decoder_) return false;

    if (now_us - last_frame_time_ < frame_interval_us_) {
        return false;
    }

    NextFrame();
    last_frame_time_ = now_us;
    return true;
}

bool LvglAvi::StepAt(int64_t now_us) {
    if (!playing_ || paused_ || !avi_decoder_) return false;

    NextFrame();
    last_frame_time_ = now_us;
    return playing_ && !paused_;
}

void LvglAvi::SyncClock(int64_t now_us) {
    last_frame_time_ = now_us;
}

void LvglAvi::NextFrame() {
    int buffer_index = current_buffer_index_;
    PerfTimer decode_timer;
    if (!avi_get_frame(avi_decoder_, buffer_index)) {
        // 当前循环结束
        if (loop_infinite_ || remaining_loops_ > 1) {
            if (!loop_infinite_) {
                remaining_loops_--;
                ESP_LOGD(TAG, "Looping... remaining loops: %d", remaining_loops_);
            }
            avi_reset(avi_decoder_);  // 重置帧索引
            // 重新解码第一帧
            const uint64_t elapsed_us = decode_timer.ElapsedUs();
            if (elapsed_us > 0) {
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kAviDecode, elapsed_us);
            }
            decode_timer.Reset();
            if (!avi_get_frame(avi_decoder_, buffer_index)) {
                ESP_LOGE(TAG, "Failed to decode first frame after reset");
                playing_ = false;
                return;
            }
        } else {
            playing_ = false;
            ESP_LOGD(TAG, "AVI playback finished");
            return;
        }
    }
    const uint64_t elapsed_us = decode_timer.ElapsedUs();
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kAviDecode, elapsed_us);
    }

    img_dsc_.data = avi_get_rgb_buffer(avi_decoder_, buffer_index);
    current_buffer_index_ = (current_buffer_index_ + 1) % 2;

    if (frame_callback_) {
        frame_callback_();
    }
}
