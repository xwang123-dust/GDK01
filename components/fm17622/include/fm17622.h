#ifndef FM17622_H_
#define FM17622_H_

#include <atomic>
#include <functional>
#include <stddef.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "extgpio/gpio_fabric.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nfc/nfc.h"

class Fm17622 : public Nfc {
public:
    using PiccAInfo = Nfc::PiccAInfo;
    using TagCardCallback = std::function<void(const PiccAInfo&)>;

    Fm17622(i2c_master_bus_handle_t bus_handle, ExtGpioFabric* gpio_fabric, extgpio_line_id_t irq_line,
            extgpio_line_id_t sleep_line,
            TagCardCallback tag_card_callback = nullptr);
    ~Fm17622();

    bool IsReady() const override;
    bool HardReset() override;

    void InitialReaderA() override;
    void SetCarrierWave(bool enable) override;
    bool ReaderAWakeup() override;
    bool ReaderAAntiColl() override;
    bool ReaderASelect() override;
    bool ReaderACardActivate() override;

    // rcvlen 入参为缓冲区容量，出参为实际接收长度
    bool Iso14443_4Handle(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen, uint8_t fwi,
                          uint32_t timeout_ms = 1000) override;
    // 中断流程（IRQ 来自逻辑线）；若 IRQ 不可用则自动退化为轮询 COMMIRQ
    bool Iso14443_4HandleIt(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen, uint8_t fwi,
                            uint32_t timeout_ms = 1000) override;

    const PiccAInfo& GetPiccAInfo() const override;

private:
    enum class RegAddrMode {
        kRaw = 0,
        kShifted,
        kShiftedReadFlag,
    };

    bool Init();
    bool InitI2cDevice();
    bool InitExtGpio();
    bool ConfigurePins();
    bool PowerOnInit();
    bool DetectRegAddrMode();

    bool WriteReg(uint8_t reg, uint8_t value);
    bool ReadReg(uint8_t reg, uint8_t* value);
    bool ModifyReg(uint8_t reg, uint8_t mask, bool set);
    bool FlushFifo();
    bool SetSleep(bool sleep);
    bool WaitCommIrqEvent(uint8_t* irq_data, uint32_t timeout_ms, bool check_irq_pin);
    bool DrainFifo(uint8_t* rcvbuf, size_t rcv_capacity, size_t* rcv_len);
    bool Iso14443_4HandleInternal(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen,
                                  uint8_t fwi, uint32_t timeout_ms, bool check_irq_pin);
    bool StartTagDetectTask();
    void StopTagDetectTask();
    void HandleTagDetectEvent();
    static void TagDetectTask(void* arg);
    bool IsSamePiccA(const PiccAInfo& lhs, const PiccAInfo& rhs) const;

    uint8_t EncodeRegForWrite(uint8_t reg) const;
    uint8_t EncodeRegForRead(uint8_t reg) const;

    i2c_master_bus_handle_t bus_handle_;
    i2c_master_dev_handle_t i2c_dev_handle_;
    uint8_t i2c_addr_;

    ExtGpioFabric* gpio_fabric_;
    extgpio_line_id_t irq_line_;
    extgpio_line_id_t sleep_line_;

    RegAddrMode reg_addr_mode_;
    PiccAInfo picc_a_;
    PiccAInfo last_reported_picc_;
    int64_t last_reported_us_;
    std::atomic<bool> irq_pending_;
    std::atomic<TaskHandle_t> wait_task_;
    std::atomic<TaskHandle_t> tag_detect_task_;
    std::atomic<bool> stop_tag_detect_task_;
    std::atomic<bool> tag_irq_pending_;
    TagCardCallback tag_card_callback_;
    SemaphoreHandle_t op_mutex_;
    bool ready_;
};

#endif // FM17622_H_
