#ifndef __TOUCHPAD_H__
#define __TOUCHPAD_H__

class Touchpad{
public:
    virtual ~Touchpad() = default;
};

class NoTouchPad : public Touchpad{
public:
};

#endif
