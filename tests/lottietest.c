/* Feasibility probe for lv_lottie on the KMS display. LOTTIETEST_SNAPSHOT=path%d
 * dumps the display every 125 ms as raw XRGB8888. */
#include <lvgl/lvgl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define SIZE 324

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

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

int main(int argc, char **argv)
{
    const char *json = argc > 1 ? argv[1] : LOTTIE_JSON;
    FILE *f = fopen(json, "rb");
    if (!f) {
        perror(json);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    rewind(f);
    char *data = malloc(len + 1);
    if (fread(data, 1, len, f) != (size_t)len)
        return 1;
    data[len] = '\0';
    fclose(f);

    lv_init();
    lv_tick_set_cb(now_ms);
    lv_display_t *disp = lv_chutney_drm_create();
    if (!disp)
        return 1;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B0F10), 0);

    lv_obj_t *lottie = lv_lottie_create(scr);
    static uint8_t buf[SIZE * SIZE * 4 + 64];
    lv_lottie_set_buffer(lottie, SIZE, SIZE, buf);
    lv_lottie_set_src_data(lottie, data, (size_t)len);
    lv_obj_center(lottie);
    if (getenv("LOTTIETEST_SNAPSHOT"))
        lv_timer_create(snapshot, 125, getenv("LOTTIETEST_SNAPSHOT"));

    uint32_t end = now_ms() + 12000;
    while ((int32_t)(end - now_ms()) > 0) {
        uint32_t idle = lv_timer_handler();
        usleep((idle ? (idle < 20 ? idle : 20) : 1) * 1000);
    }
    lv_display_delete(disp);
    return 0;
}
