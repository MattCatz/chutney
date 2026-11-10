/* A game as an instance of the games service (onion/services): covers
 * creates it and exits; the instance's run and finish are covers --run and
 * covers --ended, and the finish brings the covers service back up. */
#ifndef GAME_H
#define GAME_H

#include <stdbool.h>
#include <stddef.h>

/* The next launch starts the game without loading its auto save state */
#define GAME_RESET "/tmp/reset_game"
/* The next launch loads it whatever Tweaks' Load save state at launch says:
 * the switcher's (packages/osd) */
#define GAME_LOAD "/tmp/load_game"

/* The store's copy of the launch script of the Emu config whose rompath
 * is dir */
bool game_emu_launch(const char *dir, char *out, size_t size);
/* The ROM a game's path stands for: the path, or for a folder the ROM in
 * it; false when a folder has none */
bool game_rom(const char *path, char *out, size_t size);
/* The core an Emu launch script runs ("<x>_libretro", "" when it cannot
 * be told); false when the script is not RetroArch's */
bool game_default_core(const char *script, char *core, size_t size);
/* The ROM's core override in its .game_config, "" when none */
void game_core(const char *rom, char *core, size_t size);
/* Sets it; NULL removes it */
bool game_set_core(const char *rom, const char *core);
/* The instance name of a ROM under ROMS, or of an app's script */
bool game_name(const char *path, char *out, size_t size);
/* Back from an instance name: the game's path, or the app's script */
bool game_path(const char *name, char *out, size_t size);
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
/* At start: the game a power-off ended started again as Tweaks' Auto-resume
 * asks; true when it was, covers then exiting as after a launch */
bool game_resume(void);

#endif
