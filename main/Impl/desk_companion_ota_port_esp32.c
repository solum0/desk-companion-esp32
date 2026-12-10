/* OTA 平台适配：Flash、镜像验证、TLS 和启动状态只留在私有实现。 */
#include "desk_companion_ota_port.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "Desk_Companion_network.h"

static const char *TAG = "desk_ota_port";
static desk_ota_record_t s_record;
static bool s_record_ready;
static bool s_boot_healthy;
static char s_device_id[18];
static char s_client_id[37];
typedef struct
{
    uint32_t format;
    char id[17];
    char target[32];
    char previous[32];
    char running[32];
    char result[24];
    char reason[128];
    bool pending;
} ota_report_t;
static ota_report_t s_report;

static desk_companion_status_t ota_identity_cache(void);

bool desk_ota_boot_healthy(void)
{
    return s_boot_healthy;
}

const char *desk_ota_current_version(void)
{
    return esp_app_get_description()->version;
}

const char *desk_ota_board_id(void)
{
    return DESK_PRODUCT_BOARD_ID;
}

const char *desk_ota_chip(void)
{
    return CONFIG_IDF_TARGET;
}

const char *desk_ota_service_url(void)
{
    return CONFIG_XIAOZHI_OTA_URL;
}

uint32_t desk_ota_assets_version(void)
{
    return DESK_PRODUCT_ASSETS_VERSION;
}

uint32_t desk_ota_slot_size(void)
{
    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);
    return partition == NULL ? 0 : partition->size;
}

uint32_t desk_ota_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static desk_companion_status_t ota_record_save(void)
{
    nvs_handle_t store;
    esp_err_t error = nvs_open("desk_ota", NVS_READWRITE, &store);
    if (error == ESP_OK)
    {
        error = nvs_set_blob(store, "state", &s_record, sizeof(s_record));
        if (error == ESP_OK)
        {
            error = nvs_commit(store);
        }
        nvs_close(store);
    }
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "OTA journal commit failed: %s", esp_err_to_name(error));
    }
    return error == ESP_OK ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}

static desk_companion_status_t ota_report_save(void)
{
    nvs_handle_t store;
    esp_err_t error = nvs_open("desk_ota", NVS_READWRITE, &store);
    if (error == ESP_OK)
    {
        error = nvs_set_blob(store, "report", &s_report, sizeof(s_report));
        if (error == ESP_OK)
        {
            error = nvs_commit(store);
        }
        nvs_close(store);
    }
    return error == ESP_OK ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_IO;
}

static void ota_report_update(const char *result)
{
    const char *target = s_record.target[0] != '\0' ? s_record.target : desk_ota_current_version();
    if (s_report.id[0] == '\0' || strcmp(s_report.target, target) != 0)
    {
        memset(&s_report, 0, sizeof(s_report));
        s_report.format = 1;
        uint32_t words[2];
        esp_fill_random(words, sizeof(words));
        snprintf(s_report.id, sizeof(s_report.id), "%08lx%08lx", (unsigned long)words[0], (unsigned long)words[1]);
    }
    snprintf(s_report.target, sizeof(s_report.target), "%s", target);
    snprintf(s_report.previous, sizeof(s_report.previous), "%s", s_record.previous);
    snprintf(s_report.running, sizeof(s_report.running), "%s", desk_ota_current_version());
    snprintf(s_report.result, sizeof(s_report.result), "%s", result);
    snprintf(s_report.reason, sizeof(s_report.reason), "%s", s_record.reason);
    s_report.pending = true;
    desk_companion_status_t saved = ota_report_save();
    ESP_LOGI(TAG, "OTA_RESULT_QUEUED target=%s result=%s saved=%d", target, result, saved);
}

desk_companion_status_t desk_ota_report_result(void)
{
    if (!s_report.pending)
    {
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    if (!desk_companion_network_is_ready() || ota_identity_cache() != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    /* 复用已持久化的设备票据；过期时保留结果，业务刷新票据后再次上传。 */
    nvs_handle_t store;
    char token[44] = {0};
    size_t capacity = sizeof(token);
    if (nvs_open("mqtt", NVS_READONLY, &store) != ESP_OK)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    esp_err_t error = nvs_get_str(store, "password", token, &capacity);
    nvs_close(store);
    if (error != ESP_OK || strlen(token) != 43)
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    const char *suffix = strstr(CONFIG_XIAOZHI_OTA_URL, "/xiaozhi/hybrid/ota/");
    if (suffix == NULL)
    {
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    char url[DESK_OTA_URL_SIZE];
    snprintf(url, sizeof(url), "%.*s/xiaozhi/hybrid/firmware/result", (int)(suffix - CONFIG_XIAOZHI_OTA_URL), CONFIG_XIAOZHI_OTA_URL);
    cJSON *body = cJSON_CreateObject();
    if (body == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    bool complete = cJSON_AddStringToObject(body, "report_id", s_report.id) != NULL &&
        cJSON_AddStringToObject(body, "target_version", s_report.target) != NULL &&
        cJSON_AddStringToObject(body, "previous_version", s_report.previous) != NULL &&
        cJSON_AddStringToObject(body, "running_version", s_report.running) != NULL &&
        cJSON_AddStringToObject(body, "result", s_report.result) != NULL &&
        cJSON_AddStringToObject(body, "reason", s_report.reason) != NULL &&
        cJSON_AddStringToObject(body, "board", desk_ota_board_id()) != NULL &&
        cJSON_AddStringToObject(body, "chip", desk_ota_chip()) != NULL;
    char *json = complete ? cJSON_PrintUnformatted(body) : NULL;
    cJSON_Delete(body);
    if (json == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    esp_http_client_config_t config = {
        .url = url, .method = HTTP_METHOD_POST, .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 5000, .disable_auto_redirect = true, .buffer_size = 1024,
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    desk_companion_status_t status = DESK_COMPANION_STATUS_IO;
    if (http != NULL)
    {
        char authorization[52];
        snprintf(authorization, sizeof(authorization), "Bearer %s", token);
        esp_http_client_set_header(http, "Authorization", authorization);
        esp_http_client_set_header(http, "Device-Id", s_device_id);
        esp_http_client_set_header(http, "Client-Id", s_client_id);
        esp_http_client_set_header(http, "Content-Type", "application/json");
        esp_http_client_set_post_field(http, json, strlen(json));
        error = esp_http_client_perform(http);
        int code = esp_http_client_get_status_code(http);
        if (error == ESP_OK && code == 204)
        {
            s_report.pending = false;
            status = ota_report_save();
            if (status != DESK_COMPANION_STATUS_OK)
            {
                s_report.pending = true;
            }
            ESP_LOGI(TAG, "OTA_RESULT_UPLOADED target=%s result=%s persisted=%d", s_report.target, s_report.result, status);
        }
        else
        {
            ESP_LOGW(TAG, "OTA_RESULT_RETRY target=%s http=%d error=%s", s_report.target, code, esp_err_to_name(error));
        }
        esp_http_client_cleanup(http);
    }
    free(json);
    return status;
}

bool desk_ota_report_pending(void)
{
    return s_report.pending;
}

bool desk_ota_boot_pending(void)
{
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

desk_companion_status_t desk_ota_boot_init(void)
{
    s_boot_healthy = false;
    memset(&s_record, 0, sizeof(s_record));
    s_record.format = 1;
    nvs_handle_t store;
    esp_err_t error = nvs_open("desk_ota", NVS_READONLY, &store);
    if (error == ESP_OK)
    {
        size_t length = sizeof(s_record);
        error = nvs_get_blob(store, "state", &s_record, &length);
        nvs_close(store);
        if (error == ESP_OK && (length != sizeof(s_record) || s_record.format != 1 ||
            s_record.phase > DESK_OTA_ROLLED_BACK ||
            memchr(s_record.target, 0, sizeof(s_record.target)) == NULL ||
            memchr(s_record.previous, 0, sizeof(s_record.previous)) == NULL ||
            memchr(s_record.blocked, 0, sizeof(s_record.blocked)) == NULL ||
            memchr(s_record.reason, 0, sizeof(s_record.reason)) == NULL))
        {
            return DESK_COMPANION_STATUS_INVALID_STATE;
        }
    }
    if (error != ESP_OK && error != ESP_ERR_NVS_NOT_FOUND)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    s_record_ready = true;
    memset(&s_report, 0, sizeof(s_report));
    if (nvs_open("desk_ota", NVS_READONLY, &store) == ESP_OK)
    {
        size_t length = sizeof(s_report);
        error = nvs_get_blob(store, "report", &s_report, &length);
        nvs_close(store);
        if (error != ESP_OK || length != sizeof(s_report) || s_report.format != 1 ||
            memchr(s_report.id, 0, sizeof(s_report.id)) == NULL ||
            memchr(s_report.target, 0, sizeof(s_report.target)) == NULL ||
            memchr(s_report.previous, 0, sizeof(s_report.previous)) == NULL ||
            memchr(s_report.running, 0, sizeof(s_report.running)) == NULL ||
            memchr(s_report.result, 0, sizeof(s_report.result)) == NULL ||
            memchr(s_report.reason, 0, sizeof(s_report.reason)) == NULL)
        {
            memset(&s_report, 0, sizeof(s_report));
        }
    }
    if ((s_record.phase == DESK_OTA_PENDING || s_record.phase == DESK_OTA_STAGED) &&
        strcmp(s_record.target, desk_ota_current_version()) != 0)
    {
        const esp_partition_t *invalid = esp_ota_get_last_invalid_partition();
        esp_app_desc_t description;
        bool rolled_back = invalid != NULL && esp_ota_get_partition_description(invalid, &description) == ESP_OK &&
                           strcmp(description.version, s_record.target) == 0;
        s_record.phase = rolled_back ? DESK_OTA_ROLLED_BACK : DESK_OTA_FAILED;
        if (rolled_back)
        {
            snprintf(s_record.blocked, sizeof(s_record.blocked), "%s", s_record.target);
        }
        snprintf(s_record.reason, sizeof(s_record.reason), "%s", rolled_back ? "Boot error" : "OTA interrupted");
        s_record.presented = false;
        ESP_LOGW(TAG, "OTA_BOOT_RECOVERY target=%s current=%s rolled_back=%d", s_record.target,
                 desk_ota_current_version(), rolled_back);
        ota_report_update(rolled_back ? "rolled_back" : "failed");
        return ota_record_save();
    }
    if (s_record.phase == DESK_OTA_DOWNLOADING)
    {
        s_record.phase = DESK_OTA_FAILED;
        snprintf(s_record.reason, sizeof(s_record.reason), "Download interrupted");
        s_record.presented = false;
        ESP_LOGW(TAG, "OTA_DOWNLOAD_INTERRUPTED target=%s current=%s slot=%s", s_record.target,
                 desk_ota_current_version(), esp_ota_get_running_partition()->label);
        ota_report_update("failed");
        return ota_record_save();
    }
    if (s_record.phase == DESK_OTA_ROLLED_BACK && !s_record.presented &&
        (strcmp(s_report.target, s_record.target) != 0 || strcmp(s_report.result, "rolled_back") != 0 ||
         strcmp(s_report.running, desk_ota_current_version()) != 0))
    {
        ota_report_update("rolled_back");
    }
    ESP_LOGI(TAG, "Boot version=%s revision=%s partition=%s pending=%d phase=%u", desk_ota_current_version(),
             DESK_BUILD_REVISION, esp_ota_get_running_partition()->label, desk_ota_boot_pending(), (unsigned)s_record.phase);
    return DESK_COMPANION_STATUS_OK;
}

desk_companion_status_t desk_ota_boot_complete(bool healthy, const char *reason)
{
    if (!s_record_ready)
    {
        if (!healthy && desk_ota_boot_pending())
        {
            ESP_LOGE(TAG, "Early boot failure: %s; journal unavailable", reason != NULL ? reason : "Hardware error");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    if (desk_ota_boot_pending())
    {
        if (!healthy)
        {
            s_record.phase = DESK_OTA_ROLLED_BACK;
            snprintf(s_record.target, sizeof(s_record.target), "%s", desk_ota_current_version());
            snprintf(s_record.blocked, sizeof(s_record.blocked), "%s", desk_ota_current_version());
            snprintf(s_record.reason, sizeof(s_record.reason), "%s", reason != NULL ? reason : "Hardware error");
            s_record.presented = false;
            desk_companion_status_t saved = ota_record_save();
            ota_report_update("self_test_failed");
            desk_ota_report_result();
            ESP_LOGE(TAG, "OTA_SELF_TEST_FAILED target=%s reason=%s saved=%d rollback_possible=%d",
                     s_record.target, s_record.reason, saved, esp_ota_check_rollback_is_possible());
            esp_err_t error = esp_ota_mark_app_invalid_rollback_and_reboot();
            ESP_LOGE(TAG, "Rollback did not reboot: %s", esp_err_to_name(error));
            return DESK_COMPANION_STATUS_FAILURE;
        }
        esp_err_t error = esp_ota_mark_app_valid_cancel_rollback();
        if (error != ESP_OK)
        {
            ESP_LOGE(TAG, "OTA confirmation failed: %s", esp_err_to_name(error));
            return DESK_COMPANION_STATUS_IO;
        }
        s_record.phase = DESK_OTA_SUCCESS;
        snprintf(s_record.target, sizeof(s_record.target), "%s", desk_ota_current_version());
        s_record.reason[0] = '\0';
        s_record.presented = false;
        ESP_LOGI(TAG, "OTA_CONFIRMED version=%s self_test=PASS", s_record.target);
        s_boot_healthy = true;
        ota_report_update("success");
        return ota_record_save();
    }
    /* 首次串口部署没有有效 otadata；健康后建立可供下一次升级回退的基线。 */
    if (healthy)
    {
        esp_ota_img_states_t state;
        const esp_partition_t *running = esp_ota_get_running_partition();
        if (esp_ota_get_state_partition(running, &state) != ESP_OK)
        {
            if (esp_ota_set_boot_partition(running) != ESP_OK)
            {
                return DESK_COMPANION_STATUS_IO;
            }
        }
        if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK)
        {
            return DESK_COMPANION_STATUS_IO;
        }
        s_boot_healthy = true;
        if ((s_record.phase == DESK_OTA_PENDING || s_record.phase == DESK_OTA_STAGED) &&
            strcmp(s_record.target, desk_ota_current_version()) == 0)
        {
            s_record.phase = DESK_OTA_SUCCESS;
            s_record.reason[0] = '\0';
            s_record.presented = false;
            ota_report_update("success");
            return ota_record_save();
        }
    }
    return DESK_COMPANION_STATUS_OK;
}

void desk_ota_boot_record(desk_ota_record_t *record)
{
    if (record != NULL)
    {
        *record = s_record;
    }
}

desk_companion_status_t desk_ota_result_presented(void)
{
    s_record.presented = true;
    return ota_record_save();
}

bool desk_ota_version_blocked(const char *version)
{
    return version != NULL && s_record.blocked[0] != '\0' && strcmp(version, s_record.blocked) == 0;
}

static bool ota_json_string(cJSON *root, const char *name, char *destination, size_t capacity)
{
    cJSON *value = cJSON_GetObjectItemCaseSensitive(root, name);
    if (!cJSON_IsString(value) || strlen(value->valuestring) >= capacity)
    {
        return false;
    }
    snprintf(destination, capacity, "%s", value->valuestring);
    return true;
}

static bool ota_json_number(cJSON *root, const char *name, uint32_t *number)
{
    cJSON *value = cJSON_GetObjectItemCaseSensitive(root, name);
    if (!cJSON_IsNumber(value) || value->valuedouble < 0 || value->valuedouble > UINT32_MAX ||
        value->valuedouble != (uint32_t)value->valuedouble)
    {
        return false;
    }
    *number = (uint32_t)value->valuedouble;
    return true;
}

desk_companion_status_t desk_ota_check_release(desk_ota_manifest_t *manifest,
                                               desk_ota_continue_t can_continue, void *context)
{
    const char *suffix = strstr(CONFIG_XIAOZHI_OTA_URL, "/xiaozhi/hybrid/ota/");
    if (manifest == NULL || can_continue == NULL || suffix == NULL || strcmp(suffix, "/xiaozhi/hybrid/ota/") != 0)
    {
        return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    memset(manifest, 0, sizeof(*manifest));
    char url[DESK_OTA_URL_SIZE];
    int length = snprintf(url, sizeof(url), "%.*s/xiaozhi/hybrid/firmware/check?board=%s&chip=%s&assets_version=%lu&version=%s",
                          (int)(suffix - CONFIG_XIAOZHI_OTA_URL), CONFIG_XIAOZHI_OTA_URL, desk_ota_board_id(),
                          desk_ota_chip(), (unsigned long)desk_ota_assets_version(), desk_ota_current_version());
    if (length < 0 || (size_t)length >= sizeof(url))
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    if (s_device_id[0] == '\0' || s_client_id[0] == '\0')
    {
        return DESK_COMPANION_STATUS_IO;
    }
    esp_http_client_config_t config = {
        .url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 5000,
        .disable_auto_redirect = true, .buffer_size = 2048,
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    if (http == NULL)
    {
        return DESK_COMPANION_STATUS_NO_MEMORY;
    }
    esp_http_client_set_header(http, "Device-Id", s_device_id);
    esp_http_client_set_header(http, "Client-Id", s_client_id);
    char *response = calloc(1, 2048);
    desk_companion_status_t status = DESK_COMPANION_STATUS_IO;
    uint32_t started = desk_ota_now_ms();
    if (response != NULL && esp_http_client_open(http, 0) == ESP_OK)
    {
        esp_http_client_fetch_headers(http);
        int code = esp_http_client_get_status_code(http);
        if (code == 204)
        {
            status = DESK_COMPANION_STATUS_NOT_FOUND;
        }
        else if (code == 200)
        {
            int bytes = 0;
            while (bytes < 2047 && !esp_http_client_is_complete_data_received(http) &&
                   can_continue(context) && desk_ota_now_ms() - started < 15000)
            {
                int count = esp_http_client_read(http, response + bytes, 2047 - bytes);
                if (count <= 0)
                {
                    break;
                }
                bytes += count;
            }
            if (bytes > 0 && bytes < 2047 && can_continue(context) && desk_ota_now_ms() - started < 15000 &&
                esp_http_client_is_complete_data_received(http))
            {
                cJSON *root = cJSON_Parse(response);
                bool valid = cJSON_IsObject(root) &&
                    ota_json_string(root, "version", manifest->version, sizeof(manifest->version)) &&
                    ota_json_string(root, "url", manifest->url, sizeof(manifest->url)) &&
                    ota_json_string(root, "sha256", manifest->sha256, sizeof(manifest->sha256)) &&
                    ota_json_string(root, "board", manifest->board, sizeof(manifest->board)) &&
                    ota_json_string(root, "chip", manifest->chip, sizeof(manifest->chip)) &&
                    ota_json_number(root, "size", &manifest->size) &&
                    ota_json_number(root, "assets_version", &manifest->assets_version) &&
                    ota_json_number(root, "schema", &manifest->schema);
                cJSON_Delete(root);
                status = valid ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_INVALID_ARGUMENT;
            }
        }
    }
    else if (response == NULL)
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
    }
    free(response);
    esp_http_client_close(http);
    esp_http_client_cleanup(http);
    return status;
}

desk_companion_status_t desk_ota_download(const desk_ota_manifest_t *manifest,
                                          desk_ota_progress_t progress,
                                          desk_ota_continue_t can_continue, void *context)
{
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!s_record_ready || !s_boot_healthy || manifest == NULL || can_continue == NULL || target == NULL ||
        manifest->size > target->size || desk_ota_boot_pending() || !can_continue(context))
    {
        return DESK_COMPANION_STATUS_INVALID_STATE;
    }
    s_record.phase = DESK_OTA_DOWNLOADING;
    snprintf(s_record.target, sizeof(s_record.target), "%s", manifest->version);
    snprintf(s_record.previous, sizeof(s_record.previous), "%s", desk_ota_current_version());
    s_record.reason[0] = '\0';
    s_record.presented = false;
    if (ota_record_save() != DESK_COMPANION_STATUS_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    esp_http_client_config_t config = {
        .url = manifest->url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 5000,
        .disable_auto_redirect = true, .buffer_size = 4096,
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    uint8_t *buffer = malloc(4096);
    esp_ota_handle_t handle = 0;
    bool writing = false, invalid_package = false;
    desk_companion_status_t status = DESK_COMPANION_STATUS_IO;
    const char *reason = "Download error";
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    uint32_t started = desk_ota_now_ms(), received = 0;
    unsigned previous_percent = 101;
    if (http == NULL || buffer == NULL)
    {
        status = DESK_COMPANION_STATUS_NO_MEMORY;
        reason = "Memory error";
        goto cleanup;
    }
    if (esp_http_client_open(http, 0) != ESP_OK || esp_http_client_fetch_headers(http) != manifest->size ||
        esp_http_client_get_status_code(http) != 200 || !can_continue(context))
    {
        goto cleanup;
    }
    if (esp_ota_begin(target, manifest->size, &handle) != ESP_OK)
    {
        reason = "Flash error";
        goto cleanup;
    }
    writing = true;
    if (mbedtls_sha256_starts(&hash, 0) != 0)
    {
        goto cleanup;
    }
    while (received < manifest->size)
    {
        if (!can_continue(context) || desk_ota_now_ms() - started >= CONFIG_DESK_COMPANION_OTA_DOWNLOAD_TIMEOUT_SECONDS * 1000U)
        {
            status = DESK_COMPANION_STATUS_TIMEOUT;
            reason = "Download interrupted";
            goto cleanup;
        }
        uint32_t remaining = manifest->size - received;
        int bytes = esp_http_client_read(http, (char *)buffer, remaining < 4096 ? (int)remaining : 4096);
        if (bytes <= 0)
        {
            goto cleanup;
        }
        if (mbedtls_sha256_update(&hash, buffer, bytes) != 0 || esp_ota_write(handle, buffer, bytes) != ESP_OK)
        {
            reason = "Flash error";
            goto cleanup;
        }
        received += (uint32_t)bytes;
        /* 持续写入也给 idle 任务执行机会，不依赖网络包间隙喂任务看门狗。 */
        vTaskDelay(1);
        unsigned percent = (unsigned)((uint64_t)received * 100 / manifest->size);
        if (percent != previous_percent)
        {
            previous_percent = percent;
            if (progress != NULL)
            {
                progress(DESK_OTA_PROGRESS_DOWNLOAD, percent, context);
            }
            if (percent % 10 == 0)
            {
                ESP_LOGI(TAG, "OTA_DOWNLOAD version=%s slot=%s progress=%u%% bytes=%lu", manifest->version,
                         target->label, percent, (unsigned long)received);
            }
        }
    }
    if (!esp_http_client_is_complete_data_received(http) || !can_continue(context))
    {
        goto cleanup;
    }
    if (progress != NULL)
    {
        progress(DESK_OTA_PROGRESS_VERIFY, 100, context);
    }
    uint8_t digest[32];
    char digest_text[65];
    if (mbedtls_sha256_finish(&hash, digest) != 0)
    {
        goto cleanup;
    }
    for (unsigned index = 0; index < 32; ++index)
    {
        snprintf(digest_text + index * 2, 3, "%02x", digest[index]);
    }
    if (strcmp(digest_text, manifest->sha256) != 0)
    {
        reason = "Checksum error";
        invalid_package = true;
        goto cleanup;
    }
    esp_err_t error = esp_ota_end(handle);
    writing = false; /* end 无论成功或失败都释放句柄，不能再次 abort。 */
    if (error != ESP_OK)
    {
        reason = "Image error";
        invalid_package = true;
        goto cleanup;
    }
    esp_app_desc_t description;
    if (esp_ota_get_partition_description(target, &description) != ESP_OK ||
        strcmp(description.project_name, esp_app_get_description()->project_name) != 0 ||
        strcmp(description.version, manifest->version) != 0)
    {
        reason = "Version error";
        invalid_package = true;
        goto cleanup;
    }
    if (!can_continue(context) || desk_ota_now_ms() - started >= CONFIG_DESK_COMPANION_OTA_DOWNLOAD_TIMEOUT_SECONDS * 1000U)
    {
        reason = "Download interrupted";
        goto cleanup;
    }
    s_record.phase = DESK_OTA_STAGED;
    if (ota_record_save() != DESK_COMPANION_STATUS_OK)
    {
        reason = "Boot selection error";
        goto cleanup;
    }
    esp_err_t selected = esp_ota_set_boot_partition(target);
    if (selected != ESP_OK && esp_ota_get_boot_partition() != target)
    {
        reason = "Boot selection error";
        goto cleanup;
    }
    s_record.phase = DESK_OTA_PENDING;
    /* STAGED 日志也足以恢复：选槽已成功时不能因末次日志失败重新擦写候选槽。 */
    ota_record_save();
    status = DESK_COMPANION_STATUS_OK;
    ESP_LOGI(TAG, "OTA_STAGED target=%s slot=%s sha256=%s elapsed=%lu ms", manifest->version,
             target->label, digest_text, (unsigned long)(desk_ota_now_ms() - started));
    if (progress != NULL)
    {
        progress(DESK_OTA_PROGRESS_REBOOT, 100, context);
    }
cleanup:
    if (writing)
    {
        esp_ota_abort(handle);
    }
    if (http != NULL)
    {
        esp_http_client_close(http);
        esp_http_client_cleanup(http);
    }
    free(buffer);
    mbedtls_sha256_free(&hash);
    if (status != DESK_COMPANION_STATUS_OK)
    {
        s_record.phase = DESK_OTA_FAILED;
        snprintf(s_record.reason, sizeof(s_record.reason), "%s", reason);
        if (invalid_package)
        {
            snprintf(s_record.blocked, sizeof(s_record.blocked), "%s", manifest->version);
        }
        ota_record_save();
        ESP_LOGW(TAG, "OTA_DOWNLOAD_FAILED target=%s bytes=%lu reason=%s blocked=%d", manifest->version,
                 (unsigned long)received, reason, invalid_package);
        ota_report_update("failed");
    }
    return status;
}

void desk_ota_reboot(void)
{
    esp_restart();
}

static desk_companion_status_t ota_identity_cache(void)
{
    if (s_device_id[0] != '\0' && s_client_id[0] != '\0')
    {
        return DESK_COMPANION_STATUS_OK;
    }
    /* 调用者为内部栈的启动任务：提前读取身份，PSRAM 查询任务不调用 Flash/NVS API。 */
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_BASE) != ESP_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    snprintf(s_device_id, sizeof(s_device_id), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    nvs_handle_t store;
    if (nvs_open("board", NVS_READONLY, &store) != ESP_OK)
    {
        return DESK_COMPANION_STATUS_IO;
    }
    size_t length = sizeof(s_client_id);
    esp_err_t error = nvs_get_str(store, "uuid", s_client_id, &length);
    nvs_close(store);
    if (error != ESP_OK || s_client_id[0] == '\0')
    {
        return DESK_COMPANION_STATUS_IO;
    }
    return DESK_COMPANION_STATUS_OK;
}

bool desk_ota_check_task_create(void (*entry)(void *), void *argument, void **handle)
{
    if (entry == NULL || handle == NULL)
    {
        return false;
    }
    *handle = NULL;
    if (ota_identity_cache() != DESK_COMPANION_STATUS_OK)
    {
        return false;
    }
    TaskHandle_t task = NULL;
    BaseType_t created = xTaskCreateWithCaps(entry, "ota_check", 7168, argument, 3, &task,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    *handle = created == pdPASS ? task : NULL;
    return created == pdPASS;
}

void desk_ota_check_task_delete(void *handle)
{
    if (handle != NULL)
    {
        vTaskDeleteWithCaps((TaskHandle_t)handle);
    }
}
