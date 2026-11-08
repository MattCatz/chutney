/* The game menu, opened with X on a game */
#ifndef GAMEMENU_H
#define GAMEMENU_H

#include <lvgl/lvgl.h>
#include <stdbool.h>

void gamemenu_create(lv_obj_t *scr);
/* launch: the game's launcher, NULL when unknown. false, and nothing
 * shown, when the launcher is not RetroArch's and there is no cover. */
bool gamemenu_open(const char *title, const char *rom, const char *launch, bool cover);
bool gamemenu_shown(void);

enum { GAMEMENU_NONE, GAMEMENU_RESET, GAMEMENU_INVALIDATE };

/* fresh: the key's first event, not LVGL's repeat of a held one. Returns
 * GAMEMENU_RESET to launch the game without its auto save state,
 * GAMEMENU_INVALIDATE to delete its cover. */
int gamemenu_key(uint32_t k, bool fresh);

#endif
