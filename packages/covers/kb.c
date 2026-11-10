#include "kb.h"

static lv_obj_t *kbox, *kb, *ta, *ktitle;
static bool (*on_done)(const char *text);
static void (*on_closed)(void);

static void kb_close(void)
{
    void (*closed)(void) = on_closed;
    on_done = NULL;
    on_closed = NULL;
    lv_obj_set_hidden(kbox, true);
    if (closed) closed();
}

static void kb_done(void)
{
    if (!on_done || on_done(lv_textarea_get_text(ta))) kb_close();
}

static void kb_event(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_READY) kb_done();
    else kb_close();
}

void kb_create(lv_obj_t *scr)
{
    int32_t w = lv_display_get_horizontal_resolution(lv_display_get_default()),
            h = lv_display_get_vertical_resolution(lv_display_get_default());
    kbox = lv_obj_create(scr);
    lv_obj_remove_style_all(kbox);
    lv_obj_set_size(kbox, w, h);
    lv_obj_set_style_bg_color(kbox, lv_color_hex(0x0c0c10), 0);
    lv_obj_set_style_bg_opa(kbox, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(kbox, false);
    lv_obj_set_hidden(kbox, true);

    ktitle = lv_label_create(kbox);
    lv_obj_set_style_text_font(ktitle, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(ktitle, lv_color_white(), 0);
    lv_obj_align(ktitle, LV_ALIGN_TOP_MID, 0, 16);

    ta = lv_textarea_create(kbox);
    lv_textarea_set_one_line(ta, true);
    lv_obj_set_style_text_font(ta, &lv_font_montserrat_20, 0);
    lv_obj_set_width(ta, w - 40);
    lv_obj_align(ta, LV_ALIGN_TOP_MID, 0, 52);

    kb = lv_keyboard_create(kbox);
    lv_obj_set_size(kb, w, h * 6 / 10);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_20, 0);
    /* the selected key shows only on a focused matrix; nothing else takes focus here */
    lv_obj_add_state(kb, LV_STATE_FOCUSED | LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(kb, kb_event, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, kb_event, LV_EVENT_CANCEL, NULL);
}

void kb_show(const char *title, const char *text, bool (*done)(const char *text), void (*closed)(void))
{
    on_done = done;
    on_closed = closed;
    lv_label_set_text(ktitle, title);
    lv_textarea_set_text(ta, text);
    lv_keyboard_set_textarea(kb, ta);   /* its close key drops the text area */
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_buttonmatrix_set_selected_button(kb, 0);
    lv_obj_move_to_index(kbox, -1);
    lv_obj_set_hidden(kbox, false);
}

void kb_title(const char *title)
{
    lv_label_set_text(ktitle, title);
}

bool kb_shown(void)
{
    return !lv_obj_is_hidden(kbox);
}

void kb_key(uint32_t k, bool fresh)
{
    switch (k) {
    case LV_KEY_UP:
    case LV_KEY_DOWN:
    case LV_KEY_LEFT:
    case LV_KEY_RIGHT: lv_obj_send_event(kb, LV_EVENT_KEY, &k); break;
    case 'a': lv_obj_send_event(kb, LV_EVENT_VALUE_CHANGED, NULL); break;   /* the selected key, as a tap */
    case 'y': lv_textarea_delete_char(ta); break;
    case 's': if (fresh) kb_done(); break;
    case 'b':
    case 'e': if (fresh) kb_close(); break;
    default: break;
    }
}
