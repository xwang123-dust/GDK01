#include "../core/cit_unity_hcit_registry.h"

#include <unity.h>

using namespace dualeye_cit_unity;

TEST_CASE("hcit registry marks implemented items ready", "[cit][registry]") {
    const HcitMenuItem* pcba_sleep = cit_unity_hcit_find_item(HcitItemId::kPcbaSleepWake);
    TEST_ASSERT_NOT_NULL(pcba_sleep);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kReady), static_cast<int>(pcba_sleep->availability));
    TEST_ASSERT_FALSE(pcba_sleep->include_in_autotest);

    const HcitMenuItem* pcba_nfc = cit_unity_hcit_find_item(HcitItemId::kPcbaNfc);
    TEST_ASSERT_NOT_NULL(pcba_nfc);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kReady), static_cast<int>(pcba_nfc->availability));

    const HcitMenuItem* pcba_touch = cit_unity_hcit_find_item(HcitItemId::kPcbaCapacitiveSensor);
    TEST_ASSERT_NOT_NULL(pcba_touch);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kReady), static_cast<int>(pcba_touch->availability));

    const HcitMenuItem* pcba_sensor = cit_unity_hcit_find_item(HcitItemId::kPcbaAccelerationSensor);
    TEST_ASSERT_NOT_NULL(pcba_sensor);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kReady), static_cast<int>(pcba_sensor->availability));

    const HcitMenuItem* pcba_servo = cit_unity_hcit_find_item(HcitItemId::kPcbaMcuWingTest);
    TEST_ASSERT_NOT_NULL(pcba_servo);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kReady), static_cast<int>(pcba_servo->availability));
    TEST_ASSERT_TRUE(pcba_servo->requires_manual_confirm);

    const HcitMenuItem* sub_rgb = cit_unity_hcit_find_item(HcitItemId::kSubBoardRgbLed);
    TEST_ASSERT_NOT_NULL(sub_rgb);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kReady), static_cast<int>(sub_rgb->availability));
}

TEST_CASE("hcit registry keeps unresolved items planned", "[cit][registry]") {
    const HcitMenuItem* pcba_otg = cit_unity_hcit_find_item(HcitItemId::kPcbaOtgUsb20);
    TEST_ASSERT_NOT_NULL(pcba_otg);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kPlanned), static_cast<int>(pcba_otg->availability));

    const HcitMenuItem* assy_otg = cit_unity_hcit_find_item(HcitItemId::kAssyOtgUsb20);
    TEST_ASSERT_NOT_NULL(assy_otg);
    TEST_ASSERT_EQUAL(static_cast<int>(HcitItemAvailability::kPlanned), static_cast<int>(assy_otg->availability));
}
