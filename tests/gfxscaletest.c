/* MI GFX scaling probe: does MI_GFX_BitBlit scale nearest or filtered, and
 * what does a blit cost.
 *
 * gfxscaletest [iterations]
 *
 * An output pixel that matches none of the source pixels around its
 * position was filtered. Scales: 640x480 (2x, the Mini Plus), 747x560 (a 4:3
 * frame letterboxed on the v4/Flip panel) and 320x240 (1:1, the copy the
 * renderer does). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <mi_sys.h>
#include <mi_gfx.h>

#define SW 320
#define SH 240

typedef struct {
    MI_PHY phy;
    unsigned char *vir;
    MI_U32 size;
    int w, h, pitch;
} Buf;

static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int buf_alloc(Buf *b, int w, int h) {
    void *v;
    b->w = w; b->h = h; b->pitch = (w * 4 + 15) & ~15;
    b->size = ((MI_U32)b->pitch * h + 4095) & ~4095U;
    if (MI_SYS_MMA_Alloc(NULL, b->size, &b->phy)) return -1;
    if (MI_SYS_Mmap(b->phy, b->size, &v, TRUE)) { MI_SYS_MMA_Free(b->phy); return -1; }
    b->vir = v;
    return 0;
}

static void buf_free(Buf *b) { MI_SYS_Munmap(b->vir, b->size); MI_SYS_MMA_Free(b->phy); }

static unsigned *row(const Buf *b, int y) { return (unsigned *)(b->vir + (size_t)y * b->pitch); }

static MI_GFX_Surface_t surf(const Buf *b) {
    MI_GFX_Surface_t s = { b->phy, E_MI_GFX_FMT_ARGB8888, b->w, b->h, b->pitch };
    return s;
}

static unsigned src_px(int x, int y) {
    return 0xFF000000u | (unsigned)(x * 97 & 0xFF) << 16 | (unsigned)(y * 89 & 0xFF) << 8 |
           (unsigned)(((x >> 8) | (y >> 8) << 1) * 64 + ((x + y) & 1) * 32);
}

static MI_S32 blit(const Buf *s, const Buf *d, MI_U16 *fence) {
    MI_GFX_Surface_t ss = surf(s), ds = surf(d);
    MI_GFX_Rect_t sr = { 0, 0, s->w, s->h }, dr = { 0, 0, d->w, d->h };
    MI_GFX_Opt_t opt;
    memset(&opt, 0, sizeof opt);
    opt.eSrcDfbBldOp = E_MI_GFX_DFB_BLD_ONE;
    opt.eRotate = E_MI_GFX_ROTATE_0;
    return MI_GFX_BitBlit(&ss, &sr, &ds, &dr, &opt, fence);
}

/* the source x matching output pixel (x, y), or -1 */
static int match(const Buf *d, int x, int y) {
    const unsigned p = row(d, y)[x];
    const int cx = x * SW / d->w, cy = y * SH / d->h;
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            const int sx = cx + i, sy = cy + j;
            if (sx >= 0 && sx < SW && sy >= 0 && sy < SH && src_px(sx, sy) == p) return sx;
        }
    return -1;
}

static void check(const Buf *d) {
    long filtered = 0;
    int ex = -1, ey = -1;
    for (int y = 0; y < d->h; y++)
        for (int x = 0; x < d->w; x++)
            if (match(d, x, y) < 0) { if (!filtered++) { ex = x; ey = y; } }
    if (!filtered) {
        printf("  nearest: every pixel is a source pixel\n");
    } else {
        printf("  filtered: %ld of %ld pixels match no source pixel\n", filtered, (long)d->w * d->h);
        printf("  first at (%d,%d): %08x, source around it %08x %08x\n", ex, ey, row(d, ey)[ex],
               src_px(ex * SW / d->w, ey * SH / d->h), src_px(ex * SW / d->w + 1, ey * SH / d->h));
    }
    printf("  row 0, output x -> source x:");
    for (int x = 0; x < 12 && x < d->w; x++) printf(" %d", match(d, x, 0));
    printf("\n");
}

int main(int argc, char **argv) {
    const int iters = argc > 1 ? atoi(argv[1]) : 100;
    static const int sizes[][2] = { { 640, 480 }, { 747, 560 }, { 320, 240 } };
    MI_S32 e;
    MI_U16 fence = 0;
    Buf src;

    if ((e = MI_SYS_Init())) { printf("MI_SYS_Init %#x\n", (unsigned)e); return 1; }
    if ((e = MI_GFX_Open())) { printf("MI_GFX_Open %#x\n", (unsigned)e); MI_SYS_Exit(); return 1; }
    if (buf_alloc(&src, SW, SH)) { printf("MMA alloc failed\n"); return 1; }
    for (int y = 0; y < SH; y++)
        for (int x = 0; x < SW; x++) row(&src, y)[x] = src_px(x, y);
    MI_SYS_FlushInvCache(src.vir, src.size);

    for (unsigned c = 0; c < sizeof sizes / sizeof sizes[0]; c++) {
        Buf dst;
        if (buf_alloc(&dst, sizes[c][0], sizes[c][1])) { printf("MMA alloc failed\n"); return 1; }
        memset(dst.vir, 0, dst.size);
        MI_SYS_FlushInvCache(dst.vir, dst.size);
        printf("%dx%d -> %dx%d\n", SW, SH, dst.w, dst.h);
        if ((e = blit(&src, &dst, &fence))) {
            printf("  BitBlit %#x\n", (unsigned)e);
        } else {
            MI_GFX_WaitAllDone(TRUE, fence);
            MI_SYS_FlushInvCache(dst.vir, dst.size);   /* drop lines the CPU read before the blit */
            check(&dst);
            const double t0 = now();
            for (int i = 0; i < iters; i++) {
                blit(&src, &dst, &fence);
                MI_GFX_WaitAllDone(TRUE, fence);
            }
            printf("  %.3f ms a blit (%d, waited each)\n", (now() - t0) * 1000.0 / iters, iters);
        }
        buf_free(&dst);
    }

    {   /* the renderer's RenderClear */
        Buf dst;
        MI_GFX_Rect_t r = { 0, 0, 640, 480 };
        MI_GFX_Surface_t ds;
        if (!buf_alloc(&dst, 640, 480)) {
            ds = surf(&dst);
            const double t0 = now();
            for (int i = 0; i < iters; i++) {
                MI_GFX_QuickFill(&ds, &r, 0xFF000000u, &fence);
                MI_GFX_WaitAllDone(TRUE, fence);
            }
            printf("QuickFill 640x480: %.3f ms (%d, waited each)\n", (now() - t0) * 1000.0 / iters, iters);
            buf_free(&dst);
        }
    }

    buf_free(&src);
    MI_GFX_Close();
    MI_SYS_Exit();
    return 0;
}
