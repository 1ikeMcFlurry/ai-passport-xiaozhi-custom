#include "xz_update_probe.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/x509.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    char filename_version[OTA_VERSION_BYTES];
    bool range_ok;
    int http, tls;
    unsigned bytes;
} response_t;

// Only a short-lived result that we read from the actual binary can be reused.
// A freshly published filename is checked on the first request that sees it.
static char cached_version[OTA_VERSION_BYTES];
static int64_t cached_until, cached_length;

static esp_err_t header(esp_http_client_event_t *e) {
    if (e->event_id != HTTP_EVENT_ON_HEADER || !e->header_key || !e->header_value) return ESP_OK;
    response_t *r = e->user_data;
    const char *v = e->header_value;
    if (!strcasecmp(e->header_key, "Content-Range")) {
        const char prefix[] = "bytes 65536-65647/";
        char *end;
        if (!strncmp(v,prefix,sizeof prefix-1)) {
            const char *n = v+sizeof prefix-1;
            unsigned long total = strtoul(n,&end,10);
            r->range_ok = *n >= '1' && *n <= '9' && !*end &&
                          total >= OTA_APP_OFFSET+OTA_HEADER_BYTES && total <= OTA_MAX_BYTES;
        }
    } else if (!strcasecmp(e->header_key, "Content-Disposition")) {
        const char prefix[] = "attachment; filename=\"AI-PASSPORT-Xiaozhi-";
        const char suffix[] = "-miniapp.bin\"";
        size_t n = strlen(v);
        if (n > sizeof prefix+sizeof suffix-2 && !strncmp(v,prefix,sizeof prefix-1) &&
            !strcmp(v+n-(sizeof suffix-1),suffix)) {
            size_t size = n-(sizeof prefix+sizeof suffix-2);
            if (size < sizeof r->filename_version) {
                memcpy(r->filename_version,v+sizeof prefix-1,size);
                r->filename_version[size] = 0;
            }
        }
    }
    return ESP_OK;
}

static int remaining_ms(int64_t deadline, int limit) {
    int64_t ms = (deadline-esp_timer_get_time())/1000;
    return ms <= 0 ? 0 : ms > limit ? limit : (int)ms;
}

static xz_check_result_t read_version(esp_http_client_handle_t c, response_t *r, char *version,
                                       const atomic_bool *cancel, int64_t deadline, bool background) {
    uint8_t skip[2048], h[OTA_HEADER_BYTES];
    unsigned offset = r->http == 206 ? 0 : OTA_APP_OFFSET;
    while (r->bytes < offset+sizeof h) {
        if (atomic_load(cancel)) return XZ_CHECK_CANCEL;
        int timeout = remaining_ms(deadline, background ? 150 : 700);
        if (!timeout) return XZ_CHECK_CONNECT;
        esp_http_client_set_timeout_ms(c,timeout);
        bool skipping = r->bytes < offset;
        unsigned left = offset-r->bytes;
        unsigned count = skipping ? (left < sizeof skip ? left : sizeof skip) : offset+sizeof h-r->bytes;
        char *dst = (char *)(skipping ? skip : h+(r->bytes-offset));
        int n = esp_http_client_read(c,dst,count);
        if (n == -ESP_ERR_HTTP_EAGAIN) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
        if (n <= 0) return XZ_CHECK_CONNECT;
        r->bytes += (unsigned)n;
    }
    return ota_header_version(h,version) ? XZ_CHECK_OK : XZ_CHECK_IMAGE;
}

static xz_check_result_t probe_once(const char *ip, char *version, const atomic_bool *cancel,
                                     int64_t deadline, response_t *r, bool background) {
    int timeout = remaining_ms(deadline, background ? 150 : 2700);
    if (!timeout || atomic_load(cancel)) return atomic_load(cancel) ? XZ_CHECK_CANCEL : XZ_CHECK_CONNECT;
    // Dial the lwIP result directly. TLS SNI, certificate validation and the
    // HTTP Host header must all refer to the official community hostname.
    esp_http_client_config_t cfg = {.host=ip, .path=OTA_DOWNLOAD_PATH, .port=443,
        .transport_type=HTTP_TRANSPORT_OVER_SSL, .addr_type=HTTP_ADDR_TYPE_INET,
        .common_name=OTA_HOST, .crt_bundle_attach=esp_crt_bundle_attach, .disable_auto_redirect=true,
        .is_async=background, .timeout_ms=timeout, .buffer_size=2048, .event_handler=header, .user_data=r};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return XZ_CHECK_CONNECT;
    xz_check_result_t result = XZ_CHECK_CONNECT;
    if (esp_http_client_set_header(c,"Host",OTA_HOST) != ESP_OK ||
        esp_http_client_set_header(c,"Range","bytes=65536-65647") != ESP_OK) goto done;
    esp_err_t opened;
    do {
        if (atomic_load(cancel) || !remaining_ms(deadline, 1)) goto done;
        opened = esp_http_client_open(c, 0);
        if (background && opened == ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(20));
    } while (background && opened == ESP_ERR_HTTP_EAGAIN);
    if (opened != ESP_OK) {
        int flags=0;
        (void)esp_http_client_get_and_clear_last_tls_error(c,&r->tls,&flags);
        if (flags || r->tls == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) result = XZ_CHECK_CERT;
        goto done;
    }
    int64_t length;
    do {
        timeout = remaining_ms(deadline, background ? 150 : 1800);
        if (!timeout || atomic_load(cancel)) goto done;
        esp_http_client_set_timeout_ms(c,timeout);
        length = esp_http_client_fetch_headers(c);
    } while (background && length == -ESP_ERR_HTTP_EAGAIN);
    r->http = esp_http_client_get_status_code(c);
    if (length < 0) goto done;
    if (r->http != 200 && r->http != 206) {
        result = (r->http == 408 || r->http == 502 || r->http == 503 || r->http == 504)
                 ? XZ_CHECK_CONNECT : XZ_CHECK_HTTP;
        goto done;
    }
    if (r->http == 206 ? (!r->range_ok || (length && length != OTA_HEADER_BYTES)) :
        (length && (length < OTA_APP_OFFSET+OTA_HEADER_BYTES || length > OTA_MAX_BYTES))) {
        result = XZ_CHECK_IMAGE;
        goto done;
    }
    if (r->http == 200 && length > 0 && length == cached_length && esp_timer_get_time() < cached_until &&
        r->filename_version[0] && !strcmp(r->filename_version,cached_version)) {
        strcpy(version,cached_version);
        result = XZ_CHECK_OK;
        goto done;
    }
    result = read_version(c,r,version,cancel,deadline,background);
    if (result == XZ_CHECK_OK && r->http == 200 && !strcmp(version,r->filename_version)) {
        strcpy(cached_version,version);
        cached_length = length;
        cached_until = esp_timer_get_time()+30000000;
    }
done:
    esp_http_client_cleanup(c);
    return atomic_load(cancel) ? XZ_CHECK_CANCEL : result;
}

xz_check_result_t xz_update_probe(char version[OTA_VERSION_BYTES], const atomic_bool *cancel,
                                  bool background) {
    int64_t start = esp_timer_get_time(), deadline = start+5500000;
    xz_check_result_t result = XZ_CHECK_DNS;
    unsigned attempts = background ? 1 : 2;
    for (unsigned attempt=1; attempt<=attempts && remaining_ms(deadline,1000)>150; ++attempt) {
        if (atomic_load(cancel)) return XZ_CHECK_CANCEL;
        response_t r = {0};
        char address[16];
        int64_t dns_deadline = esp_timer_get_time()+1000LL*remaining_ms(deadline,1800);
        result = xz_update_address(address,cancel,dns_deadline)
                 ? probe_once(address,version,cancel,deadline,&r,background) : XZ_CHECK_DNS;
        ESP_LOGI("ota_check","result=%u ms=%u attempt=%u bytes=%u http=%d tls=%d",
                 (unsigned)result,(unsigned)((esp_timer_get_time()-start)/1000),attempt,r.bytes,r.http,r.tls);
        if (atomic_load(cancel)) return XZ_CHECK_CANCEL;
        if (result != XZ_CHECK_CONNECT && result != XZ_CHECK_DNS) break;
        if (attempt < attempts) vTaskDelay(pdMS_TO_TICKS(100));
    }
    return result;
}
