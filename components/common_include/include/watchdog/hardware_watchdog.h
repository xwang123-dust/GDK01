#ifndef __HARDWARE_WATCHDOG_H__
#define __HARDWARE_WATCHDOG_H__

#include <stdint.h>

class HardwareWatchdog {
public:
    virtual ~HardwareWatchdog() = default;

    virtual bool IsReady() const = 0;
    virtual bool IsFaultLatched() const = 0;
    virtual uint32_t GetPeriodMs() const = 0;
    virtual uint32_t GetHighTimeMs() const = 0;
    virtual bool GetDefaultHighLevel() const = 0;
};

class NoHardwareWatchdog : public HardwareWatchdog {
public:
    bool IsReady() const override { return false; }
    bool IsFaultLatched() const override { return false; }
    uint32_t GetPeriodMs() const override { return 0; }
    uint32_t GetHighTimeMs() const override { return 0; }
    bool GetDefaultHighLevel() const override { return false; }
};

#endif // __HARDWARE_WATCHDOG_H__
