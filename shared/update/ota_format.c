#include "ota_format.h"
#include <string.h>

static bool components(const char *text, uint32_t numbers[4]) {
    static const char *const separators[] = {".", ".", "-xiaozhi.", ""};
    if (!text || strnlen(text, OTA_VERSION_BYTES) >= OTA_VERSION_BYTES) return false;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t n = 0;
        if (*text < '0' || *text > '9') return false;
        do {
            unsigned digit = *text++ - '0';
            if (n > (UINT32_MAX - digit) / 10) return false;
            n = n * 10 + digit;
        } while (*text >= '0' && *text <= '9');
        numbers[i] = n;
        size_t len = strlen(separators[i]);
        if (strncmp(text, separators[i], len)) return false;
        text += len;
    }
    return !*text;
}

bool ota_version_compare(const char *left, const char *right, int *order) {
    uint32_t a[4], b[4];
    if (!components(left, a) || !components(right, b)) return false;
    *order = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (a[i] == b[i]) continue;
        *order = a[i] > b[i] ? 1 : -1;
        break;
    }
    return true;
}

bool ota_header_version(const uint8_t h[OTA_HEADER_BYTES], char version[OTA_VERSION_BYTES]) {
    int order;
    const char *v = (const char *)h + 48;
    if (h[0] != 0xe9 || h[1] == 0 || h[1] > 16 || h[12] != 5 || h[13] != 0 ||
        h[23] != 1 || memcmp(h + 32, "\x32\x54\xcd\xab", 4) ||
        memcmp(h + 80, "trae_card", sizeof "trae_card") || !ota_version_compare(v, v, &order)) return false;
    memcpy(version, v, OTA_VERSION_BYTES);
    return true;
}
