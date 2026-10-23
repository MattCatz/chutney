/* The switcher's screen. Built once; the setters change what shows. */
#ifndef GS_UI_H
#define GS_UI_H

#include "osd.h"
#include "history.h"

#define VIEW_NORMAL 0
#define VIEW_MINIMAL 1
#define VIEW_FULLSCREEN -1

void ui_create(lv_obj_t *parent);
void ui_layout(int view);   /* which chrome shows and where the picture is cropped */
/* see_through: no picture, the screen below shows through its place (the
 * game RetroArch is paused on) */
void ui_set_game(const gs_game *game, int index, int count, bool see_through, bool picture);
void ui_set_empty(void);    /* no games: the theme's Empty image */
void ui_set_title(const char *title);
void ui_set_battery(int percent);   /* 500: charging */
void ui_show_legend(bool on);
void ui_dialog(const char *title, const char *message, bool hints);
void ui_dialog_progress(const char *title, const char *message, int step);   /* step 0-3 dots */

/* Onion's pop menu: up to four rows over the picture; with a preview, the
 * picture is dimmed and the preview shown at the right, slot n of total in
 * the footer. */
typedef struct {
    const char *label;
    int id;
} ui_menu_item;
void ui_popmenu(const ui_menu_item *items, int count, int active, const char *preview, int slot, int slots);
void ui_popmenu_hide(void);
void ui_dialog_hide(void);
void ui_fullscreen_message(const char *message);   /* the picture alone, a dialog over it */
void ui_blank(void);
void ui_see_through(bool on);   /* the screen below shows where the picture was */
int ui_header_height(void);
int ui_footer_height(void);

#endif
