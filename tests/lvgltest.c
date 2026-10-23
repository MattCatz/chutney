/* Smoke test for LVGL's KMS display driver (lv_chutney_drm). The spinner's
 * redraws exercise the partial cache flush. */
#include <lvgl/lvgl.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

int main(void)
{
    lv_init();
    lv_tick_set_cb(now_ms);
    lv_display_t *d = lv_chutney_drm_create();
    if (!d) return 1;
    lv_evdev_create(LV_INDEV_TYPE_KEYPAD, "/dev/input/event0");

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_palette_main(LV_PALETTE_INDIGO), 0);

    lv_obj_t *label = lv_label_create(scr);
    lv_label_set_text(label, "LVGL 9.6 on KMS\nthis text should read upright");
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 40);

    lv_obj_t *spinner = lv_spinner_create(scr);
    lv_obj_set_size(spinner, 160, 160);
    lv_obj_center(spinner);

    lv_obj_t *corner = lv_label_create(scr);
    lv_label_set_text(corner, "top-left");
    lv_obj_set_style_text_color(corner, lv_color_white(), 0);
    lv_obj_align(corner, LV_ALIGN_TOP_LEFT, 8, 8);

    uint32_t start = now_ms();
    while (now_ms() - start < 15000) {
        uint32_t idle = lv_timer_handler();
        usleep((idle ? idle : 1) * 1000);
    }
    lv_display_delete(d);
    puts("done");
    return 0;
}
