/* The settings panel, opened with Select */
#ifndef SETTINGS_H
#define SETTINGS_H

#include <lvgl/lvgl.h>
#include <stdbool.h>

void settings_create(lv_obj_t *scr);
void settings_open(void);
bool settings_shown(void);
/* fresh: the key's first event, not LVGL's repeat of a held one. Returns a
 * program to launch in covers' place, or NULL. */
const char *settings_key(uint32_t k, bool fresh);

#endif
