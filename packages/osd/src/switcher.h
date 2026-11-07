/* The game switcher as a mode of the screen: Onion's recent games over the
 * paused game (entered from the Menu button) or over covers' last frame
 * (entered when the launcher's Menu action has set the flag and taken covers
 * down). */
#ifndef SWITCHER_H
#define SWITCHER_H

#include "input.h"

void switcher_init(void);           /* theme, fonts and widgets, once */
bool switcher_active(void);
void switcher_enter(bool in_game);
void switcher_key(const gs_key *key);
void switcher_tick(void);
/* "SAVING" over the game until RetroArch has quit */
void switcher_show_saving(void);

#endif
