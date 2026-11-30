#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OTA_PROJECT_PATH "/api/plays/id/72"
#define OTA_DOWNLOAD_PATH "/api/download/official/xiaozhi-ai-chatbot"
#define OTA_HOST "ai-passport.folotoy.cn"
#define OTA_SITE "https://" OTA_HOST
#define OTA_APP_OFFSET 0x10000u
#define OTA_TABLE_OFFSET 0x8000u
#define OTA_TABLE_BYTES 0xc00u
#define OTA_JOURNAL 0x6b8000u
#define OTA_BACKUP  0x6b9000u
#define OTA_MAX_BYTES 6000000u
#define OTA_VERSION_BYTES 32
#define OTA_HEADER_BYTES 112
#define OTA_INSTALL_MARKER 0x49505234u

bool ota_version_compare(const char *left, const char *right, int *order);
bool ota_header_version(const uint8_t header[OTA_HEADER_BYTES], char version[OTA_VERSION_BYTES]);
