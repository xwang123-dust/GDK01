#include "et6408_gpio.h"

#include "esp_err.h"
#include "esp_log.h"

#define TAG "ET6408"

static Et6408GpioExpander *s_gpio_expander = nullptr;
static bool s_initialized = false;
static i2c_master_bus_handle_t s_bus_handle = nullptr;
static gpio_num_t s_int_pin = GPIO_NUM_NC;
static gpio_num_t s_reset_pin = GPIO_NUM_NC;
static uint8_t s_i2c_addr = ET6408_I2C_ADDR_DEFAULT;
static uint8_t s_output_mode = ET6408_OUTPUT_MODE_DEFAULT;
static et6408_init_config_t s_init_cfg = {};
static bool s_has_init_cfg = false;

inline static uint8_t pin_index(et6408_port_t port, et6408_pin_t pin) {
    return (port == ET6408_PORT_0) ? static_cast<uint8_t>(pin) : 0;
}

static Et6408GpioExpander& et6408_get_instance(i2c_master_bus_handle_t bus_handle,
                                               gpio_num_t int_pin,
                                               gpio_num_t reset_pin,
                                               uint8_t i2c_addr,
                                               uint8_t output_mode) {
    static Et6408GpioExpander instance(bus_handle, int_pin, reset_pin, i2c_addr, output_mode);
    s_gpio_expander = &instance;
    return instance;
}

GpioExt* et6408_get_gpio_ext(void)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "et6408_get_gpio_ext called before initialization");
        return nullptr;
    }
    return &et6408_get_instance(s_bus_handle, s_int_pin, s_reset_pin, s_i2c_addr, s_output_mode);
}

Et6408GpioExpander::Et6408GpioExpander(i2c_master_bus_handle_t bus_handle,
                                       gpio_num_t int_pin,
                                       gpio_num_t reset_pin,
                                       uint8_t i2c_addr,
                                       uint8_t output_mode)
    : i2c_handle_(nullptr)
    , i2c_addr_(i2c_addr)
    , output_mode_(output_mode)
    , int_pin_(int_pin)
    , reset_pin_(reset_pin)
    , interrupt_task_handle_(nullptr)
    , callback_mutex_(nullptr)
    , interrupt_enabled_(false)
    , last_input_state_(0)
{
    ESP_LOGI(TAG, "Initializing ET6408 at I2C addr 0x%02X, INT pin %d, RESET pin %d, output mode %u",
             i2c_addr_, int_pin_, reset_pin_, output_mode_);

    for (auto &cb : callbacks_) {
        cb = nullptr;
    }
    callback_mutex_ = xSemaphoreCreateMutex();
    if (callback_mutex_ == nullptr) {
        ESP_LOGW(TAG, "Create callback mutex failed, callback registration may race");
    }

    i2c_device_config_t i2c_device_cfg = {};
    i2c_device_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    i2c_device_cfg.device_address = i2c_addr_;
    i2c_device_cfg.scl_speed_hz = 400 * 1000;
    i2c_device_cfg.scl_wait_us = 0;
    i2c_device_cfg.flags.disable_ack_check = 0;

    esp_err_t err = i2c_master_bus_add_device(bus_handle, &i2c_device_cfg, &i2c_handle_);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add I2C device: %s", esp_err_to_name(err));
        return;
    }

    if (!verifyDevice()) {
        ESP_LOGW(TAG, "Device verification failed");
    }

    if (!hardwareInit()) {
        ESP_LOGW(TAG, "Hardware init finished with errors");
    }

    if (!readInputSnapshotWithRetry(&last_input_state_)) {
        ESP_LOGW(TAG, "Read initial input snapshot failed, keep default state 0x%02X", last_input_state_);
    }

    if (int_pin_ >= 0 && int_pin_ < GPIO_NUM_MAX) {
        BaseType_t task_ok = xTaskCreate(interruptTask, "et6408_int", 2048, this, 5, &interrupt_task_handle_);
        if (task_ok != pdPASS) {
            ESP_LOGE(TAG, "Create interrupt task failed");
            interrupt_task_handle_ = nullptr;
        }

        gpio_config_t io_conf = {};
        io_conf.intr_type = GPIO_INTR_NEGEDGE;
        io_conf.pin_bit_mask = (1ULL << int_pin_);
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        err = gpio_config(&io_conf);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        }

        static bool isr_service_installed = false;
        if (!isr_service_installed) {
            err = gpio_install_isr_service(0);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(err));
            } else {
                isr_service_installed = true;
            }
        }

        err = gpio_isr_handler_add(int_pin_, isrHandler, this);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "gpio_isr_handler_add failed: %s", esp_err_to_name(err));
        } else {
            interrupt_enabled_.store(interrupt_task_handle_ != nullptr, std::memory_order_release);
            ESP_LOGI(TAG, "Interrupt handler registered on pin %d", int_pin_);
            if (isInterruptActive() && interrupt_task_handle_ != nullptr) {
                ESP_LOGW(TAG, "INT pin is already low during init, schedule immediate drain");
                xTaskNotifyGive(interrupt_task_handle_);
            }
        }
    }
}

Et6408GpioExpander::~Et6408GpioExpander()
{
    interrupt_enabled_.store(false, std::memory_order_release);

    if (int_pin_ >= 0 && int_pin_ < GPIO_NUM_MAX) {
        gpio_isr_handler_remove(int_pin_);
    }

    if (interrupt_task_handle_) {
        vTaskDelete(interrupt_task_handle_);
        interrupt_task_handle_ = nullptr;
    }

    if (callback_mutex_ != nullptr) {
        vSemaphoreDelete(callback_mutex_);
        callback_mutex_ = nullptr;
    }

    if (i2c_handle_) {
        i2c_master_bus_rm_device(i2c_handle_);
        i2c_handle_ = nullptr;
    }
}

bool Et6408GpioExpander::probe()
{
    uint8_t dummy = 0;
    return readReg(ET6408_REG_INPUT_PORT, &dummy);
}

bool Et6408GpioExpander::setOutputMode(uint8_t output_mode)
{
    if (!writeReg(ET6408_REG_OUTPUT_MODE, output_mode)) {
        return false;
    }
    output_mode_ = output_mode;
    return true;
}

bool Et6408GpioExpander::writeReg(uint8_t reg, uint8_t data)
{
    if (!i2c_handle_) {
        return false;
    }
    for (int retry = 0; retry < ET6408_I2C_RETRIES; ++retry) {
        uint8_t write_buf[2] = { reg, data };
        esp_err_t err = i2c_master_transmit(i2c_handle_, write_buf, sizeof(write_buf), ET6408_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            ESP_LOGD(TAG, "write reg 0x%02X = 0x%02X", reg, data);
            return true;
        }
        ESP_LOGW(TAG, "i2c write retry %d failed: %s", retry, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

bool Et6408GpioExpander::readReg(uint8_t reg, uint8_t *data)
{
    if (!i2c_handle_ || !data) {
        return false;
    }
    for (int retry = 0; retry < ET6408_I2C_RETRIES; ++retry) {
        esp_err_t err = i2c_master_transmit_receive(i2c_handle_, &reg, 1, data, 1, ET6408_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            ESP_LOGD(TAG, "read reg 0x%02X = 0x%02X", reg, *data);
            return true;
        }
        ESP_LOGW(TAG, "i2c read retry %d failed: %s", retry, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

bool Et6408GpioExpander::writeBit(uint8_t reg, uint8_t bit, bool value)
{
    uint8_t reg_val = 0;
    if (!readReg(reg, &reg_val)) {
        return false;
    }
    if (value) {
        reg_val |= (1U << bit);
    } else {
        reg_val &= ~(1U << bit);
    }
    return writeReg(reg, reg_val);
}

bool Et6408GpioExpander::readBit(uint8_t reg, uint8_t bit, uint8_t *value)
{
    uint8_t reg_val = 0;
    if (!readReg(reg, &reg_val) || !value) {
        return false;
    }
    *value = static_cast<uint8_t>((reg_val >> bit) & 0x01);
    return true;
}

bool Et6408GpioExpander::verifyDevice()
{
    uint8_t cfg = 0;
    if (!readReg(ET6408_REG_CONFIG_PORT, &cfg)) {
        ESP_LOGE(TAG, "Failed to read config register");
        return false;
    }
    ESP_LOGI(TAG, "Config register: 0x%02X", cfg);
    return true;
}

bool Et6408GpioExpander::softReset()
{
    if (reset_pin_ < 0 || reset_pin_ >= GPIO_NUM_MAX) {
        return true;
    }

    esp_err_t err = gpio_set_direction(reset_pin_, GPIO_MODE_OUTPUT);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set reset pin direction: %s", esp_err_to_name(err));
        return false;
    }

    gpio_set_level(reset_pin_, 1);
    vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_level(reset_pin_, 0);
    vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_level(reset_pin_, 1);
    return true;
}

bool Et6408GpioExpander::hardwareInit()
{
    static const int kDefaultRegs[][2] = {
        {ET6408_REG_INPUT_PORT, 0x00},
        {ET6408_REG_OUTPUT_PORT, 0x00},
        {ET6408_REG_POL_INV_PORT, 0x00},
        {ET6408_REG_CONFIG_PORT, 0xFF},
        {ET6408_REG_40, 0x00},
        {ET6408_REG_41, 0x00},
        {ET6408_REG_42, 0xFF},
        {ET6408_REG_43, 0x00},
        {ET6408_REG_44, -1},
        {ET6408_REG_45, 0x00},
        {ET6408_REG_46, -1},
        {ET6408_REG_OUTPUT_MODE, -1},
    };

    bool all_ok = softReset();
    for (size_t i = 0; i < sizeof(kDefaultRegs) / sizeof(kDefaultRegs[0]); ++i) {
        const uint8_t reg = static_cast<uint8_t>(kDefaultRegs[i][0]);
        const int default_val = kDefaultRegs[i][1];
        if (reg == ET6408_REG_OUTPUT_MODE) {
            if (!writeReg(reg, output_mode_)) {
                ESP_LOGW(TAG, "Init write failed: reg=0x%02X val=0x%02X", reg, output_mode_);
                all_ok = false;
            }
            continue;
        }
        if (default_val < 0) {
            continue;
        }
        if (!writeReg(reg, static_cast<uint8_t>(default_val))) {
            ESP_LOGW(TAG, "Init write failed: reg=0x%02X val=0x%02X", reg, static_cast<uint8_t>(default_val));
            all_ok = false;
        }
    }

    return all_ok;
}

bool Et6408GpioExpander::validatePortAndPin(et6408_port_t port, et6408_pin_t pin) const
{
    return port == ET6408_PORT_0 && pin >= ET6408_PIN_0 && pin < ET6408_PIN_COUNT;
}

bool Et6408GpioExpander::setDirection(et6408_port_t port, et6408_pin_t pin, et6408_dir_t dir)
{
    if (!validatePortAndPin(port, pin)) {
        return false;
    }
    return writeBit(ET6408_REG_CONFIG_PORT, static_cast<uint8_t>(pin), dir == ET6408_DIR_INPUT);
}

bool Et6408GpioExpander::getDirection(et6408_port_t port, et6408_pin_t pin, et6408_dir_t *dir)
{
    if (!validatePortAndPin(port, pin) || !dir) {
        return false;
    }
    uint8_t bit_val = 0;
    if (!readBit(ET6408_REG_CONFIG_PORT, static_cast<uint8_t>(pin), &bit_val)) {
        return false;
    }
    *dir = static_cast<et6408_dir_t>(bit_val);
    return true;
}

bool Et6408GpioExpander::writePin(et6408_port_t port, et6408_pin_t pin, et6408_pin_state_t state)
{
    if (!validatePortAndPin(port, pin)) {
        return false;
    }
    return writeBit(ET6408_REG_OUTPUT_PORT, static_cast<uint8_t>(pin), state == ET6408_PIN_HIGH);
}

bool Et6408GpioExpander::readOutputPin(et6408_port_t port, et6408_pin_t pin, et6408_pin_state_t *state)
{
    if (!validatePortAndPin(port, pin) || !state) {
        return false;
    }
    uint8_t bit_val = 0;
    if (!readBit(ET6408_REG_OUTPUT_PORT, static_cast<uint8_t>(pin), &bit_val)) {
        return false;
    }
    *state = static_cast<et6408_pin_state_t>(bit_val);
    return true;
}

bool Et6408GpioExpander::readInputPin(et6408_port_t port, et6408_pin_t pin, et6408_pin_state_t *state)
{
    if (!validatePortAndPin(port, pin) || !state) {
        return false;
    }
    uint8_t bit_val = 0;
    if (!readBit(ET6408_REG_INPUT_PORT, static_cast<uint8_t>(pin), &bit_val)) {
        return false;
    }
    *state = static_cast<et6408_pin_state_t>(bit_val);
    return true;
}

bool Et6408GpioExpander::setPolarityInversion(et6408_port_t port, et6408_pin_t pin, et6408_pol_inv_t inv)
{
    if (!validatePortAndPin(port, pin)) {
        return false;
    }
    return writeBit(ET6408_REG_POL_INV_PORT, static_cast<uint8_t>(pin), inv == ET6408_POL_INV_ENABLE);
}

bool Et6408GpioExpander::getPolarityInversion(et6408_port_t port, et6408_pin_t pin, et6408_pol_inv_t *inv)
{
    if (!validatePortAndPin(port, pin) || !inv) {
        return false;
    }
    uint8_t bit_val = 0;
    if (!readBit(ET6408_REG_POL_INV_PORT, static_cast<uint8_t>(pin), &bit_val)) {
        return false;
    }
    *inv = static_cast<et6408_pol_inv_t>(bit_val);
    return true;
}

bool Et6408GpioExpander::writePort(et6408_port_t port, uint8_t data)
{
    if (port != ET6408_PORT_0) {
        return false;
    }
    return writeReg(ET6408_REG_OUTPUT_PORT, data);
}

bool Et6408GpioExpander::readPort(et6408_port_t port, uint8_t *data)
{
    if (port != ET6408_PORT_0 || !data) {
        return false;
    }
    return readReg(ET6408_REG_INPUT_PORT, data);
}

bool Et6408GpioExpander::setInterruptHandler(et6408_port_t port, et6408_pin_t pin, Et6408InterruptCallback callback)
{
    if (!validatePortAndPin(port, pin)) {
        return false;
    }
    const bool has_callback = static_cast<bool>(callback);
    if (callback_mutex_ != nullptr) {
        if (xSemaphoreTake(callback_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "setInterruptHandler lock timeout for P0_%d", pin);
            return false;
        }
        callbacks_[pin_index(port, pin)] = std::move(callback);
        xSemaphoreGive(callback_mutex_);
    } else {
        callbacks_[pin_index(port, pin)] = std::move(callback);
    }
    ESP_LOGI(TAG, "%s interrupt handler for P0_%d", has_callback ? "Registered" : "Cleared", pin);
    return true;
}

bool Et6408GpioExpander::setDirection(et6408_gpio_t pin, et6408_dir_t dir)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return setDirection(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), dir);
}

bool Et6408GpioExpander::getDirection(et6408_gpio_t pin, et6408_dir_t *dir)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return getDirection(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), dir);
}

bool Et6408GpioExpander::writePin(et6408_gpio_t pin, et6408_pin_state_t state)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return writePin(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), state);
}

bool Et6408GpioExpander::readOutputPin(et6408_gpio_t pin, et6408_pin_state_t *state)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return readOutputPin(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), state);
}

bool Et6408GpioExpander::readInputPin(et6408_gpio_t pin, et6408_pin_state_t *state)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return readInputPin(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), state);
}

bool Et6408GpioExpander::setPolarityInversion(et6408_gpio_t pin, et6408_pol_inv_t inv)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return setPolarityInversion(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), inv);
}

bool Et6408GpioExpander::getPolarityInversion(et6408_gpio_t pin, et6408_pol_inv_t *inv)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return getPolarityInversion(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), inv);
}

bool Et6408GpioExpander::setInterruptHandler(et6408_gpio_t pin, Et6408InterruptCallback callback)
{
    if (pin < ET6408_GPIO_0 || pin > ET6408_GPIO_7) {
        return false;
    }
    return setInterruptHandler(ET6408_PORT_0, static_cast<et6408_pin_t>(pin), callback);
}

bool Et6408GpioExpander::applyInitConfig(const et6408_init_config_t& cfg)
{
    bool all_ok = true;
    for (int pin = 0; pin < ET6408_PIN_COUNT; ++pin) {
        const et6408_pin_init_t &pin_cfg = cfg.pins[pin];

        if (pin_cfg.dir >= 0) {
            et6408_dir_t dir = (pin_cfg.dir == 0) ? ET6408_DIR_OUTPUT : ET6408_DIR_INPUT;
            if (!setDirection(static_cast<et6408_gpio_t>(pin), dir)) {
                ESP_LOGE(TAG, "applyInitConfig setDirection failed pin=%d dir=%d", pin, pin_cfg.dir);
                all_ok = false;
            }
        }

        if (pin_cfg.level >= 0) {
            et6408_pin_state_t level = (pin_cfg.level == 0) ? ET6408_PIN_LOW : ET6408_PIN_HIGH;
            if (!writePin(static_cast<et6408_gpio_t>(pin), level)) {
                ESP_LOGE(TAG, "applyInitConfig writePin failed pin=%d level=%d", pin, pin_cfg.level);
                all_ok = false;
            }
        }

        if (pin_cfg.inv >= 0) {
            et6408_pol_inv_t inv = (pin_cfg.inv == 0) ? ET6408_POL_INV_DISABLE : ET6408_POL_INV_ENABLE;
            if (!setPolarityInversion(static_cast<et6408_gpio_t>(pin), inv)) {
                ESP_LOGE(TAG, "applyInitConfig setPolarityInversion failed pin=%d inv=%d", pin, pin_cfg.inv);
                all_ok = false;
            }
        }
    }
    return all_ok;
}

void IRAM_ATTR Et6408GpioExpander::isrHandler(void *arg)
{
    Et6408GpioExpander *self = static_cast<Et6408GpioExpander *>(arg);
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (self && self->interrupt_task_handle_ &&
        self->interrupt_enabled_.load(std::memory_order_acquire)) {
        vTaskNotifyGiveFromISR(self->interrupt_task_handle_, &xHigherPriorityTaskWoken);
    }
    if (xHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}

void Et6408GpioExpander::interruptTask(void *arg)
{
    Et6408GpioExpander *self = static_cast<Et6408GpioExpander *>(arg);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (self) {
            self->processInterrupt();
        }
    }
}

void Et6408GpioExpander::processInterrupt()
{
    constexpr int kMaxDrainLoops = 8;
    for (int loop = 0; loop < kMaxDrainLoops; ++loop) {
        uint8_t current_state = 0;
        if (!readInputSnapshotWithRetry(&current_state)) {
            ESP_LOGW(TAG, "Interrupt snapshot read failed, loop=%d", loop);
            if (isInterruptActive()) {
                continue;
            }
            return;
        }

        uint8_t changed = static_cast<uint8_t>(current_state ^ last_input_state_);
        last_input_state_ = current_state;
        if (changed != 0) {
            for (int i = 0; i < ET6408_PIN_COUNT; ++i) {
                if ((changed & (1U << i)) == 0U) {
                    continue;
                }
                Et6408InterruptCallback cb;
                if (callback_mutex_ != nullptr) {
                    if (xSemaphoreTake(callback_mutex_, pdMS_TO_TICKS(20)) != pdTRUE) {
                        ESP_LOGW(TAG, "processInterrupt lock timeout on pin %d", i);
                        continue;
                    }
                    cb = callbacks_[i];
                    xSemaphoreGive(callback_mutex_);
                } else {
                    cb = callbacks_[i];
                }
                if (cb) {
                    cb((current_state & (1U << i)) != 0U);
                }
            }
        }

        if (!isInterruptActive()) {
            return;
        }
    }
    if (isInterruptActive()) {
        ESP_LOGW(TAG, "INT remains active after draining, next edge may be suppressed");
    }
}

bool Et6408GpioExpander::readInputSnapshotWithRetry(uint8_t* state)
{
    if (state == nullptr) {
        return false;
    }

    constexpr int kSnapshotReadRetries = 3;
    for (int retry = 0; retry < kSnapshotReadRetries; ++retry) {
        uint8_t input = 0;
        if (readPort(ET6408_PORT_0, &input)) {
            *state = input;
            return true;
        }
        ESP_LOGW(TAG, "readInputSnapshot retry %d/%d failed", retry + 1, kSnapshotReadRetries);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

bool Et6408GpioExpander::isInterruptActive() const
{
    if (int_pin_ < 0 || int_pin_ >= GPIO_NUM_MAX) {
        return false;
    }
    return gpio_get_level(int_pin_) == 0;
}

static int et6408_gpio_setup(int16_t gpio, audio_gpio_dir_t dir, audio_gpio_mode_t mode)
{
    if (!s_gpio_expander) {
        ESP_LOGE(TAG, "GPIO expander not initialized");
        return -1;
    }
    if (gpio < 0 || gpio >= ET6408_PIN_COUNT) {
        ESP_LOGE(TAG, "Invalid GPIO number: %d", gpio);
        return -1;
    }

    et6408_dir_t et_dir = (dir == AUDIO_GPIO_DIR_OUT) ? ET6408_DIR_OUTPUT : ET6408_DIR_INPUT;
    if (!s_gpio_expander->setDirection(static_cast<et6408_gpio_t>(gpio), et_dir)) {
        ESP_LOGE(TAG, "Failed to set direction for GPIO %d", gpio);
        return -1;
    }

    if (mode != AUDIO_GPIO_MODE_FLOAT) {
        ESP_LOGW(TAG, "ET6408 does not support internal pull-up/down, ignoring mode 0x%x", mode);
    }

    return 0;
}

static int et6408_gpio_set(int16_t gpio, bool high)
{
    if (!s_gpio_expander || gpio < 0 || gpio >= ET6408_PIN_COUNT) {
        return -1;
    }
    et6408_pin_state_t level = high ? ET6408_PIN_HIGH : ET6408_PIN_LOW;
    return s_gpio_expander->writePin(static_cast<et6408_gpio_t>(gpio), level) ? 0 : -1;
}

static bool et6408_gpio_get(int16_t gpio)
{
    if (!s_gpio_expander || gpio < 0 || gpio >= ET6408_PIN_COUNT) {
        return false;
    }

    et6408_dir_t dir = ET6408_DIR_INPUT;
    if (!s_gpio_expander->getDirection(static_cast<et6408_gpio_t>(gpio), &dir)) {
        return false;
    }

    et6408_pin_state_t state = ET6408_PIN_LOW;
    bool ok = (dir == ET6408_DIR_OUTPUT)
                  ? s_gpio_expander->readOutputPin(static_cast<et6408_gpio_t>(gpio), &state)
                  : s_gpio_expander->readInputPin(static_cast<et6408_gpio_t>(gpio), &state);
    if (!ok) {
        return false;
    }
    return state == ET6408_PIN_HIGH;
}

static audio_codec_gpio_if_t s_interface = {
    .setup = et6408_gpio_setup,
    .set = et6408_gpio_set,
    .get = et6408_gpio_get,
};

audio_codec_gpio_if_t *et6408_extgpio_init(i2c_master_bus_handle_t bus_handle,
                                           gpio_num_t int_pin,
                                           const et6408_init_config_t* init_cfg,
                                           gpio_num_t reset_pin,
                                           uint8_t i2c_addr,
                                           uint8_t output_mode)
{
    if (!s_initialized) {
        s_bus_handle = bus_handle;
        s_int_pin = int_pin;
        s_reset_pin = reset_pin;
        s_i2c_addr = i2c_addr;
        s_output_mode = output_mode;

        et6408_get_instance(s_bus_handle, s_int_pin, s_reset_pin, s_i2c_addr, s_output_mode);
        s_initialized = true;

        if (init_cfg) {
            s_init_cfg = *init_cfg;
            s_has_init_cfg = true;
            if (!et6408_get_instance(s_bus_handle, s_int_pin, s_reset_pin, s_i2c_addr, s_output_mode).applyInitConfig(s_init_cfg)) {
                ESP_LOGW(TAG, "applyInitConfig failed during first init");
            }
        }
    } else {
        if (bus_handle != s_bus_handle || int_pin != s_int_pin || reset_pin != s_reset_pin || i2c_addr != s_i2c_addr) {
            ESP_LOGW(TAG, "et6408_extgpio_init called with different bus/int/reset/address, ignoring new values");
        }
        if (output_mode != s_output_mode) {
            if (et6408_get_instance(s_bus_handle, s_int_pin, s_reset_pin, s_i2c_addr, s_output_mode).setOutputMode(output_mode)) {
                s_output_mode = output_mode;
            } else {
                ESP_LOGW(TAG, "setOutputMode failed during re-init");
            }
        }
        if (init_cfg) {
            s_init_cfg = *init_cfg;
            s_has_init_cfg = true;
        }
        if (s_has_init_cfg) {
            if (!et6408_get_instance(s_bus_handle, s_int_pin, s_reset_pin, s_i2c_addr, s_output_mode).applyInitConfig(s_init_cfg)) {
                ESP_LOGW(TAG, "applyInitConfig failed during re-init");
            }
        }
    }

    return &s_interface;
}

audio_codec_gpio_if_t* et6408_get_codec_gpio(void)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "et6408_get_codec_gpio called before initialization");
        return nullptr;
    }
    return &s_interface;
}
