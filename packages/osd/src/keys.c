#include "keys.h"

#include <linux/input.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "osd.h"
#include "screen.h"
#include "switcher.h"
#include "sys.h"

#define LONG_PRESS_MAINUI_MS 300
#define LONG_PRESS_GAME_MS 700
#define DOUBLE_PRESS_MS 300
#define HOLD_COMBO_MS 2000
#define SAVE_DEBOUNCE_MS 150

static struct {
    bool menu_held, menu_combo, menu_long, menu_grabbed, menu_ignore_release;
    uint32_t menu_down_at, menu_single_due;   /* single press pending until the double-press window closes */
    enum sys_state menu_state;
    pid_t menu_pid;
    bool select_held, select_combo, start_held, l2_held, r2_held;
    bool vol_up_held, vol_down_held, muted_by_combo;
    uint32_t menu_a_at, menu_b_at;   /* Menu+A screen recorder, Menu+B blue light, after a 2 s hold */
    bool settings_dirty;
    uint32_t settings_at;
    int konami;
} st;

static const int konami[] = {GS_BTN_UP, GS_BTN_UP, GS_BTN_DOWN, GS_BTN_DOWN, GS_BTN_LEFT, GS_BTN_RIGHT,
                             GS_BTN_LEFT, GS_BTN_RIGHT, GS_BTN_B, GS_BTN_A};

static void settings_changed(void)
{
    st.settings_dirty = true;
    st.settings_at = now_ms();
}

static void volume_changed(void)
{
    sys_set_volume(cfg.mute ? 0 : cfg.volume);
    screen_bar(cfg.volume, 20, cfg.mute ? BAR_MUTE : BAR_VOLUME);
    settings_changed();
}

static void volume_step(int delta)
{
    int v = cfg.volume + delta;
    if (v < 0)
        v = 0;
    if (v > 20)
        v = 20;
    if (delta > 0 && cfg.mute)
        cfg.mute = 0;   /* volume up unmutes first */
    else
        cfg.volume = v;
    volume_changed();
}

void keys_brightness_step(int delta)
{
    int b = cfg.brightness + delta;
    if (b >= 0 && b <= 10) {
        cfg.brightness = b;
        sys_set_brightness(b);
        settings_changed();
    }
    screen_bar(cfg.brightness, 10, BAR_BRIGHTNESS);
}

static void grab(bool on)
{
    if (on == st.menu_grabbed)
        return;
    if (ioctl(input_fd(), EVIOCGRAB, on ? 1 : 0) == 0)
        st.menu_grabbed = on;
}

/* ---- the Menu button's actions, Onion's numbering ---- */

void keys_exit_to_menu(bool quick_switch)
{
    if (quick_switch)
        temp_flag_set("quick_switch", true);
    if (ra_autosave_enabled()) {
        ra_cmd("PAUSE");
        switcher_show_saving();
    }
    ra_cmd("QUIT");   /* the autosave writes the state's thumbnail, the switcher's picture */
}

static void mainui_action(int id)
{
    switch (id) {
    case 1:   /* the switcher, once MainUI has gone */
        flag_set(SYSDIR "/", ".runGameSwitcher", true);
        if (sys_supervised())
            sys_covers(false);
        else
            sys_kill_mainui(st.menu_pid);
        break;
    case 2:   /* resume the last game; supervised, the launch takes covers down */
        if (sys_resume_game(0) && !sys_supervised())
            sys_kill_mainui(st.menu_pid);
        break;
    default:
        break;
    }
}

static void game_action(int id)
{
    switch (id) {
    case 1:
        flag_set(SYSDIR "/", ".runGameSwitcher", true);
        switcher_enter(true);
        break;
    case 2:
        keys_exit_to_menu(false);
        break;
    case 3:
        keys_exit_to_menu(true);
        break;
    case 4:
        ra_cmd("MENU_TOGGLE");
        break;
    default:
        break;
    }
}

static int action_for(enum sys_state s, int which /* 0 single 1 long 2 double */)
{
    if (s == STATE_MAINUI)
        return which == 0 ? cfg.mainui_single : which == 1 ? cfg.mainui_long : cfg.mainui_double;
    if (s == STATE_GAME)
        return which == 0 ? cfg.ingame_single : which == 1 ? cfg.ingame_long : cfg.ingame_double;
    return 0;
}

static void menu_action(int which)
{
    int id = action_for(st.menu_state, which);
    dbg("menu %s press in state %d: action %d", which == 0 ? "single" : which == 1 ? "long" : "double", st.menu_state, id);
    if (id && cfg.haptics)
        sys_rumble(50);
    grab(false);
    if (st.menu_state == STATE_MAINUI)
        mainui_action(id);
    else if (st.menu_state == STATE_GAME)
        game_action(id);
}

static void menu_event(int value)
{
    uint32_t now = now_ms();
    if (value == KEY_PRESSED) {
        if (st.menu_single_due) {   /* the second press of a double */
            st.menu_single_due = 0;
            st.menu_ignore_release = true;
            menu_action(2);
            return;
        }
        st.menu_held = true;
        st.menu_long = false;
        /* a shortcut's other key often lands first: Menu is a combo then too */
        st.menu_combo = input_other_held(GS_BTN_MENU);
        if (st.menu_combo)
            dbg("menu down with another key held: combo");
        st.menu_down_at = now;
        st.menu_state = sys_state(&st.menu_pid);
        /* MainUI must not see the press that is ours */
        if (st.menu_state == STATE_MAINUI && cfg.mainui_single)
            grab(true);
    }
    else if (value == KEY_REPEAT) {
        uint32_t limit = st.menu_state == STATE_MAINUI ? LONG_PRESS_MAINUI_MS : LONG_PRESS_GAME_MS;
        if (st.menu_held && !st.menu_long && !st.menu_combo && now - st.menu_down_at >= limit) {
            st.menu_long = true;
            menu_action(1);
        }
    }
    else {
        bool was_held = st.menu_held;
        st.menu_held = false;
        if (st.menu_ignore_release) {
            st.menu_ignore_release = false;
            return;
        }
        if (!was_held || st.menu_long || st.menu_combo) {
            grab(false);
            return;
        }
        if (action_for(st.menu_state, 2))
            st.menu_single_due = st.menu_down_at + DOUBLE_PRESS_MS;   /* a second press turns it into a double */
        else
            menu_action(0);
    }
}

/* MainUI's X and Y: app:<dir> launches the app, tool:<name> runs a Tweaks
 * tool, glo (Y) marks the next launch for the game list options */
static void shortcut(const char *action)
{
    pid_t pid;
    if (sys_state(&pid) != STATE_MAINUI || !action[0])
        return;
    char cmd[1200];
    if (strcmp(action, "glo") == 0)
        temp_flag_set("launch_alt", true);
    else if (strncmp(action, "app:", 4) == 0) {
        char config[600], launch[256];
        snprintf(config, sizeof(config), SDCARD "/App/%s/config.json", action + 4);
        if (!file_key_value(config, "\"launch\"", launch, sizeof(launch), ':'))
            return;
        launch[strcspn(launch, ",")] = '\0';
        snprintf(cmd, sizeof(cmd), "cd " SDCARD "/App/%s; chmod a+x ./%s; ./%s", action + 4, launch, launch);
        file_write("/tmp/cmd_to_run.sh", cmd);
        sys_kill_mainui(pid);
    }
    else if (strncmp(action, "tool:", 5) == 0) {
        snprintf(cmd, sizeof(cmd), "tweaks --apply_tool \"%s\"", action + 5);
        file_write("/tmp/cmd_to_run.sh", cmd);
        sys_kill_mainui(pid);
    }
}

/* a key pressed while Menu or Select is down makes that press a combo */
static void combo(const gs_key *k)
{
    if (k->value != KEY_PRESSED)
        return;
    if (st.menu_held) {
        st.menu_combo = true;
        grab(false);
    }
    if (st.select_held)
        st.select_combo = true;
}

void keys_volume(const gs_key *k)
{
    bool up_key = k->code == GS_BTN_VOLUME_UP, held = k->value != KEY_RELEASED;
    combo(k);
    if (st.menu_held) {   /* Menu + volume: brightness */
        if (held)
            keys_brightness_step(up_key ? 1 : -1);
        return;
    }
    if (up_key)
        st.vol_up_held = held;
    else
        st.vol_down_held = held;
    if (st.vol_up_held && st.vol_down_held) {   /* both: mute */
        if (!st.muted_by_combo) {
            st.muted_by_combo = true;
            cfg.mute = !cfg.mute;
            volume_changed();
        }
        return;
    }
    if (!st.vol_up_held && !st.vol_down_held)
        st.muted_by_combo = false;
    if (st.muted_by_combo)
        return;
    if (k->value == KEY_RELEASED || k->value == KEY_REPEAT)
        volume_step(up_key ? 1 : -1);
}

void keys_event(const gs_key *k)
{
    bool down = k->value == KEY_PRESSED, up = k->value == KEY_RELEASED, held = k->value != KEY_RELEASED;

    if (k->code == GS_BTN_MENU) {
        menu_event(k->value);
        return;
    }
    combo(k);

    switch (k->code) {
    case GS_BTN_SELECT:
        if (down) {
            st.select_held = true;
            st.select_combo = false;
        }
        else if (up) {
            st.select_held = false;
            /* Select alone in MainUI opens its menu: hand it a Menu press */
            if (!st.select_combo && sys_state(NULL) == STATE_MAINUI) {
                input_inject(GS_BTN_MENU, KEY_PRESSED);
                input_inject(GS_BTN_MENU, KEY_RELEASED);
            }
        }
        break;
    case GS_BTN_START:
        st.start_held = held;
        break;
    case GS_BTN_L2:
    case GS_BTN_R2:
        if (k->code == GS_BTN_L2)
            st.l2_held = held;
        else
            st.r2_held = held;
        if (down && st.start_held) {   /* Start + L2/R2: audio boost, both: back to the setting */
            if (st.l2_held && st.r2_held)
                sys_set_volume(cfg.mute ? 0 : cfg.volume);
            else
                sys_volume_boost(k->code == GS_BTN_R2 ? 3 : -3);
        }
        break;
    case GS_BTN_L1:
    case GS_BTN_R1:
        if (down && st.select_held && st.start_held && config_flag(".cpuClockHotkey")) {
            char msg[64];
            sys_cpu_clock(k->code == GS_BTN_R1 ? 100 : -100, msg, sizeof(msg));
            screen_text(msg);
        }
        break;
    case GS_BTN_X:
        if (down)
            shortcut(cfg.button_x);
        break;
    case GS_BTN_Y:
        if (down)
            shortcut(cfg.button_y);
        break;
    case GS_BTN_A:
        st.menu_a_at = down && st.menu_held ? now_ms() : 0;
        break;
    case GS_BTN_B:
        st.menu_b_at = down && st.menu_held ? now_ms() : 0;
        break;
    default:
        break;
    }

    if (down && (k->code == GS_BTN_B || k->code == GS_BTN_X))
        temp_flag_set("launch_alt", false);

    /* the Konami code in MainUI */
    if (down && st.menu_state != STATE_GAME) {
        if (k->code == konami[st.konami]) {
            if (++st.konami == (int)(sizeof(konami) / sizeof(konami[0]))) {
                st.konami = 0;
                pid_t pid;
                if (sys_state(&pid) == STATE_MAINUI) {
                    file_write(CMD_TO_RUN, "easter");
                    sys_kill_mainui(pid);
                }
            }
        }
        else
            st.konami = k->code == GS_BTN_UP;
    }
}

void keys_tick(void)
{
    uint32_t now = now_ms();
    if (st.menu_single_due && (int32_t)(now - st.menu_single_due) >= 0) {
        st.menu_single_due = 0;
        menu_action(0);
    }
    if (st.menu_a_at && now - st.menu_a_at >= HOLD_COMBO_MS) {
        st.menu_a_at = 0;
        if (cfg.rec_hotkey)
            sys_run(SCRIPT_DIR "/screen_recorder.sh toggle");
    }
    if (st.menu_b_at && now - st.menu_b_at >= HOLD_COMBO_MS) {
        st.menu_b_at = 0;
        sys_run(temp_flag(".blfOn") ? SCRIPT_DIR "/blue_light.sh disable" : SCRIPT_DIR "/blue_light.sh enable");
        temp_flag_set(".blfIgnoreSchedule", true);
    }
    if (st.settings_dirty && now - st.settings_at >= SAVE_DEBOUNCE_MS) {
        st.settings_dirty = false;
        sys_settings_save();
    }
}
