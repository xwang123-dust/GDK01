#pragma once

#include <stdint.h>

namespace dualeye_cit_unity {

enum class CitUnityAudioLoopbackPhase : uint8_t {
    kIdle = 0,
    kRecording,
    kPlayback,
};

bool cit_unity_audio_env_init();
bool cit_unity_audio_env_start_speaker_loop();
void cit_unity_audio_env_stop_speaker_loop();
void cit_unity_audio_env_flush_audio_state();
bool cit_unity_audio_env_start_loopback(uint32_t record_ms);
CitUnityAudioLoopbackPhase cit_unity_audio_env_get_loopback_phase();
bool cit_unity_audio_env_request_loopback_playback();
void cit_unity_audio_env_stop_loopback();

}  // namespace dualeye_cit_unity
