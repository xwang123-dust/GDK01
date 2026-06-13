#include "board_power_manager.h"

#include "adc_battery_monitor.h"

#include <cmath>
#include <utility>
#include <vector>

#include <driver/gpio.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_timer.h>

namespace dualeye::power {

namespace {

constexpr int kInvalidLine = -1;
constexpr int kInvalidGpio = -1;
constexpr int kSamples = 16;
constexpr int kUnknownCounter = 0;

const char* GetLogTag(const BoardPowerManagerConfig& config) {
    return config.log_tag != nullptr ? config.log_tag : "board_power_manager";
}

void DeleteAdcCalibrationHandle(adc_cali_handle_t handle) {
    if (handle == nullptr) {
        return;
    }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    (void)adc_cali_delete_scheme_curve_fitting(handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    (void)adc_cali_delete_scheme_line_fitting(handle);
#endif
}

}  // namespace

struct BoardPowerManager::Impl {
    struct EventCallbackSlot {
        PowerEvent event = PowerEvent::kUnknown;
        EventCallback callback = nullptr;
    };

    explicit Impl(BoardPowerManagerConfig cfg, ReadExtLineFn reader)
        : config(std::move(cfg)), read_ext_line(std::move(reader)) {
    }

    BoardPowerManagerConfig config;
    ReadExtLineFn read_ext_line;
    std::vector<StatusCallback> callbacks;
    std::vector<EventCallbackSlot> event_callbacks;
    adc_oneshot_unit_handle_t adc_handle = nullptr;
    adc_cali_handle_t adc_cali_handle = nullptr;
    std::unique_ptr<AdcBatteryMonitor> battery_monitor;
    esp_timer_handle_t event_timer = nullptr;
    esp_timer_handle_t usb_interrupt_timer = nullptr;
    PowerEvent current_power_scene = PowerEvent::kUnknown;
    PowerEvent pending_power_scene = PowerEvent::kUnknown;
    int pending_power_scene_count = kUnknownCounter;
    PowerEvent current_temperature_scene = PowerEvent::kUnknown;
    PowerEvent pending_temperature_scene = PowerEvent::kUnknown;
    int pending_temperature_scene_count = kUnknownCounter;
    bool usb_state_known = false;
    bool usb_connected = false;
    bool pending_usb_det_raw = true;
};

BoardPowerManager::BoardPowerManager(BoardPowerManagerConfig config, ReadExtLineFn read_ext_line)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(read_ext_line))) {
}

BoardPowerManager::~BoardPowerManager() {
    if (!impl_) {
        return;
    }
    impl_->battery_monitor.reset();
    DeleteAdcCalibrationHandle(impl_->adc_cali_handle);
    impl_->adc_cali_handle = nullptr;
    if (impl_->adc_handle != nullptr) {
        (void)adc_oneshot_del_unit(impl_->adc_handle);
        impl_->adc_handle = nullptr;
    }
    if (impl_->event_timer != nullptr) {
        (void)esp_timer_stop(impl_->event_timer);
        (void)esp_timer_delete(impl_->event_timer);
        impl_->event_timer = nullptr;
    }
    if (impl_->usb_interrupt_timer != nullptr) {
        (void)esp_timer_stop(impl_->usb_interrupt_timer);
        (void)esp_timer_delete(impl_->usb_interrupt_timer);
        impl_->usb_interrupt_timer = nullptr;
    }
}

namespace {

bool ReadExtLineIfAvailable(const BoardPowerManager::ReadExtLineFn& read_ext_line,
                            int line_id,
                            std::optional<bool>& value) {
    if (!read_ext_line || line_id == kInvalidLine) {
        return false;
    }
    bool logical_active = false;
    if (!read_ext_line(line_id, logical_active)) {
        return false;
    }
    value = logical_active;
    return true;
}

bool ReadAdcAverageRaw(adc_oneshot_unit_handle_t adc_handle, adc_channel_t channel, int32_t& raw_avg, const char* tag) {
    if (adc_handle == nullptr) {
        return false;
    }

    int64_t raw_sum = 0;
    for (int i = 0; i < kSamples; ++i) {
        int raw = 0;
        if (adc_oneshot_read(adc_handle, channel, &raw) != ESP_OK) {
            ESP_LOGW(tag, "ADC read failed, channel=%d", static_cast<int>(channel));
            return false;
        }
        raw_sum += raw;
    }

    raw_avg = static_cast<int32_t>(raw_sum / kSamples);
    return true;
}

}  // namespace

void BoardPowerManager::Initialize() {
    const auto& config = impl_->config;
    const char* tag = GetLogTag(config);
    ESP_LOGI(tag,
             "Init battery ADC: batt_gpio=%d(ch=%d), ntc_gpio=%d(ch=%d), charge_pin=%d, sta1_line=%d, sta2_line=%d, usb_det_line=%d",
             config.battery_adc_gpio, config.battery_adc_channel,
             config.battery_ntc_adc_gpio, config.battery_ntc_adc_channel,
             config.battery_charge_detect_pin,
             config.battery_sta1_ext_line,
             config.battery_sta2_ext_line,
             config.battery_usb_det_ext_line);
    if (config.battery_sta1_ext_line == kInvalidLine &&
        config.battery_sta2_ext_line == kInvalidLine &&
        config.battery_usb_det_ext_line == kInvalidLine) {
        ESP_LOGI(tag, "Charge ext lines are disabled on this hardware revision, use ADC fallback only");
    }

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &impl_->adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(impl_->adc_handle,
                                               static_cast<adc_channel_t>(config.battery_adc_channel),
                                               &chan_cfg));
    if (config.battery_ntc_adc_gpio != kInvalidGpio) {
        ESP_ERROR_CHECK(adc_oneshot_config_channel(impl_->adc_handle,
                                                   static_cast<adc_channel_t>(config.battery_ntc_adc_channel),
                                                   &chan_cfg));
    } else {
        ESP_LOGI(tag, "Battery NTC is disabled, GPIO is reserved for PA pulse");
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .chan = static_cast<adc_channel_t>(config.battery_adc_channel),
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_cali_create_scheme_curve_fitting(&cali_cfg, &impl_->adc_cali_handle));
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_cali_create_scheme_line_fitting(&cali_cfg, &impl_->adc_cali_handle));
#else
#error "No ADC calibration scheme supported"
#endif

    impl_->battery_monitor = std::make_unique<AdcBatteryMonitor>(
        impl_->adc_handle,
        impl_->adc_cali_handle,
        static_cast<adc_channel_t>(config.battery_adc_channel),
        static_cast<float>(config.battery_upper_resistor),
        static_cast<float>(config.battery_lower_resistor),
        static_cast<gpio_num_t>(config.battery_charge_detect_pin));
    impl_->battery_monitor->OnChargingStatusChanged([this](bool /*is_charging*/) {
        NotifyStatusChanged();
    });

    esp_timer_create_args_t timer_args = {
        .callback = [](void* arg) {
            auto* self = static_cast<BoardPowerManager*>(arg);
            self->NotifyStatusChanged();
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "board_power_evt",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&timer_args, &impl_->event_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(impl_->event_timer, impl_->config.event_poll_interval_ms * 1000ULL));

    esp_timer_create_args_t usb_timer_args = {
        .callback = [](void* arg) {
            auto* self = static_cast<BoardPowerManager*>(arg);
            self->ProcessUsbDetDebounced();
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "board_usb_irq",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&usb_timer_args, &impl_->usb_interrupt_timer));

    if (config.battery_charge_detect_pin == kInvalidGpio) {
        ESP_LOGI(tag, "Charge detect gpio is NC, charge status prefers ext lines (STA1/STA2/USB_DET)");
    }
}

void BoardPowerManager::AddStatusChangedCallback(StatusCallback callback) {
    if (callback) {
        impl_->callbacks.push_back(std::move(callback));
    }
}

void BoardPowerManager::AddEventCallback(PowerEvent event, EventCallback callback) {
    if (callback) {
        impl_->event_callbacks.push_back({event, std::move(callback)});
    }
}

namespace {

const char* PowerEventName(PowerEvent event) {
    switch (event) {
    case PowerEvent::kUnknown:
        return "unknown";
    case PowerEvent::kBatteryCritical:
        return "battery_critical";
    case PowerEvent::kBatteryLow:
        return "battery_low";
    case PowerEvent::kBatteryNormal:
        return "battery_normal";
    case PowerEvent::kBatteryHigh:
        return "battery_high";
    case PowerEvent::kUsbBatteryCritical:
        return "usb_battery_critical";
    case PowerEvent::kUsbBatteryLow:
        return "usb_battery_low";
    case PowerEvent::kUsbBatteryNormal:
        return "usb_battery_normal";
    case PowerEvent::kUsbBatteryHigh:
        return "usb_battery_high";
    case PowerEvent::kUsbConnected:
        return "usb_connected";
    case PowerEvent::kUsbDisconnected:
        return "usb_disconnected";
    case PowerEvent::kTemperatureLow:
        return "temperature_low";
    case PowerEvent::kTemperatureNormal:
        return "temperature_normal";
    case PowerEvent::kTemperatureHigh:
        return "temperature_high";
    }
    return "unknown";
}

PowerStatusSnapshot ReadChargeStateFromExt(const BoardPowerManager::Impl& impl) {
    std::optional<bool> usb_det_raw;
    std::optional<bool> sta1;
    std::optional<bool> sta2;

    (void)ReadExtLineIfAvailable(impl.read_ext_line, impl.config.battery_usb_det_ext_line, usb_det_raw);
    (void)ReadExtLineIfAvailable(impl.read_ext_line, impl.config.battery_sta1_ext_line, sta1);
    (void)ReadExtLineIfAvailable(impl.read_ext_line, impl.config.battery_sta2_ext_line, sta2);

    PowerStatusSnapshot snapshot = ResolveChargeState(usb_det_raw, sta1, sta2);
    if (!snapshot.charge_state_valid && sta1.has_value() && sta2.has_value()) {
        ESP_LOGW(GetLogTag(impl.config), "Invalid STA combo: sta1=%d sta2=%d", sta1.value(), sta2.value());
    } else if (snapshot.charge_state_valid && !sta1.has_value() && !sta2.has_value() && usb_det_raw.has_value() &&
               snapshot.usb_connected) {
        ESP_LOGW(GetLogTag(impl.config), "USB_DET only, STA unavailable");
    }
    return snapshot;
}

bool TryPopulateChargeState(const BoardPowerManager::Impl& impl, PowerStatusSnapshot& snapshot) {
    snapshot = ReadChargeStateFromExt(impl);
    if (snapshot.charge_state_valid) {
        return true;
    }
    if (!impl.battery_monitor) {
        return false;
    }
    snapshot.valid = true;
    snapshot.charge_state_valid = true;
    snapshot.charging = impl.battery_monitor->IsCharging();
    snapshot.discharging = impl.battery_monitor->IsDischarging();
    snapshot.usb_connected = snapshot.charging || !snapshot.discharging;
    return true;
}

bool ReadBatteryVoltageMv(const BoardPowerManager::Impl& impl, int32_t& battery_mv) {
    if (impl.adc_cali_handle == nullptr) {
        return false;
    }

    int32_t raw_avg = 0;
    if (!ReadAdcAverageRaw(impl.adc_handle,
                           static_cast<adc_channel_t>(impl.config.battery_adc_channel),
                           raw_avg,
                           GetLogTag(impl.config))) {
        return false;
    }

    int adc_pin_mv = 0;
    if (adc_cali_raw_to_voltage(impl.adc_cali_handle, raw_avg, &adc_pin_mv) != ESP_OK) {
        ESP_LOGW(GetLogTag(impl.config), "ADC cali convert failed, raw=%" PRId32, raw_avg);
        return false;
    }

    battery_mv = static_cast<int32_t>(
        (static_cast<int64_t>(adc_pin_mv) * (impl.config.battery_upper_resistor + impl.config.battery_lower_resistor)) /
        impl.config.battery_lower_resistor);
    return true;
}

bool ReadNtcTemperatureMilliC(const BoardPowerManager::Impl& impl, int32_t& temperature_milli_c) {
    if (impl.config.battery_ntc_adc_gpio == kInvalidGpio) {
        return false;
    }

    int32_t raw_avg = 0;
    if (!ReadAdcAverageRaw(impl.adc_handle,
                           static_cast<adc_channel_t>(impl.config.battery_ntc_adc_channel),
                           raw_avg,
                           GetLogTag(impl.config))) {
        return false;
    }

    if (raw_avg <= 1 || raw_avg >= (impl.config.adc_max_raw - 1)) {
        ESP_LOGW(GetLogTag(impl.config), "NTC raw out of range: %" PRId32, raw_avg);
        return false;
    }

    const int32_t denominator = impl.config.adc_max_raw - raw_avg;
    const int32_t ntc_resistance = static_cast<int32_t>(
        (static_cast<int64_t>(impl.config.ntc_series_resistor) * raw_avg) / denominator);
    if (ntc_resistance <= 0) {
        return false;
    }

    const float nominal_kelvin =
        static_cast<float>(impl.config.ntc_nominal_temperature_milli_c) / 1000.0f + 273.15f;
    const float ln_ratio =
        logf(static_cast<float>(ntc_resistance) / static_cast<float>(impl.config.ntc_nominal_resistance));
    const float inv_kelvin = (1.0f / nominal_kelvin) + (ln_ratio / static_cast<float>(impl.config.ntc_beta));
    if (inv_kelvin <= 0.0f) {
        return false;
    }

    const float temp_c = (1.0f / inv_kelvin) - 273.15f;
    if (temp_c < -55.0f || temp_c > 150.0f) {
        ESP_LOGW(GetLogTag(impl.config), "NTC temp out of expected range: %.3fC", temp_c);
        return false;
    }

    temperature_milli_c = static_cast<int32_t>(temp_c * 1000.0f);
    return true;
}

PowerEvent ClassifyPowerScene(const BoardPowerManager::Impl& impl,
                              const PowerStatusSnapshot& snapshot,
                              PowerEvent current_scene) {
    if (!snapshot.has_battery_mv) {
        return PowerEvent::kUnknown;
    }

    const int32_t battery_mv = snapshot.battery_mv;
    const int32_t low_mv = impl.config.battery_low_mv;
    const int32_t high_mv = impl.config.battery_high_mv;
    const int32_t hysteresis_mv = impl.config.battery_hysteresis_mv;

    auto build_scene = [usb_connected = snapshot.usb_connected](PowerEvent no_usb, PowerEvent with_usb) {
        return usb_connected ? with_usb : no_usb;
    };

    switch (current_scene) {
    case PowerEvent::kBatteryLow:
    case PowerEvent::kUsbBatteryLow:
        if (battery_mv < (low_mv + hysteresis_mv)) {
            return build_scene(PowerEvent::kBatteryLow, PowerEvent::kUsbBatteryLow);
        }
        break;
    case PowerEvent::kBatteryHigh:
    case PowerEvent::kUsbBatteryHigh:
        if (battery_mv > (high_mv - hysteresis_mv)) {
            return build_scene(PowerEvent::kBatteryHigh, PowerEvent::kUsbBatteryHigh);
        }
        break;
    case PowerEvent::kBatteryNormal:
    case PowerEvent::kUsbBatteryNormal:
        if (battery_mv >= (low_mv - hysteresis_mv) && battery_mv <= (high_mv + hysteresis_mv)) {
            return build_scene(PowerEvent::kBatteryNormal, PowerEvent::kUsbBatteryNormal);
        }
        break;
    default:
        break;
    }

    if (battery_mv > high_mv) {
        return build_scene(PowerEvent::kBatteryHigh, PowerEvent::kUsbBatteryHigh);
    }
    if (battery_mv > low_mv) {
        return build_scene(PowerEvent::kBatteryNormal, PowerEvent::kUsbBatteryNormal);
    }
    if (battery_mv < low_mv) {
        return build_scene(PowerEvent::kBatteryLow, PowerEvent::kUsbBatteryLow);
    }
    return build_scene(PowerEvent::kBatteryNormal, PowerEvent::kUsbBatteryNormal);
}

PowerEvent ClassifyTemperatureScene(const BoardPowerManager::Impl& impl,
                                    const PowerStatusSnapshot& snapshot,
                                    PowerEvent current_scene) {
    if (!snapshot.has_temperature) {
        return PowerEvent::kUnknown;
    }

    if (current_scene == PowerEvent::kTemperatureLow &&
        snapshot.temperature_milli_c <= impl.config.temperature_low_recover_milli_c) {
        return PowerEvent::kTemperatureLow;
    }
    if (current_scene == PowerEvent::kTemperatureHigh &&
        snapshot.temperature_milli_c >= impl.config.temperature_recover_milli_c) {
        return PowerEvent::kTemperatureHigh;
    }
    if (snapshot.temperature_milli_c <= impl.config.temperature_low_milli_c) {
        return PowerEvent::kTemperatureLow;
    }
    if (snapshot.temperature_milli_c >= impl.config.temperature_high_milli_c) {
        return PowerEvent::kTemperatureHigh;
    }
    return PowerEvent::kTemperatureNormal;
}

bool ResolveStableEvent(PowerEvent candidate,
                        PowerEvent& current,
                        PowerEvent& pending,
                        int& pending_count,
                        int stable_count) {
    if (candidate == PowerEvent::kUnknown || candidate == current) {
        pending = PowerEvent::kUnknown;
        pending_count = kUnknownCounter;
        return false;
    }
    if (candidate != pending) {
        pending = candidate;
        pending_count = 1;
        return false;
    }
    pending_count++;
    if (pending_count < stable_count) {
        return false;
    }
    current = candidate;
    pending = PowerEvent::kUnknown;
    pending_count = kUnknownCounter;
    return true;
}

void DispatchStatusCallbacks(const BoardPowerManager::Impl& impl, const PowerStatusSnapshot& snapshot) {
    for (const auto& callback : impl.callbacks) {
        if (callback) {
            callback(snapshot);
        }
    }
}

void DispatchEventCallbacks(const BoardPowerManager::Impl& impl, PowerEvent event, const PowerStatusSnapshot& snapshot) {
    for (const auto& slot : impl.event_callbacks) {
        if (slot.event == event && slot.callback) {
            slot.callback(event, snapshot);
        }
    }
}

void DispatchUsbState(BoardPowerManager::Impl& impl, const PowerStatusSnapshot& snapshot) {
    if (!snapshot.charge_state_valid) {
        return;
    }
    const bool usb_connected = snapshot.usb_connected;
    if (impl.usb_state_known && impl.usb_connected == usb_connected) {
        return;
    }
    impl.usb_state_known = true;
    impl.usb_connected = usb_connected;
    DispatchEventCallbacks(impl,
                           usb_connected ? PowerEvent::kUsbConnected : PowerEvent::kUsbDisconnected,
                           snapshot);
}

}  // namespace

void BoardPowerManager::ProcessUsbDetDebounced() {
    auto& impl = *impl_;
    std::optional<bool> debounced_usb_det_raw;
    (void)ReadExtLineIfAvailable(impl.read_ext_line, impl.config.battery_usb_det_ext_line, debounced_usb_det_raw);
    if (!debounced_usb_det_raw.has_value()) {
        debounced_usb_det_raw = impl.pending_usb_det_raw;
    }
    const bool usb_connected = ResolveUsbConnectedFromDetRaw(debounced_usb_det_raw.value());

    ESP_LOGI(GetLogTag(impl.config),
             "USB_DET debounced: raw=%d usb_connected=%d",
             debounced_usb_det_raw.value(),
             usb_connected);

    if (impl.usb_state_known && impl.usb_connected == usb_connected) {
        return;
    }

    PowerStatusSnapshot snapshot = {};
    if (!TryGetSnapshot(snapshot)) {
        snapshot.charge_state_valid = true;
    }
    snapshot.usb_connected = usb_connected;
    snapshot.power_scene = ClassifyPowerScene(impl, snapshot, impl.current_power_scene);
    impl.usb_state_known = true;
    impl.usb_connected = usb_connected;
    DispatchEventCallbacks(impl,
                           usb_connected ? PowerEvent::kUsbConnected : PowerEvent::kUsbDisconnected,
                           snapshot);
    if (snapshot.power_scene != PowerEvent::kUnknown && snapshot.power_scene != impl.current_power_scene) {
        impl.current_power_scene = snapshot.power_scene;
        DispatchEventCallbacks(impl, snapshot.power_scene, snapshot);
        DispatchStatusCallbacks(impl, snapshot);
    }
}

bool BoardPowerManager::TryGetSnapshot(PowerStatusSnapshot& snapshot) const {
    snapshot = {};
    (void)TryPopulateChargeState(*impl_, snapshot);

    snapshot.has_battery_mv = ReadBatteryVoltageMv(*impl_, snapshot.battery_mv);
    if (impl_->battery_monitor) {
        snapshot.level_percent = impl_->battery_monitor->GetBatteryLevel();
        snapshot.has_level = true;
    }
    snapshot.has_temperature = ReadNtcTemperatureMilliC(*impl_, snapshot.temperature_milli_c);
    snapshot.power_scene = ClassifyPowerScene(*impl_, snapshot, impl_->current_power_scene);
    snapshot.temperature_scene = ClassifyTemperatureScene(*impl_, snapshot, impl_->current_temperature_scene);
    snapshot.valid = snapshot.charge_state_valid || snapshot.has_battery_mv || snapshot.has_level || snapshot.has_temperature;
    return snapshot.valid;
}

bool BoardPowerManager::TryIsUsbConnected(bool& usb_connected) const {
    PowerStatusSnapshot snapshot = {};
    if (!TryPopulateChargeState(*impl_, snapshot)) {
        return false;
    }
    usb_connected = snapshot.usb_connected;
    return true;
}

bool BoardPowerManager::GetBatteryLevel(int& level, bool& charging, bool& discharging) const {
    if (!impl_->battery_monitor) {
        return false;
    }

    PowerStatusSnapshot snapshot = {};
    (void)TryPopulateChargeState(*impl_, snapshot);
    level = impl_->battery_monitor->GetBatteryLevel();
    charging = snapshot.charging;
    discharging = snapshot.discharging;
    return true;
}

bool BoardPowerManager::GetTemperature(float& temperature_c) const {
    int32_t temperature_milli_c = 0;
    if (!ReadNtcTemperatureMilliC(*impl_, temperature_milli_c)) {
        return false;
    }
    temperature_c = static_cast<float>(temperature_milli_c) / 1000.0f;
    return true;
}

void BoardPowerManager::LogSnapshot(const char* source) const {
    PowerStatusSnapshot snapshot = {};
    (void)TryGetSnapshot(snapshot);

    const char* temp_status = (impl_->config.battery_ntc_adc_gpio == kInvalidGpio) ? "disabled" : "read_failed";
    if (snapshot.has_battery_mv && snapshot.has_temperature) {
        const int32_t abs_temp_mc = (snapshot.temperature_milli_c >= 0) ? snapshot.temperature_milli_c : -snapshot.temperature_milli_c;
        ESP_LOGI(GetLogTag(impl_->config),
                 "[%s] battery=%" PRId32 "mV level=%d%% usb=%d charge=%d discharge=%d temp=%" PRId32 ".%03" PRId32 "C",
                 source,
                 snapshot.battery_mv,
                 snapshot.has_level ? snapshot.level_percent : -1,
                 snapshot.usb_connected,
                 snapshot.charging,
                 snapshot.discharging,
                 snapshot.temperature_milli_c / 1000,
                 abs_temp_mc % 1000);
        ESP_LOGI(GetLogTag(impl_->config),
                 "[%s] power_scene=%s temperature_scene=%s",
                 source,
                 PowerEventName(snapshot.power_scene),
                 PowerEventName(snapshot.temperature_scene));
        return;
    }

    if (snapshot.has_battery_mv) {
        ESP_LOGW(GetLogTag(impl_->config),
                 "[%s] battery=%" PRId32 "mV level=%d%% usb=%d charge=%d discharge=%d temp=%s",
                 source,
                 snapshot.battery_mv,
                 snapshot.has_level ? snapshot.level_percent : -1,
                 snapshot.usb_connected,
                 snapshot.charging,
                 snapshot.discharging,
                 temp_status);
        return;
    }

    ESP_LOGW(GetLogTag(impl_->config),
             "[%s] battery=read_failed level=%d%% usb=%d charge=%d discharge=%d temp=%s",
             source,
             snapshot.has_level ? snapshot.level_percent : -1,
             snapshot.usb_connected,
             snapshot.charging,
             snapshot.discharging,
             temp_status);
}

void BoardPowerManager::HandleUsbDetInterrupt(bool usb_det_raw) {
    impl_->pending_usb_det_raw = usb_det_raw;
    ESP_LOGI(GetLogTag(impl_->config), "USB_DET interrupt: raw=%d", usb_det_raw);

    if (impl_->usb_interrupt_timer != nullptr) {
        (void)esp_timer_stop(impl_->usb_interrupt_timer);
        ESP_ERROR_CHECK(esp_timer_start_once(impl_->usb_interrupt_timer, impl_->config.usb_interrupt_debounce_ms * 1000ULL));
    }
}

void BoardPowerManager::NotifyStatusChanged() {
    PowerStatusSnapshot snapshot = {};
    if (!TryGetSnapshot(snapshot)) {
        return;
    }

    bool status_changed = false;
    if (ResolveStableEvent(snapshot.power_scene,
                           impl_->current_power_scene,
                           impl_->pending_power_scene,
                           impl_->pending_power_scene_count,
                           impl_->config.transition_stable_count)) {
        snapshot.power_scene = impl_->current_power_scene;
        ESP_LOGI(GetLogTag(impl_->config),
                 "Power event entered: %s",
                 PowerEventName(snapshot.power_scene));
        DispatchEventCallbacks(*impl_, snapshot.power_scene, snapshot);
        DispatchUsbState(*impl_, snapshot);
        status_changed = true;
    }

    if (ResolveStableEvent(snapshot.temperature_scene,
                           impl_->current_temperature_scene,
                           impl_->pending_temperature_scene,
                           impl_->pending_temperature_scene_count,
                           impl_->config.transition_stable_count)) {
        snapshot.temperature_scene = impl_->current_temperature_scene;
        ESP_LOGI(GetLogTag(impl_->config),
                 "Power event entered: %s",
                 PowerEventName(snapshot.temperature_scene));
        DispatchEventCallbacks(*impl_, snapshot.temperature_scene, snapshot);
        status_changed = true;
    }

    if (status_changed) {
        DispatchStatusCallbacks(*impl_, snapshot);
    }
}

}  // namespace dualeye::power
