#include "ui.h"

#include <string.h>

#include "icons.h"
#include "screen.h"
#include "sys.h"
#include "theme.h"

#define STRIP_H 60
#define ARROW_W 24
#define LEGEND_H 52
#define LEGEND_ICON 18
#define NAME_DIM_OPA 0xBE
#define DIALOG_DIM_OPA 0x55

static int view = VIEW_NORMAL;
static int header_h, footer_h;
static bool custom_header, custom_footer;

static lv_obj_t *root;
static lv_obj_t *frame, *pic, *empty, *border_l, *border_r;
static bool see_through;
static lv_obj_t *strip, *strip_dim, *arrow_l, *arrow_r, *name;
static int32_t arrow_w;
static lv_obj_t *header, *header_title, *battery_icon, *battery_text;
static lv_obj_t *footer, *status_cur, *status_total;
static lv_obj_t *pop;
static lv_obj_t *legend;
static lv_obj_t *dialog, *dialog_box, *dialog_title, *dialog_msg, *dialog_hints, *dialog_dots;
static int32_t dialog_box_w, dialog_box_h;

/* A theme image, scaled for the screen; its scaled size in w and h. */
static lv_obj_t *image(lv_obj_t *parent, const char *theme_name, int32_t *w, int32_t *h)
{
    char src[620];
    int32_t iw = 0, ih = 0;
    if (!theme_image(theme_name, src) || !theme_image_size(src, &iw, &ih)) {
        dbg("no image %s", theme_name);
        return NULL;
    }
    lv_obj_t *o = lv_image_create(parent);
    lv_image_set_src(o, src);
    if (osd_scale != 1.0) {
        lv_image_set_pivot(o, 0, 0);
        lv_image_set_scale(o, (int32_t)(256 * osd_scale));
    }
    if (w)
        *w = S(iw);
    if (h)
        *h = S(ih);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    return o;
}

static void show(lv_obj_t *o, bool on)
{
    if (!o)
        return;
    lv_obj_set_hidden(o, !on);
}

/* The theme background's top or bottom rows as a strip's backdrop: the
 * image turned 180 degrees about its top-left corner and scaled, so it is
 * drawn in the rectangle [x - w, x] by [y - h, y]; the parent clips it. */
static void background_strip(lv_obj_t *parent, int32_t strip_h, bool bottom)
{
    const char *src = theme_background();
    int32_t w, h;
    if (!src || !theme_image_size(src, &w, &h))
        return;
    lv_obj_t *o = lv_image_create(parent);
    lv_image_set_src(o, src);
    lv_image_set_pivot(o, 0, 0);
    lv_image_set_rotation(o, 1800);
    if (osd_scale != 1.0)
        lv_image_set_scale(o, (int32_t)(256 * osd_scale));
    lv_obj_set_pos(o, S(w), bottom ? strip_h : S(h));
}

static void create_header(void)
{
    int32_t w, h;
    header = box(root, 0, 0, osd_w, S(STRIP_H));
    lv_obj_t *custom = image(header, "extra/gs-top-bar", &w, &h);
    custom_header = custom && h > 1;
    header_h = custom_header ? h : custom ? 0 : S(STRIP_H);
    if (custom && !custom_header)
        lv_obj_delete(custom);
    if (!custom_header) {
        background_strip(header, S(STRIP_H), false);
        lv_obj_t *t = image(header, "bg-title", NULL, NULL);
        if (t)
            lv_obj_set_pos(t, 0, 0);
    }
    lv_obj_set_height(header, header_h);
    /* the battery icon is taller than a 40 px custom bar; Onion lets it hang over */
    lv_obj_set_overflow_visible(header, true);
    header_title = label(header, theme_font(&theme.title), theme.title.color, "");
    battery_icon = NULL;
    battery_text = label(header, theme_font_named(theme.battery.font, theme.battery.size), theme.battery.color, "");
    show(battery_text, false);
}

static void standard_footer(lv_obj_t *strip_obj, const char *a_text, const char *b_text)
{
    background_strip(strip_obj, S(STRIP_H), true);
    lv_obj_t *t = image(strip_obj, "tips-bar-bg", NULL, NULL);
    if (t)
        lv_obj_set_pos(t, 0, 0);
    const lv_font_t *hint_font = theme_font(&theme.hint);
    int32_t x = S(20), iw, ih;
    int32_t icon_cy = S(STRIP_H) - (osd_h - S(450)), text_cy = S(STRIP_H) - (osd_h - S(449));
    lv_obj_t *icon = image(strip_obj, "icon-A-54", &iw, &ih);
    if (icon) {
        lv_obj_set_pos(icon, x, icon_cy - ih / 2);
        x += iw + 5;
    }
    lv_obj_t *l = label(strip_obj, hint_font, theme.hint.color, theme.hide_hints ? " " : a_text);
    lv_obj_update_layout(l);
    lv_obj_set_pos(l, x, text_cy - lv_obj_get_height(l) / 2);
    x += lv_obj_get_width(l) + S(30);
    icon = image(strip_obj, "icon-B-54", &iw, &ih);
    if (icon) {
        lv_obj_set_pos(icon, x, icon_cy - ih / 2);
        x += iw + 5;
    }
    l = label(strip_obj, hint_font, theme.hint.color, theme.hide_hints ? " " : b_text);
    lv_obj_update_layout(l);
    lv_obj_set_pos(l, x, text_cy - lv_obj_get_height(l) / 2);
}

static void footer_status(lv_obj_t *cur, lv_obj_t *total, int current, int count)
{
    char s[16];
    snprintf(s, sizeof(s), "%d", count);
    lv_label_set_text(total, s);
    snprintf(s, sizeof(s), "%d/", count ? current : 0);
    lv_label_set_text(cur, s);
    lv_obj_update_layout(lv_obj_get_parent(total));
    int32_t cy = S(STRIP_H) - (osd_h - S(449));
    lv_obj_set_pos(total, S(620) - lv_obj_get_width(total), cy - lv_obj_get_height(total) / 2);
    lv_obj_set_pos(cur, lv_obj_get_x(total) - lv_obj_get_width(cur), cy - lv_obj_get_height(cur) / 2);
}

static void create_footer(void)
{
    int32_t w, h;
    footer = box(root, 0, osd_h - S(STRIP_H), osd_w, S(STRIP_H));
    lv_obj_t *custom = image(footer, "extra/gs-bottom-bar", &w, &h);
    custom_footer = custom && h > 1;
    footer_h = custom_footer ? h : custom ? 0 : S(STRIP_H);
    if (custom && !custom_footer)
        lv_obj_delete(custom);
    lv_obj_set_pos(footer, 0, osd_h - footer_h);
    lv_obj_set_height(footer, footer_h);
    if (custom_footer)
        return;
    standard_footer(footer, sys_lang(LANG_RESUME_UC, "RESUME"), sys_lang(LANG_BACK, "BACK"));
    const lv_font_t *hint_font = theme_font(&theme.hint);
    status_total = label(footer, hint_font, theme.total_color, "");
    status_cur = label(footer, hint_font, theme.currentpage_color, "");
}

static void create_strip(void)
{
    strip = box(root, 0, 0, osd_w, S(STRIP_H));
    strip_dim = box(strip, 0, 0, osd_w, S(STRIP_H));
    lv_obj_set_style_bg_color(strip_dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(strip_dim, NAME_DIM_OPA, 0);
    arrow_w = S(ARROW_W);
    arrow_l = icon(strip, FA_SOLID, FA_CHEVRON_LEFT, 18, lv_color_white());
    arrow_r = icon(strip, FA_SOLID, FA_CHEVRON_RIGHT, 18, lv_color_white());
    lv_obj_t *arrows[] = {arrow_l, arrow_r};
    for (int i = 0; i < 2; i++) {
        lv_obj_set_width(arrows[i], arrow_w);
        lv_obj_set_style_text_align(arrows[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(arrows[i], LV_ALIGN_LEFT_MID, 0, 0);
    }
    name = label(strip, theme_font(&theme.title), lv_color_white(), "");
    /* a long name scrolls at Onion's pace, 10 px a frame at 30 fps */
    lv_obj_set_style_anim_duration(name, lv_anim_speed_clamped(300, 300, 10000), 0);
}

static void create_dialog(void)
{
    dialog = box(root, 0, 0, osd_w, osd_h);
    lv_obj_set_style_bg_color(dialog, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dialog, DIALOG_DIM_OPA, 0);
    dialog_box = image(dialog, "pop-bg", &dialog_box_w, &dialog_box_h);
    if (!dialog_box) {
        dialog_box_w = S(450);
        dialog_box_h = S(300);
        dialog_box = box(dialog, 0, 0, dialog_box_w, dialog_box_h);
        lv_obj_set_style_bg_color(dialog_box, lv_color_hex(0x202020), 0);
        lv_obj_set_style_bg_opa(dialog_box, LV_OPA_COVER, 0);
    }
    lv_obj_set_pos(dialog_box, (osd_w - dialog_box_w) / 2, (osd_h - dialog_box_h) / 2);
    dialog_title = label(dialog, theme_font(&theme.title), theme.total_color, "");
    dialog_msg = label(dialog, theme_font(&theme.title), theme.grid_color, "");
    lv_obj_set_style_text_align(dialog_msg, LV_TEXT_ALIGN_CENTER, 0);

    /* OK and CANCEL hints, laid out leftwards from the box's bottom right */
    dialog_hints = box(dialog, 0, 0, osd_w, S(STRIP_H));
    const lv_font_t *hint_font = theme_font(&theme.hint);
    int32_t aw = 0, ah = 0, bw = 0, bh = 0;
    lv_obj_t *a = image(dialog_hints, "icon-A-54", &aw, &ah);
    lv_obj_t *ok = label(dialog_hints, hint_font, theme.hint.color, sys_lang(LANG_OK, "OK"));
    lv_obj_t *b = image(dialog_hints, "icon-B-54", &bw, &bh);
    lv_obj_t *cancel = label(dialog_hints, hint_font, theme.hint.color, sys_lang(LANG_CANCEL, "CANCEL"));
    lv_obj_update_layout(dialog_hints);
    int32_t cy = S(STRIP_H) / 2;
    int32_t x = (osd_w + dialog_box_w) / 2 - S(30) - (aw + S(5) + lv_obj_get_width(ok) + S(30) + bw + S(5) + lv_obj_get_width(cancel) + S(30));
    if (a)
        lv_obj_set_pos(a, x, cy - ah / 2);
    x += aw + S(5);
    lv_obj_set_pos(ok, x, cy - lv_obj_get_height(ok) / 2);
    x += lv_obj_get_width(ok) + S(30);
    if (b)
        lv_obj_set_pos(b, x, cy - bh / 2);
    x += bw + S(5);
    lv_obj_set_pos(cancel, x, cy - lv_obj_get_height(cancel) / 2);
    lv_obj_set_y(dialog_hints, (osd_h + dialog_box_h) / 2 - S(60) - cy);
    dialog_dots = box(dialog, 0, 0, osd_w, osd_h);
    show(dialog, false);
}

static lv_obj_t *row(lv_obj_t *parent, int32_t gap)
{
    lv_obj_t *o = box(parent, 0, 0, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(o, gap, 0);
    return o;
}

/* a button of the legend: a white disc for a letter, a pill for a word, and
 * the icon of what it does */
static void legend_key(const char *key, bool disc, const char *font, const char *glyph)
{
    lv_obj_t *pair = row(legend, S(8));
    const lv_font_t *font_key = theme_font_named(theme.hint.font, disc ? 16 : 11);
    lv_obj_t *k = label(pair, font_key, lv_color_black(), key);
    lv_obj_set_style_radius(k, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(k, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(k, LV_OPA_COVER, 0);
    lv_obj_set_style_text_align(k, LV_TEXT_ALIGN_CENTER, 0);
    if (disc) {
        lv_obj_set_size(k, S(22), S(22));
        lv_obj_set_style_pad_top(k, (S(22) - lv_font_get_line_height(font_key)) / 2, 0);
    }
    else
        lv_obj_set_style_pad_hor(k, S(5), 0);
    icon(pair, font, glyph, LEGEND_ICON, lv_color_white());
}

static void create_legend(void)
{
    legend = row(root, S(14));
    lv_obj_set_height(legend, S(LEGEND_H));
    lv_obj_set_style_pad_hor(legend, S(11), 0);
    lv_obj_set_style_radius(legend, S(10), 0);
    lv_obj_set_style_bg_color(legend, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(legend, LV_OPA_COVER * 3 / 4, 0);
    legend_key("Y", true, FA_REGULAR, FA_WINDOW_MAXIMIZE);
    legend_key("X", true, FA_REGULAR, FA_TRASH_CAN);
    legend_key("SELECT", false, FA_REGULAR, FA_CLOCK);
    legend_key("START", false, FA_SOLID, FA_BARS_STAGGERED);
    show(legend, false);
}

void ui_create(lv_obj_t *parent)
{
    root = box(parent, 0, 0, osd_w, osd_h);
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);

    frame = box(root, 0, 0, osd_w, osd_h);
    /* the frame's borders, black when the picture area is see-through */
    border_l = box(root, 0, 0, 1, osd_h);
    border_r = box(root, 0, 0, 1, osd_h);
    lv_obj_set_style_bg_color(border_l, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(border_l, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(border_r, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(border_r, LV_OPA_COVER, 0);
    show(border_l, false);
    show(border_r, false);
    pic = lv_image_create(frame);
    lv_image_set_inner_align(pic, LV_IMAGE_ALIGN_STRETCH);
    lv_image_set_antialias(pic, false);   /* rom screens are the cores' frames: nearest, as the game shows them */
    show(pic, false);
    empty = image(root, "Empty", NULL, NULL);
    if (empty) {
        lv_obj_center(empty);
        show(empty, false);
    }
    create_strip();
    create_header();
    create_footer();
    create_legend();
    pop = box(root, 0, 0, osd_w, osd_h);
    show(pop, false);
    create_dialog();
    ui_layout(VIEW_NORMAL);
}

int ui_header_height(void) { return header_h; }
int ui_footer_height(void) { return footer_h; }

void ui_layout(int v)
{
    view = v;
    bool normal = view == VIEW_NORMAL;
    int32_t left = normal ? S(theme.border_left) : 0;
    int32_t right = normal ? S(theme.border_right) : 0;

    lv_obj_set_pos(frame, left, 0);
    lv_obj_set_size(frame, osd_w - left - right, osd_h);
    lv_obj_set_size(border_l, left > 0 ? left : 1, osd_h);
    lv_obj_set_pos(border_r, osd_w - right, 0);
    lv_obj_set_size(border_r, right > 0 ? right : 1, osd_h);
    show(border_l, see_through && left > 0);
    show(border_r, see_through && right > 0);
    show(header, normal && header_h > 0);
    show(footer, normal && footer_h > 0);
    show(strip, view != VIEW_FULLSCREEN);
    lv_obj_set_pos(strip, left, osd_h - S(STRIP_H) - (normal ? footer_h : 0));
    lv_obj_set_width(strip, osd_w - left - right);
    lv_obj_set_width(strip_dim, osd_w - left - right);
    lv_obj_set_x(arrow_l, S(theme.border_left + 10) - left);
    lv_obj_set_x(arrow_r, S(630 - theme.border_right) - arrow_w - left);
    lv_obj_align(legend, LV_ALIGN_TOP_RIGHT, 0, normal ? header_h : 0);
    if (view == VIEW_FULLSCREEN)
        show(legend, false);
}

/* exported by liblvgl, but its header is not among the installed ones */
void lv_image_cache_drop(const void *src);

static void place_picture(const char *path, bool keep_aspect, bool integer)
{
    char src[640];
    int32_t iw, ih;
    snprintf(src, sizeof(src), "A:%s", path);
    /* RetroArch rewrites the thumbnail on every quit; LVGL caches decoded
     * pictures by path */
    lv_image_cache_drop(src);
    if (!theme_image_size(src, &iw, &ih) || iw <= 0 || ih <= 0) {
        show(pic, false);
        return;
    }
    double zx = (double)osd_w / iw, zy = (double)osd_h / ih;
    if (integer) {
        zx = (int)zx;
        zy = (int)zy;
    }
    if (keep_aspect)
        zx = zy = zx < zy ? zx : zy;
    int32_t w = (int32_t)(iw * zx), h = (int32_t)(ih * zy);
    lv_image_set_src(pic, src);
    lv_obj_set_size(pic, w, h);
    lv_obj_set_pos(pic, (osd_w - w) / 2 - lv_obj_get_x(frame), (osd_h - h) / 2);
    show(pic, true);
}

static void set_see_through(bool on)
{
    see_through = on;
    lv_obj_set_style_bg_opa(root, on ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    show(border_l, on && lv_obj_get_x(frame) > 0);
    show(border_r, on && lv_obj_get_x(frame) + lv_obj_get_width(frame) < osd_w);
}

void ui_see_through(bool on) { set_see_through(on); }

void ui_set_game(const gs_game *g, int index, int count, bool transparent, bool picture)
{
    show(empty, false);
    set_see_through(transparent);
    char path[620];
    if (!transparent && picture && history_screen(g, path, sizeof(path)))
        place_picture(path, true, false);
    else
        show(pic, false);

    show(arrow_l, index > 0);
    show(arrow_r, index < count - 1);

    int32_t padding = arrow_w + S(20);
    int32_t max_w = osd_w - 2 * padding;
    lv_point_t size;
    lv_text_get_size(&size, g->shortname, theme_font(&theme.title), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_label_set_text(name, g->shortname);
    int32_t w = size.x < max_w ? size.x : max_w;
    lv_label_set_long_mode(name, size.x > max_w ? LV_LABEL_LONG_MODE_SCROLL_CIRCULAR : LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(name, w);
    int32_t x = (osd_w - size.x) / 2;
    if (x < padding)
        x = padding;
    lv_obj_set_pos(name, x - lv_obj_get_x(strip), S(30) - size.y / 2);

    if (status_total)
        footer_status(status_cur, status_total, index + 1, count);
}

void ui_set_empty(void)
{
    set_see_through(false);
    show(pic, false);
    show(arrow_l, false);
    show(arrow_r, false);
    lv_label_set_text(name, "");
    show(empty, true);
    if (status_total) {
        lv_label_set_text(status_total, "0");
        lv_label_set_text(status_cur, "0/");
    }
}

void ui_set_title(const char *title)
{
    lv_label_set_text(header_title, title);
    lv_obj_update_layout(header_title);
    int32_t cy = custom_header ? header_h / 2 : S(29);
    lv_obj_set_pos(header_title, (osd_w - lv_obj_get_width(header_title)) / 2, cy - lv_obj_get_height(header_title) / 2);
}

static const char *battery_image(int percent)
{
    if (percent == 500)
        return "ic-power-charge-100%";
    if (percent < 5)
        return "power-0%-icon";
    if (percent < 30)
        return "power-20%-icon";
    if (percent < 60)
        return "power-50%-icon";
    if (percent < 90)
        return "power-80%-icon";
    return "power-full-icon";
}

/* Its height takes the icon's width, as Onion's does; a "fixed" percentage
 * sits inside the icon at offsetX from its left edge. */
void ui_set_battery(int percent)
{
    if (battery_icon)
        lv_obj_delete(battery_icon);
    int32_t iw = 0, ih = 0;
    battery_icon = image(header, battery_image(percent), &iw, &ih);

    bool visible = theme.battery.visible && percent != 500 && iw <= osd_w;
    int32_t tw = 0, th = 0;
    if (visible) {
        char s[8];
        snprintf(s, sizeof(s), "%d%%", percent);
        lv_label_set_text(battery_text, s);
        lv_obj_update_layout(battery_text);
        tw = lv_obj_get_width(battery_text);
        th = lv_obj_get_height(battery_text);
    }
    show(battery_text, visible);

    const int32_t spacer = 5;
    int32_t w = 2 * (tw + spacer) + iw, h = th > ih ? th : iw;
    if (!visible) {
        w = iw;
        h = ih;
    }
    else if (theme.battery.fixed || theme.battery.align == 1)
        w = iw > tw ? iw : tw;
    w += w % 2;
    h += h % 2;
    if (w < 48)
        w = 48;
    if (h < 48)
        h = 48;

    int32_t icon_x = 0, text_x = 0;
    if (visible) {
        int32_t off = S(theme.battery.offset_x);
        if (theme.battery.fixed)
            text_x = theme.battery.align == 2 ? iw - tw + off : theme.battery.align == 1 ? (iw - tw) / 2 + off : off;
        else if (theme.battery.align == 2) {
            icon_x = tw + spacer;
            text_x = off;
        }
        else if (theme.battery.align == 1)
            text_x = (iw - tw) / 2 + off;
        else
            text_x = iw + spacer + off;
    }

    int32_t cy = custom_header ? header_h / 2 : S(30);
    int32_t x0 = S(596) - w / 2, y0 = cy - h / 2;
    if (battery_icon)
        lv_obj_set_pos(battery_icon, x0 + icon_x, y0 + (h - ih) / 2);
    if (visible) {
        int32_t off_y = S(theme.battery.offset_y);
        /* Onion lifts Exo 2 by 7.5% of its line height */
        if (strstr(theme.battery.font, "Exo-2") || strstr(theme.battery.font, "Exo2"))
            off_y -= (int32_t)(0.075 * th);
        lv_obj_set_pos(battery_text, x0 + text_x, y0 + (h - th) / 2 + off_y);
    }
}

void ui_show_legend(bool on)
{
    show(legend, on && view != VIEW_FULLSCREEN);
}

void ui_dialog(const char *title, const char *message, bool hints)
{
    int32_t top = (osd_h - dialog_box_h) / 2;
    lv_label_set_text(dialog_title, title);
    lv_obj_update_layout(dialog_title);
    lv_obj_set_pos(dialog_title, (osd_w - lv_obj_get_width(dialog_title)) / 2, top + S(25) - lv_obj_get_height(dialog_title) / 2);
    lv_label_set_text(dialog_msg, message);
    lv_obj_update_layout(dialog_msg);
    lv_obj_set_pos(dialog_msg, (osd_w - lv_obj_get_width(dialog_msg)) / 2, top + S(160) - lv_obj_get_height(dialog_msg) / 2);
    show(dialog_hints, hints);
    show(dialog, true);
    lv_obj_move_foreground(dialog);
}

void ui_dialog_hide(void)
{
    show(dialog, false);
    lv_obj_clean(dialog_dots);
}

void ui_dialog_progress(const char *title, const char *message, int step)
{
    ui_dialog(title, message, false);
    lv_obj_clean(dialog_dots);
    int32_t w, h;
    for (int i = 0; i < step && i < 3; i++) {
        lv_obj_t *dot = image(dialog_dots, "progress-dot", &w, &h);
        if (!dot)
            break;
        lv_obj_set_pos(dot, (osd_w - w) / 2 - S(32) + i * S(32), S(225) - h / 2);
    }
}

void ui_popmenu(const ui_menu_item *items, int count, int active, const char *preview, int slot, int slots)
{
    lv_obj_clean(pop);
    show(pop, true);
    lv_obj_move_to_index(pop, lv_obj_get_index(dialog));   /* under the dialog only */

    int size = count < 4 ? count : 4;
    char nm[32];
    snprintf(nm, sizeof(nm), "bg-pop-menu-%d", size);
    char src[620];
    int32_t bg_w = S(320), bg_h = S(size * 60);
    bool has_bg = theme_image(nm, src) && theme_image_size(src, &bg_w, &bg_h);
    if (has_bg) {
        bg_w = S(bg_w);
        bg_h = S(bg_h);
    }
    int32_t y = view == VIEW_NORMAL ? header_h : 0;
    if (has_bg && bg_h > osd_h - y - S(60))
        y = 0;

    if (preview) {
        lv_obj_t *dim = box(pop, 0, y, osd_w, osd_h - y);
        lv_obj_set_style_bg_color(dim, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(dim, NAME_DIM_OPA, 0);
    }
    lv_obj_t *foot = box(pop, 0, osd_h - S(STRIP_H), osd_w, S(STRIP_H));
    standard_footer(foot, sys_lang(LANG_SELECT, "SELECT"), sys_lang(LANG_BACK, "BACK"));
    if (has_bg) {
        lv_obj_t *bg = image(pop, nm, NULL, NULL);
        lv_obj_set_pos(bg, 0, y);
    }

    int32_t list_h = bg_h - S(10);
    int32_t item_h = list_h / count;
    int32_t top = y + S(4) + (list_h - count * item_h) / 2;
    const lv_font_t *list_font = theme_font(&theme.list);
    for (int i = 0; i < count; i++) {
        int32_t row_y = top + i * item_h + (item_h - S(56)) / 2;
        if (i == active) {
            lv_obj_t *row = image(pop, "bg-list-s", NULL, NULL);
            if (row) {
                lv_obj_set_pos(row, 0, row_y);
                lv_obj_set_size(row, bg_w, S(56));
            }
        }
        lv_obj_t *l = label(pop, list_font, theme.list.color, items[i].label);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
        lv_obj_set_width(l, S(640 - 30) - S(20));
        lv_obj_update_layout(l);
        lv_obj_set_pos(l, S(20), row_y + S(27) - lv_obj_get_height(l) / 2);
    }

    if (preview) {
        snprintf(src, sizeof(src), "A:%s", preview);
        int32_t pw, ph;
        if (theme_image_size(src, &pw, &ph) && pw > 0) {
            int32_t w = S(320), h = ph * w / pw;
            lv_obj_t *img = lv_image_create(pop);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_STRETCH);
            lv_image_set_antialias(img, false);
            lv_obj_set_size(img, w, h);
            lv_obj_set_pos(img, osd_w - w, S(240) - h / 2);
        }
        const lv_font_t *hint_font = theme_font(&theme.hint);
        lv_obj_t *total = label(foot, hint_font, theme.total_color, "");
        lv_obj_t *cur = label(foot, hint_font, theme.currentpage_color, "");
        footer_status(cur, total, slot, slots);
    }
}

void ui_popmenu_hide(void)
{
    lv_obj_clean(pop);
    show(pop, false);
}

void ui_fullscreen_message(const char *message)
{
    ui_popmenu_hide();
    ui_layout(VIEW_FULLSCREEN);
    show(strip, false);
    screen_bar_hide();
    ui_dialog(" ", message, false);
}

void ui_blank(void)
{
    ui_popmenu_hide();
    set_see_through(false);
    ui_layout(VIEW_FULLSCREEN);
    show(strip, false);
    show(pic, false);
    show(empty, false);
    screen_bar_hide();
    ui_dialog_hide();
}
