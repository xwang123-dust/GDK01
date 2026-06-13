#include "no_audio_processor.h"
#include "audio_aec_profile.h"
#include <esp_log.h>
#include <algorithm>

#define TAG "NoAudioProcessor"

NoAudioProcessor::~NoAudioProcessor() {
    if (aec_handle_ != nullptr) {
        aec_destroy(aec_handle_);
    }
}

void NoAudioProcessor::Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) {
    (void)models_list;

    if (aec_handle_ != nullptr) {
        aec_destroy(aec_handle_);
        aec_handle_ = nullptr;
    }

    codec_ = codec;
    frame_samples_ = frame_duration_ms * 16000 / 1000;
    input_channels_ = codec_->input_channels();
    mic_buffer_.clear();
    ref_buffer_.clear();
    output_buffer_.clear();
    aec_supported_ = false;
    device_aec_enabled_ = false;

    if (input_channels_ == 1 || (codec_->input_reference() && input_channels_ >= 2)) {
        const AudioAecProfile aec_profile = GetSpeechAecProfile();
        aec_handle_ = aec_create(16000, 4, 1, aec_profile.mode);
        if (aec_handle_ != nullptr) {
            aec_chunksize_ = aec_get_chunksize(aec_handle_);
            aec_mic_chunk_.resize(aec_chunksize_);
            aec_ref_chunk_.resize(aec_chunksize_);
            aec_out_chunk_.resize(aec_chunksize_);
            aec_supported_ = true;
            ESP_LOGI(TAG,
                     "Software AEC initialized, mode=%s, chunksize=%d, reference=%s",
                     aec_profile.name,
                     aec_chunksize_,
                     input_channels_ >= 2 ? "hardware" : "software");
        } else {
            ESP_LOGE(TAG, "Failed to initialize software AEC");
        }
    }
}

void NoAudioProcessor::Feed(std::vector<int16_t>&& data) {
    std::lock_guard<std::mutex> process_lock(process_mutex_);

    if (!is_running_ || !output_callback_) {
        return;
    }

    if (!device_aec_enabled_ || !aec_supported_) {
        if (input_channels_ == 1) {
            output_callback_(std::move(data));
            return;
        }

        auto mono_data = std::vector<int16_t>(data.size() / input_channels_);
        for (size_t i = 0, j = 0; i < mono_data.size(); ++i, j += input_channels_) {
            mono_data[i] = data[j];
        }
        output_callback_(std::move(mono_data));
        return;
    }

    // Input layout is interleaved M...R, use mic ch0 + the last channel as reference.
    size_t frames = data.size() / input_channels_;
    for (size_t i = 0; i < frames; ++i) {
        size_t base = i * input_channels_;
        mic_buffer_.push_back(data[base]);
        if (input_channels_ >= 2) {
            ref_buffer_.push_back(data[base + input_channels_ - 1]);
        }
    }

    if (input_channels_ == 1) {
        std::lock_guard<std::mutex> lock(sw_ref_mutex_);
        size_t needed = mic_buffer_.size() > ref_buffer_.size()
                        ? mic_buffer_.size() - ref_buffer_.size() : 0;
        size_t available = std::min(needed, sw_ref_buffer_.size());
        for (size_t i = 0; i < available; ++i) {
            ref_buffer_.push_back(sw_ref_buffer_.front());
            sw_ref_buffer_.pop_front();
        }
        if (needed > available) {
            ref_buffer_.insert(ref_buffer_.end(), needed - available, 0);
        }
    }

    while (mic_buffer_.size() >= (size_t)aec_chunksize_ &&
           ref_buffer_.size() >= (size_t)aec_chunksize_) {
        std::copy_n(mic_buffer_.begin(), aec_chunksize_, aec_mic_chunk_.begin());
        std::copy_n(ref_buffer_.begin(), aec_chunksize_, aec_ref_chunk_.begin());
        aec_process(aec_handle_, aec_mic_chunk_.data(), aec_ref_chunk_.data(), aec_out_chunk_.data());
        output_buffer_.insert(output_buffer_.end(), aec_out_chunk_.begin(), aec_out_chunk_.end());
        for (int i = 0; i < aec_chunksize_; ++i) {
            mic_buffer_.pop_front();
            ref_buffer_.pop_front();
        }
    }

    while (output_buffer_.size() >= (size_t)frame_samples_) {
        std::vector<int16_t> frame;
        frame.reserve(frame_samples_);
        for (int i = 0; i < frame_samples_; ++i) {
            frame.push_back(output_buffer_.front());
            output_buffer_.pop_front();
        }
        output_callback_(std::move(frame));
    }
}

void NoAudioProcessor::Start() {
    std::lock_guard<std::mutex> process_lock(process_mutex_);
    mic_buffer_.clear();
    ref_buffer_.clear();
    output_buffer_.clear();
    is_running_ = true;
}

void NoAudioProcessor::Stop() {
    std::lock_guard<std::mutex> process_lock(process_mutex_);
    is_running_ = false;
    mic_buffer_.clear();
    ref_buffer_.clear();
    output_buffer_.clear();
    std::lock_guard<std::mutex> lock(sw_ref_mutex_);
    sw_ref_buffer_.clear();
}

bool NoAudioProcessor::IsRunning() {
    return is_running_;
}

void NoAudioProcessor::OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) {
    output_callback_ = callback;
}

void NoAudioProcessor::OnVadStateChange(std::function<void(bool speaking)> callback) {
    vad_state_change_callback_ = callback;
}

size_t NoAudioProcessor::GetFeedSize() {
    if (!codec_) {
        return 0;
    }
    return frame_samples_;
}

void NoAudioProcessor::EnableDeviceAec(bool enable) {
    std::lock_guard<std::mutex> process_lock(process_mutex_);

    if (enable && !aec_supported_) {
        ESP_LOGE(TAG, "Software AEC is not available");
        return;
    }
    device_aec_enabled_ = enable;
    mic_buffer_.clear();
    ref_buffer_.clear();
    output_buffer_.clear();
    {
        std::lock_guard<std::mutex> lock(sw_ref_mutex_);
        sw_ref_buffer_.clear();
    }
    ESP_LOGI(TAG, "Software AEC %s", enable ? "enabled" : "disabled");
}

void NoAudioProcessor::FeedReference(std::vector<int16_t>&& data) {
    std::lock_guard<std::mutex> process_lock(process_mutex_);

    if (!device_aec_enabled_ || !aec_supported_ || input_channels_ >= 2) {
        return;
    }

    std::lock_guard<std::mutex> lock(sw_ref_mutex_);
    sw_ref_buffer_.insert(sw_ref_buffer_.end(), data.begin(), data.end());
    while (sw_ref_buffer_.size() > kMaxSwRefBufferSize) {
        sw_ref_buffer_.pop_front();
    }
}
