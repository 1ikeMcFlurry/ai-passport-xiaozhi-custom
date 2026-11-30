#pragma once
#include "ota_format.h"
#include "esp_http_client.h"
#include <stdatomic.h>

esp_http_client_handle_t ota_http_open(const char *url, int64_t *length);
bool ota_http_exact(esp_http_client_handle_t client, void *data, size_t size,
                    const atomic_bool *cancel);
