#pragma once
#include "ota_format.h"
#include <stdatomic.h>

typedef enum {
    XZ_CHECK_OK, XZ_CHECK_DNS, XZ_CHECK_CONNECT, XZ_CHECK_CERT,
    XZ_CHECK_HTTP, XZ_CHECK_IMAGE, XZ_CHECK_CANCEL
} xz_check_result_t;

void xz_update_dns_warm(void);
bool xz_update_address(char address[16], const atomic_bool *cancel, int64_t until_us);
xz_check_result_t xz_update_probe(char version[OTA_VERSION_BYTES], const atomic_bool *cancel,
                                  bool background);
