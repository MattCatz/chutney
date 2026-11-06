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

bool game_emu_launch(const char *dir, char *out, size_t size)
{
    char want[PATH_MAX], path[PATH_MAX], have[PATH_MAX];
    struct dirent *e;
    DIR *d;
    bool found = false;

    if (!realpath(dir, want) || !(d = opendir(EMU_DIR))) return false;
    while (!found && (e = readdir(d))) {
        char *text;
        cJSON *root;
        const cJSON *rom, *launch;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, EMU_DIR "/%s/config.json", e->d_name);
        if (!(text = slurp(path))) continue;
        root = cJSON_Parse(text);
        free(text);
        rom = cJSON_GetObjectItemCaseSensitive(root, "rompath");
        launch = cJSON_GetObjectItemCaseSensitive(root, "launch");
        if (cJSON_IsString(rom) && cJSON_IsString(launch)) {
            snprintf(path, sizeof path, EMU_DIR "/%s/%s", e->d_name, rom->valuestring);
            if (realpath(path, have) && !strcmp(have, want)) {
                snprintf(out, size, EMU_DIR "/%s/%s", e->d_name, launch->valuestring);
                found = true;
            }
        }
        cJSON_Delete(root);
    }
    closedir(d);
    return found;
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

/* RetroArch's, as runtime.sh's is_retroarch_launcher: the script or the
 * script it execs (a card shim) names a core */
static bool retroarch_script(const char *script)
{
    char *text = slurp(script), *line, *next;
    bool ra = text && strstr(text, "retroarch/cores");
    for (line = text; !ra && line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (!strncmp(line, "exec ", 5)) {
            char target[PATH_MAX], *t;
            snprintf(target, sizeof target, "%s", line + 5);
            for (t = target; *t == ' '; t++) {}
            t[strcspn(t, " \t")] = 0;
            char *inner = slurp(t);
            ra = inner && strstr(inner, "retroarch/cores");
            free(inner);
        }
    }
    free(text);
    return ra;
}

/* The core in ROMDIR/.game_config/<stem>.cfg (core = "name"), when its .so
 * is in the store */
static bool core_override(const char *rom, char *core, size_t size)
{
    char cfg[PATH_MAX], stem[NAME_MAX + 1], *text, *p, *q;
    const char *base = strrchr(rom, '/') + 1;
    bool ok = false;

    snprintf(stem, sizeof stem, "%s", base);
    if ((p = strrchr(stem, '.'))) *p = 0;
    snprintf(cfg, sizeof cfg, "%.*s.game_config/%s.cfg", (int)(base - rom), rom, stem);
    if (!(text = slurp(cfg))) return false;
    for (p = text; (p = strstr(p, "core")); p++) {
        if (p != text && p[-1] != '\n') continue;
        if (!(p = strchr(p, '"')) || !(q = strchr(p + 1, '"'))) break;
        *q = 0;
        snprintf(core, size, CORES_DIR "/%s.so", p + 1);
        ok = exists(core);
        break;
    }
    free(text);
    return ok;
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
