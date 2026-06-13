#pragma once

#include <stddef.h>

namespace dualeye_cit_unity {

struct CitUnityBleScanSummary {
    size_t device_count = 0;
    char strongest_addr[18] = {0};
    char strongest_name[32] = {0};
    int strongest_rssi = -127;
};

bool cit_unity_bt_env_init();
bool cit_unity_bt_env_scan(CitUnityBleScanSummary* summary);

}  // namespace dualeye_cit_unity
