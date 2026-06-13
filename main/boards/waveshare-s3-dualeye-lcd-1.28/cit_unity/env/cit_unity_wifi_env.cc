#include "cit_unity_wifi_env.h"

#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_wifi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace dualeye_cit_unity {

namespace {
constexpr const char* TAG = "cit_wifi_env";

bool g_wifi_env_initialized = false;
esp_netif_t* g_station_netif = nullptr;
}

bool cit_unity_wifi_env_init() {
    if (g_wifi_env_initialized) {
        return true;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        return false;
    }

    if (g_station_netif == nullptr) {
        g_station_netif = esp_netif_create_default_wifi_sta();
        if (g_station_netif == nullptr) {
            ESP_LOGE(TAG, "Failed to create default wifi sta netif");
            return false;
        }
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return false;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode failed: %s", esp_err_to_name(err));
        return false;
    }

    err = esp_wifi_start();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return false;
    }

    g_wifi_env_initialized = true;
    ESP_LOGI(TAG, "Wi-Fi env initialized");
    return true;
}

bool cit_unity_wifi_env_scan(CitUnityWifiScanSummary* summary) {
    if (summary == nullptr) {
        return false;
    }
    if (!cit_unity_wifi_env_init()) {
        return false;
    }

    wifi_scan_config_t scan_cfg = {};
    scan_cfg.show_hidden = true;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;

    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_scan_start failed: %s", esp_err_to_name(err));
        return false;
    }

    uint16_t ap_num = 0;
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&ap_num));
    if (ap_num == 0) {
        summary->ap_count = 0;
        std::strcpy(summary->strongest_ssid, "");
        summary->strongest_rssi = -127;
        ESP_LOGW(TAG, "Wi-Fi scan complete, no AP found");
        return false;
    }

    std::vector<wifi_ap_record_t> records(ap_num);
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_records(&ap_num, records.data()));

    const auto strongest = std::max_element(records.begin(), records.end(), [](const wifi_ap_record_t& lhs, const wifi_ap_record_t& rhs) {
        return lhs.rssi < rhs.rssi;
    });

    summary->ap_count = ap_num;
    summary->strongest_rssi = strongest->rssi;
    snprintf(summary->strongest_ssid, sizeof(summary->strongest_ssid), "%s", reinterpret_cast<const char*>(strongest->ssid));

    ESP_LOGI(TAG, "Wi-Fi scan complete, found %u APs", static_cast<unsigned>(ap_num));
    for (uint16_t i = 0; i < ap_num && i < 8; ++i) {
        ESP_LOGI(TAG,
                 "  AP[%u] ssid=%s rssi=%d channel=%u auth=%d",
                 static_cast<unsigned>(i + 1),
                 reinterpret_cast<const char*>(records[i].ssid),
                 records[i].rssi,
                 static_cast<unsigned>(records[i].primary),
                 static_cast<int>(records[i].authmode));
    }
    return true;
}

}  // namespace dualeye_cit_unity
