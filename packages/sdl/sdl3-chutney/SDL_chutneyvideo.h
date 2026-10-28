/*
  SDL3 "chutney" video driver for the Miyoo Mini Plus (SigmaStar SSD202) on
  chutney_drm (KMS).

  Presents through /dev/dri/card0: three dumb buffers, shown in turn by page
  flips. A present hands its page to the flip thread and returns once the
  page before it is on screen, so the page drawn next is never the one on
  screen or the one about to be. The flip thread waits for that flip's event,
  then for the engine's work on the new page (the fence the renderer left on
  the window), then queues its flip: the caller never waits for the engine
  to finish a frame. A window the size of the mode draws straight into the
  next page (write-combined memory: an app that reads its own pixels back
  pays for it): an update of the whole window flips it and the app moves to
  the page after, which holds the frame from two presents before; an update
  first present until video quits, which holds /dev/fb0 clients off the
  screen; an app that presents through its own DRM client (RetroArch) never
  presents here and can take master itself. Input is
  SDL's own evdev code; the driver only tells it which /dev/input devices
  exist since libudev is not built in.

  The engine handling began as Steward Fu's SDL2 "mini" driver's MI GFX
  (https://github.com/steward-fu/sdl2, LGPL-2.1); the SDL3 driver shape
  follows SDL's offscreen driver (zlib).
*/
#ifndef SDL_chutneyvideo_h_
#define SDL_chutneyvideo_h_

#include "SDL_internal.h"
#include "../SDL_sysvideo.h"

#include <drm/drm_mode.h>
#include <chutney_drm.h>

#define CHUTNEY_DRIVER_NAME "chutney"

/* A cached chutney_drm buffer, for the CPU and the engine; handle 0: none. */
typedef struct
{
    Uint32 handle;
    void *map;
    size_t size;
} CHUTNEY_Buffer;

struct SDL_WindowData
{
    SDL_Surface *surface;   /* a window of another size than the mode: its framebuffer over buf */
    CHUTNEY_Buffer buf;
    bool direct;            /* the window framebuffer is the back page itself */
    bool fenced;            /* the engine has work on the back page: fence ends it */
    Uint16 fence;
};

typedef struct
{
    Uint32 handle;
    Uint32 fb_id;
    Uint32 pitch;
    void *map;              /* its mapping, write-combined */
    size_t map_size;
} SDL_ChutneyPage;

struct SDL_VideoData
{
    int fd;
    Uint32 crtc_id;
    Uint32 connector_id;
    struct drm_mode_modeinfo mode;
    SDL_ChutneyPage page[3];
    unsigned back;          /* the page the next frame is drawn into */

    /* the flip thread's: the presents handed to it in order, one at a time */
    SDL_Thread *flipper;
    SDL_Mutex *flip_lock;
    SDL_Condition *flip_cond;
    Uint32 queued;          /* presents handed over */
    Uint32 taken;           /* presents the thread has taken */
    Uint32 shown;           /* presents on screen, the page before each one free */
    unsigned queued_page;
    bool queued_fenced;
    Uint16 queued_fence;
    bool flip_quit;
    bool modeset;           /* the CRTC shows one of the pages */
    bool flip_pending;      /* a flip queued whose event is not yet read */
    Uint32 rotate;          /* quarter turns clockwise */
    bool ge_nearest;        /* the GE filter asked of chutney_drm (DRM_IOCTL_CHUTNEY_GE_FILTER) */
};

/* The buffer behind a window framebuffer the driver handed out
   (SDL_chutneyrender.c); cached: a cached mapping, synced around engine work. */
extern bool CHUTNEY_GetFramebuffer(SDL_Window *window, const void *pixels, Uint32 *handle, bool *cached);

/* The engine fence the window's next present waits for before its page goes
   up (SDL_chutneyrender.c): the last operation on that page. */
extern void CHUTNEY_SetPresentFence(SDL_Window *window, Uint16 fence);

/* chutney_drm's buffers and engine, on the video driver's card. */
extern bool CHUTNEY_AllocBuffer(size_t size, CHUTNEY_Buffer *buf);
extern void CHUTNEY_FreeBuffer(CHUTNEY_Buffer *buf);
extern void CHUTNEY_SyncBuffer(Uint32 handle, Uint32 flags);   /* CHUTNEY_SYNC_* */
extern bool CHUTNEY_Blit(struct drm_chutney_ge_blit *blit);    /* the fence in blit->fence */
extern bool CHUTNEY_Fill(struct drm_chutney_ge_fill *fill);
extern void CHUTNEY_Wait(Uint16 fence, bool all);

/* The engine's filter for this process's scaled blits, nearest or bilinear;
   in force while the process is the DRM master. */
extern void CHUTNEY_SetGEFilter(bool nearest);

#endif /* SDL_chutneyvideo_h_ */
