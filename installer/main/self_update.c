#include "self_update.h"
#include "wifi_install.h"
#include "ui_min.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/soc.h"
#include "esp_wifi.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <string.h>
#include <time.h>

__attribute__((section(".rodata_custom_desc"), used, aligned(1)))
const char xz_resident_capability[] = "XIAOZHI-SELF-UPDATE/1";

static ota_request_t request;
static void wifi_event(install_event_t event, uint32_t value, const char *text, int8_t rssi) {
    (void)event; (void)value; (void)text; (void)rssi;
}
static bool wait_wifi(void) {
    for (unsigned i = 0; i < 160 && !wifi_install_connected(); ++i)
        vTaskDelay(pdMS_TO_TICKS(100));
    return wifi_install_connected();
}
static void reconnect(void) {
    nvs_handle_t h;
    if (nvs_open_from_partition("netcfg", "wifi", NVS_READONLY, &h) != ESP_OK) return;
    char ssid[33] = "", password[65] = "";
    size_t ns = sizeof ssid, np = sizeof password;
    if (nvs_get_str(h, "ssid", ssid, &ns) == ESP_OK &&
        nvs_get_str(h, "password", password, &np) == ESP_OK)
        wifi_install_connect(ssid, password);
    nvs_close(h);
    memset(password, 0, sizeof password);
}
static bool clock_ready(void) {
    if (time(NULL) >= 1735689600) return true;
    if (!esp_sntp_enabled()) {
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "pool.ntp.org");
        esp_sntp_init();
    }
    for (unsigned i = 0; i < 150 && time(NULL) < 1735689600; ++i)
        vTaskDelay(pdMS_TO_TICKS(100));
    return time(NULL) >= 1735689600;
}

static void update_task(void *arg) {
    (void)arg;
    // The generic installer can reformat netcfg on error. Self-update must
    // leave user storage intact even if a newer NVS format was detected.
    bool started = nvs_flash_init_partition("netcfg") == ESP_OK && wifi_install_init(wifi_event) == ESP_OK;
    // Bluetooth is off during self-update, so keep the radio awake for a
    // faster download. Failure only means the default power saving stays on.
    if (started) esp_wifi_set_ps(WIFI_PS_NONE);
    for (;;) {
        ui_min_show("OTA WIFI", 0);
        ota_offer_t offer;
        if (started && wait_wifi() && clock_ready() && ota_read_offer(&offer) &&
            ota_apply(&request, &offer) && ota_finish() == ESP_OK) {
            ui_min_show("DONE", 100);
            vTaskDelay(pdMS_TO_TICKS(1800));
            esp_restart();
        }
        bool dirty = true;
        if (ota_dirty(&dirty) == ESP_OK && !dirty && ota_finish() == ESP_OK) {
            ui_min_show("OTA UNCHANGED", 0);
            vTaskDelay(pdMS_TO_TICKS(5000));
            esp_restart();
        }
        // From the first erase onward, only a complete verified image can
        // clear the boot journal. Recovery retries even after a power cycle.
        ui_min_show("OTA RETRY", 0);
        vTaskDelay(pdMS_TO_TICKS(10000));
        if (!started) esp_restart();
        if (!wifi_install_connected()) reconnect();
    }
}

enum {
    FACTORY_BOOT_MAGIC = 0x46545354u, /* "FTST": one-shot handoff via RTC_CNTL_STORE0_REG */
    BTN_MV_UP_MAX      = 150,         /* UP   (0 ohm):   ~0 mV   -> Recovery */
    BTN_MV_DOWN_MAX    = 447,         /* DOWN (1k ohm):  ~300 mV -> normal app */
    BTN_MV_OK_MAX      = 1900,        /* OK   (2.2k ohm): ~595 mV -> Factory self-test */
};
extern void factory_display_mode(void);

static int read_boot_button_mv(adc_oneshot_unit_handle_t unit) {
    long acc = 0;
    int ok = 0;
    for (int i = 0; i < 8; ++i) {
        int raw = 0;
        if (adc_oneshot_read(unit, ADC_CHANNEL_0, &raw) == ESP_OK) {
            acc += raw;
            ++ok;
        }
    }
    return ok ? (int)(acc / ok) * 3300 / 4095 : 3300;
}

static void check_factory_button_handoff(void) {
    adc_oneshot_unit_handle_t unit = NULL;
    adc_oneshot_unit_init_cfg_t ic = { .unit_id = ADC_UNIT_1 };
    if (adc_oneshot_new_unit(&ic, &unit) != ESP_OK || !unit) return;
    adc_oneshot_chan_cfg_t cc = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_oneshot_config_channel(unit, ADC_CHANNEL_0, &cc) != ESP_OK) {
        adc_oneshot_del_unit(unit);
        return;
    }
    int mv = read_boot_button_mv(unit);
    if (mv >= BTN_MV_UP_MAX && mv < BTN_MV_OK_MAX) {
        bool is_ok = (mv >= BTN_MV_DOWN_MAX);
        if (is_ok) {
            REG_WRITE(RTC_CNTL_STORE0_REG, FACTORY_BOOT_MAGIC);
            ESP_LOGI("factory_handoff", "OK held at boot (%d mV); handing off to factory self-test", mv);
        } else {
            ESP_LOGI("factory_handoff", "DOWN held at boot (%d mV); returning to normal app", mv);
        }
        bool shown = false;
        int released = 0;
        for (int wait_ms = 0; wait_ms < 15000; wait_ms += 20) {
            int cur_mv = read_boot_button_mv(unit);
            if (cur_mv >= BTN_MV_OK_MAX) {
                if (++released >= 3) break;
            } else {
                released = 0;
                if (is_ok && !shown && wait_ms >= 100) {
                    factory_display_mode();
                    ui_min_init();
                    shown = true;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        adc_oneshot_del_unit(unit);
        esp_restart();
    }
    adc_oneshot_del_unit(unit);
}

extern void __real_app_main(void);
void __wrap_app_main(void) {
    if (!ota_pending(&request)) {
        check_factory_button_handoff();
        __real_app_main();
        return;
    }
    gpio_set_direction(GPIO_NUM_0, GPIO_MODE_INPUT);
    if (gpio_get_level(GPIO_NUM_0) == 0) {
        vTaskDelay(pdMS_TO_TICKS(1400));
        if (gpio_get_level(GPIO_NUM_0) == 0) {
            // Hand an interrupted update to the standard phone installer.
            // Its boot marker and table backup must survive this switch.
            const uint32_t clear = 0;
            if (esp_flash_write(NULL, &clear, OTA_JOURNAL + 16, sizeof clear) == ESP_OK) {
                __real_app_main();
                return;
            }
        }
    }
    ota_display_mode();
    ui_min_init();
    if (xTaskCreate(update_task, "xiaozhi_update", 14336, NULL, 4, NULL) != pdPASS) {
        ui_min_show("OTA RETRY", 0);
        vTaskDelay(pdMS_TO_TICKS(8000));
        esp_restart();
    }
}
