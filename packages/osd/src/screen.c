#include "screen.h"

#include "icons.h"

#define BAR_MS 2000
#define TEXT_MS 1000
#define BLINK_MS 500
#define WARN_W 34
#define WARN_H 15
#define WARN_MARGIN 15

static lv_display_t *disp;
static bool shown;
/* The bar at 640x480: a 40 x 369 column at the left edge, a 20 px track
 * whose white rim holds the channel, and the badge below it. */
#define BAR_X 4
#define BAR_W 40
#define BAR_H 369
#define TRACK_X 10
#define TRACK_Y 4
#define TRACK_W 20
#define TRACK_H 317
#define TRACK_RIM 4
#define THUMB_D 18
#define BADGE_Y 331
#define BADGE_D 34
#define BADGE_ICON 16
#define BADGE_SUN 22
#define BAR_FILL 0x9760FE
#define BAR_CHANNEL 0xBBC3CB
#define BAR_EDGE 0x101724
#define BAR_BADGE 0xF6EEFF

static lv_obj_t *switcher, *bar, *bar_fill, *bar_thumb, *bar_icon, *text, *warning;
static int32_t channel_y, channel_w, channel_h;
static uint32_t bar_until, text_until;
static lv_timer_t *blink;

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    return o;
}

static lv_obj_t *disc(lv_obj_t *parent, int32_t d, uint32_t color)
{
    lv_obj_t *o = box(parent);
    lv_obj_set_size(o, d, d);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    return o;
}

static void create_bar(lv_obj_t *root)
{
    bar = box(root);
    lv_obj_set_size(bar, S(BAR_W), S(BAR_H));

    lv_obj_t *track = box(bar);
    lv_obj_set_pos(track, S(TRACK_X), S(TRACK_Y));
    lv_obj_set_size(track, S(TRACK_W), S(TRACK_H));
    lv_obj_set_style_radius(track, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(track, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);

    channel_w = S(TRACK_W) - 2 * S(TRACK_RIM);
    channel_h = S(TRACK_H) - 2 * S(TRACK_RIM);
    channel_y = S(TRACK_Y) + S(TRACK_RIM);
    lv_obj_t *channel = disc(track, 0, BAR_CHANNEL);
    lv_obj_set_pos(channel, S(TRACK_RIM), S(TRACK_RIM));
    lv_obj_set_size(channel, channel_w, channel_h);
    bar_fill = disc(channel, 0, BAR_FILL);

    bar_thumb = disc(bar, S(THUMB_D), 0xFFFFFF);
    lv_obj_set_style_border_color(bar_thumb, lv_color_hex(BAR_EDGE), 0);
    lv_obj_set_style_border_width(bar_thumb, S(2), 0);

    lv_obj_t *badge = disc(bar, S(BADGE_D), BAR_BADGE);
    lv_obj_set_pos(badge, (S(BAR_W) - S(BADGE_D)) / 2, S(BADGE_Y));
    lv_obj_set_style_border_color(badge, lv_color_white(), 0);
    lv_obj_set_style_border_width(badge, S(3), 0);

    bar_icon = icon(badge, FA_SOLID, FA_SUN, BADGE_SUN, lv_color_hex(BAR_FILL));
    /* the glyphs sit a pixel high in tiny_ttf's line box */
    lv_obj_align(bar_icon, LV_ALIGN_CENTER, 0, S(1));

    lv_obj_set_hidden(bar, true);
}

static void blink_cb(lv_timer_t *t)
{
    lv_obj_set_hidden(warning, !lv_obj_is_hidden(warning));
}

bool screen_init(void)
{
    disp = lv_chutney_overlay_create(osd_w, osd_h);
    if (!disp)
        return false;
    lv_obj_t *root = lv_display_get_screen_active(disp);
    lv_obj_remove_style_all(root);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);

    switcher = box(root);
    lv_obj_set_size(switcher, osd_w, osd_h);
    lv_obj_set_hidden(switcher, true);

    /* the red battery outline: a 30x15 body and a 4x11 head, 15 px in from the top right */
    warning = box(root);
    lv_obj_set_size(warning, WARN_W, WARN_H);
    lv_obj_set_pos(warning, osd_w - WARN_MARGIN - WARN_W, WARN_MARGIN);
    lv_obj_t *body = box(warning);
    lv_obj_set_size(body, 30, WARN_H);
    lv_obj_set_style_border_color(body, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_border_width(body, 1, 0);
    lv_obj_set_style_border_opa(body, LV_OPA_COVER, 0);
    lv_obj_t *head = box(warning);
    lv_obj_set_pos(head, 30, 2);
    lv_obj_set_size(head, 4, 11);
    lv_obj_set_style_bg_color(head, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);
    lv_obj_set_hidden(warning, true);

    create_bar(root);

    text = lv_label_create(root);
    lv_obj_set_style_text_font(text, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(text, lv_color_white(), 0);
    lv_obj_set_style_bg_color(text, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(text, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(text, 10, 0);
    lv_obj_set_pos(text, 10, 10);
    lv_obj_set_hidden(text, true);
    return true;
}

lv_obj_t *screen_switcher_layer(void) { return switcher; }

void screen_switcher_visible(bool on)
{
    lv_obj_set_hidden(switcher, !on);
    if (on)
        lv_obj_move_background(switcher);
}

void screen_bar(int value, int max, enum screen_bar_icon kind)
{
    if (value < 0)
        value = 0;
    if (value > max)
        value = max;
    lv_obj_set_pos(bar, S(BAR_X), (osd_h - S(BAR_H)) / 2);
    /* the thumb's centre travels between the channel's rounded ends */
    int32_t travel = channel_h - channel_w;
    int32_t filled = channel_w / 2 + (max > 0 ? travel * value / max : 0);
    lv_obj_set_pos(bar_fill, 0, channel_h - filled);
    lv_obj_set_size(bar_fill, channel_w, filled);
    lv_obj_set_pos(bar_thumb, (S(BAR_W) - S(THUMB_D)) / 2, channel_y + channel_h - filled - S(THUMB_D) / 2);
    if (kind == BAR_BRIGHTNESS)
        icon_set(bar_icon, FA_SOLID, FA_SUN, BADGE_SUN);
    else
        icon_set(bar_icon, FA_SOLID, kind == BAR_MUTE ? FA_VOLUME_XMARK : FA_VOLUME_HIGH, BADGE_ICON);
    lv_obj_set_hidden(bar, false);
    lv_obj_move_foreground(bar);
    bar_until = now_ms() + BAR_MS;
}

void screen_bar_hide(void) { lv_obj_set_hidden(bar, true); }

void screen_text(const char *s)
{
    lv_label_set_text(text, s);
    lv_obj_set_hidden(text, false);
    lv_obj_move_foreground(text);
    text_until = now_ms() + TEXT_MS;
}

void screen_warning(bool on)
{
    if (on && !blink) {
        lv_obj_set_hidden(warning, false);
        blink = lv_timer_create(blink_cb, BLINK_MS, NULL);
    }
    else if (!on && blink) {
        lv_timer_delete(blink);
        blink = NULL;
        lv_obj_set_hidden(warning, true);
    }
}

void screen_tick(void)
{
    uint32_t now = now_ms();
    if (!lv_obj_is_hidden(bar) && (int32_t)(now - bar_until) >= 0)
        lv_obj_set_hidden(bar, true);
    if (!lv_obj_is_hidden(text) && (int32_t)(now - text_until) >= 0)
        lv_obj_set_hidden(text, true);
}

/* The plane up while a layer shows (the warning counts while it blinks),
 * down otherwise so nothing of the buffer lingers over the screen. */
void screen_present(void)
{
    bool any = !lv_obj_is_hidden(switcher) || !lv_obj_is_hidden(bar) || !lv_obj_is_hidden(text) || blink;
    if (any && !shown)
        shown = lv_chutney_overlay_show(disp, 0, 0);
    else if (!any && shown) {
        lv_chutney_overlay_hide(disp);
        shown = false;
    }
}
