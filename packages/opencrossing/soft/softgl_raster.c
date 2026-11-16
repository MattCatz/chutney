/* Triangle rasteriser: clip, scan rows, and per pixel depth test, texture,
 * TEV combine, alpha test, fog and blend. Combiner math is integer, 0..255
 * per channel with registers free to leave that range, as on the hardware. */
#define _GNU_SOURCE
#include "softgl_internal.h"
#include <pthread.h>
#include <time.h>

/* texels a pixel (16.16) above which a 2D texture is filtered: shrunk, or
 * near 1:1, where glyphs land between pixels. Clearly enlarged is not. */
#define FILT_STEP 49152

/* texcoords are divided once per CHUNK pixels and stepped linearly between */
#define CHUNK 16

enum { K_D, K_A, K_BC, K_GEN };
enum { W_MASK, W_CLAMP, W_MIRROR, W_MOD };
enum { B_NONE, B_ALPHA, B_GENERIC };

/* A pixel's combiner values live in a table of RGBA slots; a stage's inputs
 * name a slot and, for colour, which of its components to read. */
enum {
    S_PREV, S_R0, S_R1, S_R2,
    S_TEX,                /* + stage: its texel, swapped */
    S_RAS = S_TEX + 3,    /* + stage: the raster colour through its swap table */
    S_RASU = S_RAS + 3,   /* the raster colour as it is */
    S_ONE, S_HALF, S_ZERO,
    S_KON,                /* + stage: its konst colour and alpha */
    S_COUNT = S_KON + 3
};

typedef struct {
    u8 cs[4], ci[4][3];   /* colour a, b, c, d */
    u8 as[4];             /* alpha a, b, c, d: always the slot's alpha */
    u8 ck, ak, csub, asub, cscale, ascale, cclamp, aclamp, cout, aout;
    int cbias, abias;
    const uint32_t* pix;
    int tw, th, tc;
    float tws, ths;       /* texture size as 16.16 per unit texcoord */
    u8 ws, wt;
    u8 lin;               /* may be filtered: linear asked for, on a 2D draw */
    u8 tswap[4], rswap[4], tident, rident;
    int kon[4];
} Stage;

/* R (the draw) and T (the triangle) are per thread: the thread that records
 * prepares into its own, a thread that rasterises loads its own from the
 * frame's records. */
static __thread struct Rast {
    int ns;
    Stage st[3];
    int reg0[4][4];
    int ras[4];
    int atest, acomp0, aref0, aop, acomp1, aref1;
    int fog, fogc[3];
    int ztest, zfunc, zwrite;
    int bmode, bsrc, bdst, bsub;
    int cmask_rgb, cmask_a, depth_only;
    int use_tc[2], rep[2][2];
    float lim[2][2];      /* texcoord bound that keeps 16.16 texel positions in range */
    int x0, y0, x1, y1;
    float vx, vy, vhw, vhh;
    const SglState* gs;
    const SglTarget* tg;
    struct Cen* cen;      /* this draw's census row, or NULL */
    /* the draw reduced to colour = cb + texel * cm and alpha = ab + texel
     * alphas * am, each optionally times the raster colour (fast_compile) */
    struct {
        int on, variant;
        int fold;             /* raster colour and fog may be folded in per chunk */
        int fogpost;          /* folded fog is applied after the pixel's clamp, not in the constants */
        /* hot: one texture, colour from its RGB (or constant), alpha from
         * its alpha (or constant), the frame's alpha kept, nothing clamped.
         * hz: 0 no depth test, 1 test, 2 test and write; hzle: <= for <;
         * hblend: source alpha; hcut: alpha >= haref or no pixel; hgen: an
         * axis clamps or mirrors. */
        int hot, hz, hzle, hblend, hcut, hgen;
        const uint32_t* hpix;
        int hum, hvm, hshift, hstage, haref, htw;
        /* per axis, for clamp and mirror: clamp to lo..hi, AND am, then XOR xm when bit sh is set */
        struct { int lo, hi, am, xm, sh; } hw[2];
        int why;              /* bits: why a fast draw is not hot (census) */
        float htws, hths;
        int nu, us[2];        /* texture units fetched, and the stage each is */
        int cu, calpha;       /* colour's unit or -1; reads the texel's alpha */
        int c2u, cm2[3];      /* the unit whose RGB times cm2 is added to the colour, or -1 */
        int au[2];            /* alpha's units, -1 for none */
        int cras, crasa, aras;
        /* hot only: the texel's components (tperm, as shifts) or the raster
         * colour's (rperm) are permuted before use: a stage's swap table */
        int tperm, rperm, tsh[4], rc[4];
        int cb[3], cm[3], ab, am;
        int ck[3], ak;        /* added after the raster colour */
        int asum;             /* alpha's two texels are summed, not multiplied */
    } f;
} R;

typedef struct { float a, dx, dy; } Plane;

static __thread struct TriS {
    float x0, y0;
    Plane z, iw, uw[2], vw[2], fw, c[4];
    int affine, flat;
    float w;
    int dz, dc[4], dU[3], dV[3], dfog;
    int kb[3], km[3], kab, kam;   /* R.f's constants with a flat triangle's colour folded in */
    /* hot draws: the texel position (16.16) and the fog as planes straight
     * across the screen, good while linear is set: the triangle is small or
     * shallow enough that perspective moves nothing by half a texel */
    int linear;
    Plane lu, lv, lf;
    int ldU, ldV, ldfog;
    /* hot draws: the colour (steady_c) or the fog (steady_f) varies by
     * under STEADY steps of 255 over the triangle, and is taken once, as
     * sc (0..255) or sfog (0..256); dcy is dc's step down a row */
    int steady_c, steady_f, sc[4], sfog, dcy[4];
    /* a bit per stage: its texture steps over FILT_STEP texels a pixel on
     * this triangle and is filtered */
    int filt;
    /* hot draws, when step is set: depth, colour (16.16) and, in a linear
     * triangle, texel position and fog at pixel (xref, yref), with their
     * steps down a row. The value at a pixel is the reference plus whole
     * steps, in 32 bits that wrap: right wherever the true value fits. */
    int step, xref, yref;
    int z00, dzy, c00[4], u00, v00, duy, dvy, f00, dfy;
} T;

unsigned sgl_stat_tris, sgl_stat_pixels, sgl_stat_zfail;
uint64_t sgl_stat_ns[2];
pthread_mutex_t sgl_stat_mu = PTHREAD_MUTEX_INITIALIZER;
int sgl_census_on, sgl_no_fast, sgl_exact, sgl_onecore, sgl_oldrows;
/* a thread's counts for the band it is rasterising, added to the totals at its end */
static __thread unsigned tl_px, tl_zfail, tl_plain, tl_linear, tl_spans, tl_runs, tl_empty;


static inline int clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static inline int clamp10(int v) { return v < -1024 ? -1024 : v > 1023 ? 1023 : v; }
static inline int mulc(int x, int c) { return (x * (c + (c >> 7))) >> 8; }
static inline int iceil(float f) { int i = (int)f; return i + (f > (float)i); }

static inline int f2i(float f)
{
    if (!(f > -1.0e9f)) return -1000000000;
    if (f > 1.0e9f) return 1000000000;
    return (int)f;
}

/* out of range saturates on ARM, which is all its callers need */
static inline int f2s(float f)
{
#ifdef __arm__
    return (int)f;
#else
    return f2i(f);
#endif
}

static inline int wrap(int x, int n, int mode)
{
    switch (mode) {
    case W_MASK: return x & (n - 1);
    case W_CLAMP: return x < 0 ? 0 : x >= n ? n - 1 : x;
    case W_MIRROR: x &= 2 * n - 1; return x < n ? x : 2 * n - 1 - x;
    default: x %= n; return x < 0 ? x + n : x;
    }
}

static inline uint32_t lerp_px(uint32_t p, uint32_t q, uint32_t f)
{
    const uint32_t prb = p & 0x00FF00FFu, pag = (p >> 8) & 0x00FF00FFu;
    const uint32_t rb = (prb + ((((q & 0x00FF00FFu) - prb) * f) >> 8)) & 0x00FF00FFu;
    const uint32_t ag = (pag + (((((q >> 8) & 0x00FF00FFu) - pag) * f) >> 8)) & 0x00FF00FFu;
    return rb | ag << 8;
}

/* the texel at 16.16 position U, V as a blend of the four around it */
static inline uint32_t bilinear(const uint32_t* pix, int tw, int th, int ws, int wt, int U, int V)
{
    const int u = U - 0x8000, v = V - 0x8000;
    const int x0 = wrap(u >> 16, tw, ws), x1 = wrap((u >> 16) + 1, tw, ws);
    const int y0 = wrap(v >> 16, th, wt) * tw, y1 = wrap((v >> 16) + 1, th, wt) * tw;
    const uint32_t fx = (uint32_t)(u >> 8) & 255, fy = (uint32_t)(v >> 8) & 255;
    return lerp_px(lerp_px(pix[y0 + x0], pix[y0 + x1], fx), lerp_px(pix[y1 + x0], pix[y1 + x1], fx), fy);
}

static int wrap_mode(int gl, int n)
{
    int pow2 = (n & (n - 1)) == 0;
    if (gl == GL_CLAMP_TO_EDGE) return W_CLAMP;
    if (gl == GL_MIRRORED_REPEAT && pow2) return W_MIRROR;
    return pow2 ? W_MASK : W_MOD;
}

static inline int cmp(int func, int a, int b)
{
    switch (func) {
    case 0: return 0;
    case 1: return a < b;
    case 2: return a == b;
    case 3: return a <= b;
    case 4: return a > b;
    case 5: return a != b;
    case 6: return a >= b;
    default: return 1;
    }
}

static void resolve_c(Stage* st, int s, int k, int id)
{
    int slot, alpha = id < 12 && (id & 1);
    switch (id) {
    case 0: case 1: slot = S_PREV; break;
    case 2: case 3: slot = S_R0; break;
    case 4: case 5: slot = S_R1; break;
    case 6: case 7: slot = S_R2; break;
    case 8: case 9: slot = S_TEX + s; break;
    case 10: case 11: slot = st->rident ? S_RASU : S_RAS + s; break;
    case 12: slot = S_ONE; break;
    case 13: slot = S_HALF; break;
    case 14: slot = S_KON + s; break;
    default: slot = S_ZERO; break;
    }
    st->cs[k] = slot;
    st->ci[k][0] = alpha ? 3 : 0;
    st->ci[k][1] = alpha ? 3 : 1;
    st->ci[k][2] = alpha ? 3 : 2;
}

static void resolve_a(Stage* st, int s, int k, int id)
{
    switch (id) {
    case 0: case 1: case 2: case 3: st->as[k] = S_PREV + id; break;
    case 4: st->as[k] = S_TEX + s; break;
    case 5: st->as[k] = st->rident ? S_RASU : S_RAS + s; break;
    case 6: st->as[k] = S_KON + s; break;
    default: st->as[k] = S_ZERO; break;
    }
}

/* d +- lerp(a, b, c), reduced when an input is the constant zero */
static int combine_kind(int a, int b, int c)
{
    if (c == S_ZERO) return a == S_ZERO ? K_D : K_A;
    if (a == S_ZERO) return b == S_ZERO ? K_D : K_BC;
    return K_GEN;
}

static struct Cen* census_find(const SglDraw* d);
static void fast_compile(const SglDraw* d);
static void compile_cached(const SglDraw* d);

static int prepare(SglTarget* tg, const SglState* gs, const SglDraw* d)
{
    int s, k;

    R.gs = gs;
    R.tg = tg;
    R.x0 = 0; R.y0 = 0; R.x1 = tg->w; R.y1 = tg->h;
    if (gs->sc_on) {
        if (gs->sc[0] > R.x0) R.x0 = gs->sc[0];
        if (gs->sc[1] > R.y0) R.y0 = gs->sc[1];
        if (gs->sc[0] + gs->sc[2] < R.x1) R.x1 = gs->sc[0] + gs->sc[2];
        if (gs->sc[1] + gs->sc[3] < R.y1) R.y1 = gs->sc[1] + gs->sc[3];
    }
    if (R.x0 >= R.x1 || R.y0 >= R.y1) return 0;
    R.vhw = gs->vp[2] * 0.5f; R.vhh = gs->vp[3] * 0.5f;
    R.vx = (float)gs->vp[0]; R.vy = (float)gs->vp[1];

    R.ztest = gs->ztest && tg->depth;
    R.zfunc = gs->zfunc - GL_NEVER;
    R.zwrite = R.ztest && gs->zmask;
    if (R.ztest && gs->zfunc == GL_NEVER) return 0;
    R.cmask_rgb = gs->cmask_rgb; R.cmask_a = gs->cmask_a;

    R.bsub = gs->beq == GL_FUNC_REVERSE_SUBTRACT;
    R.bsrc = gs->bsrc; R.bdst = gs->bdst;
    if (!gs->blend || (gs->bsrc == GL_ONE && gs->bdst == GL_ZERO && !R.bsub)) R.bmode = B_NONE;
    else if (gs->bsrc == GL_SRC_ALPHA && gs->bdst == GL_ONE_MINUS_SRC_ALPHA && !R.bsub) R.bmode = B_ALPHA;
    else R.bmode = B_GENERIC;

    R.acomp0 = d->acomp0; R.aref0 = d->aref0; R.aop = d->aop;
    R.acomp1 = d->acomp1; R.aref1 = d->aref1;
    R.atest = !(d->acomp0 == 7 && d->acomp1 == 7);
    R.depth_only = !R.cmask_rgb && !R.cmask_a && !R.atest;
    if (R.depth_only && !R.zwrite) return 0;
    R.fog = d->fog;
    for (k = 0; k < 3; k++) R.fogc[k] = d->fogc[k];
    memcpy(R.reg0, d->reg, sizeof(R.reg0));

    R.ns = d->nstages;
    R.use_tc[0] = R.use_tc[1] = 0;
    for (k = 0; k < 2; k++) {
        R.rep[k][0] = R.rep[k][1] = 1;
        R.lim[k][0] = R.lim[k][1] = 30000.0f;
    }
    for (s = 0; s < R.ns; s++) {
        const SglStage* in = &d->st[s];
        Stage* st = &R.st[s];
        st->tident = st->rident = 1;
        for (k = 0; k < 4; k++) {
            st->tswap[k] = in->tswap[k] & 3;
            st->rswap[k] = in->rswap[k] & 3;
            if (st->tswap[k] != k) st->tident = 0;
            if (st->rswap[k] != k) st->rident = 0;
            st->kon[k] = in->kon[k];
        }
        st->pix = NULL;
        st->lin = 0;
        st->tc = in->tc & 1;
        if (in->tex && in->tex->pix && in->tex->w > 0 && in->tex->h > 0) {
            st->pix = in->tex->pix;
            st->tw = in->tex->w; st->th = in->tex->h;
            st->tws = st->tw * 65536.0f; st->ths = st->th * 65536.0f;
            st->ws = wrap_mode(in->tex->wrap_s, st->tw);
            st->wt = wrap_mode(in->tex->wrap_t, st->th);
            /* filtered where it is flat 2D and shrunk (text, logos, menus):
             * the 3D world and enlarged 2D take the nearest texel */
            st->lin = in->tex->linear && !R.ztest;
            R.use_tc[st->tc] = 1;
            if (st->ws == W_CLAMP) R.rep[st->tc][0] = 0;
            if (st->wt == W_CLAMP) R.rep[st->tc][1] = 0;
            if (30000.0f / st->tw < R.lim[st->tc][0]) R.lim[st->tc][0] = 30000.0f / st->tw;
            if (30000.0f / st->th < R.lim[st->tc][1]) R.lim[st->tc][1] = 30000.0f / st->th;
        }
        for (k = 0; k < 4; k++) {
            resolve_c(st, s, k, in->cin[k]);
            resolve_a(st, s, k, in->ain[k]);
        }
        st->ck = combine_kind(st->cs[0], st->cs[1], st->cs[2]);
        st->ak = combine_kind(st->as[0], st->as[1], st->as[2]);
        st->csub = in->cop == 1; st->asub = in->aop == 1;
        st->cbias = in->cbias == 1 ? 128 : in->cbias == 2 ? -128 : 0;
        st->abias = in->abias == 1 ? 128 : in->abias == 2 ? -128 : 0;
        st->cscale = in->cscale & 3; st->ascale = in->ascale & 3;
        st->cclamp = in->cclamp != 0; st->aclamp = in->aclamp != 0;
        st->cout = in->cout & 3; st->aout = in->aout & 3;
    }
    compile_cached(d);
    R.cen = sgl_census_on ? census_find(d) : NULL;
    return 1;
}

static inline int post(int v, int bias, int scale, int clamp)
{
    v += bias;
    if (scale == 1) v *= 2;
    else if (scale == 2) v *= 4;
    else if (scale == 3) v >>= 1;
    return clamp ? clamp8(v) : clamp10(v);
}

static inline void tev(const Stage* st, int (*S)[4])
{
    int c[3], a, k, x;
#define IN(i, k) S[st->cs[i]][st->ci[i][k]]
    for (k = 0; k < 3; k++) {
        switch (st->ck) {
        case K_D: x = 0; break;
        case K_A: x = IN(0, k); break;
        case K_BC: x = mulc(IN(1, k), IN(2, k)); break;
        default: x = IN(0, k) + mulc(IN(1, k) - IN(0, k), IN(2, k)); break;
        }
        c[k] = post(st->csub ? IN(3, k) - x : IN(3, k) + x, st->cbias, st->cscale, st->cclamp);
    }
#undef IN
#define IN(i) S[st->as[i]][3]
    switch (st->ak) {
    case K_D: x = 0; break;
    case K_A: x = IN(0); break;
    case K_BC: x = mulc(IN(1), IN(2)); break;
    default: x = IN(0) + mulc(IN(1) - IN(0), IN(2)); break;
    }
    a = post(st->asub ? IN(3) - x : IN(3) + x, st->abias, st->ascale, st->aclamp);
#undef IN
    S[st->cout][0] = c[0];
    S[st->cout][1] = c[1];
    S[st->cout][2] = c[2];
    S[st->aout][3] = a;
}

/* blend factor per channel, 0..256 */
static inline void bfactor(int f, const int* s, const int* d, int* out)
{
    int k;
    switch (f) {
    case GL_ZERO: out[0] = out[1] = out[2] = out[3] = 0; break;
    case GL_SRC_COLOR: for (k = 0; k < 4; k++) out[k] = s[k] + (s[k] >> 7); break;
    case GL_ONE_MINUS_SRC_COLOR: for (k = 0; k < 4; k++) out[k] = 256 - (s[k] + (s[k] >> 7)); break;
    case GL_DST_COLOR: for (k = 0; k < 4; k++) out[k] = d[k] + (d[k] >> 7); break;
    case GL_ONE_MINUS_DST_COLOR: for (k = 0; k < 4; k++) out[k] = 256 - (d[k] + (d[k] >> 7)); break;
    case GL_SRC_ALPHA: out[0] = out[1] = out[2] = out[3] = s[3] + (s[3] >> 7); break;
    case GL_ONE_MINUS_SRC_ALPHA: out[0] = out[1] = out[2] = out[3] = 256 - (s[3] + (s[3] >> 7)); break;
    case GL_DST_ALPHA: out[0] = out[1] = out[2] = out[3] = d[3] + (d[3] >> 7); break;
    case GL_ONE_MINUS_DST_ALPHA: out[0] = out[1] = out[2] = out[3] = 256 - (d[3] + (d[3] >> 7)); break;
    default: out[0] = out[1] = out[2] = out[3] = 256; break;
    }
}

#define AT(pl) ((pl).a + (pl).dx * px + (pl).dy * py)

/* pixels xs..xe-1 of row y, all inside the clip rectangle. What the loop
 * reads is copied to locals first: R's fields would otherwise be reloaded
 * after every pixel store. */
static void span(int y, int xs, int xe)
{
    const SglTarget* tg = R.tg;
    uint32_t* const cp = tg->row0 + y * tg->stride;
    uint32_t* const zp = R.ztest ? tg->depth + y * tg->w : NULL;
    const int ns = R.ns, ztest = R.ztest, zfunc = R.zfunc, zwrite = R.zwrite;
    const int depth_only = R.depth_only, atest = R.atest, fog_on = R.fog, bmode = R.bmode;
    const int acomp0 = R.acomp0, aref0 = R.aref0, aop = R.aop, acomp1 = R.acomp1, aref1 = R.aref1;
    const int bsrc = R.bsrc, bdst = R.bdst, bsub = R.bsub;
    const int cmask_rgb = R.cmask_rgb, cmask_a = R.cmask_a;
    const int flat = T.flat, affine = T.affine, dz = T.dz;
    const int fogc[3] = { R.fogc[0], R.fogc[1], R.fogc[2] };
    const int dc[4] = { T.dc[0], T.dc[1], T.dc[2], T.dc[3] };
    Stage st[3];
    int S[S_COUNT][4], reg0[4][4];
    float px = (float)xs + 0.5f - T.x0, py = (float)y + 0.5f - T.y0;
    int n = xe - xs, x = xs, s, k, zfail = 0;
    int z = 0, col[4] = { 0, 0, 0, 0 }, fog = 0, dfog = 0, nfog = 0;
    int U[3] = { 0, 0, 0 }, V[3] = { 0, 0, 0 }, dU[3] = { 0, 0, 0 }, dV[3] = { 0, 0, 0 };
    int nU[3] = { 0, 0, 0 }, nV[3] = { 0, 0, 0 };
    float iw, w, uw[2] = { 0, 0 }, vw[2] = { 0, 0 }, fw = 0;

    tl_px += (unsigned)n;
    memcpy(reg0, R.reg0, sizeof(reg0));
    for (k = 0; k < 4; k++) {
        S[S_ONE][k] = 255; S[S_HALF][k] = 128; S[S_ZERO][k] = 0;
        S[S_RASU][k] = R.ras[k];
    }
    for (s = 0; s < ns; s++) {
        st[s] = R.st[s];
        for (k = 0; k < 4; k++) {
            S[S_KON + s][k] = st[s].kon[k];
            S[S_TEX + s][k] = 255;
            S[S_RAS + s][k] = R.ras[st[s].rswap[k]];
        }
    }

    if (ztest) z = (int)(AT(T.z) * SGL_ZSCALE);
    if (!flat && !depth_only)
        for (k = 0; k < 4; k++) col[k] = (int)(AT(T.c[k]) * 65536.0f);
    iw = AT(T.iw);
    w = affine ? T.w : 1.0f / iw;
    for (k = 0; k < 2; k++)
        if (R.use_tc[k]) { uw[k] = AT(T.uw[k]); vw[k] = AT(T.vw[k]); }
    for (s = 0; s < ns; s++) {
        if (!st[s].pix) continue;
        U[s] = f2i(uw[st[s].tc] * w * st[s].tws);
        V[s] = f2i(vw[st[s].tc] * w * st[s].ths);
    }
    if (fog_on) { fw = AT(T.fw); fog = f2i(fw * w * 16777216.0f); }

    while (n > 0) {
        int len = (affine || n < CHUNK) ? n : CHUNK;
        if (affine) {
            for (s = 0; s < ns; s++) { dU[s] = T.dU[s]; dV[s] = T.dV[s]; }
            dfog = T.dfog;
        } else {
            float fl = (float)len;
            iw += T.iw.dx * fl;
            w = 1.0f / iw;
            for (k = 0; k < 2; k++)
                if (R.use_tc[k]) { uw[k] += T.uw[k].dx * fl; vw[k] += T.vw[k].dx * fl; }
            for (s = 0; s < ns; s++) {
                if (!st[s].pix) continue;
                nU[s] = f2i(uw[st[s].tc] * w * st[s].tws);
                nV[s] = f2i(vw[st[s].tc] * w * st[s].ths);
                if (len == CHUNK) { dU[s] = (nU[s] - U[s]) >> 4; dV[s] = (nV[s] - V[s]) >> 4; }
                else { dU[s] = (nU[s] - U[s]) / len; dV[s] = (nV[s] - V[s]) / len; }
            }
            if (fog_on) {
                fw += T.fw.dx * fl;
                nfog = f2i(fw * w * 16777216.0f);
                dfog = (nfog - fog) / len;
            }
        }

        for (; len > 0; len--, n--, x++) {
            int o[4];

            if (ztest) {
                int zb = (int)zp[x];
                if (!(zfunc == 3 ? z <= zb : cmp(zfunc, z, zb))) { zfail++; goto next; }
            }
            if (depth_only) { zp[x] = (uint32_t)z; goto next; }

            for (s = 0; s < ns; s++) {
                const Stage* t = &st[s];
                uint32_t p;
                if (!t->pix) continue;
                p = (T.filt >> s) & 1 ? bilinear(t->pix, t->tw, t->th, t->ws, t->wt, U[s], V[s])
                           : t->pix[wrap(V[s] >> 16, t->th, t->wt) * t->tw + wrap(U[s] >> 16, t->tw, t->ws)];
                if (t->tident) {
                    S[S_TEX + s][0] = p & 255; S[S_TEX + s][1] = (p >> 8) & 255;
                    S[S_TEX + s][2] = (p >> 16) & 255; S[S_TEX + s][3] = p >> 24;
                } else {
                    int q[4] = { (int)(p & 255), (int)((p >> 8) & 255), (int)((p >> 16) & 255), (int)(p >> 24) };
                    for (k = 0; k < 4; k++) S[S_TEX + s][k] = q[t->tswap[k]];
                }
            }
            if (!flat) {
                for (k = 0; k < 4; k++) S[S_RASU][k] = clamp8(col[k] >> 16);
                for (s = 0; s < ns; s++)
                    if (!st[s].rident)
                        for (k = 0; k < 4; k++) S[S_RAS + s][k] = S[S_RASU][st[s].rswap[k]];
            }

            memcpy(S, reg0, sizeof(reg0));
            for (s = 0; s < ns; s++) tev(&st[s], S);

            if (atest) {
                int p0 = cmp(acomp0, S[S_PREV][3], aref0), p1 = cmp(acomp1, S[S_PREV][3], aref1);
                int pass = aop == 0 ? (p0 && p1) : aop == 1 ? (p0 || p1) : aop == 2 ? (p0 != p1) : (p0 == p1);
                if (!pass) goto next;
            }
            if (zwrite) zp[x] = (uint32_t)z;

            for (k = 0; k < 4; k++) o[k] = clamp8(S[S_PREV][k]);
            if (fog_on) {
                int f = fog >> 16;
                f = f < 0 ? 0 : f > 256 ? 256 : f;
                for (k = 0; k < 3; k++) o[k] += ((fogc[k] - o[k]) * f) >> 8;
            }

            if (bmode != B_NONE || !cmask_rgb || !cmask_a) {
                uint32_t dpx = cp[x];
                int d[4] = { (int)(dpx & 255), (int)((dpx >> 8) & 255), (int)((dpx >> 16) & 255), (int)(dpx >> 24) };
                if (bmode == B_ALPHA) {
                    int sa = o[3] + (o[3] >> 7);
                    for (k = 0; k < 4; k++) o[k] = d[k] + (((o[k] - d[k]) * sa) >> 8);
                } else if (bmode == B_GENERIC) {
                    int sf[4], df[4];
                    bfactor(bsrc, o, d, sf);
                    bfactor(bdst, o, d, df);
                    for (k = 0; k < 4; k++) {
                        int sv = o[k] * sf[k], dv = d[k] * df[k];
                        o[k] = clamp8((bsub ? dv - sv : sv + dv) >> 8);
                    }
                }
                if (!cmask_rgb) { o[0] = d[0]; o[1] = d[1]; o[2] = d[2]; }
                if (!cmask_a) o[3] = d[3];
            }
            cp[x] = (uint32_t)o[0] | (uint32_t)o[1] << 8 | (uint32_t)o[2] << 16 | (uint32_t)o[3] << 24;
        next:
            z += dz;
            if (!flat) for (k = 0; k < 4; k++) col[k] += dc[k];
            for (s = 0; s < ns; s++) { U[s] += dU[s]; V[s] += dV[s]; }
            fog += dfog;
        }

        if (!affine) {
            for (s = 0; s < ns; s++) { U[s] = nU[s]; V[s] = nV[s]; }
            fog = nfog;
        }
    }
    tl_zfail += (unsigned)zfail;
}

/* ---- fast path ----
 * fast_compile runs the TEV stages symbolically; when every channel comes
 * out as base + texel * mul (times the raster colour), the spans take
 * span_fast and never interpret a stage. Products round a little differently
 * from the interpreter: a channel can differ by one or two steps of 255. */

/* c0 + ((X * c1) >> 8), X the product (or, sum set, the sum) of the named
 * stages' texels (x: a bit per stage) read at component comp. When r, that
 * is times raster component rcomp, plus k; k is 0 without r. x2 adds stage
 * x2's texel at component comp2 times c2, outside the raster colour. */
typedef struct { int c0, c1, k, c2; u8 x, comp, r, rcomp, sum, x2, comp2; } Val;

static Val v_k(int k) { Val v; memset(&v, 0, sizeof(v)); v.c0 = k; return v; }
static int v_is_const(const Val* v) { return !v->x && !v->r && !v->x2; }

static int v_scale(Val* v, int k)
{
    if (k < -1023 || k > 1023) return 0;
    k = k >= 0 ? k + (k >> 7) : -(-k + (-k >> 7));
    v->c0 = (v->c0 * k) >> 8;
    v->c1 = (v->c1 * k) >> 8;
    v->k = (v->k * k) >> 8;
    v->c2 = (v->c2 * k) >> 8;
    return 1;
}

static int v_mul(Val a, Val b, Val* out)
{
    if (a.r && b.r) return 0;
    if (a.x2 || b.x2) {
        Val o = a.x2 ? a : b, k = a.x2 ? b : a;
        if (!v_is_const(&k) || !v_scale(&o, k.c0)) return 0;
        *out = o;
        return 1;
    }
    if (!a.x || !b.x) {
        Val k = a.x ? b : a, o = a.x ? a : b;
        if (k.k || !v_scale(&o, k.c0)) return 0;
        if (k.r) { o.r = 1; o.rcomp = k.rcomp; }
        *out = o;
        return 1;
    }
    /* two texels: only as a product of alphas */
    if (a.comp != 3 || b.comp != 3 || a.c0 || b.c0 || (a.x & b.x) || a.k || b.k || a.sum || b.sum) return 0;
    a.x |= b.x;
    a.c1 = (a.c1 * b.c1) >> 8;
    if (b.r) { a.r = 1; a.rcomp = b.rcomp; }
    *out = a;
    return 1;
}

static int v_add(Val a, Val b, int sign, Val* out)
{
    if (v_is_const(&b)) {
        if (a.r) a.k += sign * b.c0;
        else a.c0 += sign * b.c0;
        *out = a;
        return 1;
    }
    if (v_is_const(&a)) {
        if (b.x2 && sign < 0) return 0;
        b.c0 *= sign; b.c1 *= sign; b.k *= sign;
        if (b.r) b.k += a.c0;
        else b.c0 += a.c0;
        *out = b;
        return 1;
    }
    /* a second texture's colour over a first one's times the raster colour */
    if (sign > 0 && a.r != b.r && a.x && b.x && !(a.x & b.x) && !a.x2 && !b.x2) {
        Val p = a.r ? b : a, o = a.r ? a : b;
        if ((p.x & (p.x - 1)) || p.sum || p.comp == 3) return 0;
        o.x2 = p.x; o.c2 = p.c1; o.comp2 = p.comp;
        o.k += p.c0;
        *out = o;
        return 1;
    }
    if (a.r != b.r || (a.r && a.rcomp != b.rcomp)) return 0;
    if (a.x2 || b.x2) return 0;
    /* two different texels' alphas with one multiplier: their sum */
    if (sign > 0 && a.x && b.x && !(a.x & b.x) && !(a.x & (a.x - 1)) && !(b.x & (b.x - 1)) &&
        a.comp == 3 && b.comp == 3 && a.c1 == b.c1) {
        a.x |= b.x;
        a.sum = 1;
        a.c0 += b.c0;
        a.k += b.k;
        *out = a;
        return 1;
    }
    if (a.x != b.x || (a.x && a.comp != b.comp) || a.sum != b.sum) return 0;
    a.c0 += sign * b.c0;
    a.c1 += sign * b.c1;
    a.k += sign * b.k;
    *out = a;
    return 1;
}

/* the least and greatest the value can be */
static void v_range(const Val* v, int* lo, int* hi)
{
    const int end = v->c0 + (((v->sum ? 510 : 255) * v->c1) >> 8);
    *lo = v->c0 < end ? v->c0 : end;
    *hi = v->c0 < end ? end : v->c0;
    if (v->r) {
        if (*lo > 0) *lo = 0;
        if (*hi < 0) *hi = 0;
        *lo += v->k; *hi += v->k;
    }
    if (v->x2) {
        const int t = (255 * v->c2) >> 8;
        if (t < 0) *lo += t;
        else *hi += t;
    }
}

/* id: a GX_CC_* number; ch 3 with the alpha-reading ids serves alpha inputs */
static int v_input(Val regs[4][4], int s, int id, int ch, Val* out)
{
    const Stage* st = &R.st[s];
    switch (id) {
    case 0: case 2: case 4: case 6: *out = regs[id >> 1][ch]; return 1;
    case 1: case 3: case 5: case 7: *out = regs[id >> 1][3]; return 1;
    case 8: case 9:
        if (!st->pix) { *out = v_k(255); return 1; }
        *out = v_k(0);
        out->c1 = 256; out->x = (u8)(1 << s); out->comp = st->tswap[id == 9 ? 3 : ch];
        return 1;
    case 10: case 11:
        *out = v_k(255);
        out->r = 1; out->rcomp = st->rswap[id == 11 ? 3 : ch];
        return 1;
    case 12: *out = v_k(255); return 1;
    case 13: *out = v_k(128); return 1;
    case 14: *out = v_k(st->kon[ch]); return 1;
    default: *out = v_k(0); return 1;
    }
}

static int v_stage(const SglDraw* d, Val regs[4][4], int s)
{
    static const u8 alpha_id[8] = { 1, 3, 5, 7, 9, 11, 14, 15 };
    const SglStage* in = &d->st[s];
    Val res[4];
    int ch, k;
    if (in->cbias || in->cscale || in->abias || in->ascale) return 0;
    for (ch = 0; ch < 4; ch++) {
        Val v[4], t, x;
        int sub = ch == 3 ? in->aop == 1 : in->cop == 1, lo, hi;
        for (k = 0; k < 4; k++) {
            int id = ch == 3 ? alpha_id[in->ain[k] & 7] : (in->cin[k] > 15 ? 15 : in->cin[k]);
            if (!v_input(regs, s, id, ch, &v[k])) return 0;
        }
        /* d +- (a + (b - a) * c) */
        if (!v_add(v[1], v[0], -1, &t) || !v_mul(t, v[2], &t) || !v_add(v[0], t, 1, &x)) return 0;
        if (!v_add(v[3], x, sub ? -1 : 1, &res[ch])) return 0;
        /* a stage clamps what it writes: only the frame's value, clamped at
         * the pixel anyway, may leave 0..255 */
        v_range(&res[ch], &lo, &hi);
        if ((lo < 0 || hi > 255) && !(s == R.ns - 1 && (ch == 3 ? in->aout : in->cout) == 0)) return 0;
    }
    for (ch = 0; ch < 3; ch++) regs[in->cout & 3][ch] = res[ch];
    regs[in->aout & 3][3] = res[3];
    return 1;
}

static void fast_compile(const SglDraw* d)
{
    Val regs[4][4];
    const Val* f = regs[0];
    int s, k, used, zmode, in_range = 1, colour_in_range = 1, post = 0;

    R.f.on = R.f.hot = 0;
    if (sgl_no_fast || R.depth_only || !R.cmask_rgb || R.bmode == B_GENERIC) return;
    if (R.ztest && R.zfunc != 1 && R.zfunc != 3) return;
    for (s = 0; s < 4; s++)
        for (k = 0; k < 4; k++) regs[s][k] = v_k(d->reg[s][k]);
    for (s = 0; s < R.ns; s++)
        if (!v_stage(d, regs, s)) return;

    /* the three colour channels must read the same things */
    for (k = 1; k < 3; k++)
        if (f[k].x != f[0].x || f[k].r != f[0].r || f[k].x2 != f[0].x2) return;
    if (f[0].x & (f[0].x - 1)) return;
    if (f[3].x2) return;
    for (k = 0; k < 3; k++) {
        if (f[0].x2 && f[k].comp2 != k) return;
        R.f.cm2[k] = f[k].c2;
    }
    R.f.calpha = f[0].x && f[0].comp == 3;
    R.f.crasa = f[0].r && f[0].rcomp == 3;
    R.f.tperm = R.f.rperm = 0;
    for (k = 0; k < 3; k++) {
        if (f[0].x && f[k].comp != (R.f.calpha ? 3 : k)) R.f.tperm = 1;
        if (f[0].r && f[k].rcomp != (R.f.crasa ? 3 : k)) R.f.rperm = 1;
        R.f.cb[k] = f[k].c0;
        R.f.cm[k] = f[0].x ? f[k].c1 : 0;
        R.f.ck[k] = f[k].k;
    }
    if (f[3].x && f[3].comp != 3) R.f.tperm = 1;
    if (f[3].r && f[3].rcomp != 3) R.f.rperm = 1;
    /* permuted, the texel and the raster colour read as plain RGB and alpha */
    if (R.f.tperm) R.f.calpha = 0;
    if (R.f.rperm) R.f.crasa = 0;
    for (k = 0; k < 4; k++) {
        R.f.tsh[k] = 8 * (f[k].x ? f[k].comp : k);
        R.f.rc[k] = f[k].r ? f[k].rcomp : k;
    }
    R.f.cras = f[0].r;
    R.f.aras = f[3].r;
    R.f.ab = f[3].c0;
    R.f.am = f[3].x ? f[3].c1 : 0;
    R.f.ak = f[3].k;
    R.f.asum = f[3].sum;

    used = f[0].x | f[3].x | f[0].x2;
    R.f.nu = 0;
    R.f.cu = R.f.c2u = -1;
    R.f.au[0] = R.f.au[1] = -1;
    for (s = 0; s < 3; s++) {
        if (!(used & (1 << s))) continue;
        if (R.f.nu == 2) return;
        if (f[0].x & (1 << s)) R.f.cu = R.f.nu;
        if (f[0].x2 & (1 << s)) R.f.c2u = R.f.nu;
        if (f[3].x & (1 << s)) R.f.au[R.f.au[0] < 0 ? 0 : 1] = R.f.nu;
        R.f.us[R.f.nu++] = s;
    }
    zmode = !R.ztest ? 0 : R.zwrite ? 2 : 1;
    R.f.variant = zmode * 2 + (R.bmode == B_ALPHA);
    for (k = 0; k < 4; k++) {
        int lo, hi;
        v_range(&f[k], &lo, &hi);
        if (lo < 0 || hi > 255) { in_range = 0; if (k < 3) colour_in_range = 0; }
        if (f[k].k) post = 1;
    }
    /* fog in the constants moves the pixel's clamp after the fog: the same
     * only while the colour cannot leave 0..255 */
    R.f.fogpost = R.fog && (!colour_in_range || R.f.c2u >= 0);
    R.f.fold = !sgl_exact;
    R.f.on = 1;

    {
        const Stage* st = R.f.nu == 1 ? &R.st[R.f.us[0]] : NULL;
        int cut = !R.atest ? 0 : (R.acomp0 == 7 && R.aop == 0 && (R.acomp1 == 6 || R.acomp1 == 4)) ? 1 : -1;
        /* the hot loop has no clamp and no constant after the raster colour */
        R.f.why = (!R.f.fold || !in_range || post) | (R.f.nu != 1) << 1 | (R.f.calpha != 0) << 2 | (R.f.au[1] >= 0) << 3 |
                  (R.cmask_a != 0) << 4 | (st && (st->ws == W_MOD || st->wt == W_MOD)) << 5 | (cut < 0) << 6;
        /* only the hot path permutes */
        if ((R.f.tperm || R.f.rperm) && R.f.why) { R.f.on = 0; return; }
        if (!R.f.why) {
            int ax, general = st->ws != W_MASK || st->wt != W_MASK;
            R.f.hpix = st->pix;
            R.f.htw = st->tw;
            R.f.hum = st->tw - 1; R.f.hvm = st->th - 1;
            for (R.f.hshift = 0; (1 << R.f.hshift) < st->tw; R.f.hshift++) {}
            for (ax = 0; ax < 2; ax++) {
                int n = ax ? st->th : st->tw, mode = ax ? st->wt : st->ws, sh;
                for (sh = 0; (1 << sh) < n; sh++) {}
                R.f.hw[ax].lo = mode == W_CLAMP ? 0 : -0x40000000;
                R.f.hw[ax].hi = mode == W_CLAMP ? n - 1 : 0x40000000;
                R.f.hw[ax].am = mode == W_CLAMP ? -1 : mode == W_MIRROR ? 2 * n - 1 : n - 1;
                R.f.hw[ax].xm = mode == W_MIRROR ? 2 * n - 1 : 0;
                R.f.hw[ax].sh = sh;
            }
            R.f.hstage = R.f.us[0];
            R.f.htws = st->tws; R.f.hths = st->ths;
            R.f.haref = R.acomp1 == 4 ? R.aref1 + 1 : R.aref1;
            R.f.hot = 1;
            R.f.hz = zmode; R.f.hzle = R.zfunc == 3; R.f.hblend = R.bmode == B_ALPHA;
            R.f.hcut = cut; R.f.hgen = general;
        }
    }
}

/* ZMODE: 0 no depth test, 1 test, 2 test and write. BLEND: 0 none, 1 source
 * alpha. NU (texture units), RASV (raster colour varies across the span),
 * FOG and ATEST: -1 reads the draw's setting per pixel. All are constants at
 * each call, so each combination compiles apart with the rest pruned.
 * FOLD: the raster colour and the fog are taken once per chunk of pixels, at
 * its middle: gouraud colour and fog become steps of up to CHUNK pixels
 * (PC_SOFT_EXACT=1 keeps them per pixel). */
static inline __attribute__((always_inline)) void span_fast_core(int y, int xs, int xe, const int ZMODE, const int BLEND,
                                                                 const int NU, const int RASV, const int FOG, const int ATEST,
                                                                 const int FOLD)
{
    const SglTarget* tg = R.tg;
    uint32_t* const cp = tg->row0 + y * tg->stride;
    uint32_t* const zp = ZMODE ? tg->depth + y * tg->w : NULL;
    const int nu = NU >= 0 ? NU : R.f.nu, cu = R.f.cu, calpha = R.f.calpha;
    const int c2u = NU == 1 ? -1 : R.f.c2u, cm2[3] = { R.f.cm2[0], R.f.cm2[1], R.f.cm2[2] };
    const int au0 = R.f.au[0], au1 = NU == 1 ? -1 : R.f.au[1], asum = R.f.asum;
    const int ck[3] = { R.f.ck[0], R.f.ck[1], R.f.ck[2] }, ak = R.f.ak;
    const int zle = R.zfunc == 3, flat = T.flat, affine = T.affine, dz = T.dz;
    const int atest = ATEST >= 0 ? ATEST : R.atest, keep_a = !R.cmask_a;
    const int fog_on = FOLD ? 0 : (FOG >= 0 ? FOG : R.fog), fog_c = FOLD && R.fog;
    const int fog_post = NU < 0 && FOLD && R.f.fogpost;
    int fg = 256, fa[3] = { 0, 0, 0 };
    const int acomp0 = R.acomp0, aref0 = R.aref0, aop = R.aop, acomp1 = R.acomp1, aref1 = R.aref1;
    const int vary_c = R.f.cras && !flat, vary_a = R.f.aras && !flat, crasa = R.f.crasa;
    const int cras = !FOLD && RASV != 0 && vary_c, aras = !FOLD && RASV != 0 && vary_a;
    const int rasv = FOLD ? 0 : (RASV >= 0 ? RASV : (cras || aras));
    const int need_fold = FOLD && (vary_c || vary_a || fog_c), colv = rasv || (FOLD && (vary_c || vary_a));
    const int fogc[3] = { R.fogc[0], R.fogc[1], R.fogc[2] };
    const int dc[4] = { T.dc[0], T.dc[1], T.dc[2], T.dc[3] };
    const uint32_t* pix[2] = { NULL, NULL };
    int tw[2] = { 1, 1 }, th[2] = { 1, 1 }, ws[2] = { 0, 0 }, wt[2] = { 0, 0 }, tc[2] = { 0, 0 }, mk[2] = { 0, 0 }, lin[2] = { 0, 0 };
    float tws[2] = { 0, 0 }, ths[2] = { 0, 0 };
    int cb[3], cm[3], ab = R.f.ab, am = R.f.am, cb0[3], cm0[3], ab0, am0;
    float px = (float)xs + 0.5f - T.x0, py = (float)y + 0.5f - T.y0;
    int n = xe - xs, x = xs, u, k, zfail = 0;
    int z = 0, col[4] = { 0, 0, 0, 0 }, fog = 0, dfog = 0, nfog = 0;
    int U[2] = { 0, 0 }, V[2] = { 0, 0 }, dU[2] = { 0, 0 }, dV[2] = { 0, 0 }, nU[2] = { 0, 0 }, nV[2] = { 0, 0 };
    float iw, w, uw[2] = { 0, 0 }, vw[2] = { 0, 0 }, fw = 0;

    tl_px += (unsigned)n;
    for (k = 0; k < 3; k++) { cb[k] = R.f.cb[k]; cm[k] = R.f.cm[k]; }
    if (flat) {
        /* one raster colour for the triangle: part of the constants */
        if (R.f.cras)
            for (k = 0; k < 3; k++) {
                int r = R.ras[crasa ? 3 : k];
                r += r >> 7;
                cb[k] = ((cb[k] * r) >> 8) + ck[k];
                cm[k] = (cm[k] * r) >> 8;
            }
        if (R.f.aras) {
            int r = R.ras[3] + (R.ras[3] >> 7);
            ab = ((ab * r) >> 8) + ak;
            am = (am * r) >> 8;
        }
    }
    for (k = 0; k < 3; k++) { cb0[k] = cb[k]; cm0[k] = cm[k]; }
    ab0 = ab; am0 = am;
    for (u = 0; u < nu; u++) {
        const Stage* st = &R.st[R.f.us[u]];
        pix[u] = st->pix; tw[u] = st->tw; th[u] = st->th; ws[u] = st->ws; wt[u] = st->wt;
        tc[u] = st->tc; tws[u] = st->tws; ths[u] = st->ths;
        mk[u] = st->ws == W_MASK && st->wt == W_MASK;
        lin[u] = (T.filt >> R.f.us[u]) & 1;
    }

    if (ZMODE) z = (int)(AT(T.z) * SGL_ZSCALE);
    if (colv)
        for (k = 0; k < 4; k++) col[k] = (int)(AT(T.c[k]) * 65536.0f);
    iw = AT(T.iw);
    w = affine ? T.w : 1.0f / iw;
    for (k = 0; k < 2; k++)
        if (R.use_tc[k]) { uw[k] = AT(T.uw[k]); vw[k] = AT(T.vw[k]); }
    for (u = 0; u < nu; u++) {
        U[u] = f2i(uw[tc[u]] * w * tws[u]);
        V[u] = f2i(vw[tc[u]] * w * ths[u]);
    }
    if (fog_on || fog_c) { fw = AT(T.fw); fog = f2i(fw * w * 16777216.0f); }

    while (n > 0) {
        int len = ((affine && !need_fold) || n < CHUNK) ? n : CHUNK;
        const int clen = len;
        if (affine) {
            for (u = 0; u < nu; u++) { dU[u] = T.dU[R.f.us[u]]; dV[u] = T.dV[R.f.us[u]]; }
            dfog = T.dfog;
        } else {
            float fl = (float)len;
            iw += T.iw.dx * fl;
            w = 1.0f / iw;
            for (k = 0; k < 2; k++)
                if (R.use_tc[k]) { uw[k] += T.uw[k].dx * fl; vw[k] += T.vw[k].dx * fl; }
            for (u = 0; u < nu; u++) {
                nU[u] = f2i(uw[tc[u]] * w * tws[u]);
                nV[u] = f2i(vw[tc[u]] * w * ths[u]);
                if (len == CHUNK) { dU[u] = (nU[u] - U[u]) >> 4; dV[u] = (nV[u] - V[u]) >> 4; }
                else { dU[u] = (nU[u] - U[u]) / len; dV[u] = (nV[u] - V[u]) / len; }
            }
            if (fog_on || fog_c) {
                fw += T.fw.dx * fl;
                nfog = f2i(fw * w * 16777216.0f);
                dfog = (nfog - fog) / len;
            }
        }
        if (need_fold) {
            const int h = len >> 1;
            ab = ab0; am = am0;
            for (k = 0; k < 3; k++) { cb[k] = cb0[k]; cm[k] = cm0[k]; }
            if (vary_c)
                for (k = 0; k < 3; k++) {
                    int c = crasa ? 3 : k, r = clamp8((col[c] + dc[c] * h) >> 16);
                    r += r >> 7;
                    cb[k] = ((cb[k] * r) >> 8) + ck[k];
                    cm[k] = (cm[k] * r) >> 8;
                }
            if (vary_a) {
                int r = clamp8((col[3] + dc[3] * h) >> 16);
                r += r >> 7;
                ab = ((ab * r) >> 8) + ak;
                am = (am * r) >> 8;
            }
            if (fog_c) {
                int f = (fog + dfog * h) >> 16, g;
                f = f < 0 ? 0 : f > 256 ? 256 : f;
                g = 256 - f;
                if (fog_post) {
                    fg = g;
                    for (k = 0; k < 3; k++) fa[k] = (fogc[k] * f) >> 8;
                } else {
                    for (k = 0; k < 3; k++) {
                        cb[k] = (cb[k] * g + fogc[k] * f) >> 8;
                        cm[k] = (cm[k] * g) >> 8;
                    }
                }
            }
        }

        for (; len > 0; len--, n--, x++) {
            uint32_t t[2] = { 0, 0 };
            int o0, o1, o2, a;

            if (ZMODE) {
                int zb = (int)zp[x];
                if (zle ? z > zb : z >= zb) { zfail++; goto next; }
            }
            for (u = 0; u < nu; u++)
                t[u] = lin[u] ? bilinear(pix[u], tw[u], th[u], ws[u], wt[u], U[u], V[u])
                     : mk[u] ? pix[u][((V[u] >> 16) & (th[u] - 1)) * tw[u] + ((U[u] >> 16) & (tw[u] - 1))]
                             : pix[u][wrap(V[u] >> 16, th[u], wt[u]) * tw[u] + wrap(U[u] >> 16, tw[u], ws[u])];

            if (cu < 0) {
                o0 = cb[0]; o1 = cb[1]; o2 = cb[2];
            } else if (calpha) {
                int v = (int)(t[cu] >> 24);
                o0 = cb[0] + ((v * cm[0]) >> 8);
                o1 = cb[1] + ((v * cm[1]) >> 8);
                o2 = cb[2] + ((v * cm[2]) >> 8);
            } else {
                uint32_t p = t[cu];
                o0 = cb[0] + (((int)(p & 255) * cm[0]) >> 8);
                o1 = cb[1] + (((int)((p >> 8) & 255) * cm[1]) >> 8);
                o2 = cb[2] + (((int)((p >> 16) & 255) * cm[2]) >> 8);
            }
            if (au0 < 0) {
                a = ab;
            } else {
                int ta = (int)(t[au0] >> 24);
                if (au1 >= 0) {
                    int tb = (int)(t[au1] >> 24);
                    ta = asum ? ta + tb : (ta * (tb + (tb >> 7))) >> 8;
                }
                a = ab + ((ta * am) >> 8);
            }
            if (rasv) {
                int r3 = clamp8(col[3] >> 16);
                r3 += r3 >> 7;
                if (cras) {
                    int r0 = r3, r1 = r3, r2 = r3;
                    if (!crasa) {
                        r0 = clamp8(col[0] >> 16); r0 += r0 >> 7;
                        r1 = clamp8(col[1] >> 16); r1 += r1 >> 7;
                        r2 = clamp8(col[2] >> 16); r2 += r2 >> 7;
                    }
                    o0 = ((o0 * r0) >> 8) + ck[0]; o1 = ((o1 * r1) >> 8) + ck[1]; o2 = ((o2 * r2) >> 8) + ck[2];
                }
                if (aras) a = ((a * r3) >> 8) + ak;
            }
            if (c2u >= 0) {
                const uint32_t p2 = t[c2u];
                o0 += ((int)(p2 & 255) * cm2[0]) >> 8;
                o1 += ((int)((p2 >> 8) & 255) * cm2[1]) >> 8;
                o2 += ((int)((p2 >> 16) & 255) * cm2[2]) >> 8;
            }
            o0 = clamp8(o0); o1 = clamp8(o1); o2 = clamp8(o2); a = clamp8(a);

            if (atest) {
                int p1 = cmp(acomp1, a, aref1), pass = p1;
                if (!(acomp0 == 7 && aop == 0)) {
                    int p0 = cmp(acomp0, a, aref0);
                    pass = aop == 0 ? (p0 && p1) : aop == 1 ? (p0 || p1) : aop == 2 ? (p0 != p1) : (p0 == p1);
                }
                if (!pass) goto next;
            }
            if (ZMODE == 2) zp[x] = (uint32_t)z;

            if (fog_post) {
                o0 = ((o0 * fg) >> 8) + fa[0];
                o1 = ((o1 * fg) >> 8) + fa[1];
                o2 = ((o2 * fg) >> 8) + fa[2];
            }
            if (fog_on) {
                int f = fog >> 16;
                f = f < 0 ? 0 : f > 256 ? 256 : f;
                o0 += ((fogc[0] - o0) * f) >> 8;
                o1 += ((fogc[1] - o1) * f) >> 8;
                o2 += ((fogc[2] - o2) * f) >> 8;
            }

            if (BLEND) {
                uint32_t dpx = cp[x];
                int d0 = (int)(dpx & 255), d1 = (int)((dpx >> 8) & 255), d2 = (int)((dpx >> 16) & 255), d3 = (int)(dpx >> 24);
                int sa = a + (a >> 7);
                o0 = d0 + (((o0 - d0) * sa) >> 8);
                o1 = d1 + (((o1 - d1) * sa) >> 8);
                o2 = d2 + (((o2 - d2) * sa) >> 8);
                a = keep_a ? d3 : d3 + (((a - d3) * sa) >> 8);
                cp[x] = (uint32_t)o0 | (uint32_t)o1 << 8 | (uint32_t)o2 << 16 | (uint32_t)a << 24;
            } else if (keep_a) {
                cp[x] = (cp[x] & 0xFF000000u) | (uint32_t)o0 | (uint32_t)o1 << 8 | (uint32_t)o2 << 16;
            } else {
                cp[x] = (uint32_t)o0 | (uint32_t)o1 << 8 | (uint32_t)o2 << 16 | (uint32_t)a << 24;
            }
        next:
            z += dz;
            if (rasv) for (k = 0; k < 4; k++) col[k] += dc[k];
            for (u = 0; u < nu; u++) { U[u] += dU[u]; V[u] += dV[u]; }
            fog += dfog;
        }

        if (FOLD && colv)
            for (k = 0; k < 4; k++) col[k] += dc[k] * clen;
        if (!affine) {
            for (u = 0; u < nu; u++) { U[u] = nU[u]; V[u] = nV[u]; }
            fog = nfog;
        }
    }
    tl_zfail += (unsigned)zfail;
}

/* folded, one texture: by alpha test */
#define TIGHT(Z, B) \
    case ((Z) * 2 + (B)) * 2 + 0: span_fast_core(y, xs, xe, Z, B, 1, 0, 0, 0, 1); return; \
    case ((Z) * 2 + (B)) * 2 + 1: span_fast_core(y, xs, xe, Z, B, 1, 0, 0, 1, 1); return;
#define LOOSE(Z, B, FOLD) \
    case (Z) * 2 + (B): span_fast_core(y, xs, xe, Z, B, -1, FOLD ? 0 : -1, FOLD ? 0 : -1, -1, FOLD); return;

/* fast_compile's result, kept by everything it reads */
static void compile_cached(const SglDraw* d)
{
    typedef struct {
        int ns, reg[4][4], state[17];
        SglStage st[3];
        const uint32_t* pix[3];
        int dim[3][4];
    } Key;
    static __thread struct { unsigned hash; int used; Key key; __typeof__(R.f) f; } memo[128];
    __typeof__(&memo[0]) e;
    Key k;
    const unsigned* w = (const unsigned*)&k;
    unsigned h = 0, i;
    int s;

    memset(&k, 0, sizeof(k));
    k.ns = R.ns;
    memcpy(k.reg, d->reg, sizeof(k.reg));
    {
        const int state[17] = { R.depth_only, R.cmask_rgb, R.cmask_a, R.bmode, R.ztest, R.zfunc, R.zwrite, R.atest,
                                R.acomp0, R.aref0, R.aop, R.acomp1, R.aref1, R.fog, sgl_no_fast, sgl_exact, 0 };
        memcpy(k.state, state, sizeof(k.state));
    }
    for (s = 0; s < R.ns; s++) {
        const Stage* st = &R.st[s];
        k.st[s] = d->st[s];
        k.pix[s] = st->pix;
        if (st->pix) { k.dim[s][0] = st->tw; k.dim[s][1] = st->th; k.dim[s][2] = st->ws; k.dim[s][3] = st->wt; }
    }
    for (i = 0; i < sizeof(k) / sizeof(unsigned); i++) h = (h ^ w[i]) * 0x9E3779B1u;
    e = &memo[(h >> 16) & 127];
    if (e->used && e->hash == h && memcmp(&e->key, &k, sizeof(k)) == 0) {
        R.f = e->f;
        return;
    }
    fast_compile(d);
    e->used = 1;
    e->hash = h;
    e->key = k;
    e->f = R.f;
}

static void span_fast(int y, int xs, int xe)
{
    if (R.f.fold) {
        if (R.f.nu == 1 && !R.f.fogpost) {
            switch (R.f.variant * 2 + (R.atest != 0)) {
            TIGHT(0, 0) TIGHT(0, 1) TIGHT(1, 0) TIGHT(1, 1) TIGHT(2, 0) TIGHT(2, 1)
            }
        }
        switch (R.f.variant) {
        LOOSE(0, 0, 1) LOOSE(0, 1, 1) LOOSE(1, 0, 1) LOOSE(1, 1, 1) LOOSE(2, 0, 1) LOOSE(2, 1, 1)
        }
    }
    switch (R.f.variant) {
    LOOSE(0, 0, 0) LOOSE(0, 1, 0) LOOSE(1, 0, 0) LOOSE(1, 1, 0) LOOSE(2, 0, 0) LOOSE(2, 1, 0)
    }
}
#undef TIGHT
#undef LOOSE

/* ---- the hot path ----
 * The commonest draw: one texture, colour = base + texel RGB * mul, alpha =
 * base + texel alpha * mul, the frame's alpha kept. A triangle's rows are
 * walked in one call (rows_hot), and a run of pixels goes through short
 * stages, each a loop that fits the registers. */

#define HOT_RUN 32
#define STEADY 3.0f
#define RUN_MASK(n) (0xFFFFFFFFu >> (32 - (n)))

/* 65536 / n */
static const int rcp16[HOT_RUN + 1] = {
    0, 65536, 32768, 21845, 16384, 13107, 10922, 9362, 8192, 7281, 6553, 5957, 5461, 5041, 4681, 4369, 4096,
    3855, 3640, 3449, 3276, 3120, 2978, 2849, 2730, 2621, 2520, 2427, 2340, 2259, 2184, 2114, 2048,
};

static unsigned plain_px, linear_px;
/* census: the hot path's spans, runs, and runs the depth test emptied */
static unsigned hot_spans, hot_runs, hot_empty, hot_tris;

typedef struct { int cb0, cb1, cb2, cm0, cm1, cm2, ab, am; } Shade;
typedef struct {
    const uint32_t* pix;
    int U, V, dU, dV;
    int um, vm, tsh, tw;          /* both axes repeat a power of two */
    int pum, pux, pvm, pvx;       /* the run stays in one repeat or one side of a clamp */
} Gather;

/* Held scalar: gcc's NEON forms of these loops are no faster on this core,
 * and its vectorised gather moves every texel NEON to core to stack and back. */
#if defined(__GNUC__) && !defined(__clang__)
#define KERNEL static __attribute__((noinline, optimize("no-tree-vectorize")))
#else
#define KERNEL static __attribute__((noinline))
#endif

/* depth: bit i set where pixel i passes */
KERNEL unsigned z_lt(const uint32_t* restrict zp, int z, int dz, int n)
{
    unsigned m = 0;
    int i;
    for (i = 0; i < n; i++, z += dz) m |= (unsigned)(z < (int)zp[i]) << i;
    return m;
}

KERNEL unsigned z_le(const uint32_t* restrict zp, int z, int dz, int n)
{
    unsigned m = 0;
    int i;
    for (i = 0; i < n; i++, z += dz) m |= (unsigned)(z <= (int)zp[i]) << i;
    return m;
}

/* the same, writing the depth of what passes */
KERNEL unsigned zw_lt(uint32_t* restrict zp, int z, int dz, int n)
{
    unsigned m = 0;
    int i;
    for (i = 0; i < n; i++, z += dz) {
        const int zb = (int)zp[i], p = z < zb;
        zp[i] = (uint32_t)(p ? z : zb);
        m |= (unsigned)p << i;
    }
    return m;
}

KERNEL unsigned zw_le(uint32_t* restrict zp, int z, int dz, int n)
{
    unsigned m = 0;
    int i;
    for (i = 0; i < n; i++, z += dz) {
        const int zb = (int)zp[i], p = z <= zb;
        zp[i] = (uint32_t)(p ? z : zb);
        m |= (unsigned)p << i;
    }
    return m;
}

KERNEL void z_put(uint32_t* restrict zp, int z, int dz, unsigned m, int n)
{
    int i;
    for (i = 0; i < n; i++, z += dz)
        if ((m >> i) & 1) zp[i] = (uint32_t)z;
}

/* cutout: bit i set where texel i's alpha reaches aref */
KERNEL unsigned cut_ge(const uint32_t* restrict buf, int n, int ab, int am, int aref)
{
    unsigned m = 0;
    int i;
    for (i = 0; i < n; i++) m |= (unsigned)(ab + (((int)(buf[i] >> 24) * am) >> 8) >= aref) << i;
    return m;
}

/* cut_ge where the alpha is the texel's own: t is the least texel that passes */
KERNEL unsigned cut_raw(const uint32_t* restrict buf, int n, uint32_t t)
{
    unsigned m = 0;
    int i;
    for (i = 0; i < n; i++) m |= (unsigned)(buf[i] >= t) << i;
    return m;
}

#define PUT_ONE(BLEND) do { \
        const uint32_t p = buf[i], d = cp[i]; \
        int o0 = cb0 + (((int)(p & 255) * cm0) >> 8); \
        int o1 = cb1 + (((int)((p >> 8) & 255) * cm1) >> 8); \
        int o2 = cb2 + (((int)((p >> 16) & 255) * cm2) >> 8); \
        if (BLEND) { \
            const int a = ab + (((int)(p >> 24) * am) >> 8), sa = a + (a >> 7); \
            const int d0 = (int)(d & 255), d1 = (int)((d >> 8) & 255), d2 = (int)((d >> 16) & 255); \
            o0 = d0 + (((o0 - d0) * sa) >> 8); \
            o1 = d1 + (((o1 - d1) * sa) >> 8); \
            o2 = d2 + (((o2 - d2) * sa) >> 8); \
        } \
        cp[i] = (d & 0xFF000000u) | (uint32_t)o0 | (uint32_t)o1 << 8 | (uint32_t)o2 << 16; \
    } while (0)

/* shade the buffer's texels and write the pixels m keeps */
KERNEL void put_opaque(uint32_t* restrict cp, const uint32_t* restrict buf, int n, unsigned m, const Shade* s)
{
    const int cb0 = s->cb0, cb1 = s->cb1, cb2 = s->cb2, cm0 = s->cm0, cm1 = s->cm1, cm2 = s->cm2, ab = 0, am = 0;
    int i;
    (void)ab; (void)am;
    if (m == RUN_MASK(n)) {
        for (i = 0; i < n; i++) PUT_ONE(0);
    } else {
        for (i = 0; i < n; i++)
            if ((m >> i) & 1) PUT_ONE(0);
    }
}

KERNEL void put_blend(uint32_t* restrict cp, const uint32_t* restrict buf, int n, unsigned m, const Shade* s)
{
    const int cb0 = s->cb0, cb1 = s->cb1, cb2 = s->cb2, cm0 = s->cm0, cm1 = s->cm1, cm2 = s->cm2, ab = s->ab, am = s->am;
    int i;
    if (m == RUN_MASK(n)) {
        for (i = 0; i < n; i++) PUT_ONE(1);
    } else {
        for (i = 0; i < n; i++)
            if ((m >> i) & 1) PUT_ONE(1);
    }
}
#undef PUT_ONE


KERNEL void get_mask(uint32_t* restrict buf, const Gather* g, int n)
{
    const uint32_t* restrict pix = g->pix;
    const int um = g->um, vm = g->vm, tsh = g->tsh, dU = g->dU, dV = g->dV;
    int U = g->U, V = g->V, i;
    for (i = 0; i < n; i++, U += dU, V += dV) buf[i] = pix[(((V >> 16) & vm) << tsh) | ((U >> 16) & um)];
}

KERNEL void get_plain(uint32_t* restrict buf, const Gather* g, int n)
{
    const uint32_t* restrict pix = g->pix;
    const int pum = g->pum, pux = g->pux, pvm = g->pvm, pvx = g->pvx, tw = g->tw, dU = g->dU, dV = g->dV;
    int U = g->U, V = g->V, i;
    for (i = 0; i < n; i++, U += dU, V += dV) buf[i] = pix[(((V >> 16) & pvm) ^ pvx) * tw + (((U >> 16) & pum) ^ pux)];
}

/* filtered: each texel a blend of the four around it */
KERNEL void get_lin(uint32_t* restrict buf, const Gather* g, int n)
{
    const Stage* st = &R.st[R.f.hstage];
    const uint32_t* pix = st->pix;
    const int tw = st->tw, th = st->th, ws = st->ws, wt = st->wt, dU = g->dU, dV = g->dV;
    int U = g->U, V = g->V, i;
    for (i = 0; i < n; i++, U += dU, V += dV) buf[i] = bilinear(pix, tw, th, ws, wt, U, V);
}

/* the texels' components moved: component k from the bits at shift sh[k] */
KERNEL void permute(uint32_t* restrict buf, int n, const int* sh)
{
    const int s0 = sh[0], s1 = sh[1], s2 = sh[2], s3 = sh[3];
    int i;
    for (i = 0; i < n; i++) {
        const uint32_t p = buf[i];
        buf[i] = ((p >> s0) & 255) | ((p >> s1) & 255) << 8 | ((p >> s2) & 255) << 16 | ((p >> s3) & 255) << 24;
    }
}

/* any wrap: clamp to lo..hi, AND am, XOR xm when bit sh is set */
KERNEL void get_any(uint32_t* restrict buf, const Gather* g, int n)
{
    const uint32_t* restrict pix = g->pix;
    const int ulo = R.f.hw[0].lo, uhi = R.f.hw[0].hi, uam = R.f.hw[0].am, uxm = R.f.hw[0].xm, ush = R.f.hw[0].sh;
    const int vlo = R.f.hw[1].lo, vhi = R.f.hw[1].hi, vam = R.f.hw[1].am, vxm = R.f.hw[1].xm, vsh = R.f.hw[1].sh;
    const int tw = g->tw, dU = g->dU, dV = g->dV;
    int U = g->U, V = g->V, i;
    for (i = 0; i < n; i++, U += dU, V += dV) {
        int tx = U >> 16, ty = V >> 16;
        tx = tx < ulo ? ulo : tx > uhi ? uhi : tx;
        ty = ty < vlo ? vlo : ty > vhi ? vhi : ty;
        tx &= uam; ty &= vam;
        tx ^= (0 - ((tx >> ush) & 1)) & uxm;
        ty ^= (0 - ((ty >> vsh) & 1)) & vxm;
        buf[i] = pix[ty * tw + tx];
    }
}

/* One axis of a run whose texel columns go from a to b. When the whole run
 * sits in one repeat of the texture, or wholly inside or outside a clamp,
 * the wrap is (t & *m) ^ *x for every pixel: returns 1 with those, else 0. */
static inline int hot_axis(int a, int b, int lo, int hi, int xm, int sh, int* m, int* x)
{
    if (lo == 0) {
        if ((a | b) >= 0 && a <= hi && b <= hi) { *m = -1; *x = 0; return 1; }
        if (a < 0 && b < 0) { *m = 0; *x = 0; return 1; }
        if (a > hi && b > hi) { *m = 0; *x = hi; return 1; }
        return 0;
    }
    if ((a >> sh) != (b >> sh)) return 0;
    *m = (1 << sh) - 1;
    *x = (xm && ((a >> sh) & 1)) ? *m : 0;
    return 1;
}

static unsigned path_px[3], why_px[7], wrap_px[2];


/* ---- census (PC_SOFT_STATS): pixels per distinct pipeline setup ---- */

typedef struct {
    u8 ns, acomp0, aop, acomp1, fog, ztest, zfunc, zwrite, bmode, bsub, cmask, pad;
    u16 bsrc, bdst;
    struct {
        u8 cin[4], ain[4];
        u8 cop, aop, cbias, abias, cscale, ascale, cclamp, aclamp, cout, aout, tex, swap;
    } s[3];
} CenKey;

struct Cen {
    CenKey key;
    unsigned used, fast, draws, tris, px, px_affine, px_flat, zfail;
};

#define CEN_N 256
static struct Cen cen[CEN_N];

static struct Cen* census_find(const SglDraw* d)
{
    CenKey k;
    unsigned h = 0x811c9dc5u, i, s;
    memset(&k, 0, sizeof(k));
    k.ns = R.ns; k.acomp0 = R.acomp0; k.aop = R.aop; k.acomp1 = R.acomp1;
    k.fog = R.fog; k.ztest = R.ztest; k.zfunc = R.zfunc; k.zwrite = R.zwrite;
    k.bmode = R.bmode; k.bsub = R.bsub; k.cmask = R.cmask_rgb | R.cmask_a << 1;
    if (R.bmode == B_GENERIC) { k.bsrc = R.bsrc; k.bdst = R.bdst; }
    for (s = 0; s < (unsigned)R.ns; s++) {
        const SglStage* in = &d->st[s];
        for (i = 0; i < 4; i++) { k.s[s].cin[i] = in->cin[i] > 15 ? 15 : in->cin[i]; k.s[s].ain[i] = in->ain[i] > 7 ? 7 : in->ain[i]; }
        k.s[s].cop = in->cop; k.s[s].aop = in->aop; k.s[s].cbias = in->cbias; k.s[s].abias = in->abias;
        k.s[s].cscale = in->cscale; k.s[s].ascale = in->ascale;
        k.s[s].cclamp = in->cclamp != 0; k.s[s].aclamp = in->aclamp != 0;
        k.s[s].cout = in->cout; k.s[s].aout = in->aout;
        k.s[s].tex = R.st[s].pix != NULL;
        k.s[s].swap = !R.st[s].tident | !R.st[s].rident << 1;
    }
    for (i = 0; i < sizeof(k); i++) h = (h ^ ((const u8*)&k)[i]) * 0x01000193u;
    for (i = 0; i < CEN_N; i++) {
        struct Cen* c = &cen[(h + i) % CEN_N];
        if (!c->used) { c->used = 1; c->key = k; }
        if (memcmp(&c->key, &k, sizeof(k)) == 0) { c->draws++; c->fast = R.f.on; return c; }
    }
    return NULL;
}

/* a draw's pixels in one band; the caller holds sgl_stat_mu */
static void census_add(unsigned px, unsigned px_affine, unsigned px_flat, unsigned zfail)
{
    R.cen->zfail += zfail;
    R.cen->px += px;
    R.cen->px_affine += px_affine;
    R.cen->px_flat += px_flat;
    path_px[R.f.hot ? 0 : R.f.on ? 1 : 2] += px;
    if (R.f.hot) wrap_px[R.f.hgen] += px;
    else if (R.f.on) {
        int b;
        for (b = 0; b < 7; b++)
            if (R.f.why & (1 << b)) why_px[b] += px;
    }
}

static int census_cmp(const void* a, const void* b)
{
    const struct Cen* x = a;
    const struct Cen* y = b;
    return x->px < y->px ? 1 : x->px > y->px ? -1 : 0;
}

/* a share of pixel counts that overflow 32 bits when multiplied by 100 */
#define PCT(x, of) ((unsigned)((of) ? (double)(x) * 100.0 / (double)(of) : 0.0))

/* Prints the setups since the last report, most pixels first, and starts over. */
void sgl_census_report(unsigned frames)
{
    static const char* cn[16] = { "PREV", "APREV", "C0", "A0", "C1", "A1", "C2", "A2", "TEXC", "TEXA", "RASC", "RASA", "ONE", "HALF", "KONST", "0" };
    static const char* an[8] = { "APREV", "A0", "A1", "A2", "TEXA", "RASA", "KONST", "0" };
    static const char* fn[8] = { "never", "<", "==", "<=", ">", "!=", ">=", "always" };
    static const char* bn[3] = { "none", "alpha", "other" };
    unsigned total = 0, affine = 0, flat = 0, slow = 0, rows = 0, i, s;
    /* covered and depth-failed pixels by class: opaque, cutout, blended (all depth tested), no depth test */
    unsigned cls[4][2] = { { 0 } };
    if (!frames) return;
    qsort(cen, CEN_N, sizeof(cen[0]), census_cmp);
    for (i = 0; i < CEN_N; i++) {
        if (!cen[i].used) continue;
        rows++; total += cen[i].px; affine += cen[i].px_affine; flat += cen[i].px_flat;
        if (!cen[i].fast) slow += cen[i].px;
        s = !cen[i].key.ztest ? 3 : cen[i].key.bmode != B_NONE ? 2 : (cen[i].key.acomp0 != 7 || cen[i].key.acomp1 != 7) ? 1 : 0;
        cls[s][0] += cen[i].px; cls[s][1] += cen[i].zfail;
    }
    if (!total) total = 1;
    fprintf(stderr, "[census] %u frames, %u setups, per frame: %u px shaded, %u px failed depth; affine %u%%, flat colour %u%%, interpreted %u%%\n",
            frames, rows, total / frames, sgl_stat_zfail / frames, PCT(affine, total), PCT(flat, total),
            (unsigned)(slow * 100.0 / total));
    fprintf(stderr, "[census] paths: hot %u%% (%u%% of it in triangles stepped without perspective; %u%% clamp or mirror, %u%% of that in plain runs), fast %u%%, interpreted %u%% | fast not hot because: "
            "clamps %u%%, textures!=1 %u%%, colour from alpha %u%%, two alpha texels %u%%, alpha written %u%%, odd-size repeat %u%%, alpha test %u%%\n",
            PCT(path_px[0], total), PCT(linear_px, path_px[0]), PCT(wrap_px[1], path_px[0]), PCT(plain_px, wrap_px[1]), PCT(path_px[1], total), PCT(path_px[2], total),
            PCT(why_px[0], total), PCT(why_px[1], total), PCT(why_px[2], total), PCT(why_px[3], total),
            PCT(why_px[4], total), PCT(why_px[5], total), PCT(why_px[6], total));
    fprintf(stderr, "[census] per frame, covered (of which failed depth): opaque %u (%u), cutout %u (%u), blended %u (%u), no depth test %u\n",
            cls[0][0] / frames, cls[0][1] / frames, cls[1][0] / frames, cls[1][1] / frames,
            cls[2][0] / frames, cls[2][1] / frames, cls[3][0] / frames);
    fprintf(stderr, "[census] hot path per frame: %u spans, %u runs (%u emptied by depth), %u triangles\n",
            hot_spans / frames, hot_runs / frames, hot_empty / frames, hot_tris / frames);
    hot_spans = hot_runs = hot_empty = hot_tris = 0;
    memset(path_px, 0, sizeof(path_px)); memset(why_px, 0, sizeof(why_px)); memset(wrap_px, 0, sizeof(wrap_px)); plain_px = linear_px = 0;
    for (i = 0; i < CEN_N && i < 14; i++) {
        const struct Cen* c = &cen[i];
        const CenKey* k = &c->key;
        if (!c->used || !c->px) break;
        fprintf(stderr, "[census] %4.1f%% %s %6u px/f %4u tri/f %3u%% affine | z %s%s | blend %s", c->px * 100.0 / total,
                c->fast ? "fast" : "INTERP", c->px / frames, c->tris / frames, PCT(c->px_affine, c->px),
                k->ztest ? fn[k->zfunc & 7] : "off", k->zwrite ? "+w" : "", bn[k->bmode]);
        if (k->bmode == B_GENERIC) fprintf(stderr, " %x/%x%s", k->bsrc, k->bdst, k->bsub ? " sub" : "");
        if (k->acomp0 != 7 || k->acomp1 != 7) fprintf(stderr, " | atest %s %d %s", fn[k->acomp0 & 7], k->aop, fn[k->acomp1 & 7]);
        if (k->fog) fprintf(stderr, " | fog");
        if (k->cmask != 3) fprintf(stderr, " | mask %d", k->cmask);
        for (s = 0; s < k->ns; s++)
            fprintf(stderr, " | S%u%s%s C=%s%s(%s,%s,%s)%s%s>%d A=%s%s(%s,%s,%s)%s%s>%d", s, k->s[s].tex ? " tex" : "",
                    k->s[s].swap ? " swap" : "",
                    cn[k->s[s].cin[3]], k->s[s].cop ? "-" : "+", cn[k->s[s].cin[0]], cn[k->s[s].cin[1]], cn[k->s[s].cin[2]],
                    k->s[s].cbias || k->s[s].cscale ? " bs" : "", k->s[s].cclamp ? "" : " noclamp", k->s[s].cout,
                    an[k->s[s].ain[3]], k->s[s].aop ? "-" : "+", an[k->s[s].ain[0]], an[k->s[s].ain[1]], an[k->s[s].ain[2]],
                    k->s[s].abias || k->s[s].ascale ? " bs" : "", k->s[s].aclamp ? "" : " noclamp", k->s[s].aout);
        fprintf(stderr, "\n");
    }
    memset(cen, 0, sizeof(cen));
    sgl_stat_zfail = 0;
}

/* ---- the frame's records ----
 * Draws are not rasterised as they arrive: each is recorded as its prepared
 * state and its triangles' set-up, and a frame's records are rasterised
 * later in horizontal bands, by whichever threads are free. */

typedef struct {
    struct TriS t;
    int ras[4];
    float xl, xm, yt, ym, slong, stop, sbot;
    int ys, ye;
    /* t.step: the edges less half a pixel, 12.20. The long one and the top
     * one at row ys, the bottom one at row ymid, its first; each with its
     * step down a row. */
    int fxa, fdxa, fxt, fdxt, fxb, fdxb, ymid;
} TriRec;

enum { REC_DRAW, REC_CLEAR };

typedef struct {
    int kind;
    SglTarget tg;
    int tri0, ntri;
    struct Rast r;
    int cx0, cy0, cx1, cy1, cflags;   /* REC_CLEAR; cflags 1 colour, 2 depth */
    uint32_t ccol, cz;
} DrawRec;

/* one step of a frame's rasterising: a triangle of a draw, or (tri < 0) a clear */
typedef struct {
    int draw, tri;
    short ys, ye;
} Item;

typedef struct {
    DrawRec* d;
    TriRec* t;
    Item* order;
    int nd, capd, nt, capt, nitem, capitem;
    unsigned serial;
} Frame;

static Frame frames[2] = { { .serial = 1 } };
static int rec_i;                 /* frames[rec_i] is being recorded */
static unsigned next_serial = 2;

static DrawRec* rec_draw(void)
{
    Frame* f = &frames[rec_i];
    if (f->nd == f->capd) {
        f->capd = f->capd ? f->capd * 2 : 256;
        f->d = realloc(f->d, (size_t)f->capd * sizeof(*f->d));
    }
    return &f->d[f->nd];
}

static TriRec* rec_tri(void)
{
    Frame* f = &frames[rec_i];
    if (f->nt == f->capt) {
        f->capt = f->capt ? f->capt * 2 : 1024;
        f->t = realloc(f->t, (size_t)f->capt * sizeof(*f->t));
    }
    return &f->t[f->nt++];
}

/* A triangle's base and multiplier with whatever is steady over it folded
 * in; fadd is a steady fog's share of the fog colour, added after the
 * raster colour. */
typedef struct { int kb[3], km[3], kab, kam, fadd[3]; } Base;

/* base and multiplier for a run: b with a raster colour (c, 0..255 each;
 * NULL for none), a raster alpha (-1 for none) and a fog amount (0..256 of
 * the fog colour; -1 for none) folded in */
static inline void fold(Shade* sh, const Base* b, const int* c, int ra, int crasa, int f)
{
    int cb0 = b->kb[0], cb1 = b->kb[1], cb2 = b->kb[2], cm0 = b->km[0], cm1 = b->km[1], cm2 = b->km[2];
    sh->ab = b->kab; sh->am = b->kam;
    if (c) {
        int r0 = c[crasa ? 3 : 0], r1 = c[crasa ? 3 : 1], r2 = c[crasa ? 3 : 2];
        r0 += r0 >> 7; r1 += r1 >> 7; r2 += r2 >> 7;
        cb0 = (cb0 * r0) >> 8; cm0 = (cm0 * r0) >> 8;
        cb1 = (cb1 * r1) >> 8; cm1 = (cm1 * r1) >> 8;
        cb2 = (cb2 * r2) >> 8; cm2 = (cm2 * r2) >> 8;
    }
    cb0 += b->fadd[0]; cb1 += b->fadd[1]; cb2 += b->fadd[2];
    if (ra >= 0) {
        ra += ra >> 7;
        sh->ab = (sh->ab * ra) >> 8; sh->am = (sh->am * ra) >> 8;
    }
    if (f >= 0) {
        int g;
        f = f > 256 ? 256 : f;
        g = 256 - f;
        cb0 = (cb0 * g + R.fogc[0] * f) >> 8; cm0 = (cm0 * g) >> 8;
        cb1 = (cb1 * g + R.fogc[1] * f) >> 8; cm1 = (cm1 * g) >> 8;
        cb2 = (cb2 * g + R.fogc[2] * f) >> 8; cm2 = (cm2 * g) >> 8;
    }
    sh->cb0 = cb0; sh->cb1 = cb1; sh->cb2 = cb2; sh->cm0 = cm0; sh->cm1 = cm1; sh->cm2 = cm2;
}

/* rows y0..y1 of a hot draw's triangle, already loaded into T */
static void rows_hot(const TriRec* q, int y0, int y1)
{
    const SglTarget* tg = R.tg;
    const int hz = R.f.hz, hcut = R.f.hcut, hgen = R.f.hgen, hs = R.f.hstage, tc = R.st[hs].tc;
    unsigned (*const ztest)(const uint32_t*, int, int, int) = R.f.hzle ? z_le : z_lt;
    unsigned (*const zboth)(uint32_t*, int, int, int) = R.f.hzle ? zw_le : zw_lt;
    void (*const put)(uint32_t*, const uint32_t*, int, unsigned, const Shade*) = R.f.hblend ? put_blend : put_opaque;
    const int ulo = R.f.hw[0].lo, uhi = R.f.hw[0].hi, uxm = R.f.hw[0].xm, ush = R.f.hw[0].sh;
    const int vlo = R.f.hw[1].lo, vhi = R.f.hw[1].hi, vxm = R.f.hw[1].xm, vsh = R.f.hw[1].sh;
    const int aref = R.f.haref, dz = T.dz, linear = T.linear;
    /* what is steady over the triangle is folded once, below; the rest per run */
    const int crasa = R.f.crasa, has_c = R.f.cras && !T.flat, has_a = R.f.aras && !T.flat;
    const int vary_c = has_c && !T.steady_c, vary_a = has_a && !T.steady_c, fog_c = R.fog && !T.steady_f;
    const int need_fold = vary_c || vary_a || fog_c;
    const int whole = linear ? HOT_RUN : 24, step = (linear && !need_fold) ? HOT_RUN : 16;
    const float tws = R.f.htws, ths = R.f.hths;
    uint32_t buf[HOT_RUN];
    Gather g;
    Shade sh;
    Base base;
    /* the raster colour (16.16) at this row and column xref, stepped down the rows */
    const int xref = (int)T.x0;
    int64_t crow[4] = { 0, 0, 0, 0 };
    unsigned zfail = 0, plain = 0, npx = 0, spans = 0, runs = 0, empty = 0;
    int y, k, yrow = y0;
    /* stepped: this row's values at column xref, and its edges */
    const int stp = T.step, sref = T.xref;
    const int filt = (T.filt >> hs) & 1, tperm = R.f.tperm, rperm = R.f.rperm;
    uint32_t zr = 0, ur = 0, vr = 0, fr = 0, cr[4] = { 0, 0, 0, 0 }, xaf = 0, xbf = 0, dxbf = 0;

    g.pix = R.f.hpix; g.um = R.f.hum; g.vm = R.f.hvm; g.tsh = R.f.hshift; g.tw = R.f.htw;
    g.dU = T.ldU; g.dV = T.ldV;
    for (k = 0; k < 3; k++) { base.kb[k] = T.kb[k]; base.km[k] = T.km[k]; base.fadd[k] = 0; }
    base.kab = T.kab; base.kam = T.kam;
    /* steady colour, then steady fog: all of it when nothing per run comes
     * before the fog, else as a scale now and its colour added per run */
    fold(&sh, &base, has_c && !vary_c ? T.sc : NULL, has_a && !vary_a ? T.sc[3] : -1, crasa,
         R.fog && !fog_c && !vary_c ? T.sfog : -1);
    base.kb[0] = sh.cb0; base.kb[1] = sh.cb1; base.kb[2] = sh.cb2;
    base.km[0] = sh.cm0; base.km[1] = sh.cm1; base.km[2] = sh.cm2;
    base.kab = sh.ab; base.kam = sh.am;
    if (R.fog && !fog_c && vary_c) {
        const int f = T.sfog, gg = 256 - f;
        for (k = 0; k < 3; k++) {
            base.kb[k] = (base.kb[k] * gg) >> 8;
            base.km[k] = (base.km[k] * gg) >> 8;
            base.fadd[k] = (R.fogc[k] * f) >> 8;
        }
    }
    if (stp) {
        const uint32_t dy = (uint32_t)(y0 - T.yref), de = (uint32_t)(y0 - q->ys);
        zr = (uint32_t)T.z00 + (uint32_t)T.dzy * dy;
        if (linear) {
            ur = (uint32_t)T.u00 + (uint32_t)T.duy * dy;
            vr = (uint32_t)T.v00 + (uint32_t)T.dvy * dy;
            fr = (uint32_t)T.f00 + (uint32_t)T.dfy * dy;
        }
        if (vary_c || vary_a)
            for (k = 0; k < 4; k++) cr[k] = (uint32_t)T.c00[k] + (uint32_t)T.dcy[k] * dy;
        xaf = (uint32_t)q->fxa + (uint32_t)q->fdxa * de;
        if (y0 < q->ymid) { xbf = (uint32_t)q->fxt + (uint32_t)q->fdxt * de; dxbf = (uint32_t)q->fdxt; }
        else { xbf = (uint32_t)q->fxb + (uint32_t)q->fdxb * (uint32_t)(y0 - q->ymid); dxbf = (uint32_t)q->fdxb; }
    } else if (vary_c || vary_a) {
        const float px = (float)xref + 0.5f - T.x0, py = (float)y0 + 0.5f - T.y0;
        for (k = 0; k < 4; k++) crow[k] = (int64_t)((double)AT(T.c[k]) * 65536.0);
    }

    for (y = y0; y < y1; y++) {
        const float yc = (float)y + 0.5f;
        float px = 0, py = 0, iw = 0, uw = 0, vw = 0, fw = 0;
        uint32_t* cp;
        uint32_t* zp = NULL;
        int xs, xe, n, x, z = 0, fog = 0;
        if (stp) {
            int a, b;
            if (y == q->ymid) { xbf = (uint32_t)q->fxb; dxbf = (uint32_t)q->fdxb; }
            a = (int)(xaf + 0xFFFFFu) >> 20; b = (int)(xbf + 0xFFFFFu) >> 20;
            xs = a < b ? a : b; xe = a < b ? b : a;
        } else {
            float xa = q->xl + (yc - q->yt) * q->slong;
            float xb = yc < q->ym ? q->xl + (yc - q->yt) * q->stop : q->xm + (yc - q->ym) * q->sbot;
            if (xa > xb) { float t = xa; xa = xb; xb = t; }
            xs = iceil(xa - 0.5f); xe = iceil(xb - 0.5f);
        }
        if (xs < R.x0) xs = R.x0;
        if (xe > R.x1) xe = R.x1;
        if (xs >= xe) goto next_row;
        n = xe - xs;
        npx += (unsigned)n;
        spans++;
        if (!stp || !linear) { px = (float)xs + 0.5f - T.x0; py = yc - T.y0; }
        cp = tg->row0 + y * tg->stride + xs;
        if (hz) {
            zp = tg->depth + y * tg->w + xs;
            z = stp ? (int)(zr + (uint32_t)dz * (uint32_t)(xs - sref)) : (int)(AT(T.z) * SGL_ZSCALE);
        }
        if (!stp && (vary_c || vary_a)) {
            for (k = 0; k < 4; k++) crow[k] += (int64_t)T.dcy[k] * (y - yrow);
            yrow = y;
        }
        x = xs;
        if (linear) {
            if (stp) {
                const uint32_t dx = (uint32_t)(xs - sref);
                g.U = (int)(ur + (uint32_t)T.ldU * dx); g.V = (int)(vr + (uint32_t)T.ldV * dx);
                if (fog_c) fog = (int)(fr + (uint32_t)T.ldfog * dx);
            } else {
                g.U = f2i(AT(T.lu)); g.V = f2i(AT(T.lv));
                if (fog_c) fog = f2i(AT(T.lf));
            }
        } else {
            float w;
            iw = AT(T.iw); w = 1.0f / iw;
            uw = AT(T.uw[tc]); vw = AT(T.vw[tc]);
            g.U = f2s(uw * w * tws); g.V = f2s(vw * w * ths);
            if (fog_c) { fw = AT(T.fw); fog = f2s(fw * w * 16777216.0f); }
        }

        while (n > 0) {
            /* a span is one run while perspective and the fold can stand it */
            const int len = n <= whole ? n : step;
            unsigned m = RUN_MASK(len);
            int nU = 0, nV = 0, nfog;
            if (linear) {
                nfog = fog + T.ldfog * len;
            } else {
                const float fl = (float)len;
                float w;
                iw += T.iw.dx * fl; w = 1.0f / iw;
                uw += T.uw[tc].dx * fl; vw += T.vw[tc].dx * fl;
                nU = f2s(uw * w * tws); nV = f2s(vw * w * ths);
                if (len == 16) {
                    g.dU = (nU - g.U) >> 4; g.dV = (nV - g.V) >> 4;
                } else {
                    g.dU = (int)(((int64_t)(nU - g.U) * rcp16[len]) >> 16);
                    g.dV = (int)(((int64_t)(nV - g.V) * rcp16[len]) >> 16);
                }
                nfog = fog;
                if (fog_c) { fw += T.fw.dx * fl; nfog = f2s(fw * w * 16777216.0f); }
            }
            if (hz) {
                m = (hz == 2 && !hcut) ? zboth(zp, z, dz, len) : ztest(zp, z, dz, len);
                if (m != RUN_MASK(len)) zfail += (unsigned)(len - __builtin_popcount(m));
            }
            runs++;
            if (!m) empty++;
            if (m) {
                if (filt) {
                    get_lin(buf, &g, len);
                } else if (!hgen) {
                    get_mask(buf, &g, len);
                } else {
                    /* texel positions are linear along the run: its two ends bound it */
                    const int u0 = g.U >> 16, u1 = (g.U + g.dU * (len - 1)) >> 16;
                    const int v0 = g.V >> 16, v1 = (g.V + g.dV * (len - 1)) >> 16;
                    if (hot_axis(u0, u1, ulo, uhi, uxm, ush, &g.pum, &g.pux) &&
                        hot_axis(v0, v1, vlo, vhi, vxm, vsh, &g.pvm, &g.pvx)) {
                        plain += (unsigned)len;
                        get_plain(buf, &g, len);
                    } else {
                        get_any(buf, &g, len);
                    }
                }
                if (tperm) permute(buf, len, R.f.tsh);
                if (need_fold) {
                    /* the raster colour and the fog at the run's middle */
                    int c[4] = { 0, 0, 0, 0 };
                    if (vary_c || vary_a) {
                        const int off = x + (len >> 1) - xref;
                        if (stp)
                            for (k = 0; k < 4; k++) c[k] = clamp8((int)(cr[k] + (uint32_t)T.dc[k] * (uint32_t)off) >> 16);
                        else
                            for (k = 0; k < 4; k++) c[k] = clamp8((int)((crow[k] + (int64_t)T.dc[k] * off) >> 16));
                        if (rperm) {
                            const int t0 = c[R.f.rc[0]], t1 = c[R.f.rc[1]], t2 = c[R.f.rc[2]], t3 = c[R.f.rc[3]];
                            c[0] = t0; c[1] = t1; c[2] = t2; c[3] = t3;
                        }
                    }
                    fold(&sh, &base, vary_c ? c : NULL, vary_a ? c[3] : -1, crasa,
                         fog_c ? ((fog >> 1) + (nfog >> 1)) >> 16 : -1);
                }
                if (hcut) {
                    if (sh.ab == 0 && sh.am == 256 && aref > 0 && aref < 256) m &= cut_raw(buf, len, (uint32_t)aref << 24);
                    else m &= cut_ge(buf, len, sh.ab, sh.am, aref);
                    if (m && hz == 2) z_put(zp, z, dz, m, len);
                }
                if (m) put(cp, buf, len, m, &sh);
            }
            cp += len;
            if (hz) { zp += len; z += dz * len; }
            x += len;
            if (linear) { g.U += g.dU * len; g.V += g.dV * len; }
            else { g.U = nU; g.V = nV; }
            fog = nfog;
            n -= len;
        }
    next_row:
        if (stp) {
            xaf += (uint32_t)q->fdxa; xbf += dxbf;
            zr += (uint32_t)T.dzy;
            if (linear) { ur += (uint32_t)T.duy; vr += (uint32_t)T.dvy; fr += (uint32_t)T.dfy; }
            if (vary_c || vary_a)
                for (k = 0; k < 4; k++) cr[k] += (uint32_t)T.dcy[k];
        }
    }
    tl_px += npx;
    tl_zfail += zfail;
    if (sgl_census_on) {
        tl_plain += plain; tl_spans += spans; tl_runs += runs; tl_empty += empty;
        if (linear) tl_linear += npx;
    }
}

/* rows y0..y1 of a recorded triangle; R is its draw's. Returns its pixels. */
static unsigned tri_rows(const TriRec* q, int y0, int y1)
{
    const unsigned px0 = tl_px;
    int y;
    T = q->t;
    memcpy(R.ras, q->ras, sizeof(R.ras));
    if (y0 < q->ys) y0 = q->ys;
    if (y1 > q->ye) y1 = q->ye;
    if (R.f.hot) {
        rows_hot(q, y0, y1);
        return tl_px - px0;
    }
    for (y = y0; y < y1; y++) {
        float yc = (float)y + 0.5f;
        float xa = q->xl + (yc - q->yt) * q->slong;
        float xb = yc < q->ym ? q->xl + (yc - q->yt) * q->stop : q->xm + (yc - q->ym) * q->sbot;
        int xs, xe;
        if (xa > xb) { float t = xa; xa = xb; xb = t; }
        xs = iceil(xa - 0.5f); xe = iceil(xb - 0.5f);
        if (xs < R.x0) xs = R.x0;
        if (xe > R.x1) xe = R.x1;
        if (xs >= xe) continue;
        if (R.f.on) span_fast(y, xs, xe);
        else span(y, xs, xe);
    }
    return tl_px - px0;
}

/* one triangle, already inside the clip volume: set up and recorded */
static void tri(const SglVert* v0, const SglVert* v1, const SglVert* v2)
{
    const SglVert* v[3] = { v0, v1, v2 };
    const SglState* gs = R.gs;
    float sx[3], sy[3], sz[3], iw[3], uv[2][2][3], raw[2][2][3];
    float e1x, e1y, e2x, e2y, area, ia;
    float yt, ym, yb;
    int i, k, s, i0, i1, i2, ys, ye;

    for (i = 0; i < 3; i++) {
        float w = v[i]->w > 1e-6f ? v[i]->w : 1e-6f, zn;
        iw[i] = 1.0f / w;
        sx[i] = R.vx + (v[i]->x * iw[i] + 1.0f) * R.vhw;
        sy[i] = R.vy + (v[i]->y * iw[i] + 1.0f) * R.vhh;
        zn = gs->zn + (v[i]->z * iw[i] + 1.0f) * 0.5f * (gs->zf - gs->zn);
        sz[i] = zn < 0.0f ? 0.0f : zn > 1.0f ? 1.0f : zn;
    }
    e1x = sx[1] - sx[0]; e1y = sy[1] - sy[0];
    e2x = sx[2] - sx[0]; e2y = sy[2] - sy[0];
    area = e1x * e2y - e2x * e1y;
    if (!(area > 1e-5f || area < -1e-5f)) return;
    if (gs->cull) {
        /* GL's default winding: counter-clockwise is front */
        if (gs->cull_face == GL_FRONT_AND_BACK) return;
        if (gs->cull_face == GL_BACK && area < 0) return;
        if (gs->cull_face == GL_FRONT && area > 0) return;
    }

    i0 = 0; i1 = 1; i2 = 2;
    if (sy[i1] < sy[i0]) { i = i0; i0 = i1; i1 = i; }
    if (sy[i2] < sy[i0]) { i = i0; i0 = i2; i2 = i; }
    if (sy[i2] < sy[i1]) { i = i1; i1 = i2; i2 = i; }
    yt = sy[i0]; ym = sy[i1]; yb = sy[i2];
    ys = iceil(yt - 0.5f); ye = iceil(yb - 0.5f);
    if (ys < R.y0) ys = R.y0;
    if (ye > R.y1) ye = R.y1;
    if (ys >= ye) return;

    ia = 1.0f / area;
#define PLANE(pl, p0, p1, p2) do { \
        float d1_ = (p1) - (p0), d2_ = (p2) - (p0); \
        (pl).a = (p0); \
        (pl).dx = (d1_ * e2y - d2_ * e1y) * ia; \
        (pl).dy = (d2_ * e1x - d1_ * e2x) * ia; \
    } while (0)

    T.x0 = sx[0]; T.y0 = sy[0];
    PLANE(T.z, sz[0], sz[1], sz[2]);
    T.dz = (int)(T.z.dx * SGL_ZSCALE);
    PLANE(T.iw, iw[0], iw[1], iw[2]);
    T.affine = fabsf(iw[0] - iw[1]) <= iw[0] * 1e-6f && fabsf(iw[0] - iw[2]) <= iw[0] * 1e-6f;
    T.w = 1.0f / iw[0];

    T.flat = 1;
    T.filt = 0;
    if (!R.depth_only) {
        for (k = 0; k < 4; k++)
            if (v0->c[k] != v1->c[k] || v0->c[k] != v2->c[k]) T.flat = 0;
        if (T.flat) {
            for (k = 0; k < 4; k++) R.ras[k] = clamp8((int)v0->c[k]);
        } else {
            for (k = 0; k < 4; k++) {
                PLANE(T.c[k], v0->c[k], v1->c[k], v2->c[k]);
                T.dc[k] = (int)(T.c[k].dx * 65536.0f);
            }
        }
        if (R.f.hot) {
            T.kab = R.f.ab; T.kam = R.f.am;
            for (k = 0; k < 3; k++) { T.kb[k] = R.f.cb[k]; T.km[k] = R.f.cm[k]; }
            if (T.flat && R.f.cras)
                for (k = 0; k < 3; k++) {
                    int r = R.ras[R.f.rperm ? R.f.rc[k] : R.f.crasa ? 3 : k];
                    r += r >> 7;
                    T.kb[k] = (T.kb[k] * r) >> 8;
                    T.km[k] = (T.km[k] * r) >> 8;
                }
            if (T.flat && R.f.aras) {
                int r = R.ras[R.f.rperm ? R.f.rc[3] : 3];
                r += r >> 7;
                T.kab = (T.kab * r) >> 8;
                T.kam = (T.kam * r) >> 8;
            }
        }
        for (k = 0; k < 2; k++) {
            int ax;
            if (!R.use_tc[k]) continue;
            for (ax = 0; ax < 2; ax++) {
                float mn = v0->uv[k][ax], off = 0.0f, lim = R.lim[k][ax];
                for (i = 0; i < 3; i++) {
                    uv[k][ax][i] = v[i]->uv[k][ax];
                    if (uv[k][ax][i] < mn) mn = uv[k][ax][i];
                }
                /* a wrapped coordinate is the same two whole units away */
                if (R.rep[k][ax]) off = 2.0f * floorf(mn * 0.5f);
                for (i = 0; i < 3; i++) {
                    float t = uv[k][ax][i] - off;
                    raw[k][ax][i] = t < -lim ? -lim : t > lim ? lim : t;
                    uv[k][ax][i] = raw[k][ax][i] * iw[i];
                }
            }
            PLANE(T.uw[k], uv[k][0][0], uv[k][0][1], uv[k][0][2]);
            PLANE(T.vw[k], uv[k][1][0], uv[k][1][1], uv[k][1][2]);
        }
        for (s = 0; s < R.ns; s++) {
            const Stage* st = &R.st[s];
            T.dU[s] = T.dV[s] = 0;
            if (!st->pix) continue;
            T.dU[s] = f2i(T.uw[st->tc].dx * T.w * st->tws);
            T.dV[s] = f2i(T.vw[st->tc].dx * T.w * st->ths);
            if (st->lin) {
                const int uy = f2i(T.uw[st->tc].dy * T.w * st->tws), vy = f2i(T.vw[st->tc].dy * T.w * st->ths);
                if (abs(T.dU[s]) > FILT_STEP || abs(T.dV[s]) > FILT_STEP || abs(uy) > FILT_STEP || abs(vy) > FILT_STEP)
                    T.filt |= 1 << s;
            }
        }
        if (R.fog) {
            PLANE(T.fw, v0->fog * iw[0], v1->fog * iw[1], v2->fog * iw[2]);
            T.dfog = f2i(T.fw.dx * T.w * 16777216.0f);
        }
        if (R.f.hot) {
            /* Stepping straight across the screen is off from perspective
             * by at most the spread of a value times r, at an edge's middle. */
            const int tc = R.st[R.f.hstage].tc;
            const float* u = raw[tc][0];
            const float* t = raw[tc][1];
            float wmin = iw[0], wmax = iw[0], r, spread = 0.0f, d;
            for (i = 1; i < 3; i++) {
                if (iw[i] < wmin) wmin = iw[i];
                if (iw[i] > wmax) wmax = iw[i];
            }
            r = (wmax - wmin) / (2.0f * (wmax + wmin));
#define SPREAD(a, b, c, scale) do { \
                float lo_ = a < b ? (a < c ? a : c) : (b < c ? b : c), hi_ = a > b ? (a > c ? a : c) : (b > c ? b : c); \
                d = (hi_ - lo_) * (scale); \
                if (d > spread) spread = d; \
            } while (0)
            SPREAD(u[0], u[1], u[2], R.f.htws * (1.0f / 65536.0f));
            SPREAD(t[0], t[1], t[2], R.f.hths * (1.0f / 65536.0f));
            if (R.fog) SPREAD(v0->fog, v1->fog, v2->fog, 128.0f);
#undef SPREAD
            T.linear = T.affine || r * spread <= 0.5f;
            {
                float cs = 0.0f, fmn = v0->fog, fmx = v0->fog, fa;
                if (!T.flat)
                    for (k = 0; k < 4; k++) {
                        float a_ = v0->c[k], b_ = v1->c[k], c_ = v2->c[k];
                        float lo_ = a_ < b_ ? (a_ < c_ ? a_ : c_) : (b_ < c_ ? b_ : c_);
                        float hi_ = a_ > b_ ? (a_ > c_ ? a_ : c_) : (b_ > c_ ? b_ : c_);
                        if (hi_ - lo_ > cs) cs = hi_ - lo_;
                        T.sc[k] = clamp8((int)((a_ + b_ + c_) * (1.0f / 3.0f)));
                    }
                for (i = 1; i < 3; i++) {
                    if (v[i]->fog < fmn) fmn = v[i]->fog;
                    if (v[i]->fog > fmx) fmx = v[i]->fog;
                }
                fa = (v0->fog + v1->fog + v2->fog) * (256.0f / 3.0f);
                T.sfog = fa < 0.0f ? 0 : fa > 256.0f ? 256 : (int)fa;
                if (R.f.rperm && !T.flat) {
                    const int t0 = T.sc[R.f.rc[0]], t1 = T.sc[R.f.rc[1]], t2 = T.sc[R.f.rc[2]], t3 = T.sc[R.f.rc[3]];
                    T.sc[0] = t0; T.sc[1] = t1; T.sc[2] = t2; T.sc[3] = t3;
                }
                T.steady_c = !T.flat && cs <= STEADY;
                T.steady_f = R.fog && (fmx - fmn) * 256.0f <= STEADY;
                if (!T.flat)
                    for (k = 0; k < 4; k++) T.dcy[k] = f2i(T.c[k].dy * 65536.0f);
            }
            if (T.linear) {
                PLANE(T.lu, u[0] * R.f.htws, u[1] * R.f.htws, u[2] * R.f.htws);
                PLANE(T.lv, t[0] * R.f.hths, t[1] * R.f.hths, t[2] * R.f.hths);
                T.ldU = f2i(T.lu.dx); T.ldV = f2i(T.lv.dx);
                T.ldfog = 0;
                if (R.fog) {
                    PLANE(T.lf, v0->fog * 16777216.0f, v1->fog * 16777216.0f, v2->fog * 16777216.0f);
                    T.ldfog = f2i(T.lf.dx);
                }
            }
            /* The stepped form, for a triangle whose values and steps all
             * fit 32 bits; the edges are checked where they are recorded. */
            T.step = 0;
            if (!sgl_oldrows) {
                const float px = (float)(int)T.x0 + 0.5f - T.x0, py = (float)(int)T.y0 + 0.5f - T.y0;
                int ok = fabsf(T.z.dx) < 0.5f && fabsf(T.z.dy) < 0.5f;
#define FITS(pl, lim) (fabsf(AT(pl)) < (lim) && fabsf((pl).dx) < (lim) && fabsf((pl).dy) < (lim))
                T.xref = (int)T.x0; T.yref = (int)T.y0;
                if (!T.flat)
                    for (k = 0; k < 4; k++) ok = ok && FITS(T.c[k], 16000.0f);
                if (T.linear) {
                    ok = ok && FITS(T.lu, 1.0e9f) && FITS(T.lv, 1.0e9f);
                    if (R.fog) ok = ok && FITS(T.lf, 1.0e9f);
                }
#undef FITS
                if (ok) {
                    T.step = 1;
                    T.z00 = (int)(AT(T.z) * SGL_ZSCALE); T.dzy = (int)(T.z.dy * SGL_ZSCALE);
                    if (!T.flat)
                        for (k = 0; k < 4; k++) T.c00[k] = (int)(AT(T.c[k]) * 65536.0f);
                    T.u00 = T.v00 = T.duy = T.dvy = T.f00 = T.dfy = 0;
                    if (T.linear) {
                        T.u00 = (int)AT(T.lu); T.duy = (int)T.lu.dy;
                        T.v00 = (int)AT(T.lv); T.dvy = (int)T.lv.dy;
                        if (R.fog) { T.f00 = (int)AT(T.lf); T.dfy = (int)T.lf.dy; }
                    }
                }
            }
        }
    }
#undef PLANE

    sgl_stat_tris++;
    {
        TriRec* q = rec_tri();
        memcpy(q->ras, R.ras, sizeof(q->ras));
        q->xl = sx[i0]; q->xm = sx[i1]; q->yt = yt; q->ym = ym;
        q->slong = yb > yt ? (sx[i2] - sx[i0]) / (yb - yt) : 0.0f;
        q->stop = ym > yt ? (sx[i1] - sx[i0]) / (ym - yt) : 0.0f;
        q->sbot = yb > ym ? (sx[i2] - sx[i1]) / (yb - ym) : 0.0f;
        q->ys = ys; q->ye = ye;
        if (R.f.hot && T.step) {
            /* 12.20 holds an edge inside +-2048 pixels; the steps wrap */
            if (fabsf(q->slong) < 1000.0f && fabsf(q->stop) < 1000.0f && fabsf(q->sbot) < 1000.0f &&
                fabsf(sx[0]) < 1500.0f && fabsf(sx[1]) < 1500.0f && fabsf(sx[2]) < 1500.0f) {
                const float fy = (float)ys + 0.5f - yt;
                q->ymid = iceil(ym - 0.5f);
                q->fxa = (int)((q->xl + fy * q->slong - 0.5f) * 1048576.0f);
                q->fdxa = (int)(q->slong * 1048576.0f);
                q->fxt = (int)((q->xl + fy * q->stop - 0.5f) * 1048576.0f);
                q->fdxt = (int)(q->stop * 1048576.0f);
                q->fxb = (int)((q->xm + ((float)q->ymid + 0.5f - ym) * q->sbot - 0.5f) * 1048576.0f);
                q->fdxb = (int)(q->sbot * 1048576.0f);
            } else {
                T.step = 0;
            }
        }
        q->t = T;
    }
}

static inline float plane_dist(const SglVert* v, int p)
{
    switch (p) {
    case 0: return v->w + v->x;
    case 1: return v->w - v->x;
    case 2: return v->w + v->y;
    case 3: return v->w - v->y;
    case 4: return v->w + v->z;
    default: return v->w - v->z;
    }
}

static int clip_plane(const SglVert* in, int n, SglVert* out, int p)
{
    int i, k, m = 0;
    for (i = 0; i < n; i++) {
        const SglVert* a = &in[i];
        const SglVert* b = &in[(i + 1) % n];
        float da = plane_dist(a, p), db = plane_dist(b, p);
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) {
            float t = da / (da - db);
            const float* fa = (const float*)a;
            const float* fb = (const float*)b;
            float* fo = (float*)&out[m++];
            for (k = 0; k < SGL_VERT_FLOATS; k++) fo[k] = fa[k] + (fb[k] - fa[k]) * t;
        }
    }
    return m;
}

static inline int outcode(const SglVert* v)
{
    int c = 0, p;
    for (p = 0; p < 6; p++)
        if (plane_dist(v, p) < 0) c |= 1 << p;
    return c;
}

static void emit(const SglVert* a, const SglVert* b, const SglVert* c)
{
    int ca = outcode(a), cb = outcode(b), cc = outcode(c);
    if (ca & cb & cc) return;
    if (!(ca | cb | cc)) { tri(a, b, c); return; }
    {
        SglVert buf[2][12];
        int any = ca | cb | cc, n = 3, cur = 0, p, i;
        buf[0][0] = *a; buf[0][1] = *b; buf[0][2] = *c;
        for (p = 0; p < 6 && n >= 3; p++) {
            if (!(any & (1 << p))) continue;
            n = clip_plane(buf[cur], n, buf[cur ^ 1], p);
            cur ^= 1;
        }
        for (i = 2; i < n; i++) tri(&buf[cur][0], &buf[cur][i - 1], &buf[cur][i]);
    }
}

void sgl_draw(SglTarget* tg, const SglState* gs, const SglDraw* d, const SglVert* v, int nv,
              GLenum mode, const GLushort* idx, int nidx)
{
    int n = idx ? nidx : nv, i;
    DrawRec* rec;
    Frame* f = &frames[rec_i];
    const int tri0 = f->nt;
    if (!prepare(tg, gs, d)) return;
#define VI(k) (&v[idx ? idx[k] : (k)])
    switch (mode) {
    case GL_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3) emit(VI(i), VI(i + 1), VI(i + 2));
        break;
    case GL_TRIANGLE_STRIP:
        for (i = 2; i < n; i++) {
            if (i & 1) emit(VI(i - 1), VI(i - 2), VI(i));
            else emit(VI(i - 2), VI(i - 1), VI(i));
        }
        break;
    case GL_TRIANGLE_FAN:
        for (i = 2; i < n; i++) emit(VI(0), VI(i - 1), VI(i));
        break;
    default:
        /* lines and points: not drawn */
        break;
    }
#undef VI
    if (f->nt == tri0) return;
    rec = rec_draw();
    rec->kind = REC_DRAW;
    rec->tg = *tg;
    rec->tri0 = tri0; rec->ntri = f->nt - tri0;
    rec->r = R;
    rec->r.gs = NULL; rec->r.tg = NULL;
    f->nd++;
    if (R.cen) R.cen->tris += (unsigned)rec->ntri;
    if (R.f.hot) hot_tris += (unsigned)rec->ntri;
    /* the texture's pixels must outlive this frame's rasterising */
    for (i = 0; i < d->nstages; i++)
        if (d->st[i].tex) ((SglTex*)d->st[i].tex)->used = f->serial;
}

void sgl_clear(const SglTarget* tg, int x0, int y0, int x1, int y1, int flags, uint32_t col, uint32_t z)
{
    DrawRec* rec = rec_draw();
    rec->kind = REC_CLEAR;
    rec->tg = *tg;
    rec->cx0 = x0; rec->cy0 = y0; rec->cx1 = x1; rec->cy1 = y1;
    rec->cflags = flags; rec->ccol = col; rec->cz = z;
    frames[rec_i].nd++;
}

/* ---- rasterising a frame ----
 * The frame in flight is cut into SGL_BANDS bands of rows. A thread takes
 * the next band and runs the frame's items over it, so they keep their order
 * within a band and no two threads write the same row. */

#define SGL_BANDS 16

static pthread_mutex_t job_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_start = PTHREAD_COND_INITIALIZER, job_done = PTHREAD_COND_INITIALIZER;
static const Frame* fly;          /* the frame in flight */
static int fly_busy, next_band, bands_done, worker_up;

/* The frame's steps in recorded order: what a band walks. */
static void build_order(Frame* f)
{
    int i, n = 0, t;
    if (f->capitem < f->nt + f->nd) {
        f->capitem = (f->nt + f->nd) * 2;
        f->order = realloc(f->order, (size_t)f->capitem * sizeof(*f->order));
    }
    for (i = 0; i < f->nd; i++) {
        const DrawRec* d = &f->d[i];
        if (d->kind == REC_CLEAR) {
            f->order[n++] = (Item){ i, -1, (short)d->cy0, (short)d->cy1 };
            continue;
        }
        for (t = d->tri0; t < d->tri0 + d->ntri; t++)
            f->order[n++] = (Item){ i, t, (short)f->t[t].ys, (short)f->t[t].ye };
    }
    f->nitem = n;
}

static void fill(uint32_t* restrict p, uint32_t v, int n)
{
    int i;
    for (i = 0; i < n; i++) p[i] = v;
}

static void band(const Frame* f, int b, int who)
{
    struct timespec t0, t1;
    unsigned px = 0, pxa = 0, pxf = 0, zf0 = 0;
    int i, cur = -1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    tl_px = tl_zfail = tl_plain = tl_linear = tl_spans = tl_runs = tl_empty = 0;
    for (i = 0; i <= f->nitem; i++) {
        const Item* it = &f->order[i];
        const DrawRec* d;
        int y0, y1, y;
        unsigned n;
        if (i == f->nitem || it->draw != cur) {
            if (px && R.cen) {
                pthread_mutex_lock(&sgl_stat_mu);
                census_add(px, pxa, pxf, tl_zfail - zf0);
                pthread_mutex_unlock(&sgl_stat_mu);
            }
            px = pxa = pxf = 0;
            zf0 = tl_zfail;
            if (i == f->nitem) break;
        }
        d = &f->d[it->draw];
        y0 = d->tg.h * b / SGL_BANDS; y1 = d->tg.h * (b + 1) / SGL_BANDS;
        if (it->ys >= y1 || it->ye <= y0) continue;
        if (it->tri < 0) {
            if (y0 < d->cy0) y0 = d->cy0;
            if (y1 > d->cy1) y1 = d->cy1;
            for (y = y0; y < y1; y++) {
                if (d->cflags & 1) fill(d->tg.row0 + y * d->tg.stride + d->cx0, d->ccol, d->cx1 - d->cx0);
                if (d->cflags & 2) fill(d->tg.depth + y * d->tg.w + d->cx0, d->cz, d->cx1 - d->cx0);
            }
            continue;
        }
        if (it->draw != cur) {
            R = d->r;
            R.tg = &d->tg;
            cur = it->draw;
            zf0 = tl_zfail;
        }
        n = tri_rows(&f->t[it->tri], y0, y1);
        px += n;
        if (T.affine) pxa += n;
        if (T.flat) pxf += n;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    pthread_mutex_lock(&sgl_stat_mu);
    sgl_stat_pixels += tl_px; sgl_stat_zfail += tl_zfail; plain_px += tl_plain; linear_px += tl_linear;
    hot_spans += tl_spans; hot_runs += tl_runs; hot_empty += tl_empty;
    sgl_stat_ns[who] += (uint64_t)((int64_t)(t1.tv_sec - t0.tv_sec) * 1000000000 + (t1.tv_nsec - t0.tv_nsec));
    pthread_mutex_unlock(&sgl_stat_mu);
}

/* takes bands until none are left; job_mu is held on entry and on return */
static void take_bands(int who)
{
    while (fly_busy && next_band < SGL_BANDS) {
        const int b = next_band++;
        pthread_mutex_unlock(&job_mu);
        band(fly, b, who);
        pthread_mutex_lock(&job_mu);
        if (++bands_done == SGL_BANDS) {
            fly_busy = 0;
            pthread_cond_broadcast(&job_done);
        }
    }
}

static void* worker(void* arg)
{
    (void)arg;
    pthread_mutex_lock(&job_mu);
    for (;;) {
        while (!fly_busy || next_band >= SGL_BANDS) pthread_cond_wait(&job_start, &job_mu);
        take_bands(1);
    }
    return NULL;
}

int sgl_busy(void)
{
    return __atomic_load_n(&fly_busy, __ATOMIC_RELAXED);
}

/* Returns with the frame in flight complete: takes the bands not yet
 * started, then sleeps until the other thread's last band is done. */
void sgl_finish(void)
{
    pthread_mutex_lock(&job_mu);
    take_bands(0);
    while (fly_busy) pthread_cond_wait(&job_done, &job_mu);
    pthread_mutex_unlock(&job_mu);
}

/* The recorded frame goes into flight, and recording starts on an empty one. */
void sgl_kick(void)
{
    Frame* f = &frames[rec_i];
    sgl_finish();
    if (!f->nd) return;
    if (!sgl_onecore && !worker_up) {
        pthread_t th;
        worker_up = pthread_create(&th, NULL, worker, NULL) == 0;
        if (worker_up) {
#ifdef __linux__
            pthread_setname_np(th, "softgl");
#endif
            pthread_detach(th);
        }
    }
    build_order(f);
    pthread_mutex_lock(&job_mu);
    fly = f;
    next_band = bands_done = 0;
    fly_busy = 1;
    pthread_cond_signal(&job_start);
    pthread_mutex_unlock(&job_mu);
    rec_i ^= 1;
    frames[rec_i].nd = frames[rec_i].nt = 0;
    frames[rec_i].serial = next_serial++;
    if (!worker_up) sgl_finish();
}

/* Everything recorded so far is in its target on return. */
void sgl_flush(void)
{
    sgl_kick();
    sgl_finish();
}

/* whether records not yet rasterised may read a texture stamped with serial */
int sgl_serial_live(unsigned serial)
{
    if (!serial) return 0;
    if (serial == frames[rec_i].serial) return 1;
    return sgl_busy() && serial == frames[rec_i ^ 1].serial;
}

