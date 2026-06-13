#include "display_manager.h"
#include "esp_log.h"
#include "esp_err.h"
#include <esp_lvgl_port.h>
#include <esp_psram.h>
#include <esp_heap_caps.h>
#include "lvgl_theme.h"
#include "perf_diag.h"
#include "system_info.h"
#include "esp_timer.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <atomic>
#include <cstring>
#include <algorithm>

static const char* TAG = "SpiLcdDisplayExt";

namespace {
// Keep enough lines for throughput, but trim the LVGL partial buffer peak to
// leave more internal/DMA headroom during dialogue refresh bursts.
constexpr uint32_t kSpiPartialBufferFactor = 24;
constexpr uint64_t kDisplayTransitionWarnUs = 12000;
constexpr int64_t kDiagAggregateWindowUs = 3000000;

const char* CurrentTaskName();
int CurrentCoreId();
const char* CurrentActiveDisplayKindName();

struct DisplayDiagRuntime {
    std::atomic<uint32_t> next_transition_id{1};
    std::atomic<uint32_t> transition_depth{0};
    std::atomic<uint32_t> active_transition_id{0};
    std::atomic<int64_t> active_transition_start_us{0};
    std::atomic<uint32_t> next_timer_seq{1};
    std::atomic<uint32_t> timer_depth{0};
    std::atomic<uint32_t> active_timer_seq{0};
    std::atomic<int64_t> active_timer_start_us{0};
};

DisplayDiagRuntime g_display_diag_runtime = {};

class ScopedUnifiedTimerPause {
public:
    explicit ScopedUnifiedTimerPause(lv_timer_t* timer) : timer_(timer) {
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGI(TAG,
                     "display_diag: timer_pause task=%s core=%d active_kind=%s timer_depth=%lu transition_depth=%lu",
                     CurrentTaskName(),
                     CurrentCoreId(),
                     CurrentActiveDisplayKindName(),
                     static_cast<unsigned long>(g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed)),
                     static_cast<unsigned long>(g_display_diag_runtime.transition_depth.load(std::memory_order_relaxed)));
        }
        if (timer_ != nullptr) {
            lv_timer_pause(timer_);
        }
    }

    ~ScopedUnifiedTimerPause() {
        if (timer_ != nullptr) {
            lv_timer_resume(timer_);
        }
        if (PerfDiagVerboseEnabled()) {
            ESP_LOGI(TAG,
                     "display_diag: timer_resume task=%s core=%d active_kind=%s timer_depth=%lu transition_depth=%lu",
                     CurrentTaskName(),
                     CurrentCoreId(),
                     CurrentActiveDisplayKindName(),
                     static_cast<unsigned long>(g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed)),
                     static_cast<unsigned long>(g_display_diag_runtime.transition_depth.load(std::memory_order_relaxed)));
        }
    }

private:
    lv_timer_t* timer_ = nullptr;
};

uint32_t GetPixelCount(uint16_t width, uint16_t height) {
    return static_cast<uint32_t>(width) * static_cast<uint32_t>(height);
}

uint32_t GetRectPixelCount(const JpgPatchRect& rect) {
    return static_cast<uint32_t>(rect.width) * static_cast<uint32_t>(rect.height);
}

bool ConsumeFrameInterval(int64_t& last_frame_time_us, int64_t frame_interval_us, int64_t now_us) {
    if (frame_interval_us <= 0) {
        return false;
    }
    if (last_frame_time_us <= 0 || now_us <= last_frame_time_us) {
        last_frame_time_us = now_us;
        return false;
    }

    const int64_t elapsed_us = now_us - last_frame_time_us;
    if (elapsed_us < frame_interval_us) {
        return false;
    }

    if (elapsed_us >= frame_interval_us * 2) {
        last_frame_time_us = now_us - frame_interval_us;
    } else {
        last_frame_time_us += frame_interval_us;
    }
    return true;
}

uint32_t PatchModeDisplayDivisor(const char* mode) {
    return (mode != nullptr && std::strcmp(mode, "dual") == 0) ? 2U : 1U;
}

enum class ActiveDisplayKind : uint8_t {
    kNone = 0,
    kDirectEmotion,
    kSharedAviSame,
    kSharedAviDual,
    kSharedJpgSame,
    kSharedJpgDual,
    kSharedPatchSame,
    kSharedPatchDual,
};

struct ActiveDisplayContent {
    ActiveDisplayKind kind = ActiveDisplayKind::kNone;
    uint64_t primary_signature = 0;
    uint64_t secondary_signature = 0;
    std::string key;
};

ActiveDisplayContent g_active_display_content = {};

const char* CurrentTaskName() {
    TaskHandle_t task = xTaskGetCurrentTaskHandle();
    const char* task_name = task != nullptr ? pcTaskGetName(task) : nullptr;
    return task_name != nullptr ? task_name : "unknown";
}

int CurrentCoreId() {
#if CONFIG_FREERTOS_NUMBER_OF_CORES > 1
    return xPortGetCoreID();
#else
    return 0;
#endif
}

const char* ActiveDisplayKindName(ActiveDisplayKind kind) {
    switch (kind) {
    case ActiveDisplayKind::kNone:
        return "none";
    case ActiveDisplayKind::kDirectEmotion:
        return "direct_emotion";
    case ActiveDisplayKind::kSharedAviSame:
        return "shared_avi_same";
    case ActiveDisplayKind::kSharedAviDual:
        return "shared_avi_dual";
    case ActiveDisplayKind::kSharedJpgSame:
        return "shared_jpg_same";
    case ActiveDisplayKind::kSharedJpgDual:
        return "shared_jpg_dual";
    case ActiveDisplayKind::kSharedPatchSame:
        return "shared_patch_same";
    case ActiveDisplayKind::kSharedPatchDual:
        return "shared_patch_dual";
    }
    return "unknown";
}

const char* CurrentActiveDisplayKindName() {
    return ActiveDisplayKindName(g_active_display_content.kind);
}

dualeye::display::SleepFlushGateState SnapshotSleepFlushGateState(bool flush_blocked, uint32_t in_flight_flushes) {
    dualeye::display::SleepFlushGateState state = {};
    state.flush_blocked = flush_blocked;
    state.in_flight_flushes = in_flight_flushes;
    return state;
}

uint32_t DecrementInFlightFlushes(std::atomic<uint32_t>& counter) {
    uint32_t current = counter.load(std::memory_order_acquire);
    while (current > 0) {
        if (counter.compare_exchange_weak(current,
                                          current - 1,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire)) {
            return current - 1;
        }
    }
    return 0;
}

uint32_t CountAnimationPatches(const JpgPatchAnimationDescriptor& animation) {
    uint32_t total_patches = 0;
    for (const auto& frame : animation.frames) {
        total_patches += static_cast<uint32_t>(frame.patches.size());
    }
    return total_patches;
}

struct TimerTickWindowStats {
    int64_t window_start_us = 0;
    uint64_t count = 0;
    uint64_t total_elapsed_us = 0;
    uint64_t max_elapsed_us = 0;
    uint64_t last_elapsed_us = 0;
    uint32_t reentry_count = 0;
    uint32_t overlap_count = 0;
    const char* last_branch = "idle";
    const char* last_kind = "unknown";
    uint32_t last_primary = 0;
    uint32_t last_secondary = 0;
};

struct JpgFrameWindowStats {
    int64_t window_start_us = 0;
    uint64_t count = 0;
    uint64_t total_elapsed_us = 0;
    uint64_t max_elapsed_us = 0;
    uint64_t last_elapsed_us = 0;
    uint64_t total_pixels = 0;
    const char* last_mode = "unknown";
    uint32_t last_display = 0;
};

struct PatchFrameWindowStats {
    int64_t window_start_us = 0;
    uint64_t count = 0;
    uint64_t total_frame_us = 0;
    uint64_t total_decode_us = 0;
    uint64_t total_copy_us = 0;
    uint64_t total_invalidate_us = 0;
    uint64_t max_frame_us = 0;
    uint64_t max_decode_us = 0;
    uint64_t max_copy_us = 0;
    uint64_t max_invalidate_us = 0;
    uint64_t total_patches = 0;
    uint64_t total_patch_pixels = 0;
    uint64_t total_canvas_pixels = 0;
    const char* last_mode = "unknown";
    uint32_t last_display = 0;
};

struct FlushChunkWindowStats {
    int64_t window_start_us = 0;
    uint64_t count = 0;
    uint64_t full_width_count = 0;
    uint64_t total_pixels = 0;
    uint64_t total_gap_us = 0;
    uint64_t total_te_wait_us = 0;
    uint64_t total_swap_us = 0;
    uint64_t total_submit_us = 0;
    uint64_t max_gap_us = 0;
    uint64_t max_te_wait_us = 0;
    uint64_t max_swap_us = 0;
    uint64_t max_submit_us = 0;
    uint32_t last_seq = 0;
    int32_t last_x1 = 0;
    int32_t last_y1 = 0;
    int32_t last_x2 = 0;
    int32_t last_y2 = 0;
    bool last_pending_complete = false;
    const char* last_kind = "unknown";
};

TimerTickWindowStats g_timer_tick_window = {};
JpgFrameWindowStats g_shared_jpg_frame_window = {};
JpgFrameWindowStats g_dual_jpg_frame_window = {};
PatchFrameWindowStats g_shared_patch_frame_window = {};
PatchFrameWindowStats g_dual_patch_frame_window = {};
FlushChunkWindowStats g_flush_chunk_window = {};

void UpdateWindowMax(uint64_t& current_max, uint64_t value) {
    if (value > current_max) {
        current_max = value;
    }
}

void RecordTimerTickWindow(uint64_t elapsed_us,
                           const char* branch,
                           const char* kind,
                           bool reentry,
                           bool overlap_transition,
                           uint32_t primary_frame,
                           uint32_t secondary_frame) {
    const int64_t now_us = PerfNowUs();
    auto& stats = g_timer_tick_window;
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.count++;
    stats.total_elapsed_us += elapsed_us;
    stats.last_elapsed_us = elapsed_us;
    stats.last_branch = branch != nullptr ? branch : "unknown";
    stats.last_kind = kind != nullptr ? kind : "unknown";
    stats.last_primary = primary_frame;
    stats.last_secondary = secondary_frame;
    if (reentry) {
        stats.reentry_count++;
    }
    if (overlap_transition) {
        stats.overlap_count++;
    }
    UpdateWindowMax(stats.max_elapsed_us, elapsed_us);

    if ((now_us - stats.window_start_us) < kDiagAggregateWindowUs) {
        return;
    }

    ESP_LOGI(TAG,
             "display_diag: timer_tick_window window_ms=%lu count=%lu avg_elapsed_us=%lu max_elapsed_us=%lu last_elapsed_us=%lu reentry=%lu overlap_transition=%lu last_branch=%s last_kind=%s last_primary=%lu last_secondary=%lu",
             static_cast<unsigned long>((now_us - stats.window_start_us) / 1000),
             static_cast<unsigned long>(stats.count),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_elapsed_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_elapsed_us),
             static_cast<unsigned long>(stats.last_elapsed_us),
             static_cast<unsigned long>(stats.reentry_count),
             static_cast<unsigned long>(stats.overlap_count),
             stats.last_branch,
             stats.last_kind,
             static_cast<unsigned long>(stats.last_primary),
             static_cast<unsigned long>(stats.last_secondary));
    stats = {};
    stats.window_start_us = now_us;
}

void RecordJpgFrameWindow(JpgFrameWindowStats& stats,
                          const char* mode,
                          uint32_t display_index,
                          uint64_t pixels,
                          uint64_t elapsed_us) {
    const int64_t now_us = PerfNowUs();
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.count++;
    stats.total_elapsed_us += elapsed_us;
    stats.last_elapsed_us = elapsed_us;
    stats.total_pixels += pixels;
    stats.last_mode = mode != nullptr ? mode : "unknown";
    stats.last_display = display_index;
    UpdateWindowMax(stats.max_elapsed_us, elapsed_us);

    if ((now_us - stats.window_start_us) < kDiagAggregateWindowUs) {
        return;
    }

    ESP_LOGI(TAG,
             "display_diag: jpg_frame_window mode=%s window_ms=%lu count=%lu avg_elapsed_us=%lu max_elapsed_us=%lu last_elapsed_us=%lu avg_pixels=%lu last_display=%lu",
             stats.last_mode,
             static_cast<unsigned long>((now_us - stats.window_start_us) / 1000),
             static_cast<unsigned long>(stats.count),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_elapsed_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_elapsed_us),
             static_cast<unsigned long>(stats.last_elapsed_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_pixels / stats.count) : 0),
             static_cast<unsigned long>(stats.last_display));
    const char* last_mode = stats.last_mode;
    stats = {};
    stats.window_start_us = now_us;
    stats.last_mode = last_mode;
}

void RecordPatchFrameWindow(PatchFrameWindowStats& stats,
                            const char* mode,
                            uint32_t display_index,
                            uint32_t patches,
                            uint32_t patch_pixels,
                            uint32_t canvas_pixels,
                            uint64_t frame_us,
                            uint64_t decode_us,
                            uint64_t copy_us,
                            uint64_t invalidate_us) {
    const int64_t now_us = PerfNowUs();
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.count++;
    stats.total_frame_us += frame_us;
    stats.total_decode_us += decode_us;
    stats.total_copy_us += copy_us;
    stats.total_invalidate_us += invalidate_us;
    stats.total_patches += patches;
    stats.total_patch_pixels += patch_pixels;
    stats.total_canvas_pixels += canvas_pixels;
    stats.last_mode = mode != nullptr ? mode : "unknown";
    stats.last_display = display_index;
    UpdateWindowMax(stats.max_frame_us, frame_us);
    UpdateWindowMax(stats.max_decode_us, decode_us);
    UpdateWindowMax(stats.max_copy_us, copy_us);
    UpdateWindowMax(stats.max_invalidate_us, invalidate_us);

    if ((now_us - stats.window_start_us) < kDiagAggregateWindowUs) {
        return;
    }

    const double refresh_pct = stats.total_canvas_pixels == 0
        ? 0.0
        : (static_cast<double>(stats.total_patch_pixels) * 100.0 / static_cast<double>(stats.total_canvas_pixels));
    ESP_LOGI(TAG,
             "display_diag: patch_frame_window mode=%s window_ms=%lu count=%lu avg_frame_us=%lu max_frame_us=%lu avg_decode_us=%lu max_decode_us=%lu avg_copy_us=%lu max_copy_us=%lu avg_invalidate_us=%lu max_invalidate_us=%lu avg_patches=%.2f avg_patch_pixels=%lu avg_refresh_pct=%.1f%% last_display=%lu",
             stats.last_mode,
             static_cast<unsigned long>((now_us - stats.window_start_us) / 1000),
             static_cast<unsigned long>(stats.count),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_frame_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_frame_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_decode_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_decode_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_copy_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_copy_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_invalidate_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_invalidate_us),
             stats.count != 0 ? (static_cast<double>(stats.total_patches) / static_cast<double>(stats.count)) : 0.0,
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_patch_pixels / stats.count) : 0),
             refresh_pct,
             static_cast<unsigned long>(stats.last_display));
    const char* last_mode = stats.last_mode;
    stats = {};
    stats.window_start_us = now_us;
    stats.last_mode = last_mode;
}

void RecordFlushChunkWindow(uint32_t seq,
                            const lv_area_t* area,
                            uint32_t pixels,
                            bool is_full_width,
                            uint64_t gap_us,
                            uint64_t te_wait_us,
                            uint64_t swap_us,
                            uint64_t submit_us,
                            bool pending_complete,
                            const char* kind) {
    if (area == nullptr) {
        return;
    }
    const int64_t now_us = PerfNowUs();
    auto& stats = g_flush_chunk_window;
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.count++;
    stats.total_pixels += pixels;
    stats.total_gap_us += gap_us;
    stats.total_te_wait_us += te_wait_us;
    stats.total_swap_us += swap_us;
    stats.total_submit_us += submit_us;
    stats.full_width_count += is_full_width ? 1ULL : 0ULL;
    stats.last_seq = seq;
    stats.last_x1 = area->x1;
    stats.last_y1 = area->y1;
    stats.last_x2 = area->x2;
    stats.last_y2 = area->y2;
    stats.last_pending_complete = pending_complete;
    stats.last_kind = kind != nullptr ? kind : "unknown";
    UpdateWindowMax(stats.max_gap_us, gap_us);
    UpdateWindowMax(stats.max_te_wait_us, te_wait_us);
    UpdateWindowMax(stats.max_swap_us, swap_us);
    UpdateWindowMax(stats.max_submit_us, submit_us);

    if ((now_us - stats.window_start_us) < kDiagAggregateWindowUs) {
        return;
    }

    ESP_LOGI(TAG,
             "display_diag: flush_chunk_window window_ms=%lu count=%lu full_width=%lu partial=%lu avg_pixels=%lu avg_gap_us=%lu max_gap_us=%lu avg_te_wait_us=%lu max_te_wait_us=%lu avg_swap_us=%lu max_swap_us=%lu avg_submit_us=%lu max_submit_us=%lu last_seq=%lu last_area=%d,%d,%d,%d last_pending_complete=%s last_kind=%s",
             static_cast<unsigned long>((now_us - stats.window_start_us) / 1000),
             static_cast<unsigned long>(stats.count),
             static_cast<unsigned long>(stats.full_width_count),
             static_cast<unsigned long>(stats.count - stats.full_width_count),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_pixels / stats.count) : 0),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_gap_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_gap_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_te_wait_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_te_wait_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_swap_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_swap_us),
             static_cast<unsigned long>(stats.count != 0 ? (stats.total_submit_us / stats.count) : 0),
             static_cast<unsigned long>(stats.max_submit_us),
             static_cast<unsigned long>(stats.last_seq),
             stats.last_x1,
             stats.last_y1,
             stats.last_x2,
             stats.last_y2,
             stats.last_pending_complete ? "yes" : "no",
             stats.last_kind);
    const char* last_kind = stats.last_kind;
    stats = {};
    stats.window_start_us = now_us;
    stats.last_kind = last_kind;
}

class ScopedDisplayTransitionTrace {
public:
    explicit ScopedDisplayTransitionTrace(const char* op)
        : op_(op != nullptr ? op : "unknown"),
          start_us_(PerfNowUs()),
          transition_id_(g_display_diag_runtime.next_transition_id.fetch_add(1, std::memory_order_relaxed)),
          previous_transition_id_(g_display_diag_runtime.active_transition_id.exchange(transition_id_, std::memory_order_relaxed)),
          previous_transition_start_us_(g_display_diag_runtime.active_transition_start_us.exchange(start_us_, std::memory_order_relaxed)),
          depth_after_enter_(g_display_diag_runtime.transition_depth.fetch_add(1, std::memory_order_relaxed) + 1),
          timer_overlap_(g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed) > 0) {
        if (PerfDiagVerboseEnabled() || timer_overlap_ || depth_after_enter_ > 1) {
            ESP_LOGI(TAG,
                     "display_diag: transition_begin id=%lu op=%s task=%s core=%d depth=%lu timer_depth=%lu active_kind=%s prev_transition=%lu",
                     static_cast<unsigned long>(transition_id_),
                     op_,
                     CurrentTaskName(),
                     CurrentCoreId(),
                     static_cast<unsigned long>(depth_after_enter_),
                     static_cast<unsigned long>(g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed)),
                     CurrentActiveDisplayKindName(),
                     static_cast<unsigned long>(previous_transition_id_));
        }
    }

    ~ScopedDisplayTransitionTrace() {
        const uint64_t elapsed_us = PerfElapsedUs(start_us_);
        const uint32_t remaining_depth = g_display_diag_runtime.transition_depth.fetch_sub(1, std::memory_order_relaxed) - 1;
        if (remaining_depth == 0) {
            g_display_diag_runtime.active_transition_id.store(0, std::memory_order_relaxed);
            g_display_diag_runtime.active_transition_start_us.store(0, std::memory_order_relaxed);
        } else {
            g_display_diag_runtime.active_transition_id.store(previous_transition_id_, std::memory_order_relaxed);
            g_display_diag_runtime.active_transition_start_us.store(previous_transition_start_us_, std::memory_order_relaxed);
        }

        if (PerfDiagVerboseEnabled() || timer_overlap_ || depth_after_enter_ > 1 || elapsed_us >= kDisplayTransitionWarnUs) {
            ESP_LOGI(TAG,
                     "display_diag: transition_end id=%lu op=%s stage=%s task=%s core=%d elapsed_us=%lu depth_after=%lu timer_depth=%lu active_kind=%s",
                     static_cast<unsigned long>(transition_id_),
                     op_,
                     stage_,
                     CurrentTaskName(),
                     CurrentCoreId(),
                     static_cast<unsigned long>(elapsed_us),
                     static_cast<unsigned long>(remaining_depth),
                     static_cast<unsigned long>(g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed)),
                     CurrentActiveDisplayKindName());
        }
    }

    void SetStage(const char* stage) {
        if (stage != nullptr) {
            stage_ = stage;
        }
    }

private:
    const char* op_ = "unknown";
    int64_t start_us_ = 0;
    uint32_t transition_id_ = 0;
    uint32_t previous_transition_id_ = 0;
    int64_t previous_transition_start_us_ = 0;
    uint32_t depth_after_enter_ = 0;
    bool timer_overlap_ = false;
    const char* stage_ = "running";
};

class ScopedUnifiedTimerTrace {
public:
    ScopedUnifiedTimerTrace()
        : start_us_(PerfNowUs()),
          timer_seq_(g_display_diag_runtime.next_timer_seq.fetch_add(1, std::memory_order_relaxed)),
          previous_timer_seq_(g_display_diag_runtime.active_timer_seq.exchange(timer_seq_, std::memory_order_relaxed)),
          previous_timer_start_us_(g_display_diag_runtime.active_timer_start_us.exchange(start_us_, std::memory_order_relaxed)),
          depth_after_enter_(g_display_diag_runtime.timer_depth.fetch_add(1, std::memory_order_relaxed) + 1),
          transition_overlap_(g_display_diag_runtime.transition_depth.load(std::memory_order_relaxed) > 0) {
    }

    ~ScopedUnifiedTimerTrace() {
        const uint64_t elapsed_us = PerfElapsedUs(start_us_);
        const uint32_t remaining_depth = g_display_diag_runtime.timer_depth.fetch_sub(1, std::memory_order_relaxed) - 1;
        if (remaining_depth == 0) {
            g_display_diag_runtime.active_timer_seq.store(0, std::memory_order_relaxed);
            g_display_diag_runtime.active_timer_start_us.store(0, std::memory_order_relaxed);
        } else {
            g_display_diag_runtime.active_timer_seq.store(previous_timer_seq_, std::memory_order_relaxed);
            g_display_diag_runtime.active_timer_start_us.store(previous_timer_start_us_, std::memory_order_relaxed);
        }

        const bool reentry = depth_after_enter_ > 1;
        if (reentry || transition_overlap_) {
            ESP_LOGW(TAG,
                     "display_diag: timer_tick_anomaly seq=%lu branch=%s task=%s core=%d elapsed_us=%lu timer_depth=%lu transition_depth=%lu active_kind=%s reentry=%s overlap_transition=%s primary_frame=%lu secondary_frame=%lu",
                     static_cast<unsigned long>(timer_seq_),
                     branch_,
                     CurrentTaskName(),
                     CurrentCoreId(),
                     static_cast<unsigned long>(elapsed_us),
                     static_cast<unsigned long>(remaining_depth),
                     static_cast<unsigned long>(g_display_diag_runtime.transition_depth.load(std::memory_order_relaxed)),
                     CurrentActiveDisplayKindName(),
                     reentry ? "yes" : "no",
                     transition_overlap_ ? "yes" : "no",
                     static_cast<unsigned long>(primary_frame_),
                     static_cast<unsigned long>(secondary_frame_));
        }
        RecordTimerTickWindow(elapsed_us,
                              branch_,
                              CurrentActiveDisplayKindName(),
                              reentry,
                              transition_overlap_,
                              primary_frame_,
                              secondary_frame_);
    }

    void SetBranch(const char* branch) {
        if (branch != nullptr) {
            branch_ = branch;
        }
    }

    void SetFrames(uint32_t primary_frame, uint32_t secondary_frame = 0) {
        primary_frame_ = primary_frame;
        secondary_frame_ = secondary_frame;
    }

private:
    int64_t start_us_ = 0;
    uint32_t timer_seq_ = 0;
    uint32_t previous_timer_seq_ = 0;
    int64_t previous_timer_start_us_ = 0;
    uint32_t depth_after_enter_ = 0;
    bool transition_overlap_ = false;
    const char* branch_ = "idle";
    uint32_t primary_frame_ = 0;
    uint32_t secondary_frame_ = 0;
};

uint64_t HashValue(uint64_t hash, uint64_t value) {
    hash ^= value + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
    return hash;
}

uint64_t ComputeFrameViewSignature(const JpgFrameView& frame) {
    uint64_t hash = 1469598103934665603ULL;
    hash = HashValue(hash, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(frame.data)));
    hash = HashValue(hash, static_cast<uint64_t>(frame.size));
    return hash;
}

uint64_t ComputeSequenceSignature(const JpgSequenceDescriptor& sequence) {
    uint64_t hash = 1469598103934665603ULL;
    hash = HashValue(hash, static_cast<uint64_t>(sequence.frames.size()));
    hash = HashValue(hash, static_cast<uint64_t>(sequence.fps));
    hash = HashValue(hash, static_cast<uint64_t>(sequence.loop_count));
    for (const auto& frame : sequence.frames) {
        hash = HashValue(hash, ComputeFrameViewSignature(frame));
    }
    return hash;
}

uint64_t ComputePatchFrameSignature(const JpgPatchFrame& frame) {
    uint64_t hash = 1469598103934665603ULL;
    hash = HashValue(hash, static_cast<uint64_t>(frame.patches.size()));
    for (const auto& patch : frame.patches) {
        hash = HashValue(hash, static_cast<uint64_t>(patch.rect.x));
        hash = HashValue(hash, static_cast<uint64_t>(patch.rect.y));
        hash = HashValue(hash, static_cast<uint64_t>(patch.rect.width));
        hash = HashValue(hash, static_cast<uint64_t>(patch.rect.height));
        hash = HashValue(hash, ComputeFrameViewSignature(patch.jpg));
    }
    return hash;
}

uint64_t ComputePatchAnimationSignature(const JpgPatchAnimationDescriptor& animation) {
    uint64_t hash = 1469598103934665603ULL;
    hash = HashValue(hash, static_cast<uint64_t>(animation.canvas_width));
    hash = HashValue(hash, static_cast<uint64_t>(animation.canvas_height));
    hash = HashValue(hash, ComputeFrameViewSignature(animation.first_frame));
    hash = HashValue(hash, static_cast<uint64_t>(animation.frames.size()));
    hash = HashValue(hash, static_cast<uint64_t>(animation.fps));
    hash = HashValue(hash, static_cast<uint64_t>(animation.loop_count));
    for (const auto& frame : animation.frames) {
        hash = HashValue(hash, ComputePatchFrameSignature(frame));
    }
    return hash;
}

bool ActiveContentMatches(ActiveDisplayKind kind, const char* key) {
    return g_active_display_content.kind == kind &&
           key != nullptr &&
           g_active_display_content.key == key;
}

bool ActiveContentMatches(ActiveDisplayKind kind, uint64_t primary_signature, uint64_t secondary_signature = 0) {
    return g_active_display_content.kind == kind &&
           g_active_display_content.primary_signature == primary_signature &&
           g_active_display_content.secondary_signature == secondary_signature;
}

void SetActiveContent(ActiveDisplayKind kind, const char* key) {
    g_active_display_content.kind = kind;
    g_active_display_content.primary_signature = 0;
    g_active_display_content.secondary_signature = 0;
    g_active_display_content.key = key != nullptr ? key : "";
}

void SetActiveContent(ActiveDisplayKind kind, uint64_t primary_signature, uint64_t secondary_signature = 0) {
    g_active_display_content.kind = kind;
    g_active_display_content.primary_signature = primary_signature;
    g_active_display_content.secondary_signature = secondary_signature;
    g_active_display_content.key.clear();
}

void ClearActiveContent() {
    g_active_display_content = {};
}

enum class PatchScene : uint8_t {
    kSmall = 0,
    kMedium,
    kLarge,
    kCount,
};

const char* PatchSceneName(PatchScene scene) {
    switch (scene) {
    case PatchScene::kSmall:
        return "small";
    case PatchScene::kMedium:
        return "medium";
    case PatchScene::kLarge:
        return "large";
    case PatchScene::kCount:
        break;
    }
    return "unknown";
}

PatchScene ClassifyPatchScene(uint32_t refresh_pixels, uint32_t canvas_pixels) {
    if (canvas_pixels == 0) {
        return PatchScene::kMedium;
    }

    const uint64_t lhs = static_cast<uint64_t>(refresh_pixels) * 100ULL;
    const uint64_t rhs = static_cast<uint64_t>(canvas_pixels);
    if (lhs <= rhs * 15ULL) {
        return PatchScene::kSmall;
    }
    if (lhs <= rhs * 60ULL) {
        return PatchScene::kMedium;
    }
    return PatchScene::kLarge;
}

struct PatchStageStats {
    uint64_t frame_count = 0;
    uint64_t total_frame_us = 0;
    uint64_t max_frame_us = 0;
    uint64_t total_decode_us = 0;
    uint64_t max_decode_us = 0;
    uint64_t total_copy_us = 0;
    uint64_t max_copy_us = 0;
    uint64_t total_invalidate_us = 0;
    uint64_t max_invalidate_us = 0;
    uint64_t total_patch_pixels = 0;
    uint64_t total_refresh_pixels = 0;
    uint64_t total_canvas_pixels = 0;
    int64_t window_start_us = 0;
};

PatchStageStats g_shared_patch_stage_stats = {};
PatchStageStats g_dual_patch_stage_stats = {};
PatchStageStats g_shared_patch_scene_stats[static_cast<size_t>(PatchScene::kCount)] = {};
PatchStageStats g_dual_patch_scene_stats[static_cast<size_t>(PatchScene::kCount)] = {};

void UpdatePatchStageMax(uint64_t& current, uint64_t value) {
    if (value > current) {
        current = value;
    }
}

void RecordPatchStageStats(PatchStageStats& stats,
                           int64_t frame_us,
                           int64_t decode_us,
                           int64_t copy_us,
                           int64_t invalidate_us,
                           uint32_t patch_pixels,
                           uint32_t refresh_pixels,
                           uint32_t canvas_pixels,
                           int64_t now_us) {
    if (frame_us <= 0) {
        return;
    }
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
    }
    stats.frame_count++;
    stats.total_frame_us += static_cast<uint64_t>(frame_us);
    stats.total_decode_us += static_cast<uint64_t>(decode_us > 0 ? decode_us : 0);
    stats.total_copy_us += static_cast<uint64_t>(copy_us > 0 ? copy_us : 0);
    stats.total_invalidate_us += static_cast<uint64_t>(invalidate_us > 0 ? invalidate_us : 0);
    UpdatePatchStageMax(stats.max_frame_us, static_cast<uint64_t>(frame_us));
    UpdatePatchStageMax(stats.max_decode_us, static_cast<uint64_t>(decode_us > 0 ? decode_us : 0));
    UpdatePatchStageMax(stats.max_copy_us, static_cast<uint64_t>(copy_us > 0 ? copy_us : 0));
    UpdatePatchStageMax(stats.max_invalidate_us, static_cast<uint64_t>(invalidate_us > 0 ? invalidate_us : 0));
    stats.total_patch_pixels += patch_pixels;
    stats.total_refresh_pixels += refresh_pixels;
    stats.total_canvas_pixels += canvas_pixels;
}

void MaybeLogPatchStageStats(const char* mode, PatchStageStats& stats, int64_t now_us) {
    if (!PerfDiagVerboseEnabled()) {
        return;
    }
    constexpr int64_t kLogIntervalUs = 5000000;
    if (stats.frame_count == 0) {
        if (stats.window_start_us == 0) {
            stats.window_start_us = now_us;
        }
        return;
    }
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
        return;
    }
    if ((now_us - stats.window_start_us) < kLogIntervalUs) {
        return;
    }

    const uint64_t avg_total_us = stats.total_frame_us / stats.frame_count;
    const uint64_t avg_decode_us = stats.total_decode_us / stats.frame_count;
    const uint64_t avg_copy_us = stats.total_copy_us / stats.frame_count;
    const uint64_t avg_invalidate_us = stats.total_invalidate_us / stats.frame_count;
    const uint64_t avg_other_us =
        avg_total_us > (avg_decode_us + avg_copy_us + avg_invalidate_us)
            ? (avg_total_us - avg_decode_us - avg_copy_us - avg_invalidate_us)
            : 0;
    const uint32_t display_divisor = PatchModeDisplayDivisor(mode);
    const double per_display_frames =
        static_cast<double>(stats.frame_count) / static_cast<double>(display_divisor);
    if (display_divisor > 1) {
        ESP_LOGI(TAG,
                 "display_patch_diag: mode=%s frames=%.1f aggregate_frames=%lu displays=%lu avg_total_us=%lu max_total_us=%lu avg_copy_us=%lu max_copy_us=%lu avg_invalidate_us=%lu max_invalidate_us=%lu avg_other_us=%lu scope=per_display",
                 mode,
                 per_display_frames,
                 static_cast<unsigned long>(stats.frame_count),
                 static_cast<unsigned long>(display_divisor),
                 static_cast<unsigned long>(avg_total_us),
                 static_cast<unsigned long>(stats.max_frame_us),
                 static_cast<unsigned long>(avg_copy_us),
                 static_cast<unsigned long>(stats.max_copy_us),
                 static_cast<unsigned long>(avg_invalidate_us),
                 static_cast<unsigned long>(stats.max_invalidate_us),
                 static_cast<unsigned long>(avg_other_us));
    } else {
        ESP_LOGI(TAG,
                 "display_patch_diag: mode=%s frames=%lu avg_total_us=%lu max_total_us=%lu avg_copy_us=%lu max_copy_us=%lu avg_invalidate_us=%lu max_invalidate_us=%lu avg_other_us=%lu",
                 mode,
                 static_cast<unsigned long>(stats.frame_count),
                 static_cast<unsigned long>(avg_total_us),
                 static_cast<unsigned long>(stats.max_frame_us),
                 static_cast<unsigned long>(avg_copy_us),
                 static_cast<unsigned long>(stats.max_copy_us),
                 static_cast<unsigned long>(avg_invalidate_us),
                 static_cast<unsigned long>(stats.max_invalidate_us),
                 static_cast<unsigned long>(avg_other_us));
    }

    stats = {};
    stats.window_start_us = now_us;
}

void MaybeLogPatchSceneStats(const char* mode, const char* scene, PatchStageStats& stats, int64_t now_us) {
    if (!PerfDiagVerboseEnabled()) {
        return;
    }
    constexpr int64_t kLogIntervalUs = 5000000;
    if (stats.frame_count == 0) {
        if (stats.window_start_us == 0) {
            stats.window_start_us = now_us;
        }
        return;
    }
    if (stats.window_start_us == 0) {
        stats.window_start_us = now_us;
        return;
    }
    if ((now_us - stats.window_start_us) < kLogIntervalUs) {
        return;
    }

    const uint64_t avg_total_us = stats.total_frame_us / stats.frame_count;
    const uint64_t avg_decode_us = stats.total_decode_us / stats.frame_count;
    const uint64_t avg_copy_us = stats.total_copy_us / stats.frame_count;
    const uint64_t avg_invalidate_us = stats.total_invalidate_us / stats.frame_count;
    const uint64_t avg_patch_pixels = stats.total_patch_pixels / stats.frame_count;
    const uint64_t avg_other_us =
        avg_total_us > (avg_decode_us + avg_copy_us + avg_invalidate_us)
            ? (avg_total_us - avg_decode_us - avg_copy_us - avg_invalidate_us)
            : 0;
    const uint64_t avg_refresh_pixels = stats.total_refresh_pixels / stats.frame_count;
    const double refresh_pct = stats.total_canvas_pixels == 0 ? 0.0
        : (static_cast<double>(stats.total_refresh_pixels) * 100.0 / static_cast<double>(stats.total_canvas_pixels));
    const double decode_share = avg_total_us == 0 ? 0.0 : (static_cast<double>(avg_decode_us) * 100.0 / static_cast<double>(avg_total_us));
    const double copy_share = avg_total_us == 0 ? 0.0 : (static_cast<double>(avg_copy_us) * 100.0 / static_cast<double>(avg_total_us));
    const char* hotspot = decode_share >= 60.0 ? "jpg_decode" : "copy_merge";
    const uint32_t display_divisor = PatchModeDisplayDivisor(mode);
    const double per_display_frames =
        static_cast<double>(stats.frame_count) / static_cast<double>(display_divisor);
    if (display_divisor > 1) {
        ESP_LOGI(TAG,
                 "display_patch_scene_diag: mode=%s scene=%s frames=%.1f aggregate_frames=%lu displays=%lu avg_total_us=%lu max_total_us=%lu avg_decode_us=%lu max_decode_us=%lu avg_copy_us=%lu max_copy_us=%lu avg_invalidate_us=%lu max_invalidate_us=%lu avg_other_us=%lu avg_patch_pixels=%lu avg_refresh_pixels=%lu avg_refresh_pct=%.1f%% decode_share=%.1f%% copy_share=%.1f%% hotspot=%s scope=per_display",
                 mode,
                 scene,
                 per_display_frames,
                 static_cast<unsigned long>(stats.frame_count),
                 static_cast<unsigned long>(display_divisor),
                 static_cast<unsigned long>(avg_total_us),
                 static_cast<unsigned long>(stats.max_frame_us),
                 static_cast<unsigned long>(avg_decode_us),
                 static_cast<unsigned long>(stats.max_decode_us),
                 static_cast<unsigned long>(avg_copy_us),
                 static_cast<unsigned long>(stats.max_copy_us),
                 static_cast<unsigned long>(avg_invalidate_us),
                 static_cast<unsigned long>(stats.max_invalidate_us),
                 static_cast<unsigned long>(avg_other_us),
                 static_cast<unsigned long>(avg_patch_pixels),
                 static_cast<unsigned long>(avg_refresh_pixels),
                 refresh_pct,
                 decode_share,
                 copy_share,
                 hotspot);
    } else {
        ESP_LOGI(TAG,
                 "display_patch_scene_diag: mode=%s scene=%s frames=%lu avg_total_us=%lu max_total_us=%lu avg_decode_us=%lu max_decode_us=%lu avg_copy_us=%lu max_copy_us=%lu avg_invalidate_us=%lu max_invalidate_us=%lu avg_other_us=%lu avg_patch_pixels=%lu avg_refresh_pixels=%lu avg_refresh_pct=%.1f%% decode_share=%.1f%% copy_share=%.1f%% hotspot=%s",
                 mode,
                 scene,
                 static_cast<unsigned long>(stats.frame_count),
                 static_cast<unsigned long>(avg_total_us),
                 static_cast<unsigned long>(stats.max_frame_us),
                 static_cast<unsigned long>(avg_decode_us),
                 static_cast<unsigned long>(stats.max_decode_us),
                 static_cast<unsigned long>(avg_copy_us),
                 static_cast<unsigned long>(stats.max_copy_us),
                 static_cast<unsigned long>(avg_invalidate_us),
                 static_cast<unsigned long>(stats.max_invalidate_us),
                 static_cast<unsigned long>(avg_other_us),
                 static_cast<unsigned long>(avg_patch_pixels),
                 static_cast<unsigned long>(avg_refresh_pixels),
                 refresh_pct,
                 decode_share,
                 copy_share,
                 hotspot);
    }

    stats = {};
    stats.window_start_us = now_us;
}

}  // namespace

std::vector<Display*> DisplayManager::displays_;
Display* DisplayManager::primary_display_ = nullptr;
SemaphoreHandle_t DisplayManager::state_mutex_ = nullptr;
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
std::unique_ptr<LvglAvi> DisplayManager::shared_avi_ = nullptr;
std::unique_ptr<LvglAvi> DisplayManager::shared_left_avi_ = nullptr;
std::unique_ptr<LvglAvi> DisplayManager::shared_right_avi_ = nullptr;
int DisplayManager::shared_avi_users_ = 0;
std::string DisplayManager::shared_emotion_ = "";
bool DisplayManager::shared_dual_independent_mode_ = false;
bool DisplayManager::shared_dual_split_mode_ = false;
std::vector<lv_img_dsc_t> DisplayManager::shared_frame_views_;
std::vector<uint32_t> DisplayManager::shared_frame_x_offsets_;
#endif
bool DisplayManager::shared_jpg_same_mode_ = false;
bool DisplayManager::shared_jpg_dual_mode_ = false;
DisplayManager::JpgSequenceState DisplayManager::shared_same_jpg_state_ = {};
DisplayManager::JpgSequenceState DisplayManager::shared_left_jpg_state_ = {};
DisplayManager::JpgSequenceState DisplayManager::shared_right_jpg_state_ = {};
std::vector<DisplayManager::JpgDisplayBufferSet> DisplayManager::shared_jpg_buffers_;
bool DisplayManager::shared_jpg_patch_same_mode_ = false;
bool DisplayManager::shared_jpg_patch_dual_mode_ = false;
DisplayManager::JpgPatchAnimationState DisplayManager::shared_same_patch_state_ = {};
DisplayManager::JpgPatchAnimationState DisplayManager::shared_left_patch_state_ = {};
DisplayManager::JpgPatchAnimationState DisplayManager::shared_right_patch_state_ = {};
DisplayManager::PendingPatchSwitchRequest DisplayManager::pending_patch_switch_request_ = {};
DisplayManager::JpgPatchAnimationState DisplayManager::pending_same_patch_state_ = {};
DisplayManager::JpgPatchAnimationState DisplayManager::pending_left_patch_state_ = {};
DisplayManager::JpgPatchAnimationState DisplayManager::pending_right_patch_state_ = {};
std::vector<DisplayManager::JpgPatchDisplayBuffers> DisplayManager::shared_patch_buffers_;

void DisplayManager::EnsureStateMutex() {
    if (state_mutex_ == nullptr) {
        state_mutex_ = xSemaphoreCreateRecursiveMutex();
        if (state_mutex_ == nullptr) {
            ESP_LOGE(TAG, "Create display manager mutex failed");
        }
    }
}

void DisplayManager::AddDisplay(Display* display) {
    if (!display) return;

    EnsureStateMutex();
    displays_.push_back(display);
    primary_display_ = display;
    const size_t display_index = displays_.size() - 1;
    if (!PreallocateDisplayJpgBuffers(display_index)) {
        ESP_LOGE(TAG, "Failed to preallocate JPG buffers for display %u", static_cast<unsigned>(display_index));
    }
    if (!PreallocatePatchDisplayBuffers(display_index)) {
        ESP_LOGE(TAG, "Failed to preallocate JPG patch buffers for display %u", static_cast<unsigned>(display_index));
    }
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    if (shared_avi_) {
        RebuildSharedFrameViews();
    }
#endif
    ESP_LOGI("DisplayManager", "Display added, total: %d", displays_.size());
}

// 修改 RemoveDisplay 以维护共享引用计数（可选，但建议做）
void DisplayManager::RemoveDisplay(Display* display) {
    auto it = std::find(displays_.begin(), displays_.end(), display);
    if (it != displays_.end()) {
        bool need_exit_shared_mode = false;
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
        // 如果该屏幕正在使用共享模式，减少引用计数
        LcdDisplay* lcd = static_cast<LcdDisplay*>(display);
        if (lcd && lcd->IsInSharedMode()) {
            if (shared_avi_users_ > 0) {
                shared_avi_users_--;
            }
            if (shared_avi_users_ == 0) {
                need_exit_shared_mode = true;
            }
        }
#endif

        displays_.erase(it);
        if (primary_display_ == display) {
            primary_display_ = displays_.empty() ? nullptr : displays_[0];
        }
        if (need_exit_shared_mode) {
            ExitSharedMode();
        }
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
        else if (shared_avi_) {
            RebuildSharedFrameViews();
        }
#endif
    }
}


size_t DisplayManager::GetDisplayCount() {
    return displays_.size();
}

Display* DisplayManager::GetPrimaryDisplay() {
    return primary_display_;
}

const std::vector<Display*>& DisplayManager::GetAllDisplays() {
    return displays_;
}

bool DisplayManager::ResolveDualEmotionNames(const char* emotion, std::string& left_emotion, std::string& right_emotion) {
    if (!emotion || !emotion[0]) {
        return false;
    }

    std::string name(emotion);
    constexpr const char* kLeftSuffix = "_left";
    constexpr const char* kRightSuffix = "_right";
    const size_t left_suffix_len = std::strlen(kLeftSuffix);
    const size_t right_suffix_len = std::strlen(kRightSuffix);

    if (name.size() > left_suffix_len &&
        name.compare(name.size() - left_suffix_len, left_suffix_len, kLeftSuffix) == 0) {
        const std::string base = name.substr(0, name.size() - left_suffix_len);
        left_emotion = base + kLeftSuffix;
        right_emotion = base + kRightSuffix;
        return true;
    }

    if (name.size() > right_suffix_len &&
        name.compare(name.size() - right_suffix_len, right_suffix_len, kRightSuffix) == 0) {
        const std::string base = name.substr(0, name.size() - right_suffix_len);
        left_emotion = base + kLeftSuffix;
        right_emotion = base + kRightSuffix;
        return true;
    }

    left_emotion = name + kLeftSuffix;
    right_emotion = name + kRightSuffix;
    return true;
}

void DisplayManager::ResetJpgSequenceState(JpgSequenceState& state) {
    state.frames.clear();
    state.fps = 15;
    state.loop_count = 0;
    state.remaining_loops = 0;
    state.loop_infinite = true;
    state.current_frame = 0;
    state.last_frame_time_us = 0;
    state.frame_interval_us = 66667;
    state.width = 0;
    state.height = 0;
    state.valid = false;
}

void DisplayManager::FreeDisplayJpgBuffers(JpgDisplayBufferSet& buffer_set) {
    for (auto*& buffer : buffer_set.buffers) {
        if (buffer != nullptr) {
            heap_caps_free(buffer);
            buffer = nullptr;
        }
    }
    buffer_set.front_index = 0;
    buffer_set.back_index = 1;
    buffer_set.image_dsc = {};
    buffer_set.width = 0;
    buffer_set.height = 0;
    buffer_set.buffer_size = 0;
    buffer_set.capacity_width = 0;
    buffer_set.capacity_height = 0;
    buffer_set.capacity_size = 0;
}

bool DisplayManager::PreallocateDisplayJpgBuffers(size_t display_index) {
    if (display_index >= displays_.size()) {
        return false;
    }

    if (shared_jpg_buffers_.size() < displays_.size()) {
        shared_jpg_buffers_.resize(displays_.size());
    }

    auto& buffer_set = shared_jpg_buffers_[display_index];
    const auto display_width = static_cast<uint16_t>(displays_[display_index]->width());
    const auto display_height = static_cast<uint16_t>(displays_[display_index]->height());
    const size_t capacity_size = static_cast<size_t>(display_width) * static_cast<size_t>(display_height) * 2;
    if (display_width == 0 || display_height == 0 || capacity_size == 0) {
        return false;
    }

    if (buffer_set.capacity_width == display_width &&
        buffer_set.capacity_height == display_height &&
        buffer_set.capacity_size == capacity_size &&
        buffer_set.buffers[0] != nullptr &&
        buffer_set.buffers[1] != nullptr) {
        return true;
    }

    FreeDisplayJpgBuffers(buffer_set);
    for (auto*& buffer : buffer_set.buffers) {
        buffer = static_cast<uint8_t*>(
            heap_caps_aligned_alloc(16, capacity_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (buffer == nullptr) {
            ESP_LOGE(TAG, "Preallocate JPG buffers failed: display=%u size=%u",
                     static_cast<unsigned>(display_index),
                     static_cast<unsigned>(capacity_size));
            FreeDisplayJpgBuffers(buffer_set);
            return false;
        }
        std::memset(buffer, 0, capacity_size);
    }

    buffer_set.capacity_width = display_width;
    buffer_set.capacity_height = display_height;
    buffer_set.capacity_size = capacity_size;
    buffer_set.width = display_width;
    buffer_set.height = display_height;
    buffer_set.buffer_size = capacity_size;
    std::memset(&buffer_set.image_dsc, 0, sizeof(buffer_set.image_dsc));
    buffer_set.image_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    buffer_set.image_dsc.header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
    buffer_set.image_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    buffer_set.image_dsc.header.w = display_width;
    buffer_set.image_dsc.header.h = display_height;
    buffer_set.image_dsc.header.stride = display_width * 2;
    buffer_set.image_dsc.data_size = capacity_size;
    buffer_set.image_dsc.data = buffer_set.buffers[buffer_set.front_index];
    ESP_LOGI(TAG, "Preallocated JPG display buffers: display=%u size=%ux%u bytes=%u",
             static_cast<unsigned>(display_index),
             static_cast<unsigned>(display_width),
             static_cast<unsigned>(display_height),
             static_cast<unsigned>(capacity_size));
    return true;
}

bool DisplayManager::PrepareJpgSequenceState(JpgSequenceState& state, const JpgSequenceDescriptor& sequence) {
    ResetJpgSequenceState(state);
    if (sequence.frames.empty()) {
        ESP_LOGW(TAG, "JPG sequence is empty");
        return false;
    }

    state.frames.reserve(sequence.frames.size());
    for (const auto& frame : sequence.frames) {
        state.frames.push_back({frame.data, frame.size});
    }

    uint16_t width = 0;
    uint16_t height = 0;
    if (!LvglJpgSequence::ProbeFrame(state.frames.front(), width, height)) {
        ESP_LOGE(TAG, "Probe JPG sequence header failed");
        ResetJpgSequenceState(state);
        return false;
    }

    for (size_t i = 1; i < state.frames.size(); ++i) {
        uint16_t frame_width = 0;
        uint16_t frame_height = 0;
        if (!LvglJpgSequence::ProbeFrame(state.frames[i], frame_width, frame_height)) {
            ESP_LOGE(TAG, "Probe JPG sequence frame failed: index=%u", static_cast<unsigned>(i));
            ResetJpgSequenceState(state);
            return false;
        }
        if (frame_width != width || frame_height != height) {
            ESP_LOGE(TAG, "JPG sequence frame size mismatch: index=%u got=%ux%u expected=%ux%u",
                     static_cast<unsigned>(i),
                     static_cast<unsigned>(frame_width),
                     static_cast<unsigned>(frame_height),
                     static_cast<unsigned>(width),
                     static_cast<unsigned>(height));
            ResetJpgSequenceState(state);
            return false;
        }
    }

    state.fps = sequence.fps > 0 ? sequence.fps : 15;
    state.loop_count = sequence.loop_count;
    state.remaining_loops = sequence.loop_count;
    state.loop_infinite = (sequence.loop_count == 0);
    state.current_frame = 0;
    state.frame_interval_us = 1000000LL / static_cast<int64_t>(state.fps);
    state.width = width;
    state.height = height;
    state.valid = true;
    return true;
}

bool DisplayManager::EnsureDisplayJpgBuffers(size_t display_index, uint16_t width, uint16_t height) {
    if (display_index >= displays_.size()) {
        return false;
    }

    if (!PreallocateDisplayJpgBuffers(display_index)) {
        return false;
    }

    auto& buffer_set = shared_jpg_buffers_[display_index];
    const size_t buffer_size = static_cast<size_t>(width) * static_cast<size_t>(height) * 2;
    if (width > buffer_set.capacity_width || height > buffer_set.capacity_height || buffer_size > buffer_set.capacity_size) {
        ESP_LOGE(TAG, "JPG frame exceeds preallocated capacity: display=%u frame=%ux%u capacity=%ux%u",
                 static_cast<unsigned>(display_index),
                 static_cast<unsigned>(width),
                 static_cast<unsigned>(height),
                 static_cast<unsigned>(buffer_set.capacity_width),
                 static_cast<unsigned>(buffer_set.capacity_height));
        return false;
    }

    buffer_set.width = width;
    buffer_set.height = height;
    buffer_set.buffer_size = buffer_size;
    buffer_set.image_dsc.header.w = width;
    buffer_set.image_dsc.header.h = height;
    buffer_set.image_dsc.header.stride = width * 2;
    buffer_set.image_dsc.data_size = buffer_size;
    buffer_set.image_dsc.data = buffer_set.buffers[buffer_set.front_index];
    return true;
}

bool DisplayManager::AdvanceJpgSequence(JpgSequenceState& state, int64_t now_us) {
    if (!state.valid || state.frames.empty()) {
        return false;
    }
    if (!ConsumeFrameInterval(state.last_frame_time_us, state.frame_interval_us, now_us)) {
        return false;
    }
    state.current_frame++;
    if (state.current_frame >= state.frames.size()) {
        if (state.loop_infinite || state.remaining_loops > 1) {
            if (!state.loop_infinite) {
                state.remaining_loops--;
            }
            state.current_frame = 0;
        } else {
            state.current_frame = state.frames.size() - 1;
            return false;
        }
    }
    return true;
}

const lv_img_dsc_t* DisplayManager::GetDisplayJpgFrame(size_t display_index) {
    if (display_index >= shared_jpg_buffers_.size()) {
        return nullptr;
    }

    auto& buffer_set = shared_jpg_buffers_[display_index];
    if (buffer_set.buffers[buffer_set.front_index] == nullptr) {
        return nullptr;
    }
    buffer_set.image_dsc.data = buffer_set.buffers[buffer_set.front_index];
    return &buffer_set.image_dsc;
}

bool DisplayManager::DecodeSharedJpgFrame(JpgSequenceState& state, int64_t now_us) {
    (void)now_us;
    if (!state.valid || state.frames.empty() || displays_.empty()) {
        return false;
    }

    PerfTimer frame_timer;
    if (!EnsureDisplayJpgBuffers(0, state.width, state.height)) {
        return false;
    }

    auto& first_buffer_set = shared_jpg_buffers_[0];
    uint8_t* decoded_back = first_buffer_set.buffers[first_buffer_set.back_index];
    if (!LvglJpgSequence::DecodeFrameToBuffer(state.frames[state.current_frame],
                                              state.width,
                                              state.height,
                                              decoded_back,
                                              first_buffer_set.buffer_size)) {
        return false;
    }

    for (size_t i = 1; i < displays_.size(); ++i) {
        if (!EnsureDisplayJpgBuffers(i, state.width, state.height)) {
            return false;
        }
        auto& buffer_set = shared_jpg_buffers_[i];
        std::memcpy(buffer_set.buffers[buffer_set.back_index], decoded_back, buffer_set.buffer_size);
    }

    for (size_t i = 0; i < displays_.size(); ++i) {
        auto& buffer_set = shared_jpg_buffers_[i];
        std::swap(buffer_set.front_index, buffer_set.back_index);
        buffer_set.image_dsc.data = buffer_set.buffers[buffer_set.front_index];
    }
    const uint64_t elapsed_us = frame_timer.ElapsedUs();
    const uint32_t frame_pixels = GetPixelCount(state.width, state.height);
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kSharedJpgFrame,
                                         elapsed_us,
                                         1,
                                         static_cast<uint64_t>(frame_pixels) * static_cast<uint64_t>(displays_.size()));
    }
    RecordJpgFrameWindow(g_shared_jpg_frame_window, "shared", 0, frame_pixels, elapsed_us);
    return true;
}

bool DisplayManager::DecodeDualJpgFrame(JpgSequenceState& state, size_t display_index, int64_t now_us) {
    (void)now_us;
    if (!state.valid || state.frames.empty()) {
        return false;
    }
    PerfTimer frame_timer;
    if (!EnsureDisplayJpgBuffers(display_index, state.width, state.height)) {
        return false;
    }

    auto& buffer_set = shared_jpg_buffers_[display_index];
    if (!LvglJpgSequence::DecodeFrameToBuffer(state.frames[state.current_frame],
                                              state.width,
                                              state.height,
                                              buffer_set.buffers[buffer_set.back_index],
                                              buffer_set.buffer_size)) {
        return false;
    }

    std::swap(buffer_set.front_index, buffer_set.back_index);
    buffer_set.image_dsc.data = buffer_set.buffers[buffer_set.front_index];
    const uint64_t elapsed_us = frame_timer.ElapsedUs();
    const uint32_t frame_pixels = GetPixelCount(state.width, state.height);
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kDualJpgFrame,
                                         elapsed_us,
                                         1,
                                         frame_pixels);
    }
    RecordJpgFrameWindow(g_dual_jpg_frame_window, "dual", static_cast<uint32_t>(display_index), frame_pixels, elapsed_us);
    return true;
}

void DisplayManager::ExitSharedJpgMode() {
    if (!shared_jpg_same_mode_ && !shared_jpg_dual_mode_) {
        return;
    }

    for (auto* display : displays_) {
        auto* lcd = static_cast<LcdDisplay*>(display);
        if (lcd && lcd->IsInSharedMode()) {
            lcd->ExitSharedMode();
        }
    }

    shared_jpg_same_mode_ = false;
    shared_jpg_dual_mode_ = false;
    ResetJpgSequenceState(shared_same_jpg_state_);
    ResetJpgSequenceState(shared_left_jpg_state_);
    ResetJpgSequenceState(shared_right_jpg_state_);
    for (auto& buffer_set : shared_jpg_buffers_) {
        buffer_set.front_index = 0;
        buffer_set.back_index = 1;
        if (buffer_set.buffers[0] != nullptr) {
            buffer_set.image_dsc.data = buffer_set.buffers[0];
        }
    }
}

void DisplayManager::ResetJpgPatchAnimationState(JpgPatchAnimationState& state) {
    state.animation = {};
    state.remaining_loops = 0;
    state.loop_infinite = true;
    state.current_frame = 0;
    state.last_frame_time_us = 0;
    state.frame_interval_us = 66667;
    state.completed = false;
    state.valid = false;
}

void DisplayManager::ClearPendingPatchSwitch() {
    pending_patch_switch_request_ = {};
    ResetJpgPatchAnimationState(pending_same_patch_state_);
    ResetJpgPatchAnimationState(pending_left_patch_state_);
    ResetJpgPatchAnimationState(pending_right_patch_state_);
}

bool DisplayManager::PendingPatchSwitchMatches(PendingPatchSwitchKind kind,
                                               uint64_t primary_signature,
                                               uint64_t secondary_signature) {
    return pending_patch_switch_request_.kind == kind &&
           pending_patch_switch_request_.primary_signature == primary_signature &&
           pending_patch_switch_request_.secondary_signature == secondary_signature;
}

bool DisplayManager::PrepareJpgPatchAnimationState(JpgPatchAnimationState& state,
                                                   const JpgPatchAnimationDescriptor& animation) {
    ResetJpgPatchAnimationState(state);
    if (animation.canvas_width == 0 || animation.canvas_height == 0 || animation.first_frame.data == nullptr ||
        animation.first_frame.size == 0) {
        ESP_LOGE(TAG, "Invalid JPG patch animation descriptor");
        return false;
    }

    state.animation = animation;
    state.remaining_loops = animation.loop_count;
    state.loop_infinite = (animation.loop_count == 0);
    state.frame_interval_us = 1000000LL / static_cast<int64_t>(animation.fps > 0 ? animation.fps : 15);
    state.completed = false;

    uint16_t first_width = 0;
    uint16_t first_height = 0;
    if (!LvglJpgSequence::ProbeFrame({animation.first_frame.data, animation.first_frame.size}, first_width, first_height)) {
        ESP_LOGE(TAG, "Probe JPG patch first frame failed");
        return false;
    }
    if (first_width != animation.canvas_width || first_height != animation.canvas_height) {
        ESP_LOGE(TAG, "JPG patch first frame size mismatch: got=%ux%u expected=%ux%u",
                 static_cast<unsigned>(first_width),
                 static_cast<unsigned>(first_height),
                 static_cast<unsigned>(animation.canvas_width),
                 static_cast<unsigned>(animation.canvas_height));
        return false;
    }

    for (size_t frame_index = 0; frame_index < animation.frames.size(); ++frame_index) {
        const auto& frame = animation.frames[frame_index];
        for (size_t patch_index = 0; patch_index < frame.patches.size(); ++patch_index) {
            const auto& patch = frame.patches[patch_index];
            if (patch.rect.width == 0 || patch.rect.height == 0 || patch.jpg.data == nullptr || patch.jpg.size == 0) {
                ESP_LOGE(TAG, "Invalid patch frame content: frame=%u patch=%u",
                         static_cast<unsigned>(frame_index),
                         static_cast<unsigned>(patch_index));
                return false;
            }
            if ((static_cast<uint32_t>(patch.rect.x) + patch.rect.width) > animation.canvas_width ||
                (static_cast<uint32_t>(patch.rect.y) + patch.rect.height) > animation.canvas_height) {
                ESP_LOGE(TAG, "Patch rect out of bounds: canvas=%ux%u frame=%u patch=%u rect=%u,%u,%u,%u",
                         static_cast<unsigned>(animation.canvas_width),
                         static_cast<unsigned>(animation.canvas_height),
                         static_cast<unsigned>(frame_index),
                         static_cast<unsigned>(patch_index),
                         static_cast<unsigned>(patch.rect.x),
                         static_cast<unsigned>(patch.rect.y),
                         static_cast<unsigned>(patch.rect.width),
                         static_cast<unsigned>(patch.rect.height));
                return false;
            }
            uint16_t patch_width = 0;
            uint16_t patch_height = 0;
            if (!LvglJpgSequence::ProbeFrame({patch.jpg.data, patch.jpg.size}, patch_width, patch_height)) {
                ESP_LOGE(TAG, "Probe JPG patch frame failed: frame=%u patch=%u",
                         static_cast<unsigned>(frame_index),
                         static_cast<unsigned>(patch_index));
                return false;
            }
            if (patch_width != patch.rect.width || patch_height != patch.rect.height) {
                ESP_LOGE(TAG, "JPG patch size mismatch: frame=%u patch=%u got=%ux%u expected=%ux%u",
                         static_cast<unsigned>(frame_index),
                         static_cast<unsigned>(patch_index),
                         static_cast<unsigned>(patch_width),
                         static_cast<unsigned>(patch_height),
                         static_cast<unsigned>(patch.rect.width),
                         static_cast<unsigned>(patch.rect.height));
                return false;
            }
        }
    }

    state.valid = true;
    return true;
}

void DisplayManager::FreePatchDisplayBuffers(JpgPatchDisplayBuffers& buffer_set) {
    if (buffer_set.front_full != nullptr) {
        heap_caps_free(buffer_set.front_full);
        buffer_set.front_full = nullptr;
    }
    if (buffer_set.back_full != nullptr) {
        heap_caps_free(buffer_set.back_full);
        buffer_set.back_full = nullptr;
    }
    if (buffer_set.patch_scratch != nullptr) {
        heap_caps_free(buffer_set.patch_scratch);
        buffer_set.patch_scratch = nullptr;
    }
    buffer_set.full_size = 0;
    buffer_set.patch_scratch_size = 0;
    buffer_set.width = 0;
    buffer_set.height = 0;
    buffer_set.capacity_width = 0;
    buffer_set.capacity_height = 0;
    buffer_set.capacity_full_size = 0;
    buffer_set.capacity_patch_scratch_size = 0;
}

bool DisplayManager::PreallocatePatchDisplayBuffers(size_t display_index) {
    if (display_index >= displays_.size()) {
        return false;
    }
    if (shared_patch_buffers_.size() < displays_.size()) {
        shared_patch_buffers_.resize(displays_.size());
    }

    auto& buffer_set = shared_patch_buffers_[display_index];
    const auto display_width = static_cast<uint16_t>(displays_[display_index]->width());
    const auto display_height = static_cast<uint16_t>(displays_[display_index]->height());
    const size_t full_size = static_cast<size_t>(display_width) * static_cast<size_t>(display_height) * 2;
    if (display_width == 0 || display_height == 0 || full_size == 0) {
        return false;
    }

    if (buffer_set.capacity_width == display_width &&
        buffer_set.capacity_height == display_height &&
        buffer_set.capacity_full_size == full_size &&
        buffer_set.capacity_patch_scratch_size == full_size &&
        buffer_set.front_full != nullptr &&
        buffer_set.back_full != nullptr &&
        buffer_set.patch_scratch != nullptr) {
        return true;
    }

    FreePatchDisplayBuffers(buffer_set);
    buffer_set.front_full = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, full_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    buffer_set.back_full = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, full_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    buffer_set.patch_scratch = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, full_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (buffer_set.front_full == nullptr || buffer_set.back_full == nullptr || buffer_set.patch_scratch == nullptr) {
        ESP_LOGE(TAG, "Preallocate patch buffers failed: display=%u", static_cast<unsigned>(display_index));
        FreePatchDisplayBuffers(buffer_set);
        return false;
    }

    std::memset(buffer_set.front_full, 0, full_size);
    std::memset(buffer_set.back_full, 0, full_size);
    std::memset(buffer_set.patch_scratch, 0, full_size);
    buffer_set.width = display_width;
    buffer_set.height = display_height;
    buffer_set.full_size = full_size;
    buffer_set.patch_scratch_size = full_size;
    buffer_set.capacity_width = display_width;
    buffer_set.capacity_height = display_height;
    buffer_set.capacity_full_size = full_size;
    buffer_set.capacity_patch_scratch_size = full_size;
    ESP_LOGI(TAG, "Preallocated JPG patch buffers: display=%u size=%ux%u bytes=%u",
             static_cast<unsigned>(display_index),
             static_cast<unsigned>(display_width),
             static_cast<unsigned>(display_height),
             static_cast<unsigned>(full_size));
    return true;
}

bool DisplayManager::EnsurePatchDisplayBuffers(size_t display_index,
                                              uint16_t width,
                                              uint16_t height,
                                              size_t patch_scratch_size) {
    if (display_index >= displays_.size()) {
        return false;
    }
    if (!PreallocatePatchDisplayBuffers(display_index)) {
        return false;
    }

    auto& buffer_set = shared_patch_buffers_[display_index];
    const size_t full_size = static_cast<size_t>(width) * static_cast<size_t>(height) * 2;
    if (width > buffer_set.capacity_width ||
        height > buffer_set.capacity_height ||
        full_size > buffer_set.capacity_full_size ||
        patch_scratch_size > buffer_set.capacity_patch_scratch_size) {
        ESP_LOGE(TAG, "Patch frame exceeds preallocated capacity: display=%u canvas=%ux%u scratch=%u capacity=%ux%u",
                 static_cast<unsigned>(display_index),
                 static_cast<unsigned>(width),
                 static_cast<unsigned>(height),
                 static_cast<unsigned>(patch_scratch_size),
                 static_cast<unsigned>(buffer_set.capacity_width),
                 static_cast<unsigned>(buffer_set.capacity_height));
        return false;
    }

    buffer_set.full_size = full_size;
    buffer_set.patch_scratch_size = patch_scratch_size;
    buffer_set.width = width;
    buffer_set.height = height;
    return true;
}

bool DisplayManager::PreparePatchAnimationDisplay(size_t display_index, const JpgPatchAnimationState& state) {
    if (!state.valid) {
        return false;
    }

    size_t max_patch_size = 1;
    for (const auto& frame : state.animation.frames) {
        for (const auto& patch : frame.patches) {
            max_patch_size = std::max(max_patch_size,
                                      static_cast<size_t>(patch.rect.width) * patch.rect.height * static_cast<size_t>(2));
        }
    }

    if (!EnsurePatchDisplayBuffers(display_index,
                                   state.animation.canvas_width,
                                   state.animation.canvas_height,
                                   max_patch_size)) {
        return false;
    }

    auto& buffer_set = shared_patch_buffers_[display_index];
    if (!LvglJpgSequence::DecodeFrameToBuffer({state.animation.first_frame.data, state.animation.first_frame.size},
                                              state.animation.canvas_width,
                                              state.animation.canvas_height,
                                              buffer_set.front_full,
                                              buffer_set.full_size)) {
        return false;
    }
    std::memcpy(buffer_set.back_full, buffer_set.front_full, buffer_set.full_size);
    return true;
}

bool DisplayManager::ApplyPendingPatchSwitch(int64_t now_us) {
    if (pending_patch_switch_request_.kind == PendingPatchSwitchKind::kNone) {
        return true;
    }

    const PendingPatchSwitchRequest request = pending_patch_switch_request_;
    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG,
                 "display_diag: patch_switch_apply kind=%u primary_hi=%lu primary_lo=%lu secondary_hi=%lu secondary_lo=%lu queued_delay_us=%lu task=%s active_kind=%s",
                 static_cast<unsigned>(request.kind),
                 static_cast<unsigned long>(request.primary_signature >> 32),
                 static_cast<unsigned long>(request.primary_signature & 0xFFFFFFFFULL),
                 static_cast<unsigned long>(request.secondary_signature >> 32),
                 static_cast<unsigned long>(request.secondary_signature & 0xFFFFFFFFULL),
                 static_cast<unsigned long>(request.queued_at_us > 0 && now_us > request.queued_at_us
                                                ? static_cast<uint64_t>(now_us - request.queued_at_us)
                                                : 0ULL),
                 CurrentTaskName(),
                 CurrentActiveDisplayKindName());
    }

    ExitSharedMode();

    if (request.kind == PendingPatchSwitchKind::kSharedSame) {
        const JpgPatchAnimationState pending_state = pending_same_patch_state_;
        std::vector<size_t> entered_display_indices;
        entered_display_indices.reserve(displays_.size());

        auto& shared_buffer_set = shared_patch_buffers_[0];
        for (size_t i = 0; i < displays_.size(); ++i) {
            auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
            if (lcd == nullptr) {
                continue;
            }
            {
                DisplayLockGuard lock(lcd);
                if (!lcd->BindAnimationCanvasBuffer(shared_buffer_set.front_full,
                                                    shared_buffer_set.full_size,
                                                    pending_state.animation.canvas_width,
                                                    pending_state.animation.canvas_height)) {
                    ESP_LOGE(TAG, "Apply shared patch canvas bind failed: display=%u", static_cast<unsigned>(i));
                    for (size_t entered_index : entered_display_indices) {
                        auto* rollback_lcd = static_cast<LcdDisplay*>(displays_[entered_index]);
                        if (rollback_lcd != nullptr && rollback_lcd->IsInSharedMode()) {
                            rollback_lcd->ExitSharedMode();
                        }
                    }
                    ClearPendingPatchSwitch();
                    return false;
                }
            }
            lcd->EnterSharedMode(nullptr);
            entered_display_indices.push_back(i);
        }

        if (!dualeye::display::CanActivatePatchSwitch(entered_display_indices.size(), displays_.size())) {
            for (size_t entered_index : entered_display_indices) {
                auto* rollback_lcd = static_cast<LcdDisplay*>(displays_[entered_index]);
                if (rollback_lcd != nullptr && rollback_lcd->IsInSharedMode()) {
                    rollback_lcd->ExitSharedMode();
                }
            }
            ClearPendingPatchSwitch();
            return false;
        }

        shared_same_patch_state_ = pending_state;
        shared_same_patch_state_.last_frame_time_us = now_us;
        shared_jpg_patch_same_mode_ = true;
        shared_jpg_patch_dual_mode_ = false;
        SetActiveContent(ActiveDisplayKind::kSharedPatchSame, request.primary_signature);
        ClearPendingPatchSwitch();
        return true;
    }

    if (request.kind == PendingPatchSwitchKind::kSharedDual) {
        const JpgPatchAnimationState pending_left_state = pending_left_patch_state_;
        const JpgPatchAnimationState pending_right_state = pending_right_patch_state_;
        std::vector<size_t> entered_display_indices;
        entered_display_indices.reserve(std::min(displays_.size(), static_cast<size_t>(2)));

        for (size_t i = 0; i < displays_.size() && i < 2; ++i) {
            auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
            if (lcd == nullptr) {
                continue;
            }
            const auto& state = (i == 0) ? pending_left_state : pending_right_state;
            auto& buffer_set = shared_patch_buffers_[i];
            {
                DisplayLockGuard lock(lcd);
                if (!lcd->BindAnimationCanvasBuffer(buffer_set.front_full,
                                                    buffer_set.full_size,
                                                    state.animation.canvas_width,
                                                    state.animation.canvas_height)) {
                    ESP_LOGE(TAG, "Apply dual patch canvas bind failed: display=%u", static_cast<unsigned>(i));
                    for (size_t entered_index : entered_display_indices) {
                        auto* rollback_lcd = static_cast<LcdDisplay*>(displays_[entered_index]);
                        if (rollback_lcd != nullptr && rollback_lcd->IsInSharedMode()) {
                            rollback_lcd->ExitSharedMode();
                        }
                    }
                    ClearPendingPatchSwitch();
                    return false;
                }
            }
            lcd->EnterSharedMode(nullptr);
            entered_display_indices.push_back(i);
        }

        const size_t target_display_count = std::min(displays_.size(), static_cast<size_t>(2));
        if (!dualeye::display::CanActivatePatchSwitch(entered_display_indices.size(), target_display_count)) {
            for (size_t entered_index : entered_display_indices) {
                auto* rollback_lcd = static_cast<LcdDisplay*>(displays_[entered_index]);
                if (rollback_lcd != nullptr && rollback_lcd->IsInSharedMode()) {
                    rollback_lcd->ExitSharedMode();
                }
            }
            ClearPendingPatchSwitch();
            return false;
        }

        shared_left_patch_state_ = pending_left_state;
        shared_right_patch_state_ = pending_right_state;
        shared_left_patch_state_.last_frame_time_us = now_us;
        shared_right_patch_state_.last_frame_time_us = now_us;
        shared_jpg_patch_same_mode_ = false;
        shared_jpg_patch_dual_mode_ = true;
        SetActiveContent(ActiveDisplayKind::kSharedPatchDual, request.primary_signature, request.secondary_signature);
        ClearPendingPatchSwitch();
        return true;
    }

    ClearPendingPatchSwitch();
    return true;
}

bool DisplayManager::CommitPatchAreaToDisplay(size_t display_index, const JpgPatchRect& rect) {
    if (display_index >= displays_.size() || display_index >= shared_patch_buffers_.size()) {
        return false;
    }
    auto& buffer_set = shared_patch_buffers_[display_index];
    if (buffer_set.front_full == nullptr) {
        return false;
    }

    auto* lcd = static_cast<LcdDisplay*>(displays_[display_index]);
    if (lcd == nullptr) {
        return false;
    }
    lv_area_t area = {
        static_cast<lv_coord_t>(rect.x),
        static_cast<lv_coord_t>(rect.y),
        static_cast<lv_coord_t>(rect.x + rect.width - 1),
        static_cast<lv_coord_t>(rect.y + rect.height - 1),
    };
    lcd->InvalidateAnimationArea(area);
    return true;
}

bool DisplayManager::ApplyPatchFrameToDisplay(size_t display_index, const JpgPatchFrame& frame) {
    if (display_index >= shared_patch_buffers_.size()) {
        return false;
    }

    auto& buffer_set = shared_patch_buffers_[display_index];
    if (buffer_set.front_full == nullptr) {
        return false;
    }

    PerfTimer frame_timer;
    int64_t decode_us = 0;
    int64_t copy_us = 0;
    int64_t invalidate_us = 0;
    uint32_t sum_patch_pixels = 0;
    const size_t canvas_stride = static_cast<size_t>(buffer_set.width) * 2;
    for (const auto& patch : frame.patches) {
        if (!dualeye::display::IsPatchBufferRegionValid(buffer_set.width,
                                                        buffer_set.height,
                                                        buffer_set.full_size,
                                                        patch.rect.x,
                                                        patch.rect.y,
                                                        patch.rect.width,
                                                        patch.rect.height)) {
            ESP_LOGE(TAG,
                     "Patch destination out of range: display=%u canvas=%ux%u bytes=%u rect=%u,%u,%u,%u",
                     static_cast<unsigned>(display_index),
                     static_cast<unsigned>(buffer_set.width),
                     static_cast<unsigned>(buffer_set.height),
                     static_cast<unsigned>(buffer_set.full_size),
                     static_cast<unsigned>(patch.rect.x),
                     static_cast<unsigned>(patch.rect.y),
                     static_cast<unsigned>(patch.rect.width),
                     static_cast<unsigned>(patch.rect.height));
            return false;
        }
        const size_t dst_offset =
            static_cast<size_t>(patch.rect.y) * canvas_stride + static_cast<size_t>(patch.rect.x) * 2;
        sum_patch_pixels += GetRectPixelCount(patch.rect);
        uint64_t scatter_copy_us = 0;
        PerfTimer decode_timer;
        if (!LvglJpgSequence::DecodeFrameToBufferWithStride({patch.jpg.data, patch.jpg.size},
                                                            patch.rect.width,
                                                            patch.rect.height,
                                                            buffer_set.front_full + dst_offset,
                                                            buffer_set.full_size - dst_offset,
                                                            canvas_stride,
                                                            buffer_set.patch_scratch,
                                                            buffer_set.patch_scratch_size,
                                                            &scatter_copy_us)) {
            return false;
        }
        const uint64_t decode_elapsed_us = decode_timer.ElapsedUs();
        if (decode_elapsed_us > 0) {
            const uint64_t net_decode_us = decode_elapsed_us > scatter_copy_us ? (decode_elapsed_us - scatter_copy_us) : 0;
            decode_us += static_cast<int64_t>(net_decode_us);
            copy_us += static_cast<int64_t>(scatter_copy_us);
            if (net_decode_us > 0) {
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kJpgDecodePatchFrame, net_decode_us);
            }
        }

        PerfTimer invalidate_timer;
        if (!CommitPatchAreaToDisplay(display_index, patch.rect)) {
            return false;
        }
        invalidate_us += static_cast<int64_t>(invalidate_timer.ElapsedUs());
    }
    const uint64_t elapsed_us = frame_timer.ElapsedUs();
    const uint32_t canvas_pixels = GetPixelCount(buffer_set.width, buffer_set.height);
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kDualPatchFrame,
                                         elapsed_us,
                                         1,
                                         sum_patch_pixels);
        SystemInfo::AddDisplayPatchAreaSample(static_cast<uint32_t>(frame.patches.size()),
                                              sum_patch_pixels,
                                              sum_patch_pixels,
                                              false,
                                              canvas_pixels);
    }
    if (PerfDiagVerboseEnabled()) {
        const PatchScene scene = ClassifyPatchScene(sum_patch_pixels, canvas_pixels);
        const int64_t report_now_us = PerfNowUs();
        RecordPatchStageStats(g_dual_patch_stage_stats,
                              static_cast<int64_t>(elapsed_us),
                              decode_us,
                              copy_us,
                              invalidate_us,
                              sum_patch_pixels,
                              sum_patch_pixels,
                              canvas_pixels,
                              report_now_us);
        RecordPatchStageStats(g_dual_patch_scene_stats[static_cast<size_t>(scene)],
                              static_cast<int64_t>(elapsed_us),
                              decode_us,
                              copy_us,
                              invalidate_us,
                              sum_patch_pixels,
                              sum_patch_pixels,
                              canvas_pixels,
                              report_now_us);
        MaybeLogPatchStageStats("dual", g_dual_patch_stage_stats, report_now_us);
        MaybeLogPatchSceneStats("dual", PatchSceneName(scene), g_dual_patch_scene_stats[static_cast<size_t>(scene)], report_now_us);
    }
    RecordPatchFrameWindow(g_dual_patch_frame_window,
                           "dual",
                           static_cast<uint32_t>(display_index),
                           static_cast<uint32_t>(frame.patches.size()),
                           sum_patch_pixels,
                           canvas_pixels,
                           elapsed_us,
                           static_cast<uint64_t>(decode_us > 0 ? decode_us : 0),
                           static_cast<uint64_t>(copy_us > 0 ? copy_us : 0),
                           static_cast<uint64_t>(invalidate_us > 0 ? invalidate_us : 0));
    return true;
}

bool DisplayManager::ApplySharedPatchFrameToDisplays(const JpgPatchFrame& frame) {
    if (displays_.empty() || shared_patch_buffers_.empty()) {
        return false;
    }

    PerfTimer frame_timer;
    int64_t decode_us = 0;
    int64_t copy_us = 0;
    int64_t invalidate_us = 0;
    uint32_t sum_patch_pixels = 0;
    auto& primary_buffer_set = shared_patch_buffers_[0];
    if (primary_buffer_set.front_full == nullptr) {
        return false;
    }
    const size_t canvas_stride = static_cast<size_t>(primary_buffer_set.width) * 2;

    for (const auto& patch : frame.patches) {
        const size_t dst_offset =
            static_cast<size_t>(patch.rect.y) * canvas_stride + static_cast<size_t>(patch.rect.x) * 2;
        if (dst_offset >= primary_buffer_set.full_size) {
            ESP_LOGE(TAG, "Shared patch destination offset out of range");
            return false;
        }
        sum_patch_pixels += GetRectPixelCount(patch.rect);
        uint64_t scatter_copy_us = 0;
        PerfTimer decode_timer;
        if (!LvglJpgSequence::DecodeFrameToBufferWithStride({patch.jpg.data, patch.jpg.size},
                                                            patch.rect.width,
                                                            patch.rect.height,
                                                            primary_buffer_set.front_full + dst_offset,
                                                            primary_buffer_set.full_size - dst_offset,
                                                            canvas_stride,
                                                            primary_buffer_set.patch_scratch,
                                                            primary_buffer_set.patch_scratch_size,
                                                            &scatter_copy_us)) {
            return false;
        }
        const uint64_t decode_elapsed_us = decode_timer.ElapsedUs();
        if (decode_elapsed_us > 0) {
            const uint64_t net_decode_us = decode_elapsed_us > scatter_copy_us ? (decode_elapsed_us - scatter_copy_us) : 0;
            decode_us += static_cast<int64_t>(net_decode_us);
            copy_us += static_cast<int64_t>(scatter_copy_us);
            if (net_decode_us > 0) {
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kJpgDecodePatchFrame, net_decode_us);
            }
        }
    }

    for (const auto& patch : frame.patches) {
        for (size_t i = 0; i < displays_.size(); ++i) {
            PerfTimer invalidate_timer;
            if (!CommitPatchAreaToDisplay(i, patch.rect)) {
                return false;
            }
            invalidate_us += static_cast<int64_t>(invalidate_timer.ElapsedUs());
        }
    }
    const uint64_t elapsed_us = frame_timer.ElapsedUs();
    const uint32_t canvas_pixels = GetPixelCount(primary_buffer_set.width, primary_buffer_set.height);
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kSharedPatchFrame,
                                         elapsed_us,
                                         1,
                                         static_cast<uint64_t>(sum_patch_pixels) * static_cast<uint64_t>(displays_.size()));
        SystemInfo::AddDisplayPatchAreaSample(static_cast<uint32_t>(frame.patches.size()),
                                              sum_patch_pixels,
                                              sum_patch_pixels,
                                              false,
                                              canvas_pixels);
    }
    if (PerfDiagVerboseEnabled()) {
        const PatchScene scene = ClassifyPatchScene(sum_patch_pixels, canvas_pixels);
        const int64_t report_now_us = PerfNowUs();
        RecordPatchStageStats(g_shared_patch_stage_stats,
                              static_cast<int64_t>(elapsed_us),
                              decode_us,
                              copy_us,
                              invalidate_us,
                              sum_patch_pixels,
                              sum_patch_pixels,
                              canvas_pixels,
                              report_now_us);
        RecordPatchStageStats(g_shared_patch_scene_stats[static_cast<size_t>(scene)],
                              static_cast<int64_t>(elapsed_us),
                              decode_us,
                              copy_us,
                              invalidate_us,
                              sum_patch_pixels,
                              sum_patch_pixels,
                              canvas_pixels,
                              report_now_us);
        MaybeLogPatchStageStats("shared", g_shared_patch_stage_stats, report_now_us);
        MaybeLogPatchSceneStats("shared", PatchSceneName(scene), g_shared_patch_scene_stats[static_cast<size_t>(scene)], report_now_us);
    }
    RecordPatchFrameWindow(g_shared_patch_frame_window,
                           "shared",
                           0,
                           static_cast<uint32_t>(frame.patches.size()),
                           sum_patch_pixels,
                           canvas_pixels,
                           elapsed_us,
                           static_cast<uint64_t>(decode_us > 0 ? decode_us : 0),
                           static_cast<uint64_t>(copy_us > 0 ? copy_us : 0),
                           static_cast<uint64_t>(invalidate_us > 0 ? invalidate_us : 0));
    return true;
}

bool DisplayManager::AdvancePatchAnimationState(JpgPatchAnimationState& state, int64_t now_us) {
    if (!state.valid || state.completed || state.animation.frames.empty()) {
        return false;
    }
    if (!ConsumeFrameInterval(state.last_frame_time_us, state.frame_interval_us, now_us)) {
        return false;
    }
    if (state.current_frame >= state.animation.frames.size()) {
        state.current_frame = 0;
    }
    return true;
}

bool DisplayManager::StepPatchAnimationFrame(JpgPatchAnimationState& state, size_t display_index, int64_t now_us) {
    if (!AdvancePatchAnimationState(state, now_us)) {
        return false;
    }

    const auto frame_index = state.current_frame;
    if (!ApplyPatchFrameToDisplay(display_index, state.animation.frames[frame_index])) {
        ESP_LOGE(TAG, "Apply patch frame failed: display=%u frame=%u",
                 static_cast<unsigned>(display_index),
                 static_cast<unsigned>(frame_index));
        state.valid = false;
        return false;
    }

    state.current_frame++;
    if (state.current_frame >= state.animation.frames.size()) {
        if (state.loop_infinite || state.remaining_loops > 1) {
            if (!state.loop_infinite) {
                state.remaining_loops--;
            }
            state.current_frame = 0;
            auto& buffer_set = shared_patch_buffers_[display_index];
            if (buffer_set.front_full != nullptr && buffer_set.back_full != nullptr && buffer_set.full_size != 0) {
                // Keep the decoded first frame in back_full so loop restart can avoid a full JPG decode.
                std::memcpy(buffer_set.front_full, buffer_set.back_full, buffer_set.full_size);
            } else {
                SystemInfo::DisplayPerfScope decode_scope(DisplayPerfMetric::kJpgDecodePatchLoopRestore);
                if (!LvglJpgSequence::DecodeFrameToBuffer({state.animation.first_frame.data, state.animation.first_frame.size},
                                                          state.animation.canvas_width,
                                                          state.animation.canvas_height,
                                                          buffer_set.front_full,
                                                          buffer_set.full_size)) {
                    ESP_LOGE(TAG, "Restore patch first frame failed: display=%u", static_cast<unsigned>(display_index));
                    state.valid = false;
                    return false;
                }
                if (buffer_set.back_full != nullptr) {
                    std::memcpy(buffer_set.back_full, buffer_set.front_full, buffer_set.full_size);
                }
            }
            auto* lcd = static_cast<LcdDisplay*>(displays_[display_index]);
            if (lcd != nullptr) {
                lv_area_t full_area = {0, 0,
                                       static_cast<lv_coord_t>(state.animation.canvas_width - 1),
                                       static_cast<lv_coord_t>(state.animation.canvas_height - 1)};
                lcd->InvalidateAnimationArea(full_area);
            }
        } else {
            state.current_frame = state.animation.frames.size();
            state.completed = true;
        }
    }
    return true;
}

void DisplayManager::ExitSharedJpgPatchMode() {
    if (!shared_jpg_patch_same_mode_ && !shared_jpg_patch_dual_mode_) {
        return;
    }

    for (auto* display : displays_) {
        auto* lcd = static_cast<LcdDisplay*>(display);
        if (lcd && lcd->IsInSharedMode()) {
            lcd->ExitSharedMode();
        }
    }

    shared_jpg_patch_same_mode_ = false;
    shared_jpg_patch_dual_mode_ = false;
    ResetJpgPatchAnimationState(shared_same_patch_state_);
    ResetJpgPatchAnimationState(shared_left_patch_state_);
    ResetJpgPatchAnimationState(shared_right_patch_state_);
}

#if !defined(XIAOZHI_DISABLE_GIF_AVI)
void DisplayManager::RebuildSharedFrameViews() {
    shared_dual_split_mode_ = false;
    shared_frame_views_.clear();
    shared_frame_x_offsets_.clear();

    if (!shared_avi_ || displays_.empty()) {
        return;
    }

    const lv_img_dsc_t* base = shared_avi_->image_dsc();
    if (!base) {
        return;
    }

    if (displays_.size() < 2) {
        return;
    }

    const uint32_t frame_w = base->header.w;
    const uint32_t frame_h = base->header.h;
    if (frame_w == 0 || frame_h == 0) {
        return;
    }

    // 当前共享 AVI 固定为 RGB565。
    constexpr uint32_t kBytesPerPixel = 2;
    uint32_t full_stride = base->header.stride;
    if (full_stride == 0) {
        full_stride = frame_w * kBytesPerPixel;
    }

    uint32_t x_cursor = 0;
    for (size_t i = 0; i < displays_.size(); ++i) {
        auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
        if (!lcd) {
            return;
        }
        const uint32_t disp_w = static_cast<uint32_t>(lcd->width());
        const uint32_t disp_h = static_cast<uint32_t>(lcd->height());
        if (disp_w == 0 || disp_h == 0 || disp_h > frame_h || (x_cursor + disp_w) > frame_w) {
            ESP_LOGD(TAG, "Shared split mode disabled: frame=%ux%u, display[%d]=%ux%u, x_cursor=%u",
                     frame_w, frame_h, static_cast<int>(i), disp_w, disp_h, x_cursor);
            return;
        }
        x_cursor += disp_w;
    }

    shared_frame_views_.reserve(displays_.size());
    shared_frame_x_offsets_.reserve(displays_.size());

    x_cursor = 0;
    for (size_t i = 0; i < displays_.size(); ++i) {
        auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
        const uint32_t disp_w = static_cast<uint32_t>(lcd->width());
        const uint32_t disp_h = static_cast<uint32_t>(lcd->height());

        lv_img_dsc_t view = *base;
        view.header.w = disp_w;
        view.header.h = disp_h;
        view.header.stride = full_stride;
        view.data_size = full_stride * disp_h;

        shared_frame_views_.push_back(view);
        shared_frame_x_offsets_.push_back(x_cursor * kBytesPerPixel);
        x_cursor += disp_w;
    }

    shared_dual_split_mode_ = true;
    ESP_LOGI(TAG, "Shared split mode enabled: frame=%ux%u, displays=%d",
             frame_w, frame_h, static_cast<int>(displays_.size()));
}

const lv_img_dsc_t* DisplayManager::GetDisplaySharedFrame(size_t display_index, const lv_img_dsc_t* base_frame) {
    if (!base_frame) {
        return nullptr;
    }

    if (!shared_dual_split_mode_ || display_index >= shared_frame_views_.size()) {
        return base_frame;
    }

    if (!base_frame->data) {
        return &shared_frame_views_[display_index];
    }

    auto* view = &shared_frame_views_[display_index];
    view->data = static_cast<const uint8_t*>(base_frame->data) + shared_frame_x_offsets_[display_index];
    return view;
}
#endif

// 应用到所有屏幕
void DisplayManager::SetEmotion(const char* emotion) {
    DisplayLockGuard manager_lock(this);
    ScopedDisplayTransitionTrace trace("SetEmotion");
    ScopedUnifiedTimerPause timer_pause(unified_timer_);

    if (emotion == nullptr || emotion[0] == '\0') {
        trace.SetStage("empty_emotion");
        return;
    }

    if (TrySetSharedEmotion(emotion)) {
        trace.SetStage("shared_emotion_applied");
        return;
    }

    ClearPendingPatchSwitch();

    // 如果当前处于共享模式，先退出
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    if (shared_avi_ || shared_left_avi_ || shared_right_avi_ || shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
        shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#else
    if (shared_jpg_same_mode_ || shared_jpg_dual_mode_ || shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#endif
        ESP_LOGD(TAG, "Exiting shared mode");
        ExitSharedMode();
    }

    if (ActiveContentMatches(ActiveDisplayKind::kDirectEmotion, emotion)) {
        trace.SetStage("direct_emotion_unchanged");
        return;
    }

    ESP_LOGD(TAG, "Setting emotion on all displays: %s", emotion);
    for (auto display : displays_) {
        if (display) {
            display->SetEmotion(emotion);
        }
    }

    SetActiveContent(ActiveDisplayKind::kDirectEmotion, emotion);
    trace.SetStage("direct_emotion_applied");
}

void DisplayManager::SetSharedEmotion(const char* emotion) {
    DisplayLockGuard manager_lock(this);
    ScopedDisplayTransitionTrace trace("SetSharedEmotion");
    ScopedUnifiedTimerPause timer_pause(unified_timer_);
    DisplayManager::SetSharedEmotionStatic(emotion);
    trace.SetStage("shared_emotion_static_done");
}

void DisplayManager::SetSharedJpgSequence(const JpgSequenceDescriptor& sequence) {
    DisplayLockGuard manager_lock(this);
    ScopedDisplayTransitionTrace trace("SetSharedJpgSequence");
    ScopedUnifiedTimerPause timer_pause(unified_timer_);
    DisplayManager::SetSharedJpgSequenceStatic(sequence);
    trace.SetStage("shared_jpg_sequence_done");
}

void DisplayManager::SetDualJpgSequence(const JpgSequenceDescriptor& left, const JpgSequenceDescriptor& right) {
    DisplayLockGuard manager_lock(this);
    ScopedDisplayTransitionTrace trace("SetDualJpgSequence");
    ScopedUnifiedTimerPause timer_pause(unified_timer_);
    DisplayManager::SetDualJpgSequenceStatic(left, right);
    trace.SetStage("dual_jpg_sequence_done");
}

void DisplayManager::SetSharedJpgPatchAnimation(const JpgPatchAnimationDescriptor& animation) {
    DisplayLockGuard manager_lock(this);
    ScopedDisplayTransitionTrace trace("SetSharedJpgPatchAnimation");
    ScopedUnifiedTimerPause timer_pause(unified_timer_);
    DisplayManager::SetSharedJpgPatchAnimationStatic(animation);
    trace.SetStage("shared_patch_animation_done");
}

void DisplayManager::SetDualJpgPatchAnimation(const JpgPatchAnimationDescriptor& left,
                                              const JpgPatchAnimationDescriptor& right) {
    DisplayLockGuard manager_lock(this);
    ScopedDisplayTransitionTrace trace("SetDualJpgPatchAnimation");
    ScopedUnifiedTimerPause timer_pause(unified_timer_);
    DisplayManager::SetDualJpgPatchAnimationStatic(left, right);
    trace.SetStage("dual_patch_animation_done");
}

void DisplayManager::SetSharedJpgSequenceStatic(const JpgSequenceDescriptor& sequence) {
    if (sequence.frames.empty()) {
        ESP_LOGW(TAG, "SetSharedJpgSequenceStatic called with empty sequence");
        return;
    }

    ClearPendingPatchSwitch();

    const uint64_t sequence_signature = ComputeSequenceSignature(sequence);
    if (ActiveContentMatches(ActiveDisplayKind::kSharedJpgSame, sequence_signature)) {
        return;
    }

#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    if (shared_avi_ || shared_left_avi_ || shared_right_avi_ ||
        shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
        shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#else
    if (shared_jpg_same_mode_ || shared_jpg_dual_mode_ || shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#endif
        ExitSharedMode();
    }

    if (!PrepareJpgSequenceState(shared_same_jpg_state_, sequence)) {
        ESP_LOGE(TAG, "Prepare shared JPG sequence failed");
        return;
    }

    shared_jpg_same_mode_ = true;
    shared_jpg_dual_mode_ = false;
    const int64_t now = esp_timer_get_time();
    shared_same_jpg_state_.last_frame_time_us = now;
    if (!DecodeSharedJpgFrame(shared_same_jpg_state_, now)) {
        ESP_LOGE(TAG, "Initial shared JPG decode failed");
        ExitSharedJpgMode();
        return;
    }

    for (size_t i = 0; i < displays_.size(); ++i) {
        auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
        if (lcd != nullptr) {
            lcd->EnterSharedMode(GetDisplayJpgFrame(i));
        }
    }

    SetActiveContent(ActiveDisplayKind::kSharedJpgSame, sequence_signature);
}

void DisplayManager::SetDualJpgSequenceStatic(const JpgSequenceDescriptor& left, const JpgSequenceDescriptor& right) {
    if (left.frames.empty() || right.frames.empty()) {
        ESP_LOGW(TAG, "SetDualJpgSequenceStatic requires both left and right sequences");
        return;
    }
    if (displays_.size() < 2) {
        ESP_LOGW(TAG, "Dual JPG sequence requires at least two displays");
        return;
    }

    ClearPendingPatchSwitch();

    const uint64_t left_signature = ComputeSequenceSignature(left);
    const uint64_t right_signature = ComputeSequenceSignature(right);
    if (ActiveContentMatches(ActiveDisplayKind::kSharedJpgDual, left_signature, right_signature)) {
        return;
    }

#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    if (shared_avi_ || shared_left_avi_ || shared_right_avi_ ||
        shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
        shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#else
    if (shared_jpg_same_mode_ || shared_jpg_dual_mode_ || shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#endif
        ExitSharedMode();
    }

    if (!PrepareJpgSequenceState(shared_left_jpg_state_, left) ||
        !PrepareJpgSequenceState(shared_right_jpg_state_, right)) {
        ESP_LOGE(TAG, "Prepare dual JPG sequence failed");
        ExitSharedJpgMode();
        return;
    }

    shared_jpg_same_mode_ = false;
    shared_jpg_dual_mode_ = true;
    const int64_t now = esp_timer_get_time();
    shared_left_jpg_state_.last_frame_time_us = now;
    shared_right_jpg_state_.last_frame_time_us = now;
    if (!DecodeDualJpgFrame(shared_left_jpg_state_, 0, now) ||
        !DecodeDualJpgFrame(shared_right_jpg_state_, 1, now)) {
        ESP_LOGE(TAG, "Initial dual JPG decode failed");
        ExitSharedJpgMode();
        return;
    }

    auto* left_lcd = static_cast<LcdDisplay*>(displays_[0]);
    auto* right_lcd = static_cast<LcdDisplay*>(displays_[1]);
    if (left_lcd != nullptr) {
        left_lcd->EnterSharedMode(GetDisplayJpgFrame(0));
    }
    if (right_lcd != nullptr) {
        right_lcd->EnterSharedMode(GetDisplayJpgFrame(1));
    }

    SetActiveContent(ActiveDisplayKind::kSharedJpgDual, left_signature, right_signature);
}

void DisplayManager::SetSharedJpgPatchAnimationStatic(const JpgPatchAnimationDescriptor& animation) {
    const uint64_t animation_signature = ComputePatchAnimationSignature(animation);
    if (ActiveContentMatches(ActiveDisplayKind::kSharedPatchSame, animation_signature)) {
        return;
    }
    if (PendingPatchSwitchMatches(PendingPatchSwitchKind::kSharedSame, animation_signature)) {
        return;
    }
    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG,
                 "display_diag: patch_mode_switch mode=shared frames=%lu patches=%lu canvas=%ux%u fps=%lu loops=%ld first_frame=%p first_size=%lu active_kind=%s task=%s",
                 static_cast<unsigned long>(animation.frames.size()),
                 static_cast<unsigned long>(CountAnimationPatches(animation)),
                 static_cast<unsigned>(animation.canvas_width),
                 static_cast<unsigned>(animation.canvas_height),
                 static_cast<unsigned long>(animation.fps),
                 static_cast<long>(animation.loop_count),
                 animation.first_frame.data,
                 static_cast<unsigned long>(animation.first_frame.size),
                 CurrentActiveDisplayKindName(),
                 CurrentTaskName());
    }

    ClearPendingPatchSwitch();

    if (!PrepareJpgPatchAnimationState(pending_same_patch_state_, animation)) {
        ESP_LOGE(TAG, "Prepare shared JPG patch animation failed");
        return;
    }

    if (!PreparePatchAnimationDisplay(0, pending_same_patch_state_)) {
        ClearPendingPatchSwitch();
        return;
    }
    pending_patch_switch_request_.kind = PendingPatchSwitchKind::kSharedSame;
    pending_patch_switch_request_.primary_signature = animation_signature;
    pending_patch_switch_request_.secondary_signature = 0;
    pending_patch_switch_request_.queued_at_us = esp_timer_get_time();
    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG,
                 "display_diag: patch_switch_queued kind=shared primary_hi=%lu primary_lo=%lu task=%s active_kind=%s",
                 static_cast<unsigned long>(animation_signature >> 32),
                 static_cast<unsigned long>(animation_signature & 0xFFFFFFFFULL),
                 CurrentTaskName(),
                 CurrentActiveDisplayKindName());
    }
}

void DisplayManager::SetDualJpgPatchAnimationStatic(const JpgPatchAnimationDescriptor& left,
                                                    const JpgPatchAnimationDescriptor& right) {
    if (displays_.size() < 2) {
        ESP_LOGW(TAG, "Dual JPG patch animation requires at least two displays");
        return;
    }

    const uint64_t left_signature = ComputePatchAnimationSignature(left);
    const uint64_t right_signature = ComputePatchAnimationSignature(right);
    if (ActiveContentMatches(ActiveDisplayKind::kSharedPatchDual, left_signature, right_signature)) {
        return;
    }
    if (PendingPatchSwitchMatches(PendingPatchSwitchKind::kSharedDual, left_signature, right_signature)) {
        return;
    }
    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG,
                 "display_diag: patch_mode_switch mode=dual left_frames=%lu left_patches=%lu left_canvas=%ux%u left_fps=%lu right_frames=%lu right_patches=%lu right_canvas=%ux%u right_fps=%lu left_first=%p right_first=%p active_kind=%s task=%s",
                 static_cast<unsigned long>(left.frames.size()),
                 static_cast<unsigned long>(CountAnimationPatches(left)),
                 static_cast<unsigned>(left.canvas_width),
                 static_cast<unsigned>(left.canvas_height),
                 static_cast<unsigned long>(left.fps),
                 static_cast<unsigned long>(right.frames.size()),
                 static_cast<unsigned long>(CountAnimationPatches(right)),
                 static_cast<unsigned>(right.canvas_width),
                 static_cast<unsigned>(right.canvas_height),
                 static_cast<unsigned long>(right.fps),
                 left.first_frame.data,
                 right.first_frame.data,
                 CurrentActiveDisplayKindName(),
                 CurrentTaskName());
    }

    ClearPendingPatchSwitch();

    if (!PrepareJpgPatchAnimationState(pending_left_patch_state_, left) ||
        !PrepareJpgPatchAnimationState(pending_right_patch_state_, right)) {
        ClearPendingPatchSwitch();
        return;
    }

    if (!PreparePatchAnimationDisplay(0, pending_left_patch_state_) ||
        !PreparePatchAnimationDisplay(1, pending_right_patch_state_)) {
        ClearPendingPatchSwitch();
        return;
    }
    pending_patch_switch_request_.kind = PendingPatchSwitchKind::kSharedDual;
    pending_patch_switch_request_.primary_signature = left_signature;
    pending_patch_switch_request_.secondary_signature = right_signature;
    pending_patch_switch_request_.queued_at_us = esp_timer_get_time();
    if (PerfDiagVerboseEnabled()) {
        ESP_LOGI(TAG,
                 "display_diag: patch_switch_queued kind=dual primary_hi=%lu primary_lo=%lu secondary_hi=%lu secondary_lo=%lu task=%s active_kind=%s",
                 static_cast<unsigned long>(left_signature >> 32),
                 static_cast<unsigned long>(left_signature & 0xFFFFFFFFULL),
                 static_cast<unsigned long>(right_signature >> 32),
                 static_cast<unsigned long>(right_signature & 0xFFFFFFFFULL),
                 CurrentTaskName(),
                 CurrentActiveDisplayKindName());
    }
}

bool DisplayManager::TrySetSharedEmotion(const char* emotion) {
    if (emotion == nullptr || emotion[0] == '\0') {
        return false;
    }

    std::string left_emotion;
    std::string right_emotion;
    ResolveDualEmotionNames(emotion, left_emotion, right_emotion);
    const std::string dual_key = left_emotion + "|" + right_emotion;

    // 获取表情图像（从主题的 emoji 集合中）
    Theme* theme = GetPrimaryDisplay() ? GetPrimaryDisplay()->GetTheme() : nullptr;
    if (!theme) {
        ESP_LOGE(TAG, "No theme available");
        return false;
    }
    auto emoji_collection = static_cast<LvglTheme*>(theme)->emoji_collection();
    auto patch_collection = static_cast<LvglTheme*>(theme)->jpg_patch_animation_collection();
    if (!emoji_collection) {
        ESP_LOGW(TAG, "No emoji collection");
    }

    if (patch_collection) {
        const auto* left_patch = patch_collection->GetAnimation(left_emotion.c_str());
        const auto* right_patch = patch_collection->GetAnimation(right_emotion.c_str());
        if (displays_.size() >= 2 && left_patch && right_patch) {
            if (PerfDiagVerboseEnabled()) {
                ESP_LOGI(TAG,
                         "display_diag: shared_emotion_route emotion=%s left=%s right=%s route=patch_dual task=%s active_kind=%s",
                         emotion,
                         left_emotion.c_str(),
                         right_emotion.c_str(),
                         CurrentTaskName(),
                         CurrentActiveDisplayKindName());
            }
            const uint64_t left_signature = ComputePatchAnimationSignature(*left_patch);
            const uint64_t right_signature = ComputePatchAnimationSignature(*right_patch);
            if (ActiveContentMatches(ActiveDisplayKind::kSharedPatchDual, left_signature, right_signature)) {
                return true;
            }
            SetDualJpgPatchAnimationStatic(*left_patch, *right_patch);
            return shared_jpg_patch_dual_mode_ ||
                   PendingPatchSwitchMatches(PendingPatchSwitchKind::kSharedDual, left_signature, right_signature);
        }

        const auto* shared_patch = patch_collection->GetAnimation(emotion);
        if (shared_patch) {
            if (PerfDiagVerboseEnabled()) {
                ESP_LOGI(TAG,
                         "display_diag: shared_emotion_route emotion=%s route=patch_same task=%s active_kind=%s",
                         emotion,
                         CurrentTaskName(),
                         CurrentActiveDisplayKindName());
            }
            const uint64_t patch_signature = ComputePatchAnimationSignature(*shared_patch);
            if (ActiveContentMatches(ActiveDisplayKind::kSharedPatchSame, patch_signature)) {
                return true;
            }
            SetSharedJpgPatchAnimationStatic(*shared_patch);
            return shared_jpg_patch_same_mode_ ||
                   PendingPatchSwitchMatches(PendingPatchSwitchKind::kSharedSame, patch_signature);
        }
    }

    if (!emoji_collection) {
        ESP_LOGE(TAG, "No emoji collection and no JPG patch animation collection");
        return false;
    }

#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    // 优先尝试左右异显：<base>_left 与 <base>_right
    const LvglImage* left_img = emoji_collection->GetEmojiImage(left_emotion.c_str());
    const LvglImage* right_img = emoji_collection->GetEmojiImage(right_emotion.c_str());
    const bool can_use_dual_independent =
        displays_.size() >= 2 &&
        left_img && left_img->IsAvi() &&
        right_img && right_img->IsAvi();

    if (can_use_dual_independent) {
        ClearPendingPatchSwitch();
        if (ActiveContentMatches(ActiveDisplayKind::kSharedAviDual, dual_key.c_str())) {
            return true;
        }

        // 如果当前处于共享模式，先退出
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
        if (shared_avi_ || shared_left_avi_ || shared_right_avi_ ||
            shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
            shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#else
        if (shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
            shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#endif
            ExitSharedMode();
        }

        shared_left_avi_ = std::make_unique<LvglAvi>(left_img->image_dsc(), 0);
        shared_right_avi_ = std::make_unique<LvglAvi>(right_img->image_dsc(), 0);
        if (!shared_left_avi_ || !shared_left_avi_->IsLoaded() ||
            !shared_right_avi_ || !shared_right_avi_->IsLoaded()) {
            ESP_LOGE(TAG, "Failed to load dual AVI pair: left=%s right=%s",
                     left_emotion.c_str(), right_emotion.c_str());
            shared_left_avi_.reset();
            shared_right_avi_.reset();
            return false;
        }

        shared_dual_independent_mode_ = true;
        shared_dual_split_mode_ = false;
        shared_frame_views_.clear();
        shared_frame_x_offsets_.clear();
        shared_emotion_ = dual_key;
        shared_avi_users_ = 0;

        // 双解码器由同一时钟驱动，确保两屏帧号一致。
        shared_left_avi_->Start();
        shared_right_avi_->Start();
        const int64_t now = esp_timer_get_time();
        shared_left_avi_->SyncClock(now);
        shared_right_avi_->SyncClock(now);

        const lv_img_dsc_t* left_frame = shared_left_avi_->image_dsc();
        const lv_img_dsc_t* right_frame = shared_right_avi_->image_dsc();
        for (size_t i = 0; i < displays_.size(); ++i) {
            auto* display = displays_[i];
            LcdDisplay* lcd = static_cast<LcdDisplay*>(display);
            if (!lcd) {
                continue;
            }
            const lv_img_dsc_t* frame = (i == 0) ? left_frame : right_frame;
            lcd->EnterSharedMode(frame);
            shared_avi_users_++;
        }

        ESP_LOGD(TAG, "Dual shared emotion started: left=%s right=%s users=%d",
                 left_emotion.c_str(), right_emotion.c_str(), shared_avi_users_);
        SetActiveContent(ActiveDisplayKind::kSharedAviDual, dual_key.c_str());
        return true;
    }

    const LvglImage* img = emoji_collection->GetEmojiImage(emotion);
    if (!img || !img->IsAvi()) {
        ESP_LOGW(TAG, "Emotion %s is not an AVI, cannot use shared mode", emotion);
        return false;
    }

    ClearPendingPatchSwitch();

    if (ActiveContentMatches(ActiveDisplayKind::kSharedAviSame, emotion)) {
        return true;
    }

    // 如果当前处于共享模式，先退出
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    if (shared_avi_ || shared_left_avi_ || shared_right_avi_ ||
        shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
        shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#else
    if (shared_jpg_same_mode_ || shared_jpg_dual_mode_ ||
        shared_jpg_patch_same_mode_ || shared_jpg_patch_dual_mode_) {
#endif
        ExitSharedMode();
    }

    // 创建共享 AVI 控制器
    shared_avi_ = std::make_unique<LvglAvi>(img->image_dsc(), 0);  // 无限循环
    if (!shared_avi_ || !shared_avi_->IsLoaded()) {
        ESP_LOGE(TAG, "Failed to load shared AVI for emotion %s", emotion);
        shared_avi_.reset();
        return false;
    }

    shared_emotion_ = emotion;
    shared_avi_users_ = 0;
    shared_dual_independent_mode_ = false;
    shared_dual_split_mode_ = false;
    shared_frame_views_.clear();
    shared_frame_x_offsets_.clear();

    // 启动播放并先解码首帧，再分发给各屏幕。
    shared_avi_->Start();
    RebuildSharedFrameViews();
    const lv_img_dsc_t* frame = shared_avi_->image_dsc();

    // 通知所有屏幕进入共享模式
    for (size_t i = 0; i < displays_.size(); ++i) {
        auto* display = displays_[i];
        LcdDisplay* lcd = static_cast<LcdDisplay*>(display);  // 确保所有 display 实际是 LcdDisplay
        if (lcd) {
            lcd->EnterSharedMode(GetDisplaySharedFrame(i, frame));
            shared_avi_users_++;
        }
    }

    ESP_LOGD(TAG, "Shared emotion %s started, users: %d", emotion, shared_avi_users_);
    SetActiveContent(ActiveDisplayKind::kSharedAviSame, emotion);
    return true;
#else
    ESP_LOGW(TAG, "Emotion %s has no JPG patch animation and AVI runtime is disabled", emotion);
    return false;
#endif
}

void DisplayManager::SetSharedEmotionStatic(const char* emotion) {
    (void)TrySetSharedEmotion(emotion);
}

void DisplayManager::ExitSharedMode() {
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    if (!shared_avi_ && !shared_left_avi_ && !shared_right_avi_ &&
        !shared_jpg_same_mode_ && !shared_jpg_dual_mode_ &&
        !shared_jpg_patch_same_mode_ && !shared_jpg_patch_dual_mode_) {
#else
    if (!shared_jpg_same_mode_ && !shared_jpg_dual_mode_ &&
        !shared_jpg_patch_same_mode_ && !shared_jpg_patch_dual_mode_) {
#endif
        return;
    }

    // 通知所有正在使用共享的屏幕退出
    for (auto* display : displays_) {
        LcdDisplay* lcd = static_cast<LcdDisplay*>(display);
        if (lcd && lcd->IsInSharedMode()) {
            lcd->ExitSharedMode();
        }
    }

#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    shared_avi_.reset();
    shared_left_avi_.reset();
    shared_right_avi_.reset();
    shared_avi_users_ = 0;
    shared_emotion_.clear();
    shared_dual_independent_mode_ = false;
    shared_dual_split_mode_ = false;
    shared_frame_views_.clear();
    shared_frame_x_offsets_.clear();
#endif
    ExitSharedJpgMode();
    ExitSharedJpgPatchMode();
    ClearActiveContent();
    if (PerfDiagVerboseEnabled() || g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed) > 0) {
        ESP_LOGI(TAG,
                 "display_diag: shared_mode_exit task=%s core=%d timer_depth=%lu transition_depth=%lu",
                 CurrentTaskName(),
                 CurrentCoreId(),
                 static_cast<unsigned long>(g_display_diag_runtime.timer_depth.load(std::memory_order_relaxed)),
                 static_cast<unsigned long>(g_display_diag_runtime.transition_depth.load(std::memory_order_relaxed)));
    }
    ESP_LOGD(TAG, "Exited shared mode");
}


void DisplayManager::SetPowerSaveMode(bool on) {
    for (auto display : displays_) {
        if (display) display->SetPowerSaveMode(on);
    }
}

void DisplayManager::SetPanelPower(bool on) {
    if (!on && unified_timer_ != nullptr) {
        lv_timer_pause(unified_timer_);
    }

    for (auto* display : displays_) {
        if (!display) {
            continue;
        }
        // This board manager only owns LcdDisplay instances.
        auto* lcd = static_cast<LcdDisplay*>(display);
        if (lcd) {
            lcd->SetPanelPower(on);
        }
    }

    if (on && unified_timer_ != nullptr) {
        lv_timer_resume(unified_timer_);
    }
}

bool DisplayManager::PrepareForLightSleep(uint32_t timeout_ms) {
    if (unified_timer_ != nullptr) {
        lv_timer_pause(unified_timer_);
    }

    bool all_idle = true;
    for (auto* display : displays_) {
        if (!display) {
            continue;
        }
        auto* lcd = static_cast<SpiLcdDisplayExtended*>(display);
        if (lcd == nullptr) {
            continue;
        }
        if (!lcd->BlockFlushAndWaitIdle(timeout_ms)) {
            all_idle = false;
        }
    }
    return all_idle;
}

void DisplayManager::RestoreAfterLightSleep() {
    for (auto* display : displays_) {
        if (!display) {
            continue;
        }
        auto* lcd = static_cast<SpiLcdDisplayExtended*>(display);
        if (lcd == nullptr) {
            continue;
        }
        lcd->ResumeFlush();
    }

    if (unified_timer_ != nullptr) {
        lv_timer_resume(unified_timer_);
    }
}

void DisplayManager::SetChatMessage(const char* role, const char* content) {
    for (auto display : displays_) {
        if (display) display->SetChatMessage(role, content);
    }
}

void DisplayManager::SetTheme(Theme* theme) {
    for (auto display : displays_) {
        if (display) display->SetTheme(theme);
    }
    ClearActiveContent();
}

Theme* DisplayManager::GetTheme() {
    if (primary_display_) {
        return primary_display_->GetTheme();
    }
    return nullptr;
}

void DisplayManager::SetStatus(const char* status) {
    for (auto display : displays_) {
        if (display) display->SetStatus(status);
    }
}
void DisplayManager::ShowNotification(const char* message, int duration_ms) {
    for (auto display : displays_) {
        if (display) {
            display->ShowNotification(message, duration_ms);
        }
    }
}

void DisplayManager::ShowNotification(const std::string& notification, int duration_ms) {
    for (auto display : displays_) {
        if (display) {
            display->ShowNotification(notification, duration_ms);
        }
    }
}

void DisplayManager::UpdateStatusBar(bool update_all) {
    for (auto display : displays_) {
        if (display) {
            display->UpdateStatusBar(update_all);
        }
    }
}

bool DisplayManager::Lock(int timeout_ms) {
    EnsureStateMutex();
    if (state_mutex_ == nullptr) {
        return false;
    }

    const TickType_t wait_ticks = (timeout_ms <= 0) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(state_mutex_, wait_ticks) == pdTRUE;
}

void DisplayManager::Unlock() {
    if (state_mutex_ != nullptr) {
        (void)xSemaphoreGiveRecursive(state_mutex_);
    }
}

void DisplayManager::InitUnifiedTimer() {
    ESP_LOGI(TAG, "Initializing unified timer for shared animation updates");
    unified_timer_ = lv_timer_create(timer_cb, 50, this);
    if (unified_timer_) {
        lv_timer_ready(unified_timer_);
        ESP_LOGI(TAG, "Unified timer created successfully");
    } else {
        ESP_LOGE(TAG, "Failed to create unified timer");
    }
}

void DisplayManager::timer_cb(lv_timer_t* timer) {
    DisplayManager* manager = static_cast<DisplayManager*>(lv_timer_get_user_data(timer));
    if (manager) {
        manager->onTimer();
    }
}

void DisplayManager::onTimer() {
    DisplayLockGuard manager_lock(this);
    ScopedUnifiedTimerTrace trace;
    const int64_t now = esp_timer_get_time();

    if (pending_patch_switch_request_.kind != PendingPatchSwitchKind::kNone) {
        trace.SetBranch("patch_switch_apply");
        if (!ApplyPendingPatchSwitch(now)) {
            ESP_LOGE(TAG, "Apply pending patch switch failed");
            return;
        }
    }

    if (shared_jpg_patch_same_mode_ && shared_same_patch_state_.valid) {
        trace.SetBranch("shared_patch_same");
        trace.SetFrames(static_cast<uint32_t>(shared_same_patch_state_.current_frame));
        if (AdvancePatchAnimationState(shared_same_patch_state_, now) && !shared_same_patch_state_.animation.frames.empty()) {
            const size_t frame_index = shared_same_patch_state_.current_frame;
            const auto& frame = shared_same_patch_state_.animation.frames[frame_index];
            if (!ApplySharedPatchFrameToDisplays(frame)) {
                ESP_LOGE(TAG, "Apply shared JPG patch frame failed");
                ExitSharedJpgPatchMode();
                return;
            }

            shared_same_patch_state_.current_frame++;
            if (shared_same_patch_state_.current_frame >= shared_same_patch_state_.animation.frames.size()) {
                if (shared_same_patch_state_.loop_infinite || shared_same_patch_state_.remaining_loops > 1) {
                    if (!shared_same_patch_state_.loop_infinite) {
                        shared_same_patch_state_.remaining_loops--;
                    }
                    shared_same_patch_state_.current_frame = 0;
                    auto& shared_buffer_set = shared_patch_buffers_[0];
                    if (shared_buffer_set.front_full != nullptr &&
                        shared_buffer_set.back_full != nullptr &&
                        shared_buffer_set.full_size != 0) {
                        // Keep the decoded first frame in back_full so loop restart can avoid a full JPG decode.
                        std::memcpy(shared_buffer_set.front_full, shared_buffer_set.back_full, shared_buffer_set.full_size);
                    } else {
                        SystemInfo::DisplayPerfScope decode_scope(DisplayPerfMetric::kJpgDecodePatchLoopRestore);
                        if (!LvglJpgSequence::DecodeFrameToBuffer({shared_same_patch_state_.animation.first_frame.data,
                                                                  shared_same_patch_state_.animation.first_frame.size},
                                                                 shared_same_patch_state_.animation.canvas_width,
                                                                 shared_same_patch_state_.animation.canvas_height,
                                                                 shared_buffer_set.front_full,
                                                                 shared_buffer_set.full_size)) {
                            ESP_LOGE(TAG, "Restore shared patch first frame failed");
                            shared_same_patch_state_.valid = false;
                            ExitSharedJpgPatchMode();
                            return;
                        }
                        if (shared_buffer_set.back_full != nullptr) {
                            std::memcpy(shared_buffer_set.back_full, shared_buffer_set.front_full, shared_buffer_set.full_size);
                        }
                    }
                    for (size_t i = 0; i < displays_.size(); ++i) {
                        auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
                        if (lcd != nullptr) {
                            lv_area_t full_area = {0, 0,
                                                   static_cast<lv_coord_t>(shared_same_patch_state_.animation.canvas_width - 1),
                                                   static_cast<lv_coord_t>(shared_same_patch_state_.animation.canvas_height - 1)};
                            lcd->InvalidateAnimationArea(full_area);
                        }
                    }
                } else {
                    shared_same_patch_state_.current_frame = shared_same_patch_state_.animation.frames.size();
                    shared_same_patch_state_.completed = true;
                }
            }
        }
        return;
    }

    if (shared_jpg_patch_dual_mode_ && shared_left_patch_state_.valid && shared_right_patch_state_.valid) {
        trace.SetBranch("shared_patch_dual");
        trace.SetFrames(static_cast<uint32_t>(shared_left_patch_state_.current_frame),
                        static_cast<uint32_t>(shared_right_patch_state_.current_frame));
        (void)StepPatchAnimationFrame(shared_left_patch_state_, 0, now);
        if (displays_.size() > 1) {
            (void)StepPatchAnimationFrame(shared_right_patch_state_, 1, now);
        }
        if (!shared_left_patch_state_.valid || (displays_.size() > 1 && !shared_right_patch_state_.valid)) {
            ESP_LOGE(TAG, "Dual JPG patch animation step failed");
            ExitSharedJpgPatchMode();
            return;
        }
        return;
    }

    if (shared_jpg_same_mode_ && shared_same_jpg_state_.valid) {
        trace.SetBranch("shared_jpg_same");
        trace.SetFrames(static_cast<uint32_t>(shared_same_jpg_state_.current_frame));
        if (AdvanceJpgSequence(shared_same_jpg_state_, now)) {
            if (!DecodeSharedJpgFrame(shared_same_jpg_state_, now)) {
                ESP_LOGE(TAG, "Decode shared JPG frame failed");
                ExitSharedJpgMode();
                return;
            }
            for (size_t i = 0; i < displays_.size(); ++i) {
                auto* lcd = static_cast<LcdDisplay*>(displays_[i]);
                if (lcd && lcd->IsInSharedMode()) {
                    lcd->UpdateSharedFrame(GetDisplayJpgFrame(i));
                }
            }
        }
        return;
    }

    if (shared_jpg_dual_mode_ && shared_left_jpg_state_.valid && shared_right_jpg_state_.valid) {
        trace.SetBranch("shared_jpg_dual");
        trace.SetFrames(static_cast<uint32_t>(shared_left_jpg_state_.current_frame),
                        static_cast<uint32_t>(shared_right_jpg_state_.current_frame));
        const bool left_stepped = AdvanceJpgSequence(shared_left_jpg_state_, now);
        const bool right_stepped = AdvanceJpgSequence(shared_right_jpg_state_, now);
        if (left_stepped && !DecodeDualJpgFrame(shared_left_jpg_state_, 0, now)) {
            ESP_LOGE(TAG, "Decode left JPG frame failed");
            ExitSharedJpgMode();
            return;
        }
        if (right_stepped && displays_.size() > 1 && !DecodeDualJpgFrame(shared_right_jpg_state_, 1, now)) {
            ESP_LOGE(TAG, "Decode right JPG frame failed");
            ExitSharedJpgMode();
            return;
        }
        if (left_stepped && !displays_.empty()) {
            auto* left_lcd = static_cast<LcdDisplay*>(displays_[0]);
            if (left_lcd && left_lcd->IsInSharedMode()) {
                left_lcd->UpdateSharedFrame(GetDisplayJpgFrame(0));
            }
        }
        if (right_stepped && displays_.size() > 1) {
            auto* right_lcd = static_cast<LcdDisplay*>(displays_[1]);
            if (right_lcd && right_lcd->IsInSharedMode()) {
                right_lcd->UpdateSharedFrame(GetDisplayJpgFrame(1));
            }
        }
        return;
    }

    // uint32_t now = esp_timer_get_time();
#if !defined(XIAOZHI_DISABLE_GIF_AVI)
    // 1. 左右独立 AVI，共享同一时钟，强制同帧推进
    if (shared_dual_independent_mode_ && shared_left_avi_ && shared_right_avi_) {
        const bool stepped = shared_left_avi_->TickAt(now);
        if (stepped) {
            shared_right_avi_->StepAt(now);
            const lv_img_dsc_t* left_frame = shared_left_avi_->image_dsc();
            const lv_img_dsc_t* right_frame = shared_right_avi_->image_dsc();
            for (size_t i = 0; i < displays_.size(); ++i) {
                auto* display = displays_[i];
                LcdDisplay* lcd = static_cast<LcdDisplay*>(display);
                if (lcd && lcd->IsInSharedMode()) {
                    lcd->UpdateSharedFrame((i == 0) ? left_frame : right_frame);
                }
            }
        }
    }

    // 1. 更新共享 AVI
    if (!shared_dual_independent_mode_ && shared_avi_ && shared_avi_->IsPlaying()) {
        shared_avi_->Update();
        const lv_img_dsc_t* frame = shared_avi_->image_dsc();
        for (size_t i = 0; i < displays_.size(); ++i) {
            auto* display = displays_[i];
            LcdDisplay* lcd = static_cast<LcdDisplay*>(display);
            if (lcd && lcd->IsInSharedMode()) {
                lcd->UpdateSharedFrame(GetDisplaySharedFrame(i, frame));
            }
        }
    }

    // 2. 更新独立 AVI（原有逻辑，但跳过共享模式的屏幕）
    for (auto* display : displays_) {
        LcdDisplay* lcd = static_cast<LcdDisplay*>(display);
        if (!lcd) continue;
        if (lcd->IsInSharedMode()) continue;  // 共享模式的屏幕已在上一步更新，独立控制器为空

        LvglAvi* avi = lcd->GetPlayingAvi();  // 注意：GetPlayingAvi 在共享模式下返回 nullptr
        if (avi && avi->IsPlaying()) {
            avi->Update();
        }
    }
#endif
    // uint32_t elapsed = esp_timer_get_time() - now;
    // ESP_LOGI(TAG, "Timer callback executed in %d us", elapsed);
}


struct SpiLcdDisplayExtended::FlushContext {
    lv_display_t* display = nullptr;
    esp_lcd_panel_handle_t panel_handle = nullptr;
    int panel_width = 0;
    int panel_height = 0;
    bool swap_bytes = false;
    lcd_flush_sync_cfg_t sync_cfg = {};
    int64_t flush_start_us = 0;
    uint32_t flush_pixels = 0;
    uint32_t flush_seq = 0;
    struct FullScreenTransferState {
        bool active = false;
        int64_t start_us = 0;
        uint64_t chunk_total_us = 0;
        uint64_t chunk_total_pixels = 0;
        uint64_t chunk_gap_us = 0;
        uint64_t chunk_te_wait_us = 0;
        uint64_t chunk_swap_us = 0;
        uint64_t chunk_submit_us = 0;
        uint64_t max_chunk_us = 0;
        uint64_t max_gap_us = 0;
        uint64_t max_te_wait_us = 0;
        uint64_t max_swap_us = 0;
        uint64_t max_submit_us = 0;
        uint32_t chunk_count = 0;
        uint32_t gap_count = 0;
        int32_t expected_next_y = 0;
        int64_t last_chunk_done_us = 0;
        bool pending_chunk = false;
        bool pending_complete = false;
    } full_screen = {};
    std::atomic<bool> flush_blocked{false};
    std::atomic<uint32_t> in_flight_flushes{0};
    std::atomic<bool> flush_block_log_armed{true};
    SemaphoreHandle_t idle_sem = nullptr;
};

SpiLcdDisplayExtended::SpiLcdDisplayExtended(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                           int width, int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y, bool swap_xy,
                           const lcd_flush_sync_cfg_t* sync_cfg)
    : LcdDisplay(panel_io, panel, width, height) {
    ConfigureDirectRender(false, true, sync_cfg);
    ConfigurePatchCanvasMode(true);

    // draw white
    std::vector<uint16_t> buffer(width_, 0xFFFF);
    for (int y = 0; y < height_; y++) {
        esp_lcd_panel_draw_bitmap(panel_, 0, y, width_, y + 1, buffer.data());
    }

    // Set the display to on
    ESP_LOGI(TAG, "Turning display on");
    {
        esp_err_t __err = esp_lcd_panel_disp_on_off(panel_, true);
        if (__err == ESP_ERR_NOT_SUPPORTED) {
            ESP_LOGW(TAG, "Panel does not support disp_on_off; assuming ON");
        } else {
            ESP_ERROR_CHECK(__err);
        }
    }
    // Initialize LVGL port only once.
    static bool lvgl_inited = false;
    if (!lvgl_inited) {
        ESP_LOGI(TAG, "Initialize LVGL port");
        lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
        // port_cfg.task_priority = 1;
    #if CONFIG_SOC_CPU_CORES_NUM > 1
        port_cfg.task_affinity = 1;
    #endif
        lvgl_port_init(&port_cfg);
        lvgl_port_lock(0);
        lv_image_cache_resize(0, false);
        lvgl_port_unlock();
        ESP_LOGI(TAG, "LVGL image cache disabled (0 bytes)");
        lvgl_inited = true;
    }

    ESP_LOGI(TAG, "Adding LCD display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * 2 * kSpiPartialBufferFactor),
        .double_buffer = true,
        .trans_size = 0,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = false,
        .rotation = {
            .swap_xy = swap_xy,
            .mirror_x = mirror_x,
            .mirror_y = mirror_y,
        },
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_dma = 1,
            .buff_spiram = 1,
            .sw_rotate = 0,
            .swap_bytes = 1,
            .full_refresh = 0,
            .direct_mode = 0,
        },
    };

    display_ = lvgl_port_add_disp(&display_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    flush_ctx_ = new FlushContext();
    flush_ctx_->display = display_;
    flush_ctx_->panel_handle = panel_;
    flush_ctx_->panel_width = width;
    flush_ctx_->panel_height = height;
    flush_ctx_->swap_bytes = true;
    if (sync_cfg != nullptr) {
        flush_ctx_->sync_cfg = *sync_cfg;
    }
    flush_ctx_->idle_sem = xSemaphoreCreateBinary();
    if (flush_ctx_->idle_sem == nullptr) {
        ESP_LOGE(TAG, "Create display idle semaphore failed");
        delete flush_ctx_;
        flush_ctx_ = nullptr;
        return;
    }
    const esp_lcd_panel_io_callbacks_t io_cbs = {
        .on_color_trans_done = OnColorTransDone,
    };
    esp_err_t err = esp_lcd_panel_io_register_event_callbacks(panel_io_, &io_cbs, flush_ctx_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Register panel IO callback failed: %s", esp_err_to_name(err));
        delete flush_ctx_;
        flush_ctx_ = nullptr;
    } else {
        lv_display_set_user_data(display_, flush_ctx_);
        lv_display_set_flush_cb(display_, FlushCallback);
    }

    if (offset_x != 0 || offset_y != 0) {
        lv_display_set_offset(display_, offset_x, offset_y);
    }

    lv_display_set_default(display_);

    SetupUI();
}

SpiLcdDisplayExtended::~SpiLcdDisplayExtended() {
    if (flush_ctx_ != nullptr) {
        if (flush_ctx_->idle_sem != nullptr) {
            vSemaphoreDelete(flush_ctx_->idle_sem);
            flush_ctx_->idle_sem = nullptr;
        }
        delete flush_ctx_;
        flush_ctx_ = nullptr;
    }
}

bool SpiLcdDisplayExtended::BlockFlushAndWaitIdle(uint32_t timeout_ms) {
    if (flush_ctx_ == nullptr) {
        return true;
    }

    flush_ctx_->flush_blocked.store(true, std::memory_order_release);
    flush_ctx_->flush_block_log_armed.store(true, std::memory_order_release);
    if (flush_ctx_->idle_sem != nullptr) {
        (void)xSemaphoreTake(flush_ctx_->idle_sem, 0);
    }

    const uint32_t in_flight = flush_ctx_->in_flight_flushes.load(std::memory_order_acquire);
    if (dualeye::display::CanEnterSleepWithFlushState(
            SnapshotSleepFlushGateState(true, in_flight))) {
        return true;
    }

    if (flush_ctx_->idle_sem == nullptr) {
        ESP_LOGW(TAG, "Display sleep wait skipped: idle semaphore missing");
        return false;
    }

    if (xSemaphoreTake(flush_ctx_->idle_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        return true;
    }

    ESP_LOGW(TAG,
             "Display sleep wait timeout: in_flight=%lu timeout_ms=%lu",
             static_cast<unsigned long>(flush_ctx_->in_flight_flushes.load(std::memory_order_acquire)),
             static_cast<unsigned long>(timeout_ms));
    return false;
}

void SpiLcdDisplayExtended::ResumeFlush() {
    if (flush_ctx_ == nullptr) {
        return;
    }

    flush_ctx_->flush_blocked.store(false, std::memory_order_release);
    flush_ctx_->flush_block_log_armed.store(true, std::memory_order_release);
    if (flush_ctx_->idle_sem != nullptr) {
        (void)xSemaphoreTake(flush_ctx_->idle_sem, 0);
    }
}

bool SpiLcdDisplayExtended::OnColorTransDone(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t* edata, void* user_ctx) {
    (void)panel_io;
    (void)edata;
    auto* ctx = static_cast<FlushContext*>(user_ctx);
    if (ctx == nullptr || ctx->display == nullptr) {
        return false;
    }
    const int64_t done_us = esp_timer_get_time();
    const int64_t elapsed_us = ctx->flush_start_us > 0 ? (done_us - ctx->flush_start_us) : 0;
    if (elapsed_us > 0) {
        SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFlushTransfer,
                                         static_cast<uint64_t>(elapsed_us),
                                         1,
                                         ctx->flush_pixels);
    }
    if (ctx->full_screen.pending_chunk) {
        if (elapsed_us > 0) {
            ctx->full_screen.chunk_total_us += static_cast<uint64_t>(elapsed_us);
            if (static_cast<uint64_t>(elapsed_us) > ctx->full_screen.max_chunk_us) {
                ctx->full_screen.max_chunk_us = static_cast<uint64_t>(elapsed_us);
            }
        }
        ctx->full_screen.chunk_total_pixels += ctx->flush_pixels;
        ctx->full_screen.chunk_count++;
        ctx->full_screen.last_chunk_done_us = done_us;
        if (ctx->full_screen.pending_complete) {
            const int64_t full_screen_elapsed_us =
                ctx->full_screen.start_us > 0 ? (done_us - ctx->full_screen.start_us) : 0;
            if (full_screen_elapsed_us > 0) {
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFullScreenTransfer,
                                                 static_cast<uint64_t>(full_screen_elapsed_us),
                                                 1,
                                                 static_cast<uint64_t>(ctx->panel_width) * static_cast<uint64_t>(ctx->panel_height),
                                                 static_cast<uint64_t>(full_screen_elapsed_us));
            }
            if (ctx->full_screen.chunk_count > 0) {
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFullScreenChunkTransfer,
                                                 ctx->full_screen.chunk_total_us,
                                                 ctx->full_screen.chunk_count,
                                                 ctx->full_screen.chunk_total_pixels,
                                                 ctx->full_screen.max_chunk_us);
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFullScreenChunkGap,
                                                 ctx->full_screen.chunk_gap_us,
                                                 ctx->full_screen.gap_count,
                                                 0,
                                                 ctx->full_screen.max_gap_us);
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFullScreenChunkTeWait,
                                                 ctx->full_screen.chunk_te_wait_us,
                                                 ctx->full_screen.chunk_count,
                                                 0,
                                                 ctx->full_screen.max_te_wait_us);
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFullScreenChunkSwap,
                                                 ctx->full_screen.chunk_swap_us,
                                                 ctx->full_screen.chunk_count,
                                                 0,
                                                 ctx->full_screen.max_swap_us);
                SystemInfo::AddDisplayPerfSample(DisplayPerfMetric::kFullScreenChunkSubmit,
                                                 ctx->full_screen.chunk_submit_us,
                                                 ctx->full_screen.chunk_count,
                                                 0,
                                                 ctx->full_screen.max_submit_us);
            }
            ctx->full_screen = {};
        } else {
            ctx->full_screen.pending_chunk = false;
            ctx->full_screen.pending_complete = false;
        }
    }
    ctx->flush_start_us = 0;
    ctx->flush_pixels = 0;
    const uint32_t remaining_flushes = DecrementInFlightFlushes(ctx->in_flight_flushes);
    if (dualeye::display::CanEnterSleepWithFlushState(
            SnapshotSleepFlushGateState(ctx->flush_blocked.load(std::memory_order_acquire), remaining_flushes)) &&
        ctx->idle_sem != nullptr) {
        (void)xSemaphoreGive(ctx->idle_sem);
    }
    lv_disp_flush_ready(ctx->display);
    return false;
}

void SpiLcdDisplayExtended::FlushCallback(lv_display_t* drv, const lv_area_t* area, uint8_t* color_map) {
    if (drv == nullptr || area == nullptr || color_map == nullptr) {
        return;
    }
    auto* ctx = static_cast<FlushContext*>(lv_display_get_user_data(drv));
    if (ctx == nullptr || ctx->panel_handle == nullptr) {
        lv_disp_flush_ready(drv);
        return;
    }
    const dualeye::display::SleepFlushGateState sleep_gate =
        SnapshotSleepFlushGateState(ctx->flush_blocked.load(std::memory_order_acquire),
                                    ctx->in_flight_flushes.load(std::memory_order_acquire));
    if (!dualeye::display::CanSubmitSleepManagedFlush(sleep_gate)) {
        if (ctx->flush_block_log_armed.exchange(false, std::memory_order_acq_rel)) {
            ESP_LOGI(TAG,
                     "Drop flush while sleep gate is active: in_flight=%lu task=%s active_kind=%s",
                     static_cast<unsigned long>(sleep_gate.in_flight_flushes),
                     CurrentTaskName(),
                     CurrentActiveDisplayKindName());
        }
        lv_disp_flush_ready(drv);
        return;
    }

    const int64_t callback_enter_us = esp_timer_get_time();
    const uint32_t flush_seq = ++ctx->flush_seq;
    const bool is_full_width = (area->x1 == 0 &&
                                area->x2 == (ctx->panel_width - 1) &&
                                area->y1 >= 0 &&
                                area->y2 >= area->y1 &&
                                area->y2 < ctx->panel_height);
    ctx->full_screen.pending_chunk = false;
    ctx->full_screen.pending_complete = false;
    const int32_t expected_next_y = ctx->full_screen.expected_next_y;
    if (ctx->full_screen.active) {
        if (!is_full_width || area->y1 != ctx->full_screen.expected_next_y) {
            if (PerfDiagVerboseEnabled()) {
                ESP_LOGW(TAG,
                         "display_diag: flush_screen_reset seq=%lu area=%d,%d,%d,%d full_width=%s expected_next_y=%d task=%s active_kind=%s",
                         static_cast<unsigned long>(flush_seq),
                         area->x1,
                         area->y1,
                         area->x2,
                         area->y2,
                         is_full_width ? "yes" : "no",
                         expected_next_y,
                         CurrentTaskName(),
                         CurrentActiveDisplayKindName());
            }
            ctx->full_screen = {};
        }
    }
    if (!ctx->full_screen.active && is_full_width && area->y1 == 0) {
        ctx->full_screen = {};
        ctx->full_screen.active = true;
        ctx->full_screen.start_us = callback_enter_us;
        ctx->full_screen.expected_next_y = 0;
    }
    uint64_t gap_us = 0;
    if (ctx->full_screen.active && is_full_width && area->y1 == ctx->full_screen.expected_next_y) {
        if (ctx->full_screen.last_chunk_done_us > 0 && callback_enter_us > ctx->full_screen.last_chunk_done_us) {
            gap_us = static_cast<uint64_t>(callback_enter_us - ctx->full_screen.last_chunk_done_us);
            ctx->full_screen.chunk_gap_us += gap_us;
            ctx->full_screen.gap_count++;
            if (gap_us > ctx->full_screen.max_gap_us) {
                ctx->full_screen.max_gap_us = gap_us;
            }
        }
        ctx->full_screen.pending_chunk = true;
        ctx->full_screen.pending_complete = (area->y2 + 1) >= ctx->panel_height;
        ctx->full_screen.expected_next_y = area->y2 + 1;
    }

    int64_t te_wait_us = 0;
    int64_t swap_us = 0;
    int64_t submit_us = 0;
    if (ctx->sync_cfg.enabled && ctx->sync_cfg.wait_cb != nullptr) {
        const int64_t wait_start_us = esp_timer_get_time();
        if (!ctx->sync_cfg.wait_cb(ctx->sync_cfg.user_ctx)) {
            ESP_LOGW(TAG, "TE wait timeout, continue flush");
        }
        te_wait_us = esp_timer_get_time() - wait_start_us;
    }

    if (ctx->swap_bytes) {
        const int64_t swap_start_us = esp_timer_get_time();
        lv_draw_sw_rgb565_swap(color_map, lv_area_get_size(area));
        swap_us = esp_timer_get_time() - swap_start_us;
    }

    if (ctx->full_screen.pending_chunk) {
        ctx->full_screen.chunk_te_wait_us += static_cast<uint64_t>(te_wait_us > 0 ? te_wait_us : 0);
        ctx->full_screen.chunk_swap_us += static_cast<uint64_t>(swap_us > 0 ? swap_us : 0);
        if (te_wait_us > 0 && static_cast<uint64_t>(te_wait_us) > ctx->full_screen.max_te_wait_us) {
            ctx->full_screen.max_te_wait_us = static_cast<uint64_t>(te_wait_us);
        }
        if (swap_us > 0 && static_cast<uint64_t>(swap_us) > ctx->full_screen.max_swap_us) {
            ctx->full_screen.max_swap_us = static_cast<uint64_t>(swap_us);
        }
    }

    ctx->flush_start_us = esp_timer_get_time();
    ctx->flush_pixels = static_cast<uint32_t>(lv_area_get_size(area));
    ctx->in_flight_flushes.fetch_add(1, std::memory_order_acq_rel);
    ctx->flush_block_log_armed.store(true, std::memory_order_release);
    esp_err_t err = esp_lcd_panel_draw_bitmap(
        ctx->panel_handle, area->x1, area->y1, area->x2 + 1, area->y2 + 1, color_map);
    submit_us = esp_timer_get_time() - ctx->flush_start_us;
    if (err != ESP_OK) {
        ESP_LOGE(TAG,
                 "esp_lcd_panel_draw_bitmap failed: %s seq=%lu area=%d,%d,%d,%d pixels=%lu task=%s active_kind=%s",
                 esp_err_to_name(err),
                 static_cast<unsigned long>(flush_seq),
                 area->x1,
                 area->y1,
                 area->x2,
                 area->y2,
                 static_cast<unsigned long>(ctx->flush_pixels),
                 CurrentTaskName(),
                 CurrentActiveDisplayKindName());
        ctx->full_screen = {};
        ctx->flush_start_us = 0;
        ctx->flush_pixels = 0;
        const uint32_t remaining_flushes = DecrementInFlightFlushes(ctx->in_flight_flushes);
        if (dualeye::display::CanEnterSleepWithFlushState(
                SnapshotSleepFlushGateState(ctx->flush_blocked.load(std::memory_order_acquire), remaining_flushes)) &&
            ctx->idle_sem != nullptr) {
            (void)xSemaphoreGive(ctx->idle_sem);
        }
        lv_disp_flush_ready(drv);
        return;
    }
    if (ctx->full_screen.pending_chunk) {
        ctx->full_screen.chunk_submit_us += static_cast<uint64_t>(submit_us > 0 ? submit_us : 0);
        if (submit_us > 0 && static_cast<uint64_t>(submit_us) > ctx->full_screen.max_submit_us) {
            ctx->full_screen.max_submit_us = static_cast<uint64_t>(submit_us);
        }
    }
    RecordFlushChunkWindow(flush_seq,
                           area,
                           ctx->flush_pixels,
                           is_full_width,
                           gap_us,
                           static_cast<uint64_t>(te_wait_us > 0 ? te_wait_us : 0),
                           static_cast<uint64_t>(swap_us > 0 ? swap_us : 0),
                           static_cast<uint64_t>(submit_us > 0 ? submit_us : 0),
                           ctx->full_screen.pending_complete,
                           CurrentActiveDisplayKindName());
}
