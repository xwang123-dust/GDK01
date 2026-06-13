#ifndef _SYSTEM_INFO_H_
#define _SYSTEM_INFO_H_

#include <cstdint>
#include <functional>
#include <string>

#include <esp_err.h>
#include <freertos/FreeRTOS.h>

#include "perf_diag.h"

enum class DisplayPerfMetric : uint8_t {
    kUnifiedTimer = 0,
    kSharedJpgFrame,
    kDualJpgFrame,
    kSharedPatchFrame,
    kDualPatchFrame,
    kAviDecode,
    kJpgDecode,
    kJpgDecodeParse,
    kJpgDecodeProcess,
    kJpgDecodePatchFrame,
    kJpgDecodePatchLoopRestore,
    kFlushTransfer,
    kFullScreenTransfer,
    kFullScreenChunkTransfer,
    kFullScreenChunkGap,
    kFullScreenChunkTeWait,
    kFullScreenChunkSwap,
    kFullScreenChunkSubmit,
    kFullScreenTransferBenchmark,
    kCount,
};

class SystemInfo {
public:
    using DisplayFullScreenTransferFn = std::function<bool(int64_t& elapsed_us, uint32_t& width, uint32_t& height)>;

    class DisplayPerfScope {
    public:
        explicit DisplayPerfScope(DisplayPerfMetric metric);
        ~DisplayPerfScope();

    private:
        DisplayPerfMetric metric_;
        PerfTimer timer_;
    };

    static size_t GetFlashSize();
    static size_t GetMinimumFreeHeapSize();
    static size_t GetFreeHeapSize();
    static std::string GetMacAddress();
    static std::string GetChipModelName();
    static std::string GetUserAgent();
    static esp_err_t PrintTaskCpuUsage(TickType_t xTicksToWait);
    static void PrintTaskList();
    static void PrintHeapStats();
    static void AddDisplayPerfSample(DisplayPerfMetric metric,
                                     uint64_t elapsed_us,
                                     uint64_t sample_count = 1,
                                     uint64_t pixels = 0,
                                     uint64_t max_elapsed_us = 0);
    static void AddDisplayPatchAreaSample(uint32_t patch_count,
                                          uint32_t sum_patch_pixels,
                                          uint32_t merged_rect_pixels,
                                          bool merged_refresh_used,
                                          uint32_t canvas_pixels);
    static void RecordJpgDecodeProcessCount(uint32_t process_count);
    static void ResetDisplayPerfStats();
    static void PrintDisplayPerfStats(const char* reason = nullptr, bool reset_after_print = true);
    static void StartDisplayPerfReporter(DisplayFullScreenTransferFn transfer_fn = {},
                                         uint32_t report_interval_ms = 5000);
};

#endif // _SYSTEM_INFO_H_
