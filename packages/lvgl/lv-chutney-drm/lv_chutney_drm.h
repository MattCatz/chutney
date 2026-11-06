/**
 * @file lv_chutney_drm.h
 *
 * LVGL display drivers on chutney_drm's KMS ioctls, without libdrm.
 *
 * The screen's dumb buffers are write-combined: blending's read-back is slow,
 * so draw the frame opaque. The overlay plane is for a process that is not
 * the DRM master.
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
