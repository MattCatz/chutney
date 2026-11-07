/* The game's side of the launch, what runtime.sh did around a game, under
 * s6. The instance name is the ROM's path under ROMS, or an app's script's
 * absolute path, with '%', '/', space and the control bytes as %XX: s6
 * forbids whitespace in it, and a name is one directory. An app's name so
 * starts %2F; it runs without a ROM, play time or core.
 *
 * covers --run runs in the instance's service directory, in a process group
 * of its own recorded in ./pgid for the finish, since an app's script runs
 * its program as a child and s6 signals run alone. osd tells a game from an
 * app by the command on the card. A game brought down by a signal was
 * stopped by s6, and covers --ended leaves covers as it is. */
 * a process group of its own, recorded in ./pgid for the finish, since
 * launch.sh runs RetroArch as a child and s6 signals run alone; the
 * GAME_RESET taken, the game then starting without its auto save state;
 * then the Emu launch script, or RetroArch with the game's core override.
 * shutdown when osd ordered one (or the battery ran low), else the
#include "game.h"

#include <cjson/cJSON.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ROMS        "/mnt/SDCARD/Roms"
#define EMU_DIR     "/mnt/SDCARD/Emu"
#define SYSDIR      "/mnt/SDCARD/.tmp_update"
#define CONFIG      SYSDIR "/config/"
#define CMD_CARD    SYSDIR "/cmd_to_run.sh"
#define RA_HOME     "/mnt/SDCARD/RetroArch"
#define SV_COVERS   "/run/service/covers"
#define SV_GAMES    "/run/service/games"
#define GOVERNOR    "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"
#define NETSYNC     SCRIPT_DIR "/network/network-sync.sh"

extern char **environ;

static int spawn(char *const argv[], bool wait)
{
    pid_t pid;
    int st;
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ)) {
        fprintf(stderr, "covers: %s: %s\n", argv[0], strerror(errno));
        return -1;
    }
    if (!wait) return 0;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *s;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    s = n >= 0 ? malloc(n + 1) : NULL;
    if (s && fread(s, 1, n, f) != (size_t)n) {
        free(s);
        s = NULL;
    }
    if (s) s[n] = 0;
    fclose(f);
    return s;
}

static bool exists(const char *path)
{
    return !access(path, F_OK);
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "covers: %s: %s\n", path, strerror(errno));
        return;
    }
    fputs(text, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

bool game_supervised(void)
{
    return getenv("COVERS_SUPERVISED") != NULL;
}

/* The Emu config whose rompath is dir: its launch script, and its extlist
 * when ext is not NULL ("" when it has none) */
static bool emu_config(const char *dir, char *out, size_t size, char *ext, size_t esize)
{
    char want[PATH_MAX], path[PATH_MAX], have[PATH_MAX];
    struct dirent *e;
    DIR *d;
    bool found = false;

    if (!realpath(dir, want) || !(d = opendir(EMU_DIR))) return false;
    while (!found && (e = readdir(d))) {
        char *text;
        cJSON *root;
        const cJSON *rom, *launch, *list;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, EMU_DIR "/%s/config.json", e->d_name);
        if (!(text = slurp(path))) continue;
        root = cJSON_Parse(text);
        free(text);
        rom = cJSON_GetObjectItemCaseSensitive(root, "rompath");
        launch = cJSON_GetObjectItemCaseSensitive(root, "launch");
        list = cJSON_GetObjectItemCaseSensitive(root, "extlist");
        if (cJSON_IsString(rom) && cJSON_IsString(launch)) {
            snprintf(path, sizeof path, EMU_DIR "/%s/%s", e->d_name, rom->valuestring);
            if (realpath(path, have) && !strcmp(have, want)) {
                snprintf(out, size, EMU_DIR "/%s/%s", e->d_name, launch->valuestring);
                if (ext) snprintf(ext, esize, "%s", cJSON_IsString(list) ? list->valuestring : "");
                found = true;
            }
        }
        cJSON_Delete(root);
    }
    closedir(d);
    return found;
}

bool game_emu_launch(const char *dir, char *out, size_t size)
{
    return emu_config(dir, out, size, NULL, 0);
}

static bool in_list(const char *list, const char *x)
{
    size_t n = strlen(x);
    for (const char *p = list; *p; p += strcspn(p, "|"), p += *p == '|')
        if (strcspn(p, "|") == n && !strncasecmp(p, x, n)) return true;
    return false;
}

/* A folder's ROM: its .m3u, else its .cue, else the first file its
 * platform takes */
 * .bin tracks MainUI hides), else the first file the extlist takes */
bool game_rom(const char *path, char *out, size_t size)
{
    char dir[PATH_MAX], launch[PATH_MAX], list[512], best[NAME_MAX + 1] = "";
    struct dirent **ents;
    struct stat st;
    int rank = 3, n;
    const char *slash = strrchr(path, '/');

    snprintf(out, size, "%s", path);
    if (stat(path, &st) || !S_ISDIR(st.st_mode)) return true;
    if (!slash) return false;
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - path), path);
    if (!emu_config(dir, launch, sizeof launch, list, sizeof list)) return false;
    if ((n = scandir(path, &ents, NULL, alphasort)) < 0) return false;
    for (int i = 0; i < n; i++) {
        const char *name = ents[i]->d_name, *dot = strrchr(name, '.');
        int r = !dot || name[0] == '.' || !in_list(list, dot + 1) ? 3
              : !strcasecmp(dot, ".m3u") ? 0 : !strcasecmp(dot, ".cue") ? 1 : 2;
        if (r < rank) {
            rank = r;
            snprintf(best, sizeof best, "%s", name);
        }
        free(ents[i]);
    }
    free(ents);
    if (rank == 3) return false;
    snprintf(out, size, "%s/%s", path, best);
    return true;
}

bool game_name(const char *path, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    const char *p = path;
    size_t n = 0;
    if (!strncmp(path, ROMS "/", strlen(ROMS "/"))) p += strlen(ROMS "/");
    else if (*path != '/') return false;
    for (; *p; p++) {
        unsigned char c = *p;
        if (c == '%' || c == '/' || c <= ' ' || c == 0x7f) {
            if (n + 4 > size) return false;
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        } else {
            if (n + 2 > size) return false;
            out[n++] = c;
        }
    }
    out[n] = 0;
    return n > 0 && n < NAME_MAX - 16;   /* s6 adds to it in /run */
}

/* The ROM, or the app's script */
static bool rom_of(const char *name, char *out, size_t size)
{
    size_t n = strncmp(name, "%2F", 3) ? (size_t)snprintf(out, size, ROMS "/") : 0;
    for (const char *p = name; *p && n + 1 < size; p++) {
        unsigned v;
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2]) && sscanf(p + 1, "%2x", &v) == 1) {
            out[n++] = (char)v;
            p += 2;
        } else {
            out[n++] = *p;
        }
    }
    out[n] = 0;
    return !strstr(out, "/../") && exists(out);
}

bool game_path(const char *name, char *out, size_t size)
{
    return rom_of(name, out, size);
}

/* ---- covers: the launch ---- */

void game_clear(void)
{
    unlink(CMD_CARD);
}

bool game_start(const char *name)
{
    char *once[] = { S6_BIN "/s6-svc", "-O", SV_COVERS, NULL };
    char *back[] = { S6_BIN "/s6-svc", "-u", SV_COVERS, NULL };
    char *create[] = { S6_BIN "/s6-instance-create", "-t", "5000", SV_GAMES, (char *)name, NULL };
    struct dirent *e;
    DIR *d;

    signal(SIGCHLD, SIG_DFL);
    /* the instances of games played before, all down by now */
    if ((d = opendir(SV_GAMES "/instances"))) {
        while ((e = readdir(d))) {
            char *del[] = { S6_BIN "/s6-instance-delete", "-t", "3000", SV_GAMES, e->d_name, NULL };
            if (e->d_name[0] != '.') spawn(del, true);
        }
        closedir(d);
    }
    /* covers stays down when it exits; a game over too fast for that
     * brings it up again (finish's s6-svc -u), which -O does not undo */
    spawn(once, true);
    if (spawn(create, true) != 0) {
        fprintf(stderr, "covers: the games service did not take %s\n", name);
        spawn(back, true);
        return false;
    }
    return true;
}

/* ---- covers --run ---- */

/* The script's text, then that of the script its first exec runs (a card
 * shim's store script) */
static char *launcher_text(const char *script)
{
    char *text = slurp(script), *line, *end;
    for (line = text; line && *line; line = *end ? end + 1 : end) {
        const char *p = line + strspn(line, " \t");
        char target[PATH_MAX], *inner, *both;
        size_t n;
        end = line + strcspn(line, "\n");
        if (strncmp(p, "exec ", 5)) continue;
        p += 5 + strspn(p + 5, " \t");
        n = strcspn(p, " \t\n");
        if (n >= sizeof target) break;
        memcpy(target, p, n);
        target[n] = 0;
        if (!(inner = slurp(target))) break;
        if ((both = malloc(strlen(text) + strlen(inner) + 2))) sprintf(both, "%s\n%s", text, inner);
        free(text);
        free(inner);
        return both;
    }
    return text;
}

/* RetroArch's, as runtime.sh's is_retroarch_launcher: the script or the
 * script it execs (a card shim) names a core */
static bool retroarch_script(const char *script)
{
    char *text = launcher_text(script);
    bool ra = text && strstr(text, "retroarch/cores");
    free(text);
    return ra;
}

/* GBA's launcher picks its core in shell (default_core=gpsp, then
 * ${default_core}_libretro.so), so default_core= comes first, as in GLO */
bool game_default_core(const char *script, char *core, size_t size)
{
    char *text = launcher_text(script), *p;
    size_t n;
    if (!text || !strstr(text, "retroarch/cores")) {
        free(text);
        return false;
    }
    *core = 0;
    if ((p = strstr(text, "default_core="))) {
        p += strlen("default_core=");
        p += strspn(p, "\"'");
        n = strcspn(p, "\"' \t\n;");
        snprintf(core, size, "%.*s_libretro", (int)n, p);
    } else {
        for (p = text; (p = strstr(p, "/lib/retroarch/cores/")); ) {
            p += strlen("/lib/retroarch/cores/");
            n = strcspn(p, "/\" \t\n");
            if (n > 3 && !strncmp(p + n - 3, ".so", 3) && !memchr(p, '$', n)) {
                snprintf(core, size, "%.*s", (int)n - 3, p);
                break;
            }
        }
    }
    free(text);
    return true;
}

/* ROMDIR/.game_config/<stem>.cfg, the stem the name less its last extension */
static bool cfg_path(const char *rom, char *cfg, size_t size)
{
    const char *base = strrchr(rom, '/');
    char stem[NAME_MAX + 1], *dot;
    if (!base) return false;
    base++;
    snprintf(stem, sizeof stem, "%s", base);
    if ((dot = strrchr(stem, '.'))) *dot = 0;
    return snprintf(cfg, size, "%.*s.game_config/%s.cfg", (int)(base - rom), rom, stem) < (int)size;
}

/* A line "core = ..." of the cfg; "core" alone would also take core_options */
static bool core_line(const char *line)
{
    if (strncmp(line, "core", 4)) return false;
    line += 4;
    line += strspn(line, " \t");
    return *line == '=';
}

void game_core(const char *rom, char *core, size_t size)
{
    char cfg[PATH_MAX], *text, *line, *end, *q;
    *core = 0;
    if (!cfg_path(rom, cfg, sizeof cfg) || !(text = slurp(cfg))) return;
    for (line = text; *line; line = *end ? end + 1 : end) {
        end = line + strcspn(line, "\n");
        if (!core_line(line)) continue;
        if ((line = memchr(line, '"', end - line)) && (q = memchr(line + 1, '"', end - line - 1)))
            snprintf(core, size, "%.*s", (int)(q - line - 1), line + 1);
        break;
    }
    free(text);
}

/* The cfg's other lines are kept; the file goes when only the core was in it */
bool game_set_core(const char *rom, const char *core)
{
    char cfg[PATH_MAX], tmp[PATH_MAX + 4], *text, *line, *end;
    FILE *f;
    bool other = false;

    if (!cfg_path(rom, cfg, sizeof cfg)) return false;
    text = slurp(cfg);
    snprintf(tmp, sizeof tmp, "%s.new", cfg);
    *strrchr(cfg, '/') = 0;
    mkdir(cfg, 0755);
    cfg[strlen(cfg)] = '/';
    if (!(f = fopen(tmp, "w"))) {
        fprintf(stderr, "covers: %s: %s\n", tmp, strerror(errno));
        free(text);
        return false;
    }
    for (line = text; line && *line; line = *end ? end + 1 : end) {
        end = line + strcspn(line, "\n");
        if (core_line(line) || end == line) continue;
        fprintf(f, "%.*s\n", (int)(end - line), line);
        other = true;
    }
    free(text);
    if (core) fprintf(f, "core = \"%s\"\n", core);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    if (!core && !other) {
        unlink(tmp);
        unlink(cfg);
        *strrchr(cfg, '/') = 0;
        rmdir(cfg);   /* fails, rightly, while anything else is in it */
        return true;
    }
    if (rename(tmp, cfg)) {
        fprintf(stderr, "covers: %s: %s\n", cfg, strerror(errno));
        return false;
    }
    return true;
}

/* The core override's .so, when it is in the store */
static bool core_override(const char *path, char *core, size_t size)
{
    char rom[PATH_MAX], name[NAME_MAX + 1];
    if (!game_rom(path, rom, sizeof rom)) return false;
    game_core(rom, name, sizeof name);
    if (!*name) return false;
    snprintf(core, size, CORES_DIR "/%s.so", name);
    return exists(core);
}

int game_run(const char *name)
{
    char rom[PATH_MAX], dir[PATH_MAX], script[PATH_MAX], core[PATH_MAX], cmd[3 * PATH_MAX], tz[64];
    char *sshd[] = { "/bin/s6-rc", "-b", "-d", "change", "sshd", NULL };
    char *play[] = { "playActivity", "start", rom, NULL };
    bool ra_core;
    FILE *f;

    bool app = !strncmp(name, "%2F", 3);

    if (!rom_of(name, rom, sizeof rom)) {
        fprintf(stderr, "covers: no ROM for the game %s\n", name);
        return 1;
    }
    snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(rom, '/') - rom), rom);
    if (app) {
        snprintf(script, sizeof script, "%s", rom);
    } else if (!game_emu_launch(dir, script, sizeof script)) {
        fprintf(stderr, "covers: no " EMU_DIR "/*/config.json for %s\n", dir);
        return 1;
    }

    if (getpgrp() != getpid()) setpgid(0, 0);
    if ((f = fopen("pgid", "w"))) {
        fprintf(f, "%d\n", (int)getpid());
        fclose(f);
    }

    ra_core = !app && retroarch_script(script) && core_override(rom, core, sizeof core);
    if (ra_core) snprintf(cmd, sizeof cmd, "retroarch -v -L \"%s\" \"%s\"\n", core, rom);
    else if (app) snprintf(cmd, sizeof cmd, "\"%s\"\n", script);
    else snprintf(cmd, sizeof cmd, "\"%s\" \"%s\"\n", script, rom);
    put(CMD_CARD, cmd);

    if (!app) {
        if (!exists(CONFIG ".keepServicesAlive")) spawn(sshd, true);
        spawn(play, false);
    }
    /* the retroarch wrapper appends RA_APPENDCONFIG, whichever way it is run */
    if (!app && exists(GAME_RESET)) {
        put("/tmp/reset.cfg", "savestate_auto_load = \"false\"\nconfig_save_on_exit = \"false\"\n");
        setenv("RA_APPENDCONFIG", "/tmp/reset.cfg", 1);
    }
    unlink(GAME_RESET);

    *tz = 0;
    if ((f = fopen(CONFIG ".tz", "r"))) {
        if (fgets(tz, sizeof tz, f)) tz[strcspn(tz, "\r\n")] = 0;
        fclose(f);
    }
    if (*tz) setenv("TZ", tz, 1);
    setenv("HOME", RA_HOME "/", 1);
    if (chdir(RA_HOME)) fprintf(stderr, "covers: %s: %s\n", RA_HOME, strerror(errno));
    fprintf(stderr, "covers: playing %s", cmd);

    if (ra_core) {
        char *argv[] = { "retroarch", "-v", "-L", core, rom, NULL };
        execvp(argv[0], argv);
    } else {
        char *argv[] = { "/bin/sh", script, app ? NULL : rom, NULL };
        execv(argv[0], argv);
    }
    fprintf(stderr, "covers: %s: %s\n", script, strerror(errno));
    return 1;
}

/* The shutdown osd ordered (/tmp/.offOrder), as runtime.sh's
 * check_off_order: the shutdown screen, then shutdown, whose teardown
/* The shutdown osd ordered (/tmp/.offOrder): the shutdown screen, then
 * shutdown, whose teardown stops everything. covers stays down. */
bool game_power_off(void)
{
    char *once[] = { S6_BIN "/s6-svc", "-O", SV_COVERS, NULL };
    char *drain[] = { "draining", NULL };
    char *off[] = { SHUTDOWN, NULL };
    if (!exists("/tmp/.offOrder")) return false;
    signal(SIGCHLD, SIG_DFL);
    spawn(once, true);
    put("/tmp/shutting_down", "");
    spawn(drain, false);
    sleep(1);   /* the shutdown screen up first */
    spawn(off, false);
    return true;
}

/* ---- covers --ended ---- */

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* SIGTERM to what the game left (RetroArch saves on it), SIGKILL after 8 s,
 * within the template's timeout-finish */
static void stop_group(void)
{
    FILE *f = fopen("pgid", "r");
    int g = 0;
    uint32_t t0;
    if (f) {
        if (fscanf(f, "%d", &g) != 1) g = 0;
        fclose(f);
    }
    unlink("pgid");
    if (g <= 1 || killpg(g, SIGTERM)) return;
    for (t0 = now_ms(); now_ms() - t0 < 8000; usleep(200000))
        if (killpg(g, 0)) return;
    killpg(g, SIGKILL);
}

int game_ended(const char *name, const char *code, const char *sig)
{
    char rom[PATH_MAX];
    char *play[] = { "playActivity", "stop", rom, NULL };
    char *net[] = { NETSYNC, NULL };
    char *up[] = { S6_BIN "/s6-svc", "-u", SV_COVERS, NULL };
    bool signalled = sig && *sig && atoi(sig) > 0;

    bool app = !strncmp(name, "%2F", 3);

    stop_group();
    if (!app && rom_of(name, rom, sizeof rom)) spawn(play, true);
    put(GOVERNOR, "ondemand");
    unlink(CMD_CARD);
    fprintf(stderr, "covers: %s ended (exit %s, signal %s)\n", name, code ? code : "?", sig && *sig ? sig : "none");

    if (exists("/tmp/.lowBat")) put("/tmp/.offOrder", "");
    if (game_power_off()) return 125;
    if (signalled) return 125;
    if (!app && !exists(CONFIG ".keepServicesAlive")) spawn(net, false);
    spawn(up, true);
    return 125;
}
