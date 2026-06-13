#pragma once

#include "cit_unity_hcit_registry.h"

#include <array>

namespace dualeye_cit_unity {

enum class CitTestResult : uint8_t {
    kUntested = 0,
    kPass,
    kFail,
};

enum class CitUsbMode : uint8_t {
    kTestMode = 0,
    kUserMode,
};

class CitUnityResultStore {
public:
    void Reset();
    void SetItemResult(HcitItemId id, CitTestResult result);
    CitTestResult GetItemResult(HcitItemId id) const;
    char GetItemResultMark(HcitItemId id) const;
    char GetProfileSummaryMark(HcitProfileId id) const;
    void ToggleUsbMode();
    void SetUsbMode(CitUsbMode mode);
    CitUsbMode GetUsbMode() const;
    const char* GetUsbModeName() const;

private:
    std::array<CitTestResult, static_cast<size_t>(HcitItemId::kCount)> item_results_ = {};
    CitUsbMode usb_mode_ = CitUsbMode::kTestMode;
};

CitUnityResultStore& cit_unity_result_store();

}  // namespace dualeye_cit_unity
