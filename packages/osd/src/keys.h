/* keymon's button semantics outside the switcher. */
 * double press actions, Select and Start combos, MainUI's X and Y
 * shortcuts. */
#ifndef KEYS_H
#define KEYS_H

#include "input.h"

void keys_event(const gs_key *key);
void keys_volume(const gs_key *key);   /* the volume keys, in and out of the switcher */
void keys_brightness_step(int delta);   /* on the bar, saved */
void keys_tick(void);
/* the Menu button's in-game actions, also the switcher's exits */
void keys_exit_to_menu(bool quick_switch);

#endif
