// Display adapter for the protocol 4 installer. It uses the same BSP, UI API
// and status names as the upstream Recovery. The flash writer owns no LCD RAM.
#include "ui_min.h"
#include "bsp_display.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

enum { WIDTH = 240, HEIGHT = 320, ROW = 24, INK = 0xf7ebdd, ACCENT = 0xf3b584 };
typedef struct { const uint8_t *bits; unsigned width; } guide_row_t;
#include "mobile_guide.h"
#include "../../assets/installer/wechat_code.inc"

static uint16_t pixels[WIDTH * ROW];
static SemaphoreHandle_t transferred;
static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
static const guide_row_t *current = &row_waiting;
static unsigned progress;
static bool self_update;
static bool factory_handoff;
void ota_display_mode(void) { self_update = true; current = &row_ota_wifi; }
void factory_display_mode(void) { factory_handoff = true; }

static bool on_transfer(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *arg)
{
    (void)io; (void)event; (void)arg;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(transferred, &wake);
    return wake == pdTRUE;
}

static esp_err_t send_rows(int y, int height)
{
    esp_err_t err = esp_lcd_panel_draw_bitmap(bsp_display_panel(), 0, y, WIDTH, y + height, pixels);
    if (err == ESP_OK) xSemaphoreTake(transferred, portMAX_DELAY);
    return err;
}

static uint16_t lcd_color(unsigned rgb, unsigned coverage)
{
    unsigned r = ((rgb >> 16) & 255) * coverage / 3;
    unsigned g = ((rgb >> 8) & 255) * coverage / 3;
    unsigned b = (rgb & 255) * coverage / 3;
    uint16_t rgb565 = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3);
    return (uint16_t)(rgb565 << 8 | rgb565 >> 8); // ST7789 expects high byte first
}

static void draw_text(int y, const guide_row_t *row, unsigned color)
{
    uint16_t palette[4];
    for (unsigned i = 0; i < 4; ++i) palette[i] = lcd_color(color, i);
    memset(pixels, 0, sizeof pixels);
    for (unsigned line = 0; line < ROW; ++line) {
        const uint8_t *src = row->bits + line * (row->width / 4);
        for (unsigned x = 0; x < row->width; ++x)
            pixels[line * WIDTH + 16 + x] = palette[(src[x / 4] >> (6 - 2 * (x % 4))) & 3];
    }
    (void)send_rows(y, ROW);
}

static void draw_wechat_code(void)
{
    const uint8_t *bits = wechat_code + WECHAT_CODE_PALETTE;
    const uint16_t dark = lcd_color(0x101010, 3), light = lcd_color(0xffffff, 3);
    for (int top = 0; top < WECHAT_CODE_SIZE; top += ROW) {
        int height = WECHAT_CODE_SIZE - top < ROW ? WECHAT_CODE_SIZE - top : ROW;
        memset(pixels, 0, sizeof pixels);
        for (int y = 0; y < height; ++y) {
            const uint8_t *src = bits + (top + y) * (WECHAT_CODE_SIZE / 8);
            uint16_t *dst = pixels + y * WIDTH + (WIDTH - WECHAT_CODE_SIZE) / 2;
            for (int x = 0; x < WECHAT_CODE_SIZE; ++x)
                dst[x] = (src[x / 8] & (0x80 >> (x % 8))) ? dark : light;
        }
        (void)send_rows(35 + top, height);
    }
}

static void display_task(void *arg)
{
    (void)arg;
    if (factory_handoff) {
        draw_text(120, &row_factory_title, ACCENT);
        draw_text(160, &row_factory_release, INK);
        for (;;) vTaskDelay(pdMS_TO_TICKS(500));
    } else if (self_update) {
        draw_text(20, &row_ota_title, INK);
        draw_text(65, &row_ota_project, INK);
    } else {
        draw_text(7, &row_title, INK);
        draw_wechat_code();
        draw_text(188, &row_wechat, INK);
        draw_text(212, &row_app, ACCENT);
        draw_text(236, &row_device, INK);
    }
    const guide_row_t *previous = NULL;
    unsigned previous_percent = 101;
    for (;;) {
        taskENTER_CRITICAL(&status_lock);
        const guide_row_t *status = current;
        unsigned percent = progress;
        taskEXIT_CRITICAL(&status_lock);
        if (status != previous || percent != previous_percent) {
            if (status != previous) {
                const guide_row_t *hint = &row_power;
                if (status == &row_waiting) hint = &row_network;
                else if (status == &row_wifi) hint = &row_connecting;
                else if (status == &row_choose) hint = &row_install;
                else if (status == &row_done) hint = &row_restart;
                else if (status == &row_error) hint = &row_retry;
                if (status == &row_ota_unchanged) hint = &row_restart;
                else if (status == &row_ota_retry) hint = &row_ota_rescue;
                draw_text(self_update ? 141 : 263, status, ACCENT);
                draw_text(self_update ? 225 : 291, hint, INK);
            }
            memset(pixels, 0, WIDTH * 3 * sizeof *pixels);
            if (status == &row_download || status == &row_ota_write || status == &row_done) {
                unsigned filled = status == &row_done ? 208 : 208 * percent / 100;
                for (unsigned y = 0; y < 3; ++y)
                    for (unsigned x = 0; x < 208; ++x)
                        pixels[y * WIDTH + 16 + x] = x < filled ? lcd_color(ACCENT, 3) : lcd_color(0x30414c, 3);
            }
            (void)send_rows(self_update ? 187 : 287, 3);
            previous = status;
            previous_percent = percent;
        }
        vTaskDelay(pdMS_TO_TICKS(300));
    }
}

esp_err_t ui_min_init(void)
{
    esp_err_t err = bsp_display_init();
    if (err != ESP_OK) return err;
    transferred = xSemaphoreCreateBinary();
    if (!transferred) return ESP_ERR_NO_MEM;
    esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = on_transfer};
    err = esp_lcd_panel_io_register_event_callbacks(bsp_display_io(), &callbacks, NULL);
    if (err != ESP_OK) return err;
    for (int y = 0; y < HEIGHT; y += ROW) {
        err = send_rows(y, y + ROW > HEIGHT ? HEIGHT - y : ROW);
        if (err != ESP_OK) return err;
    }
    bsp_display_backlight(75);
    return xTaskCreate(display_task, "install_ui", 3072, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void ui_min_show(const char *status, unsigned percent)
{
    static const struct { const char *name; const guide_row_t *row; } states[] = {
        {"OTA WIFI", &row_ota_wifi}, {"OTA WRITE", &row_ota_write},
        {"OTA UNCHANGED", &row_ota_unchanged}, {"OTA RETRY", &row_ota_retry},
        {"WAIT", &row_waiting}, {"WIFI", &row_wifi}, {"WIFI READY", &row_choose},
        {"DOWNLOAD", &row_download}, {"VERIFY", &row_verify}, {"DONE", &row_done}, {"ERROR", &row_error},
    };
    const guide_row_t *row = &row_error;
    for (unsigned i = 0; i < sizeof states / sizeof states[0]; ++i)
        if (!strcmp(status, states[i].name)) { row = states[i].row; break; }
    taskENTER_CRITICAL(&status_lock);
    current = row;
    progress = percent > 100 ? 100 : percent;
    taskEXIT_CRITICAL(&status_lock);
}
