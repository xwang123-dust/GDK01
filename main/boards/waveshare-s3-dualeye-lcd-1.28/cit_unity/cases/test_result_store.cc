#include "../core/cit_unity_hcit_registry.h"
#include "../core/cit_unity_result_store.h"

#include <unity.h>

using namespace dualeye_cit_unity;

TEST_CASE("result store summary ignores sleep wake and planned items", "[cit][result_store]") {
    CitUnityResultStore& store = cit_unity_result_store();
    store.Reset();

    const HcitProfile* profile = cit_unity_hcit_find_profile(HcitProfileId::kPcbaMain);
    TEST_ASSERT_NOT_NULL(profile);

    for (size_t i = 0; i < profile->item_count; ++i) {
        const HcitMenuItem* item = cit_unity_hcit_find_item(profile->items[i]);
        TEST_ASSERT_NOT_NULL(item);
        if (item->availability == HcitItemAvailability::kReady && item->include_in_autotest) {
            store.SetItemResult(item->id, CitTestResult::kPass);
        }
    }

    store.SetItemResult(HcitItemId::kPcbaSleepWake, CitTestResult::kFail);
    store.SetItemResult(HcitItemId::kPcbaOtgUsb20, CitTestResult::kFail);

    TEST_ASSERT_EQUAL_CHAR('P', store.GetProfileSummaryMark(HcitProfileId::kPcbaMain));
}

TEST_CASE("result store summary reports failure on ready autotest item", "[cit][result_store]") {
    CitUnityResultStore& store = cit_unity_result_store();
    store.Reset();

    const HcitProfile* profile = cit_unity_hcit_find_profile(HcitProfileId::kAssyMain);
    TEST_ASSERT_NOT_NULL(profile);

    for (size_t i = 0; i < profile->item_count; ++i) {
        const HcitMenuItem* item = cit_unity_hcit_find_item(profile->items[i]);
        TEST_ASSERT_NOT_NULL(item);
        if (item->availability == HcitItemAvailability::kReady && item->include_in_autotest) {
            store.SetItemResult(item->id, CitTestResult::kPass);
        }
    }

    store.SetItemResult(HcitItemId::kAssyNfc, CitTestResult::kFail);
    TEST_ASSERT_EQUAL_CHAR('F', store.GetProfileSummaryMark(HcitProfileId::kAssyMain));
}

TEST_CASE("result store toggles usb mode", "[cit][result_store]") {
    CitUnityResultStore& store = cit_unity_result_store();
    store.Reset();

    TEST_ASSERT_EQUAL(static_cast<int>(CitUsbMode::kTestMode), static_cast<int>(store.GetUsbMode()));
    TEST_ASSERT_EQUAL_STRING("TEST_MODE", store.GetUsbModeName());

    store.ToggleUsbMode();
    TEST_ASSERT_EQUAL(static_cast<int>(CitUsbMode::kUserMode), static_cast<int>(store.GetUsbMode()));
    TEST_ASSERT_EQUAL_STRING("USER_MODE", store.GetUsbModeName());
}
