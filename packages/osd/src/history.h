/* The recent list (MainUI's recentlist.json), what RetroArch's history and
 * the game list cache add to each entry, and the picture to show for it. */
#ifndef GS_HISTORY_H
#define GS_HISTORY_H

#include "osd.h"

#define MAX_HISTORY 100
#define ROM_SCREENS_DIR "/mnt/SDCARD/Saves/CurrentProfile/romScreens"
#define STATES_DIR "/mnt/SDCARD/Saves/CurrentProfile/states"

typedef struct {
    /* the recent list's entry */
    char label[512], rompath[512], imgpath[512], launch[512];
    int type, line_no;
    /* derived once (history_process): content is what the emulator opens,
     * a folder's .m3u or .cue (covers' game_rom), else rompath; RetroArch's
     * history and state names follow it */
    char content[512], rom_name[512], name[512], shortname[512], core_name[512], core_path[512];
    char total_time[100];
    int index;
    bool processed;
    bool core_looked;
    bool is_running;   /* in-game mode: the entry RetroArch is paused on */
} gs_game;

extern gs_game games[MAX_HISTORY];
extern int game_count;

void history_read_first(void);   /* game 0 only, before the full read */
void history_read(void);
void history_process(gs_game *game);        /* names, from the file name and the list cache */
void history_process_core(gs_game *game);   /* core name, from RetroArch's history and info files */
void history_remove(int index);  /* from the list and the file, its rom screen too */

/* The thumbnail RetroArch's autosave writes beside the state, else the
 * list's artwork. Returns the kind (0 none, 1 thumbnail, 3 artwork) and the
 * path (no A: prefix); needs the core name (history_process_core). */
int history_screen(const gs_game *game, char *out, size_t size);

void history_free(void);

#endif
