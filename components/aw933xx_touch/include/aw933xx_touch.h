#ifndef AW933XX_TOUCH_H
#define AW933XX_TOUCH_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "touchpad/touchpad.h"

#define AW933XX_I2C_ADDR_DEFAULT 0x12

typedef enum {
    AW933XX_EVENT_SINGLE_CLICK = 0,
    AW933XX_EVENT_DOUBLE_CLICK,
    AW933XX_EVENT_TRIPLE_CLICK,
    AW933XX_EVENT_PRESS,
    AW933XX_EVENT_LONG_PRESS,
    AW933XX_EVENT_SUPER_LONG_PRESS,
    AW933XX_EVENT_LEFT_WAREDS,
    AW933XX_EVENT_RIGHT_WAREDS,
    AW933XX_EVENT_UP_WAREDS,
    AW933XX_EVENT_DOWN_WAREDS,
    AW933XX_EVENT_WEAR_IN,
    AW933XX_EVENT_WEAR_OUT,
    AW933XX_EVENT_APPROACH_NEAR,
    AW933XX_EVENT_APPROACH_FAR,
    AW933XX_EVENT_MAX,
} aw933xx_event_id_t;

typedef struct {
    uint8_t single_click;
    uint8_t double_click;
    uint8_t triple_click;

    uint8_t press;
    uint8_t long_press;
    uint8_t super_long_press;

    uint8_t left_wareds;
    uint8_t right_wareds;
    uint8_t up_wareds;
    uint8_t down_wareds;

    uint8_t wear;
    uint8_t wear_in;
    uint8_t wear_out;

    uint8_t btn_pos_x;
    uint8_t btn_pos_y;

    uint16_t approach_near_mask;
    uint16_t approach_far_mask;

    uint8_t irq_trigger;
} aw933xx_event_t;

typedef std::function<void(const aw933xx_event_t& event, void* user_ctx)> aw933xx_global_event_callback_t;

class Aw933xxTouch : public Touchpad {
public:
    Aw933xxTouch(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin,
                 std::function<bool(bool)> touch_vcc_ctrl = nullptr);
    ~Aw933xxTouch();

    bool init();
    bool probe();
    bool softReset();
    bool setActiveMode(bool active);

    void setEventCallback(aw933xx_event_id_t event, std::function<void(const aw933xx_event_t&)> callback);
    void setGlobalEventCallback(aw933xx_global_event_callback_t callback, void* user_ctx = nullptr);

    bool readDiff(int32_t* diff, size_t count);
    bool readBase(int32_t* base, size_t count);

private:
    i2c_master_dev_handle_t i2c_dev_handle_;
    uint8_t i2c_addr_;
    gpio_num_t int_pin_;
    std::function<bool(bool)> touch_vcc_ctrl_;

    QueueHandle_t event_queue_;
    TaskHandle_t task_handle_;

    std::array<uint8_t, 12> last_status_;
    uint8_t last_wear_state_;
    bool initialized_;

    aw933xx_global_event_callback_t global_callback_;
    void* global_ctx_;
    std::array<std::function<void(const aw933xx_event_t&)>, AW933XX_EVENT_MAX> event_callbacks_;

    bool writeReg(uint16_t reg, uint32_t data);
    bool readReg(uint16_t reg, uint32_t* data);
    bool writeRegs(uint16_t reg, const uint8_t* data, size_t len);
    bool readRegs(uint16_t reg, uint8_t* data, size_t len);

    bool checkChipId();
    void resetEvent(aw933xx_event_t* event);
    void parseApproachState(uint32_t irqsrc, aw933xx_event_t* event);
    void dispatchCallbacks(const aw933xx_event_t& event);
    void irqProcess();

    bool isEventActive(const aw933xx_event_t& event, aw933xx_event_id_t id);
    uint32_t getEventValue(const aw933xx_event_t& event, aw933xx_event_id_t id);

    static void irqHandler(void* arg);
    static void taskHandler(void* arg);
};

#endif
