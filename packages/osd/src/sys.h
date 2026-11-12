/* The device and Onion's files, directly. */
#ifndef SYS_H
#define SYS_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#define SDCARD "/mnt/SDCARD"
#define SYSDIR SDCARD "/.tmp_update"
#define CONFIG_DIR SYSDIR "/config/"
#define CMD_TO_RUN SYSDIR "/cmd_to_run.sh"
#define SWITCHER_FLAG SYSDIR "/.runGameSwitcher"
/* covers --run (packages/covers/game.h) loads the auto save state of the
 * launch this marks, whatever Tweaks says: the switcher resumes its game */
#define GAME_LOAD "/tmp/load_game"
#define SYSTEM_JSON SDCARD "/system.json"
/* the user's hand-kept layer (retroarch-wrapper.sh); menu saves never touch it */
#define RETROARCH_USER_CFG SDCARD "/RetroArch/retroarch.cfg"

/* ---- settings: system.json, config/keymap.json and the config flags ---- */
typedef struct {
    int volume, mute, bgm_volume, brightness, sleep_timer;
    int lumination, hue, saturation, contrast, audiofix;
    int vibration;            /* 0 off, 1-3 strength */
    bool haptics;             /* on the Menu button */
    bool disable_standby;     /* power press powers off instead of sleeping */
    bool rec_hotkey;
    int warn_at;              /* battery/warnAt */
    int exit_at;              /* battery/exitAt: RetroArch saves and quits; 0 off */
    char language[64];
    /* Menu button actions (Onion's numbering: 0 none; in the launcher 1
     * switcher, 2 resume; in-game 1 switcher, 2 exit to menu, 3 quick switch,
     * 4 menu); keymap.json keeps the launcher's as mainui_*_press */
    int launcher_single, launcher_long, launcher_double;
    int ingame_single, ingame_long, ingame_double;
} sys_settings;
extern sys_settings cfg;

void sys_settings_load(void);
void sys_settings_save(void);   /* volume, brightness and mute, and the settings_changed flag */

void sys_set_volume(int volume);      /* 0-20 on Onion's curve, 0 when muted */
void sys_volume_boost(int delta);     /* raw steps */
void sys_set_brightness(int level);   /* 0-10 */
void sys_rumble(int ms);              /* scaled by cfg.vibration; 0 does nothing */
void sys_cpu_clock(int delta_mhz, char *out, size_t size);   /* the cpuclock applet; out: the result or an error */
int sys_battery(bool *charging);      /* percent, from axp_test */
bool sys_battery_power(int *mv, int *ma);   /* battery voltage and discharge current, from the AXP */
void sys_device_init(void);           /* the AXP's 10 s hard power-off */

enum sys_state { STATE_UNKNOWN, STATE_LAUNCHER, STATE_GAME, STATE_APP, STATE_DRASTIC, STATE_ADVMENU };
enum sys_state sys_state(pid_t *pid);   /* scans /proc; pid of the process in front */
pid_t sys_pid(const char *comm);
void sys_end_launcher(pid_t pid);   /* SIGTERM, SIGKILL after 5 s */
/* SIGTERM to the session's programs: not this daemon, s6 or ssh (Onion's list) */
void sys_terminate_apps(void);
void sys_run(const char *cmd);          /* sh -c in the background */

bool flag_get(const char *dir, const char *name);
void flag_set(const char *dir, const char *name, bool on);
#define temp_flag(n) flag_get("/tmp/", n)
#define temp_flag_set(n, v) flag_set("/tmp/", n, v)
#define config_flag(n) flag_get(CONFIG_DIR, n)
#define config_flag_set(n, v) flag_set(CONFIG_DIR, n, v)
bool file_exists(const char *path);
/* A recent-list game still there: its ROM, or a port, which has none
 * (covers' Roms/PORTS/<name>) */
bool sys_game_present(const char *rom);
bool file_is_regular(const char *path);
char *file_read(const char *path);   /* malloc'd, NUL-terminated; NULL if absent */
bool file_write(const char *path, const char *text);   /* and fsync */
bool file_key_value(const char *path, const char *key, char *out, size_t size, char delim);
bool file_mtime(const char *path, time_t *out);
bool file_copy(const char *src, const char *dst);
void file_delete_line(const char *path, int line_no);          /* 1-based */
void file_prepend_line(const char *path, const char *line);    /* line ends with \n */
char *file_read_line(const char *path, int line_no);           /* malloc'd */
uint32_t sys_hash(const char *s);         /* Onion's rom screen file names */
void sys_clean_name(char *out, size_t size, const char *file_name);
void sys_time_string(char *out, size_t size, int seconds);     /* "3h 2m", "7m 31s" */

const char *sys_recent_list(void);        /* Roms/recentlist.json */
bool sys_resume_game(int index);          /* the index-th game launched, moved to the top */
void sys_covers(bool up);                 /* the covers service up or down */
int sys_play_time(const char *rompath);   /* seconds */
int sys_total_play_time(void);
bool sys_cached_name(const char *rompath, char *out, size_t size);
void sys_lang_load(void);
const char *sys_lang(int key, const char *fallback);
enum { LANG_CANCEL = 45, LANG_OK = 46, LANG_SELECT = 88, LANG_BACK = 89, LANG_RESUME = 92,
       LANG_SAVE = 93, LANG_LOAD = 94, LANG_EXIT_TO_MENU = 96, LANG_RESUME_UC = 301 };

/* ---- RetroArch over UDP, one datagram per command ---- */
int ra_cmd(const char *cmd);
int ra_query(const char *cmd, char *reply, size_t size, int timeout_ms);
int ra_status(char *content_info, int size, int timeout_ms);   /* 0 unknown, 1 playing, 2 paused, 3 no content */
bool ra_autosave_enabled(void);

#endif
