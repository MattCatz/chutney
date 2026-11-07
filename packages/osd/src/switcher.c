#include "switcher.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "battery.h"
#include "history.h"
#include "keys.h"
#include "osd.h"
#include "screen.h"
#include "states.h"
#include "sys.h"
#include "theme.h"
#include "ui.h"

#define LEGEND_MS 5000
#define Y_HOLD_MS 300
#define BATTERY_MS 5000

enum outcome { STAY, RESUME_RUNNING, RESUME_OTHER, EXIT_MENU };
enum modal { NONE, CONFIRM_REMOVE, CONFIRM_DELETE, SAVING, SAVED };
enum { MENU_RESUME, MENU_SAVE, MENU_LOAD, MENU_EXIT };

static struct {
    bool active, in_game;
    enum outcome leaving;
    enum modal modal;
    int view, view_restore, current;
    bool show_time, show_total, show_legend;
    uint32_t legend_start, y_down, battery_at, saved_at;
    bool y_held, a_down;
    bool menu_down, menu_combo, select_down, select_combo;
    int battery;
    char total_time[100];
    struct {
        bool open;
        int active, count;
        ui_menu_item items[4];
        int slots[STATES_MAX], slot_count, slot;
        char preview[1300];
    } menu;
} st;

/* The background job, so the loop never waits on RetroArch: it asks what is
 * playing, to tell the loop whether the top entry is the game under the
 * switcher. */
#define STATUS_WAIT_MS 5000
static pthread_t job;
static volatile bool job_running;
static char job_rom_name[512];     /* the game expected in RetroArch */
static int job_verdict;            /* 1 playing the expected game, -1 another; the loop takes it */
static volatile bool save_running, save_ok;

static bool saving_up;
static uint32_t saving_at;

static gs_game *current(void) { return game_count ? &games[st.current] : NULL; }

void switcher_show_saving(void)
{
    ui_blank();
    ui_see_through(true);
    ui_dialog(" ", "SAVING", false);
    screen_switcher_visible(true);
    saving_up = true;
    saving_at = now_ms();
}

static void saving_tick(void)
{
    if (!saving_up)
        return;
    uint32_t age = now_ms() - saving_at;
    if ((age > 500 && !sys_pid("retroarch")) || age > 15000) {
        saving_up = false;
        ui_dialog_hide();
        ui_see_through(false);
        screen_switcher_visible(false);
    }
}

static bool content_has(const char *info, const char *name);

static void *job_main(void *arg)
{
    char info[1024] = "";
    int state = ra_status(info, sizeof(info), STATUS_WAIT_MS);
    bool match = (state == 1 || state == 2) && content_has(info, job_rom_name);
    dbg("job: RetroArch state %d, content %s: %s", state, info, match ? "the expected game" : "not it");
    /* no answer leaves the top entry taken as running: the game shows through either way */
    if (state != 0)
        __atomic_store_n(&job_verdict, match ? 1 : -1, __ATOMIC_RELEASE);
    __atomic_store_n(&job_running, false, __ATOMIC_RELEASE);
    return NULL;
}

static void start_job(void)
{
    if (__atomic_load_n(&job_running, __ATOMIC_ACQUIRE) || !game_count)
        return;
    snprintf(job_rom_name, sizeof(job_rom_name), "%s", games[0].rom_name);
    __atomic_store_n(&job_verdict, 0, __ATOMIC_RELEASE);
    job_running = true;
    pthread_create(&job, NULL, job_main, NULL);
    pthread_detach(job);
}

static void refresh_title(void)
{
    char title[256] = "GameSwitcher";
    gs_game *g = current();
    if (st.show_time && g) {
        if (!g->total_time[0])
            sys_time_string(g->total_time, sizeof(g->total_time), sys_play_time(g->rompath));
        strcpy(title, g->total_time);
        if (st.show_total) {
            if (!st.total_time[0])
                sys_time_string(st.total_time, sizeof(st.total_time), sys_total_play_time());
            snprintf(title + strlen(title), sizeof(title) - strlen(title), " / %s", st.total_time);
        }
    }
    ui_set_title(title);
}

static void refresh_game(void)
{
    gs_game *g = current();
    if (g) {
        history_process(g);
        history_process_core(g);
        ui_set_game(g, st.current, game_count, st.in_game && g->is_running, true);
    }
    else
        ui_set_empty();
    refresh_title();
}

static void set_view(int view)
{
    st.view = view;
    config_flag_set("gameSwitcher/minimal", view == VIEW_MINIMAL);
    ui_layout(view);
    refresh_game();
    ui_show_legend(st.show_legend);
}

static void toggle_header(void)
{
    st.show_legend = true;
    st.legend_start = now_ms();
    ui_show_legend(true);
    if (!st.show_time && !st.show_total)
        st.show_time = true, st.show_total = false;
    else if (st.show_time && !st.show_total)
        st.show_time = true, st.show_total = true;
    else
        st.show_time = false, st.show_total = false;
    config_flag_set("gameSwitcher/showTime", st.show_time);
    config_flag_set("gameSwitcher/hideTotal", !st.show_total);
    refresh_title();
}

static void menu_scan_states(void)
{
    gs_game *g = current();
    st.menu.slot_count = g ? states_scan(g, st.menu.slots) : 0;
    if (st.menu.slot >= st.menu.slot_count)
        st.menu.slot = st.menu.slot_count ? st.menu.slot_count - 1 : 0;
    st.menu.preview[0] = '\0';
    if (g && st.menu.slot_count) {
        char path[1200];
        states_path(g, st.menu.slots[st.menu.slot], path, sizeof(path));
        snprintf(st.menu.preview, sizeof(st.menu.preview), "%s.png", path);
    }
}

static void menu_show(void)
{
    bool load = st.menu.items[st.menu.active].id == MENU_LOAD;
    ui_popmenu(st.menu.items, st.menu.count, st.menu.active, load && st.menu.preview[0] ? st.menu.preview : NULL,
               st.menu.slot + 1, st.menu.slot_count);
}

static void menu_open(void)
{
    gs_game *g = current();
    st.menu.count = st.menu.active = st.menu.slot = 0;
    st.menu.items[st.menu.count++] = (ui_menu_item){sys_lang(LANG_RESUME, "Resume"), MENU_RESUME};
    if (st.in_game && g && g->is_running)
        st.menu.items[st.menu.count++] = (ui_menu_item){sys_lang(LANG_SAVE, "Save"), MENU_SAVE};
    if (g && states_has(g)) {
        st.menu.items[st.menu.count++] = (ui_menu_item){sys_lang(LANG_LOAD, "Load"), MENU_LOAD};
        menu_scan_states();
    }
    st.menu.items[st.menu.count++] = (ui_menu_item){sys_lang(LANG_EXIT_TO_MENU, "Exit to menu"), MENU_EXIT};
    st.menu.open = true;
    menu_show();
}

static void menu_close(void)
{
    st.menu.open = false;
    ui_popmenu_hide();
}

static void *save_main(void *arg)
{
    gs_game *g = &games[0];
    int slots[STATES_MAX];
    int count = states_scan(g, slots);
    int slot = count ? slots[0] + 1 : 1;
    char path[1200], cmd[32];
    states_path(g, slot, path, sizeof(path));
    time_t before = 0, now = 0;
    file_mtime(path, &before);
    snprintf(cmd, sizeof(cmd), "SAVE_STATE_SLOT %d", slot);
    ra_cmd(cmd);
    uint32_t start = now_ms();
    while (!save_ok && now_ms() - start < 30000) {
        if (file_mtime(path, &now) && now > before)
            save_ok = true;
        else
            usleep(100 * 1000);
    }
    usleep(300 * 1000);   /* RetroArch finishes writing */
    save_running = false;
    return NULL;
}

/* Save: a new slot above the highest, a progress dialog meanwhile */
static void action_save(void)
{
    if (!st.in_game || st.current != 0 || save_running)
        return;
    save_running = true;
    save_ok = false;
    pthread_t t;
    pthread_create(&t, NULL, save_main, NULL);
    pthread_detach(t);
    st.modal = SAVING;
    st.saved_at = 0;
}

/* Load the chosen slot into the running game, else as the auto state the launch picks up */
static void action_load(void)
{
    gs_game *g = current();
    if (!g || st.menu.slot >= st.menu.slot_count)
        return;
    int slot = st.menu.slots[st.menu.slot];
    if (g->is_running) {
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "LOAD_STATE_SLOT %d", slot);
        ra_cmd(cmd);
        st.leaving = RESUME_RUNNING;
    }
    else {
        char from[1200], to[1200];
        states_path(g, slot, from, sizeof(from));
        states_path(g, -1, to, sizeof(to));
        file_copy(from, to);
        st.leaving = RESUME_OTHER;
    }
    menu_close();
}

static void delete_state(void)
{
    gs_game *g = current();
    if (!g || st.menu.slot >= st.menu.slot_count)
        return;
    char path[1200], png[1210];
    states_path(g, st.menu.slots[st.menu.slot], path, sizeof(path));
    dbg("deleting %s", path);
    remove(path);
    snprintf(png, sizeof(png), "%s.png", path);
    remove(png);
    sync();
    menu_scan_states();
    if (!st.menu.slot_count) {
        menu_close();
        menu_open();
    }
    else
        menu_show();
}

static void menu_activate(void)
{
    gs_game *g = current();
    switch (st.menu.items[st.menu.active].id) {
    case MENU_RESUME:
        st.leaving = g && g->is_running ? RESUME_RUNNING : RESUME_OTHER;
        menu_close();
        break;
    case MENU_SAVE:
        action_save();
        break;
    case MENU_LOAD:
        action_load();
        break;
    case MENU_EXIT:
        st.leaving = EXIT_MENU;
        menu_close();
        break;
    }
}

static void menu_key(const gs_key *k)
{
    bool down = k->value == KEY_PRESSED, up = k->value == KEY_RELEASED, held = k->value != KEY_RELEASED;
    bool load = st.menu.items[st.menu.active].id == MENU_LOAD;
    switch (k->code) {
    case GS_BTN_B:
        if (down)
            menu_close();
        break;
    case GS_BTN_A:
        if (down)
            st.a_down = true;
        else if (up && st.a_down) {
            st.a_down = false;
            menu_activate();
        }
        break;
    case GS_BTN_DOWN:
        if (held) {
            st.menu.active = (st.menu.active + 1) % st.menu.count;
            menu_show();
        }
        break;
    case GS_BTN_UP:
        if (held) {
            st.menu.active = (st.menu.active + st.menu.count - 1) % st.menu.count;
            menu_show();
        }
        break;
    case GS_BTN_LEFT:
        if (held && load && st.menu.slot > 0) {
            st.menu.slot--;
            menu_scan_states();
            menu_show();
        }
        break;
    case GS_BTN_RIGHT:
        if (held && load && st.menu.slot < st.menu.slot_count - 1) {
            st.menu.slot++;
            menu_scan_states();
            menu_show();
        }
        break;
    case GS_BTN_X:
        if (down && load) {
            ui_dialog("Delete save state", "Are you sure you want to\ndelete this save state?", true);
            st.modal = CONFIRM_DELETE;
        }
        break;
    default:
        break;
    }
}

/* ---- keys: a dialog takes A and B first, then the menu, then the view ---- */

static void modal_key(const gs_key *k)
{
    if (k->value != KEY_PRESSED || (k->code != GS_BTN_A && k->code != GS_BTN_B))
        return;
    bool yes = k->code == GS_BTN_A;
    enum modal m = st.modal;
    if (m == SAVING || m == SAVED)
        return;
    st.modal = NONE;
    ui_dialog_hide();
    if (m == CONFIRM_REMOVE && yes) {
        history_remove(st.current);
        if (st.current > 0)
            st.current--;
        refresh_game();
    }
    else if (m == CONFIRM_DELETE && yes)
        delete_state();
}

void switcher_key(const gs_key *k)
{
    bool down = k->value == KEY_PRESSED, up = k->value == KEY_RELEASED, held = k->value != KEY_RELEASED;
    if (st.leaving != STAY)
        return;
    if (st.modal != NONE) {
        modal_key(k);
        return;
    }

    /* Menu alone leaves; with another key it is one of the daemon's combos */
    if (k->code == GS_BTN_MENU) {
        if (down)
            st.menu_down = true;
        if (up && st.menu_down) {
            if (!st.menu_combo) {
                gs_game *g = current();
                st.leaving = g && g->is_running ? RESUME_RUNNING : RESUME_OTHER;
            }
            st.menu_down = st.menu_combo = false;
        }
        return;
    }
    if (st.menu_down && down)
        st.menu_combo = true;
    if (k->code == GS_BTN_SELECT) {
        if (down)
            st.select_down = true;
        if (up && st.select_down) {
            if (!st.select_combo)
                toggle_header();
            st.select_down = st.select_combo = false;
        }
        return;
    }
    if (st.select_down && down)
        st.select_combo = true;

    if (k->code == GS_BTN_START) {
        if (down) {
            if (st.menu.open)
                menu_close();
            else
                menu_open();
        }
        return;
    }
    if (st.menu.open) {
        menu_key(k);
        return;
    }

    gs_game *g = current();
    switch (k->code) {
    case GS_BTN_RIGHT:
        if (held && st.current < game_count - 1) {
            st.current++;
            refresh_game();
        }
        break;
    case GS_BTN_LEFT:
        if (held && st.current > 0) {
            st.current--;
            refresh_game();
        }
        break;
    case GS_BTN_A:   /* on release, and only a press seen here: the press that opened us may still be held */
        if (down)
            st.a_down = true;
        else if (up && st.a_down) {
            st.a_down = false;
            st.leaving = g && g->is_running ? RESUME_RUNNING : RESUME_OTHER;
        }
        break;
    case GS_BTN_B:
        if (down)
            st.leaving = EXIT_MENU;
        break;
    case GS_BTN_X:
        if (down && game_count) {
            ui_dialog("Remove from history", "Are you sure you want to\nremove game from history?", true);
            st.modal = CONFIRM_REMOVE;
        }
        break;
    case GS_BTN_UP:
        if (held)
            keys_brightness_step(1);
        break;
    case GS_BTN_DOWN:
        if (held)
            keys_brightness_step(-1);
        break;
    case GS_BTN_Y:   /* short: the other view; held 300 ms: fullscreen */
        if (down) {
            st.y_down = now_ms();
            st.y_held = true;
        }
        else if (up && st.y_held) {
            st.y_held = false;
            if (now_ms() - st.y_down < Y_HOLD_MS)
                set_view(st.view == VIEW_FULLSCREEN ? st.view_restore : !st.view);
        }
        break;
    default:
        break;
    }
}

static bool content_has(const char *info, const char *name)
{
    const char *p = strstr(info, name);
    return p && p > info && p[-1] == ',' && p[strlen(name)] == ',';
}

void switcher_enter(bool in_game)
{
    if (st.active)
        return;
    uint32_t t0 = now_ms();
    memset(&st, 0, sizeof(st));
    st.active = true;
    st.in_game = in_game;
    st.leaving = STAY;
    game_count = 0;
    history_read_first();

    /* In game the top entry is taken as the one running, so the game shows
     * through at once; the job checks it with RetroArch meanwhile. */
    if (in_game) {
        ra_cmd("PAUSE");
        sys_run("playActivity stop_all");
        if (game_count) {
            games[0].is_running = true;
            start_job();
        }
    }

    st.show_time = config_flag("gameSwitcher/showTime");
    st.show_total = !config_flag("gameSwitcher/hideTotal");
    st.show_legend = !config_flag("gameSwitcher/hideLegend");
    st.view = st.view_restore = config_flag("gameSwitcher/minimal") ? VIEW_MINIMAL : VIEW_NORMAL;
    st.legend_start = st.battery_at = now_ms();
    st.battery = battery_level();

    ui_layout(st.view);
    ui_set_battery(st.battery);
    refresh_game();
    ui_show_legend(st.show_legend);
    screen_switcher_visible(true);
    dbg("switcher up in %u ms", now_ms() - t0);
    history_read();
    refresh_game();
}

static void leave(void)
{
    gs_game *g = current();
    enum outcome o = st.leaving;
    int index = g ? g->index : 0;
    bool in_game = st.in_game;
    if (o == RESUME_OTHER && !g)
        o = EXIT_MENU;
    dbg("switcher leaving: %d", o);
    ui_blank();
    screen_switcher_visible(false);
    screen_present();
    history_free();
    st.active = false;
    switch (o) {
    case RESUME_RUNNING:
        ra_cmd("UNPAUSE");
        sys_run("playActivity resume");
        remove(SWITCHER_FLAG);
        break;
    case RESUME_OTHER:
        /* removes the flag. Supervised, it stops the running game itself;
         * under runtime.sh, the runtime launches it once RetroArch quits */
        if (sys_resume_game(index)) {
            if (in_game && !sys_supervised())
                keys_exit_to_menu(false);
            break;
        }
        /* nothing launched */
        __attribute__((fallthrough));
    case EXIT_MENU:
    default:
        remove(SWITCHER_FLAG);
        remove(CMD_TO_RUN);
        if (in_game)
            keys_exit_to_menu(false);
        else if (sys_supervised())
            sys_covers(true);
        break;
    }
}

bool switcher_active(void) { return st.active; }

void switcher_tick(void)
{
    saving_tick();
    if (!st.active)
        return;
    uint32_t now = now_ms();
    int verdict = st.in_game && game_count ? __atomic_exchange_n(&job_verdict, 0, __ATOMIC_ACQUIRE) : 0;
    if (verdict) {
        /* RetroArch answered after the PAUSE, which wrote the session to its
         * runtime log; the times read before it lack the session */
        games[0].total_time[0] = '\0';
        st.total_time[0] = '\0';
        if (verdict < 0)
            games[0].is_running = false;   /* RetroArch is on another game */
        if (st.current == 0)
            refresh_game();
        else
            refresh_title();
    }
    if (st.leaving != STAY) {
        leave();
        return;
    }
    if (st.modal == SAVING && !save_running) {
        st.modal = SAVED;
        st.saved_at = now;
        ui_dialog("Saving", save_ok ? "State saved" : "Save failed", false);
    }
    else if (st.modal == SAVING && save_running) {
        static uint32_t last;
        static int step;
        if (now - last >= 250) {
            last = now;
            ui_dialog_progress("Saving", " ", step);
            step = (step + 1) % 4;
        }
    }
    else if (st.modal == SAVED && now - st.saved_at >= 1000) {
        st.modal = NONE;
        ui_dialog_hide();
        menu_close();
    }
    if (st.show_legend && now - st.legend_start > LEGEND_MS) {
        st.show_legend = false;
        config_flag_set("gameSwitcher/hideLegend", true);
        ui_show_legend(false);
    }
    if (st.y_held && st.view != VIEW_FULLSCREEN && now - st.y_down >= Y_HOLD_MS) {
        st.y_held = false;
        st.view_restore = st.view;
        set_view(VIEW_FULLSCREEN);
    }
    if (now - st.battery_at > BATTERY_MS) {
        st.battery_at = now;
        int b = battery_level();
        if (b != st.battery) {
            st.battery = b;
            ui_set_battery(b);
        }
    }
}

void switcher_init(void)
{
    theme_load();
    ui_create(screen_switcher_layer());
}
