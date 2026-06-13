#pragma once

#include <stddef.h>
#include <stdint.h>

#include <esp_err.h>

namespace servo_kpower_i2c_v2_internal {

inline constexpr const char* kTag = "Servo_Kpower_I2C_V2";

inline constexpr uint16_t kBusinessAngleMaxDeg = 25;
inline constexpr uint16_t kRawFullScale = 1023;
inline constexpr int16_t kSpeedMinDps = 100;
inline constexpr int16_t kSpeedMaxDps = 1500;
inline constexpr uint16_t kWingParkAngleDeg = 15;

inline constexpr uint16_t kDefaultSpeedDps = 90;
inline constexpr uint16_t kParkSpeedDps = 120;
inline constexpr uint32_t kDefaultIntervalMs = 200;
inline constexpr uint32_t kIntervalMinMs = 50;
inline constexpr uint16_t kSweepArriveRawEpsilon = 28;
inline constexpr uint32_t kSweepArriveForceFlipMs = 8000;

inline constexpr uint8_t kRegServoId = 0x03;
inline constexpr uint8_t kRegSpeedMode = 0x11;
inline constexpr uint8_t kRegTorqueEnable = 0x18;
inline constexpr uint8_t kRegGoalPositionLow = 0x1E;
inline constexpr uint8_t kRegMovingSpeedLow = 0x20;
inline constexpr uint8_t kRegPresentPositionLow = 0x24;
inline constexpr uint8_t kRegStatus = 0x2C;

inline constexpr int16_t kMoveSpeedStopDps = 0;
inline constexpr int16_t kInvalidCachedSpeedReg = 0x7FFF;

inline constexpr int kI2cTimeoutMs = 200;
inline constexpr uint32_t kI2cReattachDelayMs = 15;
inline constexpr uint32_t kVddSettleColdMs = 200;
inline constexpr uint32_t kVddSettleWarmMs = 160;
inline constexpr uint32_t kPostIdProbeSettleMs = 120;
inline constexpr uint32_t kPowerSettleRampMs = kVddSettleColdMs;
inline constexpr uint32_t kPowerSettleShortMs = kVddSettleWarmMs;
inline constexpr unsigned kIdProbeRetries = 10;
inline constexpr uint32_t kIdProbeBackoffMs = 40;
inline constexpr uint32_t kPowerOffDwellMs = 80;
inline constexpr uint32_t kI2cStaleHandleRecoveryMs = 50;
inline constexpr unsigned kI2cXferWarnBurst = 8;
inline constexpr unsigned kInvalidStateRecoveryThreshold = 4;
inline constexpr unsigned kConsecutiveAlarmLatchThreshold = 5;
inline constexpr unsigned kMaxAutoRecoveryAttempts = 1;
inline constexpr unsigned kMaxManualRecoveryAttempts = 3;
inline constexpr uint32_t kManualRecoveryRetryDelayMs = 120;
inline constexpr uint32_t kRecoveryPowerResetLowMs = 5;
inline constexpr uint32_t kRecoveryPowerResetHighSettleMs = 50;
inline constexpr uint8_t kDumpRegStart = 0x00;
inline constexpr uint8_t kDumpRegEnd = 0x31;
inline constexpr size_t kDumpChunkSize = 8;
inline constexpr uint8_t kSpeedModeClosedLoop = 1;

constexpr uint16_t ClampAngle(uint16_t angle_deg) {
    return angle_deg > kBusinessAngleMaxDeg ? kBusinessAngleMaxDeg : angle_deg;
}

constexpr uint16_t AngleToRaw(uint16_t angle_deg) {
    return static_cast<uint16_t>(
        (static_cast<uint32_t>(ClampAngle(angle_deg)) * kRawFullScale) / kBusinessAngleMaxDeg);
}

constexpr uint16_t RawToAngle(uint16_t raw) {
    const uint16_t clamped = raw > kRawFullScale ? kRawFullScale : raw;
    return static_cast<uint16_t>(
        (static_cast<uint32_t>(clamped) * kBusinessAngleMaxDeg) / kRawFullScale);
}

constexpr int16_t ClampSpeedDps(int16_t speed_dps) {
    return speed_dps < kSpeedMinDps ? kSpeedMinDps
                                    : (speed_dps > kSpeedMaxDps ? kSpeedMaxDps : speed_dps);
}

constexpr int16_t BuildMoveSpeedReg(int16_t abs_speed_dps) {
    return ClampSpeedDps(abs_speed_dps);
}

constexpr bool HasArrivedRaw(uint16_t present_raw,
                             uint16_t target_raw,
                             uint16_t epsilon_raw) {
    return present_raw >= target_raw ? (present_raw - target_raw) <= epsilon_raw
                                     : (target_raw - present_raw) <= epsilon_raw;
}

struct DirectMoveDecision {
    int16_t speed_reg;
    bool arrived;
    bool should_write_goal;
};

constexpr DirectMoveDecision BuildDirectMoveDecision(uint16_t present_raw,
                                                     uint16_t target_raw,
                                                     int16_t abs_speed_dps,
                                                     uint16_t epsilon_raw) {
    const bool arrived = HasArrivedRaw(present_raw, target_raw, epsilon_raw);
    return DirectMoveDecision{
        BuildMoveSpeedReg(abs_speed_dps),
        arrived,
        !arrived,
    };
}

constexpr bool ShouldWriteDirectMoveCommand(uint16_t present_raw,
                                            uint16_t target_raw,
                                            int16_t abs_speed_dps,
                                            uint16_t last_goal_raw,
                                            int16_t last_speed_reg,
                                            uint16_t epsilon_raw) {
    const auto decision = BuildDirectMoveDecision(present_raw, target_raw, abs_speed_dps, epsilon_raw);
    if (!decision.should_write_goal) {
        return false;
    }
    return last_goal_raw != target_raw || last_speed_reg != decision.speed_reg;
}

constexpr bool ShouldRefreshSweepPresent(bool have_pos_this_tick, bool /*reserved*/) {
    return !have_pos_this_tick;
}

inline bool RecoverableXferError(esp_err_t err) {
    return err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_STATE;
}

}  // namespace servo_kpower_i2c_v2_internal
