#include "afe_audio_processor.h"
#include "audio_aec_profile.h"
#include "audio_perf_probe.h"
#include "perf_diag.h"
#include <esp_log.h>
#include <algorithm>
#include <freertos/idf_additions.h>
#include "afe_config_logger.h"

#define PROCESSOR_RUNNING 0x01

#define TAG "AfeAudioProcessor"

AfeAudioProcessor::AfeAudioProcessor()
    : afe_data_(nullptr) {
    event_group_ = xEventGroupCreate();
}

void AfeAudioProcessor::Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) {
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
        afe_data_ = nullptr;
    }
    if (aec_handle_ != nullptr) {
        aec_destroy(aec_handle_);
        aec_handle_ = nullptr;
    }

    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;
    input_channels_ = codec_->input_channels();

    mic_buffer_.clear();
    ref_buffer_.clear();
    afe_feed_buffer_.clear();
    software_aec_supported_ = false;

    srmodel_list_t *models;
    if (models_list == nullptr) {
        models = esp_srmodel_init("model");
    } else {
        models = models_list;
    }

    char* ns_model_name = esp_srmodel_filter(models, ESP_NSNET_PREFIX, NULL);
    char* vad_model_name = esp_srmodel_filter(models, ESP_VADN_PREFIX, NULL);

    afe_config_t* afe_config = afe_config_init("M", NULL, AFE_TYPE_VC, AFE_MODE_HIGH_PERF);
    afe_config->vad_mode = VAD_MODE_0;
    afe_config->vad_min_noise_ms = 100;
    if (vad_model_name != nullptr) {
        afe_config->vad_model_name = vad_model_name;
    }

    if (ns_model_name != nullptr) {
        afe_config->ns_init = true;
        afe_config->ns_model_name = ns_model_name;
        afe_config->afe_ns_mode = AFE_NS_MODE_NET;
    } else {
        afe_config->ns_init = false;
    }

    afe_config->agc_init = false;
    afe_config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    afe_config->aec_init = false;
    afe_config->vad_init = true;

    afe_iface_ = esp_afe_handle_from_config(afe_config);
    afe_data_ = afe_iface_->create_from_config(afe_config);
    afe_feed_chunksize_ = afe_iface_->get_feed_chunksize(afe_data_);
    afe_feed_chunk_.resize(afe_feed_chunksize_);
    const AudioAecProfile aec_profile = GetVoiceAecProfile();

    if (codec_->input_reference() && input_channels_ >= 2) {
        // Hardware reference channel available (interleaved mic+ref from codec)
        aec_handle_ = aec_create(16000, 4, 1, aec_profile.mode);
        if (aec_handle_ != nullptr) {
            aec_chunksize_ = aec_get_chunksize(aec_handle_);
            aec_mic_chunk_.resize(aec_chunksize_);
            aec_ref_chunk_.resize(aec_chunksize_);
            aec_out_chunk_.resize(aec_chunksize_);
            software_aec_supported_ = true;
            ESP_LOGI(TAG,
                     "Software AEC initialized with hardware reference, mode=%s, chunksize=%d",
                     aec_profile.name,
                     aec_chunksize_);
        } else {
            ESP_LOGE(TAG, "Failed to initialize software AEC for AFE pipeline");
        }
    } else {
        // No hardware reference — use software reference from cached output audio
        aec_handle_ = aec_create(16000, 4, 1, aec_profile.mode);
        if (aec_handle_ != nullptr) {
            aec_chunksize_ = aec_get_chunksize(aec_handle_);
            aec_mic_chunk_.resize(aec_chunksize_);
            aec_ref_chunk_.resize(aec_chunksize_);
            aec_out_chunk_.resize(aec_chunksize_);
            software_aec_supported_ = true;
            ESP_LOGI(TAG,
                     "Software AEC initialized with software reference (single-mic), mode=%s, chunksize=%d",
                     aec_profile.name,
                     aec_chunksize_);
        } else {
            ESP_LOGE(TAG, "Failed to initialize software AEC for single-mic");
        }
    }

#if CONFIG_USE_DEVICE_AEC
    device_aec_enabled_ = software_aec_supported_;
#else
    device_aec_enabled_ = false;
#endif
    afe_iface_->enable_vad(afe_data_);
    if (device_aec_enabled_) {
        afe_iface_->disable_vad(afe_data_);
    }
    
    // ESP_LOGI(TAG, "AFE config dump start ");
    // afe_config_log(afe_config);
    // ESP_LOGI(TAG, "AFE config dump end ");

    BaseType_t audio_task_created = pdFAIL;
#if CONFIG_SPIRAM
    audio_task_created = xTaskCreateWithCaps([](void* arg) {
        auto this_ = (AfeAudioProcessor*)arg;
        this_->AudioProcessorTask();
        vTaskDeleteWithCaps(nullptr);
    }, "audio_communication", 4096, this, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (audio_task_created != pdPASS) {
        ESP_LOGW(TAG, "Audio communication PSRAM stack allocation failed, fallback to internal stack");
    }
#endif
    if (audio_task_created != pdPASS) {
        audio_task_created = xTaskCreate([](void* arg) {
            auto this_ = (AfeAudioProcessor*)arg;
            this_->AudioProcessorTask();
            vTaskDelete(NULL);
        }, "audio_communication", 4096, this, 3, NULL);
    }
    if (audio_task_created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create audio communication task");
    }
}

AfeAudioProcessor::~AfeAudioProcessor() {
    if (aec_handle_ != nullptr) {
        aec_destroy(aec_handle_);
    }
    if (afe_data_ != nullptr) {
        afe_iface_->destroy(afe_data_);
    }
    vEventGroupDelete(event_group_);
}

size_t AfeAudioProcessor::GetFeedSize() {
    if (afe_data_ == nullptr) {
        return 0;
    }
    return afe_iface_->get_feed_chunksize(afe_data_);
}

void AfeAudioProcessor::Feed(std::vector<int16_t>&& data) {
    std::lock_guard<std::mutex> process_lock(process_mutex_);

    if (afe_data_ == nullptr) {
        return;
    }

    size_t frames = data.size() / input_channels_;
    for (size_t i = 0; i < frames; ++i) {
        size_t base = i * input_channels_;
        int16_t mic = data[base];

        if (device_aec_enabled_ && software_aec_supported_) {
            if (input_channels_ >= 2) {
                // Hardware reference: last channel is reference
                int16_t ref = data[base + input_channels_ - 1];
                mic_buffer_.push_back(mic);
                ref_buffer_.push_back(ref);
            } else {
                // Single mic: only accumulate mic data, ref comes from sw_ref_buffer_
                mic_buffer_.push_back(mic);
            }
        } else {
            afe_feed_buffer_.push_back(mic);
        }
    }

    // For single-mic AEC, pull reference data from software reference buffer
    if (device_aec_enabled_ && software_aec_supported_ && input_channels_ == 1) {
        std::lock_guard<std::mutex> lock(sw_ref_mutex_);
        size_t needed = mic_buffer_.size() > ref_buffer_.size()
                        ? mic_buffer_.size() - ref_buffer_.size() : 0;
        size_t available = std::min(needed, sw_ref_buffer_.size());
        for (size_t i = 0; i < available; ++i) {
            ref_buffer_.push_back(sw_ref_buffer_.front());
            sw_ref_buffer_.pop_front();
        }
        // Pad with zeros if not enough reference data
        size_t pad = mic_buffer_.size() > ref_buffer_.size()
                     ? mic_buffer_.size() - ref_buffer_.size() : 0;
        if (pad > 0) {
            ref_buffer_.insert(ref_buffer_.end(), pad, 0);
        }
    }

    uint64_t aec_copy_in_total_us = 0;
    uint64_t aec_copy_in_max_us = 0;
    uint64_t aec_copy_in_count = 0;
    uint64_t aec_kernel_total_us = 0;
    uint64_t aec_kernel_max_us = 0;
    uint64_t aec_kernel_count = 0;
    uint64_t aec_copy_out_total_us = 0;
    uint64_t aec_copy_out_max_us = 0;
    uint64_t aec_copy_out_count = 0;
    while (device_aec_enabled_ && software_aec_supported_ &&
           mic_buffer_.size() >= (size_t)aec_chunksize_ &&
           ref_buffer_.size() >= (size_t)aec_chunksize_) {
        PerfTimer aec_copy_in_timer;
        std::copy_n(mic_buffer_.begin(), aec_chunksize_, aec_mic_chunk_.begin());
        std::copy_n(ref_buffer_.begin(), aec_chunksize_, aec_ref_chunk_.begin());
        const uint64_t aec_copy_in_elapsed_us = aec_copy_in_timer.ElapsedUs();
        if (aec_copy_in_elapsed_us > 0) {
            aec_copy_in_total_us += aec_copy_in_elapsed_us;
            if (aec_copy_in_elapsed_us > aec_copy_in_max_us) {
                aec_copy_in_max_us = aec_copy_in_elapsed_us;
            }
            ++aec_copy_in_count;
        }

        PerfTimer aec_kernel_timer;
        aec_process(aec_handle_, aec_mic_chunk_.data(), aec_ref_chunk_.data(), aec_out_chunk_.data());
        const uint64_t aec_kernel_elapsed_us = aec_kernel_timer.ElapsedUs();
        if (aec_kernel_elapsed_us > 0) {
            aec_kernel_total_us += aec_kernel_elapsed_us;
            if (aec_kernel_elapsed_us > aec_kernel_max_us) {
                aec_kernel_max_us = aec_kernel_elapsed_us;
            }
            ++aec_kernel_count;
        }

        PerfTimer aec_copy_out_timer;
        afe_feed_buffer_.insert(afe_feed_buffer_.end(), aec_out_chunk_.begin(), aec_out_chunk_.end());
        for (int i = 0; i < aec_chunksize_; ++i) {
            mic_buffer_.pop_front();
            ref_buffer_.pop_front();
        }
        const uint64_t aec_copy_out_elapsed_us = aec_copy_out_timer.ElapsedUs();
        if (aec_copy_out_elapsed_us > 0) {
            aec_copy_out_total_us += aec_copy_out_elapsed_us;
            if (aec_copy_out_elapsed_us > aec_copy_out_max_us) {
                aec_copy_out_max_us = aec_copy_out_elapsed_us;
            }
            ++aec_copy_out_count;
        }
    }
    AudioPerfProbe::Record(AudioPerfStage::kAecCopyIn, aec_copy_in_total_us, aec_copy_in_count, aec_copy_in_max_us);
    AudioPerfProbe::Record(AudioPerfStage::kAecKernel, aec_kernel_total_us, aec_kernel_count, aec_kernel_max_us);
    AudioPerfProbe::Record(AudioPerfStage::kAecCopyOut, aec_copy_out_total_us, aec_copy_out_count, aec_copy_out_max_us);

    uint64_t afe_feed_total_us = 0;
    uint64_t afe_feed_max_us = 0;
    uint64_t afe_feed_count = 0;
    while (afe_feed_buffer_.size() >= (size_t)afe_feed_chunksize_) {
        PerfTimer afe_feed_timer;
        std::copy_n(afe_feed_buffer_.begin(), afe_feed_chunksize_, afe_feed_chunk_.begin());
        afe_iface_->feed(afe_data_, afe_feed_chunk_.data());
        for (int i = 0; i < afe_feed_chunksize_; ++i) {
            afe_feed_buffer_.pop_front();
        }
        const uint64_t afe_feed_elapsed_us = afe_feed_timer.ElapsedUs();
        if (afe_feed_elapsed_us > 0) {
            afe_feed_total_us += afe_feed_elapsed_us;
            if (afe_feed_elapsed_us > afe_feed_max_us) {
                afe_feed_max_us = afe_feed_elapsed_us;
            }
            ++afe_feed_count;
        }
    }
    AudioPerfProbe::Record(AudioPerfStage::kAfeFeed, afe_feed_total_us, afe_feed_count, afe_feed_max_us);
}

void AfeAudioProcessor::Start() {
    xEventGroupSetBits(event_group_, PROCESSOR_RUNNING);
}

void AfeAudioProcessor::Stop() {
    xEventGroupClearBits(event_group_, PROCESSOR_RUNNING);

    std::lock_guard<std::mutex> process_lock(process_mutex_);
    if (afe_data_ != nullptr) {
        afe_iface_->reset_buffer(afe_data_);
    }
    mic_buffer_.clear();
    ref_buffer_.clear();
    afe_feed_buffer_.clear();
    {
        std::lock_guard<std::mutex> lock(sw_ref_mutex_);
        sw_ref_buffer_.clear();
    }
}

bool AfeAudioProcessor::IsRunning() {
    return xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING;
}

void AfeAudioProcessor::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = callback;
}

void AfeAudioProcessor::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = callback;
}

void AfeAudioProcessor::AudioProcessorTask() {
    auto fetch_size = afe_iface_->get_fetch_chunksize(afe_data_);
    auto feed_size = afe_iface_->get_feed_chunksize(afe_data_);
    ESP_LOGI(TAG, "Audio communication task started, feed size: %d fetch size: %d",
        feed_size, fetch_size);

    while (true) {
        xEventGroupWaitBits(event_group_, PROCESSOR_RUNNING, pdFALSE, pdTRUE, portMAX_DELAY);

        auto res = afe_iface_->fetch_with_delay(afe_data_, portMAX_DELAY);
        if ((xEventGroupGetBits(event_group_) & PROCESSOR_RUNNING) == 0) {
            continue;
        }
        if (res == nullptr || res->ret_value == ESP_FAIL) {
            if (res != nullptr) {
                ESP_LOGI(TAG, "Error code: %d", res->ret_value);
            }
            continue;
        }

        // VAD state change
        if (vad_state_change_callback_) {
            if (res->vad_state == VAD_SPEECH && !is_speaking_) {
                is_speaking_ = true;
                vad_state_change_callback_(true);
            } else if (res->vad_state == VAD_SILENCE && is_speaking_) {
                is_speaking_ = false;
                vad_state_change_callback_(false);
            }
        }

        if (output_callback_) {
            size_t samples = res->data_size / sizeof(int16_t);

            output_buffer_.insert(output_buffer_.end(), res->data, res->data + samples);

            // Output complete frames when buffer has enough data
            while (output_buffer_.size() >= frame_samples_) {
                std::vector<int16_t> frame;
                frame.reserve(frame_samples_);
                for (int i = 0; i < frame_samples_; ++i) {
                    frame.push_back(output_buffer_.front());
                    output_buffer_.pop_front();
                }
                output_callback_(std::move(frame));
            }
        }
    }
}

void AfeAudioProcessor::EnableDeviceAec(bool enable) {
    std::lock_guard<std::mutex> process_lock(process_mutex_);

    if (enable && !software_aec_supported_) {
        ESP_LOGE(TAG, "Software AEC not available (initialization failed)");
        return;
    }

    device_aec_enabled_ = enable;
    mic_buffer_.clear();
    ref_buffer_.clear();
    afe_feed_buffer_.clear();
    {
        std::lock_guard<std::mutex> lock(sw_ref_mutex_);
        sw_ref_buffer_.clear();
    }

    if (enable) {
        afe_iface_->disable_vad(afe_data_);
    } else {
        afe_iface_->enable_vad(afe_data_);
    }
    ESP_LOGI(TAG, "AFE software AEC %s (input_channels=%d, %s reference)",
             enable ? "enabled" : "disabled",
             input_channels_,
             (input_channels_ >= 2) ? "hardware" : "software");
}

void AfeAudioProcessor::FeedReference(std::vector<int16_t>&& data) {
    std::lock_guard<std::mutex> process_lock(process_mutex_);

    if (!device_aec_enabled_ || !software_aec_supported_ || input_channels_ >= 2) {
        // Not needed: AEC disabled, not supported, or using hardware reference
        return;
    }

    std::lock_guard<std::mutex> lock(sw_ref_mutex_);
    sw_ref_buffer_.insert(sw_ref_buffer_.end(), data.begin(), data.end());

    // Cap the buffer to prevent unbounded growth (keep latest data)
    if (sw_ref_buffer_.size() > kMaxSwRefBufferSize) {
        size_t excess = sw_ref_buffer_.size() - kMaxSwRefBufferSize;
        sw_ref_buffer_.erase(sw_ref_buffer_.begin(), sw_ref_buffer_.begin() + excess);
    }
}
