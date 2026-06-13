#ifndef __SERVO_H__
#define __SERVO_H__

class Servo{
public:
    virtual ~Servo() = default;
};
    
class NoServo : public Servo{
public:
};

#endif
