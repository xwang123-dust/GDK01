#include "avi_dec.h"
#include <esp_log.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <esp_heap_caps.h>
#include "esp_jpeg_dec.h"
#include "esp_timer.h"
#include "avifile.h"      // 使用 avi_parser 和 DC_ID 宏

#define TAG "AVI_DEC"

#define CONFIG_AVI_SINGLE_BUFFER 1

#define _REV(x) ((((x) & 0x000000FFU) << 24) | (((x) & 0x0000FF00U) << 8) | (((x) & 0x00FF0000U) >> 8) | (((x) & 0xFF000000U) >> 24))

// AVI 解码器结构体
struct avi_decoder {
    const uint8_t* data;
    size_t data_size;
    uint16_t width;
    uint16_t height;
    uint32_t total_frames;
    uint32_t fps;
    uint32_t *frame_offsets;
    uint32_t *frame_sizes;
#if CONFIG_AVI_SINGLE_BUFFER
    uint8_t* rgb_buffer;          // 单缓冲区
#else
    uint8_t* rgb_buffers[2];       // 双缓冲区
#endif
    size_t rgb_size;
    uint32_t current_frame;
    bool eof_reported;
    jpeg_dec_handle_t jpeg_handle;
};

static jpeg_dec_handle_t global_jpeg_handle = NULL;

static void* avi_malloc_psram(size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void* avi_calloc_psram(size_t count, size_t size) {
    return heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static void* avi_aligned_calloc_psram(size_t size, size_t align) {
    void* ptr = heap_caps_aligned_alloc(align, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ptr != NULL) {
        memset(ptr, 0, size);
    }
    return ptr;
}

static inline uint32_t read_le32(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
}

// 使用 avi_parser 解析并构建帧索引
static bool parse_avi(avi_decoder_t *decoder) {
    int64_t start_time = esp_timer_get_time();

    avi_typedef avi_file;
    int ret = avi_parser(&avi_file, decoder->data, decoder->data_size);
    if (ret != 0) {
        ESP_LOGE(TAG, "avi_parser failed: %d", ret);
        return false;
    }

    decoder->width = avi_file.vids_width;
    decoder->height = avi_file.vids_height;
    decoder->fps = avi_file.vids_fps;

    const uint8_t *data = decoder->data;
    uint32_t movi_start = avi_file.movi_start;
    uint32_t movi_end = movi_start + avi_file.movi_size;

    // 预分配帧索引数组（初始256个）
    uint32_t max_frames = 256;
    uint32_t *offsets = avi_malloc_psram(max_frames * sizeof(uint32_t));
    uint32_t *sizes = avi_malloc_psram(max_frames * sizeof(uint32_t));
    if (!offsets || !sizes) {
        ESP_LOGE(TAG, "Failed to allocate frame index arrays");
        free(offsets);
        free(sizes);
        return false;
    }

    uint32_t frame_count = 0;
    size_t pos = movi_start;
    while (pos + 8 <= movi_end) {
        uint32_t chunk_id = read_le32(data + pos);
        uint32_t chunk_size = read_le32(data + pos + 4);

        // 判断是否为视频帧：高16位为 DC_ID (0x6364)
        if ((chunk_id & 0xFFFF0000) == DC_ID) {
            if (frame_count >= max_frames) {
                max_frames += 64;
                uint32_t *new_offs = heap_caps_realloc(offsets, max_frames * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                uint32_t *new_sizes = heap_caps_realloc(sizes, max_frames * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (!new_offs || !new_sizes) {
                    ESP_LOGE(TAG, "Failed to realloc frame index");
                    free(offsets);
                    free(sizes);
                    return false;
                }
                offsets = new_offs;
                sizes = new_sizes;
            }
            offsets[frame_count] = pos + 8;   // 数据起始偏移
            sizes[frame_count] = chunk_size;
            frame_count++;
        }

        // 跳转到下一个 chunk（考虑对齐）
        pos += 8 + ((chunk_size + 1) & ~1);
    }

    decoder->frame_offsets = offsets;
    decoder->frame_sizes = sizes;
    decoder->total_frames = frame_count;

    if (decoder->fps == 0) {
        decoder->fps = 15;
        ESP_LOGW(TAG, "FPS not found, using default: %u", decoder->fps);
    }
    if (decoder->total_frames == 0) {
        ESP_LOGE(TAG, "No video frames found");
        return false;
    }

    decoder->rgb_size = decoder->width * decoder->height * 2;
    int64_t elapsed = esp_timer_get_time() - start_time;
    ESP_LOGD(TAG, "AVI parsed: %dx%d, %u frames, fps=%u (took %d ms)",
             decoder->width, decoder->height, decoder->total_frames, decoder->fps, (int)(elapsed / 1000));
    return true;
}

avi_decoder_t* avi_open(const uint8_t* data, size_t size) {
    if (!data || size == 0) {
        ESP_LOGE(TAG, "Invalid AVI data");
        return NULL;
    }

    avi_decoder_t* decoder = (avi_decoder_t*)avi_calloc_psram(1, sizeof(avi_decoder_t));
    if (!decoder) {
        ESP_LOGE(TAG, "Failed to allocate decoder");
        return NULL;
    }

    decoder->data = data;
    decoder->data_size = size;

    if (!parse_avi(decoder)) {
        free(decoder);
        return NULL;
    }

#if CONFIG_AVI_SINGLE_BUFFER
    decoder->rgb_buffer = avi_aligned_calloc_psram(decoder->rgb_size, 16);
    if (!decoder->rgb_buffer) {
        ESP_LOGE(TAG, "Failed to allocate RGB buffer");
        free(decoder->frame_offsets);
        free(decoder->frame_sizes);
        free(decoder);
        return NULL;
    }
    ESP_LOGD(TAG, "Allocated single RGB buffer, %u bytes", decoder->rgb_size);
#else
    for (int i = 0; i < 2; i++) {
        decoder->rgb_buffers[i] = avi_aligned_calloc_psram(decoder->rgb_size, 16);
        if (!decoder->rgb_buffers[i]) {
            ESP_LOGE(TAG, "Failed to allocate RGB buffer %d", i);
            for (int j = 0; j < i; j++) {
                heap_caps_free(decoder->rgb_buffers[j]);
            }
            free(decoder->frame_offsets);
            free(decoder->frame_sizes);
            free(decoder);
            return NULL;
        }
    }
    ESP_LOGD(TAG, "Allocated double RGB buffers, each %u bytes", decoder->rgb_size);
#endif

    if (!global_jpeg_handle) {
        jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
        config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        if (jpeg_dec_open(&config, &global_jpeg_handle) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize JPEG decoder");
#if CONFIG_AVI_SINGLE_BUFFER
            heap_caps_free(decoder->rgb_buffer);
#else
            for (int i = 0; i < 2; i++) {
                heap_caps_free(decoder->rgb_buffers[i]);
            }
#endif
            free(decoder->frame_offsets);
            free(decoder->frame_sizes);
            free(decoder);
            return NULL;
        }
        ESP_LOGD(TAG, "Global JPEG decoder initialized");
    }
    decoder->jpeg_handle = global_jpeg_handle;

    decoder->current_frame = 0;
    return decoder;
}

void avi_close(avi_decoder_t* decoder) {
    if (!decoder) return;
#if CONFIG_AVI_SINGLE_BUFFER
    if (decoder->rgb_buffer) {
        heap_caps_free(decoder->rgb_buffer);
    }
#else
    for (int i = 0; i < 2; i++) {
        if (decoder->rgb_buffers[i]) {
            heap_caps_free(decoder->rgb_buffers[i]);
        }
    }
#endif
    free(decoder->frame_offsets);
    free(decoder->frame_sizes);
    free(decoder);
    ESP_LOGD(TAG, "AVI decoder closed");
}

bool avi_get_frame(avi_decoder_t* decoder, int buffer_index) {
    if (!decoder) {
        return false;
    }
    if (decoder->current_frame >= decoder->total_frames) {
        if (!decoder->eof_reported) {
            ESP_LOGD(TAG, "No more frames");
            decoder->eof_reported = true;
        }
        return false;
    }

    uint32_t frame_idx = decoder->current_frame;
    uint32_t frame_offset = decoder->frame_offsets[frame_idx];
    uint32_t frame_size = decoder->frame_sizes[frame_idx];
    // int64_t start_time = esp_timer_get_time();
    // int64_t elapsed = 0;

    const uint8_t* frame_data = decoder->data + frame_offset;
#if CONFIG_AVI_SINGLE_BUFFER
    uint8_t* outbuf = decoder->rgb_buffer;
#else
    uint8_t* outbuf = decoder->rgb_buffers[buffer_index];
#endif

    jpeg_dec_io_t io = {
        .inbuf = (uint8_t*)frame_data,
        .inbuf_len = frame_size,
        .outbuf = outbuf,
        .out_size = decoder->rgb_size,
    };

    jpeg_dec_header_info_t info;
    if (jpeg_dec_parse_header(decoder->jpeg_handle, &io, &info) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to parse JPEG header for frame %u", frame_idx);
        return false;
    }

    int process_count = 0;
    jpeg_dec_get_process_count(decoder->jpeg_handle, &process_count);

    for (int i = 0; i < process_count; i++) {
        if (jpeg_dec_process(decoder->jpeg_handle, &io) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to decode JPEG block %d for frame %u", i, frame_idx);
            return false;
        }
    }
    // elapsed = esp_timer_get_time() - start_time;
    // ESP_LOGI(TAG, "Decoded frame %u in %d us", frame_idx, elapsed);

    decoder->current_frame++;
    return true;
}

const uint8_t* avi_get_rgb_buffer(avi_decoder_t* decoder, int buffer_index) {
    if (!decoder) return NULL;
#if CONFIG_AVI_SINGLE_BUFFER
    (void)buffer_index; // 避免未使用参数警告
    return decoder->rgb_buffer;
#else
    return decoder->rgb_buffers[buffer_index];
#endif
}

uint16_t avi_get_width(avi_decoder_t* decoder) { return decoder ? decoder->width : 0; }
uint16_t avi_get_height(avi_decoder_t* decoder) { return decoder ? decoder->height : 0; }
uint32_t avi_get_fps(avi_decoder_t* decoder) { return decoder ? decoder->fps : 0; }
uint32_t avi_get_total_frames(avi_decoder_t* decoder) { return decoder ? decoder->total_frames : 0; }
uint32_t avi_get_current_frame(avi_decoder_t* decoder) { return decoder ? decoder->current_frame : 0; }
void avi_reset(avi_decoder_t* decoder) {
    if (decoder) {
        decoder->current_frame = 0;
        decoder->eof_reported = false;
    }
}
