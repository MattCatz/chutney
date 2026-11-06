/* LVGL configuration for the Miyoo Mini Plus. Only what differs from
 * lv_conf_internal.h's defaults is set here. */

#ifndef LV_CONF_H
#define LV_CONF_H

/* lv_chutney_drm's pages are XRGB8888 */
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888

#define LV_USE_STDLIB_MALLOC  LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING  LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

#define LV_USE_OS LV_OS_PTHREAD

/* Cortex-A7 with NEON-VFPv4 */
#define LV_USE_DRAW_SW_ASM LV_DRAW_SW_ASM_NEON

#define LV_USE_LOG    1
#define LV_LOG_LEVEL  LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1

/* The display is lv_chutney_drm_create() (lv-chutney-drm/), not LVGL's own
 * fbdev or DRM driver, which neither rotate for the panel nor use the blitter. */
#define LV_USE_EVDEV 1

/* Montserrat 14 is the default; 20 reads better at 640x480 on 3.5" */
#define LV_FONT_MONTSERRAT_20 1

/* Theme assets from the card, as A:/path */
#define LV_USE_FS_POSIX 1
#define LV_FS_POSIX_LETTER 'A'
#define LV_FS_POSIX_PATH ""
#define LV_FS_POSIX_CACHE_SIZE 0
#define LV_USE_LIBPNG 1
#define LV_USE_TINY_TTF 1
#define LV_TINY_TTF_FILE_SUPPORT 1
/* decoded images stay cached: a few 640x480 screens */
#define LV_CACHE_DEF_SIZE (8 * 1024 * 1024)
#define LV_IMAGE_HEADER_CACHE_DEF_CNT 32

/* SVG needs ThorVG, which takes the matrix API and float coordinates with it */
#define LV_USE_FLOAT 1
#define LV_USE_MATRIX 1
#define LV_USE_VECTOR_GRAPHIC 1
#define LV_USE_THORVG 1
#define LV_USE_SVG 1
/* Lottie (the charging screen's animation): ThorVG's player, as a widget */
#define LV_USE_LOTTIE 1
/* ThorVG rasterises on the draw thread's stack; 8 KB is too little for it */
#define LV_DRAW_THREAD_STACK_SIZE (32 * 1024)

#define LV_BUILD_EXAMPLES 0
#define LV_BUILD_DEMOS    0

#endif /*LV_CONF_H*/
