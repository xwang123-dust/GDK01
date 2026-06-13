#include "aw93208_touch.h"

extern "C" {
#include "aw93208qnr_reg.h"
}

#include <utility>

#include "esp_log.h"
#include "freertos/task.h"

#define TAG "AW93208_TOUCH"

namespace {

const char* eventName(aw93208_event_id_t id) {
    switch (id) {
        case AW93208_EVENT_SINGLE_CLICK:
            return "single_click";
        case AW93208_EVENT_DOUBLE_CLICK:
            return "double_click";
        case AW93208_EVENT_TRIPLE_CLICK:
            return "triple_click";
        case AW93208_EVENT_PRESS:
            return "press";
        case AW93208_EVENT_LONG_PRESS:
            return "long_press";
        case AW93208_EVENT_SUPER_LONG_PRESS:
            return "super_long_press";
        case AW93208_EVENT_LONG_PRESS_LEAVE:
            return "long_press_leave";
        case AW93208_EVENT_LEFT_WAREDS:
            return "slide_left";
        case AW93208_EVENT_RIGHT_WAREDS:
            return "slide_right";
        case AW93208_EVENT_WEAR_IN:
            return "wear_in";
        case AW93208_EVENT_WEAR_OUT:
            return "wear_out";
        case AW93208_EVENT_UP_WAREDS:
            return "slide_up";
        case AW93208_EVENT_DOWN_WAREDS:
            return "slide_down";
        default:
            return "unknown";
    }
}

}  // namespace

Aw93208Touch* Aw93208Touch::s_instance_ = nullptr;

Aw93208Touch::Aw93208Touch(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin)
    : i2c_dev_handle_(nullptr),
      i2c_addr_(AW93208_I2C_ADDR_DEFAULT),
      int_pin_(int_pin),
      event_queue_(nullptr),
      task_handle_(nullptr),
      global_callback_(nullptr),
      global_ctx_(nullptr),
      chip_irq_callback_(nullptr),
      initialized_(false),
      irq_enabled_(false),
      aw_func_cfg_{} {
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = i2c_addr_,
        .scl_speed_hz = 400 * 1000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus_handle, &dev_cfg, &i2c_dev_handle_));

    gpio_config_t io_conf = {};
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pin_bit_mask = (1ULL << int_pin_);
    io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    s_instance_ = this;

    if (!init()) {
        ESP_LOGE(TAG, "AW93208 init failed");
    }
}

Aw93208Touch::~Aw93208Touch() {
    if (task_handle_ != nullptr) {
        vTaskDelete(task_handle_);
        task_handle_ = nullptr;
    }
    if (event_queue_ != nullptr) {
        vQueueDelete(event_queue_);
        event_queue_ = nullptr;
    }
    if (irq_enabled_) {
        gpio_isr_handler_remove(int_pin_);
    }
    gpio_reset_pin(int_pin_);

    if (i2c_dev_handle_ != nullptr) {
        i2c_master_bus_rm_device(i2c_dev_handle_);
        i2c_dev_handle_ = nullptr;
    }

    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
}

bool Aw93208Touch::writeReg(uint16_t reg, uint32_t data) {
    uint8_t tx_buf[6];
    tx_buf[0] = static_cast<uint8_t>((reg >> 8) & 0xFF);
    tx_buf[1] = static_cast<uint8_t>(reg & 0xFF);
    tx_buf[2] = static_cast<uint8_t>((data >> 24) & 0xFF);
    tx_buf[3] = static_cast<uint8_t>((data >> 16) & 0xFF);
    tx_buf[4] = static_cast<uint8_t>((data >> 8) & 0xFF);
    tx_buf[5] = static_cast<uint8_t>(data & 0xFF);

    esp_err_t err = i2c_master_transmit(i2c_dev_handle_, tx_buf, sizeof(tx_buf), 100);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "write reg 0x%04x failed: %s", reg, esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Aw93208Touch::readReg(uint16_t reg, uint32_t* data) {
    uint8_t tx_buf[2] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF)};
    uint8_t rx_buf[4] = {0};
    esp_err_t err = i2c_master_transmit_receive(i2c_dev_handle_, tx_buf, sizeof(tx_buf), rx_buf, sizeof(rx_buf), 100);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "read reg 0x%04x failed: %s", reg, esp_err_to_name(err));
        return false;
    }

    *data = (static_cast<uint32_t>(rx_buf[0]) << 24) |
            (static_cast<uint32_t>(rx_buf[1]) << 16) |
            (static_cast<uint32_t>(rx_buf[2]) << 8) |
            static_cast<uint32_t>(rx_buf[3]);
    return true;
}

bool Aw93208Touch::readRegs(uint16_t reg, uint8_t* data, size_t len) {
    uint8_t tx_buf[2] = {static_cast<uint8_t>(reg >> 8), static_cast<uint8_t>(reg & 0xFF)};
    esp_err_t err = i2c_master_transmit_receive(i2c_dev_handle_, tx_buf, sizeof(tx_buf), data, len, 100);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "read regs 0x%04x failed: %s", reg, esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Aw93208Touch::setupIrqInfrastructure() {
    event_queue_ = xQueueCreate(8, sizeof(uint32_t));
    if (event_queue_ == nullptr) {
        ESP_LOGE(TAG, "create event queue failed");
        return false;
    }

    BaseType_t task_ret = xTaskCreate(taskHandler, "aw93208_task", 2048, this, 6, &task_handle_);
    if (task_ret != pdPASS) {
        ESP_LOGE(TAG, "create task failed");
        return false;
    }

    gpio_set_intr_type(int_pin_, GPIO_INTR_NEGEDGE);

    esp_err_t isr_ret = gpio_install_isr_service(0);
    if (isr_ret != ESP_OK && isr_ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(isr_ret));
        return false;
    }

    ESP_ERROR_CHECK(gpio_isr_handler_add(int_pin_, irqHandler, this));
    irq_enabled_ = true;
    return true;
}

bool Aw93208Touch::init() {
    if (initialized_) {
        return true;
    }

    aw_func_cfg_.i2c_func.i2c_r = s_i2c_read;
    aw_func_cfg_.i2c_func.i2c_w = s_i2c_write;
    aw_func_cfg_.flash_func.flash_r = nullptr;
    aw_func_cfg_.flash_func.flash_w = nullptr;
    aw_func_cfg_.irq_init = s_irq_init;
    aw_func_cfg_.delay = s_delay;

    int32_t ret = aw93208qnr_init(&aw_func_cfg_);
    if (ret != AW_OK) {
        ESP_LOGE(TAG, "aw93208qnr_init failed: %ld", static_cast<long>(ret));
        return false;
    }

    if (!setupIrqInfrastructure()) {
        return false;
    }

    initialized_ = true;
    ESP_LOGI(TAG, "AW93208 init ok");
    return true;
}

bool Aw93208Touch::probe() {
    uint32_t chip_id = 0;
    if (!readReg(REG_CHIPID, &chip_id)) {
        return false;
    }
    return chip_id == AW93208QNR_CHIP_ID;
}

bool Aw93208Touch::softReset() {
    if (!writeReg(REG_MCFG, REG_SET_MCFG00)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(REG_MCFG_DELAY_MS));

    if (!writeReg(REG_RSTNALL, REG_RSTNALL_VAL)) {
        return false;
    }

    vTaskDelay(pdMS_TO_TICKS(5));
    return true;
}

bool Aw93208Touch::setActiveMode(bool active) {
    aw93208qnr_mode_operation_set(active ? AW93208QNR_ACTIVE_MODE : AW93208QNR_SLEEP_MODE);
    return true;
}

bool Aw93208Touch::updateFirmware(const uint8_t* fw_data, size_t fw_len) {
    (void)fw_data;
    (void)fw_len;
    ESP_LOGW(TAG, "updateFirmware(fw_data, fw_len) is not supported by official AW93208 MCU API");
    return false;
}

void Aw93208Touch::setEventCallback(aw93208_event_id_t event,
                                    std::function<void(const aw93208_event_t&)> callback) {
    if (event < AW93208_EVENT_MAX) {
        event_callbacks_[event] = std::move(callback);
    }
}

void Aw93208Touch::setGlobalEventCallback(aw93208_global_event_callback_t callback, void* user_ctx) {
    global_callback_ = std::move(callback);
    global_ctx_ = user_ctx;
}

void Aw93208Touch::aw93208_diff_get(uint32_t* p_diff) {
    if (p_diff == nullptr) {
        return;
    }

    int32_t diff[AW_CHANNEL_NUM_MAX] = {0};
    aw93208qnr_diff_get(diff);
    for (uint8_t i = 0; i < AW_CHANNEL_NUM_MAX; ++i) {
        p_diff[i] = static_cast<uint32_t>(diff[i]);
    }
}

void Aw93208Touch::aw93208_raw_get(uint32_t* p_raw) {
    if (p_raw == nullptr) {
        return;
    }

    for (uint8_t i = 0; i < AW_CHANNEL_NUM_MAX; ++i) {
        uint32_t raw = 0;
        if (!readReg(REG_RAW_CH0 + (i * AW_REG_STEP), &raw)) {
            p_raw[i] = 0;
            continue;
        }
        p_raw[i] = static_cast<uint32_t>(static_cast<int32_t>(raw) >> AW_REMOVE_DECIMAL_BITS);
    }
}

void Aw93208Touch::parseSlideEvent(aw93208_event_t* event, uint32_t bar_report, uint32_t sld_idx) {
    uint32_t prs_event = (bar_report >> AW93208QNR_PRESS_STAT_IDX) & AW93208QNR_PRESS_VALID_DAT;
    uint32_t btn_event = (bar_report >> AW93208QNR_CLICK_STAT_IDX) & AW93208QNR_CLICK_VALID_DAT;
    uint32_t sld_event = (bar_report >> AW93208QNR_SLIDE_STAT_IDX) & AW93208QNR_SLIDE_VALID_DAT;
    uint32_t btn_pos_x = (bar_report >> AW93208QNR_BTN_POS_X_IDX) & AW93208QNR_BTN_POS_MASK;
    uint32_t btn_pos_y = (bar_report >> AW93208QNR_BTN_POS_Y_IDX) & AW93208QNR_BTN_POS_MASK;
    uint32_t finger_type = (bar_report >> AW93208QNR_FINGER_TYPE_RST_IDX) & AW93208QNR_FINGER_TYPE_RST_MASK;

    ESP_LOGD(TAG,
             "bar_report sld=%lu raw=0x%08lx prs=%lu btn=%lu sld=%lu pos=(%lu,%lu) finger=%lu",
             static_cast<unsigned long>(sld_idx),
             static_cast<unsigned long>(bar_report),
             static_cast<unsigned long>(prs_event),
             static_cast<unsigned long>(btn_event),
             static_cast<unsigned long>(sld_event),
             static_cast<unsigned long>(btn_pos_x),
             static_cast<unsigned long>(btn_pos_y),
             static_cast<unsigned long>(finger_type));

    switch (btn_event) {
        case 1:
            event->single_click = 1;
            break;
        case 2:
            event->double_click = 1;
            break;
        case 3:
            event->triple_click = 1;
            break;
        default:
            break;
    }

    switch (prs_event) {
        case AW93208QNR_EVENT_PRESS:
            event->press = 1;
            break;
        case AW93208QNR_EVENT_PRESS_LONG:
            event->long_press = 1;
            break;
        case AW93208QNR_EVENT_PRESS_SUPER_LONG:
            event->super_long_press = 1;
            break;
        default:
            break;
    }

    switch (sld_event) {
        case AW93208QNR_EVENT_SLIDE_DIR_UP:
            event->up_wareds = 1;
            break;
        case AW93208QNR_EVENT_SLIDE_DIR_DOWN:
            event->down_wareds = 1;
            break;
        case AW93208QNR_EVENT_SLIDE_DIR_LEFT:
            event->left_wareds = 1;
            break;
        case AW93208QNR_EVENT_SLIDE_DIR_RIGHT:
            event->right_wareds = 1;
            break;
        default:
            break;
    }

    uint32_t move_distance = 0;
    if (readReg(REG_MOVE_DISTANCE_SLD0 + sld_idx * REG_SLD_INTERVAL, &move_distance)) {
        event->slide_distance = static_cast<int16_t>(move_distance & 0xFFFF);
    }
}

bool Aw93208Touch::isEventActive(const aw93208_event_t& event, aw93208_event_id_t id) {
    switch (id) {
        case AW93208_EVENT_SINGLE_CLICK:
            return event.single_click != 0;
        case AW93208_EVENT_DOUBLE_CLICK:
            return event.double_click != 0;
        case AW93208_EVENT_TRIPLE_CLICK:
            return event.triple_click != 0;
        case AW93208_EVENT_PRESS:
            return event.press != 0;
        case AW93208_EVENT_LONG_PRESS:
            return event.long_press != 0;
        case AW93208_EVENT_SUPER_LONG_PRESS:
            return event.super_long_press != 0;
        case AW93208_EVENT_LONG_PRESS_LEAVE:
            return event.long_press_leave != 0;
        case AW93208_EVENT_LEFT_WAREDS:
            return event.left_wareds != 0;
        case AW93208_EVENT_RIGHT_WAREDS:
            return event.right_wareds != 0;
        case AW93208_EVENT_WEAR_IN:
            return event.wear != 0;
        case AW93208_EVENT_WEAR_OUT:
            return event.wear_out != 0;
        case AW93208_EVENT_UP_WAREDS:
            return event.up_wareds != 0;
        case AW93208_EVENT_DOWN_WAREDS:
            return event.down_wareds != 0;
        default:
            return false;
    }
}

uint8_t Aw93208Touch::getEventValue(const aw93208_event_t& event, aw93208_event_id_t id) {
    switch (id) {
        case AW93208_EVENT_SINGLE_CLICK:
            return event.single_click;
        case AW93208_EVENT_DOUBLE_CLICK:
            return event.double_click;
        case AW93208_EVENT_TRIPLE_CLICK:
            return event.triple_click;
        case AW93208_EVENT_PRESS:
            return event.press;
        case AW93208_EVENT_LONG_PRESS:
            return event.long_press;
        case AW93208_EVENT_SUPER_LONG_PRESS:
            return event.super_long_press;
        case AW93208_EVENT_LONG_PRESS_LEAVE:
            return event.long_press_leave;
        case AW93208_EVENT_LEFT_WAREDS:
            return event.left_wareds;
        case AW93208_EVENT_RIGHT_WAREDS:
            return event.right_wareds;
        case AW93208_EVENT_WEAR_IN:
            return event.wear;
        case AW93208_EVENT_WEAR_OUT:
            return event.wear_out;
        case AW93208_EVENT_UP_WAREDS:
            return event.up_wareds;
        case AW93208_EVENT_DOWN_WAREDS:
            return event.down_wareds;
        default:
            return 0;
    }
}

void Aw93208Touch::parseAndDispatch(uint32_t irq_status) {
    aw93208_event_t event = {};

    event.irq_trigger = 1;

    if (irq_status & ((1U << REG_IRQSRC_PROXANYIRQ_BIT) |
                      (1U << REG_IRQSRC_EXITPROXANYIRQ_BIT) |
                      (1U << REG_IRQSRC_TOUCHANYIRQ_BIT) |
                      (1U << REG_IRQSRC_EXITTOUCHANYIRQ_BIT))) {
        uint32_t stat0 = 0;
        if (readReg(REG_STAT0, &stat0)) {
            event.prox_stat_th_0 = static_cast<uint8_t>(stat0 & 0xFF);
            event.prox_stat_th_1 = static_cast<uint8_t>((stat0 >> 8) & 0xFF);
        }
    }

    if (irq_status & (1U << REG_IRQSRC_WEARIRQ_BIT)) {
        uint32_t wear_state = 0;
        if (readReg(REG_WEAR_STATE, &wear_state)) {
            if ((wear_state & WEAR_STATE_MASK) != 0) {
                event.wear = 1;
            } else {
                event.wear_out = 1;
            }
        }
    }

    for (uint32_t i = REG_IRQSRC_SLD0IRQ_BIT; i <= REG_IRQSRC_SLD7IRQ_BIT; ++i) {
        if (((irq_status >> i) & 0x01U) == 0) {
            continue;
        }

        uint32_t bar_report = 0;
        uint32_t sld_idx = i - REG_IRQSRC_SLD0IRQ_BIT;
        if (readReg(REG_BAR_REPORT_SLD0 + sld_idx * REG_BAR_SLDX_STEP, &bar_report)) {
            parseSlideEvent(&event, bar_report, sld_idx);
        }
        break;
    }

    bool has_reported_event = false;
    for (int i = 0; i < AW93208_EVENT_MAX; ++i) {
        auto id = static_cast<aw93208_event_id_t>(i);
        if (!isEventActive(event, id)) {
            continue;
        }
        has_reported_event = true;
        ESP_LOGI(TAG,
                 "irq report: %s(%d)=%u irq_status=0x%08lx slide_distance=%ld prox=(%u,%u)",
                 eventName(id),
                 i,
                 getEventValue(event, id),
                 static_cast<unsigned long>(irq_status),
                 static_cast<long>(event.slide_distance),
                 static_cast<unsigned>(event.prox_stat_th_0),
                 static_cast<unsigned>(event.prox_stat_th_1));
    }
    if (!has_reported_event) {
        ESP_LOGD(TAG,
                 "irq report: no mapped key event irq_status=0x%08lx slide_distance=%ld prox=(%u,%u)",
                 static_cast<unsigned long>(irq_status),
                 static_cast<long>(event.slide_distance),
                 static_cast<unsigned>(event.prox_stat_th_0),
                 static_cast<unsigned>(event.prox_stat_th_1));
    }

    if (global_callback_) {
        global_callback_(event, global_ctx_);
    }

    for (int i = 0; i < AW93208_EVENT_MAX; ++i) {
        if (event_callbacks_[i] && isEventActive(event, static_cast<aw93208_event_id_t>(i))) {
            event_callbacks_[i](event);
        }
    }
}

void Aw93208Touch::handleIrqOnce() {
    uint32_t irq_status = 0;

    if (!readReg(REG_IRQSRC, &irq_status)) {
        return;
    }

    if (chip_irq_callback_ != nullptr) {
        chip_irq_callback_();
    }

    parseAndDispatch(irq_status);

    (void)writeReg(REG_CMD, REG_CMD_SEND_CLEND_CMD);
}

void Aw93208Touch::irqHandler(void* arg) {
    auto* self = static_cast<Aw93208Touch*>(arg);
    uint32_t signal = 1;
    BaseType_t hp_task_woken = pdFALSE;
    if (self != nullptr && self->event_queue_ != nullptr) {
        xQueueSendFromISR(self->event_queue_, &signal, &hp_task_woken);
    }
    if (hp_task_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

void Aw93208Touch::taskHandler(void* arg) {
    auto* self = static_cast<Aw93208Touch*>(arg);
    if (self == nullptr) {
        vTaskDelete(nullptr);
        return;
    }

    uint32_t signal = 0;
    while (true) {
        if (xQueueReceive(self->event_queue_, &signal, portMAX_DELAY) == pdTRUE) {
            self->handleIrqOnce();
        }
    }
}

int32_t Aw93208Touch::s_i2c_write(uint8_t* buf, uint32_t len) {
    if (s_instance_ == nullptr || s_instance_->i2c_dev_handle_ == nullptr || buf == nullptr || len == 0) {
        return -AW_ERR;
    }

    esp_err_t err = i2c_master_transmit(s_instance_->i2c_dev_handle_, buf, len, 100);
    return (err == ESP_OK) ? AW_OK : -AW_ERR;
}

int32_t Aw93208Touch::s_i2c_read(uint8_t* addr, uint8_t addr_len, uint8_t* data, uint32_t data_len) {
    if (s_instance_ == nullptr || s_instance_->i2c_dev_handle_ == nullptr ||
        addr == nullptr || data == nullptr || addr_len == 0 || data_len == 0) {
        return -AW_ERR;
    }

    esp_err_t err = i2c_master_transmit_receive(s_instance_->i2c_dev_handle_, addr, addr_len, data, data_len, 100);
    return (err == ESP_OK) ? AW_OK : -AW_ERR;
}

void Aw93208Touch::s_irq_init(void (*fun)(void)) {
    if (s_instance_ != nullptr) {
        s_instance_->chip_irq_callback_ = fun;
    }
}

void Aw93208Touch::s_delay(uint32_t ms) {
    vTaskDelay(pdMS_TO_TICKS(ms));
}
