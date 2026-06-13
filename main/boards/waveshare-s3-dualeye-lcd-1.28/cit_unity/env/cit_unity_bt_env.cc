#include "cit_unity_bt_env.h"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/util/util.h>
#include <nimble/ble.h>
#include <nimble/nimble_port.h>
#include <services/gap/ble_svc_gap.h>
#include <store/config/ble_store_config.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace dualeye_cit_unity {

extern "C" void ble_store_config_init(void);

namespace {
constexpr const char* TAG = "cit_bt_env";
constexpr EventBits_t kBtStackReadyBit = BIT0;
constexpr EventBits_t kBtScanDoneBit = BIT1;
constexpr size_t kMaxBleDevices = 8;
constexpr int kBleScanDurationUnits = 5000;

struct CitUnityBleDeviceRecord {
    std::array<uint8_t, 6> addr = {};
    int rssi = -127;
    char addr_str[18] = {0};
    char name[32] = {0};
};

bool g_bt_env_initialized = false;
bool g_bt_scan_in_progress = false;
uint8_t g_bt_own_addr_type = BLE_OWN_ADDR_PUBLIC;
EventGroupHandle_t g_bt_event_group = nullptr;
TaskHandle_t g_bt_host_task = nullptr;
std::array<CitUnityBleDeviceRecord, kMaxBleDevices> g_bt_records = {};
size_t g_bt_record_count = 0;

void cit_unity_bt_env_format_addr(char* out, size_t size, const ble_addr_t& addr) {
    snprintf(out,
             size,
             "%02X:%02X:%02X:%02X:%02X:%02X",
             addr.val[5],
             addr.val[4],
             addr.val[3],
             addr.val[2],
             addr.val[1],
             addr.val[0]);
}

void cit_unity_bt_env_reset_scan_records() {
    g_bt_record_count = 0;
    for (auto& item : g_bt_records) {
        item.addr = {};
        item.rssi = -127;
        item.addr_str[0] = '\0';
        item.name[0] = '\0';
    }
}

int cit_unity_bt_env_find_record_index(const ble_addr_t& addr) {
    for (size_t i = 0; i < g_bt_record_count; ++i) {
        if (std::memcmp(g_bt_records[i].addr.data(), addr.val, 6) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void cit_unity_bt_env_update_record(const ble_gap_disc_desc* disc) {
    if (disc == nullptr) {
        return;
    }

    int record_index = cit_unity_bt_env_find_record_index(disc->addr);
    if (record_index < 0) {
        if (g_bt_record_count >= kMaxBleDevices) {
            return;
        }
        record_index = static_cast<int>(g_bt_record_count++);
        std::memcpy(g_bt_records[record_index].addr.data(), disc->addr.val, 6);
        cit_unity_bt_env_format_addr(g_bt_records[record_index].addr_str,
                                     sizeof(g_bt_records[record_index].addr_str),
                                     disc->addr);
    }

    CitUnityBleDeviceRecord& record = g_bt_records[record_index];
    record.rssi = disc->rssi;

    ble_hs_adv_fields fields = {};
    if (ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data) == 0) {
        size_t copy_len = 0;
        if (fields.name != nullptr && fields.name_len > 0) {
            copy_len = std::min(static_cast<size_t>(fields.name_len), sizeof(record.name) - 1);
            std::memcpy(record.name, fields.name, copy_len);
            record.name[copy_len] = '\0';
        }
    }
}

int cit_unity_bt_env_gap_event(struct ble_gap_event* event, void* /*arg*/) {
    if (event == nullptr) {
        return 0;
    }

    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        cit_unity_bt_env_update_record(&event->disc);
        return 0;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        g_bt_scan_in_progress = false;
        if (g_bt_event_group != nullptr) {
            xEventGroupSetBits(g_bt_event_group, kBtScanDoneBit);
        }
        ESP_LOGI(TAG, "BLE scan complete, reason=%d", event->disc_complete.reason);
        return 0;
    default:
        return 0;
    }
}

void cit_unity_bt_env_on_stack_reset(int reason) {
    ESP_LOGW(TAG, "NimBLE stack reset, reason=%d", reason);
}

void cit_unity_bt_env_on_stack_sync() {
    if (ble_hs_util_ensure_addr(0) != 0) {
        ESP_LOGE(TAG, "Failed to ensure BLE address");
        return;
    }
    if (ble_hs_id_infer_auto(0, &g_bt_own_addr_type) != 0) {
        ESP_LOGE(TAG, "Failed to infer BLE address type");
        return;
    }

    if (g_bt_event_group != nullptr) {
        xEventGroupSetBits(g_bt_event_group, kBtStackReadyBit);
    }
    ESP_LOGI(TAG, "NimBLE host synced, own_addr_type=%u", static_cast<unsigned>(g_bt_own_addr_type));
}

void cit_unity_bt_env_host_task(void* /*arg*/) {
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
    g_bt_host_task = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace

bool cit_unity_bt_env_init() {
    if (g_bt_env_initialized) {
        return true;
    }

    if (g_bt_event_group == nullptr) {
        g_bt_event_group = xEventGroupCreate();
        if (g_bt_event_group == nullptr) {
            ESP_LOGE(TAG, "Failed to create BLE event group");
            return false;
        }
    }

    const int rc = nimble_port_init();
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init failed: %d", rc);
        return false;
    }

    ble_svc_gap_init();
    ble_hs_cfg.reset_cb = cit_unity_bt_env_on_stack_reset;
    ble_hs_cfg.sync_cb = cit_unity_bt_env_on_stack_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();

    BaseType_t created = xTaskCreate(
        cit_unity_bt_env_host_task,
        "cit_ble_host",
        4096,
        nullptr,
        5,
        &g_bt_host_task);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create BLE host task");
        return false;
    }

    const EventBits_t bits = xEventGroupWaitBits(
        g_bt_event_group,
        kBtStackReadyBit,
        pdFALSE,
        pdTRUE,
        pdMS_TO_TICKS(5000));
    if ((bits & kBtStackReadyBit) == 0) {
        ESP_LOGE(TAG, "Timed out waiting for NimBLE stack ready");
        return false;
    }

    g_bt_env_initialized = true;
    ESP_LOGI(TAG, "BLE env initialized");
    return true;
}

bool cit_unity_bt_env_scan(CitUnityBleScanSummary* summary) {
    if (summary == nullptr) {
        return false;
    }
    if (!cit_unity_bt_env_init()) {
        return false;
    }
    if (g_bt_scan_in_progress) {
        ESP_LOGW(TAG, "BLE scan already in progress");
        return false;
    }

    cit_unity_bt_env_reset_scan_records();
    xEventGroupClearBits(g_bt_event_group, kBtScanDoneBit);

    ble_gap_disc_params params = {};
    params.filter_duplicates = 1;
    params.passive = 0;
    params.itvl = 0;
    params.window = 0;
    params.filter_policy = 0;
    params.limited = 0;

    const int rc = ble_gap_disc(g_bt_own_addr_type, kBleScanDurationUnits, &params, cit_unity_bt_env_gap_event, nullptr);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_disc failed: %d", rc);
        return false;
    }
    g_bt_scan_in_progress = true;

    const EventBits_t bits = xEventGroupWaitBits(
        g_bt_event_group,
        kBtScanDoneBit,
        pdTRUE,
        pdTRUE,
        pdMS_TO_TICKS(7000));
    if ((bits & kBtScanDoneBit) == 0) {
        ESP_LOGE(TAG, "Timed out waiting for BLE scan complete");
        return false;
    }

    summary->device_count = g_bt_record_count;
    summary->strongest_addr[0] = '\0';
    summary->strongest_name[0] = '\0';
    summary->strongest_rssi = -127;

    if (g_bt_record_count == 0) {
        ESP_LOGW(TAG, "No BLE device found");
        return false;
    }

    size_t strongest_index = 0;
    for (size_t i = 0; i < g_bt_record_count; ++i) {
        if (g_bt_records[i].rssi > g_bt_records[strongest_index].rssi) {
            strongest_index = i;
        }
        ESP_LOGI(TAG,
                 "  BLE[%u] addr=%s rssi=%d name=%s",
                 static_cast<unsigned>(i + 1),
                 g_bt_records[i].addr_str,
                 g_bt_records[i].rssi,
                 g_bt_records[i].name[0] != '\0' ? g_bt_records[i].name : "(unknown)");
    }

    const CitUnityBleDeviceRecord& strongest = g_bt_records[strongest_index];
    snprintf(summary->strongest_addr, sizeof(summary->strongest_addr), "%s", strongest.addr_str);
    snprintf(summary->strongest_name, sizeof(summary->strongest_name), "%s", strongest.name);
    summary->strongest_rssi = strongest.rssi;

    ESP_LOGI(TAG,
             "BLE scan summary count=%u strongest=%s rssi=%d name=%s",
             static_cast<unsigned>(summary->device_count),
             summary->strongest_addr,
             summary->strongest_rssi,
             summary->strongest_name[0] != '\0' ? summary->strongest_name : "(unknown)");
    return true;
}

}  // namespace dualeye_cit_unity
