/* draining: the shutdown screen on LVGL's KMS display (lv_chutney_drm).
 * A KMS program's picture goes with its DRM handle, so it leaves covers'
 * process group, which goes down with the services; s6's final kill ends it. */
 * runtime.sh starts it in the background where it showed bootScreen's End
 * screen, just before `shutdown`. It leaves the session's process group:
 * the onion service's finish kills that group as the services go down,
 * and a KMS program's picture goes with its DRM handle, so it has to
 * outlive them. s6's final kill ends it. */
#include <lvgl/lvgl.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef POT_JSON
#error POT_JSON: the store path of chutney-drain.json
#endif

#define POT_PX 324          /* the pot's 72 units at 4.5 px, as the charging screen shows it */
#define BACKGROUND 0x0B0F10 /* the SVG's */
/* The pot's outline (y 15.5..57.5) centred on the screen, where the boot logo
 * has it: the viewBox's centre, y 43, is 6.5 units (29 px) below the pot's. */
#define POT_DY 29
#define IDLE_MS 100         /* the longest wait on LVGL's timers */

static volatile sig_atomic_t quit;

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void on_signal(int sig)
{
    (void)sig;
    quit = 1;
}

/* The file's bytes, which the player keeps referring to */
static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "draining: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    *len = (size_t)ftell(f);
    rewind(f);
    char *data = malloc(*len + 1);
    if (!data || fread(data, 1, *len, f) != *len) {
        fclose(f);
        return NULL;
    }
    fclose(f);
    data[*len] = '\0';
    return data;
}

static lv_obj_t *pot_create(lv_obj_t *scr)
{
    size_t len;
    char *json = read_file(POT_JSON, &len);
    static uint8_t buf[POT_PX * POT_PX * 4 + 64];   /* +64: the player aligns it */
    if (!json)
        return NULL;
    lv_obj_t *pot = lv_lottie_create(scr);
    lv_lottie_set_buffer(pot, POT_PX, POT_PX, buf);
    lv_lottie_set_src_data(pot, json, len);
    /* The player draws ARGB, and LVGL would blend that onto the screen,
     * reading every pixel back from the write-combined page. The
     * animation's background layer covers the canvas, so it is opaque:
     * shown as XRGB it is copied instead. */
    lv_canvas_get_draw_buf(pot)->header.cf = LV_COLOR_FORMAT_XRGB8888;
    lv_obj_align(pot, LV_ALIGN_CENTER, 0, POT_DY);
    /* once: the animation ends on the empty pot, which the canvas keeps */
    lv_anim_set_repeat_count(lv_lottie_get_anim(pot), 0);
    return pot;
}

/* DRAINING_SNAPSHOT: the frame before the one just drawn (the other page
 * of the double buffer), as raw XRGB8888 rows, for looking at the screen
 * off the unit; a %d in the name numbers the frames */
static void snapshot(lv_timer_t *timer)
{
    static int count;
    char path[256];
    lv_display_t *disp = lv_display_get_default();
    lv_refr_now(disp);
    lv_draw_buf_t *buf = lv_display_get_buf_active(disp);
    snprintf(path, sizeof path, lv_timer_get_user_data(timer), count++);
    FILE *f = buf ? fopen(path, "wb") : NULL;
    if (!f)
        return;
    for (uint32_t y = 0; y < buf->header.h; y++)
        fwrite(buf->data + (size_t)y * buf->header.stride, 4, buf->header.w, f);
    fclose(f);
}

int main(void)
{
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    setsid();

    lv_init();
    lv_tick_set_cb(now_ms);
    lv_display_t *disp = lv_chutney_drm_create();
    if (!disp)
        return 1;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(BACKGROUND), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    if (!pot_create(scr))
        return 1;
    if (getenv("DRAINING_SNAPSHOT"))
        lv_timer_create(snapshot, 100, getenv("DRAINING_SNAPSHOT"));

    while (!quit) {
        uint32_t idle = lv_timer_handler();
        poll(NULL, 0, (int)(idle < IDLE_MS ? idle : IDLE_MS));
    }
    lv_display_delete(disp);
    return 0;
}
