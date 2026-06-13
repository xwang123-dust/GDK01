#ifndef AUDIO_TX_PERF_PROBE_H_
#define AUDIO_TX_PERF_PROBE_H_

#include <cstdint>

enum class AudioTxPerfStage : uint8_t {
    kDispatchWait = 0,
    kQueueResidence,
    kSendCall,
    kDrainLoop,
    kCount,
};

class AudioTxPerfProbe {
public:
    static void OnQueueNotified();
    static void OnDrainBegin();
    static void RecordQueueResidence(uint64_t elapsed_us);
    static void RecordSendCall(uint64_t elapsed_us, bool success);
    static void OnDrainEnd(uint64_t elapsed_us, uint32_t packet_count);
    static void MaybeReport();
    static void Reset();
};

#endif  // AUDIO_TX_PERF_PROBE_H_
