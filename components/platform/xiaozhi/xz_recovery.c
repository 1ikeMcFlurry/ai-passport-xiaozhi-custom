#include "xz_recovery.h"
#include "xz_recovery_expected.h"
#include "ota_request.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include <stdlib.h>
#include <string.h>

enum { SECTOR = 4096 };
static const char *TAG = "recovery_sync";

bool xz_recovery_needed(void) {
    if (!XZ_RECOVERY_SIZE || !ota_recovery_slot() || !ota_journal_idle()) return false;
    // Preserve the universal Passport-Play-Installer when running as a community play.
    if (ota_passport_installer_present()) return false;
    uint8_t digest[32];
    // The appended digest identifies the image; the full hash catches damage.
    if (!ota_recovery_digest(digest) || memcmp(digest, xz_recovery_tail, sizeof digest)) return true;
    return !ota_recovery_capable();
}

static int remaining_ms(int64_t deadline, int limit) {
    int64_t ms = (deadline - esp_timer_get_time()) / 1000;
    return ms <= 0 ? 0 : ms > limit ? limit : (int)ms;
}

static xz_check_result_t read_exact(esp_http_client_handle_t c, uint8_t *dst, unsigned n,
                                    const atomic_bool *cancel, int64_t deadline, bool background) {
    unsigned got = 0;
    int64_t stall = esp_timer_get_time() + 20000000;
    while (got < n) {
        if (atomic_load(cancel)) return XZ_CHECK_CANCEL;
        int timeout = remaining_ms(deadline, background ? 150 : 1000);
        if (!timeout || esp_timer_get_time() > stall) return XZ_CHECK_CONNECT;
        esp_http_client_set_timeout_ms(c, timeout);
        int r = esp_http_client_read(c, (char *)dst + got, n - got);
        if (r == -ESP_ERR_HTTP_EAGAIN) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        if (r <= 0) return XZ_CHECK_CONNECT;
        got += (unsigned)r;
        stall = esp_timer_get_time() + 20000000;
    }
    return XZ_CHECK_OK;
}

static bool write_checked(const esp_partition_t *rec, uint32_t at, const uint8_t *data, unsigned n) {
    uint8_t back[256];
    if (esp_partition_write(rec, at, data, n) != ESP_OK) return false;
    for (unsigned off = 0; off < n; off += sizeof back) {
        unsigned k = n - off < sizeof back ? n - off : sizeof back;
        if (esp_partition_read(rec, at + off, back, k) != ESP_OK || memcmp(back, data + off, k)) return false;
    }
    return true;
}

xz_check_result_t xz_recovery_install(const atomic_bool *cancel, bool background,
                                      xz_recovery_progress_fn progress, void *user) {
    const esp_partition_t *rec = ota_recovery_slot();
    if (!XZ_RECOVERY_SIZE || !rec || XZ_RECOVERY_SIZE > rec->size || !ota_journal_idle())
        return XZ_CHECK_IMAGE;
    uint8_t *head = malloc(SECTOR), *chunk = malloc(SECTOR);
    if (!head || !chunk) {
        free(head);
        free(chunk);
        return XZ_CHECK_CONNECT;
    }
    int64_t start = esp_timer_get_time(), deadline = start + 240000000;
    xz_check_result_t result = XZ_CHECK_DNS;
    bool touched = false;
    unsigned done = 0;
    char address[16];
    esp_http_client_handle_t c = NULL;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    if (!xz_update_address(address, cancel, start + 4000000)) goto out;
    result = XZ_CHECK_CONNECT;
    // Same pinning as the version probe: dial the resolved address, verify
    // the certificate for the official hostname and send it as Host.
    esp_http_client_config_t cfg = {.host=address, .path=XZ_RECOVERY_PATH, .port=443,
        .transport_type=HTTP_TRANSPORT_OVER_SSL, .addr_type=HTTP_ADDR_TYPE_INET,
        .common_name=OTA_HOST, .crt_bundle_attach=esp_crt_bundle_attach, .disable_auto_redirect=true,
        .is_async=background, .timeout_ms=background ? 150 : 4000, .buffer_size=2048};
    c = esp_http_client_init(&cfg);
    if (!c || esp_http_client_set_header(c, "Host", OTA_HOST) != ESP_OK) goto out;
    esp_err_t opened;
    do {
        if (atomic_load(cancel) || !remaining_ms(deadline, 1)) goto out;
        opened = esp_http_client_open(c, 0);
        if (background && opened == ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(20));
    } while (background && opened == ESP_ERR_HTTP_EAGAIN);
    if (opened != ESP_OK) goto out;
    int64_t length;
    do {
        if (atomic_load(cancel) || !remaining_ms(deadline, 1)) goto out;
        esp_http_client_set_timeout_ms(c, remaining_ms(deadline, background ? 150 : 4000));
        length = esp_http_client_fetch_headers(c);
    } while (background && length == -ESP_ERR_HTTP_EAGAIN);
    if (esp_http_client_get_status_code(c) != 200 || length != XZ_RECOVERY_SIZE) {
        result = XZ_CHECK_HTTP;
        goto out;
    }
    if (mbedtls_sha256_starts(&sha, 0) != 0) goto out;
    unsigned last = 101;
    for (uint32_t at = 0; at < XZ_RECOVERY_SIZE; at += SECTOR) {
        unsigned n = XZ_RECOVERY_SIZE - at < SECTOR ? XZ_RECOVERY_SIZE - at : SECTOR;
        uint8_t *dst = at ? chunk : head;
        result = read_exact(c, dst, n, cancel, deadline, background);
        if (result != XZ_CHECK_OK) goto out;
        result = XZ_CHECK_IMAGE;
        if (mbedtls_sha256_update(&sha, dst, n) != 0) goto out;
        // Invalidate the old installer before replacing any of its sectors.
        // Its header is restored only after the whole new image is verified.
        if (esp_partition_erase_range(rec, at, SECTOR) != ESP_OK) goto out;
        touched = true;
        if (at && !write_checked(rec, at, chunk, n)) goto out;
        done = at + n;
        unsigned percent = done * 100u / XZ_RECOVERY_SIZE;
        if (progress && percent / 5 != last / 5) progress(percent, user);
        last = percent;
    }
    uint8_t digest[32];
    if (mbedtls_sha256_finish(&sha, digest) != 0 || memcmp(digest, xz_recovery_sha, sizeof digest)) goto out;
    if (!write_checked(rec, 0, head, XZ_RECOVERY_SIZE < SECTOR ? XZ_RECOVERY_SIZE : SECTOR)) goto out;
    result = ota_recovery_digest(digest) && !memcmp(digest, xz_recovery_tail, sizeof digest) &&
             ota_recovery_capable() ? XZ_CHECK_OK : XZ_CHECK_IMAGE;
out:
    if (atomic_load(cancel) && result != XZ_CHECK_OK) result = XZ_CHECK_CANCEL;
    if (touched && result != XZ_CHECK_OK) esp_partition_erase_range(rec, 0, SECTOR);
    if (c) esp_http_client_cleanup(c);
    mbedtls_sha256_free(&sha);
    free(head);
    free(chunk);
    ESP_LOGI(TAG, "result=%u bytes=%u ms=%u background=%d", (unsigned)result, done,
             (unsigned)((esp_timer_get_time() - start) / 1000), background);
    return result;
}
