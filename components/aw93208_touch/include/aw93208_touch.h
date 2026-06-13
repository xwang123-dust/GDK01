#ifndef AW93208_TOUCH_H
#define AW93208_TOUCH_H

#include <array>
#include <cstddef>
#include <functional>
#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "touchpad/touchpad.h"
extern "C" {
#include "aw93208qnr.h"
}

// Default I2C address (7-bit)
#define AW93208_I2C_ADDR_DEFAULT 0x12

typedef enum {
    AW93208_EVENT_SINGLE_CLICK = 0,
    AW93208_EVENT_DOUBLE_CLICK,
    AW93208_EVENT_TRIPLE_CLICK,
    AW93208_EVENT_LONG_PRESS,
    AW93208_EVENT_SUPER_LONG_PRESS,
    AW93208_EVENT_LONG_PRESS_LEAVE,
    AW93208_EVENT_LEFT_WAREDS,
    AW93208_EVENT_RIGHT_WAREDS,
    AW93208_EVENT_WEAR_IN,
    AW93208_EVENT_WEAR_OUT,
    AW93208_EVENT_UP_WAREDS,
    AW93208_EVENT_DOWN_WAREDS,
    AW93208_EVENT_PRESS,
    AW93208_EVENT_MAX,
} aw93208_event_id_t;

typedef struct {
    uint8_t single_click;
    uint8_t double_click;
    uint8_t triple_click;
    uint8_t press;
    uint8_t long_press;
    uint8_t super_long_press;
    uint8_t long_press_leave;
    uint8_t left_wareds;
    uint8_t right_wareds;
    uint8_t wear;
    uint8_t wear_out;
    uint8_t up_wareds;
    uint8_t down_wareds;
    uint8_t event_backup1;
    uint8_t event_backup2;
    uint8_t irq_trigger;
    uint8_t prox_stat_th_0;
    uint8_t prox_stat_th_1;
    int32_t slide_distance;
} aw93208_event_t;

typedef std::function<void(const aw93208_event_t& event, void* user_ctx)> aw93208_global_event_callback_t;

class Aw93208Touch : public Touchpad {
public:
    Aw93208Touch(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin);
    ~Aw93208Touch();

    bool init();

    void setEventCallback(aw93208_event_id_t event, std::function<void(const aw93208_event_t&)> callback);
    void setGlobalEventCallback(aw93208_global_event_callback_t callback, void* user_ctx = nullptr);

    void aw93208_diff_get(uint32_t* p_diff);
    void aw93208_raw_get(uint32_t* p_raw);

    // Compatibility aliases for old aw9320x naming.
    void aw9320x_diff_get(uint32_t* p_diff) { aw93208_diff_get(p_diff); }
    void aw9320x_raw_get(uint32_t* p_raw) { aw93208_raw_get(p_raw); }

    bool softReset();
    bool probe();
    bool setActiveMode(bool active);
    bool updateFirmware(const uint8_t* fw_data, size_t fw_len);

private:
    i2c_master_dev_handle_t i2c_dev_handle_;
    uint8_t i2c_addr_;
    gpio_num_t int_pin_;

    QueueHandle_t event_queue_;
    TaskHandle_t task_handle_;

    aw93208_global_event_callback_t global_callback_;
    void* global_ctx_;

    std::array<std::function<void(const aw93208_event_t&)>, AW93208_EVENT_MAX> event_callbacks_;

    void (*chip_irq_callback_)(void);
    bool initialized_;
    bool irq_enabled_;
    struct aw93208qnr_func aw_func_cfg_;

    bool writeReg(uint16_t reg, uint32_t data);
    bool readReg(uint16_t reg, uint32_t* data);
    bool readRegs(uint16_t reg, uint8_t* data, size_t len);

    bool setupIrqInfrastructure();
    void handleIrqOnce();
    void parseAndDispatch(uint32_t irq_status);
    void parseSlideEvent(aw93208_event_t* event, uint32_t bar_report, uint32_t sld_idx);

    bool isEventActive(const aw93208_event_t& event, aw93208_event_id_t id);
    uint8_t getEventValue(const aw93208_event_t& event, aw93208_event_id_t id);

    static void irqHandler(void* arg);
    static void taskHandler(void* arg);

    // Official-driver callbacks
    static int32_t s_i2c_write(uint8_t* buf, uint32_t len);
    static int32_t s_i2c_read(uint8_t* addr, uint8_t addr_len, uint8_t* data, uint32_t data_len);
    static void s_irq_init(void (*fun)(void));
    static void s_delay(uint32_t ms);

    static Aw93208Touch* s_instance_;
};

#endif  // AW93208_TOUCH_H
