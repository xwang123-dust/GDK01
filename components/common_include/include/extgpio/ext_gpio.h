#ifndef __EXTERN_GPIO_H__
#define __EXTERN_GPIO_H__

class GpioExt {
public:
    virtual ~GpioExt() = default;
};


class NoExtGpio : public GpioExt {
public:
};

#endif // __EXTERN_GPIO_H__
