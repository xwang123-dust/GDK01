#include "cit_unity_hcit_registry.h"

namespace dualeye_cit_unity {

namespace {

constexpr HcitMenuItem kMenuItems[] = {
    {HcitItemId::kPcbaAutoTest, "pcba_auto", "AUTO TEST", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kPcbaSpeaker, "pcba_speaker", "Speaker", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaSleepWake, "pcba_sleep_wake", "Sleep/Wake", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kPcbaMicLoopback, "pcba_mic_loopback", "Mic Loopback", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaKeyPad, "pcba_keypad", "KeyPad", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kPcbaChargeTest, "pcba_charge", "Charge Test", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaOtgUsb20, "pcba_otg_usb20", "OTG-USB 2.0", HcitItemAvailability::kPlanned, true, true, true},
    {HcitItemId::kPcbaLcdBacklight, "pcba_lcd_backlight", "LCD Backlight", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaLcd, "pcba_lcd", "LCD", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaNfc, "pcba_nfc", "NFC", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kPcbaCapacitiveSensor, "pcba_cap_sensor", "Capacitive Sensor", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kPcbaAccelerationSensor, "pcba_acc_sensor", "Acceleration Sensor", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kPcbaMcuWingTest, "pcba_mcu_wing", "MCU Wing Test", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaRgbLed, "pcba_rgb_led", "RGB LED", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kPcbaWlan, "pcba_wlan", "WLAN", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kPcbaBluetooth, "pcba_bluetooth", "Bluetooth", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kSubBoardAutoTest, "sub_auto", "AUTO TEST", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kSubBoardChargeTest, "sub_charge", "Charge Test", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kSubBoardRgbLed, "sub_rgb_led", "RGB LED", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kSubBoardKeyPad, "sub_keypad", "KeyPad", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kLcdPrecheckLcd, "lcd_precheck_lcd", "LCD", HcitItemAvailability::kReady, false, true, true},
    {HcitItemId::kLcdPrecheckBacklight, "lcd_precheck_backlight", "LCD Backlight", HcitItemAvailability::kReady, false, true, true},
    {HcitItemId::kAssyAutoTest, "assy_auto", "AUTO TEST", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kAssySpeaker, "assy_speaker", "Speaker", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssySleepWake, "assy_sleep_wake", "Sleep/Wake", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kAssyMicLoopback, "assy_mic_loopback", "Mic Loopback", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssyKeyPad, "assy_keypad", "KeyPad", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyChargeTest, "assy_charge", "Charge Test", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssyOtgUsb20, "assy_otg_usb20", "OTG-USB 2.0", HcitItemAvailability::kPlanned, true, true, true},
    {HcitItemId::kAssyLcdBacklight, "assy_lcd_backlight", "LCD Backlight", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssyLcd, "assy_lcd", "LCD", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssyNfc, "assy_nfc", "NFC", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyCapacitiveSensorCalibration, "assy_cap_sensor_cal", "Capacitive Sensor Calibration", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyCapacitiveSensor, "assy_cap_sensor", "Capacitive Sensor", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyAccelerationSensorCalibration, "assy_acc_sensor_cal", "Acceleration Sensor Calibration", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyAccelerationSensor, "assy_acc_sensor", "Acceleration Sensor", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyMcuWingTest, "assy_mcu_wing", "MCU Wing Test", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssyRgbLed, "assy_rgb_led", "RGB LED", HcitItemAvailability::kReady, true, true, true},
    {HcitItemId::kAssyWlan, "assy_wlan", "WLAN", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kAssyBluetooth, "assy_bluetooth", "Bluetooth", HcitItemAvailability::kReady, true, true, false},
    {HcitItemId::kVersion, "version", "Version", HcitItemAvailability::kInfo, false, false, false},
    {HcitItemId::kVersionGd, "version_gd", "Version_GD", HcitItemAvailability::kInfo, false, false, false},
    {HcitItemId::kUsbMode, "usb_mode", "USB Mode", HcitItemAvailability::kReady, false, false, false},
    {HcitItemId::kDiagSocSmoke, "diag_soc_smoke", "SOC Smoke", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kDiagBootSingle, "diag_boot_single", "BOOT Single Click", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kDiagBootDouble, "diag_boot_double", "BOOT Double Click", HcitItemAvailability::kReady, false, true, false},
    {HcitItemId::kDiagBootLong, "diag_boot_long", "BOOT Long Press", HcitItemAvailability::kReady, false, true, false},
};

constexpr HcitItemId kPcbaProfileItems[] = {
    HcitItemId::kPcbaAutoTest,
    HcitItemId::kPcbaSpeaker,
    HcitItemId::kPcbaSleepWake,
    HcitItemId::kPcbaMicLoopback,
    HcitItemId::kPcbaKeyPad,
    HcitItemId::kPcbaChargeTest,
    HcitItemId::kPcbaOtgUsb20,
    HcitItemId::kPcbaLcdBacklight,
    HcitItemId::kPcbaLcd,
    HcitItemId::kPcbaNfc,
    HcitItemId::kPcbaCapacitiveSensor,
    HcitItemId::kPcbaAccelerationSensor,
    HcitItemId::kPcbaMcuWingTest,
    HcitItemId::kPcbaRgbLed,
    HcitItemId::kPcbaWlan,
    HcitItemId::kPcbaBluetooth,
};

constexpr HcitItemId kSubBoardProfileItems[] = {
    HcitItemId::kSubBoardAutoTest,
    HcitItemId::kSubBoardChargeTest,
    HcitItemId::kSubBoardRgbLed,
    HcitItemId::kSubBoardKeyPad,
};

constexpr HcitItemId kLcdPrecheckProfileItems[] = {
    HcitItemId::kLcdPrecheckLcd,
    HcitItemId::kLcdPrecheckBacklight,
};

constexpr HcitItemId kAssyProfileItems[] = {
    HcitItemId::kAssyAutoTest,
    HcitItemId::kAssySpeaker,
    HcitItemId::kAssySleepWake,
    HcitItemId::kAssyMicLoopback,
    HcitItemId::kAssyKeyPad,
    HcitItemId::kAssyChargeTest,
    HcitItemId::kAssyOtgUsb20,
    HcitItemId::kAssyLcdBacklight,
    HcitItemId::kAssyLcd,
    HcitItemId::kAssyNfc,
    HcitItemId::kAssyCapacitiveSensorCalibration,
    HcitItemId::kAssyCapacitiveSensor,
    HcitItemId::kAssyAccelerationSensorCalibration,
    HcitItemId::kAssyAccelerationSensor,
    HcitItemId::kAssyMcuWingTest,
    HcitItemId::kAssyRgbLed,
    HcitItemId::kAssyWlan,
    HcitItemId::kAssyBluetooth,
};

constexpr HcitItemId kDiagnosticsProfileItems[] = {
    HcitItemId::kDiagSocSmoke,
    HcitItemId::kDiagBootSingle,
    HcitItemId::kDiagBootDouble,
    HcitItemId::kDiagBootLong,
};

constexpr HcitProfile kProfiles[] = {
    {HcitProfileId::kPcbaMain, "pcba_main", "PCBA Main", "PCBA HCIT menu", kPcbaProfileItems, sizeof(kPcbaProfileItems) / sizeof(kPcbaProfileItems[0]), true},
    {HcitProfileId::kSubBoardB1, "subboard_b1", "SubBoard B1", "B1 HCIT menu", kSubBoardProfileItems, sizeof(kSubBoardProfileItems) / sizeof(kSubBoardProfileItems[0]), true},
    {HcitProfileId::kLcdPrecheck, "lcd_precheck", "LCD Precheck", "LCD precheck menu", kLcdPrecheckProfileItems, sizeof(kLcdPrecheckProfileItems) / sizeof(kLcdPrecheckProfileItems[0]), false},
    {HcitProfileId::kAssyMain, "assy_main", "ASSY Main", "ASSY HCIT menu", kAssyProfileItems, sizeof(kAssyProfileItems) / sizeof(kAssyProfileItems[0]), true},
    {HcitProfileId::kDiagnostics, "diagnostics", "Diagnostics", "Service diagnostics menu", kDiagnosticsProfileItems, sizeof(kDiagnosticsProfileItems) / sizeof(kDiagnosticsProfileItems[0]), false},
};

}  // namespace

const HcitProfile* cit_unity_hcit_get_profiles(size_t* count) {
    if (count != nullptr) {
        *count = sizeof(kProfiles) / sizeof(kProfiles[0]);
    }
    return kProfiles;
}

const HcitProfile* cit_unity_hcit_find_profile(HcitProfileId id) {
    for (const auto& profile : kProfiles) {
        if (profile.id == id) {
            return &profile;
        }
    }
    return nullptr;
}

const HcitMenuItem* cit_unity_hcit_find_item(HcitItemId id) {
    for (const auto& item : kMenuItems) {
        if (item.id == id) {
            return &item;
        }
    }
    return nullptr;
}

const char* cit_unity_hcit_profile_title(HcitProfileId id) {
    const HcitProfile* profile = cit_unity_hcit_find_profile(id);
    return profile != nullptr ? profile->title : "Unknown";
}

const char* cit_unity_hcit_item_title(HcitItemId id) {
    const HcitMenuItem* item = cit_unity_hcit_find_item(id);
    return item != nullptr ? item->title : "Unknown";
}

const char* cit_unity_hcit_availability_label(HcitItemAvailability availability) {
    switch (availability) {
    case HcitItemAvailability::kReady:
        return "ready";
    case HcitItemAvailability::kPlanned:
        return "planned";
    case HcitItemAvailability::kInfo:
        return "info";
    case HcitItemAvailability::kUnsupported:
        return "unsupported";
    }
    return "unknown";
}

bool cit_unity_hcit_item_is_ready(HcitItemId id) {
    const HcitMenuItem* item = cit_unity_hcit_find_item(id);
    return item != nullptr && item->availability == HcitItemAvailability::kReady;
}

bool cit_unity_hcit_item_requires_manual_confirm(HcitItemId id) {
    const HcitMenuItem* item = cit_unity_hcit_find_item(id);
    return item != nullptr && item->requires_manual_confirm;
}

}  // namespace dualeye_cit_unity
