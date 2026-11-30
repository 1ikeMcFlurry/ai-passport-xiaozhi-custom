#pragma once
#include "ota_format.h"
#include <stdatomic.h>
#include "esp_err.h"

typedef struct {
    uint32_t magic;
    char current[OTA_VERSION_BYTES], target[OTA_VERSION_BYTES];
    uint32_t crc;
} ota_request_t;

bool ota_resident_present(void);
bool ota_recovery_capable(void);
esp_err_t ota_arm(const char *current, const char *target, const atomic_bool *cancel);
bool ota_pending(ota_request_t *request);
esp_err_t ota_dirty(bool *dirty);
esp_err_t ota_start_writing(void);
esp_err_t ota_finish(void);
