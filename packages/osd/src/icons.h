/* A glyph shows only in the style named beside it: the other file does not
 * carry it. */
#ifndef ICONS_H
#define ICONS_H

#include "theme.h"

#define FA_REGULAR FA_DIR "/fa-regular-400.ttf"
#define FA_SOLID FA_DIR "/fa-solid-900.ttf"

#define FA_SUN "\xef\x86\x85"               /* regular, solid */
#define FA_TRASH_CAN "\xef\x8b\xad"         /* regular */
#define FA_CLOCK "\xef\x80\x97"             /* regular */
#define FA_WINDOW_MAXIMIZE "\xef\x8b\x90"   /* regular */
#define FA_BARS_STAGGERED "\xef\x95\x90"    /* solid */
#define FA_VOLUME_HIGH "\xef\x80\xa8"       /* solid */
#define FA_VOLUME_XMARK "\xef\x9a\xa9"      /* solid */
#define FA_CHEVRON_LEFT "\xef\x81\x93"      /* solid */
#define FA_CHEVRON_RIGHT "\xef\x81\x94"     /* solid */

/* size at 640x480, scaled like the theme's fonts */
static inline void icon_set(lv_obj_t *label, const char *font, const char *glyph, int size)
{
    lv_obj_set_style_text_font(label, theme_font_named(font, size), 0);
    lv_label_set_text(label, glyph);
}

static inline lv_obj_t *icon(lv_obj_t *parent, const char *font, const char *glyph, int size, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_color(l, color, 0);
    icon_set(l, font, glyph, size);
    return l;
}

#endif
