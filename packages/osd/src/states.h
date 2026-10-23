/* RetroArch save states for a game: Saves/CurrentProfile/states/<core>/
 * <rom>.state (slot 0), .state<n>, and .state.auto, each with a .png. */
#ifndef GS_STATES_H
#define GS_STATES_H

#include "history.h"

#define STATES_MAX 10

bool states_has(const gs_game *game);
/* the ten highest slots, descending; the count */
int states_scan(const gs_game *game, int slots[STATES_MAX]);
/* slot -1: the auto state */
void states_path(const gs_game *game, int slot, char *out, size_t size);

#endif
