#ifndef __NFC_H__
#define __NFC_H__

#include <stddef.h>
#include <stdint.h>

class Nfc {
public:
    struct PiccAInfo {
        uint8_t atqa[2];
        uint8_t uid[4];
        uint8_t bcc;
        uint8_t sak;
    };

    virtual ~Nfc() = default;

    virtual bool IsReady() const = 0;
    virtual bool HardReset() = 0;

    virtual void InitialReaderA() = 0;
    virtual void SetCarrierWave(bool enable) = 0;
    virtual bool ReaderAWakeup() = 0;
    virtual bool ReaderAAntiColl() = 0;
    virtual bool ReaderASelect() = 0;
    virtual bool ReaderACardActivate() = 0;

    virtual bool Iso14443_4Handle(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen,
                                  uint8_t fwi, uint32_t timeout_ms = 1000) = 0;
    virtual bool Iso14443_4HandleIt(const uint8_t* sendbuf, size_t sendlen, uint8_t* rcvbuf, size_t* rcvlen,
                                    uint8_t fwi, uint32_t timeout_ms = 1000) = 0;

    virtual const PiccAInfo& GetPiccAInfo() const = 0;
};

class NoNfc : public Nfc {
public:
    bool IsReady() const override { return false; }
    bool HardReset() override { return false; }

    void InitialReaderA() override {}
    void SetCarrierWave(bool) override {}
    bool ReaderAWakeup() override { return false; }
    bool ReaderAAntiColl() override { return false; }
    bool ReaderASelect() override { return false; }
    bool ReaderACardActivate() override { return false; }

    bool Iso14443_4Handle(const uint8_t*, size_t, uint8_t*, size_t*, uint8_t, uint32_t) override { return false; }
    bool Iso14443_4HandleIt(const uint8_t*, size_t, uint8_t*, size_t*, uint8_t, uint32_t) override { return false; }

    const PiccAInfo& GetPiccAInfo() const override {
        static const PiccAInfo kEmpty = {{0, 0}, {0, 0, 0, 0}, 0, 0};
        return kEmpty;
    }
};

#endif // __NFC_H__
