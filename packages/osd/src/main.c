/* osd: keymon, batmon and the game switcher as one event loop on the one
 * overlay plane (osd.md). */
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <png.h>

#include "battery.h"
#include "input.h"
#include "keys.h"
#include "osd.h"
#include "power.h"
#include "screen.h"
#include "switcher.h"
#include "sys.h"

#define FLAGS_MS 200

int32_t osd_w = REF_W, osd_h = REF_H;
double osd_scale = 1.0;
bool osd_debug;

static volatile sig_atomic_t quit, reload;
static const char *snapshot_path;

uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void on_signal(int sig)
{
    if (sig == SIGTERM || sig == SIGINT)
        quit = 1;
    else
        reload = 1;
}

/* OSD_SNAPSHOT: the display's buffer as a PNG with alpha, for looking at
 * the screen off the unit */
static void snapshot(void)
{
    if (!snapshot_path)
        return;
    lv_display_t *disp = lv_display_get_default();
    lv_refr_now(disp);
    lv_draw_buf_t *buf = lv_display_get_buf_active(disp);
    FILE *f = buf ? fopen(snapshot_path, "wb") : NULL;
    if (!f)
        return;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(png);
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        fclose(f);
        return;
    }
    png_init_io(png, f);
    png_set_IHDR(png, info, buf->header.w, buf->header.h, 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    uint8_t *row = malloc(buf->header.w * 4);
    for (uint32_t y = 0; y < buf->header.h; y++) {
        const uint32_t *px = (const uint32_t *)(buf->data + (size_t)y * buf->header.stride);
        for (uint32_t x = 0; x < buf->header.w; x++) {
            row[x * 4] = px[x] >> 16;
            row[x * 4 + 1] = px[x] >> 8;
            row[x * 4 + 2] = px[x];
            row[x * 4 + 3] = px[x] >> 24;
        }
        png_write_row(png, row);
    }
    free(row);
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    fclose(f);
}

/* the runtime asks for the switcher with its flag once MainUI has gone */
static void check_flags(void)
{
    if (temp_flag("settings_changed")) {
        temp_flag_set("settings_changed", false);
        sys_settings_load();
        battery_reload();
    }
    if (!switcher_active() && file_exists(SWITCHER_FLAG)) {
        enum sys_state s = sys_state(NULL);
        if (s != STATE_MAINUI && s != STATE_GAME)
            switcher_enter(false);
    }
}

int main(void)
{
    osd_debug = getenv("OSD_DEBUG") != NULL;
    snapshot_path = getenv("OSD_SNAPSHOT");
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGUSR1, on_signal);
    signal(SIGHUP, on_signal);
    /* Onion's list helpers rewrite files beside the working directory */
    if (chdir(SYSDIR) != 0)
        fprintf(stderr, "osd: cannot enter " SYSDIR "\n");

    lv_init();
    lv_tick_set_cb(now_ms);
    if (!lv_chutney_drm_screen_size(&osd_w, &osd_h)) {
        fprintf(stderr, "osd: no display\n");
        return 1;
    }
    osd_scale = (double)osd_w / REF_W;
    if (!screen_init()) {
        fprintf(stderr, "osd: no overlay display\n");
        return 1;
    }
    if (!input_open())
        fprintf(stderr, "osd: no input device\n");

    sys_device_init();
    sys_settings_load();
    sys_shm_init();
    sys_set_volume(cfg.mute ? 0 : cfg.volume);
    sys_set_brightness(cfg.brightness);
    sys_lang_load();
    switcher_init();
    battery_init();
    dbg("up: %dx%d", osd_w, osd_h);

    struct pollfd pfd = {.fd = input_fd(), .events = POLLIN};
    uint32_t flags_at = 0;
    while (!quit) {
        uint32_t idle = lv_timer_handler();
        if (idle > 50)
            idle = 50;
        if (poll(&pfd, pfd.fd >= 0 ? 1 : 0, idle) > 0) {
            gs_key k;
            bool any = false;
            while (input_next(&k)) {
                any = true;
                if (k.code == GS_BTN_POWER) {
                    power_event(&k);
                    continue;
                }
                if (power_suspended())
                    continue;
                if (k.code == GS_BTN_VOLUME_UP || k.code == GS_BTN_VOLUME_DOWN)
                    keys_volume(&k);
                else if (switcher_active())
                    switcher_key(&k);
                else
                    keys_event(&k);
            }
            if (any) {
                power_activity();
                snapshot();
            }
        }
        if (reload) {
            reload = 0;
            sys_settings_load();
            battery_reload();
        }
        if (now_ms() - flags_at >= FLAGS_MS) {
            flags_at = now_ms();
            check_flags();
            /* MainUI changes the brightness itself; follow it */
            int b;
            if (!switcher_active() && sys_shm_brightness(&b)) {
                cfg.brightness = b;
                sys_set_brightness(b);
            }
        }
        keys_tick();
        power_tick();
        battery_tick();
        switcher_tick();
        screen_tick();
        screen_present();
    }
    battery_close();
    input_close();
    return 0;
}
