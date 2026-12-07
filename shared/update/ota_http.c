#include "ota_http.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

esp_http_client_handle_t ota_http_open_sized(const char *url, int64_t *length, int buffer_size) {
    esp_http_client_config_t conf = {.url=url, .crt_bundle_attach=esp_crt_bundle_attach,
        .disable_auto_redirect=true, .timeout_ms=8000, .buffer_size=buffer_size};
    esp_http_client_handle_t c = esp_http_client_init(&conf);
    if (!c) return NULL;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        *length = esp_http_client_fetch_headers(c);
        if (*length >= 0 && esp_http_client_get_status_code(c) == 200) return c;
    }
    esp_http_client_cleanup(c);
    return NULL;
}

esp_http_client_handle_t ota_http_open(const char *url, int64_t *length) {
    return ota_http_open_sized(url, length, 2048);
}

bool ota_http_exact(esp_http_client_handle_t c, void *data, size_t size, const atomic_bool *cancel) {
    size_t at = 0;
    int64_t deadline = esp_timer_get_time() + 15000000;
    while (at < size && (!cancel || !atomic_load(cancel)) && esp_timer_get_time() < deadline) {
        int n = esp_http_client_read(c, (char *)data + at, size - at);
        if (n > 0) { at += n; continue; }
        if (n != -ESP_ERR_HTTP_EAGAIN) return false;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return at == size;
}
