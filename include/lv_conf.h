/* Minimal LVGL 8.4 config for Sprout. Anything not set here uses LVGL's defaults. */
#if 1
#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

/* 16-bit colour to match the ST7789. Byte swapping is done in the flush callback. */
#define LV_COLOR_DEPTH 16
#define LV_COLOR_16_SWAP 0

/* Let LVGL use the normal heap (malloc) instead of a fixed 48 KB static pool.
   Static RAM on the ESP32 is limited; the heap has far more room. */
#define LV_MEM_CUSTOM 1
#define LV_MEM_CUSTOM_INCLUDE <stdlib.h>
#define LV_MEM_CUSTOM_ALLOC malloc
#define LV_MEM_CUSTOM_FREE free
#define LV_MEM_CUSTOM_REALLOC realloc

/* Use Arduino's millis() as LVGL's clock */
#define LV_TICK_CUSTOM 1
#define LV_TICK_CUSTOM_INCLUDE "Arduino.h"
#define LV_TICK_CUSTOM_SYS_TIME_EXPR (millis())

#define LV_DISP_DEF_REFR_PERIOD 30
#define LV_INDEV_DEF_READ_PERIOD 30
#define LV_DPI_DEF 167

/* Built-in anti-aliased Montserrat fonts used by the layout */
#define LV_FONT_MONTSERRAT_10 1
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_18 1
#define LV_FONT_DEFAULT &lv_font_montserrat_12

/* We style every object ourselves, so skip the default theme's borders and padding */
#define LV_USE_THEME_DEFAULT 0
#define LV_USE_THEME_BASIC 0
#define LV_USE_THEME_MONO 0

#define LV_USE_CANVAS 1
#define LV_USE_LOG 0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR 0

#endif /* LV_CONF_H */
#endif
