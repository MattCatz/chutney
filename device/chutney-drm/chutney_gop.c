// SPDX-License-Identifier: GPL-2.0
/*
 * The graphics planes, as mhal.ko's RGN/GOP layers drive them.
 *
 * Each change ends with mhal's double-buffer kick (gop_kick); the plane
 * takes the new values at the next vsync. Writes of registers mhal keeps a
 * shadow of (the window's +0 and +0x10) write the whole shadow, so bits set
 * behind mhal's back are lost there.
 */
#include "chutney_gop.h"

#define gop_rd(g, r)	readw((g)->regs + ((r) - 0x123100) * 2)
#define gop_wr(g, r, v)	writew(v, (g)->regs + ((r) - 0x123100) * 2)

#define GOP_BASE(d)	(0x123100u + (d) * 0x300)
#define WIN_BASE(d)	(GOP_BASE(d) + 0x100)

/* HalRgnWrite2ByteMsk */
static void gop_rmw(struct chutney_gop *g, u32 reg, u16 val, u16 mask)
{
	gop_wr(g, reg, (gop_rd(g, reg) & ~mask) | (val & mask));
}

/* _HalGopWriteDoubleBuffer, in _eGopWrRegMd's mode 0x100 */
static void gop_kick(struct chutney_gop *g, u32 base)
{
	gop_rmw(g, base + 0xfe, 0, 0xf00);
	gop_rmw(g, base + 0xfe, 0x100, 0xf0f);
	gop_rmw(g, base + 0xfe, 0, 0xf00);
}

/* _HalGopShadowHandler, for window register +0 (n 0) or +0x10 (n 1) */
static void gop_shadow(struct chutney_gop *g, unsigned d, unsigned n, u16 val, u16 mask)
{
	u16 *s = &g->p[d].shadow[n];

	*s = (*s & ~mask) | (val & mask);
	gop_wr(g, WIN_BASE(d) + n * 0x10, *s);
}

/* _MHAL_RGN_GopTransSrcFmt: MHAL format to the driver's */
static const u8 drv_fmt[8] = { 6, 2, 0xe, 0xd, 4, 1, 5, 9 };
/* _DrvGopTranSrcFmt: the driver's to the HAL's (0xc is not a format) */
static const u8 hal_fmt[15] = { 5, 6, 4, 7, 0, 8, 3, 9, 0xa, 0xb, 0xc, 0xd, 0xff, 1, 2 };
/* _HalGopSrcFmtTransRealVal for plane 1; plane 0 takes HAL formats 0-4 as they are */
static const u8 plane1_code[14] = { 4, 0xd, 0xe, 6, 2, 0, 1, 3, 5, 7, 8, 9, 0xa, 0xb };

static u8 fmt_code(unsigned d, u8 hal)
{
	if (d == 0)
		return hal < 5 ? hal : 0xff;
	return hal < 14 ? plane1_code[hal] : 0xff;
}

/* HalGopSetColorKey */
static void hal_colorkey(struct chutney_gop *g, unsigned d, bool en, u8 r, u8 gr, u8 b)
{
	u32 base = GOP_BASE(d);

	if (en) {
		gop_rmw(g, base, 0x800, 0x820);
		gop_rmw(g, base + 0x48, gr << 8 | b, 0xffff);
		gop_rmw(g, base + 0x4a, r, 0xff);
	} else {
		gop_rmw(g, base, 0, 0x820);
	}
	gop_kick(g, base);
}

/* HalGopSetEnableGwin */
static void hal_enable(struct chutney_gop *g, unsigned d, bool on)
{
	gop_shadow(g, d, 0, on, 1);
	gop_kick(g, WIN_BASE(d));
}

/* HalGopSetArgb1555Alpha: plane 0 only */
static void hal_argb1555(struct chutney_gop *g, unsigned d, unsigned level, u8 val)
{
	if (d != 0)
		return;
	if (level == 0)
		gop_shadow(g, 0, 1, val, 0xff);
	else
		gop_rmw(g, WIN_BASE(0) + 0x12, val, 0xff);
	gop_kick(g, WIN_BASE(0));
}

/* HalGopSetAlphaBlending */
static void hal_alpha(struct chutney_gop *g, unsigned d, bool constant, u8 val)
{
	if (d == 0) {
		gop_shadow(g, 0, 0, constant ? 0 : 2, 2);
		if (constant)
			gop_shadow(g, 0, 1, val, 0xff);
	} else {
		gop_shadow(g, 1, 0, constant ? 0 : 0x4000, 0x4000);
		if (constant)
			gop_rmw(g, WIN_BASE(1) + 0x14, val, 0xff);
	}
	gop_kick(g, WIN_BASE(d));
}

/*
 * MHAL_RGN_GopInit. The window's shadows are read from the registers
 * part-way through, after the window is turned off from a zero shadow.
 */
void gop_init(struct chutney_gop *g)
{
	unsigned d;

	for (d = 0; d < 2; d++) {
		struct gop_plane *p = &g->p[d];
		u32 base = GOP_BASE(d), win = WIN_BASE(d);

		memset(p, 0, sizeof(*p));
		gop_rmw(g, base, 1, 1);
		gop_rmw(g, base, 0, 1);
		gop_rmw(g, base + 2, 0x4200, 0xff00);
		if (d == 1) {
			gop_rmw(g, base, 0x4408, 0x4508);
			gop_rmw(g, base + 0x14, 0x14, 0x3f);
		} else {
			gop_rmw(g, base, 0x4500, 0x4500);
			gop_rmw(g, base + 0x14, 8, 0x3f);
		}
		gop_rmw(g, base + 4, 0, 0xc0);
		gop_rmw(g, base + 0x1c, 1, 0x7ff);
		gop_rmw(g, base + 0x1e, 0, 0x3ff);
		gop_rmw(g, base + 0x32, 0x1f00, 0x1f00);
		gop_rmw(g, base + 0x60, 0, 0xfff);
		gop_rmw(g, base + 0x62, 0, 0xfff);
		gop_rmw(g, base + 0x64, 0, 0xfff);
		gop_rmw(g, base + 0x68, 0, 0xfff);
		gop_kick(g, base);
		hal_colorkey(g, d, false, 0, 0, 0);

		hal_enable(g, d, false);
		/* HalGopUpdateGwinParam */
		p->shadow[0] = gop_rd(g, win);
		p->shadow[1] = gop_rd(g, win + 0x10);
		gop_shadow(g, d, 0, fmt_code(d, 0) << 4, 0xf0);
		gop_rmw(g, win + 2, 0, 0xffff);
		gop_rmw(g, win + 4, 0, 0xfff);
		if (d == 1) {
			gop_rmw(g, win + 0x12, 0, 0x7ff);
			gop_rmw(g, win + 8, 0, 0xfff);
			gop_rmw(g, win + 0xa, 0, 0xfff);
			gop_rmw(g, win + 0xc, 0, 0xfff);
			gop_rmw(g, win + 0x10, 0, 0xfff);
		} else {
			gop_rmw(g, win + 0xe, 0, 0x7ff);
			gop_shadow(g, 0, 1, 0xff, 0x3fff);
			gop_rmw(g, win + 6, 0, 0xfff);
			gop_rmw(g, win + 8, 0, 0xfff);
			gop_rmw(g, win + 0xa, 0, 0xfff);
			gop_rmw(g, win + 0xc, 0, 0xfff);
		}
		gop_kick(g, win);
		p->fmt = 4;
		hal_argb1555(g, d, 0, 0);
		p->alpha1 = 0xff;
		hal_argb1555(g, d, 1, 0xff);
		p->alpha_type = GOP_ALPHA_CONSTANT;
		p->alpha0 = 0xff;
		hal_alpha(g, d, true, 0xff);
	}
}

/*
 * MHAL_RGN_GopSetBaseWindow: the plane's area on the output, dst, showing
 * src of the window. Plane 0 takes only src the size of dst and plane 1
 * only src no larger; any other pair is kept but written nowhere.
 */
int gop_set_base_window(struct chutney_gop *g, unsigned gop, const struct gop_rect *src,
			const struct gop_rect *dst)
{
	struct gop_plane *p = &g->p[gop];
	u32 base = GOP_BASE(gop);

	if (!memcmp(&p->base_src, src, sizeof(*src)) && !memcmp(&p->base_dst, dst, sizeof(*dst)))
		return 0;
	p->base_src = *src;
	p->base_dst = *dst;
	if (gop == 0) {
		if (dst->w != src->w || src->h != dst->h)
			return 0;
		gop_rmw(g, base + 0x1c, (dst->w >> 1) + 1, 0x7ff);
		gop_rmw(g, base + 0x60, src->w, 0xffff);
		gop_rmw(g, base + 0x62, src->h, 0xffff);
		gop_rmw(g, base + 0x64, src->x, 0xffff);
		gop_rmw(g, base + 0x68, src->y, 0xffff);
	} else {
		const u16 s[2] = { src->w, src->h }, t[2] = { dst->w, dst->h };
		/* the ratio and its remainder, in 1/0x1000 (_HalGopCalStrWinRatio) */
		u32 ratio[2], rem[2];
		int i;

		if (src->w > dst->w || src->h > dst->h)
			return 0;
		gop_rmw(g, base + 0x1c, (src->w >> 1) + 1, 0x7ff);
		gop_rmw(g, base + 0x60, src->w >> 1, 0xffff);
		gop_rmw(g, base + 0x62, src->h, 0xffff);
		gop_rmw(g, base + 0x64, src->x, 0xffff);
		gop_rmw(g, base + 0x68, src->y, 0xffff);
		for (i = 0; i < 2; i++) {
			if (s[i] == t[i]) {
				ratio[i] = 0x1000;
				rem[i] = 0;
			} else {
				ratio[i] = (s[i] * 0x1000u) / t[i];
				rem[i] = s[i] * 0x1000u - ratio[i] * t[i];
			}
		}
		gop_wr(g, base + 0x6a, ratio[0] & 0x1fff);
		gop_wr(g, base + 0x70, rem[0] & 0x1fff);
		gop_wr(g, base + 0x6c, ratio[1] & 0x1fff);
		gop_wr(g, base + 0x72, rem[1] & 0x1fff);
		gop_wr(g, base + 0x74, 0);
	}
	gop_kick(g, base);
	return 0;
}

/* MHAL_RGN_GopSetColorkey */
int gop_set_colorkey(struct chutney_gop *g, unsigned gop, bool en, u8 r, u8 gr, u8 b)
{
	struct gop_plane *p = &g->p[gop];

	if (p->key_en == en && p->key_r == r && p->key_g == gr && p->key_b == b)
		return 0;
	p->key_en = en;
	p->key_r = r;
	p->key_g = gr;
	p->key_b = b;
	hal_colorkey(g, gop, en, r, gr, b);
	return 0;
}

/*
 * MHAL_RGN_GopSetAlphaZeroOpaque: the GOP's alpha inversion bit, which on
 * plane 1 means the opposite except for per-pixel ARGB1555.
 */
int gop_set_alpha_zero_opaque(struct chutney_gop *g, unsigned gop, bool en, bool const_alpha,
			      unsigned fmt)
{
	bool inv = en;

	if (fmt >= 8)
		return -EINVAL;
	if (gop == 1 && (hal_fmt[drv_fmt[fmt]] != 3 || const_alpha))
		inv = !en;
	gop_rmw(g, GOP_BASE(gop), inv ? 0x8000 : 0, 0x8000);
	gop_kick(g, GOP_BASE(gop));
	return 0;
}

/* MHAL_RGN_GopGwinSetPixelFormat; a format plane 0 lacks sets code 0xf */
int gop_set_format(struct chutney_gop *g, unsigned gop, unsigned fmt)
{
	struct gop_plane *p = &g->p[gop];

	if (fmt >= 8)
		return -EINVAL;
	if (p->fmt == drv_fmt[fmt])
		return 0;
	p->fmt = drv_fmt[fmt];
	gop_shadow(g, gop, 0, fmt_code(gop, hal_fmt[p->fmt]) << 4, 0xf0);
	gop_kick(g, WIN_BASE(gop));
	return 0;
}

/*
 * MHAL_RGN_GopSetAlphaType: per-pixel or constant alpha. The constant is
 * kept only when set, so a per-pixel call with another value writes again.
 */
int gop_set_alpha_type(struct chutney_gop *g, unsigned gop, unsigned type, u8 val)
{
	struct gop_plane *p = &g->p[gop];

	if (type > GOP_ALPHA_PIXEL)
		return -EINVAL;
	if (p->alpha_type == type && p->alpha0 == val)
		return 0;
	p->alpha_type = type;
	if (type == GOP_ALPHA_CONSTANT)
		p->alpha0 = val;
	hal_alpha(g, gop, type == GOP_ALPHA_CONSTANT, val);
	return 0;
}

/* MHAL_RGN_GopSetArgb1555AlphaVal: kept for both planes, set on plane 0 only */
int gop_set_argb1555_alpha(struct chutney_gop *g, unsigned gop, unsigned level, u8 val)
{
	struct gop_plane *p = &g->p[gop];
	u8 *cur = level ? &p->alpha1 : &p->alpha0;

	if (level > 1)
		return -EINVAL;
	if (*cur == val)
		return 0;
	*cur = val;
	hal_argb1555(g, gop, level, val);
	return 0;
}

/*
 * HalGopSetGwinSize: plane 1 places its window in bytes of the format, in
 * 16 bits except for the 4- and 2-bit formats.
 */
static u32 to_bytes(u8 hal, u32 px)
{
	if (hal == 8 || hal == 9)
		return (u16)(px << 2);
	if ((hal >= 3 && hal <= 7) || (hal >= 0xa && hal <= 0xd))
		return (u16)(px << 1);
	if (hal == 1)
		return px >> 1;
	if (hal == 2)
		return px >> 2;
	return (u16)px;
}

/*
 * MHAL_RGN_GopGwinSetWindow. The position and size are kept in pixels, so
 * a format change alone leaves plane 1's byte-unit window as it was.
 */
int gop_set_window(struct chutney_gop *g, unsigned gop, u16 w, u16 h, u32 pitch, u16 x, u16 y)
{
	struct gop_plane *p = &g->p[gop];
	u32 win = WIN_BASE(gop);

	if (p->win.x != x || p->win.y != y || p->win.w != w || p->win.h != h) {
		p->win = (struct gop_rect){ x, y, w, h };
		if (gop == 0) {
			gop_rmw(g, win + 6, x, 0xfff);
			gop_rmw(g, win + 8, (u16)(w + x - 1), 0xfff);
			gop_rmw(g, win + 0xa, y, 0xfff);
			gop_rmw(g, win + 0xc, (u16)(h + y - 1), 0xfff);
		} else {
			u8 hal = hal_fmt[p->fmt];

			gop_rmw(g, win + 8, to_bytes(hal, x) >> 4, 0xfff);
			gop_rmw(g, win + 0xa, to_bytes(hal, (u32)x + w) >> 4, 0xfff);
			gop_rmw(g, win + 0xc, y, 0xfff);
			gop_rmw(g, win + 0x10, (u16)(h + y), 0xfff);
		}
		gop_kick(g, win);
	}
	if (p->pitch != pitch) {
		p->pitch = pitch;
		gop_rmw(g, win + (gop ? 0x12 : 0xe), pitch >> 4, 0x7ff);
		gop_kick(g, win);
	}
	return 0;
}

/* MHAL_RGN_GopGwinSetBuffer: the window's first pixel, in 16-byte units */
int gop_set_buffer(struct chutney_gop *g, unsigned gop, u32 miu)
{
	struct gop_plane *p = &g->p[gop];
	u32 win = WIN_BASE(gop);

	if (p->addr == miu)
		return 0;
	p->addr = miu;
	gop_rmw(g, win + 2, miu >> 4, 0xffff);
	gop_rmw(g, win + 4, miu >> 20, 0xffff);
	gop_kick(g, win);
	return 0;
}

/* MHAL_RGN_GopGwinEnable, MHAL_RGN_GopGwinDisable */
int gop_enable(struct chutney_gop *g, unsigned gop, bool on)
{
	struct gop_plane *p = &g->p[gop];

	if (p->on == on)
		return 0;
	p->on = on;
	hal_enable(g, gop, on);
	return 0;
}
