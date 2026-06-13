#include "audio_debugger.h"
#include "sdkconfig.h"

#include <esp_log.h>
#include <algorithm>

#include "board.h"

#define TAG "AudioDebugger"

AudioDebugger::AudioDebugger() {
#if CONFIG_USE_AUDIO_DEBUGGER
    http_url_ = NormalizeHttpUrl(CONFIG_AUDIO_DEBUG_UDP_SERVER);
    ESP_LOGI(TAG, "Audio debug HTTP URL: %s", http_url_.c_str());
#endif
}

AudioDebugger::~AudioDebugger() {
#if CONFIG_USE_AUDIO_DEBUGGER
    std::lock_guard<std::mutex> lock(mutex_);
    CloseStreamLocked(raw_stream_);
    CloseStreamLocked(aec_stream_);
#endif
}

void AudioDebugger::SetEnabled(bool enabled) {
#if CONFIG_USE_AUDIO_DEBUGGER
    std::lock_guard<std::mutex> lock(mutex_);
    if (enabled_ == enabled) {
        return;
    }

    enabled_ = enabled;
    if (!enabled_) {
        CloseStreamLocked(raw_stream_);
        CloseStreamLocked(aec_stream_);
    }
    ESP_LOGI(TAG, "Audio debug dump %s", enabled_ ? "enabled" : "disabled");
#else
    (void)enabled;
#endif
}

const char* AudioDebugger::StreamTypeToString(AudioDebugStreamType type) {
    return type == AudioDebugStreamType::kRaw ? "raw" : "aec";
}

AudioDebugger::StreamState& AudioDebugger::GetStreamState(AudioDebugStreamType type) {
    return type == AudioDebugStreamType::kRaw ? raw_stream_ : aec_stream_;
}

std::string AudioDebugger::NormalizeHttpUrl(const std::string& configured_url) const {
    if (configured_url.empty()) {
        return "";
    }
    if (configured_url.find("://") != std::string::npos) {
        return configured_url;
    }
    return "http://" + configured_url;
}

std::string AudioDebugger::BuildStreamUrl(AudioDebugStreamType type) const {
    std::string url = http_url_;
    const std::string stream_name = StreamTypeToString(type);

    const std::string placeholder = "{stream}";
    size_t pos = url.find(placeholder);
    if (pos != std::string::npos) {
        url.replace(pos, placeholder.size(), stream_name);
        return url;
    }

    size_t scheme_pos = url.find("://");
    size_t host_start = (scheme_pos == std::string::npos) ? 0 : scheme_pos + 3;
    size_t path_start = url.find('/', host_start);
    if (path_start == std::string::npos) {
        url += "/";
    }

    if (url.find('?') == std::string::npos) {
        url += "?stream=" + stream_name;
    } else {
        url += "&stream=" + stream_name;
    }
    return url;
}

std::chrono::milliseconds AudioDebugger::GetBackoffDelay(uint32_t consecutive_failures) const {
    uint32_t exp = std::min<uint32_t>(consecutive_failures, 5u);
    uint32_t delay_ms = 200u << exp;
    delay_ms = std::min<uint32_t>(delay_ms, 5000u);
    return std::chrono::milliseconds(delay_ms);
}

bool AudioDebugger::OpenStreamLocked(StreamState& stream, AudioDebugStreamType type, int sample_rate, int channels) {
    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGW(TAG, "Network is nullptr, cannot open audio debug stream");
        return false;
    }

    int connect_id = (type == AudioDebugStreamType::kRaw) ? 5 : 6;
    auto http = network->CreateHttp(connect_id);
    if (!http) {
        ESP_LOGW(TAG, "Failed to create HTTP client for %s stream", StreamTypeToString(type));
        return false;
    }

    http->SetKeepAlive(true);
    http->SetTimeout(15000);
    http->SetHeader("Transfer-Encoding", "chunked");
    http->SetHeader("Content-Type", "application/octet-stream");
    http->SetHeader("x-audio-stream", StreamTypeToString(type));
    http->SetHeader("x-audio-sample-rates", std::to_string(sample_rate));
    http->SetHeader("x-audio-bits", "16");
    http->SetHeader("x-audio-channel", std::to_string(channels));

    std::string stream_url = BuildStreamUrl(type);
    if (!http->Open("POST", stream_url)) {
        ESP_LOGW(TAG, "Failed to open audio debug HTTP stream(%s): %s",
                 StreamTypeToString(type), stream_url.c_str());
        return false;
    }

    stream.http = std::move(http);
    stream.url = stream_url;
    stream.sample_rate = sample_rate;
    stream.channels = channels;
    stream.opened = true;
    stream.consecutive_failures = 0;
    stream.next_retry_at = std::chrono::steady_clock::time_point{};
    ESP_LOGI(TAG, "Opened audio debug stream(%s): sample_rate=%d channels=%d url=%s",
             StreamTypeToString(type), sample_rate, channels, stream.url.c_str());
    return true;
}

void AudioDebugger::CloseStreamLocked(StreamState& stream) {
    if (!stream.http) {
        stream.url.clear();
        stream.opened = false;
        stream.sample_rate = 0;
        stream.channels = 0;
        return;
    }

    if (stream.opened) {
        stream.http->Write("", 0);
    }
    stream.http->Close();
    stream.http.reset();
    stream.url.clear();
    stream.opened = false;
    stream.sample_rate = 0;
    stream.channels = 0;
}

void AudioDebugger::Feed(AudioDebugStreamType type, const std::vector<int16_t>& data, int sample_rate, int channels) {
#if CONFIG_USE_AUDIO_DEBUGGER
    if (data.empty() || sample_rate <= 0 || channels <= 0 || http_url_.empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!enabled_) {
        return;
    }

    auto& stream = GetStreamState(type);
    auto now = std::chrono::steady_clock::now();
    if (stream.next_retry_at != std::chrono::steady_clock::time_point{} && now < stream.next_retry_at) {
        return;
    }

    if (!stream.opened || !stream.http || stream.sample_rate != sample_rate || stream.channels != channels) {
        CloseStreamLocked(stream);
        if (!OpenStreamLocked(stream, type, sample_rate, channels)) {
            stream.consecutive_failures++;
            stream.next_retry_at = std::chrono::steady_clock::now() + GetBackoffDelay(stream.consecutive_failures);
            return;
        }
    }

    int ret = stream.http->Write(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(int16_t));
    if (ret > 0) {
        return;
    }

    int status = stream.http->GetStatusCode();
    std::string body = stream.http->ReadAll();
    ESP_LOGW(TAG, "Write %s stream failed, status=%d, response=%s, reconnecting...",
             StreamTypeToString(type), status, body.empty() ? "<empty>" : body.c_str());

    CloseStreamLocked(stream);
    stream.consecutive_failures++;
    stream.next_retry_at = std::chrono::steady_clock::now() + GetBackoffDelay(stream.consecutive_failures);
    if (!OpenStreamLocked(stream, type, sample_rate, channels)) {
        return;
    }

    ret = stream.http->Write(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(int16_t));
    if (ret > 0) {
        return;
    }

    int status2 = stream.http->GetStatusCode();
    std::string body2 = stream.http->ReadAll();
    ESP_LOGW(TAG, "Retry write %s stream failed, status=%d, response=%s",
             StreamTypeToString(type), status2, body2.empty() ? "<empty>" : body2.c_str());
    CloseStreamLocked(stream);
    stream.consecutive_failures++;
    stream.next_retry_at = std::chrono::steady_clock::now() + GetBackoffDelay(stream.consecutive_failures);
#else
    (void)type;
    (void)data;
    (void)sample_rate;
    (void)channels;
#endif
}
