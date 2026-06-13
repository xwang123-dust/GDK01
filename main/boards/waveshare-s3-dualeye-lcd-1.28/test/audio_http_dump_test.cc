#include "audio_http_dump_test.h"

#include <esp_log.h>
#include <utility>

namespace dualeye_test {

namespace {
constexpr const char* TAG = "dualeye_audio_http_dump";
}

AudioHttpDumpTest::AudioHttpDumpTest(SetEnabledFn set_enabled_fn)
    : set_enabled_fn_(std::move(set_enabled_fn)) {
    if (set_enabled_fn_) {
        set_enabled_fn_(enabled_);
    }
    ESP_LOGI(TAG, "Audio HTTP dump initialized: %s", enabled_ ? "enabled" : "disabled");
}

void AudioHttpDumpTest::Toggle() {
    enabled_ = !enabled_;
    if (set_enabled_fn_) {
        set_enabled_fn_(enabled_);
    }
    ESP_LOGI(TAG, "Audio HTTP dump %s", enabled_ ? "enabled" : "disabled");
}

}  // namespace dualeye_test
