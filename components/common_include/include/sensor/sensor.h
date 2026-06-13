#ifndef __SENSOR_H__
#define __SENSOR_H__

class Sensor {
public:
    virtual ~Sensor() = default;
};

class NoSensor : public Sensor {
public:
};
#endif  // __SENSOR_H__