#include "battery_info_test.h"

#include <utility>

namespace dualeye_test {

BatteryInfoTest::BatteryInfoTest(SnapshotFn snapshot_fn)
    : snapshot_fn_(std::move(snapshot_fn)) {
}

void BatteryInfoTest::OnClick() {
    if (snapshot_fn_) {
        snapshot_fn_("boot_single_click_battery_test");
    }
}

}  // namespace dualeye_test
