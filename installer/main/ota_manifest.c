#include "self_update.h"
#include "cJSON.h"
#include <string.h>

static const cJSON *field(const cJSON *obj, const char *key) {
    return cJSON_GetObjectItemCaseSensitive(obj, key);
}
static bool equals(const cJSON *obj, const char *key, const char *text) {
    const char *s = cJSON_GetStringValue(field(obj, key));
    return s && !strcmp(s, text);
}
static int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool ota_manifest(const char *json, ota_offer_t *offer) {
    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    const cJSON *p = field(root, "play"), *fw = field(p, "firmware");
    const char *hex = cJSON_GetStringValue(field(fw, "sha256"));
    const cJSON *size = field(fw, "size");
    bool ok = cJSON_IsTrue(field(root, "ok")) && cJSON_GetNumberValue(field(p, "projectId")) == 72 &&
        equals(p, "slug", "xiaozhi-ai-chatbot") && equals(p, "status", "published") &&
        cJSON_IsTrue(field(fw, "available")) && equals(fw, "format", "esp-merged-0x0") &&
        equals(fw, "url", OTA_DOWNLOAD_PATH) && cJSON_IsNumber(size) &&
        size->valuedouble == size->valueint && size->valueint > (int)OTA_APP_OFFSET &&
        size->valueint <= (int)OTA_MAX_BYTES && hex && strlen(hex) == 64;
    if (ok) {
        offer->size = (uint32_t)size->valueint;
        for (unsigned i = 0; i < 32; ++i) {
            int hi = nibble(hex[2*i]), lo = nibble(hex[2*i+1]);
            if (hi < 0 || lo < 0) { ok = false; break; }
            offer->sha256[i] = (uint8_t)(hi * 16 + lo);
        }
    }
    cJSON_Delete(root);
    return ok;
}
