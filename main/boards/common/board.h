#ifndef BOARD_H
#define BOARD_H

#include <http.h>
#include <web_socket.h>
#include <mqtt.h>
#include <udp.h>
#include <cstddef>
#include <string>
#include <network_interface.h>

#include "led/led.h"
#include "extgpio/ext_gpio.h"
#include "extgpio/gpio_fabric.h"
#include "sensor/sensor.h"
#include "touchpad/touchpad.h"
#include "servo/servo.h"
#include "flash/external_flash.h"
#include "watchdog/hardware_watchdog.h"
#include "nfc/nfc.h"
#include "backlight.h"
#include "camera.h"
#include "assets.h"


void* create_board();
class AudioCodec;
class Display;
class GpioExt;
class Sensor;
class Touchpad;
class Servo;
class ExternalFlash;
class HardwareWatchdog;
class Nfc;
class ExtGpioFabric;
class Board {
private:
    Board(const Board&) = delete; // 禁用拷贝构造函数
    Board& operator=(const Board&) = delete; // 禁用赋值操作

protected:
    Board();
    std::string GenerateUuid();

    // 软件生成的设备唯一标识
    std::string uuid_;
    std::string sn_;

public:
    static constexpr size_t kMaxSnLength = 32;
    static constexpr size_t kTestSnLength = 16;

    static Board& GetInstance() {
        static Board* instance = static_cast<Board*>(create_board());
        return *instance;
    }

    virtual ~Board() = default;
    virtual std::string GetBoardType() = 0;
    virtual std::string GetUuid() { return uuid_; }
    virtual std::string GetSn() { return sn_; }
    virtual bool SetSn(const std::string& sn);
    virtual std::string GenerateSn(size_t length = kTestSnLength);
    virtual Backlight* GetBacklight() { return nullptr; }
    virtual Led* GetLed();
    virtual AudioCodec* GetAudioCodec() = 0;
    virtual bool GetTemperature(float& esp32temp);
    virtual Display* GetDisplay();
    virtual GpioExt* GetExtGpio();
    virtual ExtGpioFabric* GetGpioFabric();
    virtual Sensor* GetSensor();
    virtual Servo* GetServo();
    virtual Touchpad* GetTouchpad();
    virtual ExternalFlash* GetExternalFlash();
    virtual HardwareWatchdog* GetHardwareWatchdog();
    virtual Nfc* GetNfc();
    virtual Camera* GetCamera();
    virtual NetworkInterface* GetNetwork() = 0;
    virtual void StartNetwork() = 0;
    virtual const char* GetNetworkStateIcon() = 0;
    virtual bool GetBatteryLevel(int &level, bool& charging, bool& discharging);
    virtual std::string GetSystemInfoJson();
    virtual void SetPowerSaveMode(bool enabled) = 0;
    virtual std::string GetBoardJson() = 0;
    virtual std::string GetDeviceStatusJson() = 0;
};

#define DECLARE_BOARD(BOARD_CLASS_NAME) \
void* create_board() { \
    return new BOARD_CLASS_NAME(); \
}

#endif // BOARD_H
