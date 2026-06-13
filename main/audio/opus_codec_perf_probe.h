#ifndef OPUS_CODEC_PERF_PROBE_H_
#define OPUS_CODEC_PERF_PROBE_H_

#include <cstddef>
#include <cstdint>

enum class OpusCodecPerfStage : uint8_t {
    kWait = 0,
    kDecode,
    kResample,
    kDecodeEnqueue,
    kEncode,
    kSendEnqueue,
    kTestingEnqueue,
    kCount,
};

enum class OpusCodecQueueType : uint8_t {
    kEncode = 0,
    kDecode,
    kSend,
    kPlayback,
    kTesting,
    kCount,
};

class OpusCodecPerfProbe {
public:
    static void RecordStage(OpusCodecPerfStage stage,
                            uint64_t elapsed_us,
                            uint64_t sample_count = 1,
                            uint64_t max_elapsed_us = 0);
    static void RecordQueueDepth(OpusCodecQueueType queue, size_t depth);
    static void RecordReadyState(bool decode_ready, bool encode_ready);
    static void MaybeReport();
    static void Reset();
};

#endif  // OPUS_CODEC_PERF_PROBE_H_
