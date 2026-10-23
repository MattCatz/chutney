#include "power.h"

#include <stdlib.h>
#include <unistd.h>

#include "battery.h"
#include "osd.h"
#include "switcher.h"
#include "sys.h"

#define DEEP_SLEEP_MS 500
#define FORCE_MS 5000
#define SHUTDOWN_FALLBACK_MS 30000

static bool suspended, acted, deep;
static uint32_t down_at, last_activity, fallback_at;

static void suspend(bool on)
{
    dbg("%s", on ? "suspend" : "resume");
    /* the rootfs's s6-rc, on the live database the store switched to */
    if (system(on ? "/bin/s6-rc -b -u change suspend" : "/bin/s6-rc -b -d change suspend") != 0) {
        dbg("s6-rc failed");
        return;
    }
    suspended = on;
}

static void poweroff(void)
{
    dbg("poweroff");
    sys_rumble(100);
    temp_flag_set(".offOrder", true);
    sync();
    if (system("poweroff") != 0)
        dbg("poweroff failed");
}

/* What is in front is closed with its saves, and covers powers off
 * (game_power_off). If it has not within 30 s, power off anyway. */
 * with its saves, and the runtime shows the shutdown screen and powers off
 * (check_off_order). If it has not within 30 s, power off anyway. */
static void deep_sleep(void)
{
    pid_t pid;
    enum sys_state s = sys_state(&pid);
    dbg("deep sleep from state %d", s);
    sys_rumble(100);
    temp_flag_set(".offOrder", true);
    switch (s) {
    case STATE_MAINUI:
        sys_kill_mainui(pid);
        break;
    case STATE_GAME:
        ra_cmd("PAUSE");
        ra_cmd("QUIT");
        break;
    default:
        sys_terminate_apps();
        break;
    }
    deep = true;
    fallback_at = now_ms() + SHUTDOWN_FALLBACK_MS;
}

void power_event(const gs_key *k)
{
    uint32_t now = now_ms();
    if (k->value == KEY_PRESSED) {
        down_at = now;
        acted = false;
    }
    else if (k->value == KEY_REPEAT) {
        if (now - down_at >= FORCE_MS && !deep) {
            acted = deep = true;
            poweroff();
        }
        else if (!acted && now - down_at >= DEEP_SLEEP_MS) {
            acted = true;
            deep_sleep();
        }
    }
    else {
        if (acted)
            return;
        if (suspended)
            suspend(false);
        else if (cfg.disable_standby)
            poweroff();
        else
            suspend(true);
    }
}

void power_activity(void) { last_activity = now_ms(); }

bool power_suspended(void) { return suspended; }

void power_tick(void)
{
    if (!last_activity)
        last_activity = now_ms();
    if (deep && fallback_at && (int32_t)(now_ms() - fallback_at) >= 0) {
        fallback_at = 0;
        if (!temp_flag("shutting_down"))
            poweroff();
    }
    if (suspended || !cfg.sleep_timer || battery_charging() || temp_flag("stay_awake"))
        return;
    if (now_ms() - last_activity > (uint32_t)cfg.sleep_timer * 60 * 1000)
        suspend(true);
}
