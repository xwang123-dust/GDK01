#include "aw933xx_touch.h"

#include <algorithm>
#include <cstring>
#include <vector>

extern "C" {
#include "official/aw933xx.h"
#include "official/aw_cap.h"
}

#define AW933XX_SKIP_REG_ACCESS_TABLE 1
#include "aw933xx_reg.h"

#ifdef AW933XX_EVENT_PRESS
#undef AW933XX_EVENT_PRESS
#endif

#include "esp_log.h"
#include "esp_err.h"
#include "freertos/task.h"

#define TAG "AW933XX"

namespace {

constexpr uint32_t kI2cTimeoutMs = 100;
constexpr uint32_t kI2cRetries = AW_I2C_RETRIES;
constexpr uint32_t kI2cRetryDelayMs = AW_I2C_RETRIES_DELAY;
constexpr uint32_t kIrqMaskApproach = (1U << REG_IRQSRC_CLOSEANYIRQ_BIT) | (1U << REG_IRQSRC_FARANYIRQ_BIT);

Aw933xxTouch* g_active_instance = nullptr;
i2c_master_dev_handle_t g_i2c_dev_handle = nullptr;
void (*g_official_irq_cb)(void) = nullptr;

bool WriteRegRaw(AW_U16 reg, AW_U32 data) {
    if (g_i2c_dev_handle == nullptr) {
        return false;
    }

    uint8_t tx_buf[6] = {
        static_cast<uint8_t>((reg >> 8) & 0xFF),
        static_cast<uint8_t>(reg & 0xFF),
        static_cast<uint8_t>((data >> 24) & 0xFF),
        static_cast<uint8_t>((data >> 16) & 0xFF),
        static_cast<uint8_t>((data >> 8) & 0xFF),
        static_cast<uint8_t>(data & 0xFF),
    };
 
    for (uint32_t i = 0; i < kI2cRetries; ++i) {
        if (i2c_master_transmit(g_i2c_dev_handle, tx_buf, sizeof(tx_buf), kI2cTimeoutMs) == ESP_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kI2cRetryDelayMs));
    }

    return false;
}

bool ReadRegRaw(AW_U16 reg, AW_U32* data) {
    if (g_i2c_dev_handle == nullptr || data == nullptr) {
        return false;
    }

    uint8_t tx_buf[2] = {
        static_cast<uint8_t>((reg >> 8) & 0xFF),
        static_cast<uint8_t>(reg & 0xFF),
    };
    uint8_t rx_buf[4] = {0};

    for (uint32_t i = 0; i < kI2cRetries; ++i) {
        if (i2c_master_transmit_receive(g_i2c_dev_handle, tx_buf, sizeof(tx_buf), rx_buf, sizeof(rx_buf),
                                        kI2cTimeoutMs) == ESP_OK) {
            *data = (static_cast<uint32_t>(rx_buf[0]) << 24) |
                    (static_cast<uint32_t>(rx_buf[1]) << 16) |
                    (static_cast<uint32_t>(rx_buf[2]) << 8) |
                    static_cast<uint32_t>(rx_buf[3]);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kI2cRetryDelayMs));
    }

    return false;
}

bool WriteRegsRaw(AW_U16 reg, const AW_U8* data, size_t len) {
    if (g_i2c_dev_handle == nullptr || data == nullptr || len == 0) {
        return false;
    }

    std::vector<uint8_t> tx(len + 2);
    tx[0] = static_cast<uint8_t>((reg >> 8) & 0xFF);
    tx[1] = static_cast<uint8_t>(reg & 0xFF);
    std::memcpy(tx.data() + 2, data, len);

    for (uint32_t i = 0; i < kI2cRetries; ++i) {
        if (i2c_master_transmit(g_i2c_dev_handle, tx.data(), tx.size(), kI2cTimeoutMs) == ESP_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kI2cRetryDelayMs));
    }

    return false;
}

bool ReadRegsRaw(AW_U16 reg, AW_U8* data, size_t len) {
    if (g_i2c_dev_handle == nullptr || data == nullptr || len == 0) {
        return false;
    }

    uint8_t tx_buf[2] = {
        static_cast<uint8_t>((reg >> 8) & 0xFF),
        static_cast<uint8_t>(reg & 0xFF),
    };

    for (uint32_t i = 0; i < kI2cRetries; ++i) {
        if (i2c_master_transmit_receive(g_i2c_dev_handle, tx_buf, sizeof(tx_buf), data, len, kI2cTimeoutMs) == ESP_OK) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kI2cRetryDelayMs));
    }

    return false;
}

AW_S32 PortI2cRead(AW_U16 reg_addr, AW_U32* reg_data) {
    return ReadRegRaw(reg_addr, reg_data) ? AW_OK : -AW_ERR;
}

AW_S32 PortI2cWrite(AW_U16 reg_addr, AW_U32 reg_data) {
    return WriteRegRaw(reg_addr, reg_data) ? AW_OK : -AW_ERR;
}

AW_S32 PortI2cReadSeq(AW_U16 addr, AW_U8* data, AW_U32 len) {
    return ReadRegsRaw(addr, data, len) ? AW_OK : -AW_ERR;
}

AW_S32 PortI2cWriteSeq(AW_U16 addr, AW_U8* data, AW_U32 len) {
    return WriteRegsRaw(addr, data, len) ? AW_OK : -AW_ERR;
}

void PortSetIrqCb(void (*cb)(void)) {
    g_official_irq_cb = cb;
}

void PortDelay(AW_U32 ms) {
    vTaskDelay(pdMS_TO_TICKS(ms));
}

const aw_i2c_func_t kI2cFuncs = {
    .i2c_read = PortI2cRead,
    .i2c_write = PortI2cWrite,
    .i2c_read_seq = PortI2cReadSeq,
    .i2c_write_seq = PortI2cWriteSeq,
};

const aw_func_t kAwFuncs = {
    .i2c_func = &kI2cFuncs,
    .flash_func = nullptr,
    .set_irq_cb = PortSetIrqCb,
    .reset = nullptr,
    .delay = PortDelay,
};

} // namespace

Aw933xxTouch::Aw933xxTouch(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin,
                           std::function<bool(bool)> touch_vcc_ctrl)
    : i2c_dev_handle_(nullptr),
      i2c_addr_(AW933XX_I2C_ADDR_DEFAULT),
      int_pin_(int_pin),
      touch_vcc_ctrl_(std::move(touch_vcc_ctrl)),
      event_queue_(nullptr),
      task_handle_(nullptr),
      last_status_{},
      last_wear_state_(0),
      initialized_(false),
      global_callback_(nullptr),
      global_ctx_(nullptr),
      event_callbacks_{} {
    if (touch_vcc_ctrl_) {
        bool low_ok = touch_vcc_ctrl_(false);
        // Conservative boot sequence: keep the "drive low once" behavior, then recover to enabled state.
        bool high_ok = touch_vcc_ctrl_(true);
        ESP_LOGI(TAG, "TOUCH_VCC_EN boot pulse low->high in ctor: low=%s high=%s",
                 low_ok ? "ok" : "failed", high_ok ? "ok" : "failed");
    }

    ESP_LOGI(TAG, "Initialize AW933XX touch addr=0x%02x", i2c_addr_);

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = i2c_addr_,
        .scl_speed_hz = 400 * 1000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus_handle, &dev_cfg, &i2c_dev_handle_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c add device failed: %s", esp_err_to_name(err));
        return;
    }

    if (!init()) {
        ESP_LOGE(TAG, "AW933XX init failed");
    }
}

Aw933xxTouch::~Aw933xxTouch() {
    initialized_ = false;

    if (int_pin_ >= 0 && int_pin_ < GPIO_NUM_MAX) {
        gpio_isr_handler_remove(int_pin_);
    }

    if (task_handle_) {
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
    }
    if (event_queue_) {
        vQueueDelete(event_queue_);
        event_queue_ = nullptr;
    }

    if (int_pin_ >= 0 && int_pin_ < GPIO_NUM_MAX) {
        gpio_reset_pin(int_pin_);
    }

    if (i2c_dev_handle_) {
        i2c_master_bus_rm_device(i2c_dev_handle_);
        i2c_dev_handle_ = nullptr;
    }

    if (g_active_instance == this) {
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
    }
}

bool Aw933xxTouch::writeReg(uint16_t reg, uint32_t data) {
    return WriteRegRaw(reg, data);
}

bool Aw933xxTouch::readReg(uint16_t reg, uint32_t* data) {
    if (data == nullptr) {
        return false;
    }
    AW_U32 val = 0;
    if (!ReadRegRaw(reg, &val)) {
        return false;
    }
    *data = static_cast<uint32_t>(val);
    return true;
}

bool Aw933xxTouch::writeRegs(uint16_t reg, const uint8_t* data, size_t len) {
    return WriteRegsRaw(reg, data, len);
}

bool Aw933xxTouch::readRegs(uint16_t reg, uint8_t* data, size_t len) {
    return ReadRegsRaw(reg, data, len);
}

bool Aw933xxTouch::checkChipId() {
    uint32_t chip = 0;
    if (!readReg(REG_CHIP_ID0, &chip)) {
        return false;
    }

    switch (chip) {
        case AW93303_CHIP_ID:
        case AW93303BFOR_CHIP_ID:
        case AW93305_CHIP_ID:
        case AW93305BFOR_CHIP_ID:
        case AW93307_CHIP_ID:
        case AW93310_CHIP_ID:
        case AW93312_CHIP_ID:
            ESP_LOGI(TAG, "chip id: 0x%08lx", chip);
            return true;
        default:
            ESP_LOGE(TAG, "unknown chip id: 0x%08lx", chip);
            return false;
    }
}

bool Aw933xxTouch::probe() {
    return checkChipId();
}

bool Aw933xxTouch::softReset() {
    return aw933xx_sw_rst() == AW_OK;
}

bool Aw933xxTouch::setActiveMode(bool active) {
    if (!initialized_) {
        return false;
    }
    aw933xx_mode_switch(active ? AW933XX_ACTIVE_MODE : AW933XX_SLEEP_MODE);
    return true;
}

void Aw933xxTouch::setEventCallback(aw933xx_event_id_t event,
                                    std::function<void(const aw933xx_event_t&)> callback) {
    if (event < AW933XX_EVENT_MAX) {
        event_callbacks_[event] = callback;
    }
}

void Aw933xxTouch::setGlobalEventCallback(aw933xx_global_event_callback_t callback, void* user_ctx) {
    global_callback_ = callback;
    global_ctx_ = user_ctx;
}

void Aw933xxTouch::resetEvent(aw933xx_event_t* event) {
    std::memset(event, 0, sizeof(*event));
}

void Aw933xxTouch::parseApproachState(uint32_t irqsrc, aw933xx_event_t* event) {
    if ((irqsrc & kIrqMaskApproach) == 0 || event == nullptr) {
        return;
    }

    uint32_t status0 = 0;
    uint32_t status1 = 0;
    if (!readReg(REG_STAT0, &status0) || !readReg(REG_STAT1, &status1)) {
        return;
    }

    for (size_t ch = 0; ch < last_status_.size(); ++ch) {
        uint8_t new_status = static_cast<uint8_t>(((status0 >> ch) & 0x1) | (((status1 >> ch) & 0x1) << 1));
        if (new_status != last_status_[ch]) {
            if (new_status == 0) {
                event->approach_far_mask |= static_cast<uint16_t>(1U << ch);
            } else if (new_status == 1 || new_status == 3) {
                event->approach_near_mask |= static_cast<uint16_t>(1U << ch);
            }
        }
        last_status_[ch] = new_status;
    }
}

bool Aw933xxTouch::isEventActive(const aw933xx_event_t& event, aw933xx_event_id_t id) {
    switch (id) {
        case AW933XX_EVENT_SINGLE_CLICK:
            return event.single_click != 0;
        case AW933XX_EVENT_DOUBLE_CLICK:
            return event.double_click != 0;
        case AW933XX_EVENT_TRIPLE_CLICK:
            return event.triple_click != 0;
        case AW933XX_EVENT_PRESS:
            return event.press != 0;
        case AW933XX_EVENT_LONG_PRESS:
            return event.long_press != 0;
        case AW933XX_EVENT_SUPER_LONG_PRESS:
            return event.super_long_press != 0;
        case AW933XX_EVENT_LEFT_WAREDS:
            return event.left_wareds != 0;
        case AW933XX_EVENT_RIGHT_WAREDS:
            return event.right_wareds != 0;
        case AW933XX_EVENT_UP_WAREDS:
            return event.up_wareds != 0;
        case AW933XX_EVENT_DOWN_WAREDS:
            return event.down_wareds != 0;
        case AW933XX_EVENT_WEAR_IN:
            return event.wear_in != 0;
        case AW933XX_EVENT_WEAR_OUT:
            return event.wear_out != 0;
        case AW933XX_EVENT_APPROACH_NEAR:
            return event.approach_near_mask != 0;
        case AW933XX_EVENT_APPROACH_FAR:
            return event.approach_far_mask != 0;
        default:
            return false;
    }
}

uint32_t Aw933xxTouch::getEventValue(const aw933xx_event_t& event, aw933xx_event_id_t id) {
    switch (id) {
        case AW933XX_EVENT_SINGLE_CLICK:
            return event.single_click;
        case AW933XX_EVENT_DOUBLE_CLICK:
            return event.double_click;
        case AW933XX_EVENT_TRIPLE_CLICK:
            return event.triple_click;
        case AW933XX_EVENT_PRESS:
            return event.press;
        case AW933XX_EVENT_LONG_PRESS:
            return event.long_press;
        case AW933XX_EVENT_SUPER_LONG_PRESS:
            return event.super_long_press;
        case AW933XX_EVENT_LEFT_WAREDS:
            return event.left_wareds;
        case AW933XX_EVENT_RIGHT_WAREDS:
            return event.right_wareds;
        case AW933XX_EVENT_UP_WAREDS:
            return event.up_wareds;
        case AW933XX_EVENT_DOWN_WAREDS:
            return event.down_wareds;
        case AW933XX_EVENT_WEAR_IN:
            return event.wear_in;
        case AW933XX_EVENT_WEAR_OUT:
            return event.wear_out;
        case AW933XX_EVENT_APPROACH_NEAR:
            return event.approach_near_mask;
        case AW933XX_EVENT_APPROACH_FAR:
            return event.approach_far_mask;
        default:
            return 0;
    }
}

void Aw933xxTouch::dispatchCallbacks(const aw933xx_event_t& event) {
    for (int i = 0; i < AW933XX_EVENT_MAX; ++i) {
        aw933xx_event_id_t id = static_cast<aw933xx_event_id_t>(i);
        if (isEventActive(event, id) && event_callbacks_[i]) {
            ESP_LOGI(TAG, "event %d active, value=%lu", i, getEventValue(event, id));
            event_callbacks_[i](event);
        }
    }

    if (global_callback_) {
        global_callback_(event, global_ctx_);
    }
}

void Aw933xxTouch::irqProcess() {
    if (g_official_irq_cb == nullptr) {
        return;
    }

    g_official_irq_cb();

    AW_U32 irqsrc = 0;
    if (aw933xx_get_last_irqsrc(&irqsrc) != AW_OK || irqsrc == 0) {
        return;
    }

    struct aw933xx_event drv_event = {0};
    if (aw933xx_get_last_event(&drv_event) != AW_OK) {
        return;
    }

    aw933xx_event_t event;
    resetEvent(&event);
    event.irq_trigger = 1;

    if (drv_event.click == 1) {
        event.single_click = 1;
    } else if (drv_event.click == 2) {
        event.double_click = 1;
    } else if (drv_event.click == 3) {
        event.triple_click = 1;
    }

    event.press = drv_event.press ? 1 : 0;
    event.long_press = drv_event.long_press ? 1 : 0;
    event.super_long_press = drv_event.super_long_press ? 1 : 0;
    event.left_wareds = drv_event.left_wareds ? 1 : 0;
    event.right_wareds = drv_event.right_wareds ? 1 : 0;
    event.up_wareds = drv_event.up_wareds ? 1 : 0;
    event.down_wareds = drv_event.down_wareds ? 1 : 0;
    event.btn_pos_x = drv_event.btn_pos_x;
    event.btn_pos_y = drv_event.btn_pos_y;

    event.wear = drv_event.wear;
    if (drv_event.wear != last_wear_state_) {
        if (drv_event.wear == 1) {
            event.wear_in = 1;
        } else if (drv_event.wear == 0) {
            event.wear_out = 1;
        }
        last_wear_state_ = drv_event.wear;
    }

    parseApproachState(irqsrc, &event);
    dispatchCallbacks(event);
}

void Aw933xxTouch::irqHandler(void* arg) {
    auto* self = static_cast<Aw933xxTouch*>(arg);
    uint32_t notify = 1;
    if (self->event_queue_ != nullptr) {
        xQueueSendFromISR(self->event_queue_, &notify, nullptr);
    }
}

void Aw933xxTouch::taskHandler(void* arg) {
    auto* self = static_cast<Aw933xxTouch*>(arg);
    uint32_t notify = 0;

    while (true) {
        if (xQueueReceive(self->event_queue_, &notify, portMAX_DELAY) == pdTRUE) {
            self->irqProcess();
        }
    }
}

bool Aw933xxTouch::init() {
    if (initialized_) {
        return true;
    }

    if (g_active_instance != nullptr && g_active_instance != this) {
        ESP_LOGE(TAG, "official aw933xx driver supports only one active instance");
        return false;
    }

    g_active_instance = this;
    g_i2c_dev_handle = i2c_dev_handle_;
    g_official_irq_cb = nullptr;

    std::fill(last_status_.begin(), last_status_.end(), 0);
    last_wear_state_ = 0;

    AW_S32 ret = aw933xx_init(&kAwFuncs);
    if (ret != AW_OK) {
        ESP_LOGE(TAG, "aw933xx_init failed: %ld", static_cast<long>(ret));
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
        return false;
    }

    event_queue_ = xQueueCreate(10, sizeof(uint32_t));
    if (event_queue_ == nullptr) {
        ESP_LOGE(TAG, "create event queue failed");
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
        return false;
    }

    BaseType_t task_ok = xTaskCreate(taskHandler, "aw933xx_task", 2048, this, 10, &task_handle_);
    if (task_ok != pdPASS) {
        ESP_LOGE(TAG, "create event task failed");
        vQueueDelete(event_queue_);
        event_queue_ = nullptr;
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
        return false;
    }

    if (int_pin_ < 0 || int_pin_ >= GPIO_NUM_MAX) {
        ESP_LOGE(TAG, "invalid touch int pin: %d", static_cast<int>(int_pin_));
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
        vQueueDelete(event_queue_);
        event_queue_ = nullptr;
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
        return false;
    }

    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_NEGEDGE;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pin_bit_mask = (1ULL << int_pin_);
    esp_err_t err = gpio_config(&io_conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
        vQueueDelete(event_queue_);
        event_queue_ = nullptr;
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
        return false;
    }

    static bool isr_service_installed = false;
    if (!isr_service_installed) {
        err = gpio_install_isr_service(ESP_INTR_FLAG_LEVEL1);
        if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
            isr_service_installed = true;
        } else {
            ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(err));
            vTaskDelete(task_handle_);
            task_handle_ = nullptr;
            vQueueDelete(event_queue_);
            event_queue_ = nullptr;
            g_active_instance = nullptr;
            g_i2c_dev_handle = nullptr;
            g_official_irq_cb = nullptr;
            return false;
        }
    }

    err = gpio_isr_handler_add(int_pin_, irqHandler, this);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_isr_handler_add failed: %s", esp_err_to_name(err));
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
        vQueueDelete(event_queue_);
        event_queue_ = nullptr;
        g_active_instance = nullptr;
        g_i2c_dev_handle = nullptr;
        g_official_irq_cb = nullptr;
        return false;
    }

    initialized_ = true;
    ESP_LOGI(TAG, "AW933XX init success (official core)");
    return true;
}

bool Aw933xxTouch::readDiff(int32_t* diff, size_t count) {
    if (!initialized_ || diff == nullptr) {
        return false;
    }

    AW_S32 raw[AW_CHANNEL_NUM_MAX] = {0};
    if (aw933xx_read_diff(raw) != AW_OK) {
        return false;
    }

    size_t ch_count = std::min(count, static_cast<size_t>(AW_CHANNEL_NUM_MAX));
    for (size_t i = 0; i < ch_count; ++i) {
        diff[i] = raw[i];
    }
    return true;
}

bool Aw933xxTouch::readBase(int32_t* base, size_t count) {
    if (!initialized_ || base == nullptr) {
        return false;
    }

    AW_S32 raw[AW_CHANNEL_NUM_MAX] = {0};
    if (aw933xx_read_base(raw) != AW_OK) {
        return false;
    }

    size_t ch_count = std::min(count, static_cast<size_t>(AW_CHANNEL_NUM_MAX));
    for (size_t i = 0; i < ch_count; ++i) {
        base[i] = raw[i];
    }
    return true;
}
