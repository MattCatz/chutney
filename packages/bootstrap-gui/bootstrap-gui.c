/* Bootstrap GUI: Wi-Fi setup on LVGL (lv_chutney_drm). A network is written
 * to the config (SAVE_CONFIG) only once it connects; a failed attempt is
 * removed again. */
#include <lvgl/lvgl.h>

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define WPA_CTRL   "/var/run/wpa_supplicant/wlan0"
#define INPUT_DEV  "/dev/input/event0"
#define MAX_NETS   48
#define CONNECT_TIMEOUT_MS 20000

static int wpa_fd = -1;
static char wpa_local[64];

static void wpa_close(void)
{
    if (wpa_fd >= 0) {
        close(wpa_fd);
        unlink(wpa_local);
        wpa_fd = -1;
    }
}

static int wpa_open(void)
{
    struct sockaddr_un local = { .sun_family = AF_UNIX }, dst = { .sun_family = AF_UNIX };

    if (wpa_fd >= 0) return 1;
    wpa_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (wpa_fd < 0) return 0;
    /* wpa_supplicant replies to the sender's address, so ours needs a name */
    snprintf(wpa_local, sizeof wpa_local, "/tmp/bootstrap-gui-%d", (int)getpid());
    unlink(wpa_local);
    strcpy(local.sun_path, wpa_local);
    strcpy(dst.sun_path, WPA_CTRL);
    if (bind(wpa_fd, (struct sockaddr *)&local, sizeof local) < 0 ||
        connect(wpa_fd, (struct sockaddr *)&dst, sizeof dst) < 0) {
        wpa_close();
        return 0;
    }
    return 1;
}

/* Sends cmd and returns the reply (NUL-terminated, at most len - 1 bytes), or -1 */
static int wpa_cmd(const char *cmd, char *reply, size_t len)
{
    struct pollfd p = { .events = POLLIN };
    ssize_t n;

    if (!wpa_open()) return -1;
    if (send(wpa_fd, cmd, strlen(cmd), 0) < 0) {
        wpa_close();
        return -1;
    }
    p.fd = wpa_fd;
    if (poll(&p, 1, 2000) <= 0) return -1;
    n = recv(wpa_fd, reply, len - 1, 0);
    if (n < 0) return -1;
    reply[n] = 0;
    return (int)n;
}

static int wpa_ok(const char *cmd)
{
    char r[64];
    return wpa_cmd(cmd, r, sizeof r) > 0 && strncmp(r, "OK", 2) == 0;
}

/* wpa_supplicant prints SSIDs with printf_encode(): undo it for display */
static size_t ssid_unescape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    while (*in && n + 1 < cap) {
        char c = *in++;
        if (c == '\\' && *in) {
            c = *in++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'e': c = 033; break;
            case 'x': {
                unsigned v;
                if (sscanf(in, "%2x", &v) == 1) { c = (char)v; in += 2; }
                break;
            }
            default: break;   /* \\ and \" */
            }
        }
        out[n++] = c;
    }
    out[n] = 0;
    return n;
}

typedef struct {
    char esc[132];      /* as wpa_supplicant prints it; how LIST_NETWORKS names it too */
    char ssid[33];
    int signal;
    bool secure;
} net_t;

static net_t nets[MAX_NETS];
static int n_nets;

static struct {
    int id;             /* network being tried, or -1 */
    char esc[132];
    char ssid[33];
    uint32_t deadline;
} pending = { .id = -1 };

static lv_obj_t *status_label, *note_label, *list, *pw_panel, *pw_ta, *kb;
static lv_group_t *g_list, *g_pw;
static lv_style_t st_item, st_item_sel;
static lv_indev_t *keys;
static int ev_fd = -1;
static volatile sig_atomic_t quit;

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void on_signal(int s)
{
    (void)s;
    quit = 1;
}

static void abandon_pending(void)
{
    char cmd[64];
    if (pending.id < 0) return;
    snprintf(cmd, sizeof cmd, "REMOVE_NETWORK %d", pending.id);
    wpa_ok(cmd);
    wpa_ok("ENABLE_NETWORK all");   /* SELECT_NETWORK disabled the rest */
    pending.id = -1;
}

static void connect_to(const net_t *n, const char *password)
{
    char r[32], cmd[256], hex[67] = "";
    int id;

    abandon_pending();
    if (wpa_cmd("ADD_NETWORK", r, sizeof r) <= 0 || sscanf(r, "%d", &id) != 1) {
        lv_label_set_text(note_label, "wpa_supplicant refused a new network");
        return;
    }
    for (size_t i = 0; n->ssid[i]; i++) sprintf(hex + 2 * i, "%02x", (unsigned char)n->ssid[i]);
    snprintf(cmd, sizeof cmd, "SET_NETWORK %d ssid %s", id, hex);   /* hex: no quoting rules */
    int ok = wpa_ok(cmd);
    if (n->secure) {
        snprintf(cmd, sizeof cmd, "SET_NETWORK %d psk \"%s\"", id, password);
    } else {
        snprintf(cmd, sizeof cmd, "SET_NETWORK %d key_mgmt NONE", id);
    }
    ok = ok && wpa_ok(cmd);
    snprintf(cmd, sizeof cmd, "SELECT_NETWORK %d", id);
    ok = ok && wpa_ok(cmd);

    pending.id = id;
    strcpy(pending.esc, n->esc);
    strcpy(pending.ssid, n->ssid);
    pending.deadline = now_ms() + CONNECT_TIMEOUT_MS;
    if (!ok) {
        abandon_pending();
        lv_label_set_text_fmt(note_label, "Could not set up %s%s", n->ssid,
                              n->secure ? " (a WPA password is 8 to 63 characters)" : "");
        return;
    }
    lv_label_set_text_fmt(note_label, "Connecting to %s", n->ssid);
}

/* Connected: drop older entries for the same SSID, re-enable the rest, save */
static void keep_pending(void)
{
    char buf[4096], cmd[64];
    int ids[32], n = 0;

    if (wpa_cmd("LIST_NETWORKS", buf, sizeof buf) > 0) {
        char *line = strchr(buf, '\n');   /* header */
        while (line && *++line && n < 32) {
            int id;
            char esc[132];
            if (sscanf(line, "%d\t%131[^\t]", &id, esc) == 2 && id != pending.id &&
                strcmp(esc, pending.esc) == 0)
                ids[n++] = id;
            line = strchr(line, '\n');
        }
    }
    for (int i = 0; i < n; i++) {
        snprintf(cmd, sizeof cmd, "REMOVE_NETWORK %d", ids[i]);
        wpa_ok(cmd);
    }
    wpa_ok("ENABLE_NETWORK all");
    lv_label_set_text_fmt(note_label, wpa_ok("SAVE_CONFIG") ? "Saved %s" : "Connected to %s, but saving failed",
                          pending.ssid);
    pending.id = -1;
}

static void status_tick(lv_timer_t *t)
{
    char buf[1024], state[32] = "", esc[132] = "", ip[32] = "";
    (void)t;

    if (wpa_cmd("STATUS", buf, sizeof buf) <= 0) {
        lv_label_set_text(status_label, "wpa_supplicant is not running: bring Wi-Fi up first");
        return;
    }
    for (char *l = strtok(buf, "\n"); l; l = strtok(NULL, "\n")) {
        if (!strncmp(l, "wpa_state=", 10)) snprintf(state, sizeof state, "%s", l + 10);
        else if (!strncmp(l, "ssid=", 5)) snprintf(esc, sizeof esc, "%s", l + 5);
        else if (!strncmp(l, "ip_address=", 11)) snprintf(ip, sizeof ip, "%s", l + 11);
    }
    int connected = !strcmp(state, "COMPLETED");

    if (pending.id >= 0) {
        if (connected && !strcmp(esc, pending.esc)) {
            keep_pending();
        } else if ((int32_t)(now_ms() - pending.deadline) > 0) {
            lv_label_set_text_fmt(note_label, "Could not connect to %s: wrong password?", pending.ssid);
            abandon_pending();
        } else {
            lv_label_set_text_fmt(status_label, "Connecting to %s (%s)", pending.ssid, state);
            return;
        }
    }
    if (connected) {
        char ssid[33];
        ssid_unescape(esc, ssid, sizeof ssid);
        lv_label_set_text_fmt(status_label, LV_SYMBOL_WIFI " %s   %s", ssid, *ip ? ip : "waiting for an address");
    } else {
        lv_label_set_text_fmt(status_label, "Not connected (%s)", state);
    }
}

/* Added after the theme's, so they win its card and outline styles. */
static void init_styles(void)
{
    lv_style_init(&st_item);
    lv_style_set_bg_opa(&st_item, LV_OPA_COVER);
    lv_style_set_bg_color(&st_item, lv_color_hex(0x2c2c2c));
    lv_style_set_text_color(&st_item, lv_color_hex(0x9e9e9e));
    lv_style_set_shadow_width(&st_item, 0);
    lv_style_set_border_width(&st_item, 0);
    lv_style_set_radius(&st_item, 8);
    lv_style_set_pad_hor(&st_item, 16);
    lv_style_set_pad_ver(&st_item, 12);

    lv_style_init(&st_item_sel);
    lv_style_set_bg_opa(&st_item_sel, LV_OPA_COVER);
    lv_style_set_bg_color(&st_item_sel, lv_palette_main(LV_PALETTE_BLUE));
    lv_style_set_text_color(&st_item_sel, lv_color_white());
    lv_style_set_outline_width(&st_item_sel, 0);
    lv_style_set_shadow_width(&st_item_sel, 12);
    lv_style_set_shadow_offset_y(&st_item_sel, 3);
    lv_style_set_shadow_color(&st_item_sel, lv_color_black());
    lv_style_set_shadow_opa(&st_item_sel, LV_OPA_60);
}

/* Focus given from code (a new list, the keyboard opening) sets FOCUSED
 * only; FOCUS_KEY follows once a key moves it */
static void style_items(lv_obj_t *obj, lv_style_selector_t part)
{
    lv_obj_add_style(obj, &st_item, part);
    lv_obj_add_style(obj, &st_item_sel, part | LV_STATE_FOCUSED);
    lv_obj_add_style(obj, &st_item_sel, part | LV_STATE_FOCUS_KEY);
}

static void open_password(const net_t *n);

static void net_clicked(lv_event_t *e)
{
    const net_t *n = &nets[(intptr_t)lv_event_get_user_data(e)];
    if (n->secure) open_password(n);
    else connect_to(n, NULL);
}

static void scan_clicked(lv_event_t *e);

/* A plain object, not an lv_button: the theme gives buttons a background
 * fade that starts 70 ms late while the text colour switches at once */
static lv_obj_t *list_button(const char *icon, const char *text)
{
    lv_obj_t *b = lv_obj_create(list), *l;
    lv_obj_set_size(b, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_scrollable(b, false);
    style_items(b, LV_PART_MAIN);
    l = lv_label_create(b);
    lv_label_set_text_fmt(l, "%s  %s", icon, text);
    lv_group_add_obj(g_list, b);
    return b;
}

static void list_text(const char *text)
{
    lv_label_set_text(lv_label_create(list), text);
}

static int by_signal(const void *a, const void *b)
{
    return ((const net_t *)b)->signal - ((const net_t *)a)->signal;
}

static void fill_list(void)
{
    lv_obj_t *b;

    lv_group_remove_all_objs(g_list);
    lv_obj_clean(list);
    b = list_button(LV_SYMBOL_REFRESH, "Scan again");
    lv_obj_add_event_cb(b, scan_clicked, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < n_nets; i++) {
        char text[64];
        snprintf(text, sizeof text, "%s%s", nets[i].ssid, nets[i].secure ? "" : "   (open)");
        b = list_button(LV_SYMBOL_WIFI, text);
        lv_obj_add_event_cb(b, net_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    if (n_nets == 0) list_text("No networks found");
}

static void read_scan(lv_timer_t *t)
{
    static char buf[8192];
    (void)t;

    n_nets = 0;
    if (wpa_cmd("SCAN_RESULTS", buf, sizeof buf) > 0) {
        char *line = strchr(buf, '\n');   /* header */
        while (line && *++line) {
            char *next = strchr(line, '\n');
            char bssid[20], flags[160], esc[132] = "";
            int freq, signal, dup = 0;
            if (next) *next = 0;
            if (sscanf(line, "%19s\t%d\t%d\t%159s\t%131[^\n]", bssid, &freq, &signal, flags, esc) == 5 && *esc) {
                for (int i = 0; i < n_nets; i++) {
                    if (!strcmp(nets[i].esc, esc)) {   /* one entry per SSID: the strongest */
                        if (signal > nets[i].signal) nets[i].signal = signal;
                        dup = 1;
                        break;
                    }
                }
                if (!dup && n_nets < MAX_NETS) {
                    net_t *n = &nets[n_nets++];
                    strcpy(n->esc, esc);
                    ssid_unescape(esc, n->ssid, sizeof n->ssid);
                    n->signal = signal;
                    n->secure = strstr(flags, "WPA") || strstr(flags, "RSN") || strstr(flags, "WEP");
                }
            }
            line = next;
        }
    }
    qsort(nets, n_nets, sizeof nets[0], by_signal);
    fill_list();
}

static void start_scan(void)
{
    lv_obj_clean(list);
    lv_group_remove_all_objs(g_list);
    list_text("Scanning...");
    wpa_ok("SCAN");   /* FAIL-BUSY means one is already running: read it all the same */
    lv_timer_set_repeat_count(lv_timer_create(read_scan, 4000, NULL), 1);
}

static void scan_clicked(lv_event_t *e)
{
    (void)e;
    start_scan();
}

static net_t pw_net;   /* a copy: a rescan rewrites nets[] under the open screen */

/* Called from the keyboard's own events (ESC also arrives as CANCEL), so
 * the delete waits until they return */
static void close_password(void)
{
    if (!pw_panel) return;
    lv_obj_delete_async(pw_panel);
    pw_panel = NULL;
    lv_indev_set_group(keys, g_list);
}

static void pw_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_READY) {
        char password[64];
        snprintf(password, sizeof password, "%s", lv_textarea_get_text(pw_ta));
        close_password();
        connect_to(&pw_net, password);
    } else if (code == LV_EVENT_CANCEL) {
        close_password();
    } else if (code == LV_EVENT_KEY) {
        uint32_t k = lv_event_get_key(e);
        if (k == LV_KEY_ESC) close_password();
        else if (k == LV_KEY_BACKSPACE) lv_textarea_delete_char(pw_ta);
    }
}

static void open_password(const net_t *n)
{
    lv_obj_t *title;

    pw_net = *n;
    pw_panel = lv_obj_create(lv_screen_active());
    lv_obj_set_size(pw_panel, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(pw_panel, LV_FLEX_FLOW_COLUMN);

    title = lv_label_create(pw_panel);
    lv_label_set_text_fmt(title, "Password for %s", pw_net.ssid);

    pw_ta = lv_textarea_create(pw_panel);
    lv_textarea_set_one_line(pw_ta, true);
    lv_textarea_set_max_length(pw_ta, 63);
    lv_obj_set_width(pw_ta, LV_PCT(100));

    kb = lv_keyboard_create(pw_panel);
    lv_obj_set_width(kb, LV_PCT(100));
    lv_obj_set_flex_grow(kb, 1);
    lv_keyboard_set_textarea(kb, pw_ta);
    style_items(kb, LV_PART_ITEMS);
    lv_obj_add_event_cb(kb, pw_event, LV_EVENT_ALL, NULL);

    lv_group_remove_all_objs(g_pw);
    lv_group_add_obj(g_pw, kb);
    lv_indev_set_group(keys, g_pw);
}

/* The d-pad walks the focus between widgets, except on the keyboard, whose
 * keys it moves between itself. */
static uint32_t map_key(uint16_t code)
{
    bool on_kb = pw_panel && lv_group_get_focused(g_pw) == kb;

    switch (code) {
    case KEY_UP: return on_kb ? LV_KEY_UP : LV_KEY_PREV;
    case KEY_DOWN: return on_kb ? LV_KEY_DOWN : LV_KEY_NEXT;
    case KEY_LEFT: return on_kb ? LV_KEY_LEFT : LV_KEY_PREV;
    case KEY_RIGHT: return on_kb ? LV_KEY_RIGHT : LV_KEY_NEXT;
    case KEY_SPACE:     /* A */
    case KEY_ENTER:     /* Start */
        return LV_KEY_ENTER;
    case KEY_LEFTCTRL:  /* B */
        return LV_KEY_ESC;
    case KEY_BACKSPACE: /* R2 */
        return LV_KEY_BACKSPACE;
    case KEY_ESC:       /* Menu */
        quit = 1;
        return 0;
    default:
        return 0;
    }
}

/* One key transition per call, so a quick press and release both arrive */
static void read_keys(lv_indev_t *indev, lv_indev_data_t *data)
{
    static uint16_t held_code;
    static uint32_t held_key;
    static lv_indev_state_t state = LV_INDEV_STATE_RELEASED;
    struct input_event ev;
    (void)indev;

    while (read(ev_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
        if (ev.type != EV_KEY || ev.value == 2) continue;   /* LVGL repeats held keys itself */
        if (ev.value) {
            uint32_t k = map_key(ev.code);
            if (!k) continue;
            held_code = ev.code;
            held_key = k;
            state = LV_INDEV_STATE_PRESSED;
        } else {
            if (ev.code != held_code || state == LV_INDEV_STATE_RELEASED) continue;
            state = LV_INDEV_STATE_RELEASED;
        }
        data->continue_reading = true;
        break;
    }
    data->key = held_key;
    data->state = state;
}

int main(void)
{
    lv_display_t *disp;
    lv_obj_t *scr, *title;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    ev_fd = open(INPUT_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (ev_fd < 0) {
        fprintf(stderr, "bootstrap-gui: %s: %s\n", INPUT_DEV, strerror(errno));
        return 1;
    }

    lv_init();
    lv_tick_set_cb(now_ms);
    disp = lv_chutney_drm_create();
    if (!disp) return 1;
    lv_display_set_theme(disp, lv_theme_default_init(disp, lv_palette_main(LV_PALETTE_BLUE),
                                                     lv_palette_main(LV_PALETTE_TEAL), true,
                                                     &lv_font_montserrat_20));

    init_styles();
    g_list = lv_group_create();
    g_pw = lv_group_create();
    keys = lv_indev_create();
    lv_indev_set_type(keys, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_read_cb(keys, read_keys);
    lv_indev_set_group(keys, g_list);

    scr = lv_screen_active();
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(scr, 12, 0);
    lv_obj_set_style_pad_row(scr, 8, 0);

    title = lv_label_create(scr);
    lv_label_set_text(title, "Wi-Fi setup");
    status_label = lv_label_create(scr);
    lv_label_set_text(status_label, "");
    note_label = lv_label_create(scr);
    lv_label_set_text(note_label, "");
    lv_obj_set_style_text_color(note_label, lv_palette_main(LV_PALETTE_AMBER), 0);

    list = lv_obj_create(scr);
    lv_obj_set_width(list, LV_PCT(100));
    lv_obj_set_flex_grow(list, 1);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);

    lv_timer_create(status_tick, 1000, NULL);
    status_tick(NULL);
    start_scan();

    while (!quit) {
        uint32_t idle = lv_timer_handler();
        usleep((idle ? (idle < 50 ? idle : 50) : 1) * 1000);   /* keys are polled, not woken on */
    }

    abandon_pending();
    wpa_close();
    lv_display_delete(disp);
    close(ev_fd);
    return 0;
}
