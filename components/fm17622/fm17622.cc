#include "fm17622.h"

#include <algorithm>
#include <string.h>
#include <utility>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace {
constexpr const char* kTag = "FM17622";

#ifndef FM17622_I2C_ADDR_DEFAULT
#define FM17622_I2C_ADDR_DEFAULT 0x24
#endif

constexpr uint32_t kI2cSpeedHz = 400 * 1000;
constexpr uint32_t kI2cTimeoutMs = 100;
constexpr uint32_t kCommandTimeoutMs = 50;
constexpr uint32_t kTagReportDedupMs = 500;

constexpr uint8_t JREG_COMMAND = 0x01;
constexpr uint8_t JREG_COMMIEN = 0x02;
constexpr uint8_t JREG_COMMIRQ = 0x04;
constexpr uint8_t JREG_STATUS1 = 0x07;
constexpr uint8_t JREG_FIFODATA = 0x09;
constexpr uint8_t JREG_FIFOLEVEL = 0x0A;
constexpr uint8_t JREG_CONTROL = 0x0C;
constexpr uint8_t JREG_BITFRAMING = 0x0D;

constexpr uint8_t JREG_TXMODE = 0x12;
constexpr uint8_t JREG_RXMODE = 0x13;
constexpr uint8_t JREG_TXCONTROL = 0x14;
constexpr uint8_t JREG_TXAUTO = 0x15;
constexpr uint8_t JREG_RXTRESHOLD = 0x18;
constexpr uint8_t JREG_MODWIDTH = 0x24;
constexpr uint8_t JREG_RFCFG = 0x26;
constexpr uint8_t JREG_GSN = 0x27;
constexpr uint8_t JREG_CWGSP = 0x28;
constexpr uint8_t JREG_TMODE = 0x2A;
constexpr uint8_t JREG_TPRESCALER = 0x2B;
constexpr uint8_t JREG_TRELOADHI = 0x2C;
constexpr uint8_t JREG_TRELOADLO = 0x2D;

constexpr uint8_t CMD_IDLE = 0x00;
constexpr uint8_t CMD_TRANSMIT = 0x04;
constexpr uint8_t CMD_TRANSCEIVE = 0x0C;
constexpr uint8_t CMD_SOFT_RESET = 0x0F;

constexpr uint8_t JBIT_IRQINV = 0x80;
constexpr uint8_t JBIT_RXI = 0x20;
constexpr uint8_t JBIT_HIALERTI = 0x08;
constexpr uint8_t JBIT_TIMERI = 0x01;
constexpr uint8_t JBIT_FLUSHFIFO = 0x80;
constexpr uint8_t JBIT_TX1RFEN = 0x01;
constexpr uint8_t JBIT_TX2RFEN = 0x02;
constexpr uint8_t JBIT_TAUTO = 0x80;

constexpr uint8_t RF_CMD_WUPA = 0x52;
constexpr uint8_t RF_CMD_ANTICOL = 0x93;

constexpr uint8_t MODWIDTH_106 = 0x26;
constexpr uint8_t RXGAIN_A = 4;
constexpr uint8_t GSNON_A = 15;
constexpr uint8_t GSP_A = 31;
constexpr uint8_t COLLLEVEL_A = 4;
constexpr uint8_t MINLEVEL_A = 5;

constexpr uint8_t kFwtConfig[16][4] = {
    {0x01, 0x00, 0x00, 0x08}, {0x01, 0x00, 0x00, 0x10}, {0x01, 0x00, 0x00, 0x20}, {0x01, 0x00, 0x00, 0x40},
    {0x01, 0x00, 0x00, 0x80}, {0x01, 0x00, 0x01, 0x00}, {0x01, 0x00, 0x02, 0x00}, {0x01, 0x00, 0x04, 0x00},
    {0x01, 0x00, 0x08, 0x00}, {0x01, 0x00, 0x10, 0x00}, {0x01, 0x00, 0x20, 0x00}, {0x01, 0x00, 0x40, 0x00},
    {0x01, 0x00, 0x80, 0x00}, {0x02, 0x00, 0x80, 0x00}, {0x04, 0x00, 0x80, 0x00}, {0x01, 0x00, 0x00, 0x80},
};

class RecursiveLockGuard {
public:
    explicit RecursiveLockGuard(SemaphoreHandle_t mutex) : mutex_(mutex), locked_(false) {
        if (mutex_ != nullptr) {
            locked_ = (xSemaphoreTakeRecursive(mutex_, pdMS_TO_TICKS(2000)) == pdTRUE);
        }
    }

    ~RecursiveLockGuard() {
        if (locked_) {
            xSemaphoreGiveRecursive(mutex_);
        }
    }

    bool locked() const { return locked_; }

private:
    SemaphoreHandle_t mutex_;
    bool locked_;
};
} // namespace

Fm17622::Fm17622(i2c_master_bus_handle_t bus_handle, ExtGpioFabric* gpio_fabric, extgpio_line_id_t irq_line,
                 extgpio_line_id_t sleep_line,
                 TagCardCallback tag_card_callback)
    : bus_handle_(bus_handle),
      i2c_dev_handle_(nullptr),
      i2c_addr_(FM17622_I2C_ADDR_DEFAULT),
      gpio_fabric_(gpio_fabric),
      irq_line_(irq_line),
      sleep_line_(sleep_line),
      reg_addr_mode_(RegAddrMode::kShifted),
      picc_a_{{0, 0}, {0, 0, 0, 0}, 0, 0},
      last_reported_picc_{{0, 0}, {0, 0, 0, 0}, 0, 0},
      last_reported_us_(0),
      irq_pending_(false),
      wait_task_(nullptr),
      tag_detect_task_(nullptr),
      stop_tag_detect_task_(false),
      tag_irq_pending_(false),
      tag_card_callback_(std::move(tag_card_callback)),
      op_mutex_(nullptr),
      ready_(false) {
    op_mutex_ = xSemaphoreCreateRecursiveMutex();
    if (op_mutex_ == nullptr) {
        ESP_LOGE(kTag, "create mutex failed");
        return;
    }
    ready_ = Init();
}

Fm17622::~Fm17622() {
    if (gpio_fabric_ != nullptr) {
        gpio_fabric_->AttachInterrupt(irq_line_, ExtGpioInterruptEdge::kNone, nullptr);
    }
    StopTagDetectTask();
    if (i2c_dev_handle_ != nullptr) {
        i2c_master_bus_rm_device(i2c_dev_handle_);
        i2c_dev_handle_ = nullptr;
    }
    if (op_mutex_ != nullptr) {
        vSemaphoreDelete(op_mutex_);
        op_mutex_ = nullptr;
    }
}

bool Fm17622::Init() {
    if (!InitI2cDevice()) {
        return false;
    }
    if (!InitExtGpio()) {
        return false;
    }
    if (!ConfigurePins()) {
        return false;
    }
    if (!PowerOnInit()) {
        ESP_LOGE(kTag, "power-on init failed");
        return false;
    }
    if (!DetectRegAddrMode()) {
        ESP_LOGE(kTag, "failed to detect register address mode");
        return false;
    }
    if (!HardReset()) {
        return false;
    }

    uint8_t status1 = 0;
    if (!ReadReg(JREG_STATUS1, &status1)) {
        ESP_LOGE(kTag, "read STATUS1 failed");
        return false;
    }
    ESP_LOGI(kTag, "STATUS1=0x%02X, i2c=0x%02X", status1, i2c_addr_);

    InitialReaderA();
    if (tag_card_callback_ != nullptr && !StartTagDetectTask()) {
        ESP_LOGE(kTag, "start tag detect task failed");
        return false;
    }
    return true;
}

bool Fm17622::InitI2cDevice() {
    esp_err_t probe_err = i2c_master_probe(bus_handle_, i2c_addr_, kI2cTimeoutMs);
    if (probe_err != ESP_OK) {
        ESP_LOGW(kTag, "probe i2c addr 0x%02X failed: %s", i2c_addr_, esp_err_to_name(probe_err));
    }

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = i2c_addr_;
    dev_cfg.scl_speed_hz = kI2cSpeedHz;

    esp_err_t err = i2c_master_bus_add_device(bus_handle_, &dev_cfg, &i2c_dev_handle_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2c add device 0x%02X failed: %s", i2c_addr_, esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Fm17622::InitExtGpio() {
    if (gpio_fabric_ == nullptr) {
        ESP_LOGE(kTag, "gpio fabric is null");
        return false;
    }

    if (!gpio_fabric_->HasLine(irq_line_) || !gpio_fabric_->HasLine(sleep_line_)) {
        ESP_LOGE(kTag, "gpio line missing: irq=0x%04X sleep=0x%04X",
                 static_cast<unsigned>(irq_line_), static_cast<unsigned>(sleep_line_));
        return false;
    }
    return true;
}

bool Fm17622::ConfigurePins() {
    if (!gpio_fabric_->SetLineDirection(sleep_line_, ExtGpioDirection::kOutput)) {
        ESP_LOGE(kTag, "set sleep pin direction failed");
        return false;
    }
    if (!gpio_fabric_->WriteLine(sleep_line_, false)) {
        ESP_LOGE(kTag, "set sleep pin initial level failed");
        return false;
    }

    if (!gpio_fabric_->SetLineDirection(irq_line_, ExtGpioDirection::kInput)) {
        ESP_LOGE(kTag, "set irq pin direction failed");
        return false;
    }
    gpio_fabric_->SetLinePolarityInversion(irq_line_, false);

    bool cb_ok = gpio_fabric_->AttachInterrupt(irq_line_, ExtGpioInterruptEdge::kBoth, [this](bool level_high) {
        if (!level_high) { // FM17622 IRQ 有效低
            irq_pending_.store(true, std::memory_order_release);
            TaskHandle_t waiting = wait_task_.load(std::memory_order_acquire);
            if (waiting != nullptr) {
                xTaskNotifyGive(waiting);
            }
            tag_irq_pending_.store(true, std::memory_order_release);
            TaskHandle_t tag_task = tag_detect_task_.load(std::memory_order_acquire);
            if (tag_task != nullptr) {
                xTaskNotifyGive(tag_task);
            }
        }
    });
    if (!cb_ok) {
        ESP_LOGE(kTag, "register irq callback failed");
        return false;
    }
    return true;
}

bool Fm17622::StartTagDetectTask() {
    TaskHandle_t existing = tag_detect_task_.load(std::memory_order_acquire);
    if (existing != nullptr) {
        return true;
    }

    stop_tag_detect_task_.store(false, std::memory_order_release);
    tag_irq_pending_.store(false, std::memory_order_release);

    TaskHandle_t task_handle = nullptr;
    if (xTaskCreate(TagDetectTask, "fm17622_tag", 4096, this, 5, &task_handle) != pdPASS) {
        ESP_LOGE(kTag, "create tag detect task failed");
        return false;
    }

    tag_detect_task_.store(task_handle, std::memory_order_release);
    return true;
}

void Fm17622::StopTagDetectTask() {
    stop_tag_detect_task_.store(true, std::memory_order_release);
    TaskHandle_t task_handle = tag_detect_task_.load(std::memory_order_acquire);
    if (task_handle != nullptr) {
        xTaskNotifyGive(task_handle);
        for (int i = 0; i < 20; ++i) {
            if (tag_detect_task_.load(std::memory_order_acquire) == nullptr) {
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        TaskHandle_t current = tag_detect_task_.exchange(nullptr, std::memory_order_acq_rel);
        if (current != nullptr) {
            vTaskDelete(current);
        }
    }
}

void Fm17622::TagDetectTask(void* arg) {
    auto* self = static_cast<Fm17622*>(arg);
    while (!self->stop_tag_detect_task_.load(std::memory_order_acquire)) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (self->stop_tag_detect_task_.load(std::memory_order_acquire)) {
            break;
        }
        if (!self->tag_irq_pending_.exchange(false, std::memory_order_acq_rel)) {
            continue;
        }
        self->HandleTagDetectEvent();
    }
    self->tag_detect_task_.store(nullptr, std::memory_order_release);
    vTaskDelete(nullptr);
}

void Fm17622::HandleTagDetectEvent() {
    if (tag_card_callback_ == nullptr) {
        return;
    }
    if (wait_task_.load(std::memory_order_acquire) != nullptr) {
        return;
    }

    PiccAInfo info = {};
    {
        RecursiveLockGuard lock(op_mutex_);
        if (!lock.locked()) {
            ESP_LOGE(kTag, "lock failed in HandleTagDetectEvent");
            return;
        }
        if (!ReaderACardActivate()) {
            return;
        }
        info = picc_a_;
    }
    const int64_t now_us = esp_timer_get_time();
    if (IsSamePiccA(info, last_reported_picc_) &&
        (now_us - last_reported_us_) < static_cast<int64_t>(kTagReportDedupMs) * 1000) {
        return;
    }
    last_reported_picc_ = info;
    last_reported_us_ = now_us;
    tag_card_callback_(info);
}

bool Fm17622::IsSamePiccA(const PiccAInfo& lhs, const PiccAInfo& rhs) const {
    return (memcmp(lhs.atqa, rhs.atqa, sizeof(lhs.atqa)) == 0) && (memcmp(lhs.uid, rhs.uid, sizeof(lhs.uid)) == 0) &&
           lhs.bcc == rhs.bcc && lhs.sak == rhs.sak;
}

bool Fm17622::PowerOnInit() {
    // Ensure FM17622 gets a clean NPD(SLEEP) rising edge during constructor-time init.
    if (!SetSleep(true)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
    if (!SetSleep(false)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    return true;
}

bool Fm17622::DetectRegAddrMode() {
    static const RegAddrMode modes[] = {
        RegAddrMode::kRaw,
        RegAddrMode::kShifted,
        RegAddrMode::kShiftedReadFlag,
    };

    for (RegAddrMode mode : modes) {
        reg_addr_mode_ = mode;
        if (!WriteReg(JREG_COMMAND, CMD_SOFT_RESET)) {
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
        uint8_t cmd = 0;
        if (ReadReg(JREG_COMMAND, &cmd) && cmd == 0x20) {
            ESP_LOGI(kTag, "register mode detected: %d", static_cast<int>(mode));
            return true;
        }
    }
    return false;
}

uint8_t Fm17622::EncodeRegForWrite(uint8_t reg) const {
    switch (reg_addr_mode_) {
        case RegAddrMode::kRaw:
            return reg;
        case RegAddrMode::kShifted:
        case RegAddrMode::kShiftedReadFlag:
            return static_cast<uint8_t>((reg << 1) & 0x7E);
        default:
            return reg;
    }
}

uint8_t Fm17622::EncodeRegForRead(uint8_t reg) const {
    switch (reg_addr_mode_) {
        case RegAddrMode::kRaw:
            return reg;
        case RegAddrMode::kShifted:
            return static_cast<uint8_t>((reg << 1) & 0x7E);
        case RegAddrMode::kShiftedReadFlag:
            return static_cast<uint8_t>((reg << 1) | 0x80);
        default:
            return reg;
    }
}

bool Fm17622::WriteReg(uint8_t reg, uint8_t value) {
    uint8_t tx[2] = {EncodeRegForWrite(reg), value};
    esp_err_t err = i2c_master_transmit(i2c_dev_handle_, tx, sizeof(tx), kI2cTimeoutMs);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "write reg 0x%02X failed: %s", reg, esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Fm17622::ReadReg(uint8_t reg, uint8_t* value) {
    if (value == nullptr) {
        return false;
    }
    uint8_t addr = EncodeRegForRead(reg);
    esp_err_t err = i2c_master_transmit_receive(i2c_dev_handle_, &addr, 1, value, 1, kI2cTimeoutMs);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "read reg 0x%02X failed: %s", reg, esp_err_to_name(err));
        return false;
    }
    return true;
}

bool Fm17622::ModifyReg(uint8_t reg, uint8_t mask, bool set) {
    uint8_t val = 0;
    if (!ReadReg(reg, &val)) {
        return false;
    }
    val = set ? static_cast<uint8_t>(val | mask) : static_cast<uint8_t>(val & ~mask);
    return WriteReg(reg, val);
}

bool Fm17622::FlushFifo() {
    return WriteReg(JREG_FIFOLEVEL, JBIT_FLUSHFIFO);
}

bool Fm17622::SetSleep(bool sleep) {
    return gpio_fabric_->WriteLine(sleep_line_, sleep);
}

bool Fm17622::IsReady() const {
    return ready_;
}

bool Fm17622::HardReset() {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in HardReset");
        return false;
    }

    if (!SetSleep(true)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(1));
    if (!SetSleep(false)) {
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    return true;
}

void Fm17622::InitialReaderA() {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in InitialReaderA");
        return;
    }

    WriteReg(JREG_MODWIDTH, MODWIDTH_106);
    ModifyReg(JREG_TXAUTO, 0x40, true); // Force 100ASK
    WriteReg(JREG_GSN, static_cast<uint8_t>(GSNON_A << 4));
    WriteReg(JREG_CWGSP, GSP_A);
    WriteReg(JREG_CONTROL, 0x10); // Initiator = 1
    WriteReg(JREG_RFCFG, static_cast<uint8_t>(RXGAIN_A << 4));
    WriteReg(JREG_RXTRESHOLD, static_cast<uint8_t>((MINLEVEL_A << 4) | COLLLEVEL_A));
}

void Fm17622::SetCarrierWave(bool enable) {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in SetCarrierWave");
        return;
    }

    ModifyReg(JREG_TXCONTROL, static_cast<uint8_t>(JBIT_TX1RFEN | JBIT_TX2RFEN), enable);
    vTaskDelay(pdMS_TO_TICKS(10));
}

bool Fm17622::ReaderAWakeup() {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in ReaderAWakeup");
        return false;
    }

    if (!WriteReg(JREG_TXMODE, 0x00) || !WriteReg(JREG_RXMODE, 0x00) || !WriteReg(JREG_COMMAND, CMD_IDLE) ||
        !FlushFifo() || !WriteReg(JREG_COMMIRQ, 0x7F) ||
        !WriteReg(JREG_COMMIEN, static_cast<uint8_t>(JBIT_IRQINV | JBIT_RXI | JBIT_HIALERTI | JBIT_TIMERI)) ||
        !WriteReg(JREG_FIFODATA, RF_CMD_WUPA) || !WriteReg(JREG_COMMAND, CMD_TRANSCEIVE) ||
        !WriteReg(JREG_BITFRAMING, 0x87)) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    uint8_t irq = 0;
    if (!WaitCommIrqEvent(&irq, kCommandTimeoutMs, true) || (irq & JBIT_TIMERI) != 0) {
        WriteReg(JREG_COMMIRQ, 0x7F);
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    uint8_t fifo_level = 0;
    if (!ReadReg(JREG_FIFOLEVEL, &fifo_level) || (fifo_level & 0x7F) != 2) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }
    const bool ok = ReadReg(JREG_FIFODATA, &picc_a_.atqa[0]) && ReadReg(JREG_FIFODATA, &picc_a_.atqa[1]);
    WriteReg(JREG_COMMIRQ, 0x7F);
    WriteReg(JREG_COMMIEN, JBIT_IRQINV);
    return ok;
}

bool Fm17622::ReaderAAntiColl() {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in ReaderAAntiColl");
        return false;
    }

    if (!WriteReg(JREG_TXMODE, 0x00) || !WriteReg(JREG_RXMODE, 0x00) || !WriteReg(JREG_COMMAND, CMD_IDLE) ||
        !FlushFifo() || !WriteReg(JREG_COMMIRQ, 0x7F) ||
        !WriteReg(JREG_COMMIEN, static_cast<uint8_t>(JBIT_IRQINV | JBIT_RXI | JBIT_HIALERTI | JBIT_TIMERI)) ||
        !WriteReg(JREG_FIFODATA, RF_CMD_ANTICOL) || !WriteReg(JREG_FIFODATA, 0x20) ||
        !WriteReg(JREG_COMMAND, CMD_TRANSCEIVE) || !WriteReg(JREG_BITFRAMING, 0x80)) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    uint8_t irq = 0;
    if (!WaitCommIrqEvent(&irq, kCommandTimeoutMs, true) || (irq & JBIT_TIMERI) != 0) {
        WriteReg(JREG_COMMIRQ, 0x7F);
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    uint8_t fifo_level = 0;
    if (!ReadReg(JREG_FIFOLEVEL, &fifo_level) || (fifo_level & 0x7F) != 5) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    const bool ok = !ReadReg(JREG_FIFODATA, &picc_a_.uid[0]) || !ReadReg(JREG_FIFODATA, &picc_a_.uid[1]) ||
        !ReadReg(JREG_FIFODATA, &picc_a_.uid[2]) || !ReadReg(JREG_FIFODATA, &picc_a_.uid[3]) ||
        !ReadReg(JREG_FIFODATA, &picc_a_.bcc);
    WriteReg(JREG_COMMIRQ, 0x7F);
    WriteReg(JREG_COMMIEN, JBIT_IRQINV);
    if (ok) {
        return false;
    }

    return static_cast<uint8_t>(picc_a_.uid[0] ^ picc_a_.uid[1] ^ picc_a_.uid[2] ^ picc_a_.uid[3]) == picc_a_.bcc;
}

bool Fm17622::ReaderASelect() {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in ReaderASelect");
        return false;
    }

    if (!WriteReg(JREG_TXMODE, 0x80) || !WriteReg(JREG_RXMODE, 0x80) || !WriteReg(JREG_COMMAND, CMD_IDLE) ||
        !FlushFifo() || !WriteReg(JREG_COMMIRQ, 0x7F) ||
        !WriteReg(JREG_COMMIEN, static_cast<uint8_t>(JBIT_IRQINV | JBIT_RXI | JBIT_HIALERTI | JBIT_TIMERI)) ||
        !WriteReg(JREG_FIFODATA, 0x93) ||
        !WriteReg(JREG_FIFODATA, 0x70) || !WriteReg(JREG_FIFODATA, picc_a_.uid[0]) ||
        !WriteReg(JREG_FIFODATA, picc_a_.uid[1]) || !WriteReg(JREG_FIFODATA, picc_a_.uid[2]) ||
        !WriteReg(JREG_FIFODATA, picc_a_.uid[3]) || !WriteReg(JREG_FIFODATA, picc_a_.bcc) ||
        !WriteReg(JREG_COMMAND, CMD_TRANSCEIVE) || !WriteReg(JREG_BITFRAMING, 0x80)) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    uint8_t irq = 0;
    if (!WaitCommIrqEvent(&irq, kCommandTimeoutMs, true) || (irq & JBIT_TIMERI) != 0) {
        WriteReg(JREG_COMMIRQ, 0x7F);
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }

    uint8_t fifo_level = 0;
    if (!ReadReg(JREG_FIFOLEVEL, &fifo_level) || (fifo_level & 0x7F) != 1) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
        return false;
    }
    const bool ok = ReadReg(JREG_FIFODATA, &picc_a_.sak);
    WriteReg(JREG_COMMIRQ, 0x7F);
    WriteReg(JREG_COMMIEN, JBIT_IRQINV);
    return ok;
}

bool Fm17622::ReaderACardActivate() {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in ReaderACardActivate");
        return false;
    }

    return ReaderAWakeup() && ReaderAAntiColl() && ReaderASelect();
}

bool Fm17622::DrainFifo(uint8_t* rcvbuf, size_t rcv_capacity, size_t* rcv_len) {
    uint8_t fifo_level = 0;
    if (!ReadReg(JREG_FIFOLEVEL, &fifo_level)) {
        return false;
    }
    const size_t avail = static_cast<size_t>(fifo_level & 0x7F);
    if (avail == 0) {
        return true;
    }
    if (*rcv_len + avail > rcv_capacity) {
        ESP_LOGE(kTag, "rx buffer overflow: have=%u need=%u cap=%u", static_cast<unsigned>(*rcv_len),
                 static_cast<unsigned>(avail), static_cast<unsigned>(rcv_capacity));
        return false;
    }
    for (size_t i = 0; i < avail; ++i) {
        if (!ReadReg(JREG_FIFODATA, &rcvbuf[*rcv_len])) {
            return false;
        }
        ++(*rcv_len);
    }
    return true;
}

bool Fm17622::WaitCommIrqEvent(uint8_t* irq_data, uint32_t timeout_ms, bool check_irq_pin) {
    const int64_t deadline_us = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;

    while (esp_timer_get_time() < deadline_us) {
        uint8_t irq = 0;
        if (!ReadReg(JREG_COMMIRQ, &irq)) {
            return false;
        }
        if ((irq & static_cast<uint8_t>(JBIT_RXI | JBIT_TIMERI | JBIT_HIALERTI)) != 0) {
            *irq_data = irq;
            return true;
        }

        if (!check_irq_pin) {
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }

        const int64_t remain_us = deadline_us - esp_timer_get_time();
        if (remain_us <= 0) {
            break;
        }

        TaskHandle_t this_task = xTaskGetCurrentTaskHandle();
        wait_task_.store(this_task, std::memory_order_release);
        if (!irq_pending_.exchange(false, std::memory_order_acq_rel)) {
            uint32_t wait_ms = static_cast<uint32_t>(std::min<int64_t>(remain_us / 1000, 20));
            if (wait_ms == 0) {
                wait_ms = 1;
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
        }
        wait_task_.store(nullptr, std::memory_order_release);
    }

    return false;
}

bool Fm17622::Iso14443_4HandleInternal(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen,
                                       uint8_t fwi, uint32_t timeout_ms, bool check_irq_pin) {
    RecursiveLockGuard lock(op_mutex_);
    if (!lock.locked()) {
        ESP_LOGE(kTag, "lock failed in Iso14443_4HandleInternal");
        return false;
    }

    if (sendbuf == nullptr || rcvbuf == nullptr || rcvlen == nullptr || *rcvlen == 0 || sendlen > 64 || fwi > 15) {
        return false;
    }

    size_t recv_len = 0;
    const size_t recv_cap = *rcvlen;
    *rcvlen = 0;
    irq_pending_.store(false, std::memory_order_release);

    if (!WriteReg(JREG_TXMODE, 0x80) || !WriteReg(JREG_RXMODE, 0x80) || !WriteReg(JREG_COMMAND, CMD_IDLE) ||
        !FlushFifo() || !WriteReg(JREG_COMMIRQ, 0x7F)) {
        return false;
    }
    if (check_irq_pin) {
        if (!WriteReg(JREG_COMMIEN, static_cast<uint8_t>(JBIT_IRQINV | JBIT_RXI | JBIT_HIALERTI | JBIT_TIMERI))) {
            return false;
        }
    }

    for (size_t i = 0; i < sendlen; ++i) {
        if (!WriteReg(JREG_FIFODATA, sendbuf[i])) {
            return false;
        }
    }

    if (!WriteReg(JREG_TMODE, static_cast<uint8_t>(kFwtConfig[fwi][0] | JBIT_TAUTO)) ||
        !WriteReg(JREG_TPRESCALER, kFwtConfig[fwi][1]) || !WriteReg(JREG_TRELOADHI, kFwtConfig[fwi][2]) ||
        !WriteReg(JREG_TRELOADLO, kFwtConfig[fwi][3]) || !WriteReg(JREG_COMMAND, CMD_TRANSCEIVE) ||
        !WriteReg(JREG_BITFRAMING, 0x80)) {
        return false;
    }

    const int64_t start_us = esp_timer_get_time();
    while ((esp_timer_get_time() - start_us) < static_cast<int64_t>(timeout_ms) * 1000) {
        const int64_t elapsed_ms = (esp_timer_get_time() - start_us) / 1000;
        uint32_t remain_ms = (elapsed_ms >= timeout_ms) ? 0 : (timeout_ms - static_cast<uint32_t>(elapsed_ms));
        uint8_t irq = 0;
        if (!WaitCommIrqEvent(&irq, std::max<uint32_t>(remain_ms, 1), check_irq_pin)) {
            continue;
        }

        if ((irq & JBIT_TIMERI) != 0) {
            WriteReg(JREG_COMMIRQ, 0x7F);
            if (check_irq_pin) {
                WriteReg(JREG_COMMIEN, JBIT_IRQINV);
            }
            return false;
        }

        if ((irq & JBIT_HIALERTI) != 0) {
            if (!DrainFifo(rcvbuf, recv_cap, &recv_len)) {
                return false;
            }
            WriteReg(JREG_COMMIRQ, JBIT_HIALERTI);
        }

        if ((irq & JBIT_RXI) != 0) {
            if (!DrainFifo(rcvbuf, recv_cap, &recv_len)) {
                return false;
            }
            WriteReg(JREG_COMMIRQ, 0x7F);
            if (check_irq_pin) {
                WriteReg(JREG_COMMIEN, JBIT_IRQINV);
            }
            *rcvlen = recv_len;
            return true;
        }
    }

    if (check_irq_pin) {
        WriteReg(JREG_COMMIEN, JBIT_IRQINV);
    }
    return false;
}

bool Fm17622::Iso14443_4Handle(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen, uint8_t fwi,
                               uint32_t timeout_ms) {
    return Iso14443_4HandleInternal(sendbuf, sendlen, rcvbuf, rcvlen, fwi, timeout_ms, false);
}

bool Fm17622::Iso14443_4HandleIt(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen, uint8_t fwi,
                                 uint32_t timeout_ms) {
    return Iso14443_4HandleInternal(sendbuf, sendlen, rcvbuf, rcvlen, fwi, timeout_ms, true);
}

const Fm17622::PiccAInfo& Fm17622::GetPiccAInfo() const {
    return picc_a_;
}
