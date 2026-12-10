#include "Desk_Companion_wakeword.h"
#include "esp_log.h"
#include "esp_wn_iface.h"
#include "esp_wn_models.h"
#include "model_path.h"

static const char *TAG = "desk_wakeword";
static srmodel_list_t *s_models;
static const esp_wn_iface_t *s_wakenet;
static model_iface_data_t *s_model;

desk_companion_status_t desk_companion_wakeword_init(size_t *samples_per_chunk)
{
    if (s_models != NULL || samples_per_chunk == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    s_models = esp_srmodel_init("model");
    char *name = s_models != NULL ? esp_srmodel_filter(s_models, ESP_WN_PREFIX, "nihaoxiaozhi") : NULL;
    if (name == NULL)
    {
        ESP_LOGE(TAG, "Wake model missing; flash must include srmodels/srmodels.bin");
        desk_companion_wakeword_deinit();
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    s_wakenet = esp_wn_handle_from_name(name);
    if (s_wakenet != NULL)
    {
        /* 与 esp-skainet / 小智直接 WakeNet 实现一致，使用 PSRAM 模式。 */
        s_model = s_wakenet->create(name, DET_MODE_95);
    }
    if (s_model == NULL)
    {
        desk_companion_wakeword_deinit();
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    int chunk = s_wakenet->get_samp_chunksize(s_model);
    if (chunk <= 0 || chunk > 2048 || s_wakenet->get_samp_rate(s_model) != 16000 ||
        s_wakenet->get_channel_num(s_model) != 1)
    {
        desk_companion_wakeword_deinit();
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    *samples_per_chunk = (size_t)chunk;
    ESP_LOGI(TAG, "WakeNet ready: model=%s, wake word=你好小智, chunk=%d, mode=DET_MODE_95", name, chunk);
    return DESK_COMPANION_STATUS_OK;
}

bool desk_companion_wakeword_detect(int16_t *samples)
{
    return s_model != NULL && s_wakenet->detect(s_model, samples) == WAKENET_DETECTED;
}

void desk_companion_wakeword_deinit(void)
{
    if (s_model != NULL)
    {
        s_wakenet->destroy(s_model);
        s_model = NULL;
    }
    s_wakenet = NULL;
    if (s_models != NULL)
    {
        esp_srmodel_deinit(s_models);
        s_models = NULL;
    }
}
