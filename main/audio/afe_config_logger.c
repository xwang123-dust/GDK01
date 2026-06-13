#include "afe_config_logger.h"
#include "esp_log.h"

static const char *TAG = "AFE_CONFIG";

// 枚举转字符串（静态函数）
static const char* aec_mode_to_str(aec_mode_t mode) {
    switch(mode) {
        case AEC_MODE_SR_LOW_COST: return "AEC_MODE_SR_LOW_COST";
        case AEC_MODE_SR_HIGH_PERF: return "AEC_MODE_SR_HIGH_PERF";
        case AEC_MODE_VOIP_LOW_COST: return "AEC_MODE_VOIP_LOW_COST";
        case AEC_MODE_VOIP_HIGH_PERF: return "AEC_MODE_VOIP_HIGH_PERF";
        default: return "UNKNOWN";
    }
}

static const char* afe_ns_mode_to_str(afe_ns_mode_t mode) {
    switch(mode) {
        case AFE_NS_MODE_WEBRTC: return "AFE_NS_MODE_WEBRTC";
        case AFE_NS_MODE_NET: return "AFE_NS_MODE_NET";
        default: return "UNKNOWN";
    }
}

static const char* vad_mode_to_str(vad_mode_t mode) {
    switch(mode) {
        case VAD_MODE_0: return "VAD_MODE_0";
        case VAD_MODE_1: return "VAD_MODE_1";
        case VAD_MODE_2: return "VAD_MODE_2";
        case VAD_MODE_3: return "VAD_MODE_3";
        case VAD_MODE_4: return "VAD_MODE_4";
        default: return "UNKNOWN";
    }
}

static const char* det_mode_to_str(det_mode_t mode) {
    switch(mode) {
        case DET_MODE_90: return "DET_MODE_90";
        case DET_MODE_95: return "DET_MODE_95";
        case DET_MODE_2CH_90: return "DET_MODE_2CH_90";
        case DET_MODE_2CH_95: return "DET_MODE_2CH_95";
        case DET_MODE_3CH_90: return "DET_MODE_3CH_90";
        case DET_MODE_3CH_95: return "DET_MODE_3CH_95";
        case DET_MODE_90_COPY_PARAMS: return "DET_MODE_90_COPY_PARAMS";
        default: return "UNKNOWN";
    }
}

static const char* afe_agc_mode_to_str(afe_agc_mode_t mode) {
    switch(mode) {
        case AFE_AGC_MODE_WEBRTC: return "AFE_AGC_MODE_WEBRTC";
        case AFE_AGC_MODE_WAKENET: return "AFE_AGC_MODE_WAKENET";
        default: return "UNKNOWN";
    }
}

static const char* afe_mode_to_str(afe_mode_t mode) {
    switch(mode) {
        case AFE_MODE_LOW_COST: return "AFE_MODE_LOW_COST";
        case AFE_MODE_HIGH_PERF: return "AFE_MODE_HIGH_PERF";
        default: return "UNKNOWN";
    }
}

static const char* afe_type_to_str(afe_type_t type) {
    switch(type) {
        case AFE_TYPE_SR: return "AFE_TYPE_SR";
        case AFE_TYPE_VC: return "AFE_TYPE_VC";
        case AFE_TYPE_VC_8K: return "AFE_TYPE_VC_8K";
        default: return "UNKNOWN";
    }
}

static const char* memory_alloc_mode_to_str(afe_memory_alloc_mode_t mode) {
    switch(mode) {
        case AFE_MEMORY_ALLOC_MORE_INTERNAL: return "AFE_MEMORY_ALLOC_MORE_INTERNAL";
        case AFE_MEMORY_ALLOC_INTERNAL_PSRAM_BALANCE: return "AFE_MEMORY_ALLOC_INTERNAL_PSRAM_BALANCE";
        case AFE_MEMORY_ALLOC_MORE_PSRAM: return "AFE_MEMORY_ALLOC_MORE_PSRAM";
        default: return "UNKNOWN";
    }
}

// 辅助函数：打印整数数组
static void print_int_array(const char *name, const uint8_t *arr, int len) {
    if (!arr || len <= 0) {
        ESP_LOGI(TAG, "  %s: NULL", name);
        return;
    }
    char buf[128] = {0};
    int offset = 0;
    for (int i = 0; i < len && offset < (int)sizeof(buf) - 8; i++) {
        offset += snprintf(buf + offset, sizeof(buf) - offset, "%d ", arr[i]);
    }
    ESP_LOGI(TAG, "  %s: [%s]", name, buf);
}

void afe_config_log(const afe_config_t *cfg) {
    if (!cfg) {
        ESP_LOGE(TAG, "Invalid config pointer (NULL)");
        return;
    }

    ESP_LOGI(TAG, "=== AFE Configuration ===");
    ESP_LOGI(TAG, "aec_init: %d", cfg->aec_init);
    ESP_LOGI(TAG, "aec_mode: %s", aec_mode_to_str(cfg->aec_mode));
    ESP_LOGI(TAG, "aec_filter_length: %d", cfg->aec_filter_length);
    ESP_LOGI(TAG, "se_init: %d", cfg->se_init);
    ESP_LOGI(TAG, "ns_init: %d", cfg->ns_init);
    ESP_LOGI(TAG, "ns_model_name: %s", cfg->ns_model_name ? cfg->ns_model_name : "NULL");
    ESP_LOGI(TAG, "afe_ns_mode: %s", afe_ns_mode_to_str(cfg->afe_ns_mode));
    ESP_LOGI(TAG, "vad_init: %d", cfg->vad_init);
    ESP_LOGI(TAG, "vad_mode: %s", vad_mode_to_str(cfg->vad_mode));
    ESP_LOGI(TAG, "vad_model_name: %s", cfg->vad_model_name ? cfg->vad_model_name : "NULL");
    ESP_LOGI(TAG, "vad_min_speech_ms: %d", cfg->vad_min_speech_ms);
    ESP_LOGI(TAG, "vad_min_noise_ms: %d", cfg->vad_min_noise_ms);
    ESP_LOGI(TAG, "vad_delay_ms: %d", cfg->vad_delay_ms);
    ESP_LOGI(TAG, "vad_mute_playback: %d", cfg->vad_mute_playback);
    ESP_LOGI(TAG, "vad_enable_channel_trigger: %d", cfg->vad_enable_channel_trigger);
    ESP_LOGI(TAG, "wakenet_init: %d", cfg->wakenet_init);
    ESP_LOGI(TAG, "wakenet_model_name: %s", cfg->wakenet_model_name ? cfg->wakenet_model_name : "NULL");
    ESP_LOGI(TAG, "wakenet_model_name_2: %s", cfg->wakenet_model_name_2 ? cfg->wakenet_model_name_2 : "NULL");
    ESP_LOGI(TAG, "wakenet_mode: %s", det_mode_to_str(cfg->wakenet_mode));
    ESP_LOGI(TAG, "agc_init: %d", cfg->agc_init);
    ESP_LOGI(TAG, "agc_mode: %s", afe_agc_mode_to_str(cfg->agc_mode));
    ESP_LOGI(TAG, "agc_compression_gain_db: %d", cfg->agc_compression_gain_db);
    ESP_LOGI(TAG, "agc_target_level_dbfs: %d", cfg->agc_target_level_dbfs);

    // pcm_config 子结构体
    ESP_LOGI(TAG, "pcm_config:");
    ESP_LOGI(TAG, "  total_ch_num: %d", cfg->pcm_config.total_ch_num);
    ESP_LOGI(TAG, "  mic_num: %d", cfg->pcm_config.mic_num);
    print_int_array("mic_ids", cfg->pcm_config.mic_ids, cfg->pcm_config.mic_num);
    ESP_LOGI(TAG, "  ref_num: %d", cfg->pcm_config.ref_num);
    print_int_array("ref_ids", cfg->pcm_config.ref_ids, cfg->pcm_config.ref_num);
    ESP_LOGI(TAG, "  sample_rate: %d", cfg->pcm_config.sample_rate);

    ESP_LOGI(TAG, "afe_mode: %s", afe_mode_to_str(cfg->afe_mode));
    ESP_LOGI(TAG, "afe_type: %s", afe_type_to_str(cfg->afe_type));
    ESP_LOGI(TAG, "afe_perferred_core: %d", cfg->afe_perferred_core);
    ESP_LOGI(TAG, "afe_perferred_priority: %d", cfg->afe_perferred_priority);
    ESP_LOGI(TAG, "afe_ringbuf_size: %d", cfg->afe_ringbuf_size);
    ESP_LOGI(TAG, "memory_alloc_mode: %s", memory_alloc_mode_to_str(cfg->memory_alloc_mode));
    ESP_LOGI(TAG, "afe_linear_gain: %f", cfg->afe_linear_gain);
    ESP_LOGI(TAG, "debug_init: %d", cfg->debug_init);
    ESP_LOGI(TAG, "fixed_first_channel: %d", cfg->fixed_first_channel);
}
