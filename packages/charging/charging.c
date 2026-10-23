/* charging: the charging screen on LVGL's KMS display (lv_chutney_drm).
 * The chutney pot cooks while the unit charges: chutney-pot.json, the
 * Lottie that svg2lottie.py makes of chutney-pot.svg at build time (the
 * chutney's surface travelling, the flames flickering), played by
 * lv_lottie in the middle of the screen.
 *
 * The power button: a press turns the screen off and on again; held, it
 * boots (exit 0, with a short rumble). Unplugged, the screen goes off and
 * `shutdown` runs (the charging service's, which flags it to power off).
 * Nothing pressed for 15 s does the same on the Plus; the Mini has no
 * power-off, so it only turns the screen off. The CPU governor is
 * powersave meanwhile, as in the suspend service. */
#include <lvgl/lvgl.h>

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef POT_JSON
#error POT_JSON: the store path of chutney-pot.json
#endif

#define INPUT_DEV   "/dev/input/event0"
#define MODEL_FILE  "/tmp/deviceModel"
#define SYSTEM_JSON "/mnt/SDCARD/system.json"
#define GOVERNOR    "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor"
#define GPIO        "/sys/class/gpio/"
#define GPIO_PIN    "/sys/devices/gpiochip0/gpio/"
#define SCREEN_GPIO "4"     /* the backlight */
#define RUMBLE_GPIO "48"
#define CHARGE_GPIO "59"    /* the Mini's charger detect */

#define POLL_MS    50       /* the keys are polled, not woken on */
#define HOLD_MS    500      /* the power button held this long boots */
#define TIMEOUT_MS 15000    /* nothing pressed: off */
#define CHARGE_MS  1000

#define POT_PX 324          /* the pot's 72 units at 4.5 px, the mock-up's size on 640x480 */
#define BACKGROUND 0x0B0F10 /* the SVG's */
/* The pot's outline (y 15.5..57.5) centred on the screen, where the boot logo
 * has it: the viewBox's centre, y 43, is 6.5 units (29 px) below the pot's. */
#define POT_DY 29

static volatile sig_atomic_t quit;
static int ev_fd = -1;
static bool mini;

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

static bool file_write(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = write(fd, s, strlen(s));
    close(fd);
    return n == (ssize_t)strlen(s);
}

static bool file_read(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0)
        return false;
    buf[n] = '\0';
    return true;
}

static void gpio_out(const char *pin, const char *value)
{
    char path[64];
    file_write(GPIO "export", pin);
    snprintf(path, sizeof path, GPIO_PIN "gpio%s/direction", pin);
    file_write(path, "out");
    snprintf(path, sizeof path, GPIO_PIN "gpio%s/value", pin);
    file_write(path, value);
}

static void screen_set(bool on)
{
    gpio_out(SCREEN_GPIO, on ? "1" : "0");
    if (on)
        file_write(GPIO "unexport", SCREEN_GPIO);
}

static void rumble(void)
{
    static const int ms[] = {0, 50, 100, 150};
    char json[4096], *p;
    int level = 2;
    if (file_read(SYSTEM_JSON, json, sizeof json) && (p = strstr(json, "\"vibration\":")))
        level = atoi(p + strlen("\"vibration\":"));
    if (level < 0 || level > 3 || !ms[level])
        return;
    gpio_out(RUMBLE_GPIO, "0");
    usleep(ms[level] * 1000);
    gpio_out(RUMBLE_GPIO, "1");
}

static bool charging(void)
{
    char buf[128];
    if (mini) {
        if (!file_read(GPIO_PIN "gpio" CHARGE_GPIO "/value", buf, sizeof buf)) {
            file_write(GPIO "export", CHARGE_GPIO);
            file_write(GPIO_PIN "gpio" CHARGE_GPIO "/direction", "in");
            if (!file_read(GPIO_PIN "gpio" CHARGE_GPIO "/value", buf, sizeof buf))
                return true;   /* unknown: stay up rather than power off */
        }
        return buf[0] == '1';
    }
    /* axp_test prints {"battery":N, "voltage":N, "charging":N}; 3 is charging */
    FILE *p = popen("axp_test", "r");
    if (!p)
        return true;
    char *line = fgets(buf, sizeof buf, p);
    pclose(p);
    const char *c = line ? strstr(line, "\"charging\":") : NULL;
    return !c || atoi(c + strlen("\"charging\":")) == 3;
}

/* The file's bytes, which the player keeps referring to */
static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "charging: %s: %s\n", path, strerror(errno));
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
    return pot;
}

/* CHARGING_SNAPSHOT: the frame before the one just drawn (the other page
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
    char buf[32], governor[32] = "";
    bool off = false, screen_on = true, pressed = false;
    uint32_t pressed_at = 0;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    mini = file_read(MODEL_FILE, buf, sizeof buf) && atoi(buf) == 283;
    ev_fd = open(INPUT_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (ev_fd < 0) {
        fprintf(stderr, "charging: %s: %s\n", INPUT_DEV, strerror(errno));
        return 1;
    }

    lv_init();
    lv_tick_set_cb(now_ms);
    lv_display_t *disp = lv_chutney_drm_create();
    if (!disp)
        return 1;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(BACKGROUND), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_t *pot = pot_create(scr);
    if (!pot)
        return 1;
    lv_anim_t *play = lv_lottie_get_anim(pot);
    if (getenv("CHARGING_SNAPSHOT"))
        lv_timer_create(snapshot, 125, getenv("CHARGING_SNAPSHOT"));

    if (file_read(GOVERNOR, governor, sizeof governor))
        file_write(GOVERNOR, "powersave");

    uint32_t last_key = now_ms(), charge_checked = last_key;
    while (!quit) {
        uint32_t idle = lv_timer_handler();
        struct pollfd p = { .fd = ev_fd, .events = POLLIN };
        poll(&p, 1, screen_on ? (int)(idle < POLL_MS ? idle : POLL_MS) : CHARGE_MS);

        struct input_event ev;
        uint32_t now = now_ms();
        while (read(ev_fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
            if (ev.type != EV_KEY || ev.value == 2)
                continue;
            last_key = now;
            if (ev.code != KEY_POWER)
                continue;
            if (ev.value) {
                pressed = true;
                pressed_at = now;
            } else if (pressed) {
                pressed = false;
                screen_on = !screen_on;
                screen_set(screen_on);
                if (screen_on)
                    lv_anim_resume(play);
                else
                    lv_anim_pause(play);
            }
        }
        if (pressed && now - pressed_at >= HOLD_MS)
            break;   /* boot */
        if (now - charge_checked >= CHARGE_MS) {
            charge_checked = now;
            if (!charging()) {
                off = true;
                break;
            }
        }
        if (screen_on && now - last_key >= TIMEOUT_MS) {
            if (!mini) {
                off = true;
                break;
            }
            screen_on = false;
            screen_set(false);
            lv_anim_pause(play);
        }
    }

    if (off) {
        screen_set(false);
        if (system("shutdown") != 0)
            fprintf(stderr, "charging: shutdown failed\n");
    } else {
        if (!screen_on)
            screen_set(true);
        rumble();
    }
    if (governor[0])
        file_write(GOVERNOR, governor);
    lv_display_delete(disp);
    close(ev_fd);
    return 0;
}
