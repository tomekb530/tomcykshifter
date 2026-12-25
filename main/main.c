/**
 * TomcykShifter - Cyfrowy Wyswietlacz Biegow z Logo Audi RS
 * Platforma: Waveshare ESP32-C6-Touch-AMOLED-1.43 (466x466, SH8601 QSPI)
 *
 * Glowne funkcje i optymalizacje:
 * - SH8601 QSPI @ 40 MHz z podwojnym buforowaniem DMA (zero zrywania klatek / screen tearing)
 * - Plynna animacja logo Audi (zjazd z gory do centrum przy wrzuceniu N, wjazd na gore przy biegu aktywnym)
 * - Brak zbednych przerysowan logo przy zmianach 1 -> 2 -> 3 -> 4 -> 5 -> R (logo pozostaje na gorze)
 * - Adaptacyjny filtr przeciwwstrzasowy z fizyczna blokada mechaniczna bramek H-shiftera
 * - Pelny serwer WWW ze wskaznikiem live, motywami, zmiana kolorow oraz bezprzewodowa aktualizacja OTA
 * - Zintegrowany Captive Portal (wbudowany serwer DNS przechwytujacy zapytania na 192.168.4.1)
 * - Kreator kalibracji bezposrednio na ekranie dotykowym z trwalym zapisem w Flash NVS
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_timer.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "esp_spiffs.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_partition.h"
#include "esp_mac.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"

#include "lvgl.h"
#include "esp_lcd_sh8601.h"
#include "touch_bsp.h"
#include "user_config.h"
#include "i2c_bsp.h"
#include "esp_io_expander_tca9554.h"

#include "audi_logo_img.h"
#include "audi_logo_png.h"
#include "audi_gears_a8.h"
#include "web_page.h"

extern const lv_font_t audi_font_128;

static const char *TAG = "gear_shifter";

/* =========================================================================
   1. DEFINICJE SPRZETOWE I REJESTRY CZUJNIKOW
   ========================================================================= */

// Rejestry akcelerometru / zyroskopu QMI8658
#define QMI8658_ADDR_PRIMARY    0x6B
#define QMI8658_ADDR_SECONDARY  0x6A
#define QMI8658_REG_WHO_AM_I    0x00
#define QMI8658_REG_CTRL1       0x02
#define QMI8658_REG_CTRL2       0x03
#define QMI8658_REG_CTRL3       0x04
#define QMI8658_REG_CTRL7       0x08
#define QMI8658_REG_AX_L        0x35

// Uklad osi montazowej
#define TILT_SWAP_XY            0     // 1 jesli osie X i Y zamienione
#define TILT_INVERT_X           (-1)  // Odwrocenie osi X (lewo/prawo)
#define TILT_INVERT_Y           (1)   // Odwrocenie osi Y (przod/tyl)

// Stale pozycjonowania i animacji
#define LOGO_CENTER_Y           0
#define LOGO_TOP_Y              (-135)
#define LOGO_CENTER_SCALE       256
#define LOGO_TOP_SCALE          90
#define LOGO_ANIM_TIME_MS       350
#define GEAR_CENTER_Y           40

#define LCD_BIT_PER_PIXEL       16
#define BYTES_PER_PIXEL         (LV_COLOR_FORMAT_GET_SIZE(LV_COLOR_FORMAT_RGB565))

#define LVGL_TICK_PERIOD_MS     2
#define LVGL_TASK_MAX_DELAY_MS  500
#define LVGL_TASK_MIN_DELAY_MS  1
#define LVGL_TASK_STACK_SIZE    (8 * 1024)
#define LVGL_TASK_PRIORITY      5

/* =========================================================================
   2. TYPY DANYCH I STRUKTURY
   ========================================================================= */

typedef enum {
    GEAR_N = 0,
    GEAR_1,
    GEAR_2,
    GEAR_3,
    GEAR_4,
    GEAR_5,
    GEAR_R,
    GEAR_COUNT
} gear_id_t;

static const char *gear_names[GEAR_COUNT] = {
    "N", "1", "2", "3", "4", "5", "R"
};

static inline bool is_top_row_gear(int g) {
    return (g == GEAR_1 || g == GEAR_3 || g == GEAR_5);
}

static inline bool is_bottom_row_gear(int g) {
    return (g == GEAR_2 || g == GEAR_4 || g == GEAR_R);
}

typedef struct {
    float x;
    float y;
} gear_point_t;

// Punkty bazowe biegow (nadpisywane po kalibracji w NVS)
static gear_point_t gear_points[GEAR_COUNT] = {
    [GEAR_N] = {  0.00f,  0.00f },
    [GEAR_1] = { -0.22f,  0.25f },
    [GEAR_2] = { -0.22f, -0.25f },
    [GEAR_3] = {  0.00f,  0.25f },
    [GEAR_4] = {  0.00f, -0.25f },
    [GEAR_5] = {  0.22f,  0.25f },
    [GEAR_R] = {  0.22f, -0.25f },
};

typedef enum {
    MODE_NORMAL = 0,
    MODE_CALIBRATION
} app_mode_t;

static volatile app_mode_t app_mode = MODE_NORMAL;
static volatile int calib_step = 0;
static volatile bool calib_tap_trigger = false;

typedef enum {
    THEME_AUDI_RS = 0,    // Audi Sport Red (#E50000)
    THEME_CLASSIC,        // Classic White (#FFFFFF)
    THEME_CYBER_BLUE,     // Cyber Cyan (#00D2FF)
    THEME_AMBER,          // Racing Amber (#F59E0B)
    THEME_CUSTOM,         // Wlasny kolor
    THEME_COUNT
} shifter_theme_t;

typedef struct {
    int theme;
    uint32_t custom_color;
    bool show_logo;
    int gear_size;
    int brightness;
} shifter_config_t;

static shifter_config_t app_cfg = {
    .theme = THEME_AUDI_RS,
    .custom_color = 0xE50000,
    .show_logo = true,
    .gear_size = 160,
    .brightness = 100
};

// Telemetria
static volatile uint32_t current_fps = 0;
static volatile int live_gear = GEAR_N;
static volatile float live_x = 0.0f;
static volatile float live_y = 0.0f;
static volatile float live_a = 1.0f;
static volatile float live_g = 0.0f;

// Mutex i watki
static SemaphoreHandle_t lvgl_mux = NULL;
static TaskHandle_t lvgl_task_handle = NULL;
static SemaphoreHandle_t flush_done_semaphore = NULL;
static esp_lcd_panel_io_handle_t BrigPanelHandle = NULL;

// Elementy UI LVGL
static lv_obj_t *tv = NULL;
static lv_obj_t *tile_main = NULL;
static lv_obj_t *tile_settings = NULL;
static lv_obj_t *gear_img = NULL;
static lv_obj_t *audi_logo_img = NULL;
static lv_obj_t *audi_text_img = NULL;

static lv_obj_t *debug_label = NULL;
static lv_obj_t *calib_btn = NULL;
static lv_obj_t *wifi_btn = NULL;
static lv_obj_t *wifi_btn_lbl = NULL;
static lv_obj_t *wifi_info_lbl = NULL;

// Nakladka kalibracji
static lv_obj_t *calib_overlay = NULL;
static lv_obj_t *calib_title_lbl = NULL;
static lv_obj_t *calib_gear_lbl = NULL;
static lv_obj_t *calib_hint_lbl = NULL;
static lv_obj_t *calib_confirm_btn = NULL;
static lv_obj_t *calib_cancel_btn = NULL;
static lv_obj_t *calib_debug_lbl = NULL;

// Deklaracje funkcji
static bool example_lvgl_lock(int timeout_ms);
static void example_lvgl_unlock(void);
static void save_calib_to_nvs(void);
static void load_calib_from_nvs(void);
static void save_config_to_spiffs(void);
static void load_config_from_spiffs(void);
static void init_spiffs(void);
static void update_gear_display(int new_gear, bool animated);
static void apply_theme_settings_locked(void);
static void start_gear_calibration(void);
static void cancel_gear_calibration(void);

static void wifi_toggle_ap(void);
static esp_err_t start_wifi_ap(void);
static void stop_wifi_ap(void);
static void start_web_server(void);
static void stop_web_server(void);
static void start_dns_server(void);
static void stop_dns_server(void);

static void example_lvgl_port_task(void *arg);
static void gear_shifter_task(void *arg);

/* =========================================================================
   3. SYNCHRONIZACJA I BLOKOWANIE LVGL
   ========================================================================= */

static bool example_lvgl_lock(int timeout_ms)
{
    if (!lvgl_mux) return false;
    if (lvgl_task_handle && xTaskGetCurrentTaskHandle() == lvgl_task_handle) {
        return true;
    }
    const TickType_t timeout_ticks = (timeout_ms == -1) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(lvgl_mux, timeout_ticks) == pdTRUE;
}

static void example_lvgl_unlock(void)
{
    if (!lvgl_mux) return;
    if (lvgl_task_handle && xTaskGetCurrentTaskHandle() == lvgl_task_handle) {
        return;
    }
    xSemaphoreGive(lvgl_mux);
}

/* =========================================================================
   4. OBSLUGA PAMnumericalI FLASH: NVS I SPIFFS
   ========================================================================= */

static void save_calib_to_nvs(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("gear_cfg", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, "pts", gear_points, sizeof(gear_points));
        if (err == ESP_OK) {
            nvs_commit(nvs);
            ESP_LOGI(TAG, "Zapisano skalibrowane biegi w pamieci NVS Flash!");
        } else {
            ESP_LOGE(TAG, "Blad zapisu bloba do NVS: %s", esp_err_to_name(err));
        }
        nvs_close(nvs);
    } else {
        ESP_LOGE(TAG, "Blad otwarcia NVS do zapisu: %s", esp_err_to_name(err));
    }
}

static void load_calib_from_nvs(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("gear_cfg", NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        size_t sz = sizeof(gear_points);
        err = nvs_get_blob(nvs, "pts", gear_points, &sz);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Wczytano skalibrowane biegi z Flash NVS");
            for (int i = 0; i < GEAR_COUNT; i++) {
                ESP_LOGI(TAG, "  Bieg %s -> X: %+.3f, Y: %+.3f", gear_names[i], gear_points[i].x, gear_points[i].y);
            }
        } else {
            ESP_LOGW(TAG, "Brak profilu w NVS (uzyto domyslnych): %s", esp_err_to_name(err));
        }
        nvs_close(nvs);
    } else {
        ESP_LOGW(TAG, "Nie mozna otworzyc NVS do odczytu (uzyto domyslnych): %s", esp_err_to_name(err));
    }
}

void setBrightnes(uint8_t brig)
{
    if (!BrigPanelHandle) return;
    uint32_t lcd_cmd = 0x51;
    lcd_cmd &= 0xff;
    lcd_cmd <<= 8;
    lcd_cmd |= 0x02 << 24;
    uint8_t param = brig;
    esp_lcd_panel_io_tx_param(BrigPanelHandle, lcd_cmd, &param, 1);
}

static void apply_brightness(void)
{
    if (app_cfg.brightness < 10) app_cfg.brightness = 10;
    if (app_cfg.brightness > 100) app_cfg.brightness = 100;
    uint8_t dcs_val = (uint8_t)((app_cfg.brightness * 255) / 100);
    setBrightnes(dcs_val);
}

static void save_config_to_spiffs(void)
{
    FILE *f = fopen("/spiffs/config.json", "w");
    if (!f) {
        ESP_LOGE(TAG, "Nie mozna utworzyc pliku /spiffs/config.json");
        return;
    }
    fprintf(f, "{\n  \"theme\": %d,\n  \"color\": \"%06lX\",\n  \"logo\": %d,\n  \"gear_size\": %d,\n  \"brightness\": %d\n}\n",
            app_cfg.theme,
            (unsigned long)(app_cfg.custom_color & 0xFFFFFF),
            app_cfg.show_logo ? 1 : 0,
            app_cfg.gear_size,
            app_cfg.brightness);
    fclose(f);
    ESP_LOGI(TAG, "Konfiguracja zapisana w SPIFFS: theme=%d, color=#%06lX, logo=%d, size=%d, brig=%d",
             app_cfg.theme, (unsigned long)(app_cfg.custom_color & 0xFFFFFF),
             app_cfg.show_logo, app_cfg.gear_size, app_cfg.brightness);
}

static void load_config_from_spiffs(void)
{
    FILE *f = fopen("/spiffs/config.json", "r");
    if (!f) {
        ESP_LOGW(TAG, "Brak /spiffs/config.json, tworzenie domyslnej konfiguracji...");
        save_config_to_spiffs();
        apply_brightness();
        return;
    }
    char buf[256];
    size_t r = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[r] = '\0';

    char *p_theme = strstr(buf, "\"theme\":");
    if (p_theme) app_cfg.theme = atoi(p_theme + 8);

    char *p_color = strstr(buf, "\"color\":");
    if (p_color) {
        char *q1 = strchr(p_color, ':');
        if (q1) {
            char *q2 = strchr(q1, '\"');
            if (q2) {
                char *q3 = strchr(q2 + 1, '\"');
                if (q3) {
                    char col_hex[16] = {0};
                    int len = q3 - q2 - 1;
                    if (len > 0 && len < (int)sizeof(col_hex)) {
                        memcpy(col_hex, q2 + 1, len);
                        app_cfg.custom_color = strtoul(col_hex, NULL, 16);
                    }
                }
            }
        }
    }

    char *p_logo = strstr(buf, "\"logo\":");
    if (p_logo) app_cfg.show_logo = (atoi(p_logo + 7) != 0);

    char *p_size = strstr(buf, "\"gear_size\":");
    if (p_size) {
        int sz = atoi(p_size + 12);
        if (sz <= 3) {
            if (sz == 0) app_cfg.gear_size = 100;
            else if (sz == 1) app_cfg.gear_size = 130;
            else if (sz == 2) app_cfg.gear_size = 160;
            else if (sz == 3) app_cfg.gear_size = 200;
        } else if (sz >= 70 && sz <= 250) {
            app_cfg.gear_size = sz;
        }
    }

    char *p_bright = strstr(buf, "\"brightness\":");
    if (p_bright) {
        int br = atoi(p_bright + 13);
        if (br >= 10 && br <= 100) {
            app_cfg.brightness = br;
        }
    }
    apply_brightness();

    ESP_LOGI(TAG, "Wczytano ze SPIFFS: theme=%d, color=#%06lX, logo=%d, size=%d, brig=%d",
             app_cfg.theme, (unsigned long)(app_cfg.custom_color & 0xFFFFFF),
             app_cfg.show_logo, app_cfg.gear_size, app_cfg.brightness);
}

static void init_spiffs(void)
{
    ESP_LOGI(TAG, "Inicjalizacja partycji SPIFFS...");
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = "storage",
        .max_files = 5,
        .format_if_mount_failed = true
    };
    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Blad montowania SPIFFS: %s", esp_err_to_name(ret));
    } else {
        size_t total = 0, used = 0;
        ret = esp_spiffs_info("storage", &total, &used);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "SPIFFS zamontowane: razem %d KB, uzyte %d KB", (int)(total / 1024), (int)(used / 1024));
        }

        // Zapisz plik audi_logo.png jesli go brakuje
        bool need_write = true;
        FILE *f_png = fopen("/spiffs/audi_logo.png", "rb");
        if (f_png) {
            fseek(f_png, 0, SEEK_END);
            long sz = ftell(f_png);
            fclose(f_png);
            if (sz == (long)audi_logo_png_len) {
                need_write = false;
            }
        }
        if (need_write) {
            f_png = fopen("/spiffs/audi_logo.png", "wb");
            if (f_png) {
                fwrite(audi_logo_png_bytes, 1, audi_logo_png_len, f_png);
                fclose(f_png);
                ESP_LOGI(TAG, "Zapisano /spiffs/audi_logo.png (%u bajtow)", (unsigned int)audi_logo_png_len);
            }
        }
    }
}

/* =========================================================================
   5. SKALOWANIE BIEGOW, MOTYWY I ANIMACJA LOGO AUDI
   ========================================================================= */

static uint32_t get_gear_scale_val(int pct)
{
    if (pct <= 3) {
        switch (pct) {
            case 0: pct = 100; break;
            case 1: pct = 130; break;
            case 2: pct = 160; break;
            case 3: pct = 200; break;
            default: pct = 160; break;
        }
    }
    if (pct < 70) pct = 70;
    if (pct > 250) pct = 250;
    return (uint32_t)((pct * 256) / 200);
}

static lv_color_t get_theme_color(void)
{
    switch (app_cfg.theme) {
        case THEME_AUDI_RS:    return lv_color_hex(0xE50000); // Audi Sport Red
        case THEME_CLASSIC:    return lv_color_hex(0xFFFFFF); // Classic White
        case THEME_CYBER_BLUE: return lv_color_hex(0x00D2FF); // Cyber Cyan
        case THEME_AMBER:      return lv_color_hex(0xF59E0B); // Racing Amber
        case THEME_CUSTOM:     return lv_color_hex(app_cfg.custom_color);
        default:               return lv_color_hex(0xE50000);
    }
}

static void logo_y_anim_cb(void * var, int32_t val)
{
    lv_obj_set_y(audi_logo_img, val);
    if (audi_text_img) lv_obj_set_y(audi_text_img, val);
}

static void logo_scale_anim_cb(void * var, int32_t val)
{
    lv_image_set_scale(audi_logo_img, (uint32_t)val);
    if (audi_text_img) lv_image_set_scale(audi_text_img, (uint32_t)val);
}

// Stan polozenia logo: true = na gorze (bieg aktywny), false = na srodku (Neutral)
static bool logo_is_at_top = false;
static bool logo_state_init = false;

static void update_gear_display(int new_gear, bool animated)
{
    if (!gear_img || !audi_logo_img) return;

    // 1. Zaktualizuj ksztalt i kolor biegu (dla biegow 1..5, R)
    if (new_gear > GEAR_N && new_gear < GEAR_COUNT) {
        lv_image_set_src(gear_img, &audi_gear_dsc[new_gear]);
        uint32_t scale = get_gear_scale_val(app_cfg.gear_size);
        lv_image_set_scale(gear_img, scale);
        lv_image_set_pivot(gear_img, audi_gear_dsc[new_gear].header.w / 2, audi_gear_dsc[new_gear].header.h / 2);
        lv_image_set_antialias(gear_img, true);
        lv_obj_set_style_image_recolor(gear_img, get_theme_color(), 0);
        lv_obj_set_style_image_recolor_opa(gear_img, LV_OPA_COVER, 0);
    }

    // 2. Jesli uzytkownik wylaczyl logo w menu: sam bieg w centrum
    if (!app_cfg.show_logo) {
        lv_obj_add_flag(audi_logo_img, LV_OBJ_FLAG_HIDDEN);
        if (audi_text_img) lv_obj_add_flag(audi_text_img, LV_OBJ_FLAG_HIDDEN);
        if (new_gear == GEAR_N) {
            lv_obj_add_flag(gear_img, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(gear_img, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(gear_img, LV_ALIGN_CENTER, 0, 0);
        }
        return;
    }

    // 3. Logo wlaczone:
    lv_obj_remove_flag(audi_logo_img, LV_OBJ_FLAG_HIDDEN);
    if (audi_text_img) lv_obj_remove_flag(audi_text_img, LV_OBJ_FLAG_HIDDEN);

    if (new_gear == GEAR_N) {
        // --- BIEG N (LUZ) ---
        // Ukryj numer biegu
        lv_obj_add_flag(gear_img, LV_OBJ_FLAG_HIDDEN);

        // Logo zjezdza z gory (LOGO_TOP_Y = -135) do centrum (LOGO_CENTER_Y = 0)
        // tylko jesli bylo na gorze lub przy pierwszym uruchomieniu
        if (logo_is_at_top || !logo_state_init) {
            logo_is_at_top = false;
            logo_state_init = true;

            lv_anim_delete(audi_logo_img, logo_y_anim_cb);
            lv_anim_delete(audi_logo_img, logo_scale_anim_cb);

            if (animated) {
                // Dokladny start od obecnej pozycji na gorze
                int32_t start_y = LOGO_TOP_Y;
                int32_t start_scale = LOGO_TOP_SCALE;

                lv_anim_t a_y;
                lv_anim_init(&a_y);
                lv_anim_set_var(&a_y, audi_logo_img);
                lv_anim_set_values(&a_y, start_y, LOGO_CENTER_Y);
                lv_anim_set_duration(&a_y, LOGO_ANIM_TIME_MS);
                lv_anim_set_path_cb(&a_y, lv_anim_path_ease_out);
                lv_anim_set_exec_cb(&a_y, logo_y_anim_cb);
                lv_anim_start(&a_y);

                lv_anim_t a_s;
                lv_anim_init(&a_s);
                lv_anim_set_var(&a_s, audi_logo_img);
                lv_anim_set_values(&a_s, start_scale, LOGO_CENTER_SCALE);
                lv_anim_set_duration(&a_s, LOGO_ANIM_TIME_MS);
                lv_anim_set_path_cb(&a_s, lv_anim_path_ease_out);
                lv_anim_set_exec_cb(&a_s, logo_scale_anim_cb);
                lv_anim_start(&a_s);
            } else {
                lv_obj_set_y(audi_logo_img, LOGO_CENTER_Y);
                lv_image_set_scale(audi_logo_img, LOGO_CENTER_SCALE);
                if (audi_text_img) {
                    lv_obj_set_y(audi_text_img, LOGO_CENTER_Y);
                    lv_image_set_scale(audi_text_img, LOGO_CENTER_SCALE);
                }
            }
        }
    } else {
        // --- BIEG AKTYWNY (1, 2, 3, 4, 5, R) ---
        lv_obj_align(gear_img, LV_ALIGN_CENTER, 0, GEAR_CENTER_Y);
        lv_obj_remove_flag(gear_img, LV_OBJ_FLAG_HIDDEN);

        // Logo wjezdza z centrum (LOGO_CENTER_Y = 0) na gore (LOGO_TOP_Y = -135)
        // TYLKO jesli bylo w centrum (przejscie N -> Bieg).
        // Przy zmianach miedzy biegami (np. 1 -> 2, 2 -> 3) logo jest juz na gorze i sie NIE rusza!
        if (!logo_is_at_top || !logo_state_init) {
            logo_is_at_top = true;
            logo_state_init = true;

            lv_anim_delete(audi_logo_img, logo_y_anim_cb);
            lv_anim_delete(audi_logo_img, logo_scale_anim_cb);

            if (animated) {
                int32_t start_y = LOGO_CENTER_Y;
                int32_t start_scale = LOGO_CENTER_SCALE;

                lv_anim_t a_y;
                lv_anim_init(&a_y);
                lv_anim_set_var(&a_y, audi_logo_img);
                lv_anim_set_values(&a_y, start_y, LOGO_TOP_Y);
                lv_anim_set_duration(&a_y, LOGO_ANIM_TIME_MS);
                lv_anim_set_path_cb(&a_y, lv_anim_path_ease_out);
                lv_anim_set_exec_cb(&a_y, logo_y_anim_cb);
                lv_anim_start(&a_y);

                lv_anim_t a_s;
                lv_anim_init(&a_s);
                lv_anim_set_var(&a_s, audi_logo_img);
                lv_anim_set_values(&a_s, start_scale, LOGO_TOP_SCALE);
                lv_anim_set_duration(&a_s, LOGO_ANIM_TIME_MS);
                lv_anim_set_path_cb(&a_s, lv_anim_path_ease_out);
                lv_anim_set_exec_cb(&a_s, logo_scale_anim_cb);
                lv_anim_start(&a_s);
            } else {
                lv_obj_set_y(audi_logo_img, LOGO_TOP_Y);
                lv_image_set_scale(audi_logo_img, LOGO_TOP_SCALE);
                if (audi_text_img) {
                    lv_obj_set_y(audi_text_img, LOGO_TOP_Y);
                    lv_image_set_scale(audi_text_img, LOGO_TOP_SCALE);
                }
            }
        }
    }
}

static void apply_theme_settings_locked(void)
{
    lv_color_t col = get_theme_color();
    if (gear_img) {
        lv_obj_set_style_image_recolor(gear_img, col, 0);
        lv_obj_set_style_image_recolor_opa(gear_img, LV_OPA_COVER, 0);
        lv_image_set_scale(gear_img, get_gear_scale_val(app_cfg.gear_size));
    }
    if (audi_text_img) {
        lv_obj_set_style_image_recolor(audi_text_img, col, 0);
        lv_obj_set_style_image_recolor_opa(audi_text_img, LV_OPA_COVER, 0);
    }
    update_gear_display(live_gear, false);
}

/* =========================================================================
   6. SERWER HTTP, CAPTIVE PORTAL I OTA
   ========================================================================= */

static httpd_handle_t http_server = NULL;
static bool wifi_ap_running = false;
static TaskHandle_t dns_task_handle = NULL;
static int dns_socket = -1;

static esp_err_t get_index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t get_status_handler(httpd_req_t *req)
{
    const esp_partition_t *running_part = esp_ota_get_running_partition();
    const esp_partition_t *next_part = esp_ota_get_next_update_partition(NULL);
    const esp_app_desc_t *app_desc = esp_app_get_description();

    char json[448];
    snprintf(json, sizeof(json),
        "{\"gear\":\"%s\",\"fps\":%lu,\"x\":%.2f,\"y\":%.2f,\"a\":%.2f,\"g\":%.0f,\"theme\":%d,\"color\":\"%06lX\",\"logo\":%d,\"gear_size\":%d,\"brightness\":%d,"
        "\"ota_part\":\"%s\",\"ota_next\":\"%s\",\"build_date\":\"%s %s\"}",
        gear_names[live_gear],
        (unsigned long)current_fps,
        live_x, live_y, live_a, live_g,
        app_cfg.theme,
        (unsigned long)(app_cfg.custom_color & 0xFFFFFF),
        app_cfg.show_logo ? 1 : 0,
        app_cfg.gear_size,
        app_cfg.brightness,
        running_part ? running_part->label : "factory",
        next_part ? next_part->label : "brak",
        app_desc ? app_desc->date : "",
        app_desc ? app_desc->time : "");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t get_logo_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");
    httpd_resp_send(req, (const char *)audi_logo_png_bytes, audi_logo_png_len);
    return ESP_OK;
}

static esp_err_t post_settings_handler(httpd_req_t *req)
{
    char content[256];
    int recv_len = httpd_req_recv(req, content, sizeof(content) - 1);
    if (recv_len <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    content[recv_len] = '\0';

    char *p_theme = strstr(content, "\"theme\":");
    if (p_theme) app_cfg.theme = atoi(p_theme + 8);

    char *p_color = strstr(content, "\"color\":");
    if (p_color) {
        char *q1 = strchr(p_color, ':');
        if (q1) {
            char *q2 = strchr(q1, '\"');
            if (q2) {
                char *q3 = strchr(q2 + 1, '\"');
                if (q3) {
                    char col_hex[16] = {0};
                    int len = q3 - q2 - 1;
                    if (len > 0 && len < (int)sizeof(col_hex)) {
                        memcpy(col_hex, q2 + 1, len);
                        app_cfg.custom_color = strtoul(col_hex, NULL, 16);
                    }
                }
            }
        }
    }

    char *p_logo = strstr(content, "\"logo\":");
    if (p_logo) app_cfg.show_logo = (atoi(p_logo + 7) != 0);

    char *p_size = strstr(content, "\"gear_size\":");
    if (p_size) {
        int sz = atoi(p_size + 12);
        if (sz <= 3) {
            if (sz == 0) sz = 100;
            else if (sz == 1) sz = 130;
            else if (sz == 2) sz = 160;
            else if (sz == 3) sz = 200;
        }
        if (sz >= 70 && sz <= 250) app_cfg.gear_size = sz;
    }

    char *p_bright = strstr(content, "\"brightness\":");
    if (p_bright) {
        int br = atoi(p_bright + 13);
        if (br >= 10 && br <= 100) {
            app_cfg.brightness = br;
            apply_brightness();
        }
    }

    if (p_theme || p_color || p_logo || p_size) {
        if (example_lvgl_lock(100)) {
            apply_theme_settings_locked();
            example_lvgl_unlock();
        }
    }
    save_config_to_spiffs();

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static void ota_restart_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Restart za 2 sekundy po pomyslnym wgraniu OTA...");
    vTaskDelay(pdMS_TO_TICKS(2000));
    esp_restart();
}

static esp_err_t post_ota_handler(httpd_req_t *req)
{
    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    const esp_partition_t *running_partition = esp_ota_get_running_partition();

    ESP_LOGI(TAG, "Start OTA. Aktualna partycja: %s", running_partition ? running_partition->label : "nieznana");

    if (update_partition == NULL) {
        ESP_LOGE(TAG, "Brak partycji docelowej OTA");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Brak partycji OTA");
        return ESP_FAIL;
    }

    int total_len = req->content_len;
    if (total_len <= 0 || total_len > (int)update_partition->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nieprawidlowy rozmiar obrazu");
        return ESP_FAIL;
    }

    char *ota_buf = malloc(2048);
    if (!ota_buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Brak RAM na bufor OTA");
        return ESP_FAIL;
    }

    int remaining = total_len;
    bool is_first_chunk = true;
    esp_err_t err = ESP_OK;

    while (remaining > 0) {
        int to_read = (remaining < 2048) ? remaining : 2048;
        int recv_len = httpd_req_recv(req, ota_buf, to_read);
        if (recv_len <= 0) {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT) continue;
            if (ota_handle != 0) esp_ota_abort(ota_handle);
            free(ota_buf);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Blad transmisji");
            return ESP_FAIL;
        }

        if (is_first_chunk) {
            is_first_chunk = false;
            if ((uint8_t)ota_buf[0] != 0xE9) {
                if (ota_handle != 0) esp_ota_abort(ota_handle);
                free(ota_buf);
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Plik nie jest binarka ESP32");
                return ESP_FAIL;
            }
            err = esp_ota_begin(update_partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
            if (err != ESP_OK) {
                free(ota_buf);
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Blad init OTA");
                return ESP_FAIL;
            }
        }

        err = esp_ota_write(ota_handle, (const void *)ota_buf, recv_len);
        if (err != ESP_OK) {
            esp_ota_abort(ota_handle);
            free(ota_buf);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Blad zapisu Flash");
            return ESP_FAIL;
        }
        remaining -= recv_len;
    }

    free(ota_buf);
    if (esp_ota_end(ota_handle) != ESP_OK || esp_ota_set_boot_partition(update_partition) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Blad zatwierdzania OTA");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA zakonczone sukcesem! Aktywna partycja: %s", update_partition->label);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\",\"msg\":\"OTA success\"}", HTTPD_RESP_USE_STRLEN);

    xTaskCreate(ota_restart_task, "ota_restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

// Captive Portal Handlers
static esp_err_t favicon_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t captive_redirect_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t http_404_error_handler(httpd_req_t *req, httpd_err_code_t err)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static void dns_server_task(void *pvParameters)
{
    struct sockaddr_in client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    uint8_t rx_buffer[128];
    uint8_t tx_buffer[160];

    struct sockaddr_in server_addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(53)
    };

    dns_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (dns_socket < 0) {
        dns_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    if (bind(dns_socket, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        close(dns_socket);
        dns_socket = -1;
        dns_task_handle = NULL;
        vTaskDelete(NULL);
        return;
    }

    while (1) {
        int len = recvfrom(dns_socket, rx_buffer, sizeof(rx_buffer), 0,
                           (struct sockaddr *)&client_addr, &client_addr_len);
        if (len < 12) {
            if (len < 0) break;
            continue;
        }

        tx_buffer[0] = rx_buffer[0];
        tx_buffer[1] = rx_buffer[1];
        tx_buffer[2] = 0x81;
        tx_buffer[3] = 0x80;
        tx_buffer[4] = 0x00;
        tx_buffer[5] = 0x01;
        tx_buffer[6] = 0x00;
        tx_buffer[7] = 0x01;
        tx_buffer[8] = 0x00;
        tx_buffer[9] = 0x00;
        tx_buffer[10] = 0x00;
        tx_buffer[11] = 0x00;

        int tx_len = 12;
        int q_len = len - 12;
        if (q_len > 80) q_len = 80;
        memcpy(&tx_buffer[tx_len], &rx_buffer[12], q_len);
        tx_len += q_len;

        tx_buffer[tx_len++] = 0xC0;
        tx_buffer[tx_len++] = 0x0C;
        tx_buffer[tx_len++] = 0x00;
        tx_buffer[tx_len++] = 0x01;
        tx_buffer[tx_len++] = 0x00;
        tx_buffer[tx_len++] = 0x01;
        tx_buffer[tx_len++] = 0x00;
        tx_buffer[tx_len++] = 0x00;
        tx_buffer[tx_len++] = 0x00;
        tx_buffer[tx_len++] = 0x3C;
        tx_buffer[tx_len++] = 0x00;
        tx_buffer[tx_len++] = 0x04;
        tx_buffer[tx_len++] = 192;
        tx_buffer[tx_len++] = 168;
        tx_buffer[tx_len++] = 4;
        tx_buffer[tx_len++] = 1;

        sendto(dns_socket, tx_buffer, tx_len, 0, (struct sockaddr *)&client_addr, client_addr_len);
    }

    if (dns_socket >= 0) {
        close(dns_socket);
        dns_socket = -1;
    }
    dns_task_handle = NULL;
    vTaskDelete(NULL);
}

static void start_dns_server(void)
{
    if (dns_task_handle == NULL) {
        xTaskCreate(dns_server_task, "dns_server", 3072, NULL, 3, &dns_task_handle);
    }
}

static void stop_dns_server(void)
{
    if (dns_socket >= 0) {
        int s = dns_socket;
        dns_socket = -1;
        shutdown(s, SHUT_RDWR);
        close(s);
    }
    if (dns_task_handle != NULL) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (dns_task_handle != NULL) {
            vTaskDelete(dns_task_handle);
            dns_task_handle = NULL;
        }
    }
}

static void start_web_server(void)
{
    if (http_server != NULL) return;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.ctrl_port = 32768;
    config.stack_size = 8192;
    config.max_uri_handlers = 16;
    config.max_req_hdr_len = 2048;
    config.max_uri_len = 1024;
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 15;
    config.lru_purge_enable = true;

    if (httpd_start(&http_server, &config) == ESP_OK) {
        httpd_uri_t uri_index = { .uri = "/", .method = HTTP_GET, .handler = get_index_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_index);

        httpd_uri_t uri_status = { .uri = "/api/status", .method = HTTP_GET, .handler = get_status_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_status);

        httpd_uri_t uri_settings = { .uri = "/api/settings", .method = HTTP_POST, .handler = post_settings_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_settings);

        httpd_uri_t uri_ota = { .uri = "/api/ota", .method = HTTP_POST, .handler = post_ota_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_ota);

        httpd_uri_t uri_logo = { .uri = "/logo.png", .method = HTTP_GET, .handler = get_logo_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_logo);

        httpd_uri_t uri_fav = { .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_fav);

        httpd_uri_t uri_p1 = { .uri = "/generate_204", .method = HTTP_GET, .handler = captive_redirect_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_p1);
        httpd_uri_t uri_p2 = { .uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = captive_redirect_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_p2);
        httpd_uri_t uri_p3 = { .uri = "/connecttest.txt", .method = HTTP_GET, .handler = captive_redirect_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_p3);
        httpd_uri_t uri_p4 = { .uri = "/redirect", .method = HTTP_GET, .handler = captive_redirect_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_p4);
        httpd_uri_t uri_p5 = { .uri = "/gen_204", .method = HTTP_GET, .handler = captive_redirect_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_p5);
        httpd_uri_t uri_p6 = { .uri = "/ncsi.txt", .method = HTTP_GET, .handler = captive_redirect_handler, .user_ctx = NULL };
        httpd_register_uri_handler(http_server, &uri_p6);

        httpd_register_err_handler(http_server, HTTPD_404_NOT_FOUND, http_404_error_handler);
        ESP_LOGI(TAG, "Serwer HTTP i Captive Portal aktywny na porcie 80");
    }
}

static void stop_web_server(void)
{
    if (http_server) {
        httpd_stop(http_server);
        http_server = NULL;
    }
}

static bool wifi_stack_initialized = false;

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t* event = (wifi_event_ap_staconnected_t*) event_data;
        ESP_LOGI(TAG, "Urzadzenie polaczone: " MACSTR ", AID=%d", MAC2STR(event->mac), event->aid);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t* event = (wifi_event_ap_stadisconnected_t*) event_data;
        ESP_LOGW(TAG, "Urzadzenie rozlaczone: " MACSTR ", AID=%d, powod=%d", MAC2STR(event->mac), event->aid, event->reason);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_AP_STAIPASSIGNED) {
        ip_event_ap_staipassigned_t* event = (ip_event_ap_staipassigned_t*) event_data;
        ESP_LOGI(TAG, "Przydzielono IP urzadzeniu: " IPSTR, IP2STR(&event->ip));
    }
}

static void init_wifi_early(void)
{
    if (wifi_stack_initialized) return;

    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t w_cfg = WIFI_INIT_CONFIG_DEFAULT();
    w_cfg.static_rx_buf_num = 4;
    w_cfg.dynamic_rx_buf_num = 16;
    w_cfg.dynamic_tx_buf_num = 16;
    w_cfg.mgmt_sbuf_num = 16;
    w_cfg.ampdu_rx_enable = 0;
    w_cfg.ampdu_tx_enable = 0;
    w_cfg.amsdu_tx_enable = 0;

    esp_err_t err = esp_wifi_init(&w_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return;
    }

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, &wifi_event_handler, NULL, NULL);

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = "TomcykShifter",
            .ssid_len = strlen("TomcykShifter"),
            .channel = 1,
            .password = "TomekToKozak",
            .max_connection = 4,
            .authmode = WIFI_AUTH_WPA2_PSK,
            .pmf_cfg = {
                .capable = false,
                .required = false,
            },
        },
    };
    esp_wifi_set_mode(WIFI_MODE_AP);
    esp_wifi_set_config(WIFI_IF_AP, &wifi_config);
    esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
    esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW20);
    wifi_stack_initialized = true;
    ESP_LOGI(TAG, "Sterownik Wi-Fi zainicjalizowany wstepnie (WPA2-PSK, 802.11b/g/n)");
}

static esp_err_t start_wifi_ap(void)
{
    if (!wifi_stack_initialized) init_wifi_early();
    esp_err_t err = esp_wifi_start();
    if (err == ESP_OK) {
        esp_wifi_set_protocol(WIFI_IF_AP, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G | WIFI_PROTOCOL_11N);
        esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW20);
        start_web_server();
        start_dns_server();
        ESP_LOGI(TAG, "Wi-Fi SoftAP 'TomcykShifter' aktywne (192.168.4.1)");
    }
    return err;
}

static void stop_wifi_ap(void)
{
    stop_dns_server();
    stop_web_server();
    esp_wifi_stop();
    ESP_LOGI(TAG, "Wi-Fi SoftAP zatrzymane");
}

static void wifi_toggle_ap(void)
{
    if (!wifi_ap_running) {
        if (start_wifi_ap() == ESP_OK) {
            wifi_ap_running = true;
            if (wifi_btn && wifi_btn_lbl && example_lvgl_lock(100)) {
                lv_label_set_text(wifi_btn_lbl, "WI-FI: WLACZONE");
                lv_obj_set_style_bg_color(wifi_btn, lv_color_hex(0x059669), 0);
                if (wifi_info_lbl) {
                    lv_label_set_text(wifi_info_lbl, "SSID: TomcykShifter | 192.168.4.1\nHaslo: TomekToKozak");
                    lv_obj_remove_flag(wifi_info_lbl, LV_OBJ_FLAG_HIDDEN);
                }
                example_lvgl_unlock();
            }
        }
    } else {
        stop_wifi_ap();
        wifi_ap_running = false;
        if (wifi_btn && wifi_btn_lbl && example_lvgl_lock(100)) {
            lv_label_set_text(wifi_btn_lbl, "WI-FI: WLACZ");
            lv_obj_set_style_bg_color(wifi_btn, lv_color_hex(0x2A2A2A), 0);
            if (wifi_info_lbl) {
                lv_obj_add_flag(wifi_info_lbl, LV_OBJ_FLAG_HIDDEN);
            }
            example_lvgl_unlock();
        }
    }
}

static void wifi_btn_event_cb(lv_event_t *e)
{
    wifi_toggle_ap();
}

/* =========================================================================
   7. KREATOR KALIBRACJI BIEGOW
   ========================================================================= */

static void start_gear_calibration(void)
{
    calib_step = 0;
    calib_tap_trigger = false;
    app_mode = MODE_CALIBRATION;
    if (example_lvgl_lock(100)) {
        if (calib_overlay) {
            lv_obj_remove_flag(calib_overlay, LV_OBJ_FLAG_HIDDEN);
            if (calib_confirm_btn) lv_obj_remove_flag(calib_confirm_btn, LV_OBJ_FLAG_HIDDEN);
            if (calib_cancel_btn) lv_obj_remove_flag(calib_cancel_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(calib_overlay);
        }
        example_lvgl_unlock();
    }
    ESP_LOGI(TAG, "Rozpoczeto kalibracje biegow");
}

static void cancel_gear_calibration(void)
{
    if (example_lvgl_lock(100)) {
        if (calib_overlay) {
            lv_obj_add_flag(calib_overlay, LV_OBJ_FLAG_HIDDEN);
        }
        example_lvgl_unlock();
    }
    app_mode = MODE_NORMAL;
    ESP_LOGI(TAG, "Anulowano kalibracje biegow");
}

static void calib_btn_event_cb(lv_event_t *e)
{
    if (app_mode == MODE_NORMAL) start_gear_calibration();
}

static void calib_confirm_event_cb(lv_event_t *e)
{
    if (app_mode == MODE_CALIBRATION) calib_tap_trigger = true;
}

static void calib_cancel_event_cb(lv_event_t *e)
{
    cancel_gear_calibration();
}

/* =========================================================================
   8. STEROWNIK AKCELEROMETRU I ZYROSKOPU QMI8658
   ========================================================================= */

static esp_err_t qmi8658_init_sensor(void)
{
    uint8_t addrs[] = {QMI8658_ADDR_PRIMARY, QMI8658_ADDR_SECONDARY};
    for (int i = 0; i < 2; i++) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addrs[i],
            .scl_speed_hz = 300000,
        };
        if (imu_dev_handle != NULL) {
            i2c_master_bus_rm_device(imu_dev_handle);
            imu_dev_handle = NULL;
        }
        esp_err_t err = i2c_master_bus_add_device(user_i2c_port0_handle, &dev_cfg, &imu_dev_handle);
        if (err != ESP_OK) continue;

        uint8_t who = 0;
        err = i2c_read_buff(imu_dev_handle, QMI8658_REG_WHO_AM_I, &who, 1);
        if (err == ESP_OK && who == 0x05) {
            ESP_LOGI(TAG, "QMI8658 znaleziony pod adresem 0x%02X", addrs[i]);

            uint8_t ctrl1 = 0x60; // Auto-inkrementacja adresu rejestrow
            i2c_writr_buff(imu_dev_handle, QMI8658_REG_CTRL1, &ctrl1, 1);

            uint8_t ctrl2 = 0x23; // Akcelerometr: +/-8g, 1000Hz
            i2c_writr_buff(imu_dev_handle, QMI8658_REG_CTRL2, &ctrl2, 1);

            uint8_t ctrl3 = 0x43; // Zyroskop: +/-512dps, 1000Hz
            i2c_writr_buff(imu_dev_handle, QMI8658_REG_CTRL3, &ctrl3, 1);

            uint8_t ctrl7 = 0x03; // Wlaczenie akcelerometru i zyroskopu
            i2c_writr_buff(imu_dev_handle, QMI8658_REG_CTRL7, &ctrl7, 1);

            vTaskDelay(pdMS_TO_TICKS(20));
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "Nie znaleziono czujnika QMI8658!");
    return ESP_FAIL;
}

static esp_err_t qmi8658_get_motion(float *ax, float *ay, float *az, float *gx, float *gy, float *gz)
{
    if (!imu_dev_handle) return ESP_ERR_INVALID_STATE;
    uint8_t raw[12];
    esp_err_t err = i2c_read_buff(imu_dev_handle, QMI8658_REG_AX_L, raw, 12);
    if (err != ESP_OK) return err;

    int16_t rx = (int16_t)(raw[0] | (raw[1] << 8));
    int16_t ry = (int16_t)(raw[2] | (raw[3] << 8));
    int16_t rz = (int16_t)(raw[4] | (raw[5] << 8));

    int16_t grx = (int16_t)(raw[6] | (raw[7] << 8));
    int16_t gry = (int16_t)(raw[8] | (raw[9] << 8));
    int16_t grz = (int16_t)(raw[10] | (raw[11] << 8));

    *ax = (float)rx / 4096.0f; // +/-8g (4096 LSB/g)
    *ay = (float)ry / 4096.0f;
    *az = (float)rz / 4096.0f;

    *gx = (float)grx / 64.0f;  // +/-512 dps (64 LSB/dps)
    *gy = (float)gry / 64.0f;
    *gz = (float)grz / 64.0f;

    return ESP_OK;
}

/* =========================================================================
   9. STEROWNIK WYSWIETLACZA SH8601 (QSPI 40 MHz) I LVGL
   ========================================================================= */

static const sh8601_lcd_init_cmd_t lcd_init_cmds[] = 
{
    {0x11, (uint8_t []){0x00}, 0, 80},   // Sleep Out
    {0xC4, (uint8_t []){0x80}, 1, 0},
    {0x53, (uint8_t []){0x20}, 1, 1},    // Control Display
    {0x63, (uint8_t []){0xFF}, 1, 1},
    {0x35, (uint8_t []){0x00}, 0, 0},    // TE (Tearing Effect Line) ON
    {0x51, (uint8_t []){0x00}, 1, 1},
    {0x29, (uint8_t []){0x00}, 0, 10},   // Display ON
    {0x51, (uint8_t []){0xFF}, 1, 0},   // Jasnosc 100%
};

static bool example_notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{
    BaseType_t high_task_awoken = pdFALSE;
    xSemaphoreGiveFromISR(flush_done_semaphore, &high_task_awoken);
    return high_task_awoken == pdTRUE;
}

static volatile uint32_t frame_count = 0;
static int64_t last_fps_time = 0;

static void example_lvgl_flush_cb(lv_display_t * disp, const lv_area_t * area, uint8_t * color_p)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t)lv_display_get_user_data(disp);

    if (lv_display_flush_is_last(disp)) {
        frame_count++;
        int64_t now = esp_timer_get_time();
        if (now - last_fps_time >= 1000000) {
            current_fps = (uint32_t)((frame_count * 1000000ULL) / (now - last_fps_time));
            frame_count = 0;
            last_fps_time = now;
        }
    }

    esp_lcd_panel_draw_bitmap(panel_handle, area->x1, area->y1, area->x2 + 1, area->y2 + 1, color_p);
}

static void lvgl_flush_wait_cb(lv_display_t * disp)
{
    xSemaphoreTake(flush_done_semaphore, portMAX_DELAY);
}

// Wyrownanie do 2 pikseli (wymog kontrolera SH8601)
static void example_lvgl_rounder_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    uint16_t x1 = area->x1;
    uint16_t x2 = area->x2;
    uint16_t y1 = area->y1;
    uint16_t y2 = area->y2;

    area->x1 = (x1 >> 1) << 1;
    area->y1 = (y1 >> 1) << 1;
    area->x2 = ((x2 >> 1) << 1) + 1;
    area->y2 = ((y2 >> 1) << 1) + 1;
}

static void TouchInputReadCallback(lv_indev_t * indev, lv_indev_data_t *indevData)
{
    uint16_t tp_x, tp_y;
    uint8_t win = touch_read_coords(&tp_x, &tp_y);
    if (win) {
        if (tp_x > EXAMPLE_LCD_H_RES) tp_x = EXAMPLE_LCD_H_RES;
        if (tp_y > EXAMPLE_LCD_V_RES) tp_y = EXAMPLE_LCD_V_RES;
        indevData->point.x = tp_x;
        indevData->point.y = tp_y;
        indevData->state = LV_INDEV_STATE_PRESSED;
    } else {
        indevData->state = LV_INDEV_STATE_RELEASED;
    }
}

static void example_increase_lvgl_tick(void *arg)
{
    lv_tick_inc(LVGL_TICK_PERIOD_MS);
}

static void example_lvgl_port_task(void *arg)
{
    lvgl_task_handle = xTaskGetCurrentTaskHandle();
    uint32_t task_delay_ms = LVGL_TASK_MAX_DELAY_MS;
    for (;;) {
        if (xSemaphoreTake(lvgl_mux, portMAX_DELAY) == pdTRUE) {
            task_delay_ms = lv_timer_handler();
            xSemaphoreGive(lvgl_mux);
        }
        if (task_delay_ms > LVGL_TASK_MAX_DELAY_MS) task_delay_ms = LVGL_TASK_MAX_DELAY_MS;
        else if (task_delay_ms < LVGL_TASK_MIN_DELAY_MS) task_delay_ms = LVGL_TASK_MIN_DELAY_MS;
        vTaskDelay(pdMS_TO_TICKS(task_delay_ms));
    }
}

/* =========================================================================
   10. GLOWNE ZADANIE ANALIZY BIEGOW (GEAR SHIFTER TASK)
   ========================================================================= */

static void gear_shifter_task(void *arg)
{
    qmi8658_init_sensor();

    #define GEAR_DEBOUNCE_ACTIVE   5   // 5 * 30ms = 150ms szybkie potwierdzenie biegu 1..5, R
    #define GEAR_DEBOUNCE_NEUTRAL  15  // 15 * 30ms = 450ms eliminacja migniecia N podczas szybkiej zmiany

    float filt_x = 0.0f;
    float filt_y = 0.0f;
    int candidate_gear = GEAR_N;
    int candidate_count = 0;
    int active_gear = GEAR_N;
    int prev_display_gear = -1;
    app_mode_t prev_mode = (app_mode_t)-1;
    int prev_calib_step = -1;
    uint32_t telemetry_tick = 0;

    for (;;) {
        float ax = 0.0f, ay = 0.0f, az = 0.0f;
        float gx = 0.0f, gy = 0.0f, gz = 0.0f;

        if (qmi8658_get_motion(&ax, &ay, &az, &gx, &gy, &gz) == ESP_OK) {
            float a_mag = sqrtf(ax * ax + ay * ay + az * az);
            float g_rate = sqrtf(gx * gx + gy * gy + gz * gz);

            float raw_x = ax;
            float raw_y = ay;
#if TILT_SWAP_XY
            float tmp = raw_x; raw_x = raw_y; raw_y = tmp;
#endif
            raw_x *= TILT_INVERT_X;
            raw_y *= TILT_INVERT_Y;

            // Adaptacyjny filtr przeciwdrganiowy
            float alpha = 0.22f;
            if (active_gear != GEAR_N && g_rate < 16.0f) {
                // Spoczynek w biegu: mocne tlumienie wibracji silnika i zawieszenia
                alpha = 0.08f;
            } else if (g_rate > 25.0f) {
                // Szybki ruch reka: natychmiastowe przejscie
                alpha = 0.32f;
            }

            if (fabsf(a_mag - 1.0f) > 0.28f) {
                // Silne przeciazenie pionowe (dziura w drodze, prog zwalniajacy): ignoruj szum
                alpha = 0.02f;
            }

            filt_x = filt_x * (1.0f - alpha) + raw_x * alpha;
            filt_y = filt_y * (1.0f - alpha) + raw_y * alpha;

            live_gear = active_gear;
            live_x = filt_x;
            live_y = filt_y;
            live_a = a_mag;
            live_g = g_rate;

            if (app_mode == MODE_CALIBRATION) {
                // Tryb kalibracji
                if (calib_tap_trigger) {
                    calib_tap_trigger = false;

                    if (example_lvgl_lock(50)) {
                        lv_label_set_text(calib_hint_lbl, "Zapisywanie pozycji...");
                        example_lvgl_unlock();
                    }

                    float sum_x = 0.0f, sum_y = 0.0f;
                    int count = 0;
                    for (int i = 0; i < 15; i++) {
                        float tax = 0, tay = 0, taz = 0, tgx = 0, tgy = 0, tgz = 0;
                        if (qmi8658_get_motion(&tax, &tay, &taz, &tgx, &tgy, &tgz) == ESP_OK) {
                            float rx = tax, ry = tay;
#if TILT_SWAP_XY
                            float t = rx; rx = ry; ry = t;
#endif
                            sum_x += rx * TILT_INVERT_X;
                            sum_y += ry * TILT_INVERT_Y;
                            count++;
                        }
                        vTaskDelay(pdMS_TO_TICKS(15));
                    }
                    if (count > 0 && calib_step < GEAR_COUNT) {
                        gear_points[calib_step].x = sum_x / (float)count;
                        gear_points[calib_step].y = sum_y / (float)count;
                        ESP_LOGI(TAG, "Bieg %s skalibrowany: X=%+.3f, Y=%+.3f",
                                 gear_names[calib_step], gear_points[calib_step].x, gear_points[calib_step].y);
                    }

                    calib_step++;
                    if (calib_step >= GEAR_COUNT) {
                        save_calib_to_nvs();

                        if (example_lvgl_lock(100)) {
                            lv_label_set_text(calib_title_lbl, "SUKCES!");
                            lv_label_set_text(calib_gear_lbl, "OK");
                            lv_obj_align(calib_gear_lbl, LV_ALIGN_CENTER, 0, -45);
                            lv_label_set_text(calib_hint_lbl, "Wszystkie biegi zapisane!");
                            lv_obj_align(calib_hint_lbl, LV_ALIGN_CENTER, 0, 22);
                            if (calib_confirm_btn) lv_obj_add_flag(calib_confirm_btn, LV_OBJ_FLAG_HIDDEN);
                            if (calib_cancel_btn) lv_obj_add_flag(calib_cancel_btn, LV_OBJ_FLAG_HIDDEN);
                            example_lvgl_unlock();
                        }
                        vTaskDelay(pdMS_TO_TICKS(1500));

                        if (example_lvgl_lock(100)) {
                            lv_obj_add_flag(calib_overlay, LV_OBJ_FLAG_HIDDEN);
                            if (calib_confirm_btn) lv_obj_remove_flag(calib_confirm_btn, LV_OBJ_FLAG_HIDDEN);
                            if (calib_cancel_btn) lv_obj_remove_flag(calib_cancel_btn, LV_OBJ_FLAG_HIDDEN);
                            lv_tileview_set_tile(tv, tile_main, LV_ANIM_OFF);
                            example_lvgl_unlock();
                        }
                        app_mode = MODE_NORMAL;
                        prev_display_gear = -1;
                    } else {
                        vTaskDelay(pdMS_TO_TICKS(300));
                        calib_tap_trigger = false;
                    }
                }

                if (app_mode == MODE_CALIBRATION && calib_step < GEAR_COUNT && example_lvgl_lock(50)) {
                    if (prev_mode != MODE_CALIBRATION || prev_calib_step != calib_step) {
                        char title_buf[32];
                        snprintf(title_buf, sizeof(title_buf), "KALIBRACJA [%d/%d]", calib_step + 1, GEAR_COUNT);
                        lv_label_set_text(calib_title_lbl, title_buf);
                        lv_obj_align(calib_title_lbl, LV_ALIGN_TOP_MID, 0, 48);

                        lv_label_set_text(calib_gear_lbl, gear_names[calib_step]);
                        lv_obj_align(calib_gear_lbl, LV_ALIGN_CENTER, 0, -45);

                        char hint_buf[48];
                        snprintf(hint_buf, sizeof(hint_buf), "Wbij bieg [%s] i kliknij:", gear_names[calib_step]);
                        lv_label_set_text(calib_hint_lbl, hint_buf);
                        lv_obj_align(calib_hint_lbl, LV_ALIGN_CENTER, 0, 22);

                        prev_calib_step = calib_step;
                        prev_mode = MODE_CALIBRATION;
                    }

                    if (calib_debug_lbl) {
                        char cbuf[64];
                        snprintf(cbuf, sizeof(cbuf), "X: %+.2f  Y: %+.2f  |A|: %.2fg", filt_x, filt_y, a_mag);
                        lv_label_set_text(calib_debug_lbl, cbuf);
                        lv_obj_align(calib_debug_lbl, LV_ALIGN_BOTTOM_MID, 0, -25);
                    }
                    example_lvgl_unlock();
                }
            } else {
                // MODE_NORMAL: Kinematyka H-shiftera
                float y_neutral = gear_points[GEAR_N].y;
                float y_top = (gear_points[GEAR_1].y + gear_points[GEAR_3].y + gear_points[GEAR_5].y) / 3.0f;
                float y_bottom = (gear_points[GEAR_2].y + gear_points[GEAR_4].y + gear_points[GEAR_R].y) / 3.0f;

                bool top_is_positive = (y_top > y_neutral);
                float y_gate_exit_top = y_neutral + 0.45f * (y_top - y_neutral);
                float y_gate_exit_bottom = y_neutral + 0.45f * (y_bottom - y_neutral);

                bool in_top_gate = top_is_positive ? (filt_y > y_gate_exit_top) : (filt_y < y_gate_exit_top);
                bool in_bottom_gate = top_is_positive ? (filt_y < y_gate_exit_bottom) : (filt_y > y_gate_exit_bottom);

                int best_gear = GEAR_N;
                float min_dist_sq = 1e9f;

                for (int i = 0; i < GEAR_COUNT; i++) {
                    // Blokada mechaniczna bramki:
                    // Niemozliwy poziomy przeskok w tym samym rzedzie dopoki drazek nie cofnie sie ku neutralnemu
                    if (active_gear != GEAR_N && i != active_gear) {
                        if (is_bottom_row_gear(active_gear) && is_bottom_row_gear(i) && in_bottom_gate) {
                            continue;
                        }
                        if (is_top_row_gear(active_gear) && is_top_row_gear(i) && in_top_gate) {
                            continue;
                        }
                    }

                    float dx = filt_x - gear_points[i].x;
                    float dy = filt_y - gear_points[i].y;
                    float dist_sq = dx * dx + dy * dy;

                    // Histereza aktywnego biegu
                    if (i == active_gear) {
                        float h_bonus = 0.030f;
                        if (g_rate < 18.0f) h_bonus += 0.025f;
                        dist_sq -= h_bonus;
                    }

                    if (dist_sq < min_dist_sq) {
                        min_dist_sq = dist_sq;
                        best_gear = i;
                    }
                }

                if (best_gear == candidate_gear) {
                    candidate_count++;
                    int req_debounce = (candidate_gear == GEAR_N) ? GEAR_DEBOUNCE_NEUTRAL : GEAR_DEBOUNCE_ACTIVE;
                    if (candidate_count >= req_debounce) {
                        active_gear = candidate_gear;
                    }
                } else {
                    candidate_gear = best_gear;
                    candidate_count = 1;
                }

                if (example_lvgl_lock(50)) {
                    if (prev_mode != MODE_NORMAL) {
                        prev_mode = MODE_NORMAL;
                    }

                    if (active_gear != prev_display_gear) {
                        update_gear_display(active_gear, (prev_display_gear != -1));
                        prev_display_gear = active_gear;
                    }

                    telemetry_tick++;
                    if (debug_label && (tv && lv_tileview_get_tile_active(tv) == tile_settings) && (telemetry_tick % 5 == 0)) {
                        char dbuf[140];
                        snprintf(dbuf, sizeof(dbuf),
                            "FPS: %lu\nX: %+.2f   Y: %+.2f\n|A|: %.2fg   G: %.0f dps\nBieg: %s",
                            (unsigned long)current_fps, filt_x, filt_y, a_mag, g_rate, gear_names[active_gear]);
                        lv_label_set_text(debug_label, dbuf);
                        lv_obj_align(debug_label, LV_ALIGN_CENTER, 0, -75);
                    }
                    example_lvgl_unlock();
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

/* =========================================================================
   11. INICJALIZACJA GLOWNA (APP_MAIN)
   ========================================================================= */

void app_main(void)
{
    // 1. Pamiac NVS
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    load_calib_from_nvs();

    // 2. Wczesna rezerwacja struktur Wi-Fi zanim RAM ulegnie fragmentacji
    init_wifi_early();

    flush_done_semaphore = xSemaphoreCreateBinary();
    assert(flush_done_semaphore);
    i2c_master_Init();

    // 3. Konfiguracja ekspandera TCA9554
    esp_io_expander_handle_t io_expander = NULL;
    esp_err_t exp_err = esp_io_expander_new_i2c_tca9554(user_i2c_port0_handle, EXIO_TCA9554_ADDR, &io_expander);
    if (exp_err == ESP_OK) {
        esp_io_expander_set_dir(io_expander, IO_EXPANDER_PIN_NUM_3, IO_EXPANDER_INPUT);
        esp_io_expander_set_dir(io_expander,
            IO_EXPANDER_PIN_NUM_0 | IO_EXPANDER_PIN_NUM_1 | IO_EXPANDER_PIN_NUM_2 |
            IO_EXPANDER_PIN_NUM_4 | IO_EXPANDER_PIN_NUM_5 | IO_EXPANDER_PIN_NUM_6 | IO_EXPANDER_PIN_NUM_7,
            IO_EXPANDER_OUTPUT);
        ESP_LOGI(TAG, "TCA9554 skonfigurowany (EXIO3 wejscie, pozostale wyjscia)");
    } else {
        ESP_LOGW(TAG, "TCA9554 nieodnaleziony: %s", esp_err_to_name(exp_err));
    }

    // 4. Inicjalizacja magistrali SPI dla ekranu AMOLED
    ESP_LOGI(TAG, "Inicjalizacja magistrali SPI...");
    spi_bus_config_t buscfg = {};
    buscfg.sclk_io_num = EXAMPLE_PIN_NUM_LCD_PCLK;  
    buscfg.data0_io_num = EXAMPLE_PIN_NUM_LCD_DATA0;            
    buscfg.data1_io_num = EXAMPLE_PIN_NUM_LCD_DATA1;             
    buscfg.data2_io_num = EXAMPLE_PIN_NUM_LCD_DATA2;
    buscfg.data3_io_num = EXAMPLE_PIN_NUM_LCD_DATA3;
    buscfg.max_transfer_sz = (EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES * LCD_BIT_PER_PIXEL / 8);
    buscfg.isr_cpu_id = ESP_INTR_CPU_AFFINITY_0;
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));  

    ESP_LOGI(TAG, "Instalacja panelu IO (QSPI @ 40 MHz)...");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {};
    io_config.cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS;              
    io_config.dc_gpio_num = -1;          
    io_config.spi_mode = 0;              
    io_config.pclk_hz = 40 * 1000 * 1000; // Stabilne 40 MHz eliminujace szum i zrywanie klatek
    io_config.trans_queue_depth = 10;    
    io_config.on_color_trans_done = example_notify_lvgl_flush_ready;  
    io_config.lcd_cmd_bits = 32;         
    io_config.lcd_param_bits = 8;        
    io_config.flags.quad_mode = true;

    sh8601_vendor_config_t vendor_config = {};
    vendor_config.flags.use_qspi_interface = 1;
    vendor_config.init_cmds = lcd_init_cmds;
    vendor_config.init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle));
    BrigPanelHandle = io_handle;

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {};
    panel_config.reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_config.bits_per_pixel = LCD_BIT_PER_PIXEL;
    panel_config.vendor_config = &vendor_config;
    
    ESP_LOGI(TAG, "Instalacja sterownika SH8601...");
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(io_handle, &panel_config, &panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_lcd_panel_set_gap(panel_handle, 0x06, 0x00));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    // 5. Inicjalizacja dotyku
    disp_touch_init();

    // 6. Inicjalizacja LVGL v9
    ESP_LOGI(TAG, "Inicjalizacja biblioteki LVGL v9...");
    lv_init();
    lv_display_t * disp = lv_display_create(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);
    lv_display_set_flush_cb(disp, example_lvgl_flush_cb);
    lv_display_set_flush_wait_cb(disp, lvgl_flush_wait_cb);
    lv_timer_set_period(lv_display_get_refr_timer(disp), 16); // 60 Hz (16 ms)
#if LV_USE_PERF_MONITOR
    lv_sysmon_hide_performance(disp);
    lv_sysmon_performance_pause(disp);
#endif
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_black(), 0);

    // Dynamiczny dobor bufora DMA pod katem dostepnego SRAM z podwojnym buforowaniem
    uint8_t *buf_1 = NULL;
    uint8_t *buf_2 = NULL;
    uint32_t alloc_buf_size = 0;
    int test_heights[] = {30, 25, 20};

    ESP_LOGI(TAG, "Pamiec przed alokacja: Free heap=%u, Max DMA block=%u",
             (unsigned int)esp_get_free_heap_size(),
             (unsigned int)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));

    for (int i = 0; i < (int)(sizeof(test_heights)/sizeof(test_heights[0])); i++) {
        int h = test_heights[i];
        uint32_t sz = EXAMPLE_LCD_H_RES * h * BYTES_PER_PIXEL;
        buf_1 = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_DMA);
        if (buf_1 != NULL) {
            alloc_buf_size = sz;
            buf_2 = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_DMA);
            ESP_LOGI(TAG, "Zaalokowano bufor: %d linii (%u B). Podwojne buforowanie: %s (buf_1=%p, buf_2=%p)",
                     h, (unsigned int)sz, buf_2 ? "TAK" : "NIE", buf_1, buf_2);
            break;
        }
    }
    assert(buf_1 != NULL);
    lv_display_set_buffers(disp, buf_1, buf_2, alloc_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_user_data(disp, panel_handle);
    lv_display_add_event_cb(disp, example_lvgl_rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    // Sterownik wskaznika dotykowego
    lv_indev_t *touch_indev = lv_indev_create();
    lv_indev_set_type(touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch_indev, TouchInputReadCallback);

    // Timer systemowy tickow LVGL
    esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &example_increase_lvgl_tick,
        .name = "lvgl_tick"
    };
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(lvgl_tick_timer, LVGL_TICK_PERIOD_MS * 1000));

    lvgl_mux = xSemaphoreCreateMutex();
    assert(lvgl_mux); 

    // SPIFFS i wczytanie motywow
    init_spiffs();
    load_config_from_spiffs();

    // Tworzenie interfejsu GUI (Tileview z 2 ekranami)
    if (example_lvgl_lock(-1)) {
        tv = lv_tileview_create(lv_screen_active());
        lv_obj_set_size(tv, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
        lv_obj_set_style_bg_color(tv, lv_color_black(), 0);
        lv_obj_set_scrollbar_mode(tv, LV_SCROLLBAR_MODE_OFF);

        // --- EKRAN 1: Glowny (Logo Audi + Bieg) ---
        tile_main = lv_tileview_add_tile(tv, 0, 0, LV_DIR_RIGHT);
        lv_obj_set_style_bg_color(tile_main, lv_color_black(), 0);
        lv_obj_set_scrollbar_mode(tile_main, LV_SCROLLBAR_MODE_OFF);

        // Logo Audi (RGB565 natywne 380x214: srebrne pierscienie)
        audi_logo_img = lv_image_create(tile_main);
        lv_image_set_src(audi_logo_img, &audi_logo_img_dsc);
        lv_image_set_pivot(audi_logo_img, 190, 107);
        lv_image_set_antialias(audi_logo_img, false);
        lv_obj_align(audi_logo_img, LV_ALIGN_CENTER, 0, LOGO_CENTER_Y);
        lv_image_set_scale(audi_logo_img, LOGO_CENTER_SCALE);

        // Napis "Audi" (A8 z dynamicznym kolorem motywu 380x214)
        audi_text_img = lv_image_create(tile_main);
        lv_image_set_src(audi_text_img, &audi_text_dsc);
        lv_image_set_pivot(audi_text_img, 190, 107);
        lv_image_set_antialias(audi_text_img, true);
        lv_obj_align(audi_text_img, LV_ALIGN_CENTER, 0, LOGO_CENTER_Y);
        lv_image_set_scale(audi_text_img, LOGO_CENTER_SCALE);
        lv_obj_set_style_image_recolor(audi_text_img, get_theme_color(), 0);
        lv_obj_set_style_image_recolor_opa(audi_text_img, LV_OPA_COVER, 0);

        // Dynamiczna grafika biegu (A8 z wygladzaniem antyaliasingowym)
        gear_img = lv_image_create(tile_main);
        lv_image_set_src(gear_img, &audi_gear_dsc[GEAR_N]);
        lv_image_set_scale(gear_img, get_gear_scale_val(app_cfg.gear_size));
        lv_image_set_antialias(gear_img, true);
        lv_obj_align(gear_img, LV_ALIGN_CENTER, 0, GEAR_CENTER_Y);
        lv_obj_add_flag(gear_img, LV_OBJ_FLAG_HIDDEN);

        // --- EKRAN 2: Ustawienia ---
        tile_settings = lv_tileview_add_tile(tv, 1, 0, LV_DIR_LEFT);
        lv_obj_set_style_bg_color(tile_settings, lv_color_black(), 0);
        lv_obj_set_scrollbar_mode(tile_settings, LV_SCROLLBAR_MODE_OFF);

        lv_obj_t *st_title = lv_label_create(tile_settings);
        lv_label_set_text(st_title, "USTAWIENIA");
        lv_obj_set_width(st_title, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(st_title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(st_title, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(st_title, lv_color_white(), 0);
        lv_obj_align(st_title, LV_ALIGN_TOP_MID, 0, 42);

        debug_label = lv_label_create(tile_settings);
        lv_label_set_text(debug_label, "Inicjalizacja telemetrii...");
        lv_obj_set_width(debug_label, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(debug_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(debug_label, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(debug_label, lv_palette_main(LV_PALETTE_GREY), 0);
        lv_obj_align(debug_label, LV_ALIGN_CENTER, 0, -75);

        // Przycisk kalibracji
        calib_btn = lv_button_create(tile_settings);
        lv_obj_set_size(calib_btn, 250, 48);
        lv_obj_align(calib_btn, LV_ALIGN_CENTER, 0, -10);
        lv_obj_set_style_bg_color(calib_btn, lv_color_hex(0x2A2A2A), 0);
        lv_obj_set_style_radius(calib_btn, 24, 0);
        lv_obj_add_event_cb(calib_btn, calib_btn_event_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *btn_lbl = lv_label_create(calib_btn);
        lv_label_set_text(btn_lbl, "KALIBRUJ BIEGI");
        lv_obj_set_style_text_font(btn_lbl, &lv_font_montserrat_16, 0);
        lv_obj_center(btn_lbl);

        // Przycisk Wi-Fi SoftAP
        wifi_btn = lv_button_create(tile_settings);
        lv_obj_set_size(wifi_btn, 250, 48);
        lv_obj_align(wifi_btn, LV_ALIGN_CENTER, 0, 52);
        lv_obj_set_style_bg_color(wifi_btn, lv_color_hex(0x2A2A2A), 0);
        lv_obj_set_style_radius(wifi_btn, 24, 0);
        lv_obj_add_event_cb(wifi_btn, wifi_btn_event_cb, LV_EVENT_CLICKED, NULL);

        wifi_btn_lbl = lv_label_create(wifi_btn);
        lv_label_set_text(wifi_btn_lbl, "WI-FI: WLACZ");
        lv_obj_set_style_text_font(wifi_btn_lbl, &lv_font_montserrat_16, 0);
        lv_obj_center(wifi_btn_lbl);

        wifi_info_lbl = lv_label_create(tile_settings);
        lv_label_set_text(wifi_info_lbl, "");
        lv_obj_set_width(wifi_info_lbl, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(wifi_info_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(wifi_info_lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(wifi_info_lbl, lv_palette_main(LV_PALETTE_GREEN), 0);
        lv_obj_align(wifi_info_lbl, LV_ALIGN_CENTER, 0, 108);
        lv_obj_add_flag(wifi_info_lbl, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *hint_swipe = lv_label_create(tile_settings);
        lv_label_set_text(hint_swipe, "> Przesun w prawo aby wrocic");
        lv_obj_set_width(hint_swipe, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(hint_swipe, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(hint_swipe, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(hint_swipe, lv_color_hex(0x555555), 0);
        lv_obj_align(hint_swipe, LV_ALIGN_BOTTOM_MID, 0, -28);

        // --- NAKLADKA KALIBRACJI (FULLSCREEN OVERLAY) ---
        calib_overlay = lv_obj_create(lv_screen_active());
        lv_obj_set_size(calib_overlay, EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
        lv_obj_set_style_bg_color(calib_overlay, lv_color_black(), 0);
        lv_obj_set_style_border_width(calib_overlay, 0, 0);
        lv_obj_set_scrollbar_mode(calib_overlay, LV_SCROLLBAR_MODE_OFF);
        lv_obj_remove_flag(calib_overlay, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(calib_overlay, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(calib_overlay, calib_confirm_event_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_add_flag(calib_overlay, LV_OBJ_FLAG_HIDDEN);

        calib_title_lbl = lv_label_create(calib_overlay);
        lv_label_set_text(calib_title_lbl, "KALIBRACJA");
        lv_obj_set_width(calib_title_lbl, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(calib_title_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(calib_title_lbl, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(calib_title_lbl, lv_palette_main(LV_PALETTE_AMBER), 0);
        lv_obj_align(calib_title_lbl, LV_ALIGN_TOP_MID, 0, 48);

        calib_gear_lbl = lv_label_create(calib_overlay);
        lv_label_set_text(calib_gear_lbl, "N");
        lv_obj_set_width(calib_gear_lbl, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(calib_gear_lbl, LV_TEXT_ALIGN_CENTER, 0);
#if LV_FONT_MONTSERRAT_48
        lv_obj_set_style_text_font(calib_gear_lbl, &lv_font_montserrat_48, 0);
#else
        lv_obj_set_style_text_font(calib_gear_lbl, &lv_font_montserrat_26, 0);
#endif
        lv_obj_set_style_text_color(calib_gear_lbl, lv_palette_main(LV_PALETTE_AMBER), 0);
        lv_obj_align(calib_gear_lbl, LV_ALIGN_CENTER, 0, -45);

        calib_hint_lbl = lv_label_create(calib_overlay);
        lv_label_set_text(calib_hint_lbl, "Wbij ten bieg i kliknij:");
        lv_obj_set_width(calib_hint_lbl, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(calib_hint_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(calib_hint_lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(calib_hint_lbl, lv_color_white(), 0);
        lv_obj_align(calib_hint_lbl, LV_ALIGN_CENTER, 0, 22);

        calib_confirm_btn = lv_button_create(calib_overlay);
        lv_obj_set_size(calib_confirm_btn, 220, 48);
        lv_obj_align(calib_confirm_btn, LV_ALIGN_CENTER, 0, 72);
        lv_obj_set_style_bg_color(calib_confirm_btn, lv_color_hex(0xD97706), 0);
        lv_obj_set_style_radius(calib_confirm_btn, 24, 0);
        lv_obj_add_event_cb(calib_confirm_btn, calib_confirm_event_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *conf_btn_lbl = lv_label_create(calib_confirm_btn);
        lv_label_set_text(conf_btn_lbl, "ZAPISZ BIEG");
        lv_obj_set_style_text_font(conf_btn_lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(conf_btn_lbl, lv_color_white(), 0);
        lv_obj_center(conf_btn_lbl);

        calib_cancel_btn = lv_button_create(calib_overlay);
        lv_obj_set_size(calib_cancel_btn, 130, 36);
        lv_obj_align(calib_cancel_btn, LV_ALIGN_CENTER, 0, 130);
        lv_obj_set_style_bg_color(calib_cancel_btn, lv_color_hex(0x2A2A2A), 0);
        lv_obj_set_style_radius(calib_cancel_btn, 18, 0);
        lv_obj_add_event_cb(calib_cancel_btn, calib_cancel_event_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *canc_btn_lbl = lv_label_create(calib_cancel_btn);
        lv_label_set_text(canc_btn_lbl, "ANULUJ");
        lv_obj_set_style_text_font(canc_btn_lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(canc_btn_lbl, lv_color_hex(0x888888), 0);
        lv_obj_center(canc_btn_lbl);

        calib_debug_lbl = lv_label_create(calib_overlay);
        lv_label_set_text(calib_debug_lbl, "");
        lv_obj_set_width(calib_debug_lbl, EXAMPLE_LCD_H_RES);
        lv_obj_set_style_text_align(calib_debug_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(calib_debug_lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(calib_debug_lbl, lv_palette_main(LV_PALETTE_GREY), 0);
        lv_obj_align(calib_debug_lbl, LV_ALIGN_BOTTOM_MID, 0, -25);

        // Ustawienie poczatkowego widoku
        update_gear_display(GEAR_N, false);

        example_lvgl_unlock();
    }

    // 7. Uruchomienie zadan FreeRTOS
    xTaskCreate(example_lvgl_port_task, "LVGL", LVGL_TASK_STACK_SIZE, NULL, LVGL_TASK_PRIORITY, NULL);
    xTaskCreate(gear_shifter_task, "gear_shifter", 4 * 1024, NULL, 4, NULL);

    ESP_LOGI(TAG, "System TomcykShifter uruchomiony pomyslnie!");
}
