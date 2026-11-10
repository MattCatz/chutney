/* The on-screen keyboard: a text entry over the whole screen. d-pad and A
 * type, Y erases, Start or its OK key enter the text, B or Menu cancel. */
#ifndef KB_H
#define KB_H

#include <lvgl/lvgl.h>
#include <stdbool.h>

void kb_create(lv_obj_t *scr);
/* done gets the text on Start; it returns false to keep the keyboard open
 * (after kb_title with why). closed runs whenever it closes. */
void kb_show(const char *title, const char *text, bool (*done)(const char *text), void (*closed)(void));
void kb_title(const char *title);
bool kb_shown(void);
void kb_key(uint32_t k, bool fresh);

#endif
