#pragma once

#include <functional>

namespace dualeye_test {

class BatteryInfoTest {
public:
    using SnapshotFn = std::function<void(const char* source)>;

    explicit BatteryInfoTest(SnapshotFn snapshot_fn);
    void OnClick();

private:
    SnapshotFn snapshot_fn_;
};

}  // namespace dualeye_test

