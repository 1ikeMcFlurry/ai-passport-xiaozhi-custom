#include "xz_network.h"
#include "xz_codec_memory.h"
#include "xz_update_probe.h"
#include "xz_recovery.h"
#include "xiaozhi.h"
#include "ota_request.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>

// Only the Wi-Fi worker writes this state. The UI reads the bit, never a
// borrowed string or a network handle. Both values reset on boot.
static bool boot_check_done;
static atomic_bool newer_available;

bool xz_update_available(void) { return atomic_load(&newer_available); }

// The app task publishes the fuel-gauge reading; -1 means not known yet.
static atomic_int battery_percent = -1;
void xiaozhi_set_battery(int percent) {
    if (percent >= 0 && percent <= 100) atomic_store(&battery_percent, percent);
}

static bool record_version(const char *remote, const char *local, int *order) {
    if (!ota_version_compare(remote, local, order)) return false;
    atomic_store(&newer_available, *order > 0);
    boot_check_done = true;
    return true;
}

// esp_http_client_cleanup has run before this point. Return the workspace on
// success, error and cancellation before the same worker can open Opus again.
static xz_check_result_t read_with_loan(char remote[OTA_VERSION_BYTES], atomic_bool *cancel,
                                        bool background) {
    xz_check_result_t result = xz_update_probe(remote, cancel, background);
    if (xz_codec_memory_loan_end()) return result;
    xz_codec_memory_end();
    return XZ_CHECK_CONNECT;
}

// Keep the installer that matches this build on the card, so the next update
// uses the single-download installer. Runs from online standby only; a key
// press cancels it and the copy is retried later.
static bool recovery_settled;
static unsigned recovery_failures;
static int64_t recovery_retry_at;
static void refresh_recovery_idle(atomic_bool *cancel) {
    if (recovery_settled || atomic_load(cancel) || esp_timer_get_time() < recovery_retry_at) return;
    if (!xz_recovery_needed()) { recovery_settled = true; return; }
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (atomic_load(cancel) || heap_caps_get_free_size(caps) < 48 * 1024 ||
        heap_caps_get_largest_free_block(caps) < 12 * 1024 ||
        !xz_update_time_ready(cancel) || !xz_codec_memory_idle_loan_begin()) return;
    xz_check_result_t result = xz_recovery_install(cancel, true, NULL, NULL);
    if (!xz_codec_memory_loan_end()) xz_codec_memory_end();
    if (result == XZ_CHECK_OK) { recovery_settled = true; return; }
    if (result == XZ_CHECK_CANCEL) return;
    // Back off on network or site errors; stop after a few tries this boot.
    recovery_retry_at = esp_timer_get_time() + 10LL * 60 * 1000000;
    if (++recovery_failures >= 3) recovery_settled = true;
}

void xz_check_update_idle(atomic_bool *cancel) {
    if (atomic_load(cancel)) return;
    if (boot_check_done) { refresh_recovery_idle(cancel); return; }
    // The 24 KiB TLS/Opus arena is separate. Keep headroom for the HTTP
    // client, small TLS allocations, display and Wi-Fi driver on this C3.
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(caps) < 36 * 1024 ||
        heap_caps_get_largest_free_block(caps) < 12 * 1024 ||
        !xz_update_time_ready(cancel) || !xz_codec_memory_idle_loan_begin()) return;
    char remote[OTA_VERSION_BYTES];
    xz_check_result_t result = read_with_loan(remote, cancel, true);
    if (result == XZ_CHECK_CANCEL || atomic_load(cancel)) return;
    boot_check_done = true;
    int order;
    if (result == XZ_CHECK_OK) record_version(remote, esp_app_get_description()->version, &order);
}

typedef struct { xz_status_fn show; } recovery_view_t;
static void show_recovery_progress(unsigned percent, void *user) {
    char text[64];
    snprintf(text, sizeof text, "正在准备更新程序 %u%%", percent);
    ((recovery_view_t *)user)->show(XZ_UPDATING, text);
}

void xz_check_update(bool *wifi_up, atomic_bool *cancel, xz_status_fn show) {
    const char *local = esp_app_get_description()->version;
    char remote[OTA_VERSION_BYTES], text[192];
    if (atomic_load(cancel)) return;
    if (!*wifi_up || !xz_wifi_online()) {
        if (*wifi_up) xz_wifi_close();
        show(XZ_UPDATING, "正在连接已保存的 Wi-Fi");
        *wifi_up = xz_wifi_open(false, cancel, show, NULL, NULL);
        if (!*wifi_up) {
            xz_wifi_close(); // Release any partially initialized station before retry or Back.
            if (!atomic_load(cancel)) show(XZ_UPDATE_RESULT, "未连上已保存的 Wi-Fi\n可在菜单中重新配网");
            return;
        }
    }
    if (atomic_load(cancel)) return;
    xz_wifi_idle_power(false);
    show(XZ_UPDATING, "正在检查官网小智版本");
    int order;
    if (!xz_update_time_ready(cancel)) {
        if (!atomic_load(cancel)) show(XZ_UPDATE_RESULT,"时间未校准\n请稍后重试");
        return;
    }
    if (!xz_codec_memory_loan_begin()) {
        if (!atomic_load(cancel)) show(XZ_UPDATE_RESULT, "设备正忙\n请稍后重试");
        return;
    }
    xz_check_result_t check = read_with_loan(remote, cancel, false);
    if (atomic_load(cancel)) return;
    if (check != XZ_CHECK_OK || !record_version(remote, local, &order)) {
        const char *msg = "官网版本信息无效";
        if (!xz_wifi_online()) msg = "Wi-Fi 已断开";
        else if (check == XZ_CHECK_DNS) msg = "官网域名未能解析";
        else if (check == XZ_CHECK_CONNECT) msg = "官网连接超时或中断";
        else if (check == XZ_CHECK_CERT) msg = "官网证书验证失败";
        else if (check == XZ_CHECK_HTTP) msg = "官网暂未提供固件";
        show(XZ_UPDATE_RESULT,msg);
        return;
    }
    if (order <= 0) {
        snprintf(text, sizeof text, "官网暂无更新\n当前 %s", local);
        show(XZ_UPDATE_RESULT, text);
        return;
    }
    // Refuse to start when the download is likely to stall or the battery
    // could run out midway. The installer would recover, but slowly.
    int battery = atomic_load(&battery_percent);
    if (battery >= 0 && battery < 20) {
        snprintf(text, sizeof text, "发现 %s\n电量低于 20%%，请先充电", remote);
        show(XZ_UPDATE_RESULT, text);
        return;
    }
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK && ap.rssi < -80) {
        snprintf(text, sizeof text, "发现 %s\nWi-Fi 信号弱，请靠近路由器", remote);
        show(XZ_UPDATE_RESULT, text);
        return;
    }
    // Cards installed without the resident installer, or with a damaged one,
    // fetch it first. Unsupported bootloaders still need USB.
    if (!ota_recovery_capable() && ota_boot_hook_present() && xz_recovery_needed()) {
        recovery_view_t view = {show};
        show(XZ_UPDATING, "正在准备更新程序");
        bool loaned = xz_codec_memory_loan_begin();
        xz_check_result_t fetched = loaned
            ? xz_recovery_install(cancel, false, show_recovery_progress, &view) : XZ_CHECK_CONNECT;
        if (loaned && !xz_codec_memory_loan_end()) xz_codec_memory_end();
        if (atomic_load(cancel)) return;
        if (fetched != XZ_CHECK_OK) {
            snprintf(text, sizeof text, "发现 %s\n更新程序下载失败，请重试", remote);
            show(XZ_UPDATE_RESULT, text);
            return;
        }
        recovery_settled = true;
    }
    esp_err_t result = ota_arm(local, remote, cancel);
    if (result != ESP_OK) {
        if (atomic_load(cancel)) return;
        snprintf(text, sizeof text, result == ESP_ERR_NOT_SUPPORTED ?
                 "发现 %s\n请通过 USB 安装配套更新程序" : "发现 %s\n未能启动安装，请重试", remote);
        show(XZ_UPDATE_RESULT, text);
        return;
    }
    snprintf(text, sizeof text, "发现 %s\n正在进入安装，请保持开机", remote);
    show(XZ_INSTALLING_UPDATE, text);
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
}
