#include "battery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <sqlite3.h>

#include "osd.h"
#include "screen.h"
#include "sys.h"

#define CHECK_MS 30000
#define LOG_DB SDCARD "/Saves/Common/battery_logs/battery_logs.sqlite"
#define LOG_MAX 1000

static int level = -1, published = -1;
static bool charging;
static uint32_t checked_at, state_since;
static char serial[64] = "";

/* ---- the log: one row per level change, its duration filled in later ---- */

static sqlite3 *log_open(void)
{
    mkdir(SDCARD "/Saves/Common/battery_logs", 0755);
    sqlite3 *db;
    if (sqlite3_open(LOG_DB, &db) != SQLITE_OK) {
        sqlite3_close(db);
        return NULL;
    }
    sqlite3_exec(db,
                 "CREATE TABLE IF NOT EXISTS bat_activity(id INTEGER PRIMARY KEY, device_serial TEXT, bat_level INTEGER, duration INTEGER, is_charging INTEGER);"
                 "CREATE INDEX IF NOT EXISTS bat_activity_device_SN_index ON bat_activity(device_serial);"
                 "CREATE TABLE IF NOT EXISTS device_specifics(id INTEGER PRIMARY KEY, device_serial TEXT, best_session INTEGER);",
                 NULL, NULL, NULL);
    return db;
}

static void log_duration(void)
{
    uint32_t now = now_ms();
    int seconds = (now - state_since) / 1000;
    state_since = now;
    sqlite3 *db = log_open();
    if (!db)
        return;
    char *sql = sqlite3_mprintf(
        "UPDATE bat_activity SET duration = duration + %d WHERE id = (SELECT MAX(id) FROM bat_activity WHERE device_serial = %Q);",
        seconds, serial);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_free(sql);
    sqlite3_close(db);
}

static void log_level(int value, bool is_charging)
{
    sqlite3 *db = log_open();
    if (!db)
        return;
    char *sql = sqlite3_mprintf("INSERT INTO bat_activity(device_serial, bat_level, duration, is_charging) VALUES(%Q, %d, 0, %d);"
                                "DELETE FROM bat_activity WHERE (SELECT COUNT(id) FROM bat_activity) > %d AND id = (SELECT MIN(id) FROM bat_activity);",
                                serial, value, is_charging, LOG_MAX);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_free(sql);
    sqlite3_close(db);
}

/* the longest run between charges, kept for the activity tracker */
static void log_session_end(void)
{
    sqlite3 *db = log_open();
    if (!db)
        return;
    char *sql = sqlite3_mprintf(
        "INSERT OR IGNORE INTO device_specifics(device_serial, best_session) SELECT %Q, 0 WHERE NOT EXISTS (SELECT 1 FROM device_specifics WHERE device_serial = %Q);"
        "UPDATE device_specifics SET best_session = MAX(best_session, (SELECT COALESCE(SUM(duration), 0) FROM bat_activity WHERE device_serial = %Q AND id > "
        "(SELECT COALESCE(MAX(id), 0) FROM bat_activity WHERE device_serial = %Q AND is_charging = 1))) WHERE device_serial = %Q;",
        serial, serial, serial, serial, serial);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_free(sql);
    sqlite3_close(db);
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
    bool was_charging = charging;
    int l = sys_battery(&charging);
    if (l < 0 || l > 100)
        return;   /* axp_test misreads now and then; keep the last */
    if (charging) {
        if (!was_charging) {
            log_duration();
            log_session_end();
        }
        level = 500;
    }
    else
        level = l;
    if (level != published) {
        dbg("battery %d%s", level == 500 ? l : level, charging ? " charging" : "");
        log_duration();
        log_level(level, charging);
        publish();
    }
    screen_warning(!charging && cfg.warn_at > 0 && level < cfg.warn_at);
}

void battery_init(void)
{
    char *sn = file_read("/tmp/deviceSN");
    if (sn) {
        sn[strcspn(sn, "\n")] = '\0';
        snprintf(serial, sizeof(serial), "%s", sn);
        free(sn);
    }
    state_since = checked_at = now_ms();
    check();
}

void battery_tick(void)
{
    if (now_ms() - checked_at < CHECK_MS)
        return;
    checked_at = now_ms();
    check();
}

void battery_reload(void) { check(); }
int battery_level(void) { return level; }
bool battery_charging(void) { return charging; }
