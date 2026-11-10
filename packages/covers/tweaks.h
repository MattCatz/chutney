/* Onion's Tweaks, the rows something on this tree reads: in sections, each
 * row a choice among its values */
#ifndef TWEAKS_H
#define TWEAKS_H

#include <stddef.h>

/* where a section shows: a row of Tweaks, a row of Settings' Display page,
 * or its rows on the Display page itself */
enum { TWEAKS_LINK, DISPLAY_LINK, DISPLAY_ROWS };

int tweaks_sections(void);
const char *tweaks_section(int s);
int tweaks_place(int s);
int tweaks_rows(int s);
const char *tweaks_label(int s, int r);
int tweaks_choices(int s, int r);   /* 2 for a toggle */
int tweaks_get(int s, int r);
void tweaks_text(int s, int r, int v, char *out, size_t size);
void tweaks_set(int s, int r, int v);

#endif
