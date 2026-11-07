#include "sys.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <spawn.h>
#include <libgen.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <math.h>
#include <signal.h>
#include <sound/asound.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cjson/cJSON.h>
#include <sqlite3.h>

#include "osd.h"

sys_settings cfg;

bool file_exists(const char *path)
{
    return access(path, F_OK) == 0;
}

bool file_is_regular(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

char *file_read(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc(n + 1);
    if (s && (long)fread(s, 1, n, f) != n) {
        free(s);
        s = NULL;
    }
    if (s)
        s[n] = '\0';
    fclose(f);
    return s;
}

bool file_write(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return false;
    fputs(text, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    return true;
}

bool file_mtime(const char *path, time_t *out)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return false;
    *out = st.st_mtime;
    return true;
}

bool file_copy(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb"), *out = in ? fopen(dst, "wb") : NULL;
    if (!out) {
        if (in)
            fclose(in);
        return false;
    }
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
        fwrite(buf, 1, n, out);
    fclose(in);
    fflush(out);
    fsync(fileno(out));
    fclose(out);
    return true;
}

static void trim(char *s)
{
    char *p = s;
    while (isspace((unsigned char)*p))
        p++;
    size_t n = strlen(p);
    while (n && isspace((unsigned char)p[n - 1]))
        p[--n] = '\0';
    if (n >= 2 && p[0] == '"' && p[n - 1] == '"') {
        p[n - 1] = '\0';
        p++;
    }
    memmove(s, p, strlen(p) + 1);
}

/* key<delim>value files: retroarch.cfg, .info files, app config.json one-liners */
bool file_key_value(const char *path, const char *key, char *out, size_t size, char delim)
{
    out[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char line[1024], k[1024];
    bool found = false;
    while (!found && fgets(line, sizeof(line), f)) {
        char *d = strchr(line, delim);
        if (!d)
            continue;
        *d = '\0';
        snprintf(k, sizeof(k), "%s", line);
        trim(k);
        if (strcmp(k, key) != 0)
            continue;
        snprintf(out, size, "%s", d + 1);
        trim(out);
        found = true;
    }
    fclose(f);
    return found;
}

/* The list rewritten through a sibling temp file and renamed into place */
static void rewrite_lines(const char *path, int drop_line, const char *prepend)
{
    FILE *in = fopen(path, "r");
    if (!in)
        return;
    char tmp[1200];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *out = fopen(tmp, "w");
    if (!out) {
        fclose(in);
        return;
    }
    if (prepend)
        fputs(prepend, out);
    char line[4096];
    int n = 0;
    while (fgets(line, sizeof(line), in))
        if (++n != drop_line)
            fputs(line, out);
    fclose(in);
    fflush(out);
    fsync(fileno(out));
    fclose(out);
    rename(tmp, path);
}

void file_delete_line(const char *path, int line_no) { rewrite_lines(path, line_no, NULL); }
void file_prepend_line(const char *path, const char *line) { rewrite_lines(path, 0, line); }

char *file_read_line(const char *path, int line_no)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    char line[4096];
    char *result = NULL;
    for (int n = 1; fgets(line, sizeof(line), f); n++)
        if (n == line_no) {
            result = strdup(line);
            break;
        }
    fclose(f);
    return result;
}

bool flag_get(const char *dir, const char *name)
{
    char p[600];
    snprintf(p, sizeof(p), "%s%s", dir, name);
    return file_exists(p);
}

void flag_set(const char *dir, const char *name, bool on)
{
    char p[600];
    snprintf(p, sizeof(p), "%s%s", dir, name);
    if (on) {
        if (!file_exists(p))
            file_write(p, "");
    }
    else
        remove(p);
}

/* Onion's FNV1A_Pippip_Yurii: the rom screens are named by it, so the same
 * bytes must come out. It reads up to 8 bytes past the string's end. */
uint32_t sys_hash(const char *s)
{
    size_t len = strlen(s);
    char *buf = calloc(len + 8, 1);
    memcpy(buf, s, len);
    const char *str = buf;
    const uint32_t PRIME = 591798841;
    uint64_t h = 14695981039346656037ULL;
    if (len > 8) {
        size_t cycles = ((len - 1) >> 4) + 1;
        size_t head = len - (cycles << 3);
        for (; cycles--; str += 8) {
            uint64_t a, b;
            memcpy(&a, str, 8);
            memcpy(&b, str + head, 8);
            h = (h ^ a) * PRIME;
            h = (h ^ b) * PRIME;
        }
    }
    else {
        uint64_t a;
        memcpy(&a, str, 8);
        a = (a << ((8 - len) << 3)) >> ((8 - len) << 3);
        if (len == 0)
            a = 0;
        h = (h ^ a) * PRIME;
    }
    free(buf);
    uint32_t h32 = (uint32_t)(h ^ (h >> 32));
    return h32 ^ (h32 >> 16);
}

/* Onion's display name from a file name: no extension, underscores to
 * spaces, a leading "12. " list number dropped, text in () and [] dropped */
void sys_clean_name(char *out, size_t size, const char *file_name)
{
    char work[1024];
    snprintf(work, sizeof(work), "%s", file_name);
    char *dot = strrchr(work, '.');
    if (dot && dot != work)
        *dot = '\0';
    for (char *p = work; *p; p++)
        if (*p == '_')
            *p = ' ';
    char *start = work;
    char *first_dot = strchr(work, '.');
    if (first_dot) {
        char *p = work;
        while (isdigit((unsigned char)*p) && p < first_dot)
            p++;
        if (p == first_dot) {
            start = first_dot + 1;
            if (*start == ' ')
                start++;
        }
    }
    size_t o = 0;
    int depth = 0;
    for (char *p = start; *p && o + 1 < size; p++) {
        if (*p == '(' || *p == '[')
            depth++;
        else if (*p == ')' || *p == ']') {
            if (depth)
                depth--;
        }
        else if (!depth)
            out[o++] = *p;
    }
    out[o] = '\0';
    trim(out);
}

void sys_time_string(char *out, size_t size, int seconds)
{
    int h = seconds / 3600, m = (seconds % 3600) / 60, s = seconds % 60;
    if (h)
        snprintf(out, size, "%dh %dm", h, m);
    else if (m)
        snprintf(out, size, "%dm %ds", m, s);
    else
        snprintf(out, size, "%ds", s);
}

static bool json_int(cJSON *o, const char *key, int *out)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    if (!cJSON_IsNumber(v))
        return false;
    *out = v->valueint;
    return true;
}

static void json_str(cJSON *o, const char *key, char *out, size_t size)
{
    cJSON *v = o ? cJSON_GetObjectItem(o, key) : NULL;
    if (cJSON_IsString(v))
        snprintf(out, size, "%s", v->valuestring);
}

static cJSON *json_load(const char *path)
{
    char *text = file_read(path);
    if (!text)
        return NULL;
    cJSON *o = cJSON_Parse(text);
    free(text);
    return o;
}

static bool config_int(const char *name, int *out)
{
    char p[600];
    snprintf(p, sizeof(p), CONFIG_DIR "%s", name);
    char *t = file_read(p);
    if (!t)
        return false;
    *out = atoi(t);
    free(t);
    return true;
}

void sys_settings_load(void)
{
    sys_settings d = {
        .volume = 20, .brightness = 7, .sleep_timer = 0, .vibration = 2, .haptics = true,
        .warn_at = 15, .language = "en.lang",
        .mainui_single = 1, .mainui_long = 2, .mainui_double = 0,
        .ingame_single = 1, .ingame_long = 2, .ingame_double = 3,
    };
    cfg = d;
    cfg.mute = config_flag(".muteVolume");
    cfg.disable_standby = config_flag(".disableStandby");
    cfg.rec_hotkey = config_flag(".recHotkey");
    cfg.haptics = !config_flag(".noMenuHaptics");
    if (config_flag(".noVibration"))
        cfg.vibration = 0;
    config_int("vibration", &cfg.vibration);
    config_int("battery/warnAt", &cfg.warn_at);
    if (config_flag(".noBatteryWarning"))
        cfg.warn_at = 0;
    if (config_flag(".menuInverted")) {
        cfg.ingame_single = 2;
        cfg.ingame_long = 1;
    }
    if (config_flag(".noGameSwitcher")) {
        cfg.mainui_single = 0;
        cfg.ingame_single = 2;
        cfg.ingame_long = 0;
    }

    cJSON *keymap = json_load(CONFIG_DIR "keymap.json");
    json_int(keymap, "mainui_single_press", &cfg.mainui_single);
    json_int(keymap, "mainui_long_press", &cfg.mainui_long);
    json_int(keymap, "mainui_double_press", &cfg.mainui_double);
    json_int(keymap, "ingame_single_press", &cfg.ingame_single);
    json_int(keymap, "ingame_long_press", &cfg.ingame_long);
    json_int(keymap, "ingame_double_press", &cfg.ingame_double);
    json_str(keymap, "mainui_button_x", cfg.button_x, sizeof(cfg.button_x));
    json_str(keymap, "mainui_button_y", cfg.button_y, sizeof(cfg.button_y));
    cJSON_Delete(keymap);

    cJSON *sys = json_load(SYSTEM_JSON);
    json_int(sys, "vol", &cfg.volume);
    json_int(sys, "bgmvol", &cfg.bgm_volume);
    json_int(sys, "brightness", &cfg.brightness);
    json_int(sys, "hibernate", &cfg.sleep_timer);
    json_int(sys, "lumination", &cfg.lumination);
    json_int(sys, "hue", &cfg.hue);
    json_int(sys, "saturation", &cfg.saturation);
    json_int(sys, "contrast", &cfg.contrast);
    json_int(sys, "audiofix", &cfg.audiofix);
    json_str(sys, "language", cfg.language, sizeof(cfg.language));
    cJSON_Delete(sys);
}

/* vol and brightness into system.json, mute as its flag, and
 * settings_changed for the file's other readers. MainUI does not watch the
 * flag: it reads the file only as it starts */
void sys_settings_save(void)
{
    cJSON *sys = json_load(SYSTEM_JSON);
    if (sys) {
        bool changed = false;
        int v;
        if (json_int(sys, "vol", &v) && v != cfg.volume) {
            cJSON_SetNumberValue(cJSON_GetObjectItem(sys, "vol"), cfg.volume);
            changed = true;
        }
        if (json_int(sys, "brightness", &v) && v != cfg.brightness) {
            cJSON_SetNumberValue(cJSON_GetObjectItem(sys, "brightness"), cfg.brightness);
            changed = true;
        }
        if (changed) {
            char *text = cJSON_Print(sys);
            file_write(SYSTEM_JSON, text);
            free(text);
            temp_flag_set("settings_changed", true);
        }
        cJSON_Delete(sys);
    }
    config_flag_set(".muteVolume", cfg.mute);
}

/* chutney_snd's volume control: the amplifier's -60..30 dB, as 0..90 */
#define GAIN_FLOOR -60
#define GAIN_CEIL 30

static void volume_raw(int value, bool relative)
{
    int fd = open("/dev/snd/controlC0", O_RDWR);
    if (fd < 0)
        return;
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    strcpy((char *)v.id.name, "Master Playback Volume");
    if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &v) < 0) {
        close(fd);
        return;
    }
    int prev = (int)v.value.integer.value[0] + GAIN_FLOOR;
    value = relative ? prev + value : value + GAIN_FLOOR;
    if (value > GAIN_CEIL)
        value = GAIN_CEIL;
    if (value < GAIN_FLOOR)
        value = GAIN_FLOOR;
    if (value != prev) {
        v.value.integer.value[0] = value - GAIN_FLOOR;
        ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v);
    }
    close(fd);
}

void sys_set_volume(int volume)
{
    if (volume < 0)
        volume = 0;
    if (volume > 20)
        volume = 20;
    volume_raw(volume ? (int)lround(48 * log10(1 + volume)) : 0, false);
}

void sys_volume_boost(int delta) { volume_raw(delta, true); }

#define PWM_DIR "/sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/"

void sys_set_brightness(int level)
{
    char s[16];
    snprintf(s, sizeof(s), "%d", (int)lround(3.0 * exp(0.350656 * level)));
    file_write(PWM_DIR "pwm0/duty_cycle", s);
}

static const int rumble_ms[] = {0, 50, 100, 150};

void sys_rumble(int ms)
{
    if (!cfg.vibration || !ms)
        return;
    ms = ms * rumble_ms[cfg.vibration > 3 ? 3 : cfg.vibration] / 100;
    file_write("/sys/class/gpio/export", "48");
    file_write("/sys/class/gpio/gpio48/direction", "out");
    file_write("/sys/class/gpio/gpio48/value", "0");
    usleep(ms * 1000);
    file_write("/sys/class/gpio/gpio48/value", "1");
}

/* the cpuclock applet: prints the clock, sets it when given one */
void sys_cpu_clock(int delta, char *out, size_t size)
{
    char cmd[64], line[64] = "";
    FILE *p = popen("cpuclock", "r");
    if (p) {
        if (!fgets(line, sizeof(line), p))
            line[0] = '\0';
        pclose(p);
    }
    int clock = atoi(line) + delta;
    if (clock < 500 || clock > 1800) {
        snprintf(out, size, "CPU clock out of range");
        return;
    }
    snprintf(cmd, sizeof(cmd), "cpuclock %d", clock);
    p = popen(cmd, "r");
    if (p) {
        if (!fgets(line, sizeof(line), p))
            line[0] = '\0';
        pclose(p);
    }
    snprintf(out, size, "CPU clock set to %d MHz", atoi(line));
}

/* axp_test prints {"battery":N, "voltage":N, "charging":N}; 3 is charging */
int sys_battery(bool *charging)
{
    char line[128] = "";
    FILE *p = popen("axp_test", "r");
    if (!p)
        return -1;
    if (!fgets(line, sizeof(line), p))
        line[0] = '\0';
    pclose(p);
    int percent = -1, chg = 0;
    sscanf(line, "{\"battery\":%d, \"voltage\":%*d, \"charging\":%d}", &percent, &chg);
    if (charging)
        *charging = chg == 3;
    return percent;
}

/* AXP registers 0x78-0x7d in one read: battery voltage, charge current,
 * discharge current, 12 bits each (the high byte, then the low nibble),
 * 1.1 mV and 1 mA a step. On USB the system runs off VBUS, which the AXP223
 * does not measure: the discharge current reads 0 there. */
bool sys_battery_power(int *mv, int *ma)
{
    static int fd = -1;
    if (fd < 0 && (fd = open("/dev/i2c-1", O_RDWR)) < 0)
        return false;
    unsigned char reg = 0x78, b[6];
    struct i2c_msg rd[2] = {{.addr = 0x34, .flags = 0, .len = 1, .buf = &reg},
                            {.addr = 0x34, .flags = I2C_M_RD, .len = sizeof(b), .buf = b}};
    struct i2c_rdwr_ioctl_data rdd = {.msgs = rd, .nmsgs = 2};
    if (ioctl(fd, I2C_RDWR, &rdd) < 0)
        return false;
    *mv = ((b[0] << 4) | (b[1] & 0xf)) * 11 / 10;
    *ma = (b[4] << 4) | (b[5] & 0xf);
    return true;
}

/* AXP register 0x36: power key off time to its longest, 10 s */
void sys_device_init(void)
{
    int fd = open("/dev/i2c-1", O_RDWR);
    if (fd < 0)
        return;
    ioctl(fd, I2C_TIMEOUT, 5);
    ioctl(fd, I2C_RETRIES, 1);
    unsigned char reg = 0x36, val = 0;
    struct i2c_msg rd[2] = {{.addr = 0x34, .flags = 0, .len = 1, .buf = &reg},
                            {.addr = 0x34, .flags = I2C_M_RD, .len = 1, .buf = &val}};
    struct i2c_rdwr_ioctl_data rdd = {.msgs = rd, .nmsgs = 2};
    if (ioctl(fd, I2C_RDWR, &rdd) >= 0) {
        unsigned char buf[2] = {0x36, (unsigned char)(val | 3)};
        struct i2c_msg wr = {.addr = 0x34, .flags = 0, .len = 2, .buf = buf};
        struct i2c_rdwr_ioctl_data wrd = {.msgs = &wr, .nmsgs = 1};
        ioctl(fd, I2C_RDWR, &wrd);
    }
    close(fd);
}

pid_t sys_pid(const char *comm)
{
    DIR *d = opendir("/proc");
    if (!d)
        return 0;
    struct dirent *e;
    pid_t found = 0;
    char path[300], name[64];
    while (!found && (e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0]))
            continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        if (fgets(name, sizeof(name), f)) {
            name[strcspn(name, "\n")] = '\0';
            if (strcmp(name, comm) == 0)
                found = atoi(e->d_name);
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

/* Onion's rule: a launch command on the card means a game or an app is in
 * front, else MainUI if it runs. covers (packages/covers) is the launcher
 * as MainUI is: Menu's actions end it the same way. */
enum sys_state sys_state(pid_t *pid)
{
    pid_t p = 0;
    enum sys_state s = STATE_UNKNOWN;
    if (file_exists(CMD_TO_RUN)) {
        char *cmd = file_read(CMD_TO_RUN);
        bool ra = cmd && (strstr(cmd, "retroarch") || strstr(cmd, SDCARD "/Emu/") || strstr(cmd, SDCARD "/RApp/"));
        free(cmd);
        if (ra && ((p = sys_pid("retroarch")) || (p = sys_pid("ra32"))))
            s = STATE_GAME;
        else if ((p = sys_pid("drastic")))
            s = STATE_DRASTIC;
        else
            s = STATE_APP;
    }
    else if ((p = sys_pid("MainUI")) || (p = sys_pid("covers")))
        s = STATE_MAINUI;
    else if ((p = sys_pid("advmenu")))
        s = STATE_ADVMENU;
    else
        s = STATE_APP;
    if (pid)
        *pid = p;
    return s;
}

void sys_kill_mainui(pid_t pid)
{
    if (pid <= 0)
        return;
    kill(pid, SIGTERM);
    for (int i = 0; i < 250 && kill(pid, 0) == 0; i++)
        usleep(20000);
    if (kill(pid, 0) == 0)
        kill(pid, SIGKILL);
}

void sys_terminate_apps(void)
{
    DIR *d = opendir("/proc");
    if (!d)
        return;
    struct dirent *e;
    char path[300], name[64];
    pid_t self = getpid();
    while ((e = readdir(d))) {
        if (!isdigit((unsigned char)e->d_name[0]))
            continue;
        pid_t pid = atoi(e->d_name);
        if (pid <= 2 || pid == self)
            continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f || !fgets(name, sizeof(name), f)) {
            if (f)
                fclose(f);
            continue;
        }
        fclose(f);
        name[strcspn(name, "\n")] = '\0';
        if (strcmp(name, "sh") == 0 || strcmp(name, "runtime.sh") == 0 || strcmp(name, "updater") == 0 ||
            strcmp(name, "MainUI") == 0 || strcmp(name, "tee") == 0 || strncmp(name, "audioserver", 11) == 0 ||
            strcmp(name, "osd") == 0 || strncmp(name, "s6-", 3) == 0 || strcmp(name, "sshd") == 0 ||
            strcmp(name, "dropbear") == 0 || strcmp(name, "wpa_supplicant") == 0 || strcmp(name, "udhcpc") == 0 ||
            strcmp(name, "mdevd") == 0 || strcmp(name, "sleep") == 0)
            continue;
        kill(pid, SIGTERM);
    }
    closedir(d);
}

void sys_run(const char *cmd)
{
    char line[1024];
    snprintf(line, sizeof(line), "%s &", cmd);
    if (system(line) != 0)
        dbg("run: %s failed to start", cmd);
}

const char *sys_recent_list(void)
{
    return SDCARD "/Roms/recentlist.json";
}

void sys_write_cmd(const char *cmd)
{
    file_write(CMD_TO_RUN, cmd);
}

/* ---- the covers service (onion/services): a game is an instance of the
 * games service, covers the launcher while none runs ---- */

#define SV_COVERS "/run/service/covers"
#define SV_GAMES "/run/service/games"

extern char **environ;

bool sys_supervised(void)
{
    return file_exists(SV_GAMES);
}

static int run_wait(char *const argv[])
{
    pid_t pid;
    int st;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) != 0) {
        dbg("%s: %s", argv[0], strerror(errno));
        return -1;
    }
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Down through s6, not a kill: s6 restarts a killed covers, which then
 * reads the switcher's keys as its own */
void sys_covers(bool up)
{
    char *argv[] = { S6_BIN "/s6-svc", up ? "-u" : "-d", SV_COVERS, NULL };
    run_wait(argv);
}

/* Must match covers' game_name (packages/covers/game.c): the path under
 * Roms with '%', '/', space and control bytes as %XX */
static bool instance_name(const char *rom, char *out, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    const char *roms = SDCARD "/Roms/";
    size_t n = 0;
    if (strncmp(rom, roms, strlen(roms)) != 0)
        return false;
    for (const char *p = rom + strlen(roms); *p; p++) {
        unsigned char c = *p;
        if (c == '%' || c == '/' || c <= ' ' || c == 0x7f) {
            if (n + 4 > size)
                return false;
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
        }
        else {
            if (n + 2 > size)
                return false;
            out[n++] = c;
        }
    }
    out[n] = '\0';
    return n > 0 && n < NAME_MAX - 16;
}

static char play_name[NAME_MAX + 1];
static bool play_running;

/* A running game goes down by s6's signal, so its finish leaves covers down
 * and its RetroArch saves on the SIGTERM. A game whose run is RetroArch
 * itself (a core override) exits 0 on it, and that finish brings covers up:
 * covers is taken down again after the games are gone. */
static void *play_main(void *arg)
{
    DIR *d = opendir(SV_GAMES "/instances");
    struct dirent *e;
    if (d) {
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.')
                continue;
            char sv[PATH_MAX];
            snprintf(sv, sizeof(sv), SV_GAMES "/instances/%s", e->d_name);
            char *down[] = { S6_BIN "/s6-svc", "-wD", "-T", "20000", "-d", sv, NULL };
            char *del[] = { S6_BIN "/s6-instance-delete", "-t", "3000", SV_GAMES, e->d_name, NULL };
            run_wait(down);
            run_wait(del);
        }
        closedir(d);
    }
    char *covers[] = { S6_BIN "/s6-svc", "-wD", "-T", "10000", "-d", SV_COVERS, NULL };
    char *create[] = { S6_BIN "/s6-instance-create", "-t", "5000", SV_GAMES, play_name, NULL };
    run_wait(covers);
    if (run_wait(create) != 0) {
        dbg("play: the games service did not take %s", play_name);
        sys_covers(true);
    }
    __atomic_store_n(&play_running, false, __ATOMIC_RELEASE);
    return NULL;
}

/* MainUI's rompath runs through Emu/<X>/../../Roms, which covers --run
 * refuses: the instance is named for the real path. That path is cut to
 * Roms/<platform>/<entry>, the game as covers names it: for a folder game
 * the list holds the .cue or .m3u inside, and covers --run looks up the
 * Emu config by the platform folder. */
static bool sys_play(const char *rom)
{
    char real[PATH_MAX], *p;
    pthread_t t;
    if (!realpath(rom, real)) {
        dbg("play: %s: %s", rom, strerror(errno));
        return false;
    }
    if (!strncmp(real, SDCARD "/Roms/", strlen(SDCARD "/Roms/")) &&
        (p = strchr(real + strlen(SDCARD "/Roms/"), '/')) && (p = strchr(p + 1, '/')))
        *p = '\0';
    if (!instance_name(real, play_name, sizeof(play_name))) {
        dbg("play: %s: not a game under " SDCARD "/Roms", rom);
        return false;
    }
    if (__atomic_exchange_n(&play_running, true, __ATOMIC_ACQ_REL))
        return true;
    if (pthread_create(&t, NULL, play_main, NULL) != 0) {
        __atomic_store_n(&play_running, false, __ATOMIC_RELEASE);
        return false;
    }
    pthread_detach(t);
    return true;
}

/* The index-th game of the list (apps skipped) moved to the top of the
 * list and launched as an instance of the games service */
 * the top of the list and launched. Under the covers service an instance of
 * the games service; under runtime.sh the launch command, quick_switch set
 * when it was not at the top already, the state auto-loaded. */
bool sys_resume_game(int index)
{
    const char *path = sys_recent_list();
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool done = false;
    char line[4096];
    int n = 0, games = -1;
    while (fgets(line, sizeof(line), f)) {
        n++;
        cJSON *o = cJSON_Parse(line);
        if (!o)
            continue;
        cJSON *type = cJSON_GetObjectItem(o, "type");
        if (!cJSON_IsNumber(type) || (type->valueint != 5 && type->valueint != 17)) {
            cJSON_Delete(o);
            continue;
        }
        char rom[1024] = "", launch[1024] = "";
        json_str(o, "rompath", rom, sizeof(rom));
        json_str(o, "launch", launch, sizeof(launch));
        cJSON_Delete(o);
        char *colon = strchr(rom, ':');
        if (colon) {
            *colon = '\0';
            snprintf(launch, sizeof(launch), "%s", rom);
            memmove(rom, colon + 1, strlen(colon + 1) + 1);
        }
        if (!file_exists(rom) || !file_exists(launch))
            continue;
        if (++games != index)
            continue;
        fclose(f);
        f = NULL;
        remove(SWITCHER_FLAG);
        if (n > 1) {
            char *entry = file_read_line(path, n);
            if (entry) {
                file_prepend_line(path, entry);
                file_delete_line(path, n + 1);
                free(entry);
            }
        }
        if (sys_supervised()) {
            sync();
            done = sys_play(rom);
            break;
        }
        char cmd[2200];
        snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", launch, rom);
        if (n > 1)
            temp_flag_set("quick_switch", true);
        sys_write_cmd(cmd);
        temp_flag_set("force_auto_load_state", true);
        sync();
        done = true;
        break;
    }
    if (f)
        fclose(f);
    return done;
}

#define PLAY_DB SDCARD "/Saves/CurrentProfile/play_activity/play_activity_db.sqlite"

static int sql_int(const char *db_path, const char *sql, int bind_count, const char *bind1)
{
    sqlite3 *db;
    int result = 0;
    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return 0;
    }
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK) {
        if (bind_count)
            sqlite3_bind_text(st, 1, bind1, -1, SQLITE_STATIC);
        if (sqlite3_step(st) == SQLITE_ROW)
            result = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return result;
}

/* RetroArch's runtime logs count only frames the core ran and never read the
 * wall clock, which jumps here (no RTC, then ntp), so they win over the
 * activity tracker's database. A content played on two cores has a log under each. */
#define RUNTIME_LOGS SDCARD "/Saves/CurrentProfile/lists/playlists/logs"

/* RetroArch's content name: the file name, or the member of a .zip or .7z,
 * without its extension */
static void runtime_log_name(const char *rompath, char *out, size_t size)
{
    const char *name = strrchr(rompath, '/');
    name = name ? name + 1 : rompath;
    const char *member = strstr(name, ".zip#");
    if (!member)
        member = strstr(name, ".7z#");
    if (member)
        name = strchr(member, '#') + 1;
    snprintf(out, size, "%s", name);
    char *dot = strrchr(out, '.');
    if (dot)
        *dot = '\0';
}

/* "runtime": "1:54:26"; -1 without a readable one */
static int runtime_log_seconds(const char *path)
{
    char *text = file_read(path);
    if (!text)
        return -1;
    cJSON *json = cJSON_Parse(text);
    free(text);
    cJSON *runtime = cJSON_GetObjectItem(json, "runtime");
    unsigned h, m, s;
    int seconds = -1;
    if (cJSON_IsString(runtime) && sscanf(runtime->valuestring, "%u:%u:%u", &h, &m, &s) == 3)
        seconds = h * 3600 + m * 60 + s;
    cJSON_Delete(json);
    return seconds;
}

/* the content's time over every core's log; -1 when none has one */
static int runtime_log_time(const char *name)
{
    DIR *cores = opendir(RUNTIME_LOGS);
    if (!cores)
        return -1;
    int total = -1;
    struct dirent *c;
    char path[1600];
    while ((c = readdir(cores))) {
        if (c->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), RUNTIME_LOGS "/%s/%s.lrtl", c->d_name, name);
        int t = runtime_log_seconds(path);
        if (t >= 0)
            total = (total < 0 ? 0 : total) + t;
    }
    closedir(cores);
    return total;
}

typedef struct {
    char name[256];
    int seconds;
} logged_content;

static int logged_find(const logged_content *logs, int count, const char *name)
{
    for (int i = 0; i < count; i++)
        if (!strcmp(logs[i].name, name))
            return i;
    return -1;
}

/* per content, RetroArch's logs or else the database; contents under a
 * minute are left out */
int sys_total_play_time(void)
{
    logged_content *logs = NULL;
    int count = 0, cap = 0;
    DIR *cores = opendir(RUNTIME_LOGS);
    struct dirent *c;
    while (cores && (c = readdir(cores))) {
        if (c->d_name[0] == '.')
            continue;
        char dir[600];
        snprintf(dir, sizeof(dir), RUNTIME_LOGS "/%s", c->d_name);
        DIR *d = opendir(dir);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            char name[256], path[900];
            snprintf(name, sizeof(name), "%s", e->d_name);
            char *ext = strrchr(name, '.');
            if (!ext || strcmp(ext, ".lrtl"))
                continue;
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            int t = runtime_log_seconds(path);
            if (t < 0)
                continue;
            *ext = '\0';
            int i = logged_find(logs, count, name);
            if (i < 0) {
                if (count == cap) {
                    cap = cap ? cap * 2 : 64;
                    logs = realloc(logs, cap * sizeof(*logs));
                }
                i = count++;
                snprintf(logs[i].name, sizeof(logs[i].name), "%s", name);
                logs[i].seconds = 0;
            }
            logs[i].seconds += t;
        }
        if (d)
            closedir(d);
    }
    if (cores)
        closedir(cores);

    int total = 0;
    for (int i = 0; i < count; i++)
        if (logs[i].seconds > 60)
            total += logs[i].seconds;

    sqlite3 *db;
    if (sqlite3_open_v2(PLAY_DB, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
        sqlite3_stmt *st;
        if (sqlite3_prepare_v2(db,
                               "SELECT rom.file_path, SUM(play_activity.play_time) FROM play_activity "
                               "JOIN rom ON rom.id = play_activity.rom_id GROUP BY play_activity.rom_id;",
                               -1, &st, NULL) == SQLITE_OK) {
            while (sqlite3_step(st) == SQLITE_ROW) {
                const char *file_path = (const char *)sqlite3_column_text(st, 0);
                int t = sqlite3_column_int(st, 1);
                char name[256];
                if (!file_path || t <= 60)
                    continue;
                runtime_log_name(file_path, name, sizeof(name));
                if (logged_find(logs, count, name) < 0)
                    total += t;
            }
            sqlite3_finalize(st);
        }
    }
    sqlite3_close(db);
    free(logs);
    return total;
}

/* RetroArch's logs, or the database's row by its path relative to Roms/, as
 * the activity tracker stores it */
int sys_play_time(const char *rompath)
{
    char name[256];
    runtime_log_name(rompath, name, sizeof(name));
    int logged = runtime_log_time(name);
    if (logged >= 0)
        return logged;

    char *real = realpath(rompath, NULL);
    const char *rel = real ? real : rompath;
    const char *roms = strstr(rel, "/Roms/");
    if (roms)
        rel = roms + 6;
    char like[1100];
    snprintf(like, sizeof(like), "%%%s", rel);
    int t = sql_int(PLAY_DB,
                    "SELECT SUM(play_time) FROM play_activity WHERE rom_id = (SELECT id FROM rom WHERE file_path LIKE ?1 LIMIT 1);",
                    1, like);
    free(real);
    return t;
}

/* MainUI's list cache beside the rom's folder: <dir>/<name>_cache6.db (or
 * _cache2.db) with a <name>_roms table; the display name is pinyin in 6, disp in 2 */
bool sys_cached_name(const char *rompath, char *out, size_t size)
{
    char *real = realpath(rompath, NULL);
    char dir[1024], name[1024], db[2100];
    snprintf(dir, sizeof(dir), "%s", real ? real : rompath);
    free(real);
    char *slash = strrchr(dir, '/');
    if (!slash)
        return false;
    *slash = '\0';
    const char *rel = strstr(rompath, "/Roms/");
    rel = rel ? rel + 6 : rompath;
    while (strlen(dir) > 16) {
        slash = strrchr(dir, '/');
        snprintf(name, sizeof(name), "%s", slash ? slash + 1 : dir);
        int version = 0;
        snprintf(db, sizeof(db), "%s/%s_cache6.db", dir, name);
        if (file_is_regular(db))
            version = 6;
        else {
            snprintf(db, sizeof(db), "%s/%s_cache2.db", dir, name);
            if (file_is_regular(db))
                version = 2;
        }
        if (version) {
            sqlite3 *h;
            bool found = false;
            if (sqlite3_open_v2(db, &h, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
                char *sql = sqlite3_mprintf("SELECT %s FROM %q_roms WHERE path LIKE '%%%q' LIMIT 1;",
                                            version == 6 ? "pinyin" : "disp", name, rel);
                sqlite3_stmt *st;
                if (sqlite3_prepare_v2(h, sql, -1, &st, NULL) == SQLITE_OK) {
                    if (sqlite3_step(st) == SQLITE_ROW && sqlite3_column_text(st, 0)) {
                        snprintf(out, size, "%s", (const char *)sqlite3_column_text(st, 0));
                        found = true;
                    }
                    sqlite3_finalize(st);
                }
                sqlite3_free(sql);
            }
            sqlite3_close(h);
            return found;
        }
        if (!slash || strcmp(name, "Roms") == 0)
            break;
        *slash = '\0';
    }
    return false;
}

static char *lang[400];

void sys_lang_load(void)
{
    const char *dirs[] = {SDCARD "/miyoo/app/lang_backup", SDCARD "/miyoo/app/lang", LANG_FALLBACK_DIR};
    char path[1024];
    cJSON *o = NULL;
    for (int pass = 0; !o && pass < 2; pass++)
        for (int i = 0; !o && i < 3; i++) {
            snprintf(path, sizeof(path), "%s/%s", dirs[i], pass ? "en.lang" : cfg.language);
            o = json_load(path);
        }
    if (!o)
        return;
    char key[8];
    for (int i = 0; i < 400; i++) {
        snprintf(key, sizeof(key), "%d", i);
        cJSON *v = cJSON_GetObjectItem(o, key);
        free(lang[i]);
        lang[i] = cJSON_IsString(v) ? strdup(v->valuestring) : NULL;
    }
    cJSON_Delete(o);
}

const char *sys_lang(int key, const char *fallback)
{
    return key >= 0 && key < 400 && lang[key] ? lang[key] : fallback;
}

#define RA_PORT 55355

static int ra_socket(struct sockaddr_in *addr, int timeout_ms)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port = htons(RA_PORT);
    addr->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    struct timeval tv = {.tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

int ra_cmd(const char *cmd)
{
    struct sockaddr_in addr;
    int fd = ra_socket(&addr, 0);
    if (fd < 0)
        return -1;
    int r = sendto(fd, cmd, strlen(cmd), 0, (struct sockaddr *)&addr, sizeof(addr)) < 0 ? -1 : 0;
    close(fd);
    return r;
}

int ra_query(const char *cmd, char *reply, size_t size, int timeout_ms)
{
    struct sockaddr_in addr;
    int fd = ra_socket(&addr, timeout_ms);
    if (fd < 0)
        return -1;
    ssize_t n = -1;
    if (sendto(fd, cmd, strlen(cmd), 0, (struct sockaddr *)&addr, sizeof(addr)) >= 0)
        n = recvfrom(fd, reply, size - 1, 0, NULL, NULL);
    close(fd);
    if (n < 0)
        return -1;
    reply[n] = '\0';
    return 0;
}

/* "GET_STATUS PLAYING game_boy_advance,Pokemon - Emerald Rouge,crc32=..." */
int ra_status(char *content_info, int size, int timeout_ms)
{
    char reply[1200];
    if (ra_query("GET_STATUS", reply, sizeof(reply), timeout_ms) != 0)
        return 0;
    char *state = strchr(reply, ' ');
    if (!state)
        return 0;
    state++;
    char *info = strchr(state, ' ');
    if (info) {
        *info++ = '\0';
        info[strcspn(info, "\n")] = '\0';
    }
    if (content_info)
        snprintf(content_info, size, "%s", info ? info : "");
    if (strcmp(state, "PLAYING") == 0)
        return 1;
    if (strcmp(state, "PAUSED") == 0)
        return 2;
    if (strcmp(state, "CONTENTLESS") == 0)
        return 3;
    return 0;
}

bool ra_autosave_enabled(void)
{
    char v[32];
    return file_key_value(RETROARCH_CFG, "savestate_auto_save", v, sizeof(v), '=') && strcmp(v, "true") == 0;
}
