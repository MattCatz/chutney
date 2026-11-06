/* A game as an instance of the games service (onion/services): covers
 * creates it and exits; the instance's run and finish are covers --run and
 * covers --ended, and the finish brings the covers service back up. */
#ifndef GAME_H
#define GAME_H

#include <stdbool.h>
#include <stddef.h>

/* covers runs as the covers service, not under runtime.sh */
bool game_supervised(void);
/* The launch script of the Emu config whose rompath is dir */
bool game_emu_launch(const char *dir, char *out, size_t size);
/* The instance name of a ROM under ROMS, or of an app's script */
bool game_name(const char *path, char *out, size_t size);
/* With the screen released: the instance started, covers left down */
bool game_start(const char *name);
/* --run: execs the game; returns only on failure */
int game_run(const char *name);
/* --ended, the instance's finish: its exit code and signal as s6 gives them */
int game_ended(const char *name, const char *code, const char *sig);
/* covers is ending for a shutdown osd ordered: carried out; false if none */
bool game_power_off(void);
/* On start: no game is running, whatever a stale command on the card says */
void game_clear(void);

#endif
