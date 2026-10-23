/* The overlay plane as one LVGL display the size of the screen, shown while
 * anything is on it. Layers, bottom to top: the switcher, the battery
 * warning, the volume/brightness bar, text. */
#ifndef SCREEN_H
#define SCREEN_H

#include "osd.h"

bool screen_init(void);
lv_obj_t *screen_switcher_layer(void);   /* a full-screen container for the switcher's widgets */
void screen_switcher_visible(bool on);

/* The volume/brightness bar, for two seconds */
enum screen_bar_icon { BAR_BRIGHTNESS, BAR_VOLUME, BAR_MUTE };
void screen_bar(int value, int max, enum screen_bar_icon kind);
void screen_bar_hide(void);
void screen_text(const char *text);     /* one line at the top left, a second */
void screen_warning(bool on);           /* the blinking low-battery icon, top right */
void screen_tick(void);                 /* timeouts; before lv_timer_handler */
void screen_present(void);              /* the plane up or down to match what is visible */

#endif
