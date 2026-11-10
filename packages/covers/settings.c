/* The settings panel. A change goes into system.json atomically
 * (network-watch brings Wi-Fi in line on the rename) and touches
 * /tmp/settings_changed, on which osd rereads the file. The backlight is set
 * here too: osd's reread does not apply the brightness. Nothing on this tree
 * applies Display's four values. httpd outlives covers if covers dies with
 * File Server open. */
#include "settings.h"
#include "kb.h"
#include "library.h"
#include "tweaks.h"
#include "wifi.h"

#include <cjson/cJSON.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define SDCARD      "/mnt/SDCARD"
#define SYSTEM_JSON SDCARD "/system.json"
#define PWM_DUTY    "/sys/devices/soc0/soc/1f003400.pwm/pwm/pwmchip0/pwm0/duty_cycle"
#define MAX_LANG    64
#define ROW_W       460

enum {
    S_SHUTDOWN, S_BRIGHTNESS, S_WIFI, S_RETROARCH, S_FILESERVER, S_SCRAPE, S_TWEAKS, S_ABOUT,
    S_DISPLAY, S_LANGUAGE, S_SLEEP, S_LUMINATION, S_HUE, S_SATURATION, S_CONTRAST, S_COUNT,
};

typedef struct {
    const char *label;
    const char *key;   /* its system.json number, NULL for an action or a page */
    int hi, def;       /* the range is 0 to hi; def is stock's for a missing value */
} setting_t;

static const setting_t defs[S_COUNT] = {
    [S_SHUTDOWN] = { "Shutdown" },
    [S_BRIGHTNESS] = { "Brightness", "brightness", 10, 7 },
    [S_WIFI] = { "Wi-Fi", "wifi", 1, 0 },
    [S_RETROARCH] = { "RetroArch" },
    [S_FILESERVER] = { "File Server" },
    [S_SCRAPE] = { "Scrape covers" },
    [S_DISPLAY] = { "Display" },
    [S_TWEAKS] = { "Tweaks" },
    [S_LANGUAGE] = { "Language" },
    [S_SLEEP] = { "Sleep timer", "hibernate", 30, 0 },
    [S_ABOUT] = { "About device" },
    [S_LUMINATION] = { "Lumination", "lumination", 20, 7 },
    [S_HUE] = { "Hue", "hue", 20, 10 },
    [S_SATURATION] = { "Saturation", "saturation", 20, 10 },
    [S_CONTRAST] = { "Contrast", "contrast", 20, 10 },
};

static const int sleep_steps[] = { 0, 5, 15, 30 };

enum { PAGE_MAIN, PAGE_DISPLAY, PAGE_ABOUT, PAGE_WIFI, PAGE_TWEAKS, PAGE_TWEAK, PAGE_SHARE, PAGE_SCRAPE, PAGE_CREDS,
       PAGE_LOG };

extern char **environ;

static lv_obj_t *panel;
static int page = -1;         /* -1: closed */
static int sel;
static int kinds[32], nkinds;   /* a kind from S_COUNT on is Tweaks section kind - S_COUNT */
#define TROW (S_COUNT + 32)     /* a kind from here is a Tweaks row: TROW + section * 16 + row */
static int val[S_COUNT];
static bool confirm;          /* Shutdown has had its first A */
static int tsec;              /* PAGE_TWEAK's section */
static const char *run;       /* what settings_key hands covers to launch */
static void (*cover_changed)(const char *rel);

typedef struct { char *file, *name; } lang_t;

static lang_t langs[MAX_LANG];
static int nlangs = -1, lang;  /* -1: not yet listed */

/* ---- system.json ---- */

static char *slurp(const char *path, size_t max)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *s = malloc(max + 1);
    size_t n = s ? fread(s, 1, max, f) : 0;
    fclose(f);
    if (s) s[n] = 0;
    return s;
}

/* An empty object when the file is missing; NULL when it is there but not
 * an object, which a write must then leave alone */
static cJSON *sys_read(void)
{
    char *text = slurp(SYSTEM_JSON, 1 << 20);
    if (!text) return errno == ENOENT ? cJSON_CreateObject() : NULL;
    cJSON *root = cJSON_Parse(text);
    free(text);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static void sys_write(const char *key, cJSON *v)
{
    cJSON *root = sys_read();
    if (!root) {
        fprintf(stderr, "covers: %s is damaged; %s not saved\n", SYSTEM_JSON, key);
        cJSON_Delete(v);
        return;
    }
    while (cJSON_GetObjectItemCaseSensitive(root, key)) cJSON_DeleteItemFromObjectCaseSensitive(root, key);
    cJSON_AddItemToObject(root, key, v);
    char *text = cJSON_Print(root);
    cJSON_Delete(root);

    FILE *f = fopen(SYSTEM_JSON ".new", "w");
    if (!f) {
        fprintf(stderr, "covers: %s: %s\n", SYSTEM_JSON ".new", strerror(errno));
        free(text);
        return;
    }
    fputs(text, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    free(text);
    if (rename(SYSTEM_JSON ".new", SYSTEM_JSON)) {
        fprintf(stderr, "covers: %s: %s\n", SYSTEM_JSON, strerror(errno));
        return;
    }
    int fd = open("/tmp/settings_changed", O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

static void backlight(int level)
{
    FILE *f = fopen(PWM_DUTY, "w");
    if (!f) return;
    fprintf(f, "%d", (int)lround(3.0 * exp(0.350656 * level)));   /* Onion's curve, as osd's */
    fclose(f);
}

static void set_value(int kind, int v)
{
    val[kind] = v;
    if (kind == S_BRIGHTNESS) backlight(v);
    sys_write(defs[kind].key, cJSON_CreateNumber(v));
}

/* ---- languages: the "lang" name at the top of each .lang file ---- */

static int by_lang_name(const void *a, const void *b)
{
    return strcasecmp(((const lang_t *)a)->name, ((const lang_t *)b)->name);
}

static void list_langs(void)
{
    /* MainUI's order: an earlier folder wins a file name */
    const char *dirs[] = { SDCARD "/miyoo/app/lang_backup", SDCARD "/miyoo/app/lang", LANG_DIR };
    nlangs = 0;
    for (size_t d = 0; d < sizeof dirs / sizeof *dirs; d++) {
        DIR *dir = opendir(dirs[d]);
        struct dirent *e;
        if (!dir) continue;
        while ((e = readdir(dir)) && nlangs < MAX_LANG) {
            size_t n = strlen(e->d_name);
            bool dup = false;
            if (n <= 5 || strcmp(e->d_name + n - 5, ".lang")) continue;
            for (int i = 0; i < nlangs; i++) dup |= !strcmp(langs[i].file, e->d_name);
            if (dup) continue;

            char path[PATH_MAX], *text, *p, *q;
            snprintf(path, sizeof path, "%s/%s", dirs[d], e->d_name);
            if (!(text = slurp(path, 512))) continue;
            if ((p = strstr(text, "\"lang\"")) && (p = strchr(p + 6, '"')) && (q = strchr(p + 1, '"'))) {
                *q = 0;
                langs[nlangs].file = strdup(e->d_name);
                langs[nlangs++].name = strdup(p + 1);
            }
            free(text);
        }
        closedir(dir);
    }
    qsort(langs, nlangs, sizeof *langs, by_lang_name);
}

/* ---- the values, read on each opening: osd changes them too ---- */

static void load(void)
{
    cJSON *root = sys_read();
    for (int k = 0; k < S_COUNT; k++) {
        const cJSON *v;
        if (!defs[k].key) continue;
        v = cJSON_GetObjectItemCaseSensitive(root, defs[k].key);
        val[k] = cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint <= defs[k].hi ? v->valueint : defs[k].def;
    }
    if (nlangs < 0) list_langs();
    const cJSON *l = cJSON_GetObjectItemCaseSensitive(root, "language");
    const char *file = cJSON_IsString(l) ? l->valuestring : "en.lang";
    lang = -1;
    for (int i = 0; i < nlangs; i++)
        if (!strcmp(langs[i].file, file)) lang = i;
    cJSON_Delete(root);
}

/* ---- About device ---- */

static void read_line(const char *path, char *out, size_t size)
{
    char *s = slurp(path, size - 1);
    snprintf(out, size, "%s", s && *s ? s : "Unknown");
    out[strcspn(out, "\r\n")] = 0;
    free(s);
}

static void wlan_address(char *out, size_t size)
{
    struct ifaddrs *ifa, *i;
    snprintf(out, size, "Not connected");
    if (getifaddrs(&ifa)) return;
    for (i = ifa; i; i = i->ifa_next)
        if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, "wlan0"))
            inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, size);
    freeifaddrs(ifa);
}

static int about_lines(char lines[][2][64])
{
    char model[16], s[64];
    struct statvfs fs;
    int n = 0;

    read_line("/tmp/deviceModel", model, sizeof model);
    snprintf(lines[n][0], 64, "Model");
    snprintf(lines[n++][1], 64, "%s", !strcmp(model, "354") ? "Miyoo Mini Plus" : !strcmp(model, "283") ? "Miyoo Mini"
                                     : !strcmp(model, "285") ? "Miyoo Mini Flip" : model);
    snprintf(lines[n][0], 64, "Serial");
    read_line("/tmp/deviceSN", lines[n++][1], 64);
    snprintf(lines[n][0], 64, "Chutney");
    read_line(SDCARD "/.tmp_update/onionVersion/version.txt", lines[n++][1], 64);
    snprintf(lines[n][0], 64, "Storage");
    if (!statvfs(SDCARD, &fs))
        snprintf(lines[n][1], 64, "%.1f GB free of %.1f GB", (double)fs.f_bavail * fs.f_frsize / 1e9,
                 (double)fs.f_blocks * fs.f_frsize / 1e9);
    else
        snprintf(lines[n][1], 64, "Unknown");
    n++;
    snprintf(lines[n][0], 64, "Battery");
    read_line("/tmp/percBat", s, sizeof s);
    snprintf(lines[n++][1], 64, "%s%s", s, strcmp(s, "Unknown") ? "%" : "");
    snprintf(lines[n][0], 64, "Wi-Fi");
    wlan_address(lines[n++][1], 64);
    return n;
}

/* ---- drawing ---- */

static void row_style(lv_obj_t *r, bool on)
{
    lv_obj_set_style_bg_color(r, on ? lv_palette_main(LV_PALETTE_BLUE) : lv_color_hex(0x202028), 0);
}

static lv_obj_t *row_create(const char *name)
{
    lv_obj_t *r = lv_obj_create(panel), *l;
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, ROW_W, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x202028), 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(r, 12, 0);
    lv_obj_set_style_pad_ver(r, 6, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(r, false);
    for (int i = 0; i < 2; i++) {
        l = lv_label_create(r);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, i ? lv_color_hex(0xb0b0b8) : lv_color_white(), 0);
        lv_label_set_text(l, i ? "" : name);
    }
    return r;
}

static void wifi_texts(void);
static void wifi_page(void);
static void share_texts(void);
static void share_page(void);
static void share_stop(void);
static void scrape_texts(void);
static void scrape_page(void);
static void scrape_stop(void);
static void scrape_choose(void);
static bool extract_get(void);
static void extract_set(bool on);
static void creds_texts(void);
static void creds_page(void);
static void kb_open_cred(int i);
static void log_page(void);

/* The Tweaks row on row i of the page, if it is one */
static bool tweak_at(int i, int *s, int *r)
{
    if (page == PAGE_TWEAK) {
        *s = tsec;
        *r = i;
        return true;
    }
    if (kinds[i] < TROW) return false;
    *s = (kinds[i] - TROW) / 16;
    *r = (kinds[i] - TROW) % 16;
    return true;
}

static bool scraping_page(int p)
{
    return p == PAGE_SCRAPE || p == PAGE_CREDS || p == PAGE_LOG;
}

static bool adjustable(int kind)
{
    if (kind >= S_COUNT) return false;
    return (defs[kind].key && kind != S_WIFI) || kind == S_LANGUAGE;
}

static void value_text(int kind, char *s, size_t size)
{
    if (kind >= S_COUNT) {
        snprintf(s, size, LV_SYMBOL_RIGHT);
        return;
    }
    switch (kind) {
    case S_SHUTDOWN: snprintf(s, size, "%s", confirm ? "Press A again" : ""); return;
    case S_RETROARCH:
    case S_FILESERVER:
    case S_SCRAPE: *s = 0; return;
    case S_WIFI: {
        char ip[32] = "Off";
        if (val[kind]) wlan_address(ip, sizeof ip);
        snprintf(s, size, "%s  " LV_SYMBOL_RIGHT, ip);
        return;
    }
    case S_SLEEP:
        if (val[kind]) snprintf(s, size, "%d min", val[kind]);
        else snprintf(s, size, "Off");
        return;
    case S_LANGUAGE: snprintf(s, size, "%s", lang >= 0 ? langs[lang].name : "Unknown"); return;
    case S_DISPLAY:
    case S_TWEAKS:
    case S_ABOUT: snprintf(s, size, LV_SYMBOL_RIGHT); return;
    default: snprintf(s, size, "%d", val[kind]); return;
    }
}

static void refresh(void)
{
    if (page == PAGE_ABOUT) return;
    if (page == PAGE_WIFI) {
        wifi_texts();
        return;
    }
    if (page == PAGE_SHARE) {
        share_texts();
        return;
    }
    if (page == PAGE_SCRAPE) {
        scrape_texts();
        return;
    }
    if (page == PAGE_CREDS) {
        creds_texts();
        return;
    }
    if (page == PAGE_LOG) return;
    for (int i = 0; i < nkinds; i++) {
        lv_obj_t *r = lv_obj_get_child(panel, i);
        char v[96], s[128];
        bool arrows;
        int ts, tr;
        if (tweak_at(i, &ts, &tr)) {
            tweaks_text(ts, tr, tweaks_get(ts, tr), v, sizeof v);
            arrows = true;
        } else {
            value_text(kinds[i], v, sizeof v);
            arrows = adjustable(kinds[i]);
        }
        if (i == sel && arrows) snprintf(s, sizeof s, LV_SYMBOL_LEFT " %s " LV_SYMBOL_RIGHT, v);
        else snprintf(s, sizeof s, "%s", v);
        lv_label_set_text(lv_obj_get_child(r, 1), s);
        row_style(r, i == sel);
    }
}

static void show_page(int p)
{
    if (page == PAGE_SHARE && p != PAGE_SHARE) share_stop();
    if (scraping_page(page) && !scraping_page(p)) scrape_stop();
    page = p;
    sel = 0;
    confirm = false;
    lv_obj_set_scrollbar_mode(panel, p == PAGE_LOG ? LV_SCROLLBAR_MODE_ON : LV_SCROLLBAR_MODE_OFF);
    nkinds = 0;
    lv_obj_clean(panel);
    lv_obj_scroll_to_y(panel, 0, LV_ANIM_OFF);
    if (p == PAGE_WIFI) {
        wifi_page();
    } else if (p == PAGE_SHARE) {
        share_page();
    } else if (p == PAGE_SCRAPE) {
        scrape_page();
    } else if (p == PAGE_CREDS) {
        creds_page();
    } else if (p == PAGE_LOG) {
        log_page();
    } else if (p == PAGE_ABOUT) {
        char lines[8][2][64];
        int n = about_lines(lines);
        for (int i = 0; i < n; i++)
            lv_label_set_text(lv_obj_get_child(row_create(lines[i][0]), 1), lines[i][1]);
    } else if (p == PAGE_TWEAK) {
        for (nkinds = 0; nkinds < tweaks_rows(tsec); nkinds++) row_create(tweaks_label(tsec, nkinds));
    } else {
        int lo = p == PAGE_MAIN ? S_SHUTDOWN : p == PAGE_TWEAKS ? S_DISPLAY : S_LUMINATION;
        int hi = p == PAGE_MAIN ? S_ABOUT : p == PAGE_TWEAKS ? S_SLEEP : S_CONTRAST;
        for (int k = lo; k <= hi; k++) {
            kinds[nkinds++] = k;
            row_create(defs[k].label);
        }
        for (int t = 0; p == PAGE_DISPLAY && t < tweaks_sections(); t++)
            for (int r = 0; tweaks_place(t) == DISPLAY_ROWS && r < tweaks_rows(t); r++) {
                kinds[nkinds++] = TROW + t * 16 + r;
                row_create(tweaks_label(t, r));
            }
        for (int t = 0; p != PAGE_MAIN && t < tweaks_sections(); t++) {
            if (tweaks_place(t) != (p == PAGE_TWEAKS ? TWEAKS_LINK : DISPLAY_LINK)) continue;
            kinds[nkinds++] = S_COUNT + t;
            row_create(tweaks_section(t));
        }
    }
    lv_obj_center(panel);
    refresh();
}

/* ---- the Wi-Fi page: row 0 the switch, row 1 the status, then the networks ---- */

#define NET_ROW 2

static wifi_net_t nets[WIFI_MAX];
static int nnets;
static wifi_status_t wst;
static char tried[136];       /* the network last joined from here, escaped */
static bool renewed;          /* udhcpc was asked for this association's lease */
static char note[96];         /* shown as the status a while */
static uint32_t note_until;
static unsigned ticks;
static wifi_net_t joining;

static void say(const char *msg)
{
    snprintf(note, sizeof note, "%s", msg);
    note_until = lv_tick_get() + 3000;
}

static const char *net_name(const char *essid)
{
    for (int i = 0; i < nnets; i++)
        if (!strcmp(nets[i].essid, essid)) return nets[i].ssid;
    return essid;
}

static void status_text(char *s, size_t size)
{
    const char *st = wst.state;
    if (lv_tick_get() < note_until) snprintf(s, size, "%s", note);
    else if (!val[S_WIFI]) snprintf(s, size, "Off");
    else if (!*st) snprintf(s, size, "Starting...");
    else if (*tried && strcmp(st, "COMPLETED") && wifi_refused(tried))
        snprintf(s, size, "%s: wrong password?", net_name(tried));
    else if (!strcmp(st, "COMPLETED")) snprintf(s, size, "Connected to %s", net_name(wst.essid));
    else if (!strcmp(st, "SCANNING")) snprintf(s, size, "Scanning...");
    else if (strstr(st, "ASSOC") || strstr(st, "AUTH") || strstr(st, "HANDSHAKE"))
        snprintf(s, size, "Connecting to %s...", net_name(*tried ? tried : wst.essid));
    else snprintf(s, size, "Not connected");
}

static void wifi_texts(void)
{
    char s[160], ip[32];
    lv_obj_t *r = lv_obj_get_child(panel, 0);
    snprintf(s, sizeof s, sel == 0 ? LV_SYMBOL_LEFT " %s " LV_SYMBOL_RIGHT : "%s", val[S_WIFI] ? "On" : "Off");
    lv_label_set_text(lv_obj_get_child(r, 1), s);
    row_style(r, sel == 0);

    r = lv_obj_get_child(panel, 1);
    status_text(s, sizeof s);
    lv_label_set_text(lv_obj_get_child(r, 0), s);
    wlan_address(ip, sizeof ip);
    lv_label_set_text(lv_obj_get_child(r, 1), strcmp(wst.state, "COMPLETED") || !strcmp(ip, "Not connected") ? "" : ip);

    for (int i = 0; i < nnets; i++) {
        const wifi_net_t *n = &nets[i];
        int pct = 2 * (n->signal + 100);
        pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
        r = lv_obj_get_child(panel, NET_ROW + i);
        snprintf(s, sizeof s, "%s%s%d%%",
                 !strcmp(wst.state, "COMPLETED") && !strcmp(wst.essid, n->essid) ? LV_SYMBOL_OK " " : "",
                 n->saved ? "Saved  " : !n->supported ? "Unsupported  " : !n->secured ? "Open  " : "", pct);
        lv_label_set_text(lv_obj_get_child(r, 1), s);
        row_style(r, sel == NET_ROW + i);
    }
    lv_obj_scroll_to_view(lv_obj_get_child(panel, sel), LV_ANIM_OFF);
}

static lv_obj_t *wifi_row(const char *name, int name_w)
{
    lv_obj_t *r = row_create(name), *l = lv_obj_get_child(r, 0);
    lv_obj_set_width(l, name_w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return r;
}

/* The network rows anew, the selection kept on its network */
static void wifi_rows(const wifi_net_t *now, int n)
{
    char keep[136] = "";
    if (sel >= NET_ROW) snprintf(keep, sizeof keep, "%s", nets[sel - NET_ROW].essid);
    while ((int)lv_obj_get_child_count(panel) > NET_ROW) lv_obj_delete(lv_obj_get_child(panel, NET_ROW));
    memcpy(nets, now, n * sizeof *now);
    nnets = n;
    if (sel >= NET_ROW) sel = nnets ? NET_ROW : 0;
    for (int i = 0; i < nnets; i++) {
        wifi_row(nets[i].ssid, 230);
        if (*keep && !strcmp(nets[i].essid, keep)) sel = NET_ROW + i;
    }
}

static void wifi_poll(void)
{
    wifi_net_t now[WIFI_MAX];
    char ip[32];
    int n = 0;
    memset(&wst, 0, sizeof wst);
    if (val[S_WIFI]) wifi_status(&wst);
    if (*wst.state) {
        if (ticks++ % 10 == 0) wifi_scan();
        n = wifi_networks(now, WIFI_MAX);
    }
    wlan_address(ip, sizeof ip);
    if (strcmp(wst.state, "COMPLETED")) renewed = false;
    else if (!renewed && !strcmp(ip, "Not connected")) {
        wifi_renew();
        renewed = true;
    }
    if (n != nnets || memcmp(now, nets, n * sizeof *now)) wifi_rows(now, n);
    wifi_texts();
}

static void scrape_tick(void);

static void wifi_tick(lv_timer_t *t)
{
    (void)t;
    if (page == PAGE_WIFI && !kb_shown()) wifi_poll();
    if (page == PAGE_SHARE) share_texts();
    if (scraping_page(page)) scrape_tick();
}

static void wifi_page(void)
{
    nnets = 0;
    ticks = 0;
    row_create(defs[S_WIFI].label);
    lv_obj_t *r = wifi_row("", 250);
    lv_obj_set_style_text_color(lv_obj_get_child(r, 0), lv_color_hex(0xb0b0b8), 0);
    wifi_poll();
}

static void wifi_toggle(void)
{
    set_value(S_WIFI, !val[S_WIFI]);
    *tried = 0;
    wifi_poll();
}

static int kb_cred = -1;      /* the credential being typed, or -1: a Wi-Fi password */

static void kb_closed(void)
{
    kb_cred = -1;
    lv_obj_set_hidden(panel, false);
}

static bool kb_done(const char *text);

static void kb_open_text(const char *title, const char *text)
{
    lv_obj_set_hidden(panel, true);
    kb_show(title, text, kb_done, kb_closed);
}

static void kb_open(const wifi_net_t *n)
{
    char title[160];
    joining = *n;
    snprintf(title, sizeof title, "Password for %s", n->ssid);
    kb_open_text(title, "");
}

static void cred_get(int i, char *out, size_t size);
static void cred_set(int i, const char *value);
static const char *cred_label(int i);

static void kb_open_cred(int i)
{
    char v[256];
    cred_get(i, v, sizeof v);
    kb_open_text(cred_label(i), v);
    kb_cred = i;
}

static void join(const wifi_net_t *n, const char *password)
{
    if (!wifi_connect(n, password)) {
        say("Could not join the network");
        return;
    }
    snprintf(tried, sizeof tried, "%s", n->essid);
    renewed = false;
}

static void refresh(void);

/* runs before kb_closed, which clears kb_cred */
static bool kb_done(const char *pw)
{
    size_t len = strlen(pw);
    if (kb_cred >= 0) {
        cred_set(kb_cred, pw);
        refresh();
        return true;
    }
    if (len < 8 || len > 64 || (len == 64 && strspn(pw, "0123456789abcdefABCDEF") != 64)) {
        kb_title("A password is 8 to 63 characters");
        return false;
    }
    join(&joining, pw);
    wifi_poll();
    return true;
}

static void wifi_key(uint32_t k, bool fresh)
{
    const wifi_net_t *n = sel >= NET_ROW ? &nets[sel - NET_ROW] : NULL;
    int rows = NET_ROW + nnets;
    switch (k) {
    case LV_KEY_UP:
    case LV_KEY_DOWN:
        do sel = (sel + (k == LV_KEY_UP ? rows - 1 : 1)) % rows;
        while (sel == 1);
        break;
    case LV_KEY_LEFT:
    case LV_KEY_RIGHT:
        if (sel == 0) wifi_toggle();
        break;
    case 'a':
        if (!fresh) break;
        if (!n) wifi_toggle();
        else if (!n->supported) say("WEP and enterprise networks are not supported");
        else if (n->saved) join(n, NULL);
        else if (!n->secured) join(n, "");
        else kb_open(n);
        break;
    case 'y':
        if (fresh && n && n->saved) say(wifi_forget(n) ? "Forgotten" : "Could not forget it");
        break;
    default: break;
    }
    wifi_texts();
}

/* ---- File Server ---- */

static bool share_wifi;   /* Wi-Fi was turned on for the page */

/* SIGCHLD back to default: covers ignores it, which exec keeps, and s6-rc
 * would then never see its helpers exit and hold its lock for good */
static void s6rc(const char *dir, const char *svc)
{
    char *argv[] = { "/bin/s6-rc", "-b", (char *)dir, "change", (char *)svc, NULL };
    posix_spawnattr_t attr;
    sigset_t def;
    pid_t pid;
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigdefault(&attr, &def);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    if (posix_spawn(&pid, argv[0], NULL, &attr, argv, environ))
        fprintf(stderr, "covers: s6-rc %s %s: %s\n", dir, svc, strerror(errno));
    posix_spawnattr_destroy(&attr);
}

static void share_texts(void)
{
    char ip[32], url[48];
    wlan_address(ip, sizeof ip);
    bool up = strcmp(ip, "Not connected");
    snprintf(url, sizeof url, "http://%s", ip);
    lv_label_set_text(lv_obj_get_child(lv_obj_get_child(panel, 0), 1), up ? "On" : "Waiting for Wi-Fi...");
    lv_label_set_text(lv_obj_get_child(lv_obj_get_child(panel, 1), 1), up ? url : "");
    lv_label_set_text(lv_obj_get_child(lv_obj_get_child(panel, 2), 1), "HTTP, WebDAV");
}

/* system.json's switch, so network-watch brings up wpa_supplicant and
 * udhcpc too; httpd alone would bring up only the radio */
static void share_page(void)
{
    load();
    share_wifi = !val[S_WIFI];
    if (share_wifi) set_value(S_WIFI, 1);
    s6rc("-u", "httpd");
    row_create(defs[S_FILESERVER].label);
    row_create("Address");
    row_create("Protocols");
    row_create("Press B to exit");
    share_texts();
}

static void share_stop(void)
{
    s6rc("-d", "httpd");
    if (share_wifi) set_value(S_WIFI, 0);
    share_wifi = false;
}

/* A line amid space, w wide: flex has no margin for the space */
static void divider(lv_obj_t *parent, int32_t w)
{
    lv_obj_t *gap = lv_obj_create(parent), *line;
    lv_obj_remove_style_all(gap);
    lv_obj_set_size(gap, w, 14);
    line = lv_obj_create(gap);
    lv_obj_remove_style_all(line);
    lv_obj_set_size(line, w, 2);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x606068), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_center(line);
}

/* ---- Scrape covers ---- */

#define SCRAPE_ROWS 5                  /* the rows A acts on, then a divider */
#define SCRAPE_INFO (SCRAPE_ROWS + 1)  /* Progress, Imported, Found, Skipped, Not found */
#define SCRAPE_NOW  (SCRAPE_INFO + 5)  /* the last game, or what went wrong */
#define LOG_TAIL    8192               /* the end of the log the page shows */

enum { SC_IDLE, SC_WAITING, SC_RUNNING, SC_DONE };

static int scrape_state;
static pid_t scraper = -1;
static int scrape_fd = -1;    /* its stdout while SC_RUNNING */
static bool scrape_wifi;      /* Wi-Fi was turned on for the run */
static int scrape_total, scrape_seen, scrape_found, scrape_skipped, scrape_none;
static int import_total, import_seen, scrape_imported;
static bool importing;        /* the run is on Import/ yet: its import line came, its skipped line not */
static char scrape_buf[1024]; /* a line not yet whole */
static size_t scrape_len;
static char scrape_now[160], scrape_fail[160];

static bool wifi_up(void)
{
    char ip[32];
    wlan_address(ip, sizeof ip);
    return strcmp(ip, "Not connected");
}

/* The scraper with its stdout on *fd. SIGCHLD back to default: covers
 * ignores it, which exec keeps, and the scraper waits for 7z. */
static pid_t scraper_spawn(char *const argv[], int *fd)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t def;
    pid_t pid = -1;
    int p[2];

    if (pipe(p)) return -1;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, p[1], 1);
    posix_spawn_file_actions_addclose(&fa, p[0]);
    posix_spawn_file_actions_addclose(&fa, p[1]);
    sigemptyset(&def);
    sigaddset(&def, SIGCHLD);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigdefault(&attr, &def);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    if (posix_spawn(&pid, argv[0], &fa, &attr, argv, environ)) {
        pid = -1;
        close(p[0]);
    } else {
        *fd = p[0];
        fcntl(p[0], F_SETFD, FD_CLOEXEC);
    }
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    close(p[1]);
    return pid;
}

static void scrape_start(void)
{
    char *argv[] = { SCRAPER, NULL };
    if ((scraper = scraper_spawn(argv, &scrape_fd)) < 0) {
        snprintf(scrape_fail, sizeof scrape_fail, "%s: %s", SCRAPER, strerror(errno));
        scrape_state = SC_DONE;
        return;
    }
    fcntl(scrape_fd, F_SETFL, O_NONBLOCK);
    scrape_state = SC_RUNNING;
}

static void scrape_line(const char *l)
{
    const char *sp = strchr(l, ' '), *name;
    if (!sp) return;
    if (!strncmp(l, "import ", 7)) {
        import_total = atoi(sp + 1);
        importing = import_total > 0;
        return;
    }
    if (!strncmp(l, "imported ", 9) || !strncmp(l, "unknown ", 8) || !strncmp(l, "importerror ", 12)) {
        import_seen++;
        scrape_imported += !strncmp(l, "imported ", 9);
        snprintf(scrape_now, sizeof scrape_now, "%s", sp + 1);
        return;
    }
    if (!strncmp(l, "total ", 6)) {
        scrape_total = atoi(sp + 1);
        return;
    }
    if (!strncmp(l, "skipped ", 8)) {
        importing = false;
        scrape_skipped = atoi(sp + 1);
        return;
    }
    if (!strncmp(l, "fail ", 5)) {
        snprintf(scrape_fail, sizeof scrape_fail, "%s", sp + 1);
        return;
    }
    scrape_seen++;
    if (!strncmp(l, "screenscraper ", 14) || !strncmp(l, "retroachievements ", 18)) {
        scrape_found++;
        cover_changed(sp + 1);
    }
    else if (!strncmp(l, "none ", 5) || !strncmp(l, "noart ", 6)) scrape_none++;
    name = strchr(sp + 1, '/');
    snprintf(scrape_now, sizeof scrape_now, "%s", name ? name + 1 : sp + 1);
}

static void scrape_read(void)
{
    ssize_t r;
    while ((r = read(scrape_fd, scrape_buf + scrape_len, sizeof scrape_buf - 1 - scrape_len)) != 0) {
        char *nl, *p = scrape_buf;
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) return;
            break;
        }
        scrape_len += r;
        scrape_buf[scrape_len] = 0;
        while ((nl = strchr(p, '\n'))) {
            *nl = 0;
            scrape_line(p);
            p = nl + 1;
        }
        scrape_len -= p - scrape_buf;
        memmove(scrape_buf, p, scrape_len);
        if (scrape_len == sizeof scrape_buf - 1) scrape_len = 0;   /* a line too long to be ours */
    }
    close(scrape_fd);
    scrape_fd = -1;
    scraper = -1;
    scrape_state = SC_DONE;
}

static void set_row(int row, int col, const char *text)
{
    lv_label_set_text(lv_obj_get_child(lv_obj_get_child(panel, row), col), text);
}

static void scrape_texts(void)
{
    static const char *status[] = { "", "Waiting for Wi-Fi...", "Scraping...", "Done" };
    char s[64];
    bool in_import = importing && scrape_state == SC_RUNNING;
    set_row(0, 1, *scrape_fail ? "Failed" : in_import ? "Importing..." : status[scrape_state]);
    set_row(1, 1, extract_get() ? "On" : "Off");
    set_row(2, 1, confirm ? "Are you sure?" : "");
    set_row(3, 1, LV_SYMBOL_RIGHT);
    set_row(4, 1, LV_SYMBOL_RIGHT);
    if (in_import) snprintf(s, sizeof s, "%d of %d", import_seen, import_total);
    else if (scrape_state >= SC_RUNNING) snprintf(s, sizeof s, "%d of %d", scrape_seen, scrape_total);
    else *s = 0;
    set_row(SCRAPE_INFO, 1, s);
    snprintf(s, sizeof s, "%d", scrape_imported);
    set_row(SCRAPE_INFO + 1, 1, s);
    snprintf(s, sizeof s, "%d", scrape_found);
    set_row(SCRAPE_INFO + 2, 1, s);
    snprintf(s, sizeof s, "%d", scrape_skipped);
    set_row(SCRAPE_INFO + 3, 1, s);
    snprintf(s, sizeof s, "%d", scrape_none);
    set_row(SCRAPE_INFO + 4, 1, s);
    char now[176];
    snprintf(now, sizeof now, "> %s", *scrape_fail ? scrape_fail : scrape_now);
    set_row(SCRAPE_NOW, 0, now);
    for (int i = 0; i < SCRAPE_ROWS; i++) row_style(lv_obj_get_child(panel, i), i == sel);
}

static void scrape_page(void)
{
    static const char *acts[SCRAPE_ROWS] = { "Start", "Extract archives", "Invalidate all", "Credentials", "View Log" },
                      *info[] = { "Progress", "Imported", "Found", "Skipped", "Not found" };
    lv_obj_t *now;
    for (int i = 0; i < SCRAPE_ROWS; i++) row_create(acts[i]);
    divider(panel, ROW_W);
    for (size_t i = 0; i < sizeof info / sizeof *info; i++) row_create(info[i]);
    now = lv_obj_get_child(row_create(""), 0);
    lv_obj_set_width(now, ROW_W - 24);
    lv_label_set_long_mode(now, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_color(now, lv_color_hex(0xb0b0b8), 0);
    row_create("Press B to exit");
    nkinds = SCRAPE_ROWS;
}

static void scrape_tick(void)
{
    if (scrape_state == SC_WAITING && wifi_up()) scrape_start();
    if (scrape_state == SC_RUNNING) scrape_read();
    if (page == PAGE_SCRAPE) scrape_texts();
}

/* Wi-Fi on for the run as for File Server: system.json's switch */
static void scrape_begin(void)
{
    if (scrape_state == SC_WAITING || scrape_state == SC_RUNNING) return;
    scrape_total = scrape_seen = scrape_found = scrape_skipped = scrape_none = 0;
    import_total = import_seen = scrape_imported = 0;
    importing = false;
    scrape_len = 0;
    *scrape_now = *scrape_fail = 0;
    load();
    if (!val[S_WIFI]) {
        scrape_wifi = true;
        set_value(S_WIFI, 1);
    }
    scrape_state = SC_WAITING;
    scrape_tick();
}

/* Every game's cover deleted, by the scraper, which lists the games as
 * covers does; covers shows the change when it starts again */
static void scrape_invalidate(void)
{
    char *argv[] = { SCRAPER, "--invalidate", NULL }, out[64] = "";
    int fd, n = 0;
    ssize_t r;
    size_t len = 0;
    if (scraper_spawn(argv, &fd) < 0) {
        snprintf(scrape_now, sizeof scrape_now, "%s: %s", SCRAPER, strerror(errno));
        return;
    }
    while (len < sizeof out - 1 && (r = read(fd, out + len, sizeof out - 1 - len)) != 0)
        if (r > 0) len += r;
        else if (errno != EINTR) break;
    close(fd);
    out[len] = 0;
    if (sscanf(out, "invalidated %d", &n) == 1) {
        snprintf(scrape_now, sizeof scrape_now, "Deleted %d cover%s", n, n == 1 ? "" : "s");
        if (n) cover_changed(NULL);
    } else {
        snprintf(scrape_now, sizeof scrape_now, "Could not delete the covers");
    }
    *scrape_fail = 0;
}

static void scrape_choose(void)
{
    switch (sel) {
    case 0: scrape_begin(); return;
    case 1: extract_set(!extract_get()); return;   /* the next run's */
    case 2:
        if (scrape_state == SC_WAITING || scrape_state == SC_RUNNING) return;
        if (confirm) scrape_invalidate();
        confirm = !confirm;
        return;
    case 3: show_page(PAGE_CREDS); return;
    default: show_page(PAGE_LOG); return;
    }
}

static void log_block(lv_obj_t *box, const char *text)
{
    lv_obj_t *l = lv_label_create(box);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_label_set_text(l, text);
}

static bool log_result(const char *line)
{
    return !strncmp(line, "Found  ", 7) || !strncmp(line, "Not found  ", 11) || !strncmp(line, "No box art  ", 12) ||
           !strncmp(line, "Error  ", 7) || !strncmp(line, "Imported  ", 10) || !strncmp(line, "Unknown  ", 9);
}

/* The log's end as it is, scrolled to its last line, a divider after each
 * game's lines: its details, result and hash line. What is
 * wider than the panel scrolls sideways. */
static void log_page(void)
{
    char *text = slurp(SCRAPER_LOG, 1 << 20), *from = text, *block, *nl;
    lv_obj_t *box = lv_obj_create(panel);
    size_t n;
    bool first = true;
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, ROW_W, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(box, 12, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);
    if (!text || !*text) {
        log_block(box, "No log yet");
    } else {
        n = strlen(text);
        if (n > LOG_TAIL) from = text + n - LOG_TAIL;
        if (from != text && strchr(from, '\n')) from = strchr(from, '\n') + 1;   /* from a whole line */
        for (block = from; *from; from = nl + 1) {
            if (!(nl = strchr(from, '\n'))) nl = from + strlen(from) - 1;
            /* a block ends at a hash line, at a result with none after it, and at a count: "N to import",
             * "N games to scrape", or the run's first line */
            bool ends = !strncmp(from, "  ", 2) || (log_result(from) && strncmp(nl + 1, "  ", 2)) || block == text ||
                        (*from >= '0' && *from <= '9');
            if (!ends && nl[1]) continue;
            char keep = nl[1];
            if (*nl == '\n') *nl = 0;
            if (!first) divider(box, ROW_W - 24);
            log_block(box, block);
            first = false;
            block = nl + 1;
            if (!keep) break;
        }
    }
    free(text);
    nkinds = 0;
    lv_obj_update_layout(panel);
    lv_obj_scroll_by(panel, 0, -lv_obj_get_scroll_bottom(panel), LV_ANIM_OFF);
}

static void scrape_stop(void)
{
    if (scrape_state == SC_RUNNING) {
        kill(scraper, SIGTERM);
        close(scrape_fd);
        scrape_fd = -1;
        scraper = -1;
    }
    if (scrape_state != SC_DONE) scrape_state = SC_IDLE;
    if (scrape_wifi) set_value(S_WIFI, 0);
    scrape_wifi = false;
}

/* ---- Scrape covers' Credentials: SCRAPER_CONFIG's, each on the keyboard ---- */

static const struct { const char *label, *site, *key; bool secret; } creds[] = {
    { "ScreenScraper dev ID", "screenscraper", "devid", false },
    { "ScreenScraper dev password", "screenscraper", "devpassword", true },
    { "ScreenScraper user", "screenscraper", "user", false },
    { "ScreenScraper password", "screenscraper", "password", true },
    { "RetroAchievements API key", "retroachievements", "apikey", true },
};
#define NCREDS (int)(sizeof creds / sizeof *creds)

static const char *cred_label(int i)
{
    return creds[i].label;
}

/* An empty object when the file is missing; NULL when it is there but not
 * an object, which a write must then leave alone */
static cJSON *creds_read(void)
{
    char *text = slurp(SCRAPER_CONFIG, 1 << 16);
    if (!text) return errno == ENOENT ? cJSON_CreateObject() : NULL;
    cJSON *root = cJSON_Parse(text);
    free(text);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

static void cred_get(int i, char *out, size_t size)
{
    cJSON *root = creds_read();
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, creds[i].site), creds[i].key);
    snprintf(out, size, "%s", cJSON_IsString(v) ? v->valuestring : "");
    cJSON_Delete(root);
}

/* root's object key, made an object when it is not one */
static cJSON *config_section(cJSON *root, const char *key)
{
    cJSON *o = cJSON_GetObjectItemCaseSensitive(root, key);
    if (cJSON_IsObject(o)) return o;
    cJSON_DeleteItemFromObjectCaseSensitive(root, key);
    return cJSON_AddObjectToObject(root, key);
}

/* root written over SCRAPER_CONFIG, and deleted */
static void config_write(cJSON *root)
{
    char *text = cJSON_Print(root);
    FILE *f;
    cJSON_Delete(root);
    mkdir(SCRAPER_DIR, 0755);
    if (!(f = fopen(SCRAPER_CONFIG ".new", "w"))) {
        fprintf(stderr, "covers: %s: %s\n", SCRAPER_CONFIG ".new", strerror(errno));
        free(text);
        return;
    }
    fputs(text, f);
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    free(text);
    if (rename(SCRAPER_CONFIG ".new", SCRAPER_CONFIG))
        fprintf(stderr, "covers: %s: %s\n", SCRAPER_CONFIG, strerror(errno));
}

/* An empty value removes the field */
static void cred_set(int i, const char *value)
{
    cJSON *root = creds_read(), *site;
    if (!root) {
        snprintf(scrape_now, sizeof scrape_now, "%s is damaged; not saved", SCRAPER_CONFIG);
        return;
    }
    site = config_section(root, creds[i].site);
    cJSON_DeleteItemFromObjectCaseSensitive(site, creds[i].key);
    if (*value) cJSON_AddStringToObject(site, creds[i].key, value);
    config_write(root);
}

/* Extract archives: the scraper's "import": { "extract" }, true when unset */
static bool extract_get(void)
{
    cJSON *root = creds_read();
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "import"), "extract");
    bool on = !cJSON_IsFalse(v);
    cJSON_Delete(root);
    return on;
}

static void extract_set(bool on)
{
    cJSON *root = creds_read(), *imp;
    if (!root) {
        snprintf(scrape_now, sizeof scrape_now, "%s is damaged; not saved", SCRAPER_CONFIG);
        return;
    }
    imp = config_section(root, "import");
    cJSON_DeleteItemFromObjectCaseSensitive(imp, "extract");
    cJSON_AddBoolToObject(imp, "extract", on);
    config_write(root);
}

static void creds_texts(void)
{
    for (int i = 0; i < NCREDS; i++) {
        char v[256], s[64];
        cred_get(i, v, sizeof v);
        if (!*v) snprintf(s, sizeof s, "Not set");
        else if (creds[i].secret) snprintf(s, sizeof s, "Set");
        else snprintf(s, sizeof s, "%.40s", v);
        set_row(i, 1, s);
        row_style(lv_obj_get_child(panel, i), i == sel);
    }
}

static void creds_page(void)
{
    for (int i = 0; i < NCREDS; i++) row_create(creds[i].label);
    nkinds = NCREDS;
}

/* ---- acting ---- */

static void adjust(int d)
{
    if (scraping_page(page)) return;
    int kind, v, ts, tr;
    if (tweak_at(sel, &ts, &tr)) {
        int n = tweaks_choices(ts, tr), t = tweaks_get(ts, tr) + d;
        if (n == 2) t = !tweaks_get(ts, tr);
        if (t >= 0 && t < n) tweaks_set(ts, tr, t);
        return;
    }
    kind = kinds[sel];
    if (kind >= S_COUNT) return;
    v = val[kind];
    if (kind == S_LANGUAGE) {
        if (!nlangs) return;
        lang = lang < 0 ? 0 : (lang + d + nlangs) % nlangs;
        sys_write("language", cJSON_CreateString(langs[lang].file));
        return;
    }
    if (!defs[kind].key || kind == S_WIFI) return;   /* Wi-Fi's switch is on its page */
    if (kind == S_SLEEP) {
        int i = 0;
        for (int j = 0; j < 4; j++)
            if (sleep_steps[j] == v) i = j;
        v = sleep_steps[(i + (d < 0 ? 3 : 1)) % 4];
    } else {
        v += d;
        if (v < 0 || v > defs[kind].hi) return;
    }
    set_value(kind, v);
}

static void power_off(void)
{
    char *argv[] = { SHUTDOWN, NULL };
    pid_t pid;
    fprintf(stderr, "covers: shutting down\n");
    /* it never returns: s6's teardown stops everything, this too */
    if (posix_spawn(&pid, SHUTDOWN, NULL, NULL, argv, NULL))
        fprintf(stderr, "covers: %s: %s\n", SHUTDOWN, strerror(errno));
}

static void choose(void)
{
    if (page == PAGE_SCRAPE) {
        scrape_choose();
        return;
    }
    if (page == PAGE_CREDS) {
        kb_open_cred(sel);
        return;
    }
    int ts, tr;
    if (tweak_at(sel, &ts, &tr)) {
        if (tweaks_choices(ts, tr) == 2) adjust(1);
        return;
    }
    int kind = kinds[sel];
    if (kind >= S_COUNT) {
        tsec = kind - S_COUNT;
        show_page(PAGE_TWEAK);
        return;
    }
    switch (kind) {
    case S_SHUTDOWN:
        if (confirm) power_off();
        confirm = !confirm;
        break;
    case S_DISPLAY: show_page(PAGE_DISPLAY); return;
    case S_ABOUT: show_page(PAGE_ABOUT); return;
    case S_TWEAKS: show_page(PAGE_TWEAKS); return;
    case S_WIFI: show_page(PAGE_WIFI); return;
    case S_RETROARCH: run = RETROARCH_APP; return;
    case S_FILESERVER: show_page(PAGE_SHARE); return;
    case S_SCRAPE: show_page(PAGE_SCRAPE); return;
    default: break;
    }
}

static void close_panel(void)
{
    if (page == PAGE_SHARE) share_stop();
    if (scraping_page(page)) scrape_stop();
    page = -1;
    lv_obj_set_hidden(panel, true);
}

/* ---- the interface ---- */

void settings_create(lv_obj_t *scr, void (*on_cover)(const char *rel))
{
    cover_changed = on_cover;
    panel = lv_obj_create(scr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x202028), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 2, 0);
    lv_obj_set_style_border_color(panel, lv_color_white(), 0);
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_set_style_pad_row(panel, 2, 0);
    lv_obj_set_size(panel, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_max_height(panel, lv_display_get_vertical_resolution(lv_display_get_default()) - 24, 0);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_width(panel, 4, LV_PART_SCROLLBAR);   /* the Log page's */
    lv_obj_set_style_radius(panel, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0xb0b0b8), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(panel, 2, LV_PART_SCROLLBAR);
    lv_obj_set_hidden(panel, true);
    lv_timer_create(wifi_tick, 1000, NULL);
}

void settings_open(void)
{
    load();
    show_page(PAGE_MAIN);
    lv_obj_move_to_index(panel, -1);
    lv_obj_set_hidden(panel, false);
}

bool settings_shown(void)
{
    return page >= 0;
}

static void key(uint32_t k, bool fresh)
{
    int was = sel;
    bool still = page == PAGE_ABOUT || page == PAGE_SHARE;   /* no rows to move to */
    if (kb_shown()) {
        kb_key(k, fresh);
        return;
    }
    if (page == PAGE_WIFI && k != 'b' && k != 'e') {
        wifi_key(k, fresh);
        return;
    }
    if (page == PAGE_LOG) {   /* the d-pad scrolls it; no rows */
        lv_obj_t *box = lv_obj_get_child(panel, 0);
        if (k == LV_KEY_UP || k == LV_KEY_DOWN)
            lv_obj_scroll_by_bounded(panel, 0, k == LV_KEY_UP ? 120 : -120, LV_ANIM_OFF);
        else if (k == LV_KEY_LEFT || k == LV_KEY_RIGHT)
            lv_obj_scroll_by_bounded(box, k == LV_KEY_LEFT ? 120 : -120, 0, LV_ANIM_OFF);
        else if (k == 'b' && fresh) {
            show_page(PAGE_SCRAPE);
            sel = 3;
            refresh();
        } else if (k == 'e' && fresh) {
            close_panel();
        }
        return;
    }
    switch (k) {
    case LV_KEY_UP:
    case LV_KEY_DOWN:
        if (still) return;
        sel = (sel + (k == LV_KEY_UP ? nkinds - 1 : 1)) % nkinds;
        break;
    case LV_KEY_LEFT:
    case LV_KEY_RIGHT:
        if (!still) adjust(k == LV_KEY_LEFT ? -1 : 1);
        break;
    case 'a':
        if (fresh && !still) choose();
        break;
    case 'b':
        if (!fresh) return;
        if (page == PAGE_MAIN) {
            close_panel();
            return;
        }
        if (page == PAGE_CREDS) {
            show_page(PAGE_SCRAPE);
            sel = 2;
            refresh();
            return;
        }
        int from = page == PAGE_TWEAK ? S_COUNT + tsec : page == PAGE_DISPLAY ? S_DISPLAY
                 : page == PAGE_WIFI ? S_WIFI : page == PAGE_TWEAKS ? S_TWEAKS
                 : page == PAGE_SHARE ? S_FILESERVER : page == PAGE_SCRAPE ? S_SCRAPE : S_ABOUT;
        show_page(page == PAGE_TWEAK && tweaks_place(tsec) == DISPLAY_LINK ? PAGE_DISPLAY
                  : page == PAGE_TWEAK || page == PAGE_DISPLAY ? PAGE_TWEAKS : PAGE_MAIN);
        for (int i = 0; i < nkinds; i++)
            if (kinds[i] == from) sel = i;
        refresh();
        return;
    case 'e':
        if (fresh) close_panel();
        return;
    default:
        return;
    }
    if (sel != was) confirm = false;
    if (page >= 0) refresh();
}

const char *settings_key(uint32_t k, bool fresh)
{
    run = NULL;
    key(k, fresh);
    if (run) close_panel();
    return run;
}
