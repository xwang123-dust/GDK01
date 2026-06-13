#include "avi_dec.h"
#include <esp_log.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_jpeg_dec.h"
#include "esp_timer.h"
#include "lvgl.h"

#define AVI_DEC_DEBUG 0  // 设为 0 禁用详细日志
#if AVI_DEC_DEBUG
#define AVI_DEC_LOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#else
#define AVI_DEC_LOGI(...) do{}while(0)
#endif

#define TAG "AVI_DEC"

// RIFF 块标识
#define ID_RIFF 0x46464952
#define ID_AVI  0x20495641
#define ID_LIST 0x5453494c
#define ID_hdrl 0x6c726468
#define ID_avih 0x68697661
#define ID_strl 0x6c727473
#define ID_strh 0x68727473
#define ID_strf 0x66727473
#define ID_movi 0x69766f6d
#define ID_idx1 0x31786469
#define ID_00dc 0x63643030

// AVI 主标头结构
typedef struct __attribute__((packed)) {
    uint32_t dwMicroSecPerFrame;
    uint32_t dwMaxBytesPerSec;
    uint32_t dwPaddingGranularity;
    uint32_t dwFlags;
    uint32_t dwTotalFrames;
    uint32_t dwInitialFrames;
    uint32_t dwStreams;
    uint32_t dwSuggestedBufferSize;
    uint32_t dwWidth;
    uint32_t dwHeight;
    uint32_t dwReserved[4];
} avi_main_header_t;

// 流头结构
typedef struct __attribute__((packed)) {
    uint32_t fccType;
    uint32_t fccHandler;
    uint32_t dwFlags;
    uint32_t wPriority;
    uint32_t wLanguage;
    uint32_t dwInitialFrames;
    uint32_t dwScale;
    uint32_t dwRate;
    uint32_t dwStart;
    uint32_t dwLength;
    uint32_t dwSuggestedBufferSize;
    uint32_t dwQuality;
    uint32_t dwSampleSize;
    struct {
        uint16_t left;
        uint16_t top;
        uint16_t right;
        uint16_t bottom;
    } rcFrame;
} avi_stream_header_t;

// 位图信息头
typedef struct __attribute__((packed)) {
    uint32_t biSize;
    uint32_t biWidth;
    uint32_t biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;
    uint32_t biCompression;
    uint32_t biSizeImage;
    uint32_t biXPelsPerMeter;
    uint32_t biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
} bitmap_info_header_t;

// 索引条目结构
typedef struct __attribute__((packed)) {
    uint32_t ckid;
    uint32_t dwFlags;
    uint32_t dwChunkOffset;
    uint32_t dwChunkLength;
} avi_index_entry_t;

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
    uint8_t* rgb_buffers[2];
    size_t rgb_size;
    uint32_t current_frame;
};

static jpeg_dec_handle_t global_jpeg_handle = NULL;

static inline uint32_t read_le32(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
}

// 解析 AVI 文件
static bool parse_avi(avi_decoder_t *decoder) {
    int64_t start_time = esp_timer_get_time();

    const uint8_t *data = decoder->data;
    size_t size = decoder->data_size;

    if (size < 12 || read_le32(data) != ID_RIFF || read_le32(data + 8) != ID_AVI) {
        ESP_LOGE(TAG, "Not a valid AVI file");
        return false;
    }

    uint32_t file_size = read_le32(data + 4);
    if (file_size + 8 > size) {
        ESP_LOGE(TAG, "File size mismatch");
        return false;
    }

    size_t offset = 12;
    bool hdrl_found = false;
    bool video_stream_found = false;
    uint32_t scale = 0, rate = 0;

    while (offset + 8 <= size) {
        uint32_t chunk_id = read_le32(data + offset);
        uint32_t chunk_size = read_le32(data + offset + 4);
        uint32_t next_offset = offset + 8 + ((chunk_size + 1) & ~1);

        if (chunk_id == ID_LIST) {
            uint32_t list_type = read_le32(data + offset + 8);
            if (list_type == ID_hdrl) {
                hdrl_found = true;
                size_t hdrl_offset = offset + 12;
                size_t hdrl_end = offset + 8 + chunk_size;
                while (hdrl_offset + 8 <= hdrl_end) {
                    uint32_t sub_id = read_le32(data + hdrl_offset);
                    uint32_t sub_size = read_le32(data + hdrl_offset + 4);

                    if (sub_id == ID_avih && sub_size >= sizeof(avi_main_header_t)) {
                        avi_main_header_t *avih = (avi_main_header_t*)(data + hdrl_offset + 8);
                        decoder->width = avih->dwWidth;
                        decoder->height = avih->dwHeight;
                        decoder->total_frames = avih->dwTotalFrames;
                    }
                    else if (sub_id == ID_LIST) {
                        uint32_t list_type = read_le32(data + hdrl_offset + 8);
                        if (list_type == ID_strl) {
                            size_t strl_offset = hdrl_offset + 12;
                            size_t strl_end = hdrl_offset + 8 + sub_size;
                            while (strl_offset + 8 <= strl_end) {
                                uint32_t strl_sub_id = read_le32(data + strl_offset);
                                uint32_t strl_sub_size = read_le32(data + strl_offset + 4);

                                if (strl_sub_id == ID_strh && strl_sub_size >= sizeof(avi_stream_header_t)) {
                                    avi_stream_header_t *strh = (avi_stream_header_t*)(data + strl_offset + 8);
                                    if (strh->fccType == 0x73646976) { // 'vids'
                                        video_stream_found = true;
                                        scale = strh->dwScale;
                                        rate = strh->dwRate;
                                        if (scale != 0) decoder->fps = rate / scale;
                                    }
                                }
                                else if (strl_sub_id == ID_strf && video_stream_found) {
                                    bitmap_info_header_t *bmp = (bitmap_info_header_t*)(data + strl_offset + 8);
                                    if (decoder->width == 0) decoder->width = bmp->biWidth;
                                    if (decoder->height == 0) decoder->height = bmp->biHeight;
                                }
                                strl_offset += 8 + ((strl_sub_size + 1) & ~1);
                            }
                        }
                    }
                    hdrl_offset += 8 + ((sub_size + 1) & ~1);
                }
            }
            else if (list_type == ID_movi) {
                size_t movi_offset = offset + 12;
                size_t movi_end = offset + 8 + chunk_size;
                uint32_t frame_count = 0;
                uint32_t max_frames = decoder->total_frames > 0 ? decoder->total_frames : 256;
                uint32_t *offsets = malloc(max_frames * sizeof(uint32_t));
                uint32_t *sizes = malloc(max_frames * sizeof(uint32_t));
                if (!offsets || !sizes) {
                    ESP_LOGE(TAG, "Failed to allocate frame index arrays");
                    free(offsets); free(sizes);
                    return false;
                }
                while (movi_offset + 8 <= movi_end) {
                    uint32_t chunk_id = read_le32(data + movi_offset);
                    uint32_t chunk_size = read_le32(data + movi_offset + 4);
                    if (chunk_id == ID_00dc) {
                        if (frame_count >= max_frames) {
                            max_frames += 64;
                            uint32_t *new_offs = realloc(offsets, max_frames * sizeof(uint32_t));
                            uint32_t *new_sizes = realloc(sizes, max_frames * sizeof(uint32_t));
                            if (!new_offs || !new_sizes) {
                                ESP_LOGE(TAG, "Failed to realloc frame index");
                                free(offsets); free(sizes);
                                return false;
                            }
                            offsets = new_offs;
                            sizes = new_sizes;
                        }
                        offsets[frame_count] = movi_offset + 8;
                        sizes[frame_count] = chunk_size;
                        frame_count++;
                    }
                    movi_offset += 8 + ((chunk_size + 1) & ~1);
                }
                decoder->frame_offsets = offsets;
                decoder->frame_sizes = sizes;
                decoder->total_frames = frame_count;
                ESP_LOGI(TAG, "Found %u video frames in movi", frame_count);
            }
        }
        else if (chunk_id == ID_idx1) {
            // ignore idx1
        }
        offset = next_offset;
    }

    if (!hdrl_found) {
        ESP_LOGE(TAG, "No hdrl list found");
        return false;
    }
    if (decoder->width == 0 || decoder->height == 0) {
        ESP_LOGE(TAG, "Could not determine video dimensions");
        return false;
    }
    if (decoder->fps == 0) {
        decoder->fps = 15;
        ESP_LOGW(TAG, "FPS not found, using default: %u", decoder->fps);
    }
    if (decoder->frame_offsets == NULL) {
        ESP_LOGE(TAG, "No video frames found");
        return false;
    }

    decoder->rgb_size = decoder->width * decoder->height * 2;
    int64_t elapsed = esp_timer_get_time() - start_time;
    ESP_LOGI(TAG, "AVI parsed: %dx%d, %u frames, fps=%u (took %d ms)",
             decoder->width, decoder->height, decoder->total_frames, decoder->fps, elapsed / 1000);
    return true;
}

avi_decoder_t* avi_open(const uint8_t* data, size_t size) {
    if (!data || size == 0) {
        ESP_LOGE(TAG, "Invalid AVI data");
        return NULL;
    }

    avi_decoder_t* decoder = (avi_decoder_t*)calloc(1, sizeof(avi_decoder_t));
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

    for (int i = 0; i < 2; i++) {
        decoder->rgb_buffers[i] = jpeg_calloc_align(decoder->rgb_size, 16);
        if (!decoder->rgb_buffers[i]) {
            ESP_LOGE(TAG, "Failed to allocate RGB buffer %d", i);
            for (int j = 0; j < i; j++) jpeg_free_align(decoder->rgb_buffers[j]);
            free(decoder->frame_offsets);
            free(decoder->frame_sizes);
            free(decoder);
            return NULL;
        }
    }
    ESP_LOGI(TAG, "Allocated double RGB buffers, each %u bytes", decoder->rgb_size);

    if (!global_jpeg_handle) {
        jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
        config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
        // block_enable left as default (false) to ensure full-frame decode
        if (jpeg_dec_open(&config, &global_jpeg_handle) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize JPEG decoder");
            for (int i = 0; i < 2; i++) jpeg_free_align(decoder->rgb_buffers[i]);
            free(decoder->frame_offsets);
            free(decoder->frame_sizes);
            free(decoder);
            return NULL;
        }
        ESP_LOGI(TAG, "Global JPEG decoder initialized");
    }

    decoder->current_frame = 0;
    return decoder;
}

void avi_close(avi_decoder_t* decoder) {
    if (!decoder) return;
    for (int i = 0; i < 2; i++) {
        if (decoder->rgb_buffers[i]) jpeg_free_align(decoder->rgb_buffers[i]);
    }
    free(decoder->frame_offsets);
    free(decoder->frame_sizes);
    free(decoder);
    ESP_LOGI(TAG, "AVI decoder closed");
}

bool avi_get_frame(avi_decoder_t* decoder, int buffer_index) {
    if (!decoder || decoder->current_frame >= decoder->total_frames) {
        ESP_LOGW(TAG, "No more frames");
        return false;
    }

    uint32_t frame_idx = decoder->current_frame;
    uint32_t frame_offset = decoder->frame_offsets[frame_idx];
    uint32_t frame_size = decoder->frame_sizes[frame_idx];

    const uint8_t* frame_data = decoder->data + frame_offset;

    jpeg_dec_io_t io = {
        .inbuf = (uint8_t*)frame_data,
        .inbuf_len = frame_size,
        .outbuf = decoder->rgb_buffers[buffer_index],
        .out_size = decoder->rgb_size,
    };

    jpeg_dec_header_info_t info;
    if (jpeg_dec_parse_header(global_jpeg_handle, &io, &info) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to parse JPEG header for frame %u", frame_idx);
        return false;
    }

    int process_count = 0;
    jpeg_dec_get_process_count(global_jpeg_handle, &process_count);

    for (int i = 0; i < process_count; i++) {
        if (jpeg_dec_process(global_jpeg_handle, &io) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to decode JPEG block %d for frame %u", i, frame_idx);
            return false;
        }
    }

    decoder->current_frame++;
    return true;
}

const uint8_t* avi_get_rgb_buffer(avi_decoder_t* decoder, int buffer_index) {
    return decoder ? decoder->rgb_buffers[buffer_index] : NULL;
}

uint16_t avi_get_width(avi_decoder_t* decoder) { return decoder ? decoder->width : 0; }
uint16_t avi_get_height(avi_decoder_t* decoder) { return decoder ? decoder->height : 0; }
uint32_t avi_get_fps(avi_decoder_t* decoder) { return decoder ? decoder->fps : 0; }
uint32_t avi_get_total_frames(avi_decoder_t* decoder) { return decoder ? decoder->total_frames : 0; }
uint32_t avi_get_current_frame(avi_decoder_t* decoder) { return decoder ? decoder->current_frame : 0; }
void avi_reset(avi_decoder_t* decoder) { if (decoder) decoder->current_frame = 0; }
