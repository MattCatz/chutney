/**
 * @file lv_chutney_drm.c
 *
 * See lv_chutney_drm.h.
 */

#include "../../../lvgl_public.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <chutney_drm.h>

#define CARD_PATH "/dev/dri/card0"
#define PAGES 2

typedef struct {
    uint32_t handle;
    uint32_t fb_id;
    uint32_t pitch;
    uint8_t * map;          /* its mapping, write-combined */
    size_t map_size;
} page_t;

typedef struct {
    int fd;
    uint32_t crtc_id;
    uint32_t connector_id;
    struct drm_mode_modeinfo mode;
    page_t page[PAGES];
    bool modeset;           /* the CRTC shows one of the pages */
} lv_chutney_drm_t;

typedef struct {
    int fd;
    page_t page;            /* ARGB1555, the plane's */
    uint8_t * buf;          /* LVGL's, ARGB8888 */
    uint32_t stride;
    int32_t w, h;
    bool shown;
} lv_chutney_overlay_t;

static int xioctl(int fd, unsigned long req, void * arg)
{
    int ret;
    do {
        ret = ioctl(fd, req, arg);
    } while(ret < 0 && (errno == EINTR || errno == EAGAIN));
    return ret;
}

/* The rows are allocated 8 pixels wide at least: the MI blocks want 16-byte
 * pitches, which chutney_drm checks. */
static bool alloc_page(int fd, page_t * p, uint32_t w, uint32_t h, uint32_t bpp, uint32_t fmt)
{
    struct drm_mode_create_dumb cd;
    struct drm_mode_fb_cmd2 fb;
    struct drm_mode_map_dumb md;
    void * map;

    lv_memzero(&cd, sizeof(cd));
    cd.width = (w + 7) & ~7U;
    cd.height = h;
    cd.bpp = bpp;
    if(xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) return false;
    p->handle = cd.handle;
    p->pitch = cd.pitch;
    p->map_size = cd.size;

    lv_memzero(&fb, sizeof(fb));
    fb.width = w;
    fb.height = h;
    fb.pixel_format = fmt;
    fb.handles[0] = cd.handle;
    fb.pitches[0] = cd.pitch;
    if(xioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) return false;
    p->fb_id = fb.fb_id;

    lv_memzero(&md, sizeof(md));
    md.handle = cd.handle;
    if(xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0) return false;
    map = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
    if(map == MAP_FAILED) return false;
    p->map = map;
    return true;
}

static void free_page(int fd, page_t * p)
{
    if(p->map) munmap(p->map, p->map_size);
    if(p->fb_id) (void)xioctl(fd, DRM_IOCTL_MODE_RMFB, &p->fb_id);
    if(p->handle) {
        struct drm_mode_destroy_dumb dd = { p->handle };
        (void)xioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    p->map = NULL;
    p->fb_id = p->handle = 0;
}

/* The CPU's writes to the write-combined mapping, in memory before the
 * display or the engine reads them. */
static void drain_writes(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ __volatile__("dsb" ::: "memory");
#else
    __sync_synchronize();
#endif
}

static bool find_output(lv_chutney_drm_t * d)
{
    struct drm_mode_card_res res;
    struct drm_mode_get_connector conn;
    uint32_t crtcs[4], connectors[4];
    struct drm_mode_modeinfo modes[8];
    uint32_t i;

    lv_memzero(&res, sizeof(res));
    if(xioctl(d->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) return false;
    if(!res.count_crtcs || res.count_crtcs > 4 || !res.count_connectors || res.count_connectors > 4) return false;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)connectors;
    res.count_fbs = res.count_encoders = 0;
    if(xioctl(d->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) return false;
    d->crtc_id = crtcs[0];
    d->connector_id = connectors[0];

    lv_memzero(&conn, sizeof(conn));
    conn.connector_id = d->connector_id;
    if(xioctl(d->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) return false;
    if(!conn.count_modes) return false;
    if(conn.count_modes > 8) conn.count_modes = 8;
    conn.modes_ptr = (uintptr_t)modes;
    conn.count_props = conn.count_encoders = 0;
    if(xioctl(d->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) return false;
    d->mode = modes[0];
    for(i = 0; i < conn.count_modes; i++) {
        if(modes[i].type & DRM_MODE_TYPE_PREFERRED) d->mode = modes[i];
    }
    return d->mode.hdisplay && d->mode.vdisplay;
}

static void release(lv_chutney_drm_t * d)
{
    unsigned i;

    if(d->fd >= 0) {
        for(i = 0; i < PAGES; i++) free_page(d->fd, &d->page[i]);
        close(d->fd);   /* the last client gone, the screen is dark until the next draws */
    }
    lv_free(d);
}

/* The flip's event: the new page is scanning out, the old one is free. */
static void wait_flip(lv_chutney_drm_t * d)
{
    uint8_t ev[128];
    struct pollfd pfd = { .fd = d->fd, .events = POLLIN };
    int n;

    for(;;) {
        n = poll(&pfd, 1, 200);
        if(n <= 0) {
            LV_LOG_WARN("no flip event within 200 ms");
            return;
        }
        n = read(d->fd, ev, sizeof(ev));
        if(n < (int)sizeof(struct drm_event)) {
            if(n < 0 && errno == EINTR) continue;
            return;
        }
        for(int off = 0; off + (int)sizeof(struct drm_event) <= n;) {
            const struct drm_event * e = (const struct drm_event *)(ev + off);
            if(e->type == DRM_EVENT_FLIP_COMPLETE) return;
            off += e->length;
        }
    }
}

static void present(lv_chutney_drm_t * d, page_t * p)
{
    drain_writes();
    if(!d->modeset) {
        struct drm_mode_crtc crtc;

        lv_memzero(&crtc, sizeof(crtc));
        crtc.set_connectors_ptr = (uintptr_t)&d->connector_id;
        crtc.count_connectors = 1;
        crtc.crtc_id = d->crtc_id;
        crtc.fb_id = p->fb_id;
        crtc.mode_valid = 1;
        crtc.mode = d->mode;
        if(xioctl(d->fd, DRM_IOCTL_MODE_SETCRTC, &crtc) < 0) {
            LV_LOG_ERROR("SETCRTC: %s", strerror(errno));
            return;
        }
        d->modeset = true;   /* blocking: the page is up when this returns */
    }
    else {
        struct drm_mode_crtc_page_flip flip;

        lv_memzero(&flip, sizeof(flip));
        flip.crtc_id = d->crtc_id;
        flip.fb_id = p->fb_id;
        flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
        if(xioctl(d->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) < 0) {
            LV_LOG_ERROR("PAGE_FLIP: %s", strerror(errno));
            return;
        }
        wait_flip(d);
    }
}

/* Direct mode over the two pages: LVGL draws a refresh's areas into one
 * page and, before the next refresh, copies them into the other, so each
 * page holds a whole frame when it is shown. This returns once the page is
 * scanning out, so the page LVGL draws next is off screen. */
static void flush_cb(lv_display_t * disp, const lv_area_t * area, uint8_t * px_map)
{
    lv_chutney_drm_t * d = lv_display_get_driver_data(disp);
    unsigned i;

    LV_UNUSED(area);
    if(lv_display_flush_is_last(disp)) {
        for(i = 0; i < PAGES; i++) {
            page_t * p = &d->page[i];
            if(px_map >= p->map && px_map < p->map + p->map_size) {
                present(d, p);
                break;
            }
        }
    }
    lv_display_flush_ready(disp);
}

static void delete_cb(lv_event_t * e)
{
    lv_display_t * disp = lv_event_get_current_target(e);
    release(lv_display_get_driver_data(disp));
    lv_display_set_driver_data(disp, NULL);
}

lv_display_t * lv_chutney_drm_create(void)
{
    lv_chutney_drm_t * d = lv_malloc_zeroed(sizeof(*d));
    lv_display_t * disp;
    uint32_t w, h;
    unsigned i;

    LV_ASSERT_MALLOC(d);
    if(!d) return NULL;
    d->fd = open(CARD_PATH, O_RDWR | O_CLOEXEC);
    if(d->fd < 0) {
        LV_LOG_ERROR("cannot open " CARD_PATH);
        goto fail;
    }
    /* the first opener is master already; another master's presence shows
     * at the modeset */
    (void)xioctl(d->fd, DRM_IOCTL_SET_MASTER, 0);
    if(!find_output(d)) {
        LV_LOG_ERROR("no connector mode");
        goto fail;
    }
    w = d->mode.hdisplay;
    h = d->mode.vdisplay;
    for(i = 0; i < PAGES; i++) {
        if(!alloc_page(d->fd, &d->page[i], w, h, 32, DRM_FORMAT_XRGB8888)) {
            LV_LOG_ERROR("dumb buffer %u: %s", i, strerror(errno));
            goto fail;
        }
        if(d->page[i].pitch != lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_XRGB8888)) {
            LV_LOG_ERROR("dumb buffer pitch %u is not LVGL's stride", d->page[i].pitch);
            goto fail;
        }
    }

    disp = lv_display_create(w, h);
    if(!disp) goto fail;
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(disp, d->page[0].map, d->page[1].map, d->page[0].pitch * h,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_driver_data(disp, d);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_add_event_cb(disp, delete_cb, LV_EVENT_DELETE, NULL);
    return disp;

fail:
    release(d);
    return NULL;
}

/* The plane down, its buffer cleared to transparent first: a plane left
 * scanning the buffer shows nothing. */
static void overlay_blank(lv_chutney_overlay_t * o)
{
    struct drm_chutney_overlay ov;

    if(o->page.map) {
        memset(o->page.map, 0, o->page.map_size);
        drain_writes();
    }
    if(!o->shown) return;
    lv_memzero(&ov, sizeof(ov));
    if(xioctl(o->fd, DRM_IOCTL_CHUTNEY_OVERLAY, &ov) < 0) {
        LV_LOG_WARN("overlay off: %s", strerror(errno));
    }
    o->shown = false;
}

static void overlay_release(lv_chutney_overlay_t * o)
{
    if(o->fd >= 0) {
        overlay_blank(o);
        free_page(o->fd, &o->page);
        close(o->fd);
    }
    lv_free(o->buf);
    lv_free(o);
}

/* The plane shows its buffer as soon as it is written. The plane has one
 * alpha bit, so a translucent pixel becomes opaque or clear by an ordered
 * 4x4 dither. */
static const uint8_t bayer4[4][4] = {
    {  0, 128,  32, 160 },
    { 192,  64, 224,  96 },
    {  48, 176,  16, 144 },
    { 240, 112, 208,  80 },
};

static void overlay_flush_cb(lv_display_t * disp, const lv_area_t * area, uint8_t * px_map)
{
    lv_chutney_overlay_t * o = lv_display_get_driver_data(disp);
    int32_t x, y;

    LV_UNUSED(px_map);
    for(y = area->y1; y <= area->y2; y++) {
        const uint32_t * src = (const uint32_t *)(o->buf + (size_t)y * o->stride);
        uint16_t * dst = (uint16_t *)(o->page.map + (size_t)y * o->page.pitch);
        const uint8_t * row = bayer4[y & 3];
        for(x = area->x1; x <= area->x2; x++) {
            uint32_t p = src[x];
            uint16_t a = (p >> 24) > row[x & 3] ? 0x8000 : 0;
            dst[x] = (uint16_t)(a | ((p >> 9) & 0x7c00) | ((p >> 6) & 0x03e0) | ((p >> 3) & 0x001f));
        }
    }
    if(lv_display_flush_is_last(disp)) drain_writes();
    lv_display_flush_ready(disp);
}

static void overlay_delete_cb(lv_event_t * e)
{
    lv_display_t * disp = lv_event_get_current_target(e);
    overlay_release(lv_display_get_driver_data(disp));
    lv_display_set_driver_data(disp, NULL);
}

lv_display_t * lv_chutney_overlay_create(int32_t w, int32_t h)
{
    lv_chutney_overlay_t * o = lv_malloc_zeroed(sizeof(*o));
    lv_display_t * disp;

    LV_ASSERT_MALLOC(o);
    if(!o) return NULL;
    o->w = w;
    o->h = h;
    o->fd = open(CARD_PATH, O_RDWR | O_CLOEXEC);
    if(o->fd < 0) {
        LV_LOG_ERROR("cannot open " CARD_PATH);
        goto fail;
    }
    /* the first opener is made master: not this one's place */
    (void)xioctl(o->fd, DRM_IOCTL_DROP_MASTER, 0);
    if(!alloc_page(o->fd, &o->page, w, h, 16, DRM_FORMAT_ARGB1555)) {
        LV_LOG_ERROR("overlay buffer: %s", strerror(errno));
        goto fail;
    }
    o->stride = lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_ARGB8888);
    o->buf = lv_malloc_zeroed((size_t)o->stride * h);
    if(!o->buf) goto fail;

    disp = lv_display_create(w, h);
    if(!disp) goto fail;
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(disp, o->buf, NULL, o->stride * h, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_driver_data(disp, o);
    lv_display_set_flush_cb(disp, overlay_flush_cb);
    lv_display_add_event_cb(disp, overlay_delete_cb, LV_EVENT_DELETE, NULL);
    lv_obj_set_style_bg_opa(lv_display_get_screen_active(disp), LV_OPA_TRANSP, 0);
    return disp;

fail:
    overlay_release(o);
    return NULL;
}

static bool screen_size(int fd, int32_t * w, int32_t * h)
{
    struct drm_mode_card_res res;
    struct drm_mode_crtc crtc;
    uint32_t crtcs[4];
    lv_chutney_drm_t d;

    lv_memzero(&res, sizeof(res));
    if(xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 || !res.count_crtcs || res.count_crtcs > 4) return false;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.count_fbs = res.count_connectors = res.count_encoders = 0;
    if(xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) return false;
    lv_memzero(&crtc, sizeof(crtc));
    crtc.crtc_id = crtcs[0];
    if(xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) == 0 && crtc.mode_valid) {
        *w = crtc.mode.hdisplay;
        *h = crtc.mode.vdisplay;
        return true;
    }
    lv_memzero(&d, sizeof(d));
    d.fd = fd;
    if(!find_output(&d)) return false;
    *w = d.mode.hdisplay;
    *h = d.mode.vdisplay;
    return true;
}

bool lv_chutney_drm_screen_size(int32_t * w, int32_t * h)
{
    int fd = open(CARD_PATH, O_RDWR | O_CLOEXEC);
    bool ok;

    if(fd < 0) {
        LV_LOG_ERROR("cannot open " CARD_PATH);
        return false;
    }
    (void)xioctl(fd, DRM_IOCTL_DROP_MASTER, 0);
    ok = screen_size(fd, w, h);
    if(!ok) LV_LOG_ERROR("screen size: %s", strerror(errno));
    close(fd);
    return ok;
}

bool lv_chutney_overlay_show(lv_display_t * disp, int32_t x, int32_t y)
{
    lv_chutney_overlay_t * o = lv_display_get_driver_data(disp);
    struct drm_chutney_overlay ov;

    lv_refr_now(disp);
    if(x < 0 || y < 0) {
        int32_t sw, sh;

        if(!screen_size(o->fd, &sw, &sh)) return false;
        if(x < 0) x += sw - o->w;
        if(y < 0) y += sh - o->h;
    }
    lv_memzero(&ov, sizeof(ov));
    ov.fb_id = o->page.fb_id;
    ov.x = x;
    ov.y = y;
    if(xioctl(o->fd, DRM_IOCTL_CHUTNEY_OVERLAY, &ov) < 0) {
        LV_LOG_ERROR("overlay: %s", strerror(errno));
        return false;
    }
    o->shown = true;
    return true;
}

void lv_chutney_overlay_hide(lv_display_t * disp)
{
    overlay_blank(lv_display_get_driver_data(disp));
}
