#ifndef AUDIO_PERF_PROBE_H_
#define AUDIO_PERF_PROBE_H_

#include <cstdint>

enum class AudioPerfStage : uint8_t {
    kCodecRead = 0,
    kRefMix,
    kAecCopyIn,
    kAecKernel,
    kAecCopyOut,
    kAfeFeed,
    kCount,
};

class AudioPerfProbe {
public:
    static void Record(AudioPerfStage stage,
                       uint64_t elapsed_us,
                       uint64_t sample_count = 1,
                       uint64_t max_elapsed_us = 0);
    static void MaybeReport(const char* mode);
    static void Reset();
};

#endif  // AUDIO_PERF_PROBE_H_
