#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
typedef CC_SHA256_CTX mbedtls_sha256_context;
#define MD5_SUM(p,n,d) CC_MD5((p),(CC_LONG)(n),(d))
#define SHA_SUM(p,n,d) CC_SHA256((p),(CC_LONG)(n),(d))
#define SHA_START CC_SHA256_Init
#define SHA_UPDATE CC_SHA256_Update
#define SHA_FINISH CC_SHA256_Final
#else
#include <openssl/md5.h>
#include <openssl/sha.h>
typedef SHA256_CTX mbedtls_sha256_context;
#define MD5_SUM MD5
#define SHA_SUM SHA256
#define SHA_START SHA256_Init
#define SHA_UPDATE SHA256_Update
#define SHA_FINISH SHA256_Final
#endif
#define mbedtls_md5(p,n,d) (MD5_SUM(p,n,d) ? 0 : -1)
#define mbedtls_sha256_init(s) ((void)(s))
#define mbedtls_sha256_free(s) ((void)(s))
#define mbedtls_sha256_starts(s,mode) (SHA_START(s) ? 0 : -1)
#define mbedtls_sha256_update(s,p,n) (SHA_UPDATE(s,p,n) ? 0 : -1)
#define mbedtls_sha256_finish(s,p) (SHA_FINISH(p,s) ? 0 : -1)
typedef int esp_err_t, esp_partition_type_t;
enum {ESP_OK, ESP_FAIL, ESP_ERR_NOT_SUPPORTED, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_CRC,
      ESP_ERR_NO_MEM, ESP_ERR_HTTP_EAGAIN, ESP_PARTITION_TYPE_APP=0, ESP_PARTITION_TYPE_DATA=1,
      ESP_PARTITION_SUBTYPE_APP_TEST=32, ESP_PARTITION_SUBTYPE_DATA_NVS=2, ESP_IMAGE_VERIFY_SILENT=0};
typedef struct { uint8_t bytes[256]; } esp_app_desc_t;
typedef struct { uint32_t address,size; uint8_t type,sub; char label[17]; } esp_partition_t;
typedef struct {uint32_t offset,size;} esp_partition_pos_t;
typedef int esp_image_metadata_t;
typedef struct http *esp_http_client_handle_t;
const esp_partition_t *esp_partition_find_first(int type, int sub, const char *label);
esp_err_t esp_flash_read(void *, void *, size_t, size_t);
esp_err_t esp_flash_write(void *, const void *, size_t, size_t);
esp_err_t esp_flash_erase_region(void *,size_t,size_t);
esp_err_t esp_partition_erase_range(const esp_partition_t *,size_t,size_t);
esp_err_t esp_partition_read(const esp_partition_t *,size_t,void *,size_t);
esp_err_t esp_partition_write(const esp_partition_t *,size_t,const void *,size_t);
esp_err_t esp_image_verify(int,const esp_partition_pos_t *,esp_image_metadata_t *);
uint32_t esp_rom_crc32_le(uint32_t seed, const uint8_t *,size_t);
int64_t esp_timer_get_time(void);
int esp_http_client_read(esp_http_client_handle_t,char *,int);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t);
void esp_http_client_cleanup(esp_http_client_handle_t);
void ui_min_show(const char *,unsigned);
