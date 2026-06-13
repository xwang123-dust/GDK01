#include "opus_codec_perf_probe.h"
#include "perf_diag.h"

#include <array>
#include <atomic>
#include <mutex>

#include <esp_log.h>
#include <esp_timer.h>

#define TAG "OpusCodecPerfProbe"

namespace {

constexpr int64_t kReportIntervalUs = 5 * 1000 * 1000;

struct StageStats {
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> total_us{0};
    std::atomic<uint64_t> max_us{0};
};

struct QueueStats {
    std::atomic<uint64_t> max_depth{0};
};

std::array<StageStats, static_cast<size_t>(OpusCodecPerfStage::kCount)> g_stage_stats = {};
std::array<QueueStats, static_cast<size_t>(OpusCodecQueueType::kCount)> g_queue_stats = {};
std::atomic<uint64_t> g_decode_ready_count{0};
std::atomic<uint64_t> g_encode_ready_count{0};
std::atomic<uint64_t> g_dual_ready_count{0};
std::atomic<int64_t> g_last_report_us{0};
std::mutex g_report_mutex;

const char* StageName(OpusCodecPerfStage stage) {
    switch (stage) {
    case OpusCodecPerfStage::kWait:
        return "wait";
    case OpusCodecPerfStage::kDecode:
        return "decode";
    case OpusCodecPerfStage::kResample:
        return "resample";
    case OpusCodecPerfStage::kDecodeEnqueue:
        return "decode_enqueue";
    case OpusCodecPerfStage::kEncode:
        return "encode";
    case OpusCodecPerfStage::kSendEnqueue:
        return "send_enqueue";
    case OpusCodecPerfStage::kTestingEnqueue:
        return "testing_enqueue";
    case OpusCodecPerfStage::kCount:
        break;
    }
    return "unknown";
}

void UpdateMax(std::atomic<uint64_t>& target, uint64_t value) {
    uint64_t current = target.load(std::memory_order_relaxed);
    while (current < value &&
           !target.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
    }
}

uint32_t ClampU64ToU32(uint64_t value) {
    constexpr uint64_t kMaxU32 = 0xFFFFFFFFULL;
    return static_cast<uint32_t>(value > kMaxU32 ? kMaxU32 : value);
}

double SafePercent(uint64_t numerator, uint64_t denominator) {
    if (denominator == 0) {
        return 0.0;
    }
    return static_cast<double>(numerator) * 100.0 / static_cast<double>(denominator);
}

}  // namespace

void OpusCodecPerfProbe::RecordStage(OpusCodecPerfStage stage,
                                     uint64_t elapsed_us,
                                     uint64_t sample_count,
                                     uint64_t max_elapsed_us) {
    if (!PerfDiagEnabled()) {
        return;
    }
    if (elapsed_us == 0 || sample_count == 0) {
        return;
    }

    auto& stats = g_stage_stats[static_cast<size_t>(stage)];
    stats.count.fetch_add(sample_count, std::memory_order_relaxed);
    stats.total_us.fetch_add(elapsed_us, std::memory_order_relaxed);
    UpdateMax(stats.max_us, max_elapsed_us != 0 ? max_elapsed_us : elapsed_us);
}

void OpusCodecPerfProbe::RecordQueueDepth(OpusCodecQueueType queue, size_t depth) {
    if (!PerfDiagEnabled()) {
        return;
    }
    auto& stats = g_queue_stats[static_cast<size_t>(queue)];
    UpdateMax(stats.max_depth, static_cast<uint64_t>(depth));
}

void OpusCodecPerfProbe::RecordReadyState(bool decode_ready, bool encode_ready) {
    if (!PerfDiagEnabled()) {
        return;
    }
    if (decode_ready) {
        g_decode_ready_count.fetch_add(1, std::memory_order_relaxed);
    }
    if (encode_ready) {
        g_encode_ready_count.fetch_add(1, std::memory_order_relaxed);
    }
    if (decode_ready && encode_ready) {
        g_dual_ready_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void OpusCodecPerfProbe::MaybeReport() {
    if (!PerfDiagEnabled()) {
        return;
    }

    int64_t now = PerfNowUs();
    int64_t last_report_us = g_last_report_us.load(std::memory_order_relaxed);
    if (last_report_us == 0) {
        std::lock_guard<std::mutex> lock(g_report_mutex);
        if (g_last_report_us.load(std::memory_order_relaxed) == 0) {
            g_last_report_us.store(now, std::memory_order_relaxed);
        }
        return;
    }
    if ((now - last_report_us) < kReportIntervalUs) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_report_mutex);
    now = PerfNowUs();
    last_report_us = g_last_report_us.load(std::memory_order_relaxed);
    if (last_report_us == 0) {
        g_last_report_us.store(now, std::memory_order_relaxed);
        return;
    }
    if ((now - last_report_us) < kReportIntervalUs) {
        return;
    }
    g_last_report_us.store(now, std::memory_order_relaxed);

    struct Snapshot {
        uint64_t count = 0;
        uint64_t total_us = 0;
        uint64_t max_us = 0;
    };
    std::array<Snapshot, static_cast<size_t>(OpusCodecPerfStage::kCount)> snapshots = {};
    std::array<uint64_t, static_cast<size_t>(OpusCodecQueueType::kCount)> queue_max_depths = {};
    uint64_t total_work_us = 0;

    for (size_t index = 0; index < snapshots.size(); ++index) {
        auto& stats = g_stage_stats[index];
        snapshots[index].count = stats.count.exchange(0, std::memory_order_relaxed);
        snapshots[index].total_us = stats.total_us.exchange(0, std::memory_order_relaxed);
        snapshots[index].max_us = stats.max_us.exchange(0, std::memory_order_relaxed);
        if (index != static_cast<size_t>(OpusCodecPerfStage::kWait)) {
            total_work_us += snapshots[index].total_us;
        }
    }

    bool has_queue_depth = false;
    for (size_t index = 0; index < queue_max_depths.size(); ++index) {
        queue_max_depths[index] = g_queue_stats[index].max_depth.exchange(0, std::memory_order_relaxed);
        has_queue_depth = has_queue_depth || queue_max_depths[index] > 0;
    }

    const uint64_t decode_ready_count = g_decode_ready_count.exchange(0, std::memory_order_relaxed);
    const uint64_t encode_ready_count = g_encode_ready_count.exchange(0, std::memory_order_relaxed);
    const uint64_t dual_ready_count = g_dual_ready_count.exchange(0, std::memory_order_relaxed);

    if (total_work_us == 0 && !has_queue_depth &&
        decode_ready_count == 0 && encode_ready_count == 0 && dual_ready_count == 0) {
        return;
    }

    const uint32_t window_ms = ClampU64ToU32(static_cast<uint64_t>((now - last_report_us) / 1000));
    const auto& wait_snapshot = snapshots[static_cast<size_t>(OpusCodecPerfStage::kWait)];
    ESP_LOGI(TAG,
             "opus_codec_diag window_ms=%lu work_us=%lu wait_us=%lu ready_decode=%lu ready_encode=%lu ready_both=%lu q_encode=%lu q_decode=%lu q_send=%lu q_playback=%lu q_testing=%lu",
             static_cast<unsigned long>(window_ms),
             static_cast<unsigned long>(ClampU64ToU32(total_work_us)),
             static_cast<unsigned long>(ClampU64ToU32(wait_snapshot.total_us)),
             static_cast<unsigned long>(ClampU64ToU32(decode_ready_count)),
             static_cast<unsigned long>(ClampU64ToU32(encode_ready_count)),
             static_cast<unsigned long>(ClampU64ToU32(dual_ready_count)),
             static_cast<unsigned long>(ClampU64ToU32(queue_max_depths[static_cast<size_t>(OpusCodecQueueType::kEncode)])),
             static_cast<unsigned long>(ClampU64ToU32(queue_max_depths[static_cast<size_t>(OpusCodecQueueType::kDecode)])),
             static_cast<unsigned long>(ClampU64ToU32(queue_max_depths[static_cast<size_t>(OpusCodecQueueType::kSend)])),
             static_cast<unsigned long>(ClampU64ToU32(queue_max_depths[static_cast<size_t>(OpusCodecQueueType::kPlayback)])),
             static_cast<unsigned long>(ClampU64ToU32(queue_max_depths[static_cast<size_t>(OpusCodecQueueType::kTesting)])));

    if (!PerfDiagVerboseEnabled()) {
        return;
    }

    for (size_t index = 0; index < snapshots.size(); ++index) {
        const auto& snapshot = snapshots[index];
        if (snapshot.count == 0) {
            continue;
        }

        const uint64_t avg_us = snapshot.total_us / snapshot.count;
        const uint64_t denominator = index == static_cast<size_t>(OpusCodecPerfStage::kWait)
            ? wait_snapshot.total_us
            : total_work_us;
        ESP_LOGI(TAG,
                 "opus_codec_diag stage=%s count=%lu avg_us=%lu max_us=%lu total_us=%lu share=%.1f%%",
                 StageName(static_cast<OpusCodecPerfStage>(index)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.count)),
                 static_cast<unsigned long>(ClampU64ToU32(avg_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.max_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.total_us)),
                 SafePercent(snapshot.total_us, denominator));
    }

}

void OpusCodecPerfProbe::Reset() {
    if (!PerfDiagEnabled()) {
        return;
    }
    for (auto& stats : g_stage_stats) {
        stats.count.store(0, std::memory_order_relaxed);
        stats.total_us.store(0, std::memory_order_relaxed);
        stats.max_us.store(0, std::memory_order_relaxed);
    }
    for (auto& stats : g_queue_stats) {
        stats.max_depth.store(0, std::memory_order_relaxed);
    }
    g_decode_ready_count.store(0, std::memory_order_relaxed);
    g_encode_ready_count.store(0, std::memory_order_relaxed);
    g_dual_ready_count.store(0, std::memory_order_relaxed);
    g_last_report_us.store(0, std::memory_order_relaxed);
}
