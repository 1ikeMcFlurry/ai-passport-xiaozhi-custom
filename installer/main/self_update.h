#pragma once
#include "ota_request.h"
typedef struct { uint32_t size; uint8_t sha256[32]; } ota_offer_t;
bool ota_manifest(const char *json, ota_offer_t *offer);
bool ota_read_offer(ota_offer_t *offer);
bool ota_apply(const ota_request_t *request, const ota_offer_t *offer);
void ota_display_mode(void);
