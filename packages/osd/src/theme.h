/* Onion's theme: system.json's theme directory, its config.json with the
 * profile's overrides, skin images with the stock skin as fallback,
 * TrueType fonts through tiny_ttf. */
#ifndef GS_THEME_H
#define GS_THEME_H

#include "osd.h"

typedef struct {
    char font[256];   /* absolute, or relative to the theme directory */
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

/* The image's path as an LVGL source ("A:/..."): the profile's override,
 * the theme's skin, else the stock skin. False if none of them has it (out
 * still names the last). */
bool theme_image(const char *name, char *out);
bool theme_image_size(const char *src, int32_t *w, int32_t *h);

/* Cached per path and size, scaled for the screen; the stock font if the
 * theme's file is missing. */
const lv_font_t *theme_font(const gs_fontstyle *style);
const lv_font_t *theme_font_named(const char *font, int size);

/* background.png as an LVGL source, or NULL if the theme has none. Themes
 * store it as MainUI's framebuffer shows it, upside down: draw it turned. */
const char *theme_background(void);

#endif
