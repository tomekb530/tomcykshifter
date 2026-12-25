/**
 * @file lv_conf.h
 * Konfiguracja renderera LVGL v9 dla platformy Waveshare AMOLED ESP32-C6
 */

#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

/* Wlaczenie renderera z automatyczna zamiana bajtow RGB565 (Big Endian dla magistrali SPI/QSPI) */
#define LV_DRAW_SW_SUPPORT_RGB565_SWAPPED 1

#endif /* LV_CONF_H */
