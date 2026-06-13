#pragma once

#include <stddef.h>
#include <stdint.h>

namespace dualeye_cit_unity {

enum class HcitProfileId : uint8_t {
    kPcbaMain = 0,
    kSubBoardB1,
    kLcdPrecheck,
    kAssyMain,
    kDiagnostics,
    kCount,
};

enum class HcitItemId : uint16_t {
    kPcbaAutoTest = 0,
    kPcbaSpeaker,
    kPcbaSleepWake,
    kPcbaMicLoopback,
    kPcbaKeyPad,
    kPcbaChargeTest,
    kPcbaOtgUsb20,
    kPcbaLcdBacklight,
    kPcbaLcd,
    kPcbaNfc,
    kPcbaCapacitiveSensor,
    kPcbaAccelerationSensor,
    kPcbaMcuWingTest,
    kPcbaRgbLed,
    kPcbaWlan,
    kPcbaBluetooth,
    kSubBoardAutoTest,
    kSubBoardChargeTest,
    kSubBoardRgbLed,
    kSubBoardKeyPad,
    kLcdPrecheckLcd,
    kLcdPrecheckBacklight,
    kAssyAutoTest,
    kAssySpeaker,
    kAssySleepWake,
    kAssyMicLoopback,
    kAssyKeyPad,
    kAssyChargeTest,
    kAssyOtgUsb20,
    kAssyLcdBacklight,
    kAssyLcd,
    kAssyNfc,
    kAssyCapacitiveSensorCalibration,
    kAssyCapacitiveSensor,
    kAssyAccelerationSensorCalibration,
    kAssyAccelerationSensor,
    kAssyMcuWingTest,
    kAssyRgbLed,
    kAssyWlan,
    kAssyBluetooth,
    kVersion,
    kVersionGd,
    kUsbMode,
    kDiagSocSmoke,
    kDiagBootSingle,
    kDiagBootDouble,
    kDiagBootLong,
    kCount,
};

enum class HcitItemAvailability : uint8_t {
    kReady = 0,
    kPlanned,
    kInfo,
    kUnsupported,
};

struct HcitMenuItem {
    HcitItemId id;
    const char* key;
    const char* title;
    HcitItemAvailability availability;
    bool include_in_autotest;
    bool show_result;
    bool requires_manual_confirm;
};

struct HcitProfile {
    HcitProfileId id;
    const char* key;
    const char* title;
    const char* description;
    const HcitItemId* items;
    size_t item_count;
    bool show_in_version;
};

const HcitProfile* cit_unity_hcit_get_profiles(size_t* count);
const HcitProfile* cit_unity_hcit_find_profile(HcitProfileId id);
const HcitMenuItem* cit_unity_hcit_find_item(HcitItemId id);
const char* cit_unity_hcit_profile_title(HcitProfileId id);
const char* cit_unity_hcit_item_title(HcitItemId id);
const char* cit_unity_hcit_availability_label(HcitItemAvailability availability);
bool cit_unity_hcit_item_is_ready(HcitItemId id);
bool cit_unity_hcit_item_requires_manual_confirm(HcitItemId id);

}  // namespace dualeye_cit_unity
