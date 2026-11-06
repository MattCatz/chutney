/* Tweaks' rows as Onion's Tweaks keeps them, in .tmp_update/config: a flag
 * is a file that exists (and its "<flag>_" twin removed), a number or a time
 * a file holding it, a Menu button action a key of keymap.json. osd rereads
 * them all on /tmp/settings_changed. */
 * acts at once (the blue light filter, SSH, the PWM, the LCD voltage) runs
 * build (FTP, HTTP, Samba, Telnet, VNC, the hotspot), the screen recorder (no
 * encoder loaded), the time zone (the clock service does not apply it), and
 * the RetroArch and tools rows. */
#include "tweaks.h"

#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CONFIG    "/mnt/SDCARD/.tmp_update/config/"
#define KEYMAP    CONFIG "keymap.json"
#define BLUELIGHT SCRIPT_DIR "/blue_light.sh"
#define PWM_PERIOD "/sys/class/pwm/pwmchip0/pwm0/period"

extern char **environ;

enum { FLAG, NUM, KEY, TIME, LCD };

typedef struct {
    const char *label;
    int kind;
    const char *key;
    int n;                     /* how many values; 2 with labels NULL is Off/On */
    const char *const *labels;
    int def;                   /* the value when nothing is stored */
    int step;                  /* NUM: what is stored is value * step */
    bool invert;               /* FLAG: the flag's file means Off */
    void (*apply)(int v);
} tweak_t;

static void sh(const char *cmd)
{
    char *argv[] = { "sh", "-c", (char *)cmd, NULL };
    pid_t pid;
    if (posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ))
        fprintf(stderr, "covers: %s: %s\n", cmd, strerror(errno));
}

static void blf_state(int v)
{
    if (v) {
        sh(BLUELIGHT " enable");
    } else {
        remove("/tmp/.blfOn");
        sh(BLUELIGHT " set_default");
    }
}

static bool flag(const char *key);

static void blf_level(int v)
{
    (void)v;
    if (flag(".blfOn") || !access("/tmp/.blfOn", F_OK)) sh(BLUELIGHT " set_intensity");
}

static void set_flag(const char *key, bool on);

static void blf_schedule(int v)
{
    if (v) {
        remove("/tmp/.blfIgnoreSchedule");
        sh(BLUELIGHT " check");
    } else {
        set_flag(".blfOn", false);
        remove("/tmp/.blfOn");
        sh(BLUELIGHT " set_default");
    }
}

static void ssh_apply(int v)
{
    (void)v;
    sh(SCRIPT_DIR "/network/update_networking.sh ssh toggle");
}

/* backlight.sh's: the period file takes the frequency */
static void pwm_apply(int v)
{
    FILE *f = fopen(PWM_PERIOD, "w");
    if (!f) return;
    fprintf(f, "%d", (v + 1) * 100);
    fclose(f);
}

/* The AXP's LCD rail, register 0x21: 0x0e is stock, each step below it
 * 0.1 V less. The file holds the register, which lcdvolt.sh sets at boot
 * the same way. */
static void lcd_apply(int v)
{
    char cmd[160];
    if (v) snprintf(cmd, sizeof cmd, AXP " 21 %x && " AXP " 10 +02 && " AXP " 12 +80", 0x0e - v);
    else snprintf(cmd, sizeof cmd, AXP " 21 0e");
    sh(cmd);
}

static const char *const apps[] = { "MainUI", "GameSwitcher", "RetroArch", "AdvanceMENU" };
static const char *const warn[] = { "Off", "< 5%", "< 10%", "< 15%", "< 20%", "< 25%" };
static const char *const save_exit[] = { "Off", "< 1%", "< 2%", "< 3%", "< 4%", "< 5%" };
static const char *const strength[] = { "Off", "Low", "Normal", "High" };
static const char *const ingame[] = { "Off", "GameSwitcher", "Exit to menu", "Quick switch", "Quick menu" };
static const char *const launcher[] = { "Context menu", "GameSwitcher", "Resume game" };
static const char *const power[] = { "Standby", "Shutdown" };
static const char *const blue[] = { "1/5", "2/5", "3/5", "4/5", "5/5" };
static const char *const pwm[] = { "100 Hz", "200 Hz", "300 Hz", "400 Hz", "500 Hz", "600 Hz", "700 Hz", "800 Hz", "900 Hz", "1000 Hz" };
static const char *const lcd[] = { "Off", "-0.1 V", "-0.2 V", "-0.3 V", "-0.4 V" };

static const tweak_t sys_rows[] = {
    { "Auto-resume last game", FLAG, ".noAutoStart", 2, NULL, 1, 0, true },
    { "Start application", NUM, "startup/app", 4, apps, 0, 1 },
    { "Low battery warning", NUM, "battery/warnAt", 6, warn, 2, 5 },
    { "Low battery: save & exit", NUM, "battery/exitAt", 6, save_exit, 4, 1 },
    { "Vibration", NUM, "vibration", 4, strength, 2, 1 },
};
static const tweak_t button_rows[] = {
    { "Menu vibration", FLAG, ".noMenuHaptics", 2, NULL, 1, 0, true },
    { "Menu in game", KEY, "ingame_single_press", 5, ingame, 1 },
    { "Menu in game, held", KEY, "ingame_long_press", 5, ingame, 2 },
    { "Menu in game, twice", KEY, "ingame_double_press", 5, ingame, 3 },
    { "Menu in launcher", KEY, "mainui_single_press", 3, launcher, 1 },
    { "Menu in launcher, held", KEY, "mainui_long_press", 3, launcher, 0 },
    { "Menu in launcher, twice", KEY, "mainui_double_press", 3, launcher, 2 },
    { "Power button", FLAG, ".disableStandby", 2, power, 0 },
    { "CPU clock hotkeys", FLAG, ".cpuClockHotkey", 2, NULL, 0 },
};
static const tweak_t net_rows[] = {
    { "SSH", FLAG, ".sshState", 2, NULL, 0, 0, false, ssh_apply },
    { "Services in game", FLAG, ".keepServicesAlive", 2, NULL, 0 },
};
static const tweak_t blue_rows[] = {
    { "Filter", FLAG, ".blfOn", 2, NULL, 0, 0, false, blf_state },
    { "Strength", NUM, "display/blueLightLevel", 5, blue, 0, 1, false, blf_level },
    { "Schedule", FLAG, ".blf", 2, NULL, 0, 0, false, blf_schedule },
    { "On at", TIME, "display/blueLightTime", 96, NULL, 80 },
    { "Off at", TIME, "display/blueLightTimeOff", 96, NULL, 32 },
};
static const tweak_t adv_rows[] = {
    { "PWM frequency", NUM, ".pwmfrequency", 10, pwm, 7, 1, false, pwm_apply },
    { "LCD undervolt", LCD, ".lcdvolt", 5, lcd, 0, 0, false, lcd_apply },
    { "Logging", FLAG, ".logging", 2, NULL, 0 },
};

static const struct { const char *name; const tweak_t *rows; int n; } sections[] = {
    { "System", sys_rows, sizeof sys_rows / sizeof *sys_rows },
    { "Buttons", button_rows, sizeof button_rows / sizeof *button_rows },
    { "Network", net_rows, sizeof net_rows / sizeof *net_rows },
    { "Blue light filter", blue_rows, sizeof blue_rows / sizeof *blue_rows },
    { "Advanced", adv_rows, sizeof adv_rows / sizeof *adv_rows },
};

/* ---- the files ---- */

static bool flag(const char *key)
{
    char path[PATH_MAX];
    snprintf(path, sizeof path, CONFIG "%s", key);
    return !access(path, F_OK);
}

static void touch(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

static void set_flag(const char *key, bool on)
{
    char path[PATH_MAX], twin[PATH_MAX];
    snprintf(path, sizeof path, CONFIG "%s", key);
    snprintf(twin, sizeof twin, CONFIG "%s_", key);
    if (on) touch(path);
    else remove(path);
    if (on) remove(twin);
    else touch(twin);
}

static bool read_text(const char *key, char *out, size_t size)
{
    char path[PATH_MAX];
    FILE *f;
    snprintf(path, sizeof path, CONFIG "%s", key);
    if (!(f = fopen(path, "r"))) return false;
    bool ok = fgets(out, (int)size, f) != NULL;
    fclose(f);
    if (ok) out[strcspn(out, "\r\n")] = 0;
    return ok;
}

static void write_text(const char *key, const char *text)
{
    char path[PATH_MAX], *slash;
    FILE *f;
    snprintf(path, sizeof path, CONFIG "%s", key);
    if ((slash = strrchr(path, '/'))) {
        *slash = 0;
        mkdir(path, 0755);
        *slash = '/';
    }
    if (!(f = fopen(path, "w"))) {
        fprintf(stderr, "covers: %s: %s\n", path, strerror(errno));
        return;
    }
    fputs(text, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}

static cJSON *keymap_read(void)
{
    char buf[4096];
    FILE *f = fopen(KEYMAP, "r");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    cJSON *root = cJSON_Parse(buf);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        root = cJSON_CreateObject();
    }
    return root;
}

static void keymap_write(const char *key, int v)
{
    cJSON *root = keymap_read();
    char *text;
    FILE *f;
    cJSON_DeleteItemFromObjectCaseSensitive(root, key);
    cJSON_AddNumberToObject(root, key, v);
    text = cJSON_Print(root);
    cJSON_Delete(root);
    if ((f = fopen(KEYMAP ".new", "w"))) {
        fputs(text, f);
        fflush(f);
        fsync(fileno(f));
        fclose(f);
        if (rename(KEYMAP ".new", KEYMAP)) fprintf(stderr, "covers: %s: %s\n", KEYMAP, strerror(errno));
    }
    free(text);
}

/* ---- the rows ---- */

static const tweak_t *row(int s, int r)
{
    return &sections[s].rows[r];
}

int tweaks_sections(void)
{
    return sizeof sections / sizeof *sections;
}

const char *tweaks_section(int s)
{
    return sections[s].name;
}

int tweaks_rows(int s)
{
    return sections[s].n;
}

const char *tweaks_label(int s, int r)
{
    return row(s, r)->label;
}

int tweaks_choices(int s, int r)
{
    return row(s, r)->n;
}

int tweaks_get(int s, int r)
{
    const tweak_t *t = row(s, r);
    char text[32];
    int v = t->def, h, m;

    switch (t->kind) {
    case FLAG:
        v = flag(t->key) != t->invert;
        if (t->apply == blf_state && !access("/tmp/.blfOn", F_OK)) v = 1;   /* the schedule turned it on */
        return v;
    case NUM:
        if (read_text(t->key, text, sizeof text)) v = atoi(text) / t->step;
        break;
    case KEY: {
        cJSON *root = keymap_read();
        const cJSON *j = cJSON_GetObjectItemCaseSensitive(root, t->key);
        if (cJSON_IsNumber(j)) v = j->valueint;
        cJSON_Delete(root);
        break;
    }
    case TIME:
        if (read_text(t->key, text, sizeof text) && sscanf(text, "%d:%d", &h, &m) == 2) v = h * 4 + m / 15;
        break;
    case LCD:
        v = 0;
        if (read_text(t->key, text, sizeof text)) {
            int reg = (int)strtol(text, NULL, 16);
            if (reg >= 0x0a && reg <= 0x0e) v = 0x0e - reg;
        }
        break;
    }
    return v < 0 || v >= t->n ? t->def : v;
}

void tweaks_text(int s, int r, int v, char *out, size_t size)
{
    const tweak_t *t = row(s, r);
    if (t->kind == TIME) snprintf(out, size, "%02d:%02d", v / 4, v % 4 * 15);
    else if (t->labels) snprintf(out, size, "%s", t->labels[v]);
    else snprintf(out, size, "%s", v ? "On" : "Off");
}

void tweaks_set(int s, int r, int v)
{
    const tweak_t *t = row(s, r);
    char text[32];

    switch (t->kind) {
    case FLAG: set_flag(t->key, v != t->invert); break;
    case NUM:
        snprintf(text, sizeof text, "%d", v * t->step);
        write_text(t->key, text);
        break;
    case KEY: keymap_write(t->key, v); break;
    case TIME:
        snprintf(text, sizeof text, "%02d:%02d", v / 4, v % 4 * 15);
        write_text(t->key, text);
        break;
    case LCD:
        if (v) {
            snprintf(text, sizeof text, "%x", 0x0e - v);
            write_text(t->key, text);
        } else {
            set_flag(t->key, false);
        }
        break;
    }
    if (t->apply) t->apply(v);
    touch("/tmp/settings_changed");
}
