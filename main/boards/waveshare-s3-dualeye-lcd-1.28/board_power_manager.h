#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace dualeye::power {

enum class PowerEvent : uint8_t {
    kUnknown = 0,
    kBatteryCritical,
    kBatteryLow,
    kBatteryNormal,
    kBatteryHigh,
    kUsbBatteryCritical,
    kUsbBatteryLow,
    kUsbBatteryNormal,
    kUsbBatteryHigh,
    kUsbConnected,
    kUsbDisconnected,
    kTemperatureLow,
    kTemperatureNormal,
    kTemperatureHigh,
};

struct PowerStatusSnapshot {
    bool valid = false;
    bool charge_state_valid = false;
    bool usb_connected = false;
    bool charging = false;
    bool discharging = false;
    bool has_battery_mv = false;
    int32_t battery_mv = 0;
    bool has_level = false;
    int level_percent = -1;
    bool has_temperature = false;
    int32_t temperature_milli_c = 0;
    PowerEvent power_scene = PowerEvent::kUnknown;
    PowerEvent temperature_scene = PowerEvent::kUnknown;
};

constexpr bool ResolveUsbConnectedFromDetRaw(bool usb_det_raw) {
    return !usb_det_raw;
}

inline PowerStatusSnapshot ResolveChargeState(std::optional<bool> usb_det_raw,
                                              std::optional<bool> sta1,
                                              std::optional<bool> sta2) {
    PowerStatusSnapshot snapshot = {};
    if (sta1.has_value() && sta2.has_value()) {
        const int pattern = (sta1.value() ? 2 : 0) | (sta2.value() ? 1 : 0);
        if (pattern == 2) {
            snapshot.valid = true;
            snapshot.charge_state_valid = true;
            snapshot.usb_connected = true;
            snapshot.charging = true;
            snapshot.discharging = false;
            return snapshot;
        }
        if (pattern == 1) {
            snapshot.valid = true;
            snapshot.charge_state_valid = true;
            snapshot.usb_connected = true;
            snapshot.charging = false;
            snapshot.discharging = true;
            return snapshot;
        }
        if (pattern == 0) {
            snapshot.valid = true;
            snapshot.charge_state_valid = true;
            snapshot.usb_connected = false;
            snapshot.charging = false;
            snapshot.discharging = true;
            return snapshot;
        }
        return snapshot;
    }

    if (!usb_det_raw.has_value()) {
        return snapshot;
    }

    snapshot.valid = true;
    snapshot.charge_state_valid = true;
    snapshot.usb_connected = ResolveUsbConnectedFromDetRaw(usb_det_raw.value());
    snapshot.charging = false;
    snapshot.discharging = true;
    return snapshot;
}

struct BoardPowerManagerConfig {
    const char* log_tag = nullptr;
    int battery_adc_gpio = -1;
    int battery_ntc_adc_gpio = -1;
    int battery_charge_detect_pin = -1;
    int battery_adc_channel = -1;
    int battery_ntc_adc_channel = -1;
    int32_t battery_upper_resistor = 0;
    int32_t battery_lower_resistor = 0;
    int32_t ntc_series_resistor = 0;
    int32_t ntc_nominal_resistance = 0;
    int32_t ntc_nominal_temperature_milli_c = 0;
    int32_t ntc_beta = 0;
    int32_t adc_max_raw = 4095;
    int battery_sta1_ext_line = -1;
    int battery_sta2_ext_line = -1;
    int battery_usb_det_ext_line = -1;
    int event_poll_interval_ms = 1000;
    int transition_stable_count = 3;
    int32_t battery_low_mv = 3400;
    int32_t battery_high_mv = 4200;
    int32_t battery_hysteresis_mv = 200;
    int32_t temperature_low_milli_c = 0;
    int32_t temperature_low_recover_milli_c = 5000;
    int32_t temperature_high_milli_c = 60000;
    int32_t temperature_recover_milli_c = 55000;
    int usb_interrupt_debounce_ms = 80;
};

class BoardPowerManager {
public:
    using ReadExtLineFn = std::function<bool(int line_id, bool& logical_active)>;
    using StatusCallback = std::function<void(const PowerStatusSnapshot&)>;
    using EventCallback = std::function<void(PowerEvent event, const PowerStatusSnapshot&)>;
    struct Impl;

    BoardPowerManager(BoardPowerManagerConfig config, ReadExtLineFn read_ext_line);
    ~BoardPowerManager();

    void Initialize();
    void AddStatusChangedCallback(StatusCallback callback);
    void AddEventCallback(PowerEvent event, EventCallback callback);

    bool TryGetSnapshot(PowerStatusSnapshot& snapshot) const;
    bool TryIsUsbConnected(bool& usb_connected) const;
    bool GetBatteryLevel(int& level, bool& charging, bool& discharging) const;
    bool GetTemperature(float& temperature_c) const;
    void LogSnapshot(const char* source) const;
    void HandleUsbDetInterrupt(bool usb_det_raw);
    void NotifyStatusChanged();

private:
    void ProcessUsbDetDebounced();
    std::unique_ptr<Impl> impl_;
};

}  // namespace dualeye::power
