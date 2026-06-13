#ifndef AUDIO_AEC_PROFILE_H_
#define AUDIO_AEC_PROFILE_H_

#include <esp_aec.h>

struct AudioAecProfile {
    aec_mode_t mode;
    const char* name;
};

inline constexpr AudioAecProfile GetVoiceAecProfile() {
#if defined(XIAOZHI_AUDIO_DEVICE_AEC_LOW_COST)
    return {AEC_MODE_VOIP_LOW_COST, "AEC_MODE_VOIP_LOW_COST"};
#else
    return {AEC_MODE_VOIP_HIGH_PERF, "AEC_MODE_VOIP_HIGH_PERF"};
#endif
}

inline constexpr AudioAecProfile GetSpeechAecProfile() {
#if defined(XIAOZHI_AUDIO_DEVICE_AEC_LOW_COST)
    return {AEC_MODE_SR_LOW_COST, "AEC_MODE_SR_LOW_COST"};
#else
    return {AEC_MODE_SR_HIGH_PERF, "AEC_MODE_SR_HIGH_PERF"};
#endif
}

#endif  // AUDIO_AEC_PROFILE_H_
