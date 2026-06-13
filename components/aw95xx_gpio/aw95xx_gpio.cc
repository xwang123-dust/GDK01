#include "aw95xx_gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

#define TAG "AW9535"

// 全局实例指针，供音频接口和单例函数使用
static Aw95xxGpioExpander *s_gpio_expander = nullptr;
// 在文件开头（已有静态指针 s_gpio_expander 之后）添加
static bool s_initialized = false;
static i2c_master_bus_handle_t s_bus_handle;
static gpio_num_t s_int_pin;
static aw95xx_init_config_t s_init_cfg = {};
static bool s_has_init_cfg = false;


// 将端口和引脚转换为回调数组索引 (0-15)
inline static uint8_t pin_index(aw95xx_port_t port, aw95xx_pin_t pin) {
    return (port == AW95XX_PORT_0 ? 0 : 8) + pin;
}

// ====================  单例管理函数 ====================

static Aw95xxGpioExpander& aw95xx_get_instance(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin) {
    static Aw95xxGpioExpander instance(bus_handle, int_pin);
    s_gpio_expander = &instance;  // 更新全局指针
    return instance;
}

GpioExt* aw95xx_get_gpio_ext(void)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "aw95xx_get_gpio_ext called before initialization");
        return nullptr;
    }
    return &aw95xx_get_instance(s_bus_handle, s_int_pin);
}

// ====================  Aw95xxGpioExpander 类实现 ====================

Aw95xxGpioExpander::Aw95xxGpioExpander(i2c_master_bus_handle_t bus_handle, gpio_num_t int_pin)
    : i2c_handle_(nullptr)
    , i2c_addr_(AW95XX_I2C_ADDR_DEFAULT)
    , int_pin_(int_pin)
    , interrupt_task_handle_(nullptr)
    , callback_mutex_(nullptr)
    , interrupt_enabled_(false)
    , last_input_state_(0)
{ 
    ESP_LOGI(TAG, "Initializing AW9535 at I2C addr 0x%02X, INT pin %d", i2c_addr_, int_pin);

    // 清空回调数组
    for (auto &cb : callbacks_) cb = nullptr;
    callback_mutex_ = xSemaphoreCreateMutex();
    if (callback_mutex_ == nullptr) {
        ESP_LOGW(TAG, "Create callback mutex failed, callback registration may race");
    }

    // 1. 添加I2C设备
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

    // 2. 验证设备
    if (!verifyDevice()) {
        ESP_LOGE(TAG, "Device verification failed");
        // 可考虑释放资源并标记错误，这里继续但记录错误
    }
    uint8_t output0 = 0;
    uint8_t output1 = 0;
    if (!readReg(AW95XX_REG_OUTPUT_PORT_0, &output0) ||
        !readReg(AW95XX_REG_OUTPUT_PORT_1, &output1)) {
        ESP_LOGW(TAG, "Prime output cache failed");
    }

    // 3. 基线输入状态（用于后续边沿比对）
    if (!readInputSnapshotWithRetry(&last_input_state_)) {
        ESP_LOGW(TAG, "Read initial input snapshot failed, keep default state 0x%04X", last_input_state_);
    }

    // 4. 如果指定了中断引脚，初始化中断
    if (int_pin_ >= 0 && int_pin_ < GPIO_NUM_MAX) {
        // 创建中断处理任务
        BaseType_t task_ok = xTaskCreatePinnedToCore(interruptTask, "aw95xx_int", 2048, this, 5, &interrupt_task_handle_, 1);
        if (task_ok != pdPASS) {
            ESP_LOGW(TAG, "Create interrupt task failed");
            interrupt_task_handle_ = nullptr;
        }

        // 配置中断引脚
        gpio_config_t io_conf = {};
        io_conf.intr_type = GPIO_INTR_NEGEDGE;   // AW9535 /INT 低电平有效，下降沿触发
        io_conf.pin_bit_mask = (1ULL << int_pin_);
        io_conf.mode = GPIO_MODE_INPUT;
        io_conf.pull_up_en = GPIO_PULLUP_ENABLE; // 内部上拉，确保 /INT 正常
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        err = gpio_config(&io_conf);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "gpio_config failed: %s", esp_err_to_name(err));
        }

        // 安装GPIO ISR服务（如果尚未安装）
        static bool isr_service_installed = false;
        if (!isr_service_installed) {
            err = gpio_install_isr_service(0);
            if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
                isr_service_installed = true;
            } else {
                ESP_LOGW(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(err));
            }
        }

        // 添加中断处理程序
        err = gpio_isr_handler_add(int_pin_, isrHandler, this);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "gpio_isr_handler_add failed: %s", esp_err_to_name(err));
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

Aw95xxGpioExpander::~Aw95xxGpioExpander()
{
    interrupt_enabled_.store(false, std::memory_order_release);

    // 移除中断处理程序
    if (int_pin_ >= 0 && int_pin_ < GPIO_NUM_MAX) {
        gpio_isr_handler_remove(int_pin_);
    }

    // 删除中断任务
    if (interrupt_task_handle_) {
        vTaskDelete(interrupt_task_handle_);
    }

    if (callback_mutex_ != nullptr) {
        vSemaphoreDelete(callback_mutex_);
        callback_mutex_ = nullptr;
    }

    // 释放I2C设备
    if (i2c_handle_) {
        i2c_master_bus_rm_device(i2c_handle_);
        i2c_handle_ = nullptr;
    }
}

bool Aw95xxGpioExpander::probe()
{
    uint8_t dummy;
    return readReg(AW95XX_REG_INPUT_PORT_0, &dummy);
}

bool Aw95xxGpioExpander::verifyDevice()
{
    uint8_t config0, config1;
    if (!readReg(AW95XX_REG_CONFIG_PORT_0, &config0) ||
        !readReg(AW95XX_REG_CONFIG_PORT_1, &config1)) {
        ESP_LOGE(TAG, "Failed to read config registers");
        return false;
    }
    ESP_LOGI(TAG, "Config registers: PORT0=0x%02X, PORT1=0x%02X", config0, config1);
    return true;  // 只要能读取配置寄存器就认为设备存在，不主动改写任何引脚状态
}

// I2C 底层操作
bool Aw95xxGpioExpander::writeReg(uint8_t reg, uint8_t data)
{
    for (int retry = 0; retry < AW95XX_I2C_RETRIES; retry++) {
        uint8_t write_buf[2] = { reg, data };
        esp_err_t err = i2c_master_transmit(i2c_handle_, write_buf, 2, AW95XX_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            updateOutputRegCache(reg, data);
            ESP_LOGD(TAG, "write reg 0x%02x = 0x%02x", reg, data);
            return true;
        }
        ESP_LOGW(TAG, "i2c write retry %d, error: %s", retry, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "i2c write failed after %d retries", AW95XX_I2C_RETRIES);
    return false;
}

bool Aw95xxGpioExpander::readReg(uint8_t reg, uint8_t *data)
{
    for (int retry = 0; retry < AW95XX_I2C_RETRIES; retry++) {
        esp_err_t err = i2c_master_transmit_receive(i2c_handle_, &reg, 1, data, 1, AW95XX_I2C_TIMEOUT_MS);
        if (err == ESP_OK) {
            updateOutputRegCache(reg, *data);
            ESP_LOGD(TAG, "read reg 0x%02x = 0x%02x", reg, *data);
            return true;
        }
        ESP_LOGW(TAG, "i2c read retry %d, error: %s", retry, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    ESP_LOGE(TAG, "i2c read failed after %d retries", AW95XX_I2C_RETRIES);
    return false;
}

bool Aw95xxGpioExpander::writeBit(uint8_t reg, uint8_t bit, bool value)
{
    uint8_t val = 0;
    if (getOutputCacheIndex(reg, nullptr)) {
        if (!readOutputRegCached(reg, &val)) return false;
    } else {
        if (!readReg(reg, &val)) return false;
    }
    if (value) {
        val |= (1 << bit);
    } else {
        val &= ~(1 << bit);
    }
    return writeReg(reg, val);
}

bool Aw95xxGpioExpander::readBit(uint8_t reg, uint8_t bit, uint8_t *value)
{
    uint8_t val;
    if (!readReg(reg, &val)) return false;
    *value = (val >> bit) & 0x01;
    return true;
}

bool Aw95xxGpioExpander::getOutputCacheIndex(uint8_t reg, size_t* index) const
{
    switch (reg) {
        case AW95XX_REG_OUTPUT_PORT_0:
            if (index != nullptr) {
                *index = 0;
            }
            return true;
        case AW95XX_REG_OUTPUT_PORT_1:
            if (index != nullptr) {
                *index = 1;
            }
            return true;
        default:
            return false;
    }
}

bool Aw95xxGpioExpander::readOutputRegCached(uint8_t reg, uint8_t* data)
{
    if (data == nullptr) {
        return false;
    }

    size_t index = 0;
    if (!getOutputCacheIndex(reg, &index)) {
        return readReg(reg, data);
    }
    if (output_reg_cache_valid_[index]) {
        *data = output_reg_cache_[index];
        return true;
    }
    return readReg(reg, data);
}

void Aw95xxGpioExpander::updateOutputRegCache(uint8_t reg, uint8_t data)
{
    size_t index = 0;
    if (!getOutputCacheIndex(reg, &index)) {
        return;
    }
    output_reg_cache_[index] = data;
    output_reg_cache_valid_[index] = true;
}

// 寄存器地址获取函数
bool Aw95xxGpioExpander::getOutputReg(aw95xx_port_t port, uint8_t *reg)
{
    switch (port) {
        case AW95XX_PORT_0: *reg = AW95XX_REG_OUTPUT_PORT_0; return true;
        case AW95XX_PORT_1: *reg = AW95XX_REG_OUTPUT_PORT_1; return true;
        default: return false;
    }
}

bool Aw95xxGpioExpander::getConfigReg(aw95xx_port_t port, uint8_t *reg)
{
    switch (port) {
        case AW95XX_PORT_0: *reg = AW95XX_REG_CONFIG_PORT_0; return true;
        case AW95XX_PORT_1: *reg = AW95XX_REG_CONFIG_PORT_1; return true;
        default: return false;
    }
}

bool Aw95xxGpioExpander::getInputReg(aw95xx_port_t port, uint8_t *reg)
{
    switch (port) {
        case AW95XX_PORT_0: *reg = AW95XX_REG_INPUT_PORT_0; return true;
        case AW95XX_PORT_1: *reg = AW95XX_REG_INPUT_PORT_1; return true;
        default: return false;
    }
}

bool Aw95xxGpioExpander::getPolInvReg(aw95xx_port_t port, uint8_t *reg)
{
    switch (port) {
        case AW95XX_PORT_0: *reg = AW95XX_REG_POL_INV_PORT_0; return true;
        case AW95XX_PORT_1: *reg = AW95XX_REG_POL_INV_PORT_1; return true;
        default: return false;
    }
}

// 原有基于 port/pin 的 GPIO 操作
bool Aw95xxGpioExpander::setDirection(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_dir_t dir)
{
    uint8_t reg;
    if (!getConfigReg(port, &reg)) return false;
    return writeBit(reg, pin, dir == AW95XX_DIR_INPUT);
}

bool Aw95xxGpioExpander::getDirection(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_dir_t *dir)
{
    uint8_t reg, val;
    if (!getConfigReg(port, &reg)) return false;
    if (!readBit(reg, pin, &val)) return false;
    *dir = (aw95xx_dir_t)val;
    return true;
}

bool Aw95xxGpioExpander::writePin(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pin_state_t state)
{
    uint8_t reg;
    if (!getOutputReg(port, &reg)) return false;
    return writeBit(reg, pin, state == AW95XX_PIN_HIGH);
}

bool Aw95xxGpioExpander::readOutputPin(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pin_state_t *state)
{
    uint8_t reg, val;
    if (!getOutputReg(port, &reg)) return false;
    if (!readOutputRegCached(reg, &val)) return false;
    val = (val >> pin) & 0x01;
    *state = (aw95xx_pin_state_t)val;
    return true;
}

bool Aw95xxGpioExpander::readInputPin(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pin_state_t *state)
{
    uint8_t reg, val;
    if (!getInputReg(port, &reg)) return false;
    if (!readBit(reg, pin, &val)) return false;
    *state = (aw95xx_pin_state_t)val;
    return true;
}

bool Aw95xxGpioExpander::setPolarityInversion(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pol_inv_t inv)
{
    uint8_t reg;
    if (!getPolInvReg(port, &reg)) return false;
    return writeBit(reg, pin, inv == AW95XX_POL_INV_ENABLE);
}

bool Aw95xxGpioExpander::getPolarityInversion(aw95xx_port_t port, aw95xx_pin_t pin, aw95xx_pol_inv_t *inv)
{
    uint8_t reg, val;
    if (!getPolInvReg(port, &reg)) return false;
    if (!readBit(reg, pin, &val)) return false;
    *inv = (aw95xx_pol_inv_t)val;
    return true;
}

bool Aw95xxGpioExpander::writePort(aw95xx_port_t port, uint8_t data)
{
    uint8_t reg;
    if (!getOutputReg(port, &reg)) return false;
    return writeReg(reg, data);
}

bool Aw95xxGpioExpander::readPort(aw95xx_port_t port, uint8_t *data)
{
    uint8_t reg;
    if (!getInputReg(port, &reg)) return false;
    return readReg(reg, data);
}

bool Aw95xxGpioExpander::setInterruptHandler(aw95xx_port_t port, aw95xx_pin_t pin, Aw95xxInterruptCallback callback)
{
    uint8_t idx = pin_index(port, pin);
    const bool has_callback = static_cast<bool>(callback);
    if (callback_mutex_ != nullptr) {
        if (xSemaphoreTake(callback_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
            ESP_LOGW(TAG, "setInterruptHandler lock timeout for P%d%d", port, pin);
            return false;
        }
        callbacks_[idx] = std::move(callback);
        xSemaphoreGive(callback_mutex_);
    } else {
        callbacks_[idx] = std::move(callback);
    }
    ESP_LOGI(TAG, "%s interrupt handler for P%d%d", has_callback ? "Registered" : "Cleared", port, pin);
    return true;
}

// -------------------- 新增基于统一引脚编号的方法 --------------------
bool Aw95xxGpioExpander::setDirection(aw9535_gpio_t pin, aw95xx_dir_t dir)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return setDirection(port, pin_num, dir);
}

bool Aw95xxGpioExpander::getDirection(aw9535_gpio_t pin, aw95xx_dir_t *dir)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return getDirection(port, pin_num, dir);
}

bool Aw95xxGpioExpander::writePin(aw9535_gpio_t pin, aw95xx_pin_state_t state)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return writePin(port, pin_num, state);
}

bool Aw95xxGpioExpander::readOutputPin(aw9535_gpio_t pin, aw95xx_pin_state_t *state)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return readOutputPin(port, pin_num, state);
}

bool Aw95xxGpioExpander::readInputPin(aw9535_gpio_t pin, aw95xx_pin_state_t *state)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return readInputPin(port, pin_num, state);
}

bool Aw95xxGpioExpander::setPolarityInversion(aw9535_gpio_t pin, aw95xx_pol_inv_t inv)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return setPolarityInversion(port, pin_num, inv);
}

bool Aw95xxGpioExpander::getPolarityInversion(aw9535_gpio_t pin, aw95xx_pol_inv_t *inv)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return getPolarityInversion(port, pin_num, inv);
}

bool Aw95xxGpioExpander::setInterruptHandler(aw9535_gpio_t pin, Aw95xxInterruptCallback callback)
{
    aw95xx_port_t port;
    aw95xx_pin_t pin_num;
    decodePin(pin, port, pin_num);
    return setInterruptHandler(port, pin_num, callback);
}

bool Aw95xxGpioExpander::applyInitConfig(const aw95xx_init_config_t& cfg)
{
    bool all_ok = true;
    for (int pin = 0; pin < AW95XX_PIN_COUNT; ++pin) {
        const aw95xx_pin_init_t& pin_cfg = cfg.pins[pin];

        if (pin_cfg.dir >= 0) {
            const aw95xx_dir_t dir = (pin_cfg.dir == 0) ? AW95XX_DIR_OUTPUT : AW95XX_DIR_INPUT;
            if (!setDirection(static_cast<aw9535_gpio_t>(pin), dir)) {
                ESP_LOGE(TAG, "applyInitConfig setDirection failed pin=%d dir=%d", pin, pin_cfg.dir);
                all_ok = false;
            }
        }

        if (pin_cfg.level >= 0) {
            const aw95xx_pin_state_t state = (pin_cfg.level == 0) ? AW95XX_PIN_LOW : AW95XX_PIN_HIGH;
            if (!writePin(static_cast<aw9535_gpio_t>(pin), state)) {
                ESP_LOGE(TAG, "applyInitConfig writePin failed pin=%d level=%d", pin, pin_cfg.level);
                all_ok = false;
            }
        }

        if (pin_cfg.inv >= 0) {
            const aw95xx_pol_inv_t inv = (pin_cfg.inv == 0) ? AW95XX_POL_INV_DISABLE : AW95XX_POL_INV_ENABLE;
            if (!setPolarityInversion(static_cast<aw9535_gpio_t>(pin), inv)) {
                ESP_LOGE(TAG, "applyInitConfig setPolarityInversion failed pin=%d inv=%d", pin, pin_cfg.inv);
                all_ok = false;
            }
        }
    }
    return all_ok;
}

// 中断处理：ISR 发送任务通知
void IRAM_ATTR Aw95xxGpioExpander::isrHandler(void *arg)
{
    Aw95xxGpioExpander *self = (Aw95xxGpioExpander *)arg;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (self && self->interrupt_task_handle_ &&
        self->interrupt_enabled_.load(std::memory_order_acquire)) {
        vTaskNotifyGiveFromISR(self->interrupt_task_handle_, &xHigherPriorityTaskWoken);
    }
    if (xHigherPriorityTaskWoken) {
        portYIELD_FROM_ISR();
    }
}

// 中断处理任务
void Aw95xxGpioExpander::interruptTask(void *arg)
{
    Aw95xxGpioExpander *self = (Aw95xxGpioExpander *)arg;
    while (1) {
        // 等待 ISR 通知
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (self) {
            self->processInterrupt();
        }
    }
}

// 实际中断处理：读取输入状态，比较变化，调用回调
void Aw95xxGpioExpander::processInterrupt()
{
    constexpr int kMaxDrainLoops = 8;
    for (int loop = 0; loop < kMaxDrainLoops; ++loop) {
        uint16_t current_state = 0;
        if (!readInputSnapshotWithRetry(&current_state)) {
            ESP_LOGW(TAG, "Interrupt snapshot read failed, loop=%d", loop);
            if (isInterruptActive()) {
                continue;
            }
            return;
        }

        uint16_t changed = static_cast<uint16_t>(current_state ^ last_input_state_);  // 找出变化的位
        last_input_state_ = current_state;
        if (changed != 0) {
            // 遍历所有变化的引脚
            for (int i = 0; i < 16; ++i) {
                if ((changed & (1U << i)) == 0U) {
                    continue;
                }
                bool pin_state = ((current_state >> i) & 0x1U) != 0U;
                Aw95xxInterruptCallback cb;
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
                    cb(pin_state);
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

bool Aw95xxGpioExpander::readInputSnapshotWithRetry(uint16_t* state)
{
    if (state == nullptr) {
        return false;
    }

    constexpr int kSnapshotReadRetries = 3;
    for (int retry = 0; retry < kSnapshotReadRetries; ++retry) {
        uint8_t port0 = 0;
        uint8_t port1 = 0;
        if (readPort(AW95XX_PORT_0, &port0) && readPort(AW95XX_PORT_1, &port1)) {
            *state = static_cast<uint16_t>((static_cast<uint16_t>(port1) << 8) | port0);
            return true;
        }
        ESP_LOGW(TAG, "readInputSnapshot retry %d/%d failed", retry + 1, kSnapshotReadRetries);
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

bool Aw95xxGpioExpander::isInterruptActive() const
{
    if (int_pin_ < 0 || int_pin_ >= GPIO_NUM_MAX) {
        return false;
    }
    return gpio_get_level(int_pin_) == 0;
}

// ====================  audio_codec_gpio_if_t 接口实现 ====================

static int aw9535_gpio_setup(int16_t gpio, audio_gpio_dir_t dir, audio_gpio_mode_t mode)
{
    ESP_LOGI(TAG, "aw9535_gpio_setup: gpio=%d, dir=%d, mode=%d",
             gpio, dir, mode);
    if (!s_gpio_expander) {
        ESP_LOGE(TAG, "GPIO expander not initialized");
        return -1;
    }
    if (gpio < 0 || gpio >= AW95XX_PIN_COUNT) {
        ESP_LOGE(TAG, "Invalid GPIO number: %d", gpio);
        return -1;
    }

    aw95xx_dir_t aw_dir = (dir == AUDIO_GPIO_DIR_OUT) ? AW95XX_DIR_OUTPUT : AW95XX_DIR_INPUT;

    if (!s_gpio_expander->setDirection((aw9535_gpio_t)gpio, aw_dir)) {
        ESP_LOGE(TAG, "Failed to set direction for GPIO %d", gpio);
        return -1;
    }

    // AW9535 无内部上下拉，仅支持 FLOAT
    if (mode != AUDIO_GPIO_MODE_FLOAT) {
        ESP_LOGW(TAG, "AW9535 does not support internal pull-up/down, ignoring mode 0x%x", mode);
    }

    return 0;
}

static int aw9535_gpio_set(int16_t gpio, bool high)
{
    ESP_LOGI(TAG, "aw9535_gpio_set: gpio=%d, high=%d", gpio, high);
    if (!s_gpio_expander || gpio < 0 || gpio >= AW95XX_PIN_COUNT) {
        return -1;
    }

    aw95xx_pin_state_t state = high ? AW95XX_PIN_HIGH : AW95XX_PIN_LOW;
    return s_gpio_expander->writePin((aw9535_gpio_t)gpio, state) ? 0 : -1;
}

static bool aw9535_gpio_get(int16_t gpio)
{
    if (!s_gpio_expander || gpio < 0 || gpio >= AW95XX_PIN_COUNT) {
        return false;
    }

    aw95xx_pin_state_t state;
    if (!s_gpio_expander->readInputPin((aw9535_gpio_t)gpio, &state)) {
        return false;
    }
    return (state == AW95XX_PIN_HIGH);
}

// 静态接口结构体
static audio_codec_gpio_if_t s_interface = {
    .setup = aw9535_gpio_setup,
    .set = aw9535_gpio_set,
    .get = aw9535_gpio_get,
};

// ====================  初始化函数 ====================
audio_codec_gpio_if_t *aw95xx_extgpio_init(i2c_master_bus_handle_t bus_handle,
                                           gpio_num_t int_pin,
                                           const aw95xx_init_config_t* init_cfg)
{
    if (!s_initialized) {
        s_bus_handle = bus_handle;
        s_int_pin = int_pin;
        aw95xx_get_instance(bus_handle, int_pin); // 构造单例
        s_initialized = true;

        if (init_cfg != nullptr) {
            s_init_cfg = *init_cfg;
            s_has_init_cfg = true;
            if (!aw95xx_get_instance(s_bus_handle, s_int_pin).applyInitConfig(s_init_cfg)) {
                ESP_LOGW(TAG, "applyInitConfig failed during first init");
            }
        }
    } else {
        // 可选：检查参数一致性，如果不一致可打印警告
        if (bus_handle != s_bus_handle || int_pin != s_int_pin) {
            ESP_LOGW(TAG, "aw95xx_extgpio_init called with different parameters, ignoring");
        }
        if (init_cfg != nullptr) {
            s_init_cfg = *init_cfg;
            s_has_init_cfg = true;
        }
        if (s_has_init_cfg) {
            if (!aw95xx_get_instance(s_bus_handle, s_int_pin).applyInitConfig(s_init_cfg)) {
                ESP_LOGW(TAG, "applyInitConfig failed during re-init");
            }
        }
    }
    return &s_interface;
}

audio_codec_gpio_if_t* aw95xx_get_codec_gpio(void)
{
    if (!s_initialized) {
        ESP_LOGE(TAG, "aw95xx_get_codec_gpio called before initialization");
        return nullptr;
    }
    return &s_interface;
}
