#include "Desk_Companion_afe.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "desk_afe";
static srmodel_list_t *s_models;
static const esp_afe_sr_iface_t *s_iface;
static esp_afe_sr_data_t *s_afe;

desk_companion_status_t desk_companion_afe_init(size_t *feed_samples)
{
    if (feed_samples == NULL || s_models != NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    s_models = esp_srmodel_init("model");
    char *wake_model = s_models == NULL ? NULL : esp_srmodel_filter(s_models, ESP_WN_PREFIX, "nihaoxiaozhi");
    if (wake_model == NULL)
    {
        desk_companion_afe_deinit();
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    afe_config_t *config = afe_config_init("MR", s_models, AFE_TYPE_FD, AFE_MODE_LOW_COST);
    if (config == NULL)
    {
        desk_companion_afe_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    config->aec_init = true;
    config->aec_mode = AEC_MODE_FD_LOW_COST;
    config->aec_filter_length = 4;
    /* 播放中也要识别较轻的近端唤醒词；降低 NLP 对人声的误抑制。 */
    config->aec_nlp_level = AEC_NLP_LEVEL_NORMAL;
    config->se_init = false;
    config->ns_init = false;
    config->vad_init = false; /* 句末由服务端 VAD 判断，保留连续的 AEC 输出。 */
    config->agc_init = false;
    config->wakenet_init = true;
    config->wakenet_model_name = wake_model;
    config->wakenet_model_name_2 = NULL;
    config->wakenet_mode = DET_MODE_95;
    config->afe_linear_gain = CONFIG_DESK_COMPANION_MIC_GAIN;
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    config->afe_perferred_core = 1;
    config->afe_perferred_priority = 7;
    s_iface = esp_afe_handle_from_config(config);
    s_afe = s_iface == NULL ? NULL : s_iface->create_from_config(config);
    afe_config_free(config);
    if (s_afe == NULL)
    {
        desk_companion_afe_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    int chunk = s_iface->get_feed_chunksize(s_afe);
    if (chunk <= 0 || chunk > 2048 || s_iface->get_feed_channel_num(s_afe) != 2 ||
        s_iface->get_samp_rate(s_afe) != 16000)
    {
        desk_companion_afe_deinit();
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    *feed_samples = (size_t)chunk;
    s_iface->print_pipeline(s_afe);
    ESP_LOGI(TAG, "AFE ready: MR, device AEC enabled, wake=你好小智, feed=%d", chunk);
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_companion_afe_feed(const int16_t *mic_reference)
{
    if (s_afe == NULL || mic_reference == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    return s_iface->feed(s_afe, mic_reference) > 0 ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}

desk_companion_status_t desk_companion_afe_fetch(const int16_t **samples, size_t *count,
                                               bool *wake_detected, uint32_t timeout_ms)
{
    if (s_afe == NULL || samples == NULL || count == NULL || wake_detected == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    afe_fetch_result_t *result = s_iface->fetch_with_delay(s_afe, pdMS_TO_TICKS(timeout_ms));
    if (result == NULL)
    {
        return DESK_COMPANION_STATUS_TIMEOUT;
    }
    if (result->ret_value != ESP_OK || result->data == NULL || result->data_size <= 0 ||
        result->data_size % sizeof(int16_t) != 0)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    *samples = result->data;
    *count = (size_t)result->data_size / sizeof(int16_t);
    *wake_detected = result->wakeup_state == WAKENET_DETECTED;
    return DESK_COMPANION_STATUS_OK;
}

void desk_companion_afe_set_wake_enabled(bool enabled)
{
    if (s_afe == NULL)
    {
        return;
    }
    if (enabled)
    {
        int result = s_iface->enable_wakenet(s_afe);
        ESP_LOGI(TAG, "WakeNet enabled: result=%d", result);
    }
    else
    {
        int result = s_iface->disable_wakenet(s_afe);
        ESP_LOGI(TAG, "WakeNet disabled: result=%d", result);
    }
}

void desk_companion_afe_deinit(void)
{
    if (s_afe != NULL)
    {
        s_iface->destroy(s_afe);
    }
    s_afe = NULL;
    s_iface = NULL;
    if (s_models != NULL)
    {
        esp_srmodel_deinit(s_models);
    }
    s_models = NULL;
}
