#include "project_mqtt5.h"
#include "project_json.h"
#include "project_config.h"
#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_crt_bundle.h"
#include "mqtt_client.h"

#if !CONFIG_MQTT_PROTOCOL_5
#error "Enable CONFIG_MQTT_PROTOCOL_5 for this component"
#endif

static const char *TAG = "mqtt5";
static esp_mqtt_client_handle_t s_client;
static project_tool_callback_t s_callback;
static void *s_context;
static char s_command_topic[192];
static char s_state_topic[192];
static char s_availability_topic[192];
static char s_client_id[32];
static char s_message[1025];
static size_t s_received;
static size_t s_expected;
static char s_uri[192];
static char s_username[64];
static char s_password[128];

static void mqtt5_dispatch(void)
{
    cJSON *command = project_json_parse(s_message, s_received);
    cJSON *name = cJSON_GetObjectItemCaseSensitive(command, "name");
    cJSON *arguments = cJSON_GetObjectItemCaseSensitive(command, "arguments");
    cJSON *request_id = cJSON_GetObjectItemCaseSensitive(command, "id");
    if (!cJSON_IsObject(command) || !cJSON_IsString(name) ||
        (arguments != NULL && !cJSON_IsObject(arguments)))
    {
        ESP_LOGW(TAG, "Invalid command; expected name and arguments");
        cJSON_Delete(command);
        return;
    }
    char *args = arguments != NULL ? cJSON_PrintUnformatted(arguments) : NULL;
    char output[512] = {0};
    project_status_t status = arguments != NULL && args == NULL ? PROJECT_ERR_NO_MEM :
        s_callback(name->valuestring, args != NULL ? args : "{}", output, sizeof(output), s_context);
    output[sizeof(output) - 1] = '\0';
    cJSON *response = cJSON_CreateObject();
    if (response != NULL)
    {
        cJSON_AddBoolToObject(response, "ok", status == PROJECT_OK);
        cJSON_AddStringToObject(response, "result", output);
        if (cJSON_IsString(request_id) && strlen(request_id->valuestring) <= 64)
        {
            cJSON_AddStringToObject(response, "id", request_id->valuestring);
        }
        ESP_LOGI(TAG, "Tool %s completed, status=%d", name->valuestring, status);
        char *payload = cJSON_PrintUnformatted(response);
        if (payload != NULL)
        {
            /* 在 MQTT 事件任务内只入队，避免阻塞接收和 ACK。 */
            int id = esp_mqtt_client_enqueue(s_client, s_state_topic, payload, 0, 1, 0, true);
            if (id < 0)
            {
                ESP_LOGW(TAG, "Cannot enqueue command response");
            }
            cJSON_free(payload);
        }
        cJSON_Delete(response);
    }
    cJSON_free(args);
    cJSON_Delete(command);
}

static void mqtt5_event_handler(void *context, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)context;
    (void)base;
    esp_mqtt_event_handle_t event = data;
    if (id == MQTT_EVENT_CONNECTED)
    {
        ESP_LOGI(TAG, "MQTT 5.0 connected");
        const esp_mqtt5_subscribe_property_config_t properties = {
            .no_local_flag = true,
            .retain_as_published_flag = true,
            .retain_handle = 2,
        };
        esp_err_t err = esp_mqtt5_client_set_subscribe_property(s_client, &properties);
        if (err != ESP_OK || esp_mqtt_client_subscribe(s_client, s_command_topic, 1) < 0)
        {
            ESP_LOGW(TAG, "Command subscription failed");
        }
    }
    else if (id == MQTT_EVENT_SUBSCRIBED)
    {
        ESP_LOGI(TAG, "Command subscription acknowledged");
        esp_mqtt_client_enqueue(s_client, s_availability_topic, "online", 0, 1, 1, true);
    }
    else if (id == MQTT_EVENT_DISCONNECTED)
    {
        s_received = 0;
        s_expected = 0;
        ESP_LOGW(TAG, "Disconnected; SDK will reconnect automatically");
    }
    else if (id == MQTT_EVENT_ERROR)
    {
        ESP_LOGW(TAG, "MQTT connection/transport error");
    }
    else if (id == MQTT_EVENT_DATA)
    {
        if (event->current_data_offset == 0)
        {
            s_received = 0;
            s_expected = 0;
            if (event->retain || event->total_data_len <= 0 ||
                event->total_data_len > sizeof(s_message) - 1 ||
                event->topic_len != strlen(s_command_topic) || event->topic == NULL ||
                memcmp(event->topic, s_command_topic, event->topic_len) != 0)
            {
                return;
            }
            s_expected = event->total_data_len;
        }
        if (s_expected == 0 || event->current_data_offset < 0 || event->data_len < 0 ||
            (size_t)event->current_data_offset != s_received ||
            (size_t)event->data_len > s_expected - s_received ||
            (event->data_len > 0 && event->data == NULL))
        {
            s_expected = 0;
            return;
        }
        if (event->data_len > 0)
        {
            memcpy(s_message + s_received, event->data, event->data_len);
        }
        s_received += event->data_len;
        if (s_received == s_expected)
        {
            s_message[s_received] = '\0';
            mqtt5_dispatch();
            s_expected = 0;
        }
    }
}

project_status_t project_mqtt5_start(project_tool_callback_t callback, void *context)
{
    if (callback == NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    if (s_client != NULL)
    {
        return PROJECT_ERR_INVALID_STATE;
    }
    snprintf(s_uri, sizeof(s_uri), "%s", CONFIG_PROJECT_MQTT_URI);
    snprintf(s_username, sizeof(s_username), "%s", CONFIG_PROJECT_MQTT_USERNAME);
    snprintf(s_password, sizeof(s_password), "%s", CONFIG_PROJECT_MQTT_PASSWORD);
    char configured_uri[sizeof(s_uri)];
    if (project_config_get("mqtt_uri", configured_uri, sizeof(configured_uri)) == PROJECT_OK)
    {
        snprintf(s_uri, sizeof(s_uri), "%s", configured_uri);
        if (project_config_get("mqtt_username", s_username, sizeof(s_username)) != PROJECT_OK ||
            project_config_get("mqtt_password", s_password, sizeof(s_password)) != PROJECT_OK)
        {
            return PROJECT_ERR_INVALID_STATE;
        }
    }
    const char *uri = s_uri;
    if (uri[0] == '\0')
    {
        ESP_LOGI(TAG, "Broker not configured; MQTT disabled");
        return PROJECT_OK;
    }
    if ((strncmp(uri, "mqtt://", 7) != 0 && strncmp(uri, "mqtts://", 8) != 0) ||
        strlen(CONFIG_PROJECT_MQTT_TOPIC_PREFIX) > 150 ||
        CONFIG_PROJECT_MQTT_TOPIC_PREFIX[0] == '\0' ||
        strpbrk(CONFIG_PROJECT_MQTT_TOPIC_PREFIX, "+#") != NULL)
    {
        return PROJECT_ERR_INVALID_ARG;
    }
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK)
    {
        return PROJECT_ERR_IO;
    }
    snprintf(s_client_id, sizeof(s_client_id), "light_%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(s_command_topic, sizeof(s_command_topic), "%s/%s/set",
             CONFIG_PROJECT_MQTT_TOPIC_PREFIX, s_client_id);
    snprintf(s_state_topic, sizeof(s_state_topic), "%s/%s/state",
             CONFIG_PROJECT_MQTT_TOPIC_PREFIX, s_client_id);
    snprintf(s_availability_topic, sizeof(s_availability_topic), "%s/%s/availability",
             CONFIG_PROJECT_MQTT_TOPIC_PREFIX, s_client_id);
    const esp_mqtt_client_config_t config = {
        .broker.address.uri = uri,
        .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
        .credentials.client_id = s_client_id,
        .credentials.username = s_username[0] != '\0' ? s_username : NULL,
        .credentials.authentication.password = s_password[0] != '\0' ? s_password : NULL,
        .session.protocol_ver = MQTT_PROTOCOL_V_5,
        .session.keepalive = 60,
        .session.last_will = {
            .topic = s_availability_topic,
            .msg = "offline",
            .qos = 1,
            .retain = 1,
        },
        .network.reconnect_timeout_ms = 5000,
        .buffer.size = 512,
        .outbox.limit = 4096,
    };
    s_callback = callback;
    s_context = context;
    s_client = esp_mqtt_client_init(&config);
    if (s_client == NULL)
    {
        return PROJECT_ERR_NO_MEM;
    }
    esp_err_t err = esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID,
                                                 mqtt5_event_handler, NULL);
    if (err == ESP_OK)
    {
        err = esp_mqtt_client_start(s_client);
    }
    if (err != ESP_OK)
    {
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
        return PROJECT_ERR_IO;
    }
    ESP_LOGI(TAG, "Command topic: %s", s_command_topic);
    return PROJECT_OK;
}
