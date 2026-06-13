#ifndef __POWER_MANAGER_H__
#define __POWER_MANAGER_H__

#include <stddef.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "extgpio/gpio_fabric.h"

using extpower_domain_id_t = uint8_t;
constexpr extpower_domain_id_t EXTPOWER_DOMAIN_INVALID = 0xFF;

typedef struct {
    extpower_domain_id_t domain_id;
    const char* name;
    extgpio_line_id_t enable_line;
    uint16_t enable_delay_ms;
    uint16_t disable_delay_ms;
} extpower_domain_config_t;

typedef struct {
    extpower_domain_id_t domain_id;
    bool enabled;
} extpower_init_entry_t;

class ExtPowerManager {
public:
    static constexpr size_t kMaxDomains = 32;

    explicit ExtPowerManager(ExtGpioFabric* fabric)
        : fabric_(fabric), lock_(xSemaphoreCreateMutex()) {}

    ~ExtPowerManager() {
        if (lock_ != nullptr) {
            vSemaphoreDelete(lock_);
            lock_ = nullptr;
        }
    }

    bool RegisterDomain(const extpower_domain_config_t& config) {
        if (fabric_ == nullptr || config.domain_id == EXTPOWER_DOMAIN_INVALID || config.enable_line == EXTGPIO_LINE_INVALID ||
            !fabric_->HasLine(config.enable_line)) {
            return false;
        }

        Guard guard(lock_);
        if (!guard.locked) {
            return false;
        }

        for (auto& slot : domain_slots_) {
            if (!slot.used) {
                continue;
            }
            if (slot.config.domain_id == config.domain_id) {
                slot.config = config;
                return true;
            }
        }

        for (auto& slot : domain_slots_) {
            if (slot.used) {
                continue;
            }
            slot.used = true;
            slot.config = config;
            slot.ref_count = 0;
            slot.enabled = false;
            return true;
        }
        return false;
    }

    bool ApplyInitTable(const extpower_init_entry_t* entries, size_t count) {
        if (entries == nullptr || count == 0) {
            return true;
        }

        bool all_ok = true;
        for (size_t i = 0; i < count; ++i) {
            if (!SetEnabled(entries[i].domain_id, entries[i].enabled)) {
                all_ok = false;
            }
        }
        return all_ok;
    }

    bool SetEnabled(extpower_domain_id_t domain_id, bool enabled) {
        if (fabric_ == nullptr) {
            return false;
        }

        DomainSlot* slot = nullptr;
        {
            Guard guard(lock_);
            if (!guard.locked) {
                return false;
            }
            slot = FindDomainSlot(domain_id);
            if (slot == nullptr) {
                return false;
            }
        }

        if (!fabric_->SetLineDirection(slot->config.enable_line, ExtGpioDirection::kOutput)) {
            return false;
        }
        if (!fabric_->WriteLine(slot->config.enable_line, enabled)) {
            return false;
        }

        if (enabled && slot->config.enable_delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(slot->config.enable_delay_ms));
        } else if (!enabled && slot->config.disable_delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(slot->config.disable_delay_ms));
        }

        Guard guard(lock_);
        if (!guard.locked) {
            return false;
        }
        slot = FindDomainSlot(domain_id);
        if (slot == nullptr) {
            return false;
        }
        slot->enabled = enabled;
        slot->ref_count = enabled ? 1 : 0;
        return true;
    }

    bool Acquire(extpower_domain_id_t domain_id) {
        if (fabric_ == nullptr) {
            return false;
        }

        bool need_enable = false;
        {
            Guard guard(lock_);
            if (!guard.locked) {
                return false;
            }
            DomainSlot* slot = FindDomainSlot(domain_id);
            if (slot == nullptr) {
                return false;
            }
            need_enable = (slot->ref_count == 0);
            ++slot->ref_count;
        }

        if (!need_enable) {
            return true;
        }
        if (!SetEnabled(domain_id, true)) {
            Guard guard(lock_);
            if (guard.locked) {
                DomainSlot* slot = FindDomainSlot(domain_id);
                if (slot != nullptr && slot->ref_count > 0) {
                    --slot->ref_count;
                }
            }
            return false;
        }
        return true;
    }

    bool Release(extpower_domain_id_t domain_id) {
        bool need_disable = false;
        {
            Guard guard(lock_);
            if (!guard.locked) {
                return false;
            }
            DomainSlot* slot = FindDomainSlot(domain_id);
            if (slot == nullptr || slot->ref_count == 0) {
                return false;
            }
            --slot->ref_count;
            need_disable = (slot->ref_count == 0);
        }
        if (!need_disable) {
            return true;
        }
        return SetEnabled(domain_id, false);
    }

    bool IsEnabled(extpower_domain_id_t domain_id) const {
        Guard guard(lock_);
        if (!guard.locked) {
            return false;
        }
        const DomainSlot* slot = FindDomainSlotConst(domain_id);
        return (slot != nullptr) && slot->enabled;
    }

private:
    struct DomainSlot {
        bool used = false;
        extpower_domain_config_t config = {};
        uint16_t ref_count = 0;
        bool enabled = false;
    };

    struct Guard {
        explicit Guard(SemaphoreHandle_t lock) : lock(lock), locked(false) {
            if (lock != nullptr) {
                locked = (xSemaphoreTake(lock, pdMS_TO_TICKS(1000)) == pdTRUE);
            }
        }
        ~Guard() {
            if (locked && lock != nullptr) {
                xSemaphoreGive(lock);
            }
        }
        SemaphoreHandle_t lock;
        bool locked;
    };

    DomainSlot* FindDomainSlot(extpower_domain_id_t domain_id) {
        for (auto& slot : domain_slots_) {
            if (slot.used && slot.config.domain_id == domain_id) {
                return &slot;
            }
        }
        return nullptr;
    }

    const DomainSlot* FindDomainSlotConst(extpower_domain_id_t domain_id) const {
        for (const auto& slot : domain_slots_) {
            if (slot.used && slot.config.domain_id == domain_id) {
                return &slot;
            }
        }
        return nullptr;
    }

    ExtGpioFabric* fabric_;
    mutable SemaphoreHandle_t lock_;
    DomainSlot domain_slots_[kMaxDomains] = {};
};

#endif // __POWER_MANAGER_H__
