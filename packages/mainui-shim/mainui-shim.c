/*
 * mainui-shim: MainUI's SDL 1.2 habits, met on sdl12-compat.
 *
 * MainUI was written against Miyoo's SDL 1.2, a framebuffer driver whose
 * screen blits run on the MI GFX engine. It composes each frame offscreen
 * in a 32-bit surface flagged SDL_SRCALPHA whose alpha channel is all zero,
 * and blits it full-screen; the engine ignored the alpha, sdl12-compat
 * honours it and blends every pixel at zero opacity, so the screen stays
 * black. Loaded ahead of libSDL (DT_NEEDED or LD_PRELOAD), this copies
 * blits to the screen surface opaquely, and serializes presents, since
 * MainUI also flips from a worker thread while it loads a theme. Its own
 * /dev/fb0 pans are inert while SDL holds the display.
 *
 * MAINUI_SHIM_DEBUG=1 traces screen blits and flips to stderr.
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <SDL/SDL.h>

/* recursive: sdl12-compat's SDL_Flip presents through SDL_UpdateRect(s) */
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

static bool debug(void)
{
    static int on = -1;
    if (on < 0) on = getenv("MAINUI_SHIM_DEBUG") != NULL;
    return on;
}

static void trace(const char *what)
{
    struct timespec t;
    if (!debug()) return;
    clock_gettime(CLOCK_MONOTONIC, &t);
    fprintf(stderr, "mainui-shim: %ld.%03ld %s tid %ld\n", (long)t.tv_sec, t.tv_nsec / 1000000, what,
            (long)syscall(SYS_gettid));
}

int SDL_UpperBlit(SDL_Surface *src, SDL_Rect *sr, SDL_Surface *dst, SDL_Rect *dr)
{
    static int (*real)(SDL_Surface *, SDL_Rect *, SDL_Surface *, SDL_Rect *);
    Uint32 flags;
    int ret;

    if (!real) real = dlsym(RTLD_NEXT, "SDL_UpperBlit");
    if (dst != SDL_GetVideoSurface() || !(src->flags & SDL_SRCALPHA))
        return real(src, sr, dst, dr);
    /* opaque, as the engine blitted it; the surface's own setting back after */
    flags = src->flags;
    SDL_SetAlpha(src, 0, src->format->alpha);
    ret = real(src, sr, dst, dr);
    SDL_SetAlpha(src, flags & (SDL_SRCALPHA | SDL_RLEACCEL), src->format->alpha);
    if (debug()) {
        char what[96];
        snprintf(what, sizeof what, "opaque blit to screen: %dx%d %dbpp %s", src->w, src->h,
                 src->format->BitsPerPixel, sr ? "part" : "all");
        trace(what);
    }
    return ret;
}

int SDL_Flip(SDL_Surface *s)
{
    static int (*real)(SDL_Surface *);
    int ret;
    if (!real) real = dlsym(RTLD_NEXT, "SDL_Flip");
    trace("SDL_Flip");
    pthread_mutex_lock(&lock);
    ret = real(s);
    pthread_mutex_unlock(&lock);
    return ret;
}

void SDL_UpdateRect(SDL_Surface *s, Sint32 x, Sint32 y, Uint32 w, Uint32 h)
{
    static void (*real)(SDL_Surface *, Sint32, Sint32, Uint32, Uint32);
    if (!real) real = dlsym(RTLD_NEXT, "SDL_UpdateRect");
    pthread_mutex_lock(&lock);
    real(s, x, y, w, h);
    pthread_mutex_unlock(&lock);
}

void SDL_UpdateRects(SDL_Surface *s, int n, SDL_Rect *r)
{
    static void (*real)(SDL_Surface *, int, SDL_Rect *);
    if (!real) real = dlsym(RTLD_NEXT, "SDL_UpdateRects");
    pthread_mutex_lock(&lock);
    real(s, n, r);
    pthread_mutex_unlock(&lock);
}
