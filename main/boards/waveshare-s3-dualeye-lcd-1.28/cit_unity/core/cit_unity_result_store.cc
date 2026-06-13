#include "cit_unity_result_store.h"

namespace dualeye_cit_unity {

namespace {

char cit_unity_result_to_mark(CitTestResult result) {
    switch (result) {
    case CitTestResult::kPass:
        return 'P';
    case CitTestResult::kFail:
        return 'F';
    case CitTestResult::kUntested:
        return 'U';
    }
    return 'U';
}

}  // namespace

void CitUnityResultStore::Reset() {
    item_results_.fill(CitTestResult::kUntested);
    usb_mode_ = CitUsbMode::kTestMode;
}

void CitUnityResultStore::SetItemResult(HcitItemId id, CitTestResult result) {
    item_results_[static_cast<size_t>(id)] = result;
}

CitTestResult CitUnityResultStore::GetItemResult(HcitItemId id) const {
    return item_results_[static_cast<size_t>(id)];
}

char CitUnityResultStore::GetItemResultMark(HcitItemId id) const {
    return cit_unity_result_to_mark(GetItemResult(id));
}

char CitUnityResultStore::GetProfileSummaryMark(HcitProfileId id) const {
    const HcitProfile* profile = cit_unity_hcit_find_profile(id);
    if (profile == nullptr) {
        return 'U';
    }

    bool has_ready_autotest_item = false;
    bool has_fail = false;
    bool has_untested = false;
    for (size_t i = 0; i < profile->item_count; ++i) {
        const HcitMenuItem* item = cit_unity_hcit_find_item(profile->items[i]);
        if (item == nullptr || !item->include_in_autotest || item->availability != HcitItemAvailability::kReady) {
            continue;
        }

        has_ready_autotest_item = true;
        const CitTestResult result = GetItemResult(item->id);
        if (result == CitTestResult::kFail) {
            has_fail = true;
        } else if (result == CitTestResult::kUntested) {
            has_untested = true;
        }
    }

    if (!has_ready_autotest_item) {
        return 'U';
    }
    if (has_fail) {
        return 'F';
    }
    if (has_untested) {
        return 'U';
    }
    return 'P';
}

void CitUnityResultStore::ToggleUsbMode() {
    usb_mode_ = (usb_mode_ == CitUsbMode::kTestMode) ? CitUsbMode::kUserMode : CitUsbMode::kTestMode;
}

void CitUnityResultStore::SetUsbMode(CitUsbMode mode) {
    usb_mode_ = mode;
}

CitUsbMode CitUnityResultStore::GetUsbMode() const {
    return usb_mode_;
}

const char* CitUnityResultStore::GetUsbModeName() const {
    return usb_mode_ == CitUsbMode::kTestMode ? "TEST_MODE" : "USER_MODE";
}

CitUnityResultStore& cit_unity_result_store() {
    static CitUnityResultStore store;
    return store;
}

}  // namespace dualeye_cit_unity
