#include "audio_tx_perf_probe.h"
#include "perf_diag.h"

#include <array>
#include <atomic>
#include <mutex>

#include <esp_log.h>
#include <esp_timer.h>

#define TAG "AudioTxPerfProbe"

namespace {

constexpr int64_t kReportIntervalUs = 5 * 1000 * 1000;

struct StageStats {
    std::atomic<uint64_t> count{0};
    std::atomic<uint64_t> total_us{0};
    std::atomic<uint64_t> max_us{0};
};

std::array<StageStats, static_cast<size_t>(AudioTxPerfStage::kCount)> g_stage_stats = {};
std::atomic<uint64_t> g_notify_count{0};
std::atomic<uint64_t> g_notify_coalesced_count{0};
std::atomic<uint64_t> g_drain_count{0};
std::atomic<uint64_t> g_drain_packet_total{0};
std::atomic<uint64_t> g_drain_packet_max{0};
std::atomic<uint64_t> g_send_call_count{0};
std::atomic<uint64_t> g_send_fail_count{0};
std::atomic<int64_t> g_pending_notify_us{0};
std::atomic<int64_t> g_last_report_us{0};
std::mutex g_report_mutex;

const char* StageName(AudioTxPerfStage stage) {
    switch (stage) {
    case AudioTxPerfStage::kDispatchWait:
        return "dispatch_wait";
    case AudioTxPerfStage::kQueueResidence:
        return "queue_residence";
    case AudioTxPerfStage::kSendCall:
        return "send_call";
    case AudioTxPerfStage::kDrainLoop:
        return "drain_loop";
    case AudioTxPerfStage::kCount:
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

void RecordStage(AudioTxPerfStage stage, uint64_t elapsed_us) {
    if (elapsed_us == 0) {
        return;
    }

    auto& stats = g_stage_stats[static_cast<size_t>(stage)];
    stats.count.fetch_add(1, std::memory_order_relaxed);
    stats.total_us.fetch_add(elapsed_us, std::memory_order_relaxed);
    UpdateMax(stats.max_us, elapsed_us);
}

}  // namespace

void AudioTxPerfProbe::OnQueueNotified() {
    if (!PerfDiagEnabled()) {
        return;
    }
    g_notify_count.fetch_add(1, std::memory_order_relaxed);

    const int64_t now = PerfNowUs();
    int64_t expected = 0;
    if (!g_pending_notify_us.compare_exchange_strong(expected, now, std::memory_order_relaxed)) {
        g_notify_coalesced_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void AudioTxPerfProbe::OnDrainBegin() {
    if (!PerfDiagEnabled()) {
        return;
    }
    g_drain_count.fetch_add(1, std::memory_order_relaxed);

    const int64_t now = PerfNowUs();
    const int64_t pending_notify_us = g_pending_notify_us.exchange(0, std::memory_order_relaxed);
    if (pending_notify_us > 0 && now > pending_notify_us) {
        RecordStage(AudioTxPerfStage::kDispatchWait, static_cast<uint64_t>(now - pending_notify_us));
    }
}

void AudioTxPerfProbe::RecordQueueResidence(uint64_t elapsed_us) {
    if (!PerfDiagEnabled()) {
        return;
    }
    RecordStage(AudioTxPerfStage::kQueueResidence, elapsed_us);
}

void AudioTxPerfProbe::RecordSendCall(uint64_t elapsed_us, bool success) {
    if (!PerfDiagEnabled()) {
        return;
    }
    g_send_call_count.fetch_add(1, std::memory_order_relaxed);
    if (!success) {
        g_send_fail_count.fetch_add(1, std::memory_order_relaxed);
    }
    RecordStage(AudioTxPerfStage::kSendCall, elapsed_us);
}

void AudioTxPerfProbe::OnDrainEnd(uint64_t elapsed_us, uint32_t packet_count) {
    if (!PerfDiagEnabled()) {
        return;
    }
    g_drain_packet_total.fetch_add(packet_count, std::memory_order_relaxed);
    UpdateMax(g_drain_packet_max, packet_count);
    RecordStage(AudioTxPerfStage::kDrainLoop, elapsed_us);
}

void AudioTxPerfProbe::MaybeReport() {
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
    std::array<Snapshot, static_cast<size_t>(AudioTxPerfStage::kCount)> snapshots = {};
    bool has_stage_data = false;
    for (size_t index = 0; index < snapshots.size(); ++index) {
        auto& stats = g_stage_stats[index];
        snapshots[index].count = stats.count.exchange(0, std::memory_order_relaxed);
        snapshots[index].total_us = stats.total_us.exchange(0, std::memory_order_relaxed);
        snapshots[index].max_us = stats.max_us.exchange(0, std::memory_order_relaxed);
        has_stage_data = has_stage_data || snapshots[index].count > 0;
    }

    const uint64_t notify_count = g_notify_count.exchange(0, std::memory_order_relaxed);
    const uint64_t notify_coalesced_count = g_notify_coalesced_count.exchange(0, std::memory_order_relaxed);
    const uint64_t drain_count = g_drain_count.exchange(0, std::memory_order_relaxed);
    const uint64_t drain_packet_total = g_drain_packet_total.exchange(0, std::memory_order_relaxed);
    const uint64_t drain_packet_max = g_drain_packet_max.exchange(0, std::memory_order_relaxed);
    const uint64_t send_call_count = g_send_call_count.exchange(0, std::memory_order_relaxed);
    const uint64_t send_fail_count = g_send_fail_count.exchange(0, std::memory_order_relaxed);

    if (!has_stage_data && notify_count == 0 && notify_coalesced_count == 0 &&
        drain_count == 0 && send_call_count == 0 && send_fail_count == 0) {
        return;
    }

    const uint32_t window_ms = ClampU64ToU32(static_cast<uint64_t>((now - last_report_us) / 1000));
    const uint64_t avg_batch_packets = drain_count == 0 ? 0 : drain_packet_total / drain_count;
    ESP_LOGI(TAG,
             "audio_tx_diag window_ms=%lu notify=%lu notify_coalesced=%lu drains=%lu send_calls=%lu send_fail=%lu batch_avg_packets=%lu batch_max_packets=%lu",
             static_cast<unsigned long>(window_ms),
             static_cast<unsigned long>(ClampU64ToU32(notify_count)),
             static_cast<unsigned long>(ClampU64ToU32(notify_coalesced_count)),
             static_cast<unsigned long>(ClampU64ToU32(drain_count)),
             static_cast<unsigned long>(ClampU64ToU32(send_call_count)),
             static_cast<unsigned long>(ClampU64ToU32(send_fail_count)),
             static_cast<unsigned long>(ClampU64ToU32(avg_batch_packets)),
             static_cast<unsigned long>(ClampU64ToU32(drain_packet_max)));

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
                 "audio_tx_diag stage=%s count=%lu avg_us=%lu max_us=%lu total_us=%lu",
                 StageName(static_cast<AudioTxPerfStage>(index)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.count)),
                 static_cast<unsigned long>(ClampU64ToU32(avg_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.max_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.total_us)));
    }
}

void AudioTxPerfProbe::Reset() {
    if (!PerfDiagEnabled()) {
        return;
    }
    for (auto& stats : g_stage_stats) {
        stats.count.store(0, std::memory_order_relaxed);
        stats.total_us.store(0, std::memory_order_relaxed);
        stats.max_us.store(0, std::memory_order_relaxed);
    }
    g_notify_count.store(0, std::memory_order_relaxed);
    g_notify_coalesced_count.store(0, std::memory_order_relaxed);
    g_drain_count.store(0, std::memory_order_relaxed);
    g_drain_packet_total.store(0, std::memory_order_relaxed);
    g_drain_packet_max.store(0, std::memory_order_relaxed);
    g_send_call_count.store(0, std::memory_order_relaxed);
    g_send_fail_count.store(0, std::memory_order_relaxed);
    g_pending_notify_us.store(0, std::memory_order_relaxed);
    g_last_report_us.store(0, std::memory_order_relaxed);
}
