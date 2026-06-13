#ifndef DUMMY_AUDIO_PROCESSOR_H
#define DUMMY_AUDIO_PROCESSOR_H

#include <vector>
#include <deque>
#include <mutex>
#include <functional>
#include <esp_aec.h>

#include "audio_processor.h"
#include "audio_codec.h"

class NoAudioProcessor : public AudioProcessor {
public:
    NoAudioProcessor() = default;
    ~NoAudioProcessor() override;

    void Initialize(AudioCodec* codec, int frame_duration_ms, srmodel_list_t* models_list) override;
    void Feed(std::vector<int16_t>&& data) override;
    void Start() override;
    void Stop() override;
    bool IsRunning() override;
    void OnOutput(std::function<void(std::vector<int16_t>&& data)> callback) override;
    void OnVadStateChange(std::function<void(bool speaking)> callback) override;
    size_t GetFeedSize() override;
    void EnableDeviceAec(bool enable) override;
    void FeedReference(std::vector<int16_t>&& data) override;

private:
    AudioCodec* codec_ = nullptr;
    int frame_samples_ = 0;
    std::function<void(std::vector<int16_t>&& data)> output_callback_;
    std::function<void(bool speaking)> vad_state_change_callback_;
    bool is_running_ = false;
    bool device_aec_enabled_ = false;
    bool aec_supported_ = false;
    int input_channels_ = 1;
    int aec_chunksize_ = 0;
    aec_handle_t* aec_handle_ = nullptr;
    std::deque<int16_t> mic_buffer_;
    std::deque<int16_t> ref_buffer_;
    std::deque<int16_t> output_buffer_;
    std::vector<int16_t> aec_mic_chunk_;
    std::vector<int16_t> aec_ref_chunk_;
    std::vector<int16_t> aec_out_chunk_;
    std::mutex process_mutex_;
    std::mutex sw_ref_mutex_;
    std::deque<int16_t> sw_ref_buffer_;
    static constexpr size_t kMaxSwRefBufferSize = 16000; // 1 second at 16kHz
};

#endif 
