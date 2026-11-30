#include "xz_update_probe.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/tcpip.h"

// DNS callbacks run on lwIP's thread. Their storage outlives a cancelled check.
static atomic_bool resolving;
static atomic_uint address_v4;

static void found(const char *name, const ip_addr_t *ip, void *arg) {
    (void)name; (void)arg;
    atomic_store(&address_v4, ip && IP_IS_V4(ip) ? ip4_addr_get_u32(ip_2_ip4(ip)) : 0);
    atomic_store(&resolving, false);
}

static esp_err_t start_lookup(void *unused) {
    (void)unused;
    if (atomic_load(&resolving)) return ESP_OK;
    atomic_store(&address_v4, 0);
    atomic_store(&resolving, true);
    ip_addr_t ip;
    err_t rc = dns_gethostbyname_addrtype(OTA_HOST, &ip, found, NULL, LWIP_DNS_ADDRTYPE_IPV4);
    if (rc != ERR_INPROGRESS) found(NULL, rc == ERR_OK ? &ip : NULL, NULL);
    return ESP_OK;
}

static void prefetch(void *arg) { (void)start_lookup(arg); }

void xz_update_dns_warm(void) {
    // Use the network's own DNS and TTL. No HTTP request or extra task at boot.
    (void)tcpip_try_callback(prefetch, NULL);
}

bool xz_update_address(char address[16], const atomic_bool *cancel, int64_t until_us) {
    if (atomic_load(cancel) || esp_netif_tcpip_exec(start_lookup, NULL) != ESP_OK) return false;
    while (atomic_load(&resolving) && !atomic_load(cancel) && esp_timer_get_time() < until_us) {
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    ip4_addr_t ip = {.addr = atomic_load(&address_v4)};
    return !atomic_load(cancel) && ip.addr && ip4addr_ntoa_r(&ip, address, 16) != NULL;
}
