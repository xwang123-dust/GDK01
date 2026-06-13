#pragma once

#include <stddef.h>

namespace dualeye_cit_unity {

struct CitUnityWifiScanSummary {
    size_t ap_count = 0;
    char strongest_ssid[33] = {0};
    int strongest_rssi = -127;
};

bool cit_unity_wifi_env_init();
bool cit_unity_wifi_env_scan(CitUnityWifiScanSummary* summary);

}  // namespace dualeye_cit_unity
