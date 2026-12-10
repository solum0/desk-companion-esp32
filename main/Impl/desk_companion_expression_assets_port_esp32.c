#include "desk_companion_expression_assets_port.h"
#include "esp_partition.h"
#include "esp_log.h"

static const char *TAG = "desk_expression_assets";
static esp_partition_mmap_handle_t s_map;
static bool s_mapped;
static const void *s_data;
static size_t s_size;
static size_t s_references;

desk_companion_status_t desk_expression_assets_open(const void **data, size_t *size)
{
    if (data == NULL || size == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    *data = NULL;
    *size = 0;
    if (!s_mapped)
    {
        const esp_partition_t *partition = esp_partition_find_first(
            ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "expression");
        if (partition == NULL)
        {
            return DESK_COMPANION_STATUS_NOT_FOUND;
        }
        esp_err_t error = esp_partition_mmap(partition, 0, partition->size,
                                             ESP_PARTITION_MMAP_DATA, &s_data, &s_map);
        if (error != ESP_OK)
        {
            ESP_LOGE(TAG, "Expression resource mapping failed: %s", esp_err_to_name(error));
            return DESK_COMPANION_STATUS_IO;
        }
        s_size = partition->size;
        s_mapped = true;
        ESP_LOGI(TAG, "Read-only expression partition mapped: %u bytes", (unsigned)s_size);
    }
    *data = s_data;
    *size = s_size;
    /* 页面与 OTA 自检共享只读映射，自检结束不能使页面的数据指针失效。 */
    ++s_references;
    return DESK_COMPANION_STATUS_OK;
}

void desk_expression_assets_close(void)
{
    if (s_references == 0)
    {
        return;
    }
    --s_references;
    if (s_mapped && s_references == 0)
    {
        esp_partition_munmap(s_map);
        s_mapped = false;
        s_data = NULL;
        s_size = 0;
    }
}
