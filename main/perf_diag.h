#ifndef XIAOZHI_PERF_DIAG_H_
#define XIAOZHI_PERF_DIAG_H_

#include <cstdint>

#include <esp_timer.h>

#include "sdkconfig.h"

#if CONFIG_XIAOZHI_ENABLE_PERF_DIAGNOSTICS
#define XIAOZHI_PERF_DIAG_ENABLED 1
#else
#define XIAOZHI_PERF_DIAG_ENABLED 0
#endif

#if CONFIG_XIAOZHI_ENABLE_PERF_DIAGNOSTICS_VERBOSE_LOG
#define XIAOZHI_PERF_DIAG_VERBOSE_ENABLED 1
#else
#define XIAOZHI_PERF_DIAG_VERBOSE_ENABLED 0
#endif

#if CONFIG_XIAOZHI_ENABLE_DISPLAY_PERF_REPORTER
#define XIAOZHI_DISPLAY_PERF_REPORTER_ENABLED 1
#else
#define XIAOZHI_DISPLAY_PERF_REPORTER_ENABLED 0
#endif

inline constexpr bool PerfDiagEnabled() {
    return XIAOZHI_PERF_DIAG_ENABLED != 0;
}

inline constexpr bool PerfDiagVerboseEnabled() {
    return XIAOZHI_PERF_DIAG_VERBOSE_ENABLED != 0;
}

inline constexpr bool DisplayPerfReporterEnabled() {
    return XIAOZHI_DISPLAY_PERF_REPORTER_ENABLED != 0;
}

inline int64_t PerfNowUs() {
#if XIAOZHI_PERF_DIAG_ENABLED
    return esp_timer_get_time();
#else
    return 0;
#endif
}

inline uint64_t PerfElapsedUs(int64_t start_us) {
#if XIAOZHI_PERF_DIAG_ENABLED
    const int64_t elapsed_us = esp_timer_get_time() - start_us;
    return elapsed_us > 0 ? static_cast<uint64_t>(elapsed_us) : 0;
#else
    (void)start_us;
    return 0;
#endif
}

class PerfTimer {
public:
    PerfTimer() : start_us_(PerfNowUs()) {}

    void Reset() {
        start_us_ = PerfNowUs();
    }

    int64_t start_us() const {
        return start_us_;
    }

    uint64_t ElapsedUs() const {
        return PerfElapsedUs(start_us_);
    }

private:
    int64_t start_us_ = 0;
};

#endif  // XIAOZHI_PERF_DIAG_H_
