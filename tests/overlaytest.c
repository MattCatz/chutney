/* chutney_drm overlay display probe: batmon's low-battery icon through
 * lv_chutney_overlay_create/show/hide, from a process that is not the DRM
 * master, over whatever owns the screen. Run on the unit as root. */
#include <lvgl/lvgl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define WARN_W 34
#define WARN_H 15
#define WARN_MARGIN 15
#define WARN_COLOR 0xFF0000

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void say(const char *msg)
{
    printf("%6u ms  %s\n", now_ms(), msg);
    fflush(stdout);
}

int main(void)
{
    lv_display_t *disp;
    lv_obj_t *screen, *body, *head;

    lv_init();
    lv_tick_set_cb(now_ms);
    disp = lv_chutney_overlay_create(WARN_W, WARN_H);
    if (!disp) { fprintf(stderr, "no overlay display\n"); return 1; }

    screen = lv_display_get_screen_active(disp);
    body = lv_obj_create(screen);
    lv_obj_remove_style_all(body);
    lv_obj_set_pos(body, 0, 0);
    lv_obj_set_size(body, 30, WARN_H);
    lv_obj_set_style_border_color(body, lv_color_hex(WARN_COLOR), 0);
    lv_obj_set_style_border_width(body, 1, 0);
    lv_obj_set_style_border_opa(body, LV_OPA_COVER, 0);
    head = lv_obj_create(screen);
    lv_obj_remove_style_all(head);
    lv_obj_set_pos(head, 30, 2);
    lv_obj_set_size(head, 4, 11);
    lv_obj_set_style_bg_color(head, lv_color_hex(WARN_COLOR), 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);

    if (!lv_chutney_overlay_show(disp, -WARN_MARGIN, WARN_MARGIN)) { fprintf(stderr, "show failed\n"); return 1; }
    say("shown: red battery outline, top right");
    sleep(10);
    lv_chutney_overlay_hide(disp);
    say("hidden");
    sleep(3);
    if (!lv_chutney_overlay_show(disp, WARN_MARGIN, -WARN_MARGIN)) { fprintf(stderr, "show failed\n"); return 1; }
    say("shown: bottom left");
    sleep(5);
    lv_display_delete(disp);
    say("display deleted: icon gone");
    return 0;
}
