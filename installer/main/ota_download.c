#include "self_update.h"
#include "ota_http.h"
#include "esp_flash.h"
#include "esp_image_format.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "ui_min.h"
#include <stdlib.h>
#include <string.h>

bool ota_read_offer(ota_offer_t *offer) {
    enum { LIMIT = 96 * 1024 };
    int64_t length;
    esp_http_client_handle_t c = ota_http_open(OTA_SITE OTA_PROJECT_PATH, &length);
    if (!c) return false;
    size_t used = 0, cap = length > 0 && length <= LIMIT ? (size_t)length : 2048;
    char *body = length <= LIMIT ? malloc(cap + 1) : NULL;
    bool complete = false;
    int64_t deadline = esp_timer_get_time() + 30000000;
    while (body && esp_timer_get_time() < deadline) {
        if (used == cap) {
            if (length > 0) {
                complete = esp_http_client_is_complete_data_received(c);
                break;
            }
            if (cap == LIMIT) {
                char extra;
                int n = esp_http_client_read(c, &extra, 1);
                if (n == -ESP_ERR_HTTP_EAGAIN) continue;
                complete = n == 0 && esp_http_client_is_complete_data_received(c);
                break;
            }
            cap = cap > LIMIT / 2 ? LIMIT : cap * 2;
            char *larger = realloc(body, cap + 1);
            if (!larger) break;
            body = larger;
        }
        // fetch_headers may already have received the complete response into
        // the client's buffer. Always drain it before checking completeness.
        int n = esp_http_client_read(c, body + used, cap - used);
        if (n == -ESP_ERR_HTTP_EAGAIN) continue;
        if (n <= 0) { complete = esp_http_client_is_complete_data_received(c); break; }
        used += (size_t)n;
    }
    esp_http_client_cleanup(c);
    if (body) body[used] = 0;
    bool ok = complete && used && (length == 0 || used == (size_t)length) &&
              !memchr(body, 0, used) && ota_manifest(body, offer);
    free(body);
    return ok;
}

// The published image contains erased padding for settings. Only firmware-owned
// regions participate in an in-place update. Never write the live table.
enum { BLOCK = 0x10000, SECTOR = 0x1000 };
typedef struct {
    const esp_partition_t *parts[4];
    uint32_t end, block_size;
    uint8_t table[OTA_TABLE_BYTES];
    uint8_t sector[SECTOR];
    uint8_t *block;
    bool writing;
} flash_plan_t;

// Check the embedded ESP application before erasing the old one, even when
// the published SHA matches a malformed merged file. ESP segment lengths are
// aligned 32-bit words and our stream chunks start on sector boundaries.
typedef struct {
    mbedtls_sha256_context sha;
    uint32_t length_at, data_end, digest_at;
    unsigned remaining;
    uint8_t checksum, digest[32];
    bool complete;
} app_check_t;

static bool check_app_chunk(app_check_t *c, const uint8_t *data, uint32_t at,
                            uint32_t n, uint32_t capacity) {
    if (c->complete) return true;
    if (at == 0) {
        c->remaining = data[1];
        c->length_at = 28; // ESP header, then first segment load address.
        c->checksum = 0xef;
        if (mbedtls_sha256_starts(&c->sha, 0) != 0) return false;
    }
    uint32_t end = at + n;
    for (uint32_t pos = at; pos < end;) {
        if (pos < c->data_end) {
            uint32_t stop = c->data_end < end ? c->data_end : end;
            while (pos < stop) c->checksum ^= data[pos++ - at];
        } else if (c->remaining && c->length_at < end) {
            uint32_t length;
            if (c->length_at < pos || end - c->length_at < 4) return false;
            memcpy(&length, data + (c->length_at - at), 4);
            pos = c->length_at + 4;
            if ((length & 3) || pos > capacity || length > capacity - pos) return false;
            c->data_end = pos + length;
            if (--c->remaining) c->length_at = c->data_end + 4;
            else {
                c->digest_at = (c->data_end + 16) & ~15u;
                if (c->digest_at > capacity - sizeof c->digest) return false;
            }
        } else break;
    }
    uint32_t digest_at = c->digest_at;
    if (!digest_at || end < digest_at) return mbedtls_sha256_update(&c->sha, data, n) == 0;
    if (at < digest_at) {
        unsigned hashed = digest_at - at;
        if (data[hashed - 1] != c->checksum ||
            mbedtls_sha256_update(&c->sha, data, hashed) != 0 ||
            mbedtls_sha256_finish(&c->sha, c->digest) != 0) return false;
    }
    uint32_t first = at > digest_at ? at : digest_at;
    uint32_t last = end < digest_at + sizeof c->digest ? end : digest_at + sizeof c->digest;
    if (memcmp(data + (first - at), c->digest + (first - digest_at), last - first)) return false;
    c->complete = last == digest_at + sizeof c->digest;
    return true;
}

static const esp_partition_t *part_at(const flash_plan_t *p, uint32_t at) {
    for (unsigned i = 0; i < 4; ++i)
        if (at >= p->parts[i]->address && at - p->parts[i]->address < p->parts[i]->size) return p->parts[i];
    return NULL;
}

static bool load_plan(flash_plan_t *p, size_t size) {
    static const struct { esp_partition_type_t type; int subtype; const char *name; } ranges[] = {
        {ESP_PARTITION_TYPE_APP, 0, "factory"}, {ESP_PARTITION_TYPE_DATA, 0x40, "petart"},
        {ESP_PARTITION_TYPE_DATA, 0x41, "companion"}, {ESP_PARTITION_TYPE_DATA, 0x82, "imgava"}
    };
    uint32_t end = OTA_APP_OFFSET;
    for (unsigned i = 0; i < 4; ++i) {
        const esp_partition_t *part = esp_partition_find_first(ranges[i].type, ranges[i].subtype, ranges[i].name);
        if (!part || part->address < end || part->address >= OTA_JOURNAL || (part->address | part->size) % SECTOR ||
            !part->size || part->size > OTA_JOURNAL - part->address) return false;
        p->parts[i] = part;
        end = part->address + part->size;
    }
    p->end = end;
    return p->parts[0]->address == OTA_APP_OFFSET && size >= p->parts[3]->address + 16 &&
           size <= end && esp_flash_read(NULL, p->table, OTA_TABLE_OFFSET, sizeof p->table) == ESP_OK;
}

// Compare each 4 KiB sector of a downloaded block with the card. Unchanged
// sectors are left alone, so a retry or a small release rewrites only what
// differs. Contiguous changed sectors are erased together, which lets the
// flash driver use 64 KiB block erases for fully replaced regions.
static bool apply_block(flash_plan_t *p, uint32_t at, uint32_t len) {
    uint16_t changed = 0;
    for (uint32_t off = 0, i = 0; off < len; off += SECTOR, ++i) {
        const esp_partition_t *part = part_at(p, at + off);
        if (!part) continue; // a gap between payload partitions is never written
        if (esp_partition_read(part, at + off - part->address, p->sector, SECTOR) != ESP_OK) return false;
        if (memcmp(p->sector, p->block + off, SECTOR)) changed |= (uint16_t)(1u << i);
    }
    if (!changed) return true;
    // The first real change marks the journal dirty. From then on only a
    // complete verified image may clear it, even across power loss.
    if (!p->writing) {
        if (ota_start_writing() != ESP_OK) return false;
        p->writing = true;
    }
    for (uint32_t i = 0; i * SECTOR < len;) {
        if (!(changed & (1u << i))) { ++i; continue; }
        const esp_partition_t *part = part_at(p, at + i * SECTOR);
        uint32_t first = i;
        while ((i + 1) * SECTOR < len && (changed & (1u << (i + 1))) && part_at(p, at + (i + 1) * SECTOR) == part) ++i;
        ++i;
        if (esp_partition_erase_range(part, at + first * SECTOR - part->address, (i - first) * SECTOR) != ESP_OK)
            return false;
        for (uint32_t s = first; s < i; ++s) {
            const uint8_t *data = p->block + s * SECTOR;
            uint32_t offset = at + s * SECTOR - part->address;
            bool blank = true;
            for (unsigned b = 0; b < SECTOR && blank; ++b) blank = data[b] == 0xff;
            if (!blank && esp_partition_write(part, offset, data, SECTOR) != ESP_OK) return false;
            if (esp_partition_read(part, offset, p->sector, SECTOR) != ESP_OK || memcmp(p->sector, data, SECTOR))
                return false;
        }
    }
    return true;
}

static bool transfer(flash_plan_t *p, const ota_request_t *r, const ota_offer_t *offer) {
    int64_t length;
    esp_http_client_handle_t c = ota_http_open_sized(OTA_SITE OTA_DOWNLOAD_PATH, &length, 16384);
    if (!c) return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    app_check_t app = {0};
    mbedtls_sha256_init(&app.sha);
    bool ok = (length == offer->size || length == 0) && mbedtls_sha256_starts(&sha, 0) == 0;
    // Bootloader and table area: hashed and checked, never written.
    for (uint32_t at = 0; ok && at < OTA_APP_OFFSET; at += SECTOR) {
        ok = ota_http_exact(c, p->sector, SECTOR, NULL) && mbedtls_sha256_update(&sha, p->sector, SECTOR) == 0;
        if (ok && at == OTA_TABLE_OFFSET) ok = !memcmp(p->sector, p->table, sizeof p->table);
    }
    const uint32_t capacity = p->parts[0]->size, total = p->end - OTA_APP_OFFSET;
    unsigned last = 101;
    for (uint32_t at = OTA_APP_OFFSET; ok && at < p->end; at += p->block_size) {
        uint32_t len = p->end - at < p->block_size ? p->end - at : p->block_size;
        uint32_t have = at >= offer->size ? 0 : offer->size - at < len ? offer->size - at : len;
        if (have) ok = ota_http_exact(c, p->block, have, NULL) && mbedtls_sha256_update(&sha, p->block, have) == 0;
        // Space after the published image must end up erased.
        memset(p->block + have, 0xff, len - have);
        if (ok && at == OTA_APP_OFFSET) {
            char version[OTA_VERSION_BYTES];
            int order;
            ok = ota_header_version(p->block, version) && ota_version_compare(version, r->target, &order) &&
                 order >= 0 && ota_version_compare(version, r->current, &order) && order > 0;
        }
        // Validate the ESP application structure before this block reaches flash.
        uint32_t rel = at - OTA_APP_OFFSET;
        if (ok && rel < capacity)
            ok = check_app_chunk(&app, p->block, rel, capacity - rel < have ? capacity - rel : have, capacity);
        if (ok) ok = apply_block(p, at, len);
        unsigned percent = (at + len - OTA_APP_OFFSET) * 100u / total;
        if (ok && percent != last) {
            ui_min_show("OTA WRITE", percent);
            last = percent;
        }
    }
    uint8_t digest[32];
    if (ok && length == 0) {
        // The catalog supplies the exact file size for chunked responses.
        char extra;
        int64_t deadline = esp_timer_get_time() + 15000000;
        int n;
        do {
            n = esp_http_client_read(c, &extra, 1);
        } while (n == -ESP_ERR_HTTP_EAGAIN && esp_timer_get_time() < deadline);
        ok = n == 0 && esp_http_client_is_complete_data_received(c);
    }
    if (ok) ok = app.complete && mbedtls_sha256_finish(&sha, digest) == 0 &&
                 !memcmp(digest, offer->sha256, sizeof digest);
    esp_http_client_cleanup(c);
    mbedtls_sha256_free(&app.sha);
    mbedtls_sha256_free(&sha);
    return ok;
}

bool ota_apply(const ota_request_t *request, const ota_offer_t *offer) {
    flash_plan_t *plan = calloc(1, sizeof *plan);
    if (!plan) return false;
    // One 64 KiB block keeps erases efficient; fall back to sectors if the
    // heap is fragmented. Either size gives the same result.
    plan->block_size = BLOCK;
    plan->block = malloc(BLOCK);
    if (!plan->block) {
        plan->block_size = SECTOR;
        plan->block = malloc(SECTOR);
    }
    bool ok = plan->block && load_plan(plan, offer->size) && transfer(plan, request, offer);
    if (ok) {
        const esp_partition_pos_t pos = {.offset=plan->parts[0]->address, .size=plan->parts[0]->size};
        esp_image_metadata_t metadata;
        ok = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &metadata) == ESP_OK;
    }
    free(plan->block);
    free(plan);
    return ok;
}
