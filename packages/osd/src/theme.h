/* The stock skin's look (miyoo/app): its config.json, its skin images,
 * TrueType fonts through tiny_ttf. Themes are not followed. */
#ifndef GS_THEME_H
#define GS_THEME_H

#include "osd.h"

typedef struct {
    char font[256];   /* absolute, or relative to miyoo/app */
    int size;
    lv_color_t color;
} gs_fontstyle;

typedef struct {
    char path[256];   /* with its trailing slash */
    bool hide_hints;
    int border_left, border_right;   /* frame: the rom screen's horizontal crop */
    gs_fontstyle title, hint, list;
    lv_color_t currentpage_color, total_color, grid_color;
    struct {
        bool visible;
        char font[256];
        int size;
        lv_color_t color;
        int offset_x, offset_y;
        int align;   /* 0 left of the icon, 1 centred on it, 2 right */
        bool fixed;
    } battery;
} gs_theme;

extern gs_theme theme;

void theme_load(void);

/* The stock skin image's path as an LVGL source ("A:/..."). False if it is
 * missing (out still names it). */
bool theme_image(const char *name, char *out);
bool theme_image_size(const char *src, int32_t *w, int32_t *h);

/* Cached per path and size, scaled for the screen; the fallback font if
 * the file is missing. */
const lv_font_t *theme_font(const gs_fontstyle *style);
const lv_font_t *theme_font_named(const char *font, int size);

/* background.png as an LVGL source, or NULL if there is none. The skin
 * stores it as MainUI's framebuffer shows it, upside down: draw it turned. */
const char *theme_background(void);

#endif
