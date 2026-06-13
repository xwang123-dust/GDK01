#include "system_info.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <inttypes.h>
#include <limits>
#include <utility>

#include <esp_heap_caps.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>
#include <esp_log.h>
#include <esp_flash.h>
#include <esp_mac.h>
#include <esp_system.h>
#include <esp_partition.h>
#include <esp_app_desc.h>
#include <esp_ota_ops.h>
#if CONFIG_IDF_TARGET_ESP32P4
#include "esp_wifi_remote.h"
#endif
#include <esp_timer.h>

#define TAG "SystemInfo"

namespace {

struct DisplayMetricStats {
    std::atomic<uint64_t> count = 0;
    std::atomic<uint64_t> total_us = 0;
    std::atomic<uint64_t> max_us = 0;
    std::atomic<uint64_t> total_pixels = 0;
};

struct DisplayPatchAreaStats {
    std::atomic<uint64_t> frame_count = 0;
    std::atomic<uint64_t> patch_count = 0;
    std::atomic<uint64_t> sum_patch_pixels = 0;
    std::atomic<uint64_t> merged_rect_pixels = 0;
    std::atomic<uint64_t> effective_refresh_pixels = 0;
    std::atomic<uint64_t> total_canvas_pixels = 0;
    std::atomic<uint64_t> merged_refresh_count = 0;
    std::atomic<uint64_t> split_refresh_count = 0;
    std::array<std::atomic<uint64_t>, 4> area_bucket_frames = {};
    std::array<std::atomic<uint64_t>, 3> patch_count_bucket_frames = {};
    std::array<std::array<std::atomic<uint64_t>, 3>, 4> area_patch_mix_frames = {};
};

struct JpgDecodeProcessCountStats {
    std::atomic<uint64_t> frame_count = 0;
    std::atomic<uint64_t> total_process_count = 0;
    std::atomic<uint64_t> max_process_count = 0;
    std::atomic<uint64_t> non_unity_frame_count = 0;
};

struct MetricSample {
    uint64_t count = 0;
    uint64_t total_us = 0;
    uint64_t max_us = 0;
    uint64_t total_pixels = 0;
};

struct DisplayPerfSnapshot {
    MetricSample unified_timer;
    MetricSample shared_jpg_frame;
    MetricSample dual_jpg_frame;
    MetricSample shared_patch_frame;
    MetricSample dual_patch_frame;
    MetricSample avi_decode;
    MetricSample jpg_decode;
    MetricSample jpg_decode_parse;
    MetricSample jpg_decode_process;
    MetricSample jpg_decode_patch_frame;
    MetricSample jpg_decode_patch_loop_restore;
    MetricSample flush_transfer;
    MetricSample full_screen_transfer;
    MetricSample full_screen_chunk_transfer;
    MetricSample full_screen_chunk_gap;
    MetricSample full_screen_chunk_te_wait;
    MetricSample full_screen_chunk_swap;
    MetricSample full_screen_chunk_submit;
    MetricSample full_screen_benchmark;
    uint64_t patch_frame_count = 0;
    uint64_t patch_count = 0;
    uint64_t sum_patch_pixels = 0;
    uint64_t merged_rect_pixels = 0;
    uint64_t effective_refresh_pixels = 0;
    uint64_t total_canvas_pixels = 0;
    uint64_t merged_refresh_count = 0;
    uint64_t split_refresh_count = 0;
    uint32_t area_bucket_frames[4] = {};
    uint32_t patch_bucket_frames[3] = {};
    uint64_t jpg_process_count_frames = 0;
    uint64_t jpg_process_count_total = 0;
    uint64_t jpg_process_count_max = 0;
    uint64_t jpg_process_count_non_unity = 0;
};

std::array<DisplayMetricStats, static_cast<size_t>(DisplayPerfMetric::kCount)> g_display_stats = {};
DisplayPatchAreaStats g_display_patch_area_stats = {};
JpgDecodeProcessCountStats g_jpg_decode_process_count_stats = {};
std::atomic<bool> g_display_reporter_started{false};
TaskHandle_t g_display_reporter_task = nullptr;
uint32_t g_display_report_interval_ms = 5000;
SystemInfo::DisplayFullScreenTransferFn g_display_transfer_fn = {};
std::atomic<bool> g_display_transfer_sampled{false};
std::atomic<bool> g_display_transfer_logged{false};
std::atomic<int64_t> g_display_transfer_elapsed_us{-1};
std::atomic<uint32_t> g_display_transfer_width{0};
std::atomic<uint32_t> g_display_transfer_height{0};

TaskStatus_t* AllocateTaskStatusArray(UBaseType_t task_count) {
    const size_t bytes = sizeof(TaskStatus_t) * task_count;
#if CONFIG_SPIRAM
    // Prefer PSRAM for debug snapshots to avoid stealing internal SRAM during dialogue.
    auto* task_array = static_cast<TaskStatus_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (task_array != nullptr) {
        return task_array;
    }
#endif
    return static_cast<TaskStatus_t*>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
}

bool ShouldLogTaskStackDiag(const char* task_name) {
    if (task_name == nullptr) {
        return false;
    }

    if (std::strncmp(task_name, "display_perf_mo", 15) == 0) {
        return true;
    }

    static const char* const kWatchedTasks[] = {
        "audio_input",
        "audio_output",
        "opus_codec",
        "audio_detection",
    };

    for (const char* watched_task : kWatchedTasks) {
        if (std::strcmp(task_name, watched_task) == 0) {
            return true;
        }
    }
    return false;
}

const char* DisplayMetricName(DisplayPerfMetric metric) {
    switch (metric) {
    case DisplayPerfMetric::kUnifiedTimer:
        return "unified_timer";
    case DisplayPerfMetric::kSharedJpgFrame:
        return "shared_jpg_frame";
    case DisplayPerfMetric::kDualJpgFrame:
        return "dual_jpg_frame";
    case DisplayPerfMetric::kSharedPatchFrame:
        return "shared_patch_frame";
    case DisplayPerfMetric::kDualPatchFrame:
        return "dual_patch_frame";
    case DisplayPerfMetric::kAviDecode:
        return "avi_decode";
    case DisplayPerfMetric::kJpgDecode:
        return "jpg_decode";
    case DisplayPerfMetric::kJpgDecodeParse:
        return "jpg_decode_parse";
    case DisplayPerfMetric::kJpgDecodeProcess:
        return "jpg_decode_process";
    case DisplayPerfMetric::kJpgDecodePatchFrame:
        return "jpg_decode_patch_frame";
    case DisplayPerfMetric::kJpgDecodePatchLoopRestore:
        return "jpg_decode_patch_loop_restore";
    case DisplayPerfMetric::kFlushTransfer:
        return "flush_transfer";
    case DisplayPerfMetric::kFullScreenTransfer:
        return "full_screen_transfer";
    case DisplayPerfMetric::kFullScreenChunkTransfer:
        return "full_screen_chunk_transfer";
    case DisplayPerfMetric::kFullScreenChunkGap:
        return "full_screen_chunk_gap";
    case DisplayPerfMetric::kFullScreenChunkTeWait:
        return "full_screen_chunk_te_wait";
    case DisplayPerfMetric::kFullScreenChunkSwap:
        return "full_screen_chunk_swap";
    case DisplayPerfMetric::kFullScreenChunkSubmit:
        return "full_screen_chunk_submit";
    case DisplayPerfMetric::kFullScreenTransferBenchmark:
        return "full_screen_benchmark";
    case DisplayPerfMetric::kCount:
        break;
    }
    return "unknown";
}

uint32_t DisplayMetricDisplayDivisor(DisplayPerfMetric metric) {
    switch (metric) {
    case DisplayPerfMetric::kDualJpgFrame:
    case DisplayPerfMetric::kDualPatchFrame:
        return 2;
    default:
        return 1;
    }
}

DisplayMetricStats& GetDisplayMetricStats(DisplayPerfMetric metric) {
    return g_display_stats[static_cast<size_t>(metric)];
}

void UpdateDisplayMetricMax(std::atomic<uint64_t>& target, uint64_t value) {
    uint64_t current = target.load(std::memory_order_relaxed);
    while (current < value && !target.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
    }
}

uint32_t ClampU64ToU32(uint64_t value) {
    constexpr uint64_t kMax = static_cast<uint64_t>(std::numeric_limits<uint32_t>::max());
    return static_cast<uint32_t>(value > kMax ? kMax : value);
}

int32_t ClampI64ToI32(int64_t value) {
    constexpr int64_t kMax = static_cast<int64_t>(std::numeric_limits<int32_t>::max());
    constexpr int64_t kMin = static_cast<int64_t>(std::numeric_limits<int32_t>::min());
    if (value > kMax) {
        return std::numeric_limits<int32_t>::max();
    }
    if (value < kMin) {
        return std::numeric_limits<int32_t>::min();
    }
    return static_cast<int32_t>(value);
}

enum class PerfVerdict : uint8_t {
    kOk = 0,
    kWarn,
    kBad,
};

const char* PerfVerdictName(PerfVerdict verdict) {
    switch (verdict) {
    case PerfVerdict::kOk:
        return "OK";
    case PerfVerdict::kWarn:
        return "WARN";
    case PerfVerdict::kBad:
        return "BAD";
    }
    return "UNKNOWN";
}

PerfVerdict MaxVerdict(PerfVerdict lhs, PerfVerdict rhs) {
    return static_cast<PerfVerdict>(std::max(static_cast<uint8_t>(lhs), static_cast<uint8_t>(rhs)));
}

double SafePercent(uint64_t numerator, uint64_t denominator) {
    if (denominator == 0) {
        return 0.0;
    }
    return static_cast<double>(numerator) * 100.0 / static_cast<double>(denominator);
}

PerfVerdict EvaluateTimeBudget(uint64_t avg_us, uint64_t warn_us, uint64_t bad_us) {
    if (avg_us > bad_us) {
        return PerfVerdict::kBad;
    }
    if (avg_us > warn_us) {
        return PerfVerdict::kWarn;
    }
    return PerfVerdict::kOk;
}

MetricSample* GetMetricSample(DisplayPerfSnapshot& snapshot, DisplayPerfMetric metric) {
    switch (metric) {
    case DisplayPerfMetric::kUnifiedTimer:
        return &snapshot.unified_timer;
    case DisplayPerfMetric::kSharedJpgFrame:
        return &snapshot.shared_jpg_frame;
    case DisplayPerfMetric::kDualJpgFrame:
        return &snapshot.dual_jpg_frame;
    case DisplayPerfMetric::kSharedPatchFrame:
        return &snapshot.shared_patch_frame;
    case DisplayPerfMetric::kDualPatchFrame:
        return &snapshot.dual_patch_frame;
    case DisplayPerfMetric::kAviDecode:
        return &snapshot.avi_decode;
    case DisplayPerfMetric::kJpgDecode:
        return &snapshot.jpg_decode;
    case DisplayPerfMetric::kJpgDecodeParse:
        return &snapshot.jpg_decode_parse;
    case DisplayPerfMetric::kJpgDecodeProcess:
        return &snapshot.jpg_decode_process;
    case DisplayPerfMetric::kJpgDecodePatchFrame:
        return &snapshot.jpg_decode_patch_frame;
    case DisplayPerfMetric::kJpgDecodePatchLoopRestore:
        return &snapshot.jpg_decode_patch_loop_restore;
    case DisplayPerfMetric::kFlushTransfer:
        return &snapshot.flush_transfer;
    case DisplayPerfMetric::kFullScreenTransfer:
        return &snapshot.full_screen_transfer;
    case DisplayPerfMetric::kFullScreenChunkTransfer:
        return &snapshot.full_screen_chunk_transfer;
    case DisplayPerfMetric::kFullScreenChunkGap:
        return &snapshot.full_screen_chunk_gap;
    case DisplayPerfMetric::kFullScreenChunkTeWait:
        return &snapshot.full_screen_chunk_te_wait;
    case DisplayPerfMetric::kFullScreenChunkSwap:
        return &snapshot.full_screen_chunk_swap;
    case DisplayPerfMetric::kFullScreenChunkSubmit:
        return &snapshot.full_screen_chunk_submit;
    case DisplayPerfMetric::kFullScreenTransferBenchmark:
        return &snapshot.full_screen_benchmark;
    case DisplayPerfMetric::kCount:
        break;
    }
    return nullptr;
}

void LogMetricHealth(const char* metric_name,
                     const MetricSample& sample,
                     uint64_t warn_us,
                     uint64_t bad_us,
                     uint64_t budget_us) {
    if (sample.count == 0) {
        return;
    }

    const uint64_t avg_us = sample.total_us / sample.count;
    const PerfVerdict verdict = EvaluateTimeBudget(avg_us, warn_us, bad_us);
    ESP_LOGI(TAG,
             "display_diag: metric=%s status=%s count=%lu avg_us=%lu max_us=%lu budget_us=%lu load=%.1f%%",
             metric_name,
             PerfVerdictName(verdict),
             static_cast<unsigned long>(ClampU64ToU32(sample.count)),
             static_cast<unsigned long>(ClampU64ToU32(avg_us)),
             static_cast<unsigned long>(ClampU64ToU32(sample.max_us)),
             static_cast<unsigned long>(ClampU64ToU32(budget_us)),
             SafePercent(avg_us, budget_us));
}

void LogMetricFps(DisplayPerfMetric metric, const MetricSample& sample, uint32_t window_ms) {
    if (sample.count == 0 || window_ms == 0) {
        return;
    }

    const uint32_t display_divisor = DisplayMetricDisplayDivisor(metric);
    const double aggregate_fps = static_cast<double>(sample.count) * 1000.0 / static_cast<double>(window_ms);
    const double per_display_count = static_cast<double>(sample.count) / static_cast<double>(display_divisor);
    const double per_display_fps = aggregate_fps / static_cast<double>(display_divisor);
    if (display_divisor > 1) {
        ESP_LOGI(TAG,
                 "display_diag: metric=%s_fps fps=%.1f per_display_count=%.1f aggregate_fps=%.1f aggregate_count=%lu displays=%lu window_ms=%lu scope=per_display",
                 DisplayMetricName(metric),
                 per_display_fps,
                 per_display_count,
                 aggregate_fps,
                 static_cast<unsigned long>(ClampU64ToU32(sample.count)),
                 static_cast<unsigned long>(display_divisor),
                 static_cast<unsigned long>(window_ms));
        return;
    }

    ESP_LOGI(TAG,
             "display_diag: metric=%s_fps fps=%.1f count=%lu window_ms=%lu",
             DisplayMetricName(metric),
             per_display_fps,
             static_cast<unsigned long>(ClampU64ToU32(sample.count)),
             static_cast<unsigned long>(window_ms));
}

PerfVerdict LogDisplayDiagnostics(const DisplayPerfSnapshot& snapshot) {
    constexpr uint64_t kUnifiedTimerBudgetUs = 100000;
    PerfVerdict overall = PerfVerdict::kOk;

    if (snapshot.unified_timer.count != 0) {
        const uint64_t avg_us = snapshot.unified_timer.total_us / snapshot.unified_timer.count;
        const PerfVerdict verdict = EvaluateTimeBudget(avg_us, 20000, 50000);
        overall = MaxVerdict(overall, verdict);
        ESP_LOGI(TAG,
                 "display_diag: metric=unified_timer status=%s avg_us=%lu max_us=%lu budget_us=%lu load=%.1f%% headroom_us=%lu",
                 PerfVerdictName(verdict),
                 static_cast<unsigned long>(ClampU64ToU32(avg_us)),
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.unified_timer.max_us)),
                 static_cast<unsigned long>(ClampU64ToU32(kUnifiedTimerBudgetUs)),
                 SafePercent(avg_us, kUnifiedTimerBudgetUs),
                 static_cast<unsigned long>(ClampU64ToU32(avg_us < kUnifiedTimerBudgetUs ? (kUnifiedTimerBudgetUs - avg_us) : 0)));
    }

    LogMetricHealth("shared_jpg_frame", snapshot.shared_jpg_frame, 15000, 30000, kUnifiedTimerBudgetUs);
    if (snapshot.shared_jpg_frame.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.shared_jpg_frame.total_us / snapshot.shared_jpg_frame.count, 15000, 30000));
    }
    LogMetricHealth("dual_jpg_frame", snapshot.dual_jpg_frame, 15000, 30000, kUnifiedTimerBudgetUs);
    if (snapshot.dual_jpg_frame.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.dual_jpg_frame.total_us / snapshot.dual_jpg_frame.count, 15000, 30000));
    }
    LogMetricHealth("shared_patch_frame", snapshot.shared_patch_frame, 15000, 30000, kUnifiedTimerBudgetUs);
    if (snapshot.shared_patch_frame.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.shared_patch_frame.total_us / snapshot.shared_patch_frame.count, 15000, 30000));
    }
    LogMetricHealth("dual_patch_frame", snapshot.dual_patch_frame, 15000, 30000, kUnifiedTimerBudgetUs);
    if (snapshot.dual_patch_frame.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.dual_patch_frame.total_us / snapshot.dual_patch_frame.count, 15000, 30000));
    }
    LogMetricHealth("avi_decode", snapshot.avi_decode, 15000, 30000, kUnifiedTimerBudgetUs);
    if (snapshot.avi_decode.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.avi_decode.total_us / snapshot.avi_decode.count, 15000, 30000));
    }
    LogMetricHealth("jpg_decode", snapshot.jpg_decode, 10000, 20000, kUnifiedTimerBudgetUs);
    if (snapshot.jpg_decode.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.jpg_decode.total_us / snapshot.jpg_decode.count, 10000, 20000));
    }
    if (snapshot.jpg_decode.count != 0 &&
        snapshot.jpg_decode_parse.count != 0 &&
        snapshot.jpg_decode_process.count != 0) {
        const uint64_t decode_avg_us = snapshot.jpg_decode.total_us / snapshot.jpg_decode.count;
        const uint64_t parse_avg_us = snapshot.jpg_decode_parse.total_us / snapshot.jpg_decode_parse.count;
        const uint64_t process_avg_frame_us = snapshot.jpg_decode_process.total_us / snapshot.jpg_decode.count;
        const uint64_t process_avg_block_us = snapshot.jpg_decode_process.total_us / snapshot.jpg_decode_process.count;
        const uint64_t overhead_us =
            decode_avg_us > (parse_avg_us + process_avg_frame_us) ? (decode_avg_us - parse_avg_us - process_avg_frame_us) : 0;
        const double blocks_per_frame =
            static_cast<double>(snapshot.jpg_decode_process.count) / static_cast<double>(snapshot.jpg_decode.count);
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGI(TAG,
                     "display_diag: jpg_decode_breakdown parse_avg_us=%lu process_avg_frame_us=%lu process_avg_block_us=%lu blocks_per_frame=%.2f parse_share=%.1f%% process_share=%.1f%% overhead_us=%lu",
                     static_cast<unsigned long>(ClampU64ToU32(parse_avg_us)),
                     static_cast<unsigned long>(ClampU64ToU32(process_avg_frame_us)),
                     static_cast<unsigned long>(ClampU64ToU32(process_avg_block_us)),
                     blocks_per_frame,
                     SafePercent(parse_avg_us, decode_avg_us),
                     SafePercent(process_avg_frame_us, decode_avg_us),
                     static_cast<unsigned long>(ClampU64ToU32(overhead_us)));
        }
    }
    if (snapshot.jpg_decode.count != 0) {
        const uint64_t patch_frame_us = snapshot.jpg_decode_patch_frame.total_us;
        const uint64_t loop_restore_us = snapshot.jpg_decode_patch_loop_restore.total_us;
        const uint64_t classified_us = std::min(snapshot.jpg_decode.total_us, patch_frame_us + loop_restore_us);
        const uint64_t other_us = snapshot.jpg_decode.total_us > classified_us
            ? (snapshot.jpg_decode.total_us - classified_us)
            : 0;
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGI(TAG,
                     "display_diag: jpg_decode_source patch_frame_calls=%lu patch_frame_us=%lu patch_frame_share=%.1f%% loop_restore_calls=%lu loop_restore_us=%lu loop_restore_share=%.1f%% other_us=%lu other_share=%.1f%%",
                     static_cast<unsigned long>(ClampU64ToU32(snapshot.jpg_decode_patch_frame.count)),
                     static_cast<unsigned long>(ClampU64ToU32(patch_frame_us)),
                     SafePercent(patch_frame_us, snapshot.jpg_decode.total_us),
                     static_cast<unsigned long>(ClampU64ToU32(snapshot.jpg_decode_patch_loop_restore.count)),
                     static_cast<unsigned long>(ClampU64ToU32(loop_restore_us)),
                     SafePercent(loop_restore_us, snapshot.jpg_decode.total_us),
                     static_cast<unsigned long>(ClampU64ToU32(other_us)),
                     SafePercent(other_us, snapshot.jpg_decode.total_us));
        }
    }
    if (snapshot.jpg_process_count_frames != 0) {
        const double avg_process_count =
            static_cast<double>(snapshot.jpg_process_count_total) / static_cast<double>(snapshot.jpg_process_count_frames);
        const bool always_one =
            snapshot.jpg_process_count_non_unity == 0 && snapshot.jpg_process_count_max <= 1;
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGI(TAG,
                     "display_diag: jpg_process_count frames=%lu avg=%.2f max=%lu non_unity=%lu always_one=%s",
                     static_cast<unsigned long>(ClampU64ToU32(snapshot.jpg_process_count_frames)),
                     avg_process_count,
                     static_cast<unsigned long>(ClampU64ToU32(snapshot.jpg_process_count_max)),
                     static_cast<unsigned long>(ClampU64ToU32(snapshot.jpg_process_count_non_unity)),
                     always_one ? "yes" : "no");
        }
    }
    LogMetricHealth("flush_transfer", snapshot.flush_transfer, 2000, 5000, kUnifiedTimerBudgetUs);
    if (snapshot.flush_transfer.count != 0) {
        overall = MaxVerdict(overall, EvaluateTimeBudget(snapshot.flush_transfer.total_us / snapshot.flush_transfer.count, 2000, 5000));
    }
    if (snapshot.full_screen_transfer.count != 0 && snapshot.full_screen_chunk_transfer.count != 0) {
        const uint64_t screen_count = snapshot.full_screen_transfer.count;
        const uint64_t chunk_count = snapshot.full_screen_chunk_transfer.count;
        const uint64_t avg_screen_us = snapshot.full_screen_transfer.total_us / screen_count;
        const uint64_t avg_chunk_dma_us = snapshot.full_screen_chunk_transfer.total_us / chunk_count;
        const uint64_t avg_chunk_pixels = snapshot.full_screen_chunk_transfer.total_pixels / chunk_count;
        const double chunks_per_screen = static_cast<double>(chunk_count) / static_cast<double>(screen_count);
        const uint64_t avg_screen_pixels = snapshot.full_screen_transfer.total_pixels / screen_count;
        const uint64_t dma_screen_us = snapshot.full_screen_chunk_transfer.total_us / screen_count;
        const uint64_t gap_screen_us = snapshot.full_screen_chunk_gap.count != 0
            ? snapshot.full_screen_chunk_gap.total_us / screen_count
            : 0;
        const uint64_t te_wait_screen_us = snapshot.full_screen_chunk_te_wait.count != 0
            ? snapshot.full_screen_chunk_te_wait.total_us / screen_count
            : 0;
        const uint64_t swap_screen_us = snapshot.full_screen_chunk_swap.count != 0
            ? snapshot.full_screen_chunk_swap.total_us / screen_count
            : 0;
        const uint64_t submit_screen_us = snapshot.full_screen_chunk_submit.count != 0
            ? snapshot.full_screen_chunk_submit.total_us / screen_count
            : 0;
        const uint64_t accounted_us = dma_screen_us + gap_screen_us + te_wait_screen_us + swap_screen_us + submit_screen_us;
        const uint64_t other_us = avg_screen_us > accounted_us ? (avg_screen_us - accounted_us) : 0;
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGI(TAG,
                     "display_diag: full_screen_transfer screens=%lu avg_total_us=%lu max_total_us=%lu avg_chunk_dma_us=%lu avg_chunk_pixels=%lu chunks_per_screen=%.2f screen_pixels=%lu",
                     static_cast<unsigned long>(ClampU64ToU32(screen_count)),
                     static_cast<unsigned long>(ClampU64ToU32(avg_screen_us)),
                     static_cast<unsigned long>(ClampU64ToU32(snapshot.full_screen_transfer.max_us)),
                     static_cast<unsigned long>(ClampU64ToU32(avg_chunk_dma_us)),
                     static_cast<unsigned long>(ClampU64ToU32(avg_chunk_pixels)),
                     chunks_per_screen,
                     static_cast<unsigned long>(ClampU64ToU32(avg_screen_pixels)));
            ESP_LOGI(TAG,
                     "display_diag: full_screen_breakdown dma_screen_us=%lu swap_screen_us=%lu te_wait_screen_us=%lu submit_screen_us=%lu gap_screen_us=%lu other_us=%lu dma_share=%.1f%% swap_share=%.1f%% te_wait_share=%.1f%% submit_share=%.1f%% gap_share=%.1f%%",
                     static_cast<unsigned long>(ClampU64ToU32(dma_screen_us)),
                     static_cast<unsigned long>(ClampU64ToU32(swap_screen_us)),
                     static_cast<unsigned long>(ClampU64ToU32(te_wait_screen_us)),
                     static_cast<unsigned long>(ClampU64ToU32(submit_screen_us)),
                     static_cast<unsigned long>(ClampU64ToU32(gap_screen_us)),
                     static_cast<unsigned long>(ClampU64ToU32(other_us)),
                     SafePercent(dma_screen_us, avg_screen_us),
                     SafePercent(swap_screen_us, avg_screen_us),
                     SafePercent(te_wait_screen_us, avg_screen_us),
                     SafePercent(submit_screen_us, avg_screen_us),
                     SafePercent(gap_screen_us, avg_screen_us));
        }
    }

    const bool has_shared_patch_metric = snapshot.shared_patch_frame.count != 0;
    const bool has_dual_patch_metric = snapshot.dual_patch_frame.count != 0;
    if (PerfDiagVerboseEnabled() && (has_shared_patch_metric || has_dual_patch_metric)) {
        const char* active_modes = has_shared_patch_metric && has_dual_patch_metric
            ? "shared+dual"
            : (has_shared_patch_metric ? "shared" : "dual");
        ESP_LOGI(TAG,
                 "display_diag: patch_breakdown skipped modes=%s reason=aggregate_decode_not_patch_scoped use=display_patch_scene_diag",
                 active_modes);
    }

    if (snapshot.patch_frame_count != 0 && snapshot.total_canvas_pixels != 0) {
        const double avg_area_pct = SafePercent(snapshot.effective_refresh_pixels, snapshot.total_canvas_pixels);
        const double avg_patches_per_frame =
            static_cast<double>(snapshot.patch_count) / static_cast<double>(snapshot.patch_frame_count);
        const double merged_refresh_pct = SafePercent(snapshot.merged_refresh_count, snapshot.patch_frame_count);
        const PerfVerdict verdict =
            avg_area_pct > 80.0 ? PerfVerdict::kBad : (avg_area_pct > 60.0 ? PerfVerdict::kWarn : PerfVerdict::kOk);
        overall = MaxVerdict(overall, verdict);
        ESP_LOGI(TAG,
                 "display_diag: patch_area status=%s avg_area=%.1f%% patches_per_frame=%.2f merged_refresh=%.1f%% split_refresh=%lu",
                 PerfVerdictName(verdict),
                 avg_area_pct,
                 avg_patches_per_frame,
                 merged_refresh_pct,
                 static_cast<unsigned long>(ClampU64ToU32(snapshot.split_refresh_count)));
    }

    const char* hotspot = "none";
    if (has_shared_patch_metric || has_dual_patch_metric) {
        hotspot = "patch_scene_diag";
    } else if (snapshot.jpg_decode.count != 0) {
        hotspot = "jpg_decode";
    } else if (snapshot.full_screen_transfer.count != 0) {
        hotspot = "full_screen_transfer";
    } else if (snapshot.flush_transfer.count != 0) {
        hotspot = "flush_transfer";
    }

    ESP_LOGI(TAG, "display_diag: summary=%s hotspot=%s", PerfVerdictName(overall), hotspot);
    return overall;
}

uint8_t GetDisplayAreaBucket(uint32_t effective_refresh_pixels, uint32_t canvas_pixels) {
    if (canvas_pixels == 0) {
        return 3;
    }

    const uint64_t lhs = static_cast<uint64_t>(effective_refresh_pixels) * 100ULL;
    const uint64_t rhs = static_cast<uint64_t>(canvas_pixels);
    if (lhs <= rhs * 15ULL) {
        return 0;
    }
    if (lhs <= rhs * 35ULL) {
        return 1;
    }
    if (lhs <= rhs * 60ULL) {
        return 2;
    }
    return 3;
}

uint8_t GetDisplayPatchCountBucket(uint32_t patch_count) {
    if (patch_count <= 1) {
        return 0;
    }
    if (patch_count <= 4) {
        return 1;
    }
    return 2;
}

const char* DisplayAreaBucketName(uint8_t bucket) {
    switch (bucket) {
    case 0:
        return "<=15%";
    case 1:
        return "15-35%";
    case 2:
        return "35-60%";
    case 3:
        return ">60%";
    default:
        return "unknown";
    }
}

void MaybeSampleFullScreenTransfer() {
    if (g_display_transfer_sampled.load(std::memory_order_acquire)) {
        return;
    }
    if (!g_display_transfer_fn) {
        return;
    }

    int64_t elapsed_us = -1;
    uint32_t width = 0;
    uint32_t height = 0;
    if (!g_display_transfer_fn(elapsed_us, width, height) || elapsed_us <= 0) {
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGW(TAG, "Single-screen full-frame transfer benchmark failed");
        }
        return;
    }

    g_display_transfer_elapsed_us.store(elapsed_us, std::memory_order_release);
    g_display_transfer_width.store(width, std::memory_order_release);
    g_display_transfer_height.store(height, std::memory_order_release);
    g_display_transfer_sampled.store(true, std::memory_order_release);
}

void DisplayPerfReporterTask(void* arg) {
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    const TickType_t report_interval_ticks = pdMS_TO_TICKS(g_display_report_interval_ms);

    while (true) {
        vTaskDelayUntil(&last_wake, report_interval_ticks);
        MaybeSampleFullScreenTransfer();

        if (g_display_transfer_sampled.load(std::memory_order_acquire) &&
            !g_display_transfer_logged.exchange(true, std::memory_order_acq_rel)) {
            const int32_t elapsed_us = ClampI64ToI32(g_display_transfer_elapsed_us.load(std::memory_order_relaxed));
            const uint32_t width = g_display_transfer_width.load(std::memory_order_relaxed);
            const uint32_t height = g_display_transfer_height.load(std::memory_order_relaxed);
            ESP_LOGI(TAG,
                     "Single-screen full-frame transfer elapsed=%ld us, size=%lux%lu, metric=render_ready_to_refr_ready",
                     static_cast<long>(elapsed_us),
                     static_cast<unsigned long>(width),
                     static_cast<unsigned long>(height));
        }

        SystemInfo::PrintDisplayPerfStats("periodic_5s", true);
    }
}

}  // namespace

SystemInfo::DisplayPerfScope::DisplayPerfScope(DisplayPerfMetric metric) : metric_(metric) {}

SystemInfo::DisplayPerfScope::~DisplayPerfScope() {
    const uint64_t elapsed_us = timer_.ElapsedUs();
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(metric_, elapsed_us);
    }
}

size_t SystemInfo::GetFlashSize() {
    uint32_t flash_size;
    if (esp_flash_get_size(NULL, &flash_size) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get flash size");
        return 0;
    }
    return (size_t)flash_size;
}

size_t SystemInfo::GetMinimumFreeHeapSize() {
    return esp_get_minimum_free_heap_size();
}

size_t SystemInfo::GetFreeHeapSize() {
    return esp_get_free_heap_size();
}

std::string SystemInfo::GetMacAddress() {
    uint8_t mac[6];
#if CONFIG_IDF_TARGET_ESP32P4
    esp_wifi_get_mac(WIFI_IF_STA, mac);
#else
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
#endif
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return std::string(mac_str);
}

std::string SystemInfo::GetChipModelName() {
    return std::string(CONFIG_IDF_TARGET);
}

std::string SystemInfo::GetUserAgent() {
    auto app_desc = esp_app_get_description();
    auto user_agent = std::string(BOARD_NAME "/") + app_desc->version;
    return user_agent;
}

esp_err_t SystemInfo::PrintTaskCpuUsage(TickType_t xTicksToWait) {
    #define ARRAY_SIZE_OFFSET 5
    TaskStatus_t *start_array = NULL, *end_array = NULL;
    UBaseType_t start_array_size, end_array_size;
    configRUN_TIME_COUNTER_TYPE start_run_time, end_run_time;
    esp_err_t ret;
    uint32_t total_elapsed_time;

    //Allocate array to store current task states
    start_array_size = uxTaskGetNumberOfTasks() + ARRAY_SIZE_OFFSET;
    start_array = AllocateTaskStatusArray(start_array_size);
    if (start_array == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto exit;
    }
    //Get current task states
    start_array_size = uxTaskGetSystemState(start_array, start_array_size, &start_run_time);
    if (start_array_size == 0) {
        ret = ESP_ERR_INVALID_SIZE;
        goto exit;
    }

    vTaskDelay(xTicksToWait);

    //Allocate array to store tasks states post delay
    end_array_size = uxTaskGetNumberOfTasks() + ARRAY_SIZE_OFFSET;
    end_array = AllocateTaskStatusArray(end_array_size);
    if (end_array == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto exit;
    }
    //Get post delay task states
    end_array_size = uxTaskGetSystemState(end_array, end_array_size, &end_run_time);
    if (end_array_size == 0) {
        ret = ESP_ERR_INVALID_SIZE;
        goto exit;
    }

    //Calculate total_elapsed_time in units of run time stats clock period.
    total_elapsed_time = (end_run_time - start_run_time);
    if (total_elapsed_time == 0) {
        ret = ESP_ERR_INVALID_STATE;
        goto exit;
    }

    printf("| Task | Run Time | Percentage\n");
    //Match each task in start_array to those in the end_array
    for (int i = 0; i < start_array_size; i++) {
        int k = -1;
        for (int j = 0; j < end_array_size; j++) {
            if (start_array[i].xHandle == end_array[j].xHandle) {
                k = j;
                //Mark that task have been matched by overwriting their handles
                start_array[i].xHandle = NULL;
                end_array[j].xHandle = NULL;
                break;
            }
        }
        //Check if matching task found
        if (k >= 0) {
            uint32_t task_elapsed_time = end_array[k].ulRunTimeCounter - start_array[i].ulRunTimeCounter;
            uint32_t percentage_time = (task_elapsed_time * 100UL) / (total_elapsed_time * CONFIG_FREERTOS_NUMBER_OF_CORES);
            printf("| %-16s | %8lu | %4lu%%\n", start_array[i].pcTaskName, task_elapsed_time, percentage_time);
            if (ShouldLogTaskStackDiag(start_array[i].pcTaskName)) {
                ESP_LOGI(TAG,
                         "task_stack_diag: task=%s stack_hwm_bytes=%lu",
                         start_array[i].pcTaskName,
                         static_cast<unsigned long>(end_array[k].usStackHighWaterMark));
            }
        }
    }

    //Print unmatched tasks
    for (int i = 0; i < start_array_size; i++) {
        if (start_array[i].xHandle != NULL) {
            printf("| %s | Deleted\n", start_array[i].pcTaskName);
        }
    }
    for (int i = 0; i < end_array_size; i++) {
        if (end_array[i].xHandle != NULL) {
            printf("| %s | Created\n", end_array[i].pcTaskName);
        }
    }
    ret = ESP_OK;

exit:    //Common return path
    heap_caps_free(start_array);
    heap_caps_free(end_array);
    return ret;
}

void SystemInfo::PrintTaskList() {
    char buffer[1000];
    vTaskList(buffer);
    ESP_LOGI(TAG, "Task list: \n%s", buffer);
}

void SystemInfo::PrintHeapStats() {
    const unsigned long free_sram = static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    const unsigned long min_free_sram = static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    const unsigned long largest_internal_sram =
        static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    const unsigned long free_dma_sram =
        static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    const unsigned long min_free_dma_sram =
        static_cast<unsigned long>(heap_caps_get_minimum_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    const unsigned long largest_free_dma_sram =
        static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    const unsigned long free_psram =
        static_cast<unsigned long>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    const unsigned long largest_free_psram =
        static_cast<unsigned long>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

    ESP_LOGI(TAG,
             "heap_caps_diag free_sram=%lu min_sram=%lu internal_largest=%lu dma_free=%lu dma_min=%lu dma_largest=%lu psram_free=%lu psram_largest=%lu",
             free_sram,
             min_free_sram,
             largest_internal_sram,
             free_dma_sram,
             min_free_dma_sram,
             largest_free_dma_sram,
             free_psram,
             largest_free_psram);
}

void SystemInfo::AddDisplayPerfSample(DisplayPerfMetric metric,
                                      uint64_t elapsed_us,
                                      uint64_t sample_count,
                                      uint64_t pixels,
                                      uint64_t max_elapsed_us) {
    if (!PerfDiagEnabled()) {
        return;
    }
    auto& stats = GetDisplayMetricStats(metric);
    stats.count.fetch_add(sample_count, std::memory_order_relaxed);
    stats.total_us.fetch_add(elapsed_us, std::memory_order_relaxed);
    if (pixels != 0) {
        stats.total_pixels.fetch_add(pixels, std::memory_order_relaxed);
    }
    UpdateDisplayMetricMax(stats.max_us, max_elapsed_us != 0 ? max_elapsed_us : elapsed_us);
}

void SystemInfo::RecordJpgDecodeProcessCount(uint32_t process_count) {
    if (!PerfDiagEnabled()) {
        return;
    }
    g_jpg_decode_process_count_stats.frame_count.fetch_add(1, std::memory_order_relaxed);
    g_jpg_decode_process_count_stats.total_process_count.fetch_add(process_count, std::memory_order_relaxed);
    if (process_count != 1) {
        g_jpg_decode_process_count_stats.non_unity_frame_count.fetch_add(1, std::memory_order_relaxed);
    }
    UpdateDisplayMetricMax(g_jpg_decode_process_count_stats.max_process_count, process_count);
}

void SystemInfo::ResetDisplayPerfStats() {
    if (!PerfDiagEnabled()) {
        return;
    }
    for (auto& stats : g_display_stats) {
        stats.count.store(0, std::memory_order_relaxed);
        stats.total_us.store(0, std::memory_order_relaxed);
        stats.max_us.store(0, std::memory_order_relaxed);
        stats.total_pixels.store(0, std::memory_order_relaxed);
    }
    g_display_patch_area_stats.frame_count.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.patch_count.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.sum_patch_pixels.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.merged_rect_pixels.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.effective_refresh_pixels.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.total_canvas_pixels.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.merged_refresh_count.store(0, std::memory_order_relaxed);
    g_display_patch_area_stats.split_refresh_count.store(0, std::memory_order_relaxed);
    for (auto& item : g_display_patch_area_stats.area_bucket_frames) {
        item.store(0, std::memory_order_relaxed);
    }
    for (auto& item : g_display_patch_area_stats.patch_count_bucket_frames) {
        item.store(0, std::memory_order_relaxed);
    }
    for (auto& row : g_display_patch_area_stats.area_patch_mix_frames) {
        for (auto& item : row) {
            item.store(0, std::memory_order_relaxed);
        }
    }
    g_jpg_decode_process_count_stats.frame_count.store(0, std::memory_order_relaxed);
    g_jpg_decode_process_count_stats.total_process_count.store(0, std::memory_order_relaxed);
    g_jpg_decode_process_count_stats.max_process_count.store(0, std::memory_order_relaxed);
    g_jpg_decode_process_count_stats.non_unity_frame_count.store(0, std::memory_order_relaxed);
}

void SystemInfo::PrintDisplayPerfStats(const char* reason, bool reset_after_print) {
    if (!PerfDiagEnabled()) {
        return;
    }

    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG, "Display performance stats begin%s%s",
                 reason != nullptr ? ", reason=" : "",
                 reason != nullptr ? reason : "");
    }

    const uint32_t report_window_ms = g_display_report_interval_ms;
    bool has_samples = false;
    DisplayPerfSnapshot snapshot = {};
    for (size_t index = 0; index < static_cast<size_t>(DisplayPerfMetric::kCount); ++index) {
        const auto metric = static_cast<DisplayPerfMetric>(index);
        auto& stats = g_display_stats[index];
        const uint64_t count = reset_after_print ? stats.count.exchange(0, std::memory_order_relaxed)
                                                 : stats.count.load(std::memory_order_relaxed);
        const uint64_t total_us = reset_after_print ? stats.total_us.exchange(0, std::memory_order_relaxed)
                                                    : stats.total_us.load(std::memory_order_relaxed);
        const uint64_t max_us = reset_after_print ? stats.max_us.exchange(0, std::memory_order_relaxed)
                                                  : stats.max_us.load(std::memory_order_relaxed);
        const uint64_t total_pixels = reset_after_print ? stats.total_pixels.exchange(0, std::memory_order_relaxed)
                                                        : stats.total_pixels.load(std::memory_order_relaxed);
        if (count == 0) {
            continue;
        }

        has_samples = true;
        const uint64_t avg_us = total_us / count;
        MetricSample* sample = GetMetricSample(snapshot, metric);
        if (sample != nullptr) {
            sample->count = count;
            sample->total_us = total_us;
            sample->max_us = max_us;
            sample->total_pixels = total_pixels;
        }
        if (PerfDiagVerboseEnabled()) {
            if (total_pixels != 0) {
                const uint32_t count_u32 = ClampU64ToU32(count);
                const uint32_t total_us_u32 = ClampU64ToU32(total_us);
                const uint32_t avg_us_u32 = ClampU64ToU32(avg_us);
                const uint32_t max_us_u32 = ClampU64ToU32(max_us);
                const uint32_t total_pixels_u32 = ClampU64ToU32(total_pixels);
                ESP_LOGI(TAG,
                         "metric=%s count=%lu total_us=%lu avg_us=%lu max_us=%lu total_pixels=%lu",
                         DisplayMetricName(metric),
                         static_cast<unsigned long>(count_u32),
                         static_cast<unsigned long>(total_us_u32),
                         static_cast<unsigned long>(avg_us_u32),
                         static_cast<unsigned long>(max_us_u32),
                         static_cast<unsigned long>(total_pixels_u32));
            } else {
                const uint32_t count_u32 = ClampU64ToU32(count);
                const uint32_t total_us_u32 = ClampU64ToU32(total_us);
                const uint32_t avg_us_u32 = ClampU64ToU32(avg_us);
                const uint32_t max_us_u32 = ClampU64ToU32(max_us);
                ESP_LOGI(TAG,
                         "metric=%s count=%lu total_us=%lu avg_us=%lu max_us=%lu",
                         DisplayMetricName(metric),
                         static_cast<unsigned long>(count_u32),
                         static_cast<unsigned long>(total_us_u32),
                         static_cast<unsigned long>(avg_us_u32),
                         static_cast<unsigned long>(max_us_u32));
            }
        }

        if (metric == DisplayPerfMetric::kSharedPatchFrame || metric == DisplayPerfMetric::kDualPatchFrame) {
            LogMetricFps(metric, *sample, report_window_ms);
        }
    }

    const uint64_t frame_count = reset_after_print
        ? g_display_patch_area_stats.frame_count.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.frame_count.load(std::memory_order_relaxed);
    const uint64_t patch_count = reset_after_print
        ? g_display_patch_area_stats.patch_count.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.patch_count.load(std::memory_order_relaxed);
    const uint64_t sum_patch_pixels = reset_after_print
        ? g_display_patch_area_stats.sum_patch_pixels.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.sum_patch_pixels.load(std::memory_order_relaxed);
    const uint64_t merged_rect_pixels = reset_after_print
        ? g_display_patch_area_stats.merged_rect_pixels.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.merged_rect_pixels.load(std::memory_order_relaxed);
    const uint64_t effective_refresh_pixels = reset_after_print
        ? g_display_patch_area_stats.effective_refresh_pixels.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.effective_refresh_pixels.load(std::memory_order_relaxed);
    const uint64_t merged_refresh_count = reset_after_print
        ? g_display_patch_area_stats.merged_refresh_count.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.merged_refresh_count.load(std::memory_order_relaxed);
    const uint64_t split_refresh_count = reset_after_print
        ? g_display_patch_area_stats.split_refresh_count.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.split_refresh_count.load(std::memory_order_relaxed);
    const uint64_t total_canvas_pixels = reset_after_print
        ? g_display_patch_area_stats.total_canvas_pixels.exchange(0, std::memory_order_relaxed)
        : g_display_patch_area_stats.total_canvas_pixels.load(std::memory_order_relaxed);

    snapshot.patch_frame_count = frame_count;
    snapshot.patch_count = patch_count;
    snapshot.sum_patch_pixels = sum_patch_pixels;
    snapshot.merged_rect_pixels = merged_rect_pixels;
    snapshot.effective_refresh_pixels = effective_refresh_pixels;
    snapshot.total_canvas_pixels = total_canvas_pixels;
    snapshot.merged_refresh_count = merged_refresh_count;
    snapshot.split_refresh_count = split_refresh_count;
    snapshot.jpg_process_count_frames = reset_after_print
        ? g_jpg_decode_process_count_stats.frame_count.exchange(0, std::memory_order_relaxed)
        : g_jpg_decode_process_count_stats.frame_count.load(std::memory_order_relaxed);
    snapshot.jpg_process_count_total = reset_after_print
        ? g_jpg_decode_process_count_stats.total_process_count.exchange(0, std::memory_order_relaxed)
        : g_jpg_decode_process_count_stats.total_process_count.load(std::memory_order_relaxed);
    snapshot.jpg_process_count_max = reset_after_print
        ? g_jpg_decode_process_count_stats.max_process_count.exchange(0, std::memory_order_relaxed)
        : g_jpg_decode_process_count_stats.max_process_count.load(std::memory_order_relaxed);
    snapshot.jpg_process_count_non_unity = reset_after_print
        ? g_jpg_decode_process_count_stats.non_unity_frame_count.exchange(0, std::memory_order_relaxed)
        : g_jpg_decode_process_count_stats.non_unity_frame_count.load(std::memory_order_relaxed);

    if (!has_samples && frame_count == 0) {
        return;
    }

    if (frame_count != 0 && PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG,
                 "patch_area frames=%lu patch_count=%lu sum_patch_pixels=%lu merged_rect_pixels=%lu effective_refresh_pixels=%lu merged_refresh=%lu split_refresh=%lu",
                 static_cast<unsigned long>(ClampU64ToU32(frame_count)),
                 static_cast<unsigned long>(ClampU64ToU32(patch_count)),
                 static_cast<unsigned long>(ClampU64ToU32(sum_patch_pixels)),
                 static_cast<unsigned long>(ClampU64ToU32(merged_rect_pixels)),
                 static_cast<unsigned long>(ClampU64ToU32(effective_refresh_pixels)),
                 static_cast<unsigned long>(ClampU64ToU32(merged_refresh_count)),
                 static_cast<unsigned long>(ClampU64ToU32(split_refresh_count)));

        uint32_t area_bucket_frames[4] = {};
        uint32_t patch_bucket_frames[3] = {};
        uint32_t area_patch_mix_frames[4][3] = {};
        for (size_t i = 0; i < 4; ++i) {
            area_bucket_frames[i] = static_cast<unsigned long>(ClampU64ToU32(reset_after_print
                ? g_display_patch_area_stats.area_bucket_frames[i].exchange(0, std::memory_order_relaxed)
                : g_display_patch_area_stats.area_bucket_frames[i].load(std::memory_order_relaxed)));
        }
        for (size_t i = 0; i < 3; ++i) {
            patch_bucket_frames[i] = static_cast<unsigned long>(ClampU64ToU32(reset_after_print
                ? g_display_patch_area_stats.patch_count_bucket_frames[i].exchange(0, std::memory_order_relaxed)
                : g_display_patch_area_stats.patch_count_bucket_frames[i].load(std::memory_order_relaxed)));
            snapshot.patch_bucket_frames[i] = patch_bucket_frames[i];
        }
        for (size_t area = 0; area < 4; ++area) {
            for (size_t patch = 0; patch < 3; ++patch) {
                area_patch_mix_frames[area][patch] = static_cast<unsigned long>(ClampU64ToU32(reset_after_print
                    ? g_display_patch_area_stats.area_patch_mix_frames[area][patch].exchange(0, std::memory_order_relaxed)
                    : g_display_patch_area_stats.area_patch_mix_frames[area][patch].load(std::memory_order_relaxed)));
            }
        }

        ESP_LOGI(TAG,
                 "patch_area_bucket <=15%%=%lu 15-35%%=%lu 35-60%%=%lu >60%%=%lu",
                 static_cast<unsigned long>(area_bucket_frames[0]),
                 static_cast<unsigned long>(area_bucket_frames[1]),
                 static_cast<unsigned long>(area_bucket_frames[2]),
                 static_cast<unsigned long>(area_bucket_frames[3]));
        ESP_LOGI(TAG,
                 "patch_scene_bucket small=%lu medium=%lu large=%lu",
                 static_cast<unsigned long>(area_bucket_frames[0]),
                 static_cast<unsigned long>(area_bucket_frames[1] + area_bucket_frames[2]),
                 static_cast<unsigned long>(area_bucket_frames[3]));
        for (size_t i = 0; i < 4; ++i) {
            snapshot.area_bucket_frames[i] = area_bucket_frames[i];
        }
        ESP_LOGI(TAG,
                 "patch_count_bucket 1=%lu 2-4=%lu 5+=%lu",
                 static_cast<unsigned long>(patch_bucket_frames[0]),
                 static_cast<unsigned long>(patch_bucket_frames[1]),
                 static_cast<unsigned long>(patch_bucket_frames[2]));
        for (size_t area = 0; area < 4; ++area) {
            ESP_LOGI(TAG,
                     "patch_mix area=%s patch_1=%lu patch_2_4=%lu patch_5p=%lu",
                     DisplayAreaBucketName(static_cast<uint8_t>(area)),
                     static_cast<unsigned long>(area_patch_mix_frames[area][0]),
                     static_cast<unsigned long>(area_patch_mix_frames[area][1]),
                     static_cast<unsigned long>(area_patch_mix_frames[area][2]));
        }
    }

    (void)LogDisplayDiagnostics(snapshot);
    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG, "Display performance stats end");
    }
}

void SystemInfo::AddDisplayPatchAreaSample(uint32_t patch_count,
                                           uint32_t sum_patch_pixels,
                                           uint32_t merged_rect_pixels,
                                           bool merged_refresh_used,
                                           uint32_t canvas_pixels) {
    if (!PerfDiagEnabled()) {
        return;
    }
    const uint32_t effective_refresh_pixels = merged_refresh_used ? merged_rect_pixels : sum_patch_pixels;
    const uint8_t area_bucket = GetDisplayAreaBucket(effective_refresh_pixels, canvas_pixels);
    const uint8_t patch_bucket = GetDisplayPatchCountBucket(patch_count);

    g_display_patch_area_stats.frame_count.fetch_add(1, std::memory_order_relaxed);
    g_display_patch_area_stats.patch_count.fetch_add(patch_count, std::memory_order_relaxed);
    g_display_patch_area_stats.sum_patch_pixels.fetch_add(sum_patch_pixels, std::memory_order_relaxed);
    g_display_patch_area_stats.merged_rect_pixels.fetch_add(merged_rect_pixels, std::memory_order_relaxed);
    g_display_patch_area_stats.effective_refresh_pixels.fetch_add(effective_refresh_pixels, std::memory_order_relaxed);
    g_display_patch_area_stats.total_canvas_pixels.fetch_add(canvas_pixels, std::memory_order_relaxed);
    g_display_patch_area_stats.area_bucket_frames[area_bucket].fetch_add(1, std::memory_order_relaxed);
    g_display_patch_area_stats.patch_count_bucket_frames[patch_bucket].fetch_add(1, std::memory_order_relaxed);
    g_display_patch_area_stats.area_patch_mix_frames[area_bucket][patch_bucket].fetch_add(1, std::memory_order_relaxed);
    if (merged_refresh_used) {
        g_display_patch_area_stats.merged_refresh_count.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_display_patch_area_stats.split_refresh_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void SystemInfo::StartDisplayPerfReporter(DisplayFullScreenTransferFn transfer_fn,
                                          uint32_t report_interval_ms) {
    if (!PerfDiagEnabled() || !DisplayPerfReporterEnabled()) {
        return;
    }

    bool expected = false;
    if (!g_display_reporter_started.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    g_display_transfer_fn = std::move(transfer_fn);
    g_display_report_interval_ms = report_interval_ms;
    g_display_transfer_sampled.store(false, std::memory_order_release);
    g_display_transfer_logged.store(false, std::memory_order_release);
    g_display_transfer_elapsed_us.store(-1, std::memory_order_release);
    g_display_transfer_width.store(0, std::memory_order_release);
    g_display_transfer_height.store(0, std::memory_order_release);
    ResetDisplayPerfStats();

    BaseType_t created = pdFAIL;
#if CONFIG_SPIRAM
    created = xTaskCreateWithCaps(DisplayPerfReporterTask,
                                  "display_perf_mon",
                                  10240,
                                  nullptr,
                                  2,
                                  &g_display_reporter_task,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        ESP_LOGW(TAG, "display_perf_mon PSRAM stack allocation failed, fallback to internal stack");
    }
#endif
    if (created != pdPASS) {
        created = xTaskCreate(DisplayPerfReporterTask, "display_perf_mon", 10240, nullptr, 2, &g_display_reporter_task);
    }
    if (created != pdPASS) {
        g_display_reporter_task = nullptr;
        g_display_reporter_started.store(false, std::memory_order_release);
        ESP_LOGE(TAG, "Failed to create display performance reporter task");
    }
}
