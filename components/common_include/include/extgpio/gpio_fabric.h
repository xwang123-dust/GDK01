#ifndef __GPIO_FABRIC_H__
#define __GPIO_FABRIC_H__

#include <stddef.h>
#include <stdint.h>
#include <functional>

using extgpio_line_id_t = uint16_t;
using extgpio_provider_id_t = uint8_t;

constexpr extgpio_line_id_t EXTGPIO_LINE_INVALID = 0xFFFF;
constexpr extgpio_provider_id_t EXTGPIO_PROVIDER_INVALID = 0xFF;
constexpr uint8_t EXTGPIO_PIN_INVALID = 0xFF;

enum class ExtGpioDirection : uint8_t {
    kOutput = 0,
    kInput = 1,
};

enum class ExtGpioInterruptEdge : uint8_t {
    kNone = 0,
    kRising,
    kFalling,
    kBoth,
};

// 初始化项（-1 表示跳过）
// dir: -1/0(output)/1(input)
// level: -1/0(inactive)/1(active)
// inv: -1/0(disable)/1(enable)
typedef struct {
    uint8_t pin;
    int8_t dir;
    int8_t level;
    int8_t inv;
} extgpio_pin_init_entry_t;

typedef struct {
    extgpio_line_id_t line_id;
    int8_t dir;
    int8_t level;
    int8_t inv;
} extgpio_line_init_entry_t;

// line 的 active_high 表示“逻辑 active=true”对应的物理电平
typedef struct {
    extgpio_line_id_t line_id;
    extgpio_provider_id_t provider_id;
    uint8_t pin;
    bool active_high;
} extgpio_line_binding_t;

class ExtGpioProvider {
public:
    using InterruptCallback = std::function<void(bool)>;
    virtual ~ExtGpioProvider() = default;

    virtual const char* Name() const = 0;
    virtual bool SetDirection(uint8_t pin, ExtGpioDirection dir) = 0;
    virtual bool Write(uint8_t pin, bool physical_high) = 0;
    virtual bool Read(uint8_t pin, bool* physical_high) = 0;
    virtual bool SetPolarityInversion(uint8_t pin, bool enable) = 0;
    virtual bool SetInterrupt(uint8_t pin, ExtGpioInterruptEdge edge, InterruptCallback callback) = 0;
};

class ExtGpioFabric {
public:
    static constexpr size_t kMaxProviders = 8;
    static constexpr size_t kMaxLines = 128;

    bool RegisterProvider(extgpio_provider_id_t provider_id, ExtGpioProvider* provider) {
        if (provider_id == EXTGPIO_PROVIDER_INVALID || provider == nullptr) {
            return false;
        }

        for (auto& slot : provider_slots_) {
            if (!slot.used) {
                continue;
            }
            if (slot.provider_id == provider_id) {
                slot.provider = provider;
                return true;
            }
        }

        for (auto& slot : provider_slots_) {
            if (slot.used) {
                continue;
            }
            slot.used = true;
            slot.provider_id = provider_id;
            slot.provider = provider;
            return true;
        }
        return false;
    }

    ExtGpioProvider* GetProvider(extgpio_provider_id_t provider_id) const {
        for (const auto& slot : provider_slots_) {
            if (slot.used && slot.provider_id == provider_id) {
                return slot.provider;
            }
        }
        return nullptr;
    }

    bool RegisterLine(const extgpio_line_binding_t& binding) {
        if (binding.line_id == EXTGPIO_LINE_INVALID || binding.provider_id == EXTGPIO_PROVIDER_INVALID ||
            binding.pin == EXTGPIO_PIN_INVALID) {
            return false;
        }
        if (GetProvider(binding.provider_id) == nullptr) {
            return false;
        }

        for (auto& slot : line_slots_) {
            if (!slot.used) {
                continue;
            }
            if (slot.binding.line_id == binding.line_id) {
                slot.binding = binding;
                return true;
            }
        }

        for (auto& slot : line_slots_) {
            if (slot.used) {
                continue;
            }
            slot.used = true;
            slot.binding = binding;
            return true;
        }
        return false;
    }

    bool HasLine(extgpio_line_id_t line_id) const {
        extgpio_line_binding_t binding = {};
        return FindLineBinding(line_id, &binding);
    }

    bool ApplyProviderInitTable(extgpio_provider_id_t provider_id, const extgpio_pin_init_entry_t* entries, size_t count) {
        ExtGpioProvider* provider = GetProvider(provider_id);
        if (provider == nullptr) {
            return false;
        }
        if (entries == nullptr || count == 0) {
            return true;
        }

        bool all_ok = true;
        for (size_t i = 0; i < count; ++i) {
            const auto& entry = entries[i];
            if (entry.pin == EXTGPIO_PIN_INVALID) {
                continue;
            }
            if (entry.dir >= 0) {
                bool ok = provider->SetDirection(entry.pin, entry.dir == 0 ? ExtGpioDirection::kOutput : ExtGpioDirection::kInput);
                all_ok = all_ok && ok;
            }
            if (entry.level >= 0) {
                bool ok = provider->Write(entry.pin, entry.level != 0);
                all_ok = all_ok && ok;
            }
            if (entry.inv >= 0) {
                bool ok = provider->SetPolarityInversion(entry.pin, entry.inv != 0);
                all_ok = all_ok && ok;
            }
        }
        return all_ok;
    }

    bool ApplyLineInitTable(const extgpio_line_init_entry_t* entries, size_t count) {
        if (entries == nullptr || count == 0) {
            return true;
        }

        bool all_ok = true;
        for (size_t i = 0; i < count; ++i) {
            const auto& entry = entries[i];
            if (entry.line_id == EXTGPIO_LINE_INVALID) {
                continue;
            }
            if (entry.dir >= 0) {
                bool ok = SetLineDirection(entry.line_id, entry.dir == 0 ? ExtGpioDirection::kOutput : ExtGpioDirection::kInput);
                all_ok = all_ok && ok;
            }
            if (entry.level >= 0) {
                bool ok = WriteLine(entry.line_id, entry.level != 0);
                all_ok = all_ok && ok;
            }
            if (entry.inv >= 0) {
                bool ok = SetLinePolarityInversion(entry.line_id, entry.inv != 0);
                all_ok = all_ok && ok;
            }
        }
        return all_ok;
    }

    bool SetLineDirection(extgpio_line_id_t line_id, ExtGpioDirection dir) {
        extgpio_line_binding_t binding = {};
        ExtGpioProvider* provider = GetLineProvider(line_id, &binding);
        return (provider != nullptr) && provider->SetDirection(binding.pin, dir);
    }

    bool WriteLine(extgpio_line_id_t line_id, bool logical_active) {
        extgpio_line_binding_t binding = {};
        ExtGpioProvider* provider = GetLineProvider(line_id, &binding);
        if (provider == nullptr) {
            return false;
        }
        const bool physical_high = binding.active_high ? logical_active : !logical_active;
        return provider->Write(binding.pin, physical_high);
    }

    bool ReadLine(extgpio_line_id_t line_id, bool* logical_active) {
        if (logical_active == nullptr) {
            return false;
        }
        extgpio_line_binding_t binding = {};
        ExtGpioProvider* provider = GetLineProvider(line_id, &binding);
        if (provider == nullptr) {
            return false;
        }
        bool physical_high = false;
        if (!provider->Read(binding.pin, &physical_high)) {
            return false;
        }
        *logical_active = binding.active_high ? physical_high : !physical_high;
        return true;
    }

    bool SetLinePolarityInversion(extgpio_line_id_t line_id, bool enable) {
        extgpio_line_binding_t binding = {};
        ExtGpioProvider* provider = GetLineProvider(line_id, &binding);
        return (provider != nullptr) && provider->SetPolarityInversion(binding.pin, enable);
    }

    bool AttachInterrupt(extgpio_line_id_t line_id, ExtGpioInterruptEdge edge, ExtGpioProvider::InterruptCallback callback) {
        extgpio_line_binding_t binding = {};
        ExtGpioProvider* provider = GetLineProvider(line_id, &binding);
        if (provider == nullptr) {
            return false;
        }
        return provider->SetInterrupt(binding.pin, edge, [active_high = binding.active_high, callback](bool physical_high) {
            if (!callback) {
                return;
            }
            const bool logical_active = active_high ? physical_high : !physical_high;
            callback(logical_active);
        });
    }

private:
    struct ProviderSlot {
        bool used = false;
        extgpio_provider_id_t provider_id = EXTGPIO_PROVIDER_INVALID;
        ExtGpioProvider* provider = nullptr;
    };

    struct LineSlot {
        bool used = false;
        extgpio_line_binding_t binding = {};
    };

    ExtGpioProvider* GetLineProvider(extgpio_line_id_t line_id, extgpio_line_binding_t* binding) const {
        if (!FindLineBinding(line_id, binding)) {
            return nullptr;
        }
        return GetProvider(binding->provider_id);
    }

    bool FindLineBinding(extgpio_line_id_t line_id, extgpio_line_binding_t* binding) const {
        if (binding == nullptr) {
            return false;
        }
        for (const auto& slot : line_slots_) {
            if (slot.used && slot.binding.line_id == line_id) {
                *binding = slot.binding;
                return true;
            }
        }
        return false;
    }

    ProviderSlot provider_slots_[kMaxProviders] = {};
    LineSlot line_slots_[kMaxLines] = {};
};

#endif // __GPIO_FABRIC_H__
