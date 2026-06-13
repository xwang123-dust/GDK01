#include "lvgl_jpg_sequence.h"
#include "perf_diag.h"
#include "system_info.h"

#include <cstring>

#include <esp_heap_caps.h>
#include <esp_jpeg_dec.h>
#include <esp_log.h>
#include <esp_memory_utils.h>
#include <esp_timer.h>

namespace {

constexpr const char* kTag = "LvglJpgSequence";
constexpr size_t kJpegBufferAlign = 16;
constexpr int64_t kDiagAggregateWindowUs = 3000000;

const char* ClassifyPointerMemory(const void* ptr) {
    if (ptr == nullptr) {
        return "null";
    }
    if (esp_ptr_external_ram(ptr)) {
        return "psram";
    }
    if (esp_ptr_in_drom(ptr)) {
        return "drom";
    }
    if (esp_ptr_in_dram(ptr)) {
        return "dram";
    }
    return "other";
}

struct JpgDecodeWindowStats {
    int64_t window_start_us = 0;
    uint64_t count = 0;
    uint64_t total_parse_us = 0;
    uint64_t total_process_us = 0;
    uint64_t total_total_us = 0;
    uint64_t max_parse_us = 0;
    uint64_t max_process_us = 0;
    uint64_t max_total_us = 0;
    uint64_t total_blocks = 0;
    uint32_t max_blocks = 0;
    uint32_t drom_src_count = 0;
    uint32_t psram_out_count = 0;
    const char* last_src_mem = "unknown";
    const char* last_out_mem = "unknown";
    uint32_t last_size = 0;
    uint16_t last_width = 0;
    uint16_t last_height = 0;
};

struct JpgStrideCopyWindowStats {
    int64_t window_start_us = 0;
    uint64_t count = 0;
    uint64_t total_copy_us = 0;
    uint64_t max_copy_us = 0;
    uint64_t total_packed_bytes = 0;
    uint64_t max_packed_bytes = 0;
    uint32_t allocated_scratch_count = 0;
    const char* last_src_mem = "unknown";
    const char* last_out_mem = "unknown";
    const char* last_scratch_mem = "unknown";
    uint32_t last_out_stride = 0;
};

JpgDecodeWindowStats g_jpg_decode_window = {};
JpgStrideCopyWindowStats g_jpg_stride_copy_window = {};

void UpdateWindowMax(uint64_t& current_max, uint64_t value) {
    if (value > current_max) {
        current_max = value;
    }
}

void RecordJpgDecodeWindow(const char* src_mem,
                           const char* out_mem,
                           uint32_t size,
                           uint16_t width,
                           uint16_t height,
                           uint64_t parse_us,
                           uint64_t process_us,
                           uint64_t total_us,
                           uint32_t blocks) {
    const int64_t now_us = PerfNowUs();
    auto& stats = g_jpg_decode_window;
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.count++;
    stats.total_parse_us += parse_us;
    stats.total_process_us += process_us;
    stats.total_total_us += total_us;
    stats.total_blocks += blocks;
    stats.last_src_mem = src_mem != nullptr ? src_mem : "unknown";
    stats.last_out_mem = out_mem != nullptr ? out_mem : "unknown";
    stats.last_size = size;
    stats.last_width = width;
    stats.last_height = height;
    stats.drom_src_count += (src_mem != nullptr && std::strcmp(src_mem, "drom") == 0) ? 1U : 0U;
    stats.psram_out_count += (out_mem != nullptr && std::strcmp(out_mem, "psram") == 0) ? 1U : 0U;
    UpdateWindowMax(stats.max_parse_us, parse_us);
    UpdateWindowMax(stats.max_process_us, process_us);
    UpdateWindowMax(stats.max_total_us, total_us);
    if (blocks > stats.max_blocks) {
        stats.max_blocks = blocks;
    }

    if ((now_us - stats.window_start_us) < kDiagAggregateWindowUs) {
        return;
    }

    ESP_LOGI(kTag,
             "display_diag: jpg_decode_window window_ms=%lu count=%lu avg_parse_us=%lu max_parse_us=%lu avg_process_us=%lu max_process_us=%lu avg_total_us=%lu max_total_us=%lu avg_blocks=%.2f max_blocks=%lu drom_src=%lu psram_out=%lu last_src_mem=%s last_out_mem=%s last_size=%lu last_expected=%ux%u",
             static_cast<unsigned long>((now_us - stats.window_start_us) / 1000),
             static_cast<unsigned long>(stats.count),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_parse_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_parse_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_process_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_process_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_total_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_total_us),
             stats.count != 0 ? (static_cast<double>(stats.total_blocks) / static_cast<double>(stats.count)) : 0.0,
             static_cast<unsigned long>(stats.max_blocks),
             static_cast<unsigned long>(stats.drom_src_count),
             static_cast<unsigned long>(stats.psram_out_count),
             stats.last_src_mem,
             stats.last_out_mem,
             static_cast<unsigned long>(stats.last_size),
             static_cast<unsigned>(stats.last_width),
             static_cast<unsigned>(stats.last_height));
    stats = {};
    stats.window_start_us = now_us;
}

void RecordJpgStrideCopyWindow(const char* src_mem,
                               const char* out_mem,
                               const char* scratch_mem,
                               uint32_t packed_bytes,
                               uint32_t out_stride,
                               uint64_t copy_us,
                               bool allocated_scratch) {
    const int64_t now_us = PerfNowUs();
    auto& stats = g_jpg_stride_copy_window;
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.count++;
    stats.total_copy_us += copy_us;
    stats.total_packed_bytes += packed_bytes;
    stats.last_src_mem = src_mem != nullptr ? src_mem : "unknown";
    stats.last_out_mem = out_mem != nullptr ? out_mem : "unknown";
    stats.last_scratch_mem = scratch_mem != nullptr ? scratch_mem : "unknown";
    stats.last_out_stride = out_stride;
    stats.allocated_scratch_count += allocated_scratch ? 1U : 0U;
    UpdateWindowMax(stats.max_copy_us, copy_us);
    UpdateWindowMax(stats.max_packed_bytes, packed_bytes);

    if ((now_us - stats.window_start_us) < kDiagAggregateWindowUs) {
        return;
    }

    ESP_LOGI(kTag,
             "display_diag: jpg_stride_copy_window window_ms=%lu count=%lu avg_copy_us=%lu max_copy_us=%lu avg_packed_bytes=%lu max_packed_bytes=%lu allocated_scratch=%lu last_src_mem=%s last_out_mem=%s last_scratch_mem=%s last_out_stride=%lu",
             static_cast<unsigned long>((now_us - stats.window_start_us) / 1000),
             static_cast<unsigned long>(stats.count),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_copy_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_copy_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_packed_bytes / stats.count) : 0),
             static_cast<unsigned long>(stats.max_packed_bytes),
             static_cast<unsigned long>(stats.allocated_scratch_count),
             stats.last_src_mem,
             stats.last_out_mem,
             stats.last_scratch_mem,
             static_cast<unsigned long>(stats.last_out_stride));
    stats = {};
    stats.window_start_us = now_us;
}

static void* JpgAlignedCallocPsram(size_t size, size_t align) {
    void* ptr = heap_caps_aligned_alloc(align, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != nullptr) {
        std::memset(ptr, 0, size);
    }
    return ptr;
}

static void* JpgAlignedAlloc(size_t size, size_t align) {
#if CONFIG_SPIRAM
    void* ptr = heap_caps_aligned_alloc(align, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != nullptr) {
        return ptr;
    }
#endif
    return heap_caps_aligned_alloc(align, size, MALLOC_CAP_8BIT);
}

static bool IsJpgBufferAligned(const void* ptr) {
    return ptr != nullptr &&
           (reinterpret_cast<uintptr_t>(ptr) & (static_cast<uintptr_t>(kJpegBufferAlign) - 1U)) == 0;
}

static jpeg_dec_handle_t GetSharedJpegDecoder() {
    static jpeg_dec_handle_t handle = nullptr;
    if (handle != nullptr) {
        return handle;
    }

    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    if (jpeg_dec_open(&config, &handle) != ESP_OK) {
        ESP_LOGE(kTag, "jpeg_dec_open failed");
        return nullptr;
    }
    return handle;
}

}  // namespace

LvglJpgSequence::LvglJpgSequence(const std::vector<FrameData>& frames, uint32_t fps, int loop_count)
    : frames_(frames),
      loop_count_(loop_count),
      remaining_loops_(loop_count),
      loop_infinite_(loop_count == 0),
      frame_interval_us_(fps > 0 ? (1000000LL / static_cast<int64_t>(fps)) : 66667LL) {
    loaded_ = ValidateFrames();
}

LvglJpgSequence::~LvglJpgSequence() {
    if (rgb_buffer_ != nullptr) {
        heap_caps_free(rgb_buffer_);
        rgb_buffer_ = nullptr;
    }
    image_dsc_.data = nullptr;
}

bool LvglJpgSequence::IsLoaded() const {
    return loaded_;
}

bool LvglJpgSequence::IsPlaying() const {
    return playing_ && !paused_;
}

uint16_t LvglJpgSequence::width() const {
    return loaded_ ? image_dsc_.header.w : 0;
}

uint16_t LvglJpgSequence::height() const {
    return loaded_ ? image_dsc_.header.h : 0;
}

const lv_img_dsc_t* LvglJpgSequence::image_dsc() const {
    return loaded_ ? &image_dsc_ : nullptr;
}

void LvglJpgSequence::Start() {
    if (!loaded_) {
        ESP_LOGW(kTag, "JPG sequence is not loaded");
        return;
    }

    playing_ = true;
    paused_ = false;
    last_frame_time_ = esp_timer_get_time();
    current_frame_index_ = 0;
    DecodeCurrentFrame();
}

void LvglJpgSequence::Pause() {
    paused_ = true;
    playing_ = false;
}

void LvglJpgSequence::Resume() {
    if (!loaded_) {
        return;
    }
    playing_ = true;
    paused_ = false;
}

void LvglJpgSequence::Stop() {
    playing_ = false;
    paused_ = false;
    current_frame_index_ = 0;
    if (loaded_) {
        DecodeCurrentFrame();
    }
}

void LvglJpgSequence::SetLoopCount(int32_t count) {
    loop_count_ = count;
    loop_infinite_ = (count == 0);
    remaining_loops_ = count;
}

int32_t LvglJpgSequence::GetLoopCount() const {
    return loop_count_;
}

void LvglJpgSequence::SetFrameCallback(std::function<void()> callback) {
    frame_callback_ = std::move(callback);
}

bool LvglJpgSequence::Update() {
    if (!playing_ || paused_) {
        return false;
    }

    TickAt(esp_timer_get_time());
    return playing_ && !paused_;
}

bool LvglJpgSequence::TickAt(int64_t now_us) {
    if (!playing_ || paused_) {
        return false;
    }
    if (now_us - last_frame_time_ < frame_interval_us_) {
        return false;
    }

    return StepAt(now_us);
}

bool LvglJpgSequence::StepAt(int64_t now_us) {
    if (!playing_ || paused_) {
        return false;
    }

    last_frame_time_ = now_us;
    current_frame_index_++;
    if (current_frame_index_ >= frames_.size()) {
        if (loop_infinite_ || remaining_loops_ > 1) {
            if (!loop_infinite_) {
                remaining_loops_--;
            }
            current_frame_index_ = 0;
        } else {
            playing_ = false;
            current_frame_index_ = frames_.empty() ? 0 : (frames_.size() - 1);
            return false;
        }
    }

    return DecodeCurrentFrame();
}

void LvglJpgSequence::SyncClock(int64_t now_us) {
    last_frame_time_ = now_us;
}

bool LvglJpgSequence::DecodeFrame(size_t index) {
    if (index >= frames_.size() || rgb_buffer_ == nullptr) {
        return false;
    }

    if (!DecodeFrameToBuffer(frames_[index],
                             image_dsc_.header.w,
                             image_dsc_.header.h,
                             rgb_buffer_,
                             image_dsc_.data_size)) {
        return false;
    }

    image_dsc_.data = rgb_buffer_;
    if (frame_callback_) {
        frame_callback_();
    }
    return true;
}

bool LvglJpgSequence::DecodeCurrentFrame() {
    return DecodeFrame(current_frame_index_);
}

bool LvglJpgSequence::ValidateFrames() {
    if (frames_.empty()) {
        ESP_LOGW(kTag, "JPG sequence has no frames");
        return false;
    }

    uint16_t width = 0;
    uint16_t height = 0;
    if (!ProbeFrame(frames_.front(), width, height)) {
        return false;
    }

    std::memset(&image_dsc_, 0, sizeof(image_dsc_));
    image_dsc_.header.magic = LV_IMAGE_HEADER_MAGIC;
    image_dsc_.header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
    image_dsc_.header.cf = LV_COLOR_FORMAT_RGB565;
    image_dsc_.header.w = width;
    image_dsc_.header.h = height;
    image_dsc_.header.stride = width * 2;
    image_dsc_.data_size = static_cast<size_t>(width) * static_cast<size_t>(height) * 2;

    rgb_buffer_ = static_cast<uint8_t*>(JpgAlignedCallocPsram(image_dsc_.data_size, 16));
    if (rgb_buffer_ == nullptr) {
        ESP_LOGE(kTag, "Failed to allocate JPG RGB buffer");
        return false;
    }

    return DecodeFrame(0);
}

bool LvglJpgSequence::ProbeFrame(const FrameData& frame, uint16_t& width, uint16_t& height) {
    auto* jpeg_handle = GetSharedJpegDecoder();
    if (jpeg_handle == nullptr || frame.data == nullptr || frame.size == 0) {
        return false;
    }

    jpeg_dec_io_t io = {
        .inbuf = const_cast<uint8_t*>(frame.data),
        .inbuf_len = static_cast<int>(frame.size),
        .outbuf = nullptr,
        .out_size = 0,
    };
    jpeg_dec_header_info_t info = {};
    if (jpeg_dec_parse_header(jpeg_handle, &io, &info) != ESP_OK) {
        ESP_LOGE(kTag,
                 "Failed to parse JPG frame header src=%p src_mem=%s size=%u",
                 frame.data,
                 ClassifyPointerMemory(frame.data),
                 static_cast<unsigned>(frame.size));
        return false;
    }

    width = info.width;
    height = info.height;
    return true;
}

bool LvglJpgSequence::DecodeFrameToBuffer(const FrameData& frame,
                                          uint16_t expected_width,
                                          uint16_t expected_height,
                                          uint8_t* outbuf,
                                          size_t out_size) {
    PerfTimer decode_timer;
    auto* jpeg_handle = GetSharedJpegDecoder();
    if (jpeg_handle == nullptr || frame.data == nullptr || frame.size == 0 || outbuf == nullptr || out_size == 0) {
        return false;
    }

    jpeg_dec_io_t io = {
        .inbuf = const_cast<uint8_t*>(frame.data),
        .inbuf_len = static_cast<int>(frame.size),
        .outbuf = outbuf,
        .out_size = static_cast<int>(out_size),
    };

    jpeg_dec_header_info_t info = {};
    PerfTimer parse_timer;
    if (jpeg_dec_parse_header(jpeg_handle, &io, &info) != ESP_OK) {
        ESP_LOGE(kTag,
                 "jpeg_dec_parse_header failed src=%p src_mem=%s size=%u out=%p out_mem=%s out_size=%u",
                 frame.data,
                 ClassifyPointerMemory(frame.data),
                 static_cast<unsigned>(frame.size),
                 outbuf,
                 ClassifyPointerMemory(outbuf),
                 static_cast<unsigned>(out_size));
        return false;
    }
    const uint64_t parse_elapsed_us = parse_timer.ElapsedUs();
    if (parse_elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kJpgDecodeParse, parse_elapsed_us);
    }

    if (info.width != expected_width || info.height != expected_height) {
        ESP_LOGE(kTag, "Frame dimension mismatch: %ux%u expected %ux%u",
                 static_cast<unsigned>(info.width),
                 static_cast<unsigned>(info.height),
                 static_cast<unsigned>(expected_width),
                 static_cast<unsigned>(expected_height));
        return false;
    }

    int process_count = 0;
    jpeg_dec_get_process_count(jpeg_handle, &process_count);
    SystemInfo::RecordJpgDecodeProcessCount(process_count > 0 ? static_cast<uint32_t>(process_count) : 0);
    PerfTimer process_timer;
    for (int i = 0; i < process_count; ++i) {
        if (jpeg_dec_process(jpeg_handle, &io) != ESP_OK) {
            ESP_LOGE(kTag, "jpeg_dec_process failed at block %d", i);
            return false;
        }
    }
    const uint64_t process_elapsed_us = process_timer.ElapsedUs();
    if (process_elapsed_us > 0 && process_count > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kJpgDecodeProcess,
                                         process_elapsed_us,
                                         static_cast<uint64_t>(process_count));
    }
    const uint64_t elapsed_us = decode_timer.ElapsedUs();
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kJpgDecode, elapsed_us);
    }
    RecordJpgDecodeWindow(ClassifyPointerMemory(frame.data),
                          ClassifyPointerMemory(outbuf),
                          static_cast<uint32_t>(frame.size),
                          expected_width,
                          expected_height,
                          parse_elapsed_us,
                          process_elapsed_us,
                          elapsed_us,
                          process_count > 0 ? static_cast<uint32_t>(process_count) : 0U);
    return true;
}

bool LvglJpgSequence::DecodeFrameToBufferWithStride(const FrameData& frame,
                                                    uint16_t expected_width,
                                                    uint16_t expected_height,
                                                    uint8_t* outbuf,
                                                    size_t out_size,
                                                    size_t out_stride,
                                                    uint8_t* scratch_buf,
                                                    size_t scratch_size,
                                                    uint64_t* scatter_copy_us) {
    if (scatter_copy_us != nullptr) {
        *scatter_copy_us = 0;
    }

    if (expected_width == 0 || expected_height == 0 || outbuf == nullptr || out_stride == 0) {
        return false;
    }

    const size_t packed_row_bytes = static_cast<size_t>(expected_width) * 2;
    const size_t packed_size = packed_row_bytes * static_cast<size_t>(expected_height);
    const size_t required_out_size =
        static_cast<size_t>(expected_height - 1) * out_stride + packed_row_bytes;
    if (out_stride < packed_row_bytes || out_size < required_out_size) {
        ESP_LOGE(kTag,
                 "Stride decode buffer too small: stride=%u out_size=%u need=%u row=%u",
                 static_cast<unsigned>(out_stride),
                 static_cast<unsigned>(out_size),
                 static_cast<unsigned>(required_out_size),
                 static_cast<unsigned>(packed_row_bytes));
        return false;
    }

    if (out_stride == packed_row_bytes && IsJpgBufferAligned(outbuf)) {
        return DecodeFrameToBuffer(frame, expected_width, expected_height, outbuf, packed_size);
    }

    bool allocated_scratch = false;
    uint8_t* decode_target = scratch_buf;
    if (decode_target == nullptr || scratch_size < packed_size || !IsJpgBufferAligned(decode_target)) {
        decode_target = static_cast<uint8_t*>(JpgAlignedAlloc(packed_size, kJpegBufferAlign));
        if (decode_target == nullptr) {
            ESP_LOGE(kTag, "Failed to allocate stride decode scratch: %u bytes",
                     static_cast<unsigned>(packed_size));
            return false;
        }
        allocated_scratch = true;
    }

    const bool decode_ok = DecodeFrameToBuffer(frame,
                                               expected_width,
                                               expected_height,
                                               decode_target,
                                               packed_size);
    if (!decode_ok) {
        if (allocated_scratch) {
            heap_caps_free(decode_target);
        }
        return false;
    }

    PerfTimer copy_timer;
    for (uint16_t row = 0; row < expected_height; ++row) {
        std::memcpy(outbuf + static_cast<size_t>(row) * out_stride,
                    decode_target + static_cast<size_t>(row) * packed_row_bytes,
                    packed_row_bytes);
    }
    const uint64_t copy_elapsed_us = copy_timer.ElapsedUs();
    if (scatter_copy_us != nullptr && copy_elapsed_us > 0) {
        *scatter_copy_us = copy_elapsed_us;
    }
    RecordJpgStrideCopyWindow(ClassifyPointerMemory(frame.data),
                              ClassifyPointerMemory(outbuf),
                              ClassifyPointerMemory(decode_target),
                              static_cast<uint32_t>(packed_size),
                              static_cast<uint32_t>(out_stride),
                              copy_elapsed_us,
                              allocated_scratch);

    if (allocated_scratch) {
        heap_caps_free(decode_target);
    }
    return true;
}
