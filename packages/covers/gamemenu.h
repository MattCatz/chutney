/* The game menu, opened with X on a game: Reset game and Game core */
#ifndef GAMEMENU_H
#define GAMEMENU_H

#include <lvgl/lvgl.h>
#include <stdbool.h>

void gamemenu_create(lv_obj_t *scr);
/* false, and nothing shown, when the launcher is not RetroArch's */
bool gamemenu_open(const char *title, const char *rom, const char *launch);
bool gamemenu_shown(void);
/* fresh: the key's first event, not LVGL's repeat of a held one. true:
 * launch the game, without its auto save state. */
bool gamemenu_key(uint32_t k, bool fresh);

#endif
