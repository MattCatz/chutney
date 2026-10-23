/* Shared by the daemon's units: the screen's size, Onion's 640x480 layout
 * scaled to it, time, and debug output. */
#ifndef OSD_H
#define OSD_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <lvgl/lvgl.h>

#define REF_W 640
#define REF_H 480

extern int32_t osd_w, osd_h;
extern double osd_scale;       /* osd_w / 640 */
extern bool osd_debug;

#define S(v) ((int32_t)((v) * osd_scale + 0.5))
#define dbg(...) do { if (osd_debug) { fprintf(stderr, "osd: " __VA_ARGS__); fputc('\n', stderr); } } while (0)

uint32_t now_ms(void);   /* monotonic, LVGL's tick too */

#endif
