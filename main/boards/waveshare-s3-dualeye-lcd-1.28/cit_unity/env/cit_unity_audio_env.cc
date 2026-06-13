#include "cit_unity_audio_env.h"

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "assets/lang_config.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>

#include <atomic>
#include <vector>

namespace dualeye_cit_unity {

namespace {
constexpr const char* TAG = "cit_audio_env";
constexpr uint32_t kSpeakerLoopPollMs = 50;
constexpr uint32_t kSpeakerLoopGapMs = 120;
constexpr uint32_t kRecordFrameMs = 60;
constexpr uint32_t kAudioDrainTimeoutMs = 2000;

bool g_audio_env_initialized = false;
bool g_speaker_loop_running = false;
TaskHandle_t g_speaker_loop_task = nullptr;
std::atomic<CitUnityAudioLoopbackPhase> g_loopback_phase = CitUnityAudioLoopbackPhase::kIdle;
std::atomic<bool> g_loopback_running = false;
std::atomic<bool> g_loopback_advance_requested = false;
std::atomic<bool> g_loopback_stop_requested = false;
TaskHandle_t g_loopback_task = nullptr;

bool cit_unity_audio_env_get_service_and_codec(Application** out_app, AudioService** out_service, AudioCodec** out_codec) {
    if (out_app == nullptr || out_service == nullptr || out_codec == nullptr) {
        return false;
    }

    Board& board = Board::GetInstance();
    AudioCodec* codec = board.GetAudioCodec();
    if (codec == nullptr) {
        ESP_LOGE(TAG, "Audio codec is not available");
        return false;
    }

    Application& app = Application::GetInstance();
    *out_app = &app;
    *out_service = &app.GetAudioService();
    *out_codec = codec;
    return true;
}

void cit_unity_audio_env_speaker_loop_task(void* /*arg*/) {
    Application* app = nullptr;
    AudioService* service = nullptr;
    AudioCodec* codec = nullptr;
    if (!cit_unity_audio_env_get_service_and_codec(&app, &service, &codec)) {
        g_speaker_loop_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    ESP_LOGI(TAG, "Speaker loop task started");
    while (g_speaker_loop_running) {
        app->PlaySound(Lang::Sounds::OGG_SUCCESS);
        while (g_speaker_loop_running && !service->IsIdle()) {
            vTaskDelay(pdMS_TO_TICKS(kSpeakerLoopPollMs));
        }
        if (!g_speaker_loop_running) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(kSpeakerLoopGapMs));
    }

    ESP_LOGI(TAG, "Speaker loop task stopped");
    g_speaker_loop_task = nullptr;
    vTaskDelete(nullptr);
}

void cit_unity_audio_env_loopback_task(void* arg) {
    const uint32_t record_ms = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));

    Application* app = nullptr;
    AudioService* service = nullptr;
    AudioCodec* codec = nullptr;
    if (!cit_unity_audio_env_get_service_and_codec(&app, &service, &codec)) {
        g_loopback_phase.store(CitUnityAudioLoopbackPhase::kIdle);
        g_loopback_running.store(false);
        g_loopback_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    cit_unity_audio_env_flush_audio_state();

    const int frame_samples = static_cast<int>(kRecordFrameMs * 16000 / 1000);
    const int frame_count = static_cast<int>((record_ms + kRecordFrameMs - 1) / kRecordFrameMs);
    std::vector<int16_t> recorded_pcm;
    recorded_pcm.reserve(static_cast<size_t>(frame_samples * frame_count));

    g_loopback_phase.store(CitUnityAudioLoopbackPhase::kRecording);
    ESP_LOGI(TAG, "Loopback recording started, target=%u ms", static_cast<unsigned>(record_ms));
    for (int i = 0; i < frame_count; ++i) {
        if (g_loopback_stop_requested.load()) {
            break;
        }
        if (g_loopback_advance_requested.load()) {
            break;
        }

        std::vector<int16_t> frame;
        if (!service->ReadAudioData(frame, 16000, frame_samples)) {
            ESP_LOGE(TAG, "Failed to read audio frame %d", i);
            g_loopback_stop_requested.store(true);
            break;
        }

        if (codec->input_channels() == 2 || codec->input_reference()) {
            for (size_t sample = 0; sample + 1 < frame.size(); sample += 2) {
                recorded_pcm.push_back(frame[sample]);
            }
        } else {
            recorded_pcm.insert(recorded_pcm.end(), frame.begin(), frame.end());
        }
    }

    if (!g_loopback_stop_requested.load() && !recorded_pcm.empty()) {
        g_loopback_phase.store(CitUnityAudioLoopbackPhase::kPlayback);
        g_loopback_advance_requested.store(false);
        codec->EnableOutput(true);
        ESP_LOGI(TAG, "Loopback playback started, pcm_samples=%u", static_cast<unsigned>(recorded_pcm.size()));

        const size_t playback_chunk_samples = static_cast<size_t>(frame_samples);
        while (!g_loopback_stop_requested.load()) {
            for (size_t offset = 0; offset < recorded_pcm.size() && !g_loopback_stop_requested.load(); offset += playback_chunk_samples) {
                const size_t chunk_size = ((offset + playback_chunk_samples) <= recorded_pcm.size())
                                              ? playback_chunk_samples
                                              : (recorded_pcm.size() - offset);
                std::vector<int16_t> playback_chunk(recorded_pcm.begin() + static_cast<long>(offset),
                                                    recorded_pcm.begin() + static_cast<long>(offset + chunk_size));
                codec->OutputData(playback_chunk);
            }
        }
    }

    uint32_t waited_ms = 0;
    while (!service->IsIdle() && waited_ms < kAudioDrainTimeoutMs) {
        vTaskDelay(pdMS_TO_TICKS(20));
        waited_ms += 20;
    }
    codec->EnableOutput(false);
    codec->EnableInput(false);

    g_loopback_phase.store(CitUnityAudioLoopbackPhase::kIdle);
    g_loopback_running.store(false);
    g_loopback_advance_requested.store(false);
    g_loopback_stop_requested.store(false);
    g_loopback_task = nullptr;
    ESP_LOGI(TAG, "Loopback task stopped");
    vTaskDelete(nullptr);
}

}  // namespace

bool cit_unity_audio_env_init() {
    if (g_audio_env_initialized) {
        return true;
    }

    Application* app = nullptr;
    AudioService* service = nullptr;
    AudioCodec* codec = nullptr;
    if (!cit_unity_audio_env_get_service_and_codec(&app, &service, &codec)) {
        return false;
    }

    service->Initialize(codec);
    service->Start();
    g_audio_env_initialized = true;
    ESP_LOGI(TAG,
             "Audio env initialized input_sr=%d output_sr=%d input_ch=%d output_ch=%d",
             codec->input_sample_rate(),
             codec->output_sample_rate(),
             codec->input_channels(),
             codec->output_channels());
    return true;
}

bool cit_unity_audio_env_start_speaker_loop() {
    if (!cit_unity_audio_env_init()) {
        return false;
    }
    if (g_speaker_loop_running) {
        ESP_LOGW(TAG, "Speaker loop already running");
        return true;
    }

    g_speaker_loop_running = true;
    BaseType_t created = xTaskCreate(
        cit_unity_audio_env_speaker_loop_task,
        "cit_spk_loop",
        4096,
        nullptr,
        4,
        &g_speaker_loop_task);
    if (created != pdPASS) {
        g_speaker_loop_running = false;
        g_speaker_loop_task = nullptr;
        ESP_LOGE(TAG, "Failed to create speaker loop task");
        return false;
    }
    return true;
}

void cit_unity_audio_env_stop_speaker_loop() {
    Application* app = nullptr;
    AudioService* service = nullptr;
    AudioCodec* codec = nullptr;
    g_speaker_loop_running = false;
    while (g_speaker_loop_task != nullptr) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    if (!cit_unity_audio_env_get_service_and_codec(&app, &service, &codec)) {
        return;
    }

    uint32_t waited_ms = 0;
    while (!service->IsIdle() && waited_ms < kAudioDrainTimeoutMs) {
        vTaskDelay(pdMS_TO_TICKS(20));
        waited_ms += 20;
    }
    if (!service->IsIdle()) {
        ESP_LOGW(TAG, "Timed out waiting for speaker queue drain");
    }
    codec->EnableOutput(false);
}

void cit_unity_audio_env_flush_audio_state() {
    Application* app = nullptr;
    AudioService* service = nullptr;
    AudioCodec* codec = nullptr;
    if (!cit_unity_audio_env_get_service_and_codec(&app, &service, &codec)) {
        return;
    }

    if (g_speaker_loop_running) {
        cit_unity_audio_env_stop_speaker_loop();
    }

    service->ResetDecoder();
    codec->EnableOutput(false);
    codec->EnableInput(false);
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_LOGI(TAG, "Audio state flushed");
}

bool cit_unity_audio_env_start_loopback(uint32_t record_ms) {
    if (!cit_unity_audio_env_init()) {
        return false;
    }
    if (g_loopback_running.load()) {
        ESP_LOGW(TAG, "Loopback task already running");
        return true;
    }

    g_loopback_running.store(true);
    g_loopback_advance_requested.store(false);
    g_loopback_stop_requested.store(false);
    g_loopback_phase.store(CitUnityAudioLoopbackPhase::kIdle);

    BaseType_t created = xTaskCreate(
        cit_unity_audio_env_loopback_task,
        "cit_loopback",
        6144,
        reinterpret_cast<void*>(static_cast<uintptr_t>(record_ms)),
        4,
        &g_loopback_task);
    if (created != pdPASS) {
        g_loopback_running.store(false);
        g_loopback_task = nullptr;
        ESP_LOGE(TAG, "Failed to create loopback task");
        return false;
    }
    return true;
}

CitUnityAudioLoopbackPhase cit_unity_audio_env_get_loopback_phase() {
    return g_loopback_phase.load();
}

bool cit_unity_audio_env_request_loopback_playback() {
    if (!g_loopback_running.load()) {
        return false;
    }
    if (g_loopback_phase.load() != CitUnityAudioLoopbackPhase::kRecording) {
        return false;
    }
    g_loopback_advance_requested.store(true);
    ESP_LOGI(TAG, "Loopback recording stop requested, switching to playback");
    return true;
}

void cit_unity_audio_env_stop_loopback() {
    g_loopback_stop_requested.store(true);
    while (g_loopback_task != nullptr) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

}  // namespace dualeye_cit_unity
