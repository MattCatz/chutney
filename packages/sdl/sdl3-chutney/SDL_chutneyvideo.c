/* See SDL_chutneyvideo.h. */
#include "SDL_internal.h"

#ifdef SDL_VIDEO_DRIVER_CHUTNEY

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>

#include "../SDL_sysvideo.h"
#include "../SDL_pixels_c.h"
#include "../../events/SDL_events_c.h"
#include "../../events/SDL_keyboard_c.h"
#include "../../events/SDL_mouse_c.h"
#ifdef SDL_INPUT_LINUXEV
#include "../../core/linux/SDL_evdev.h"
#endif
#include "SDL_chutneyvideo.h"

#define CHUTNEY_CARD          "/dev/dri/card0"
#define CHUTNEY_HINT_ROTATION "SDL_CHUTNEY_ROTATION"   /* 0 (default), 90, 180, 270 */

/* ---- input: hand SDL's evdev code the device list udev would have given it ---- */

static void CHUTNEY_PublishInputDevices(void)
{
    char list[1024] = "";
    DIR *d;
    struct dirent *e;

    if (SDL_GetHint(SDL_HINT_EVDEV_DEVICES)) {
        return;
    }
    d = opendir("/dev/input");
    if (!d) {
        return;
    }
    while ((e = readdir(d))) {
        char path[64];
        unsigned long ev[(EV_MAX + 8 * sizeof(long) - 1) / (8 * sizeof(long))] = { 0 };
        int fd, cls = 0;
        if (SDL_strncmp(e->d_name, "event", 5) != 0) {
            continue;
        }
        (void)SDL_snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            continue;
        }
        if (ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev) >= 0) {
            if (ev[EV_KEY / (8 * sizeof(long))] & (1UL << (EV_KEY % (8 * sizeof(long))))) {
                cls |= 0x82; /* SDL_UDEV_DEVICE_KEYBOARD | SDL_UDEV_DEVICE_HAS_KEYS */
            }
            if (ev[EV_REL / (8 * sizeof(long))] & (1UL << (EV_REL % (8 * sizeof(long))))) {
                cls |= 0x01; /* SDL_UDEV_DEVICE_MOUSE */
            }
        }
        close(fd);
        if (cls) {
            char item[96];
            (void)SDL_snprintf(item, sizeof(item), "%s0x%02x:%s", list[0] ? "," : "", cls, path);
            SDL_strlcat(list, item, sizeof(list));
        }
    }
    closedir(d);
    if (list[0]) {
        SDL_SetHint(SDL_HINT_EVDEV_DEVICES, list);
    }
}

static int CHUTNEY_fd = -1;   /* the card, for the renderer's buffers and engine work too */

static int CHUTNEY_Ioctl(int fd, unsigned long req, void *arg)
{
    int ret;
    do {
        ret = ioctl(fd, req, arg);
    } while (ret < 0 && (errno == EINTR || errno == EAGAIN));
    return ret;
}

static bool CHUTNEY_FindOutput(SDL_VideoData *dd)
{
    struct drm_mode_card_res res;
    struct drm_mode_get_connector conn;
    Uint32 crtcs[4], connectors[4];
    struct drm_mode_modeinfo modes[8];
    Uint32 i;

    SDL_zero(res);
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        return SDL_SetError("chutney: GETRESOURCES: %s", strerror(errno));
    }
    if (!res.count_crtcs || res.count_crtcs > 4 || !res.count_connectors || res.count_connectors > 4) {
        return SDL_SetError("chutney: %u crtcs, %u connectors", res.count_crtcs, res.count_connectors);
    }
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.connector_id_ptr = (uintptr_t)connectors;
    res.count_fbs = res.count_encoders = 0;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
        return SDL_SetError("chutney: GETRESOURCES: %s", strerror(errno));
    }
    dd->crtc_id = crtcs[0];
    dd->connector_id = connectors[0];

    SDL_zero(conn);
    conn.connector_id = dd->connector_id;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0 || !conn.count_modes) {
        return SDL_SetError("chutney: connector has no modes");
    }
    if (conn.count_modes > 8) {
        conn.count_modes = 8;
    }
    conn.modes_ptr = (uintptr_t)modes;
    conn.count_props = conn.count_encoders = 0;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) < 0) {
        return SDL_SetError("chutney: GETCONNECTOR: %s", strerror(errno));
    }
    dd->mode = modes[0];
    for (i = 0; i < conn.count_modes; i++) {
        if (modes[i].type & DRM_MODE_TYPE_PREFERRED) {
            dd->mode = modes[i];
        }
    }
    return true;
}

static bool CHUTNEY_AllocPage(SDL_VideoData *dd, SDL_ChutneyPage *p)
{
    struct drm_mode_create_dumb cd;
    struct drm_mode_fb_cmd2 fb;
    struct drm_mode_map_dumb md;

    SDL_zero(cd);
    cd.width = dd->mode.hdisplay;
    cd.height = dd->mode.vdisplay;
    cd.bpp = 32;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
        return SDL_SetError("chutney: CREATE_DUMB: %s", strerror(errno));
    }
    p->handle = cd.handle;
    p->pitch = cd.pitch;
    p->map_size = cd.size;

    SDL_zero(fb);
    fb.width = cd.width;
    fb.height = cd.height;
    fb.pixel_format = DRM_FORMAT_XRGB8888;   /* opaque whatever the blit leaves in alpha */
    fb.handles[0] = cd.handle;
    fb.pitches[0] = cd.pitch;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_ADDFB2, &fb) < 0) {
        return SDL_SetError("chutney: ADDFB2: %s", strerror(errno));
    }
    p->fb_id = fb.fb_id;

    SDL_zero(md);
    md.handle = cd.handle;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0) {
        return SDL_SetError("chutney: MAP_DUMB: %s", strerror(errno));
    }
    p->map = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, dd->fd, md.offset);
    if (p->map == MAP_FAILED) {
        p->map = NULL;
        return SDL_SetError("chutney: mmap of a dumb buffer: %s", strerror(errno));
    }
    return true;
}

static void CHUTNEY_FreePage(SDL_VideoData *dd, SDL_ChutneyPage *p)
{
    if (p->map) {
        munmap(p->map, p->map_size);
        p->map = NULL;
    }
    if (p->fb_id) {
        (void)CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_RMFB, &p->fb_id);
    }
    if (p->handle) {
        struct drm_mode_destroy_dumb destroy = { p->handle };
        (void)CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    }
    p->fb_id = p->handle = 0;
}

static bool CHUTNEY_OpenCard(SDL_VideoData *dd)
{
    unsigned i;

    dd->fd = open(CHUTNEY_CARD, O_RDWR | O_CLOEXEC);
    if (dd->fd < 0) {
        return SDL_SetError("chutney: cannot open %s", CHUTNEY_CARD);
    }
    CHUTNEY_fd = dd->fd;
    /* Master only from the first present: an app that sets a video mode but
     * presents through its own DRM client (RetroArch) must be able to take
     * it. The first opener gets it at open, so give it up here. */
    (void)CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_DROP_MASTER, 0);
    if (!CHUTNEY_FindOutput(dd)) {
        return false;
    }
    for (i = 0; i < SDL_arraysize(dd->page); i++) {
        if (!CHUTNEY_AllocPage(dd, &dd->page[i])) {
            return false;
        }
    }
    return true;
}

static void CHUTNEY_WaitFlip(SDL_VideoData *dd);

static void CHUTNEY_CloseCard(SDL_VideoData *dd)
{
    unsigned i;

    if (dd->fd >= 0) {
        if (dd->flip_pending) {
            CHUTNEY_WaitFlip(dd);
            dd->flip_pending = false;
        }
        for (i = 0; i < SDL_arraysize(dd->page); i++) {
            CHUTNEY_FreePage(dd, &dd->page[i]);
        }
        close(dd->fd);   /* the last client gone, the screen is dark until the next draws */
        dd->fd = -1;
        CHUTNEY_fd = -1;
    }
}

/* The flip's event: the new page is scanning out, the old one is free. */
static void CHUTNEY_WaitFlip(SDL_VideoData *dd)
{
    Uint8 ev[128];
    struct pollfd pfd = { .fd = dd->fd, .events = POLLIN };
    int n;

    for (;;) {
        n = poll(&pfd, 1, 200);
        if (n <= 0) {
            SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "chutney: no flip event within 200 ms");
            return;
        }
        n = read(dd->fd, ev, sizeof(ev));
        if (n < (int)sizeof(struct drm_event)) {
            if (n < 0 && errno == EINTR) {
                continue;
            }
            return;
        }
        for (int off = 0; off + (int)sizeof(struct drm_event) <= n;) {
            const struct drm_event *e = (const struct drm_event *)(ev + off);
            if (e->type == DRM_EVENT_FLIP_COMPLETE) {
                return;
            }
            off += e->length;
        }
    }
}

bool CHUTNEY_AllocBuffer(size_t size, CHUTNEY_Buffer *buf)
{
    struct drm_chutney_gem_create cr;
    struct drm_mode_map_dumb md;
    void *map = MAP_FAILED;

    SDL_zero(cr);
    cr.size = size;
    if (CHUTNEY_fd < 0 || CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_CHUTNEY_GEM_CREATE, &cr) < 0) {
        return SDL_SetError("chutney: GEM_CREATE(%zu): %s", size, strerror(errno));
    }
    SDL_zero(md);
    md.handle = cr.handle;
    if (CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0) {
        map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, CHUTNEY_fd, md.offset);
    }
    if (map == MAP_FAILED) {
        struct drm_gem_close gc = { cr.handle, 0 };
        SDL_SetError("chutney: mmap of a buffer: %s", strerror(errno));
        (void)CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_GEM_CLOSE, &gc);
        return false;
    }
    buf->handle = cr.handle;
    buf->map = map;
    buf->size = size;
    return true;
}

/* The kernel keeps the pages until the engine's work on them is done. */
void CHUTNEY_FreeBuffer(CHUTNEY_Buffer *buf)
{
    if (buf->handle) {
        struct drm_gem_close gc = { buf->handle, 0 };
        munmap(buf->map, buf->size);
        if (CHUTNEY_fd >= 0) {
            (void)CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_GEM_CLOSE, &gc);
        }
        SDL_zerop(buf);
    }
}

void CHUTNEY_SyncBuffer(Uint32 handle, Uint32 flags)
{
    struct drm_chutney_gem_sync sync = { handle, flags };
    (void)CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_CHUTNEY_GEM_SYNC, &sync);
}

bool CHUTNEY_Blit(struct drm_chutney_ge_blit *blit)
{
    return CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_CHUTNEY_GE_BLIT, blit) == 0;
}

bool CHUTNEY_Fill(struct drm_chutney_ge_fill *fill)
{
    return CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_CHUTNEY_GE_FILL, fill) == 0;
}

void CHUTNEY_Wait(Uint16 fence, bool all)
{
    struct drm_chutney_ge_wait wait = { fence, all };
    static int logged;

    if (CHUTNEY_Ioctl(CHUTNEY_fd, DRM_IOCTL_CHUTNEY_GE_WAIT, &wait) < 0 && logged < 3) {
        logged++;
        SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO, "chutney: GE_WAIT %u%s: %s", fence, all ? " (all)" : "", strerror(errno));
    }
}

static void CHUTNEY_FreeWindowSurface(SDL_WindowData *wd)
{
    if (wd->surface) {
        SDL_DestroySurface(wd->surface);   /* SDL_CreateSurfaceFrom: pixels stay ours */
        wd->surface = NULL;
        CHUTNEY_FreeBuffer(&wd->buf);
    }
}

/* Cached mapping: the app reads back what it draws (blending, dirty-rect
 * updates), which is slow on uncached memory. Present cleans it. */
static bool CHUTNEY_AllocWindowSurface(SDL_WindowData *wd, int w, int h)
{
    int pitch = w * 4;
    size_t size = ((size_t)pitch * (size_t)h + 4095) & ~(size_t)4095;

    if (!CHUTNEY_AllocBuffer(size, &wd->buf)) {
        return false;
    }
    wd->surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_XRGB8888, wd->buf.map, pitch);
    if (!wd->surface) {
        CHUTNEY_FreeBuffer(&wd->buf);
        return false;
    }
    return true;
}

static struct drm_chutney_ge_surface CHUTNEY_PageSurface(SDL_VideoData *dd, const SDL_ChutneyPage *p)
{
    struct drm_chutney_ge_surface s;

    SDL_zero(s);
    s.handle = p->handle;
    s.format = DRM_FORMAT_XRGB8888;
    s.width = dd->mode.hdisplay;
    s.height = dd->mode.vdisplay;
    s.pitch = p->pitch;
    return s;
}

/* The CPU's writes to a write-combined page, in memory before the display
 * or the engine reads them. */
static void CHUTNEY_DrainWrites(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ __volatile__("dsb" ::: "memory");
#else
    SDL_MemoryBarrierRelease();
#endif
}

static unsigned CHUTNEY_NextPage(SDL_VideoData *dd, unsigned p)
{
    return (p + 1) % SDL_arraysize(dd->page);
}

/* Page p on screen: the mode set with the first (blocking), a flip queued
   after; the flip thread has read the previous flip's event. */
static bool CHUTNEY_Show(SDL_VideoData *dd, SDL_ChutneyPage *p)
{
    static bool logged_master;

    if (!dd->modeset) {
        struct drm_mode_crtc crtc;

        SDL_zero(crtc);
        crtc.set_connectors_ptr = (uintptr_t)&dd->connector_id;
        crtc.count_connectors = 1;
        crtc.crtc_id = dd->crtc_id;
        crtc.fb_id = p->fb_id;
        crtc.mode_valid = 1;
        crtc.mode = dd->mode;
        if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_SET_MASTER, 0) < 0) {
            /* another master owns the screen: RetroArch presenting through
             * its own client while sdl12-compat shows its placeholder window */
            if (!logged_master) {
                logged_master = true;
                SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "chutney: not master (%s), not presenting", strerror(errno));
            }
            return false;
        }
        if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_SETCRTC, &crtc) < 0) {
            SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "chutney: SETCRTC: %s", strerror(errno));
            return false;
        }
        dd->modeset = true;   /* blocking: the page is up when this returns */
    } else {
        struct drm_mode_crtc_page_flip flip;

        SDL_zero(flip);
        flip.crtc_id = dd->crtc_id;
        flip.fb_id = p->fb_id;
        flip.flags = DRM_MODE_PAGE_FLIP_EVENT;
        if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) < 0) {
            /* EBUSY: the previous flip is not yet signalled done; a vblank
             * later it is */
            union drm_wait_vblank vbl;
            SDL_zero(vbl);
            vbl.request.type = _DRM_VBLANK_RELATIVE;
            vbl.request.sequence = 1;
            if (errno != EBUSY || CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_WAIT_VBLANK, &vbl) < 0 ||
                CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip) < 0) {
                SDL_LogError(SDL_LOG_CATEGORY_VIDEO, "chutney: PAGE_FLIP: %s", strerror(errno));
                return false;
            }
            SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "chutney: PAGE_FLIP retried after EBUSY");
        }
        dd->flip_pending = true;
    }
    return true;
}

/* ---- the flip thread: every DRM event read and every flip is its own ---- */

static int SDLCALL CHUTNEY_FlipThread(void *arg)
{
    SDL_VideoData *dd = (SDL_VideoData *)arg;

    for (;;) {
        unsigned page;
        bool fenced;
        Uint16 fence;

        SDL_LockMutex(dd->flip_lock);
        while (!dd->flip_quit && dd->taken == dd->queued) {
            SDL_WaitCondition(dd->flip_cond, dd->flip_lock);
        }
        if (dd->taken == dd->queued) {
            SDL_UnlockMutex(dd->flip_lock);
            break;
        }
        page = dd->queued_page;
        fenced = dd->queued_fenced;
        fence = dd->queued_fence;
        dd->taken++;
        SDL_BroadcastCondition(dd->flip_cond);
        SDL_UnlockMutex(dd->flip_lock);

        /* the previous present on screen first: the caller is waiting for it,
           not for this one's engine work */
        if (dd->flip_pending) {
            CHUTNEY_WaitFlip(dd);
            dd->flip_pending = false;
        }
        SDL_LockMutex(dd->flip_lock);
        dd->shown = dd->taken - 1;
        SDL_BroadcastCondition(dd->flip_cond);
        SDL_UnlockMutex(dd->flip_lock);

        if (fenced) {
            CHUTNEY_Wait(fence, false);
        }
        (void)CHUTNEY_Show(dd, &dd->page[page]);
        if (!dd->flip_pending) {
            /* the mode set (blocking), or not presenting at all */
            SDL_LockMutex(dd->flip_lock);
            dd->shown = dd->taken;
            SDL_BroadcastCondition(dd->flip_cond);
            SDL_UnlockMutex(dd->flip_lock);
        }
    }
    return 0;
}

static bool CHUTNEY_StartFlipper(SDL_VideoData *dd)
{
    dd->flip_lock = SDL_CreateMutex();
    dd->flip_cond = SDL_CreateCondition();
    if (!dd->flip_lock || !dd->flip_cond) {
        return false;
    }
    dd->flipper = SDL_CreateThread(CHUTNEY_FlipThread, "chutney flip", dd);
    return dd->flipper != NULL;
}

/* Whatever was handed over goes up first. */
static void CHUTNEY_StopFlipper(SDL_VideoData *dd)
{
    if (dd->flipper) {
        SDL_LockMutex(dd->flip_lock);
        dd->flip_quit = true;
        SDL_BroadcastCondition(dd->flip_cond);
        SDL_UnlockMutex(dd->flip_lock);
        SDL_WaitThread(dd->flipper, NULL);
        dd->flipper = NULL;
    }
    if (dd->flip_cond) {
        SDL_DestroyCondition(dd->flip_cond);
        dd->flip_cond = NULL;
    }
    if (dd->flip_lock) {
        SDL_DestroyMutex(dd->flip_lock);
        dd->flip_lock = NULL;
    }
}

/* The back page to the flip thread, up once the engine is done with it;
   back moves on, and this returns once the page it moved to is free (the
   present before this one is on screen). */
static void CHUTNEY_Queue(SDL_VideoData *dd, bool fenced, Uint16 fence)
{
    SDL_LockMutex(dd->flip_lock);
    while (dd->taken != dd->queued) {
        SDL_WaitCondition(dd->flip_cond, dd->flip_lock);
    }
    dd->queued_page = dd->back;
    dd->queued_fenced = fenced;
    dd->queued_fence = fence;
    dd->queued++;
    SDL_BroadcastCondition(dd->flip_cond);
    while ((Sint32)(dd->shown - (dd->queued - 1)) < 0) {
        SDL_WaitCondition(dd->flip_cond, dd->flip_lock);
    }
    SDL_UnlockMutex(dd->flip_lock);
    dd->back = CHUTNEY_NextPage(dd, dd->back);
}

/* A window of another size than the mode: the engine scales (and turns) its
 * buffer into the back page, which then goes up. */
static void CHUTNEY_Present(SDL_VideoData *dd, SDL_WindowData *wd)
{
    SDL_Surface *s = wd->surface;
    SDL_ChutneyPage *p = &dd->page[dd->back];
    struct drm_chutney_ge_blit b;
    static int logged;

    if (logged < 3) {
        logged++;
        SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "chutney: present surface %dx%d pitch %d -> %ux%u fb %u rotate %d",
                    s->w, s->h, s->pitch, dd->mode.hdisplay, dd->mode.vdisplay, p->fb_id, (int)dd->rotate);
    }

    CHUTNEY_SyncBuffer(wd->buf.handle, CHUTNEY_SYNC_CLEAN);

    SDL_zero(b);
    b.src.handle = wd->buf.handle;
    b.src.format = DRM_FORMAT_XRGB8888;
    b.src.width = s->w;
    b.src.height = s->h;
    b.src.pitch = s->pitch;
    b.src_rect.w = s->w;
    b.src_rect.h = s->h;
    b.dst = CHUTNEY_PageSurface(dd, p);
    b.dst_rect.w = dd->mode.hdisplay;
    b.dst_rect.h = dd->mode.vdisplay;
    b.src_blend = CHUTNEY_GE_BLD_ONE;
    b.dst_blend = CHUTNEY_GE_BLD_ZERO;
    b.rotate = dd->rotate;

    /* The app draws into the blit source as soon as we return */
    if (CHUTNEY_Blit(&b)) {
        CHUTNEY_Wait((Uint16)b.fence, false);
    }
    CHUTNEY_Queue(dd, false, 0);
}

/* The engine copies rects of page from into page to, both the mode's size. */
static void CHUTNEY_CopyRects(SDL_VideoData *dd, SDL_ChutneyPage *from, SDL_ChutneyPage *to, const SDL_Rect *rects, int numrects)
{
    struct drm_chutney_ge_blit b;
    bool queued = false;
    Uint16 fence = 0;
    int i;

    SDL_zero(b);
    b.src = CHUTNEY_PageSurface(dd, from);
    b.dst = CHUTNEY_PageSurface(dd, to);
    b.src_blend = CHUTNEY_GE_BLD_ONE;
    b.dst_blend = CHUTNEY_GE_BLD_ZERO;
    for (i = 0; i < numrects; i++) {
        SDL_Rect r, all = { 0, 0, (int)dd->mode.hdisplay, (int)dd->mode.vdisplay };
        if (!SDL_GetRectIntersection(&rects[i], &all, &r)) {
            continue;
        }
        b.src_rect.x = b.dst_rect.x = r.x;
        b.src_rect.y = b.dst_rect.y = r.y;
        b.src_rect.w = b.dst_rect.w = r.w;
        b.src_rect.h = b.dst_rect.h = r.h;
        if (CHUTNEY_Blit(&b)) {
            queued = true;
            fence = (Uint16)b.fence;
        }
    }
    if (queued) {
        CHUTNEY_Wait(fence, false);
    }
}

static bool CHUTNEY_CoversWindow(const SDL_Rect *rects, int numrects, int w, int h)
{
    int i;
    for (i = 0; i < numrects; i++) {
        if (rects[i].x <= 0 && rects[i].y <= 0 && rects[i].x + rects[i].w >= w && rects[i].y + rects[i].h >= h) {
            return true;
        }
    }
    return false;
}

/* Updated in part: the parts are copied into the page last shown, and the
 * app's page stays the whole frame. Until the first showing every update is
 * whole: there is no page on screen to copy into. */
static void CHUTNEY_PresentDirect(SDL_VideoData *dd, SDL_Window *window, const SDL_Rect *rects, int numrects)
{
    SDL_WindowData *wd = window->internal;
    SDL_ChutneyPage *back = &dd->page[dd->back];
    const unsigned n = SDL_arraysize(dd->page);
    bool modeset;

    SDL_LockMutex(dd->flip_lock);
    modeset = dd->modeset;   /* the flip thread's, a present late at worst */
    SDL_UnlockMutex(dd->flip_lock);

    CHUTNEY_DrainWrites();
    if (!modeset || CHUTNEY_CoversWindow(rects, numrects, dd->mode.hdisplay, dd->mode.vdisplay)) {
        CHUTNEY_Queue(dd, wd->fenced, wd->fence);
        if (window->surface) {
            window->surface->pixels = dd->page[dd->back].map;
        }
    } else {
        CHUTNEY_CopyRects(dd, back, &dd->page[(dd->back + n - 1) % n], rects, numrects);
    }
    wd->fenced = false;
}

static bool CHUTNEY_VideoInit(SDL_VideoDevice *_this)
{
    SDL_VideoData *dd = (SDL_VideoData *)_this->internal;
    SDL_DisplayMode mode;
    const char *rot = SDL_GetHint(CHUTNEY_HINT_ROTATION);

    if (!CHUTNEY_OpenCard(dd)) {
        return false;
    }
    if (!CHUTNEY_StartFlipper(dd)) {
        return SDL_SetError("chutney: no flip thread: %s", SDL_GetError());
    }
    dd->rotate = 0;
    if (rot) {
        int deg = SDL_atoi(rot);
        dd->rotate = (deg == 90 || deg == 180 || deg == 270) ? (Uint32)deg / 90 : 0;
    }

    /* SDL backs window surfaces with the first non-software renderer it
       finds; the chutney renderer draws into the window surface itself */
    SDL_SetHintWithPriority(SDL_HINT_FRAMEBUFFER_ACCELERATION, "0", SDL_HINT_DEFAULT);

    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_XRGB8888;
    mode.w = dd->mode.hdisplay;
    mode.h = dd->mode.vdisplay;
    mode.refresh_rate = 60.0f;
    if (SDL_AddBasicVideoDisplay(&mode) == 0) {
        return false;
    }

#ifdef SDL_INPUT_LINUXEV
    CHUTNEY_PublishInputDevices();
    SDL_EVDEV_Init();
#endif
    return true;
}

static void CHUTNEY_VideoQuit(SDL_VideoDevice *_this)
{
    SDL_VideoData *dd = (SDL_VideoData *)_this->internal;
#ifdef SDL_INPUT_LINUXEV
    SDL_EVDEV_Quit();
#endif
    CHUTNEY_StopFlipper(dd);   /* it waits on the engine */
    CHUTNEY_CloseCard(dd);
}

static bool CHUTNEY_SetDisplayMode(SDL_VideoDevice *_this, SDL_VideoDisplay *display, SDL_DisplayMode *mode)
{
    return true;   /* one mode; the blit scales the window into it */
}

static void CHUTNEY_PumpEvents(SDL_VideoDevice *_this)
{
#ifdef SDL_INPUT_LINUXEV
    SDL_EVDEV_Poll();
#endif
}

static bool CHUTNEY_CreateWindow(SDL_VideoDevice *_this, SDL_Window *window, SDL_PropertiesID create_props)
{
    SDL_WindowData *wd = (SDL_WindowData *)SDL_calloc(1, sizeof(*wd));
    if (!wd) {
        return false;
    }
    window->internal = wd;
    if (window->x == SDL_WINDOWPOS_UNDEFINED) {
        window->x = 0;
    }
    if (window->y == SDL_WINDOWPOS_UNDEFINED) {
        window->y = 0;
    }
    SDL_SetKeyboardFocus(window);
    SDL_SetMouseFocus(window);
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "chutney: window %dx%d at %d,%d flags 0x%llx", window->w, window->h, window->x, window->y,
                (unsigned long long)window->flags);
    return true;
}

static void CHUTNEY_DestroyWindow(SDL_VideoDevice *_this, SDL_Window *window)
{
    SDL_WindowData *wd = window->internal;
    if (wd) {
        CHUTNEY_FreeWindowSurface(wd);
        SDL_free(wd);
        window->internal = NULL;
    }
}

static bool CHUTNEY_CreateWindowFramebuffer(SDL_VideoDevice *_this, SDL_Window *window, SDL_PixelFormat *format, void **pixels, int *pitch)
{
    SDL_VideoData *dd = (SDL_VideoData *)_this->internal;
    SDL_WindowData *wd = window->internal;
    int w, h;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    CHUTNEY_FreeWindowSurface(wd);
    wd->direct = (Uint32)w == dd->mode.hdisplay && (Uint32)h == dd->mode.vdisplay;
    if (wd->direct) {
        SDL_ChutneyPage *back = &dd->page[dd->back];
        *pixels = back->map;
        *pitch = (int)back->pitch;
    } else {
        if (!CHUTNEY_AllocWindowSurface(wd, w, h)) {
            return false;
        }
        *pixels = wd->surface->pixels;
        *pitch = wd->surface->pitch;
    }
    *format = SDL_PIXELFORMAT_XRGB8888;
    SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "chutney: window framebuffer %dx%d pitch %d%s", w, h, *pitch, wd->direct ? ", a page" : "");
    return true;
}

static bool CHUTNEY_UpdateWindowFramebuffer(SDL_VideoDevice *_this, SDL_Window *window, const SDL_Rect *rects, int numrects)
{
    SDL_WindowData *wd = window->internal;
    static int logged;
    if (!wd || (!wd->direct && !wd->surface)) {
        return SDL_SetError("chutney: window has no framebuffer");
    }
    if (logged < 3 && numrects > 0) {
        logged++;
        SDL_LogInfo(SDL_LOG_CATEGORY_VIDEO, "chutney: update %d rects, first %d,%d %dx%d", numrects, rects[0].x, rects[0].y, rects[0].w, rects[0].h);
    }
    if (wd->direct) {
        CHUTNEY_PresentDirect((SDL_VideoData *)_this->internal, window, rects, numrects);
    } else {
        CHUTNEY_Present((SDL_VideoData *)_this->internal, wd);
    }
    return true;
}

bool CHUTNEY_GetFramebuffer(SDL_Window *window, const void *pixels, Uint32 *handle, bool *cached)
{
    SDL_VideoDevice *_this = SDL_GetVideoDevice();
    SDL_VideoData *dd;
    SDL_WindowData *wd = window->internal;
    unsigned i;

    if (!_this || SDL_strcmp(_this->name, CHUTNEY_DRIVER_NAME) != 0 || !wd) {
        return false;
    }
    dd = (SDL_VideoData *)_this->internal;
    if (wd->direct) {
        for (i = 0; i < SDL_arraysize(dd->page); i++) {
            if (dd->page[i].map == pixels) {
                *handle = dd->page[i].handle;
                *cached = false;
                return true;
            }
        }
    } else if (wd->surface && wd->surface->pixels == pixels) {
        *handle = wd->buf.handle;
        *cached = true;
        return true;
    }
    return false;
}

void CHUTNEY_SetPresentFence(SDL_Window *window, Uint16 fence)
{
    SDL_WindowData *wd = window->internal;

    if (wd) {
        wd->fenced = true;
        wd->fence = fence;
    }
}

void CHUTNEY_SetGEFilter(bool nearest)
{
    SDL_VideoDevice *_this = SDL_GetVideoDevice();
    SDL_VideoData *dd;
    struct drm_chutney_ge_filter f;

    if (!_this || SDL_strcmp(_this->name, CHUTNEY_DRIVER_NAME) != 0) {
        return;
    }
    dd = (SDL_VideoData *)_this->internal;
    if (dd->fd < 0 || dd->ge_nearest == nearest) {
        return;
    }
    SDL_zero(f);
    f.nearest = nearest;
    if (CHUTNEY_Ioctl(dd->fd, DRM_IOCTL_CHUTNEY_GE_FILTER, &f) == 0) {
        dd->ge_nearest = nearest;
    }
}

static void CHUTNEY_DestroyWindowFramebuffer(SDL_VideoDevice *_this, SDL_Window *window)
{
    SDL_WindowData *wd = window->internal;
    if (wd) {
        CHUTNEY_FreeWindowSurface(wd);
    }
}

static void CHUTNEY_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device->internal);
    SDL_free(device);
}

static SDL_VideoDevice *CHUTNEY_CreateDevice(void)
{
    SDL_VideoDevice *device;
    SDL_VideoData *dd;

    if (access(CHUTNEY_CARD, R_OK | W_OK) != 0) {
        return NULL;   /* let SDL try the next driver */
    }
    device = (SDL_VideoDevice *)SDL_calloc(1, sizeof(SDL_VideoDevice));
    dd = (SDL_VideoData *)SDL_calloc(1, sizeof(SDL_VideoData));
    if (!device || !dd) {
        SDL_free(device);
        SDL_free(dd);
        return NULL;
    }
    dd->fd = -1;
    device->internal = dd;

    device->VideoInit = CHUTNEY_VideoInit;
    device->VideoQuit = CHUTNEY_VideoQuit;
    device->SetDisplayMode = CHUTNEY_SetDisplayMode;
    device->PumpEvents = CHUTNEY_PumpEvents;
    device->CreateSDLWindow = CHUTNEY_CreateWindow;
    device->DestroyWindow = CHUTNEY_DestroyWindow;
    device->CreateWindowFramebuffer = CHUTNEY_CreateWindowFramebuffer;
    device->UpdateWindowFramebuffer = CHUTNEY_UpdateWindowFramebuffer;
    device->DestroyWindowFramebuffer = CHUTNEY_DestroyWindowFramebuffer;
    device->free = CHUTNEY_DeleteDevice;
    return device;
}

VideoBootStrap CHUTNEY_bootstrap = {
    CHUTNEY_DRIVER_NAME, "chutney_drm KMS + 2D engine",
    CHUTNEY_CreateDevice,
    NULL,
    false
};

#endif /* SDL_VIDEO_DRIVER_CHUTNEY */
