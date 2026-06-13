#include "es8311_audio_codec.h"
#include "audio_perf_probe.h"
#include "perf_diag.h"

#include <esp_log.h>
#include <cstring>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "Es8311AudioCodec"

#ifndef PA_MODE
#define PA_MODE 8
#endif

Es8311AudioCodec::Es8311AudioCodec(void* i2c_master_handle, i2c_port_t i2c_port, int input_sample_rate, int output_sample_rate,
    gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
    gpio_num_t pa_pin, uint8_t es8311_addr, bool use_mclk, bool pa_inverted, bool input_reference,
    audio_codec_gpio_if_t* ext_gpio_if, int16_t codec_power_pin, bool codec_power_active_high,
    uint32_t codec_power_on_delay_ms, std::function<bool(bool)> pa_ctrl_cb) {
    duplex_ = true; // 是否双工
    input_reference_ = input_reference; // 是否使用参考输入，实现回声消除
    if (input_reference_) {
        ref_buffer_.resize(960 * 2);
    }
    mic_read_buffer_.reserve(960);
    input_channels_ = input_reference_ ? 2 : 1; // 输入通道数
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    pa_pin_ = pa_pin;
    pa_inverted_ = pa_inverted;
    pa_ctrl_cb_ = pa_ctrl_cb;
    codec_power_pin_ = codec_power_pin;
    codec_power_active_high_ = codec_power_active_high;
    codec_power_on_delay_ms_ = codec_power_on_delay_ms;
    input_gain_ = 30;


    assert(input_sample_rate_ == output_sample_rate_);
    CreateDuplexChannels(mclk, bclk, ws, dout, din);

    // Do initialize of related interface: data_if, ctrl_if and gpio_if
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    assert(data_if_ != NULL);

    // Output
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = i2c_port,
        .addr = es8311_addr,
        .bus_handle = i2c_master_handle,
    };
    ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(ctrl_if_ != NULL);

    if (ext_gpio_if != nullptr) {
        gpio_if_ = ext_gpio_if;
        owns_gpio_if_ = false;
    } else {
        gpio_if_ = audio_codec_new_gpio();
        owns_gpio_if_ = true;
    }
    assert(gpio_if_ != NULL);

    if (codec_power_pin_ >= 0) {
        int ret = gpio_if_->setup(codec_power_pin_, AUDIO_GPIO_DIR_OUT, AUDIO_GPIO_MODE_FLOAT);
        if (ret != 0) {
            ESP_LOGW(TAG, "codec power pin setup failed, pin=%d ret=%d", codec_power_pin_, ret);
        } else {
            ret = gpio_if_->set(codec_power_pin_, codec_power_active_high_);
            if (ret != 0) {
                ESP_LOGW(TAG, "codec power pin set active failed, pin=%d ret=%d", codec_power_pin_, ret);
            } else if (codec_power_on_delay_ms_ > 0) {
                vTaskDelay(pdMS_TO_TICKS(codec_power_on_delay_ms_));
            }
        }
    }

    if (pa_ctrl_cb_) {
        int level = pa_inverted_ ? 1 : 0;
        if (!SetPaPhysicalLevel(level)) {
            ESP_LOGW(TAG, "pa ctrl callback set default off failed, level=%d", level);
        }
    } else if (pa_pin_ != GPIO_NUM_NC) {
        int ret = gpio_if_->setup(pa_pin_, AUDIO_GPIO_DIR_OUT, AUDIO_GPIO_MODE_FLOAT);
        if (ret != 0) {
            ESP_LOGW(TAG, "pa pin setup failed, pin=%d ret=%d", pa_pin_, ret);
        } else {
            int level = pa_inverted_ ? 1 : 0;
            ret = gpio_if_->set(pa_pin_, level);
            if (ret != 0) {
                ESP_LOGW(TAG, "pa pin set default off failed, pin=%d ret=%d", pa_pin_, ret);
            }
        }
    }

    es8311_codec_cfg_t es8311_cfg = {};
    es8311_cfg.ctrl_if = ctrl_if_;
    es8311_cfg.gpio_if = gpio_if_;
    es8311_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH;
    es8311_cfg.pa_pin = pa_pin;
    es8311_cfg.use_mclk = use_mclk;
    es8311_cfg.hw_gain.pa_voltage = 5.0;
    es8311_cfg.hw_gain.codec_dac_voltage = 3.3;
    es8311_cfg.pa_reverted = pa_inverted_;
    codec_if_ = es8311_codec_new(&es8311_cfg);

    if (codec_if_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create Es8311AudioCodec");
    } else {
        ESP_LOGI(TAG, "Es8311AudioCodec initialized");
    }
}

bool Es8311AudioCodec::SetPaPhysicalLevel(bool high) {
    if (pa_ctrl_cb_) {
        return pa_ctrl_cb_(high);
    }
    if (pa_pin_ == GPIO_NUM_NC || gpio_if_ == nullptr) {
        return false;
    }
    return gpio_if_->set(pa_pin_, high) == 0;
}

Es8311AudioCodec::~Es8311AudioCodec() {
    esp_codec_dev_delete(dev_);

    audio_codec_delete_codec_if(codec_if_);
    audio_codec_delete_ctrl_if(ctrl_if_);
    if (owns_gpio_if_) {
        audio_codec_delete_gpio_if(gpio_if_);
    }
    audio_codec_delete_data_if(data_if_);
}

void Es8311AudioCodec::UpdateDeviceState() {
    if ((input_enabled_ || output_enabled_) && dev_ == nullptr) {
        esp_codec_dev_cfg_t dev_cfg = {
            .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
            .codec_if = codec_if_,
            .data_if = data_if_,
        };
        dev_ = esp_codec_dev_new(&dev_cfg);
        assert(dev_ != NULL);

        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = 1,
            .channel_mask = 0,
            .sample_rate = (uint32_t)input_sample_rate_,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(dev_, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_in_gain(dev_, input_gain_));
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(dev_, output_volume_));
    } else if (!input_enabled_ && !output_enabled_ && dev_ != nullptr) {
        esp_codec_dev_close(dev_);
        dev_ = nullptr;
    }

    ESP_LOGI(TAG, "PA_MODE == %d, output=%d", PA_MODE, output_enabled_);
    if (pa_ctrl_cb_) {
        int level = output_enabled_ ? 1 : 0;
        int physical_level = pa_inverted_ ? !level : level;
        if (!SetPaPhysicalLevel(physical_level)) {
            ESP_LOGW(TAG, "pa ctrl set failed, level=%d", physical_level);
        }
    } else if (pa_pin_ != GPIO_NUM_NC && gpio_if_ != nullptr) {
#if PA_MODE == 1
        int level = output_enabled_ ? 1 : 0;
        int physical_level = pa_inverted_ ? !level : level;
        if (!SetPaPhysicalLevel(physical_level)) {
            ESP_LOGW(TAG, "pa ctrl set failed, level=%d", physical_level);
        }
#else
        static const int kWavePattern[] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1};
        for (int logical_level : kWavePattern) {
            int physical_level = pa_inverted_ ? !logical_level : logical_level;
            if (!SetPaPhysicalLevel(physical_level)) {
                ESP_LOGW(TAG, "pa ctrl set failed, level=%d", physical_level);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
#endif
    }
}

void Es8311AudioCodec::CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout, gpio_num_t din) {
    assert(input_sample_rate_ == output_sample_rate_);

    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = AUDIO_CODEC_DMA_DESC_NUM,
        .dma_frame_num = AUDIO_CODEC_DMA_FRAME_NUM,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_));

    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = (uint32_t)output_sample_rate_,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
			#ifdef   I2S_HW_VERSION_2    
				.ext_clk_freq_hz = 0,
			#endif
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
            #ifdef   I2S_HW_VERSION_2   
                .left_align = true,
                .big_endian = false,
                .bit_order_lsb = false
            #endif
        },
        .gpio_cfg = {
            .mclk = mclk,
            .bclk = bclk,
            .ws = ws,
            .dout = dout,
            .din = din,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx_handle_, &std_cfg));
    ESP_LOGI(TAG, "Duplex channels created");
}

void Es8311AudioCodec::SetOutputVolume(int volume) {
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(dev_, volume));
    AudioCodec::SetOutputVolume(volume);
}

void Es8311AudioCodec::EnableInput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (codec_if_ == nullptr) {
        return;
    }
    if (enable == input_enabled_) {
        return;
    }
    AudioCodec::EnableInput(enable);
    if (!enable) {
        ESP_LOGW(TAG,
                 "EnableInput(false): ES8311 mic/ADC path disabled — commonly after ");
    }
    UpdateDeviceState();
}

void Es8311AudioCodec::EnableOutput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (codec_if_ == nullptr) {
        return;
    }
    if (enable == output_enabled_) {
        return;
    }
    AudioCodec::EnableOutput(enable);
    UpdateDeviceState();
}

int Es8311AudioCodec::Read(int16_t* dest, int samples) {
    if (input_enabled_) {
        if (!input_reference_) {
            PerfTimer codec_read_timer;
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_read(dev_, (void*)dest, samples * sizeof(int16_t)));
            const uint64_t codec_read_elapsed_us = codec_read_timer.ElapsedUs();
            if (codec_read_elapsed_us > 0) {
                AudioPerfProbe::Record(AudioPerfStage::kCodecRead, codec_read_elapsed_us);
            }
        } else {
            int mic_samples = samples / input_channels_;
            mic_read_buffer_.resize(mic_samples);
            PerfTimer codec_read_timer;
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_read(dev_, (void*)mic_read_buffer_.data(), mic_samples * sizeof(int16_t)));
            const uint64_t codec_read_elapsed_us = codec_read_timer.ElapsedUs();
            if (codec_read_elapsed_us > 0) {
                AudioPerfProbe::Record(AudioPerfStage::kCodecRead, codec_read_elapsed_us);
            }

            PerfTimer ref_mix_timer;
            std::lock_guard<std::mutex> lock(ref_buffer_mutex_);
            int src_idx = 0;
            int dst_idx = 0;
            for (int i = 0; i < mic_samples; ++i) {
                dest[dst_idx++] = mic_read_buffer_[src_idx++];
                dest[dst_idx++] = (ref_read_pos_ < ref_write_pos_) ? ref_buffer_[ref_read_pos_++] : 0;
            }
            if (ref_read_pos_ == ref_write_pos_) {
                ref_read_pos_ = ref_write_pos_ = 0;
            }
            const uint64_t ref_mix_elapsed_us = ref_mix_timer.ElapsedUs();
            if (ref_mix_elapsed_us > 0) {
                AudioPerfProbe::Record(AudioPerfStage::kRefMix, ref_mix_elapsed_us);
            }
        }
    }
    return samples;
}

int Es8311AudioCodec::Write(const int16_t* data, int samples) {
    if (output_enabled_) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_codec_dev_write(dev_, (void*)data, samples * sizeof(int16_t)));
        if (input_reference_) { // 板子不支持硬件回采，采用缓存播放缓冲来实现回声消除
            std::lock_guard<std::mutex> lock(ref_buffer_mutex_);
            if (ref_write_pos_ - ref_read_pos_ + samples > ref_buffer_.size()) {
                assert(ref_buffer_.size() >= (size_t)samples);
                // 写溢出，只保留最近的数据
                ref_read_pos_ = ref_write_pos_ + samples - ref_buffer_.size();
            }
            if (ref_read_pos_ != 0) {
                if (ref_write_pos_ != ref_read_pos_) {
                    memmove(ref_buffer_.data(), ref_buffer_.data() + ref_read_pos_, (ref_write_pos_ - ref_read_pos_) * sizeof(int16_t));
                }
                ref_write_pos_ -= ref_read_pos_;
                ref_read_pos_ = 0;
            }
            memcpy(&ref_buffer_[ref_write_pos_], data, samples * sizeof(int16_t));
            ref_write_pos_ += samples;
        }
    }
    return samples;
}
