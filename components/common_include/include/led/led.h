#ifndef __LED_H__
#define __LED_H__

class Led {
public:
    virtual ~Led() = default;
    // Set the led state based on the device state
    virtual void OnStateChanged() = 0;
};


class NoLed : public Led {
public:
    virtual void OnStateChanged() override {}
};

#endif // __LED_H__
