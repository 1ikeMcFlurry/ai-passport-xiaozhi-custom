#pragma once
#include "ota_format.h"
#include <stdatomic.h>
#include "esp_err.h"

typedef struct {
    uint32_t magic;
    char current[OTA_VERSION_BYTES], target[OTA_VERSION_BYTES];
    uint32_t crc;
} ota_request_t;

#include "esp_partition.h"

bool ota_resident_present(void);
bool ota_passport_installer_present(void);
// The resident slot when the card uses the self-update layout, tagged or not.
const esp_partition_t *ota_recovery_slot(void);
// The tagged resident's appended SHA-256, read without hashing the image.
bool ota_recovery_digest(uint8_t digest[32]);
bool ota_boot_hook_present(void);
bool ota_journal_idle(void);
bool ota_recovery_capable(void);
esp_err_t ota_arm(const char *current, const char *target, const atomic_bool *cancel);
bool ota_pending(ota_request_t *request);
esp_err_t ota_dirty(bool *dirty);
esp_err_t ota_start_writing(void);
esp_err_t ota_finish(void);
