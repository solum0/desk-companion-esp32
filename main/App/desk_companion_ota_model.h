#ifndef DESK_COMPANION_OTA_MODEL_H
#define DESK_COMPANION_OTA_MODEL_H

#include "desk_companion_ota_port.h"

bool desk_ota_version_parse(const char *version, uint32_t numbers[3]);
int desk_ota_version_compare(const char *left, const char *right);
bool desk_ota_manifest_valid(const desk_ota_manifest_t *manifest, const char *current,
                              const char *board, const char *chip, uint32_t assets,
                              uint32_t capacity, const char *service_url);
uint32_t desk_ota_retry_delay_ms(unsigned failures);

#endif
