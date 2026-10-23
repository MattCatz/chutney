/**
 * @file lv_chutney_drm.h
 *
 * LVGL display drivers on chutney_drm's KMS ioctls, without libdrm.
 *
 * The screen: LVGL renders straight into two DRM dumb buffers (XRGB8888,
 * write-combined, so blending's read-back is slow and the frame is best drawn
 * opaque), and a page flip shows the finished one at the next vsync. The
 * process is the DRM master while the display exists, so /dev/fb0 clients
 * are held off the screen until it is deleted.
 *
 * The overlay: a small ARGB1555 plane (GOP 0) over whatever owns the screen,
 * for a process that is not the master (batmon's low-battery icon). LVGL
 * renders ARGB8888 into a cached buffer, each frame is packed into the
 * plane's dumb buffer, and chutney_drm's overlay ioctl places and shows it.
 */

#ifndef LV_CHUTNEY_DRM_H
#define LV_CHUTNEY_DRM_H

#ifdef __cplusplus
extern "C" {
#endif

#include "../../display/lv_display.h"

/**
 * Open /dev/dri/card0 as master and create a display the size of the
 * connector's preferred mode. The mode is set with the first frame.
 * @return the display, or NULL (logged) if DRM is unusable
 */
lv_display_t * lv_chutney_drm_create(void);

/**
 * The screen's size in pixels: the CRTC's mode if one is set, else the
 * connector's preferred mode. No master needed.
 * @return false (logged) if DRM is unusable
 */
bool lv_chutney_drm_screen_size(int32_t * w, int32_t * h);

/**
 * Open /dev/dri/card0 without taking master and create a w x h display on
 * the overlay plane, its screen transparent and the plane hidden.
 * @return the display, or NULL (logged)
 */
lv_display_t * lv_chutney_overlay_create(int32_t w, int32_t h);

/**
 * Render the overlay display now and show the plane with its top-left corner
 * at x, y in screen pixels; a negative x or y counts the corner in from the
 * right or bottom edge instead.
 * @return true if the plane is up
 */
bool lv_chutney_overlay_show(lv_display_t * disp, int32_t x, int32_t y);

/** Clear the plane's buffer to transparent and take the plane down; the
 * display stays and can be shown again (which renders it afresh). */
void lv_chutney_overlay_hide(lv_display_t * disp);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LV_CHUTNEY_DRM_H */
