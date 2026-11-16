/* Shared between the GL object layer (softgl.c), the GX vertex stage
 * (softgl_gx.c) and the rasteriser (softgl_raster.c). */
#ifndef SOFTGL_INTERNAL_H
#define SOFTGL_INTERNAL_H

#include "pc_gx_internal.h"
#include <pthread.h>

/* depth buffer values are window z (0..1) times this */
#define SGL_ZSCALE 1073741824.0f

/* Pixels are R,G,B,A bytes in memory (0xAABBGGRR), textures and targets alike. */
typedef struct {
    int w, h;
    uint32_t* pix;
    int wrap_s, wrap_t;   /* GL_REPEAT, GL_CLAMP_TO_EDGE, GL_MIRRORED_REPEAT */
    unsigned used;        /* serial of the last frame with a draw that reads it */
    int linear;           /* GL_LINEAR asked for: honoured for 2D draws only */
} SglTex;

/* Row y in GL window coordinates (0 at the bottom) is row0 + y * stride; the
 * window's buffer is stored top row first, so its stride is negative. */
typedef struct {
    uint32_t* row0;
    int stride;
    int w, h;
    uint32_t* depth;          /* w * h, row y at depth + y * w; NULL until needed */
} SglTarget;

typedef struct {
    int vp[4];
    float zn, zf;
    int sc_on, sc[4];
    int blend, bsrc, bdst, beq;
    int ztest, zfunc, zmask;
    int cull, cull_face;
    int cmask_rgb, cmask_a;
} SglState;

/* A vertex after the vertex stage: clip position, raster colour (0..255),
 * two texcoord sets, fog factor (0..1 once clamped). All floats: the clipper
 * interpolates it as an array. */
typedef struct {
    float x, y, z, w;
    float c[4];
    float uv[2][2];
    float fog;
} SglVert;
#define SGL_VERT_FLOATS 13

typedef struct {
    int cin[4], ain[4];   /* a, b, c, d as GX_CC_* and GX_CA_* numbers */
    int cop, cbias, cscale, cclamp, cout;
    int aop, abias, ascale, aclamp, aout;
    int kon[4];           /* this stage's konst colour and alpha, 0..255 */
    const SglTex* tex;    /* NULL samples white */
    int tc;               /* texcoord set, 0 or 1 */
    u8 tswap[4], rswap[4];
} SglStage;

typedef struct {
    int nstages;
    SglStage st[3];
    int reg[4][4];        /* PREV, REG0, REG1, REG2 at the start of a pixel */
    int acomp0, aref0, aop, acomp1, aref1;
    int fog;
    int fogc[3];
} SglDraw;

/* Draws and clears are recorded, not done: a frame's records are rasterised
 * when it is kicked, on the calling thread and one more. idx NULL draws
 * v[0..n) in order; nothing passed is read after the call returns, but a
 * texture's pixels are (sgl_serial_live). */
void sgl_draw(SglTarget* tg, const SglState* gs, const SglDraw* d, const SglVert* v, int nv,
              GLenum mode, const GLushort* idx, int nidx);
/* flags: 1 colour, 2 depth */
void sgl_clear(const SglTarget* tg, int x0, int y0, int x1, int y1, int flags, uint32_t col, uint32_t z);
void sgl_kick(void);     /* start rasterising what is recorded; returns at once */
void sgl_finish(void);   /* help with the kicked frame and wait for it */
void sgl_flush(void);    /* kick and finish */
int sgl_busy(void);
int sgl_serial_live(unsigned serial);

void sgl_gx_draw(SglTarget* tg, const SglState* gs, GLenum mode, int count, const GLushort* idx,
                 int nidx);

const SglTex* sgl_tex(GLuint id);

extern unsigned sgl_stat_tris, sgl_stat_pixels, sgl_stat_zfail;
extern uint64_t sgl_stat_ns[2];   /* time in bands: the calling thread, the second */
extern pthread_mutex_t sgl_stat_mu;   /* guards the sgl_stat_ counters while a frame is in flight */
extern int sgl_census_on, sgl_no_fast, sgl_exact, sgl_onecore, sgl_oldrows;
void sgl_census_report(unsigned frames);

#endif
