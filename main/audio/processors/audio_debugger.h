#ifndef AUDIO_DEBUGGER_H
#define AUDIO_DEBUGGER_H

#include <vector>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <chrono>

#include <http.h>

enum class AudioDebugStreamType : uint8_t {
    kRaw = 0,
    kAec = 1,
};

class AudioDebugger {
public:
    AudioDebugger();
    ~AudioDebugger();

    void SetEnabled(bool enabled);
    void Feed(AudioDebugStreamType type, const std::vector<int16_t>& data, int sample_rate, int channels);

private:
    struct StreamState {
        std::unique_ptr<Http> http;
        std::string url;
        int sample_rate = 0;
        int channels = 0;
        bool opened = false;
        uint32_t consecutive_failures = 0;
        std::chrono::steady_clock::time_point next_retry_at{};
    };

    std::string http_url_;
    std::mutex mutex_;
    bool enabled_ = true;
    StreamState raw_stream_;
    StreamState aec_stream_;

    static const char* StreamTypeToString(AudioDebugStreamType type);
    StreamState& GetStreamState(AudioDebugStreamType type);
    std::string BuildStreamUrl(AudioDebugStreamType type) const;
    std::chrono::milliseconds GetBackoffDelay(uint32_t consecutive_failures) const;
    bool OpenStreamLocked(StreamState& stream, AudioDebugStreamType type, int sample_rate, int channels);
    void CloseStreamLocked(StreamState& stream);
    std::string NormalizeHttpUrl(const std::string& configured_url) const;
};

#endif 
