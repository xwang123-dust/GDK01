#ifndef __AVI_DEC_H__
#define __AVI_DEC_H__

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct avi_decoder avi_decoder_t;

avi_decoder_t* avi_open(const uint8_t* data, size_t size);
void avi_close(avi_decoder_t* decoder);
bool avi_get_frame(avi_decoder_t* decoder, int buffer_index);
const uint8_t* avi_get_rgb_buffer(avi_decoder_t* decoder, int buffer_index);
uint16_t avi_get_width(avi_decoder_t* decoder);
uint16_t avi_get_height(avi_decoder_t* decoder);
uint32_t avi_get_fps(avi_decoder_t* decoder);
uint32_t avi_get_total_frames(avi_decoder_t* decoder);
uint32_t avi_get_current_frame(avi_decoder_t* decoder);
void avi_reset(avi_decoder_t* decoder);


// Function to calculate the size of an MJPEG frame
size_t GetMjpegFrameSize(const uint8_t* data);

#ifdef __cplusplus
}
#endif

#endif /* __AVI_DEC_H__ */