#include "audio_perf_probe.h"
#include "perf_diag.h"

#include <array>
#include <atomic>
#include <mutex>

#include <esp_log.h>
#include <esp_timer.h>

#define TAG "AudioPerfProbe"

namespace {

constexpr int64_t kReportIntervalUs = 5 * 1000 * 1000;

struct StageStats {
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> total_us{0};
    std::atomic<uint64_t> max_us{0};
};

std::array<StageStats, static_cast<size_t>(AudioPerfStage::kCount)> g_stage_stats = {};
std::atomic<int64_t> g_last_report_us{0};
std::mutex g_report_mutex;

const char* StageName(AudioPerfStage stage) {
    switch (stage) {
    case AudioPerfStage::kCodecRead:
        return "codec_read";
    case AudioPerfStage::kRefMix:
        return "ref_mix";
    case AudioPerfStage::kAecCopyIn:
        return "aec_copy_in";
    case AudioPerfStage::kAecKernel:
        return "aec_kernel";
    case AudioPerfStage::kAecCopyOut:
        return "aec_copy_out";
    case AudioPerfStage::kAfeFeed:
        return "afe_feed";
    case AudioPerfStage::kCount:
        break;
    }
    return "unknown";
}

void UpdateMax(std::atomic<uint64_t>& target, uint64_t value) {
    uint64_t current = target.load(std::memory_order_relaxed);
    while (current < value && !target.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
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

void AudioPerfProbe::Record(AudioPerfStage stage,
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

void AudioPerfProbe::MaybeReport(const char* mode) {
    if (!PerfDiagEnabled()) {
        (void)mode;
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
    std::array<Snapshot, static_cast<size_t>(AudioPerfStage::kCount)> snapshots = {};
    uint64_t total_stage_us = 0;
    uint32_t active_stage_count = 0;

    for (size_t index = 0; index < snapshots.size(); ++index) {
        auto& stats = g_stage_stats[index];
        snapshots[index].count = stats.count.exchange(0, std::memory_order_relaxed);
        snapshots[index].total_us = stats.total_us.exchange(0, std::memory_order_relaxed);
        snapshots[index].max_us = stats.max_us.exchange(0, std::memory_order_relaxed);
        total_stage_us += snapshots[index].total_us;
        if (snapshots[index].count != 0) {
            ++active_stage_count;
        }
    }

    if (total_stage_us == 0) {
        return;
    }

    const uint32_t window_ms = ClampU64ToU32(static_cast<uint64_t>((now - last_report_us) / 1000));
    ESP_LOGI(TAG,
             "audio_input_diag mode=%s window_ms=%lu total_stage_us=%lu active_stages=%lu",
             mode != nullptr ? mode : "unknown",
             static_cast<unsigned long>(window_ms),
             static_cast<unsigned long>(ClampU64ToU32(total_stage_us)),
             static_cast<unsigned long>(active_stage_count));

    if (!PerfDiagVerboseEnabled()) {
        return;
    }

    for (size_t index = 0; index < snapshots.size(); ++index) {
        const auto& snapshot = snapshots[index];
        if (snapshot.count == 0) {
            continue;
        }

        const uint64_t avg_us = snapshot.total_us / snapshot.count;
        ESP_LOGI(TAG,
                 "audio_input_diag stage=%s count=%lu avg_us=%lu max_us=%lu total_us=%lu share=%.1f%%",
                 StageName(static_cast<AudioPerfStage>(index)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.count)),
                 static_cast<unsigned long>(ClampU64ToU32(avg_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.max_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.total_us)),
                 SafePercent(snapshot.total_us, total_stage_us));
    }
}

void AudioPerfProbe::Reset() {
    if (!PerfDiagEnabled()) {
        return;
    }
    for (auto& stats : g_stage_stats) {
        stats.count.store(0, std::memory_order_relaxed);
        stats.total_us.store(0, std::memory_order_relaxed);
        stats.max_us.store(0, std::memory_order_relaxed);
    }
    g_last_report_us.store(0, std::memory_order_relaxed);
}
