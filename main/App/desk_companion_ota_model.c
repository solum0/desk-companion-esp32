#include "desk_companion_ota_model.h"

#include <string.h>

bool desk_ota_version_parse(const char *version, uint32_t numbers[3])
{
    if (version == NULL || numbers == NULL || strlen(version) >= DESK_OTA_VERSION_SIZE)
    {
        return false;
    }
    const char *cursor = version;
    for (unsigned component = 0; component < 3; ++component)
    {
        const char *start = cursor;
        uint32_t value = 0;
        while (*cursor >= '0' && *cursor <= '9')
        {
            if (cursor - start >= 6)
            {
                return false;
            }
            value = value * 10 + (uint32_t)(*cursor++ - '0');
        }
        if (cursor == start || (cursor - start > 1 && *start == '0'))
        {
            return false;
        }
        numbers[component] = value;
        if (component < 2)
        {
            if (*cursor++ != '.')
            {
                return false;
            }
        }
        else if (*cursor != '\0')
        {
            return false;
        }
    }
    return true;
}

int desk_ota_version_compare(const char *left, const char *right)
{
    uint32_t a[3], b[3];
    if (!desk_ota_version_parse(left, a) || !desk_ota_version_parse(right, b))
    {
        return 0;
    }
    for (unsigned component = 0; component < 3; ++component)
    {
        if (a[component] != b[component])
        {
            return a[component] > b[component] ? 1 : -1;
        }
    }
    return 0;
}

bool desk_ota_manifest_valid(const desk_ota_manifest_t *manifest, const char *current,
                              const char *board, const char *chip, uint32_t assets,
                              uint32_t capacity, const char *service_url)
{
    if (manifest == NULL || current == NULL || board == NULL || chip == NULL || service_url == NULL)
    {
        return false;
    }
    if (memchr(manifest->version, 0, sizeof(manifest->version)) == NULL ||
        memchr(manifest->url, 0, sizeof(manifest->url)) == NULL ||
        memchr(manifest->sha256, 0, sizeof(manifest->sha256)) == NULL ||
        memchr(manifest->board, 0, sizeof(manifest->board)) == NULL ||
        memchr(manifest->chip, 0, sizeof(manifest->chip)) == NULL)
    {
        return false;
    }
    uint32_t numbers[3];
    if (!desk_ota_version_parse(current, numbers) || !desk_ota_version_parse(manifest->version, numbers) ||
        desk_ota_version_compare(manifest->version, current) <= 0 ||
        manifest->schema != 1 || strcmp(manifest->board, board) != 0 || strcmp(manifest->chip, chip) != 0 ||
        manifest->assets_version != assets || manifest->size < 288 || manifest->size > capacity ||
        strlen(manifest->sha256) != 64)
    {
        return false;
    }
    for (unsigned index = 0; index < 64; ++index)
    {
        char value = manifest->sha256[index];
        if (!((value >= '0' && value <= '9') || (value >= 'a' && value <= 'f')))
        {
            return false;
        }
    }
    if (strncmp(service_url, "https://", 8) != 0 || strpbrk(manifest->url, "\\#\r\n\t ") != NULL)
    {
        return false;
    }
    const char *path = strchr(service_url + 8, '/');
    size_t origin_size = path == NULL ? strlen(service_url) : (size_t)(path - service_url);
    return origin_size > 8 && strlen(manifest->url) > origin_size &&
           strncmp(manifest->url, service_url, origin_size) == 0 && manifest->url[origin_size] == '/';
}

uint32_t desk_ota_retry_delay_ms(unsigned failures)
{
    static const uint32_t minutes[] = {1, 5, 15, 60};
    unsigned index = failures == 0 ? 0 : failures - 1;
    if (index >= sizeof(minutes) / sizeof(minutes[0]))
    {
        index = sizeof(minutes) / sizeof(minutes[0]) - 1;
    }
    return minutes[index] * 60000;
}
