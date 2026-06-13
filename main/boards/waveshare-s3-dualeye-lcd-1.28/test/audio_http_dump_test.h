#pragma once

#include <functional>

namespace dualeye_test {

class AudioHttpDumpTest {
public:
    using SetEnabledFn = std::function<void(bool enabled)>;

    explicit AudioHttpDumpTest(SetEnabledFn set_enabled_fn);
    void Toggle();

private:
    SetEnabledFn set_enabled_fn_;
    bool enabled_ = false;
};

}  // namespace dualeye_test
