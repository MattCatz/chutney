#include "battery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <sqlite3.h>

#include "osd.h"
#include "power.h"
#include "screen.h"
#include "switcher.h"
#include "sys.h"

#define CHECK_MS 15000
#define FLUSH_MS 60000
#define LOG_DB SDCARD "/Saves/Common/battery_logs/power.sqlite"
#define LOG_MAX 10000

static int level = -1, published = -1;
static bool charging;
static uint32_t checked_at;

/* ---- the power log: one row per stretch of one activity ---- */

/* what is in front: app is covers, retroarch, drastic, advmenu, app:<dir>,
 * emu:<dir>, suspend, switcher, or a launch command's program */
typedef struct {
    char app[64], core[64], rom[256];
    bool charging, wifi;
    int brightness, volume, mhz;   /* volume 0 when muted; mhz as the last check read it */
} activity;

static activity cur;
static sqlite3_int64 row;   /* cur's row; 0 until its first write */
static time_t started;
static uint32_t since, sampled_at, flushed_at;
static int samples;
static double mwh;

static sqlite3 *log_open(void)
{
    mkdir(SDCARD "/Saves/Common/battery_logs", 0755);
    sqlite3 *db;
    if (sqlite3_open(LOG_DB, &db) != SQLITE_OK) {
        sqlite3_close(db);
        return NULL;
    }
    /* start: unix time (1970-based until the clock is set); mwh / seconds * 3600
     * is the mean draw in mW */
    sqlite3_exec(db,
                 "CREATE TABLE IF NOT EXISTS activity(id INTEGER PRIMARY KEY, start INTEGER, seconds INTEGER,"
                 " app TEXT, core TEXT, rom TEXT, charging INTEGER, brightness INTEGER, volume INTEGER,"
                 " wifi INTEGER, mhz INTEGER, samples INTEGER, mwh REAL);",
                 NULL, NULL, NULL);
    return db;
}

static void log_write(uint32_t now)
{
    flushed_at = now;
    sqlite3 *db = log_open();
    if (!db)
        return;
    int seconds = (now - since) / 1000;
    char *sql;
    if (!row)
        sql = sqlite3_mprintf("INSERT INTO activity(start, seconds, app, core, rom, charging, brightness, volume,"
                              " wifi, mhz, samples, mwh) VALUES(%lld, %d, %Q, %Q, %Q, %d, %d, %d, %d, %d, %d, %f);"
                              "DELETE FROM activity WHERE id <= (SELECT MAX(id) FROM activity) - %d;",
                              (long long)started, seconds, cur.app, cur.core[0] ? cur.core : NULL,
                              cur.rom[0] ? cur.rom : NULL, cur.charging, cur.brightness, cur.volume, cur.wifi,
                              cur.mhz, samples, mwh, LOG_MAX);
    else
        sql = sqlite3_mprintf("UPDATE activity SET seconds = %d, samples = %d, mwh = %f WHERE id = %lld;",
                              seconds, samples, mwh, (long long)row);
    if (sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK && !row)
        row = sqlite3_last_insert_rowid(db);
    sqlite3_free(sql);
    sqlite3_close(db);
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* the core and the content from the process's arguments: -L's file less
 * _libretro.so, and the last argument's file name */
static void from_cmdline(pid_t pid, activity *a)
{
    char path[32], buf[4096];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    const char *last = NULL, *core = NULL;
    for (char *s = buf; s < buf + n; s += strlen(s) + 1) {
        if (strcmp(s, "-L") == 0 && s + strlen(s) + 1 < buf + n)
            core = s + strlen(s) + 1;
        else if (strncmp(s, "--libretro=", 11) == 0)
            core = s + 11;
        if (s != buf)
            last = s;
    }
    if (core) {
        snprintf(a->core, sizeof(a->core), "%s", base_name(core));
        char *suffix = strstr(a->core, "_libretro.so");
        if (suffix)
            *suffix = '\0';
    }
    /* "-L core" last means no content */
    if (last && last[0] != '-' && last != core)
        snprintf(a->rom, sizeof(a->rom), "%s", base_name(last));
}

/* an app or a launcher that is not RetroArch: its directory on the card,
 * else the launch command's program */
static void from_command(activity *a)
{
    char *cmd = file_read(CMD_TO_RUN);
    if (!cmd) {
        snprintf(a->app, sizeof(a->app), "other");
        return;
    }
    const char *dir;
    if ((dir = strstr(cmd, "/App/")))
        snprintf(a->app, sizeof(a->app), "app:%.*s", (int)strcspn(dir + 5, "/;\" \n"), dir + 5);
    else if ((dir = strstr(cmd, "/Emu/")))
        snprintf(a->app, sizeof(a->app), "emu:%.*s", (int)strcspn(dir + 5, "/;\" \n"), dir + 5);
    else {
        char *prog = cmd + strspn(cmd, "\" ");
        prog[strcspn(prog, "\" ;\n")] = '\0';
        snprintf(a->app, sizeof(a->app), "%s", prog[0] ? base_name(prog) : "other");
    }
    free(cmd);
}

/* not file_read: a sysfs file's size reads as 4096, so its short read fails */
static int sysfs_int(const char *path, bool hex)
{
    FILE *f = fopen(path, "r");
    int v = 0;
    if (f) {
        if (fscanf(f, hex ? "%x" : "%d", &v) != 1)
            v = 0;
        fclose(f);
    }
    return v;
}

static void classify(activity *a)
{
    memset(a, 0, sizeof(*a));
    a->charging = charging;
    a->brightness = cfg.brightness;
    a->volume = cfg.mute ? 0 : cfg.volume;
    /* wifi-down takes wlan0 down before it cuts the chip's power */
    a->wifi = sysfs_int("/sys/class/net/wlan0/flags", true) & 1;
    a->mhz = sysfs_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", false) / 1000;
    /* suspend stops what is in front without ending it */
    if (power_suspended()) {
        snprintf(a->app, sizeof(a->app), "suspend");
        return;
    }
    if (switcher_active()) {
        snprintf(a->app, sizeof(a->app), "switcher");
        return;
    }
    pid_t pid;
    switch (sys_state(&pid)) {
    case STATE_LAUNCHER:
        snprintf(a->app, sizeof(a->app), "covers");
        break;
    case STATE_GAME:
        snprintf(a->app, sizeof(a->app), "retroarch");
        from_cmdline(pid, a);
        break;
    case STATE_DRASTIC:
        snprintf(a->app, sizeof(a->app), "drastic");
        from_cmdline(pid, a);
        break;
    case STATE_ADVMENU:
        snprintf(a->app, sizeof(a->app), "advmenu");
        break;
    default:
        from_command(a);
        break;
    }
}

static bool same(const activity *a, const activity *b)
{
    return a->charging == b->charging && a->wifi == b->wifi && a->brightness == b->brightness &&
           a->volume == b->volume && a->mhz == b->mhz && !strcmp(a->app, b->app) &&
           !strcmp(a->core, b->core) && !strcmp(a->rom, b->rom);
}

static void begin(const activity *a, uint32_t now)
{
    cur = *a;
    row = 0;
    started = time(NULL);
    since = flushed_at = now;
    samples = 0;
    mwh = 0;
}

/* the draw since the last sample goes to what is in front now */
static void sample(uint32_t now)
{
    uint32_t dt = now - sampled_at;
    sampled_at = now;
    activity a;
    classify(&a);
    if (!same(&a, &cur)) {
        log_write(now);
        begin(&a, now);
    }
    int mv, ma;
    if (sys_battery_power(&mv, &ma)) {
        samples++;
        mwh += (double)mv * ma * dt / 3.6e9;
    }
    if (now - flushed_at >= FLUSH_MS)
        log_write(now);
}

static void publish(void)
{
    char s[16];
    snprintf(s, sizeof(s), "%d", level);
    file_write("/tmp/percBat", s);
    published = level;
}

static void check(void)
{
    int l = sys_battery(&charging);
    if (l < 0 || l > 100)
        return;   /* axp_test misreads now and then; keep the last */
    level = charging ? 500 : l;
    if (level != published) {
        dbg("battery %d%s", l, charging ? " charging" : "");
        publish();
        /* covers sees .lowBat when the game ends and powers off */
        if (!charging && cfg.exit_at > 0 && l > 0 && l <= cfg.exit_at &&
            sys_pid("retroarch") && ra_autosave_enabled()) {
            file_write("/tmp/.lowBat", "");
            ra_cmd("QUIT");
        }
    }
    screen_warning(!charging && cfg.warn_at > 0 && level < cfg.warn_at);
}

void battery_init(void)
{
    checked_at = sampled_at = now_ms();
    check();
    activity a;
    classify(&a);
    begin(&a, sampled_at);
}

void battery_tick(void)
{
    uint32_t now = now_ms();
    if (now - checked_at < CHECK_MS)
        return;
    checked_at = now;
    check();
    sample(now);
}

void battery_close(void) { log_write(now_ms()); }
void battery_reload(void) { check(); }
int battery_level(void) { return level; }
bool battery_charging(void) { return charging; }
