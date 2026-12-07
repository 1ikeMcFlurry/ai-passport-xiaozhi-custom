#include "ota_request.h"
#include "esp_app_format.h"
#include "esp_flash.h"
#include "esp_app_desc.h"
#include "mbedtls/sha256.h"
#include "esp_partition.h"
#include "esp_rom_crc.h"
#include "mbedtls/md5.h"
#include <stdlib.h>
#include <string.h>

// The bootloader only checks the first word. The stock Recovery uses the
// sector and its table backup too, so never replace an active transaction.
enum { SECTOR = 4096, DIRTY_AT = OTA_JOURNAL + 8, REQUEST_AT = OTA_JOURNAL + 16,
       REQUEST_MAGIC = 0x31555a58 };
static uint32_t checksum(const ota_request_t *r) {
    return esp_rom_crc32_le(0, (const uint8_t *)r, offsetof(ota_request_t, crc));
}
static bool table_valid(const uint8_t *table) {
    for (unsigned p = 0; p + 32 <= OTA_TABLE_BYTES; p += 32) {
        if (table[p] == 0xeb && table[p + 1] == 0xeb) {
            uint8_t md[16];
            return mbedtls_md5(table, p, md) == 0 && !memcmp(md, table + p + 16, 16);
        }
        if (table[p] != 0xaa || table[p + 1] != 0x50) return false;
        uint32_t start, size;
        memcpy(&start, table + p + 4, 4);
        memcpy(&size, table + p + 8, 4);
        if (!size || start >= 0x800000 || size > 0x800000 - start ||
            (start < OTA_BACKUP + 4096 && start + size > OTA_JOURNAL)) return false;
    }
    return false;
}

const esp_partition_t *ota_recovery_slot(void) {
    const esp_partition_t *rec = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_TEST, "recovery");
    const esp_partition_t *net = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "netcfg");
    if (!net || net->address != 0x6bc000 || net->size != 0x4000 ||
        !rec || rec->address != 0x6c0000 || rec->size != 0x140000) return NULL;
    return rec;
}
static const esp_partition_t *tagged_resident(void) {
    const esp_partition_t *rec = ota_recovery_slot();
    if (!rec) return NULL;
    // Check the hash-appended ESP image without linking another bootloader
    // into the play. The bootloader also verifies the image before jumping.
    uint8_t buf[32 + sizeof(esp_app_desc_t) + sizeof "XIAOZHI-SELF-UPDATE/1"];
    static const char tag[] = "XIAOZHI-SELF-UPDATE/1";
    if (esp_partition_read(rec, 0, buf, sizeof buf) != ESP_OK ||
        buf[0] != 0xe9 || !buf[1] || buf[1] > 16 || buf[12] != 5 || buf[13] || buf[23] != 1 ||
        memcmp(buf + 32, "\x32\x54\xcd\xab", 4) ||
        memcmp(buf + 80, "AI-Passport-Recovery", sizeof "AI-Passport-Recovery") ||
        memcmp(buf + 32 + sizeof(esp_app_desc_t), tag, sizeof tag)) return NULL;
    return rec;
}
bool ota_resident_present(void) { return tagged_resident() != NULL; }
bool ota_passport_installer_present(void) {
    const esp_partition_t *rec = ota_recovery_slot();
    if (!rec) return false;
    uint8_t buf[32 + sizeof(esp_app_desc_t)];
    static const char name[] = "Passport-Play-Installer";
    return esp_partition_read(rec, 0, buf, sizeof buf) == ESP_OK &&
           buf[0] == 0xe9 && buf[1] && buf[1] <= 16 && buf[12] == 5 && !buf[13] &&
           !memcmp(buf + 32, "\x32\x54\xcd\xab", 4) &&
           !memcmp(buf + 80, name, sizeof name);
}
// Locate the SHA-256 appended after the ESP segments, checksum and padding.
static bool resident_digest(const esp_partition_t **out, size_t *end_out, uint8_t digest[32]) {
    const esp_partition_t *rec = tagged_resident();
    uint8_t count;
    if (!rec || esp_partition_read(rec, 1, &count, 1) != ESP_OK) return false;
    size_t end = 24;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t segment[2];
        if (end > rec->size - sizeof segment || esp_partition_read(rec, end, segment, sizeof segment) != ESP_OK)
            return false;
        end += sizeof segment;
        if (segment[1] > rec->size - end) return false;
        end += segment[1];
    }
    end = (end + 16u) & ~15u; // checksum and ESP padding precede the digest
    if (end > rec->size - 32 || esp_partition_read(rec, end, digest, 32) != ESP_OK) return false;
    *out = rec;
    *end_out = end;
    return true;
}
bool ota_recovery_digest(uint8_t digest[32]) {
    const esp_partition_t *rec;
    size_t end;
    return resident_digest(&rec, &end, digest);
}
bool ota_recovery_capable(void) {
    const esp_partition_t *rec;
    uint8_t buf[512], expected[32], actual[32];
    size_t end;
    if (!resident_digest(&rec, &end, expected)) return false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);
    bool ok = mbedtls_sha256_starts(&sha, 0) == 0;
    for (size_t at = 0; ok && at < end; at += sizeof buf) {
        size_t n = end - at < sizeof buf ? end - at : sizeof buf;
        ok = esp_partition_read(rec, at, buf, n) == ESP_OK && mbedtls_sha256_update(&sha, buf, n) == 0;
    }
    if (ok) ok = mbedtls_sha256_finish(&sha, actual) == 0 && !memcmp(expected, actual, 32);
    mbedtls_sha256_free(&sha);
    return ok;
}

// Both supported bootloaders contain this hook in their first 4 KiB.
// An unrelated USB bootloader cannot honor the install journal.
bool ota_boot_hook_present(void) {
    static const char hook[] = "Interrupted install: booting permanent recovery";
    uint8_t window[256 + sizeof hook];
    for (unsigned at = 0; at < 4096; at += 256) {
        if (esp_flash_read(NULL, window, at, sizeof window) != ESP_OK) return false;
        for (unsigned i = 0; i < 256; ++i)
            if (!memcmp(window+i, hook, sizeof hook - 1)) return true;
    }
    return false;
}
bool ota_journal_idle(void) {
    uint32_t marker;
    return esp_flash_read(NULL, &marker, OTA_JOURNAL, sizeof marker) == ESP_OK && marker == UINT32_MAX;
}

esp_err_t ota_arm(const char *current, const char *target, const atomic_bool *cancel) {
    int order;
    if (!ota_version_compare(target, current, &order) || order <= 0 || !ota_recovery_capable())
        return ESP_ERR_NOT_SUPPORTED;
    uint32_t marker;
    if (!ota_boot_hook_present()) return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err = esp_flash_read(NULL, &marker, OTA_JOURNAL, sizeof marker);
    if (err != ESP_OK || marker != UINT32_MAX) return ESP_ERR_INVALID_STATE;
    uint8_t *table = malloc(OTA_TABLE_BYTES);
    if (!table) return ESP_ERR_NO_MEM;
    err = esp_flash_read(NULL, table, OTA_TABLE_OFFSET, OTA_TABLE_BYTES);
    if (err == ESP_OK && !table_valid(table)) err = ESP_ERR_INVALID_CRC;
    if (err == ESP_OK) err = esp_flash_erase_region(NULL, OTA_BACKUP, SECTOR);
    if (err == ESP_OK) err = esp_flash_write(NULL, table, OTA_BACKUP, OTA_TABLE_BYTES);
    if (err == ESP_OK) err = esp_flash_read(NULL, table, OTA_BACKUP, OTA_TABLE_BYTES);
    if (err == ESP_OK && !table_valid(table)) err = ESP_ERR_INVALID_CRC;
    free(table);
    ota_request_t request = {.magic=REQUEST_MAGIC}, check;
    strcpy(request.current, current);
    strcpy(request.target, target);
    request.crc = checksum(&request);
    if (err == ESP_OK) err = esp_flash_erase_region(NULL, OTA_JOURNAL, SECTOR);
    if (err == ESP_OK) err = esp_flash_write(NULL, &request, REQUEST_AT, sizeof request);
    if (err == ESP_OK) err = esp_flash_read(NULL, &check, REQUEST_AT, sizeof check);
    if (err == ESP_OK && memcmp(&request, &check, sizeof check)) err = ESP_ERR_INVALID_CRC;
    if (cancel && atomic_load(cancel)) return ESP_ERR_INVALID_STATE;
    marker = OTA_INSTALL_MARKER;
    if (err == ESP_OK) err = esp_flash_write(NULL, &marker, OTA_JOURNAL, sizeof marker);
    return err;
}

bool ota_pending(ota_request_t *r) {
    uint32_t marker;
    int order;
    return esp_flash_read(NULL, &marker, OTA_JOURNAL, sizeof marker) == ESP_OK &&
           marker != UINT32_MAX && (marker & OTA_INSTALL_MARKER) == OTA_INSTALL_MARKER &&
           esp_flash_read(NULL, r, REQUEST_AT, sizeof *r) == ESP_OK && r->magic == REQUEST_MAGIC &&
           r->crc == checksum(r) && ota_version_compare(r->target, r->current, &order) && order > 0;
}

esp_err_t ota_dirty(bool *dirty) {
    uint32_t word;
    esp_err_t err = esp_flash_read(NULL, &word, DIRTY_AT, sizeof word);
    if (err == ESP_OK) *dirty = word != UINT32_MAX;
    return err;
}
esp_err_t ota_start_writing(void) {
    const uint32_t marker = 0;
    esp_err_t err = esp_flash_write(NULL, &marker, DIRTY_AT, sizeof marker);
    bool dirty = false;
    if (err == ESP_OK) err = ota_dirty(&dirty);
    return err == ESP_OK && !dirty ? ESP_ERR_INVALID_STATE : err;
}
esp_err_t ota_finish(void) { return esp_flash_erase_region(NULL, OTA_JOURNAL, SECTOR); }
