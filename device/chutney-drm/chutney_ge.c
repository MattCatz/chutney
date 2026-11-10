// SPDX-License-Identifier: GPL-2.0
/*
 * The 2D engine, as mhal.ko's GE HAL drives it; the names in the comments
 * are mhal's. Every write goes to the hardware after waiting for room in the
 * command FIFO, so the order of writes is the hardware's command order.
 */
#include "chutney_ge.h"

#define hw_rd(ge, n)		readw((ge)->regs + (n) * 4)
#define hw_wr(ge, n, v)		writew(v, (ge)->regs + (n) * 4)
#define clkgen_rd(ge)		readw((ge)->clkgen)
#define clkgen_wr(ge, v)	writew(v, (ge)->clkgen)
#define miu_ctrl_rd(ge)		readw((ge)->miu_ctrl)
#define miu_ctrl_wr(ge, v)	writew(v, (ge)->miu_ctrl)
#define ge_relax()		cpu_relax()
#define ge_warn(ge, what)	do {						\
		if (!(ge)->timed_out)						\
			pr_warn("chutney_drm: GE: %s timed out\n", what);	\
		(ge)->timed_out = true;						\
	} while (0)

/*
 * mhal resets the engine after about this many polls; this gives up. After
 * one wait gives up, each poll once until one succeeds: an engine that does
 * not answer (QEMU models none) would otherwise cost every later wait this.
 */
#define GE_SPINS	0x800000

static bool ge_spun_out(struct chutney_ge *ge, unsigned *spins)
{
	return ++*spins > (ge->timed_out ? 1 : GE_SPINS);
}

/* the chip's GE_CHIP_PROPERTY */
#define GE_FOUR_PIXEL_STABLE	1	/* bFourPixelModeStable */
#define GE_SPLIT_MODE		1	/* bSupportSpiltMode */
#define GE_SCALE_SHIFT		5	/* BltDownScaleCaps.u8ShiftRangeMin */

/* GE_Flag, those mi_gfx's calls set */
#define F_OVERLAP	0x100
#define F_STRETCH	0x200
#define F_MIRROR_H	0x1000
#define F_MIRROR_V	0x2000
#define F_ROTATE	0x30000
#define F_NEAREST	0x100000

/* GE_WaitCmdQAvail: room for n commands, in the FIFO and in the queue */
static void ge_wait_cmdq(struct chutney_ge *ge, u32 n)
{
	unsigned spins = 0;

	if (hw_rd(ge, 1) & 2) {
		u32 size = 0x200u << (hw_rd(ge, 0x2a) & 7);

		if (n > size)
			n = size;
		while ((u32)(hw_rd(ge, 7) >> 11) < n)
			if (ge_spun_out(ge, &spins))
				goto out;
		while (size - n <= ((u32)(hw_rd(ge, 5) & 1) << 16 | hw_rd(ge, 4)))
			if (ge_spun_out(ge, &spins))
				goto out;
		ge->timed_out = false;
		return;
	}
	if (n > 8)
		n = 8;
	while ((u32)(hw_rd(ge, 7) >> 11) < n)
		if (ge_spun_out(ge, &spins))
			goto out;
	ge->timed_out = false;
	return;
out:
	ge_warn(ge, "command queue");
}

/* GE_WriteReg */
static void ge_wr(struct chutney_ge *ge, unsigned reg, u16 v)
{
	ge->reg[reg] = v;
	ge_wait_cmdq(ge, 1);
	hw_wr(ge, reg, v);
}

static void ge_wait_idle(struct chutney_ge *ge);

/* GE_ReadReg: the engine's own bits of the registers it updates, the
 * written value of the rest; 0x80 + N reads register N once idle */
static u16 ge_rd(struct chutney_ge *ge, unsigned reg)
{
	u16 mask;

	if (reg >= 0x80) {
		ge_wait_idle(ge);
		return hw_rd(ge, reg - 0x80);
	}
	if (reg == 0)
		mask = 1;
	else if ((reg >= 2 && reg <= 5) || (reg >= 7 && reg < 0x10) ||
		 reg == 0x28 || reg == 0x29 || reg == 0x32)
		mask = 0xffff;
	else if (reg == 0x2a)
		mask = 7;
	else
		return ge->reg[reg];
	return (ge->reg[reg] & ~mask) | (hw_rd(ge, reg) & mask);
}

/* GE_WaitIdle */
static void ge_wait_idle(struct chutney_ge *ge)
{
	unsigned spins = 0;

	ge_wr(ge, 0x32, ge->tag);
	ge_wait_cmdq(ge, 8);
	while (((hw_rd(ge, 7) & 0xff) >> 3) != 0x10)
		if (ge_spun_out(ge, &spins))
			goto out;
	while (hw_rd(ge, 7) & 1)
		if (ge_spun_out(ge, &spins))
			goto out;
	ge->timed_out = false;
	return;
out:
	ge_warn(ge, "idle");
}

/* GE_Restore_HAL_Context's list, the registers a context carries */
static const u8 ge_context_regs[] = {
	0x00, 0x01, 0x03, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a,
	0x1b, 0x1c, 0x1d, 0x1f, 0x20, 0x21, 0x26, 0x27, 0x30, 0x33, 0x34, 0x35, 0x36, 0x37,
	0x38, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45,
	0x46, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x50, 0x51, 0x52, 0x53,
	0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x59, 0x5c, 0x5d, 0x5e, 0x5f, 0x61, 0x62, 0x63,
	0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x6b, 0x6c, 0x6d, 0x6e, 0x6f, 0x70, 0x71,
	0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f,
};

/* GE_SetVCmdBuffer, a 128 KiB queue: its MIU address, five times over as
 * mhal writes it, then the size code */
static void ge_set_vcmd_buffer(struct chutney_ge *ge, u32 miu)
{
	u32 a = miu & 0x7fffffff;
	int i;

	for (i = 0; i < 5; i++) {
		ge_wr(ge, 0x29, a >> 16);
		ge_wr(ge, 0x28, a);
	}
	ge_wr(ge, 0x2a, (ge_rd(ge, 0x2a) & 0xfff8) | 4);
}

/* GE_ResetState */
static void ge_reset_state(struct chutney_ge *ge)
{
	ge_wait_idle(ge);
	ge_wr(ge, 0x00, 0x0001);
	ge_wr(ge, 0x03, 0x0000);
	ge_wr(ge, 0x62, 0x0100);
	ge_wr(ge, 0x59, 0x0040);
	ge_wr(ge, 0x11, 0xff00);
}

/* FUN_0001cc50, the interrupt control in register 0x1e: 1 clears,
 * 2 masks and 8 disables, 4 unmasks and 0x10 enables */
static void ge_int_ctrl(struct chutney_ge *ge, unsigned op)
{
	u16 v = ge_rd(ge, 0x1e);

	if (op & 1) {
		ge_wr(ge, 0x1e, v | 0x0c00);
		v &= 0xf3ff;
	}
	if (op & 2)
		v |= 0x00c0;
	if (op & 4)
		v &= 0xff3f;
	if (op & 8)
		v |= 0x0020;
	if (op & 0x10)
		v &= 0xffdf;
	ge_wr(ge, 0x1e, v);
}

/* MDrv_GE_SetVCmd_R_Thread */
static void ge_vcmd_read_threshold(struct chutney_ge *ge, u8 r)
{
	ge_wait_idle(ge);
	ge_wr(ge, 3, (ge_rd(ge, 3) & 0xf0ff) | r << 8);
}

/* MDrv_GE_SetVCmd_W_Thread */
static void ge_vcmd_write_threshold(struct chutney_ge *ge, u8 w)
{
	ge_wait_idle(ge);
	ge_wr(ge, 3, (ge_rd(ge, 3) & 0xff0f) | w << 4);
}

/* Ioctl_GFX_SetConfig's VCMDQ case */
static void ge_vcmdq_config(struct chutney_ge *ge, bool on, u32 queue_miu)
{
	u16 v;

	ge_wait_idle(ge);
	v = ge_rd(ge, 1);
	ge_wr(ge, 1, on ? v | 2 : v & 0xfffd);
	ge_wait_idle(ge);
	ge_set_vcmd_buffer(ge, queue_miu);
	ge_vcmd_read_threshold(ge, 0);
	ge_vcmd_write_threshold(ge, 0);
}

/* GE_SetOnePixelMode */
static void ge_set_one_pixel(struct chutney_ge *ge, bool on)
{
	u16 v = ge_rd(ge, 0);

	ge_wr(ge, 0, (on ? v | 0x8000 : v & 0x7fff) | 0x4000);
}

/* mi_gfx's Open. The clock is the caller's. */
void ge_hw_init(struct chutney_ge *ge, u32 queue_miu)
{
	unsigned i;
	u16 v;

	for (i = 0; i < GE_NREGS; i++)
		ge->reg[i] = 0;
	ge->tag = 1;
	ge->const_a = ge->const_r = ge->const_g = ge->const_b = 0;
	ge->nearest = false;
	ge->clip_l = ge->clip_r = ge->clip_t = ge->clip_b = 0;
	ge->src_addr = ge->dst_addr = 0;
	ge->rotate = 0;
	ge->mirror_x = ge->mirror_y = false;
	ge->timed_out = false;

	for (i = 0; i < sizeof(ge_context_regs); i++) {
		unsigned r = ge_context_regs[i];

		v = ge_rd(ge, r + 0x80);
		if (r != 0x60)
			ge_wr(ge, r, v);
	}

	/* GE_Init */
	ge_wait_idle(ge);
	clkgen_wr(ge, clkgen_rd(ge) & 0xfffe);
	if (!(ge_rd(ge, 1) & 2)) {
		ge_wr(ge, 1, ge_rd(ge, 1) | 1);
		ge_wr(ge, 0x34, 0x0909);
		ge_wr(ge, 1, ge_rd(ge, 1) | 2);
		ge_set_vcmd_buffer(ge, queue_miu);
		ge_reset_state(ge);
	}
	ge_wr(ge, 3, ge_rd(ge, 3) | 0x000d);
	ge_wr(ge, 1, ge_rd(ge, 1) | 0x8000);
	ge_wr(ge, 0x1e, 0x00c0);
	ge_wr(ge, 1, ge_rd(ge, 1) | 0x8000);	/* GE_EnableDynaClkGate */
	if (!(ge_rd(ge, 0x1e) & 0x0020))
		ge_int_ctrl(ge, 2 | 8);

	/* GE_InitCtxHalPalette */
	for (i = 0; i < 0x100; i++) {
		ge_wr(ge, 0x2f, i);
		ge_wait_idle(ge);
	}
	miu_ctrl_wr(ge, miu_ctrl_rd(ge) | 0x8000);	/* GE_SetActiveCtrlMiu1 */
	ge_vcmd_write_threshold(ge, 4);
	ge_vcmd_read_threshold(ge, 4);
	ge_set_one_pixel(ge, !GE_FOUR_PIXEL_STABLE);

	ge_vcmdq_config(ge, false, queue_miu);
	ge_vcmdq_config(ge, true, queue_miu);
}

/* MDrv_GE_SetNextTAGID */
u16 ge_next_tag(struct chutney_ge *ge)
{
	int i;

	if (++ge->tag == 0)
		ge->tag++;
	for (i = 0; i < 4; i++)
		ge_wr(ge, 0x32, ge->tag);
	return ge->tag;
}

/* GE_Tag_Finish: the engine's tag at or past this one, or the engine idle */
bool ge_tag_done(struct chutney_ge *ge, u16 tag)
{
	int cur = ge_rd(ge, 0x32), t = tag, d;

	if (cur < t)
		d = t - cur < 0x8000 ? cur - t : cur + (0x10000 - t);
	else {
		d = cur - t;
		if (d > 0x7fff)
			d -= 0x10000;
	}
	if (d < 0)
		return !(ge_rd(ge, 7) & 1);
	return true;
}

void ge_irq_enable(struct chutney_ge *ge)
{
	ge_int_ctrl(ge, 1 | 4 | 0x10);
}

void ge_irq_disable(struct chutney_ge *ge)
{
	ge_int_ctrl(ge, 2 | 8);
}

void ge_irq_clear(struct chutney_ge *ge)
{
	ge_int_ctrl(ge, 1);
}

/* GE_SetRotate */
static void ge_set_rotate(struct chutney_ge *ge, unsigned quarter_turns)
{
	ge_wr(ge, 0x59, (ge->reg[0x59] & 0xfffc) | quarter_turns);
}

/* GE_SetDFBBldConstColor */
static void ge_set_const_color(struct chutney_ge *ge)
{
	ge_wr(ge, 0x13, (ge_rd(ge, 0x13) & 0xff00) | ge->const_a);
	ge_wr(ge, 0x2c, ge->const_r << 8 | (ge->reg[0x2c] & 0x00ff));
	ge_wr(ge, 0x2c, ge->const_g | (ge->reg[0x2c] & 0xff00));
	ge_wr(ge, 0x2b, ge->const_b << 8 | (ge->reg[0x2b] & 0x00ff));
}

/* GE_GetFmtCaps' alignment: the base address and pitch of a buffer */
static int ge_align(u8 fmt)
{
	switch (fmt) {
	case GE_FMT_ARGB8888:
	case GE_FMT_ABGR8888:
		return 4;
	case GE_FMT_RGB565:
	case GE_FMT_ARGB1555:
	case GE_FMT_ARGB4444:
	case GE_FMT_ARGB1555_DST:
		return 2;
	}
	return 0;
}

static bool ge_surface_ok(const struct ge_surface *s, bool dst)
{
	int a = ge_align(s->fmt);

	if (!a || (!dst && s->fmt == GE_FMT_ARGB1555_DST) || (dst && s->fmt == GE_FMT_ARGB1555))
		return false;
	return !(s->addr & (a - 1)) && !(s->pitch & (a - 1));
}

/* the register's code for a format (mhal's table at +0xaa): ABGR8888's
 * differs from its GE_BufFmt */
static u16 ge_fmt_code(u8 fmt)
{
	return fmt == GE_FMT_ABGR8888 ? 0x1e : fmt;
}

/* MDrv_GE_SetSrcBuffer, an MIU 0 address */
static void ge_set_src(struct chutney_ge *ge, const struct ge_surface *s)
{
	ge_wr(ge, 0x34, (ge_rd(ge, 0x34) & 0xffe0) | ge_fmt_code(s->fmt));
	ge->src_addr = s->addr;
	ge_wr(ge, 0x1f, ge_rd(ge, 0x1f) & 0xdfff);
	ge_wr(ge, 0x20, s->addr);
	ge_wr(ge, 0x21, s->addr >> 16);
	ge_wr(ge, 0x30, s->pitch);
}

/* MDrv_GE_SetDstBuffer */
static void ge_set_dst(struct chutney_ge *ge, const struct ge_surface *s)
{
	ge_wr(ge, 0x34, (ge_rd(ge, 0x34) & 0xe0ff) | ge_fmt_code(s->fmt) << 8);
	ge->dst_addr = s->addr;
	ge_wr(ge, 0x1f, ge_rd(ge, 0x1f) & 0xbfff);
	ge_wr(ge, 0x26, s->addr);
	ge_wr(ge, 0x27, s->addr >> 16);
	ge_wr(ge, 0x33, s->pitch);
}

/* MApi_GFX_SetClip_U02 */
static void ge_set_clip(struct chutney_ge *ge, const struct ge_surface *d)
{
	ge->clip_l = 0;
	ge->clip_t = 0;
	ge->clip_r = d->width - 1;
	ge->clip_b = d->height - 1;
	ge_wr(ge, 0x55, ge->clip_l);
	ge_wr(ge, 0x57, ge->clip_t);
	ge_wr(ge, 0x56, ge->clip_r);
	ge_wr(ge, 0x58, ge->clip_b);
}

/* FUN_00018202's DFB, alpha and colour-key steps */
static void ge_set_blend(struct chutney_ge *ge, u8 src_op, u8 dst_op, u8 flags)
{
	u16 v;

	ge_wr(ge, 0, ge_rd(ge, 0) | 0x0400);			/* GE_EnableDFBBld */
	ge_wr(ge, 0x2a, dst_op << 12 | src_op << 8 | (ge_rd(ge, 0x2a) & 0xff));
	ge_set_const_color(ge);
	ge_wr(ge, 0x2b, (ge->reg[0x2b] & 0xff00) | flags);	/* GE_SetDFBBldFlags */

	ge_wr(ge, 0x13, ge->const_a);				/* MDrv_GE_SetAlphaConst */
	ge_wr(ge, 0x12, ge_rd(ge, 0x12) & 0xe0ff);		/* GE_SetAlpha(ALPHA_CONST) */
	v = ge_rd(ge, 0);					/* MDrv_GE_SetAlphaBlend */
	ge_wr(ge, 0x11, ge_rd(ge, 0x11) & 0xfff0);
	ge_wr(ge, 0, v | 4);

	ge_wr(ge, 0x1c, ge_rd(ge, 0x1c) & 0xfffa);		/* MDrv_GE_SetSrcColorKey */
	ge_wr(ge, 0, ge_rd(ge, 0) & 0xffb7);
	ge_wr(ge, 0x1c, ge_rd(ge, 0x1c) | 0x000a);		/* MDrv_GE_SetDstColorKey */
	ge_wr(ge, 0, ge_rd(ge, 0) & 0xff6f);
}

/* FUN_00019520: a rect wholly outside the clip */
static bool ge_clipped(struct chutney_ge *ge, unsigned x0, unsigned y0, unsigned x1, unsigned y1)
{
	return (x0 < ge->clip_l && x1 < ge->clip_l) || (ge->clip_r < x0 && ge->clip_r < x1) ||
	       (y0 < ge->clip_t && y1 < ge->clip_t) || (ge->clip_b < y0 && ge->clip_b < y1);
}

/* GE_Divide2Fixed */
static u32 ge_div_fixed(u16 x, u16 y, unsigned n_int, unsigned n_frac)
{
	unsigned neg = 0;
	u32 q, ux = x, uy = y;

	if (!x)
		return 0;
	if (x & 0x8000) {
		ux = (u16)-x;
		neg = 1;
	}
	if (y & 0x8000) {
		uy = (u16)-y;
		neg++;
	}
	q = uy ? (ux << n_frac) / uy : 0;
	if (neg & 1)
		q = -q;
	return q & ((1u << (n_int + 1 + n_frac)) - 1);
}

struct ge_scale { u32 x, y, init_x, init_y; };

/* GE_CalcBltScaleRatio */
static void ge_calc_scale(u16 sw, u16 sh, u16 dw, u16 dh, struct ge_scale *s)
{
	s->x = sw < (u32)dw << GE_SCALE_SHIFT ? ge_div_fixed(sw, dw, GE_SCALE_SHIFT, 12) : 0xffffffff;
	s->y = sh < (u32)dh << GE_SCALE_SHIFT ? ge_div_fixed(sh, dh, GE_SCALE_SHIFT, 12) : 0xffffffff;
	s->init_x = ge_div_fixed(sw - dw, dw << 1, 0, 12);
	s->init_x = sw < dw ? s->init_x | 0x1000 : s->init_x & ~0x1000u;
	s->init_y = ge_div_fixed(sh - dh, dh << 1, 0, 12);
	s->init_y = sh < dh ? s->init_y | 0x1000 : s->init_y & ~0x1000u;
}

/* GE_SetBltScaleRatio: a stretch past the engine's range is narrowed to
 * it (the destination shrinks, as mhal's bIsComp does) */
static void ge_set_scale(struct chutney_ge *ge, u32 flags, u16 sw, u16 sh, u16 *dw, u16 *dh)
{
	struct ge_scale s = { 0x1000, 0x1000, 0, 0 };

	if (flags & F_STRETCH) {
		if ((int)((u32)*dw << GE_SCALE_SHIFT) <= sw - 1)
			*dw = ((sw - 1) >> GE_SCALE_SHIFT) + 1;
		if ((int)((u32)*dh << GE_SCALE_SHIFT) <= sh - 1)
			*dh = ((sh - 1) >> GE_SCALE_SHIFT) + 1;
		ge_calc_scale(sw, sh, *dw, *dh, &s);
	}
	ge_wr(ge, 0x64, s.x);
	ge_wr(ge, 0x65, s.y);
	ge_wr(ge, 0x5e, s.init_x);
	ge_wr(ge, 0x5f, s.init_y);
	ge_wr(ge, 0x5e, (ge->reg[0x5e] & 0x7fff) | (u16)((s.x >> 16) << 15));
	ge_wr(ge, 0x5f, (ge->reg[0x5f] & 0x7fff) | (u16)((s.y >> 16) << 15));
}

/* HAL_GE_AdjustDstWin: the window's right edge kept inside the clip */
static void ge_adjust_dst_win(struct chutney_ge *ge, bool x_inverted)
{
	u16 v;

	if (!x_inverted) {
		v = ge->reg[0x56];
		if (ge->reg[0x6a] <= v)
			return;
	} else {
		v = ge->reg[0x55];
		if (v <= ge->reg[0x6a])
			return;
	}
	ge_wr(ge, 0x6a, v);
}

/* MDrv_GE_SetDither(0) where mhal turns dither off: the same format, or
 * 1555 to and from its destination variant */
static void ge_dither_off_if_same(struct chutney_ge *ge)
{
	u16 v = ge_rd(ge, 0x34);
	unsigned sf = v & 0x1f, df = (v >> 8) & 0x1f;

	if (sf == df || (sf == GE_FMT_ARGB1555 && df == GE_FMT_ARGB1555_DST) ||
	    (sf == GE_FMT_ARGB1555_DST && df == GE_FMT_ARGB1555))
		ge_wr(ge, 0, ge_rd(ge, 0) & 0xfffd);
}

/* MDrv_GE_BitBltEX for mi_gfx's flags; -EINVAL where it draws nothing */
static int ge_bitblt(struct chutney_ge *ge, u16 sx, u16 sy, u16 sw, u16 sh,
		     u16 dx, u16 dy, u16 dw, u16 dh, u32 flags)
{
	u16 ctrl1, fire, v0, rot, win_x0, win_y0, win_x1, win_y1, src_x, src_y, bottom, right, t;
	struct ge_scale caps;
	bool overlap = false;

	if (!sw || !sh || !dw || !dh)
		return -EINVAL;
	if (ge_clipped(ge, dx, dy, (u16)(dx + dw - 1), (u16)(dy + dh - 1)) && !(flags & F_ROTATE))
		return -EINVAL;
	if ((flags & F_OVERLAP) && ge->src_addr == ge->dst_addr &&
	    dx <= sx + sw - 1 && sx <= dx + dw - 1 && dy <= sy + sh - 1 && sy <= dy + dh - 1)
		overlap = true;

	ge_set_rotate(ge, 0);
	ctrl1 = ge_rd(ge, 1) & 0xffaf;
	if (flags & F_STRETCH) {
		fire = flags & F_NEAREST ? 0xc000 : 0x8000;
		ctrl1 |= 0x10;
	} else {
		if (sw != dw || sh != dh)
			return -EINVAL;
		fire = 0;
	}
	ge_set_scale(ge, flags, sw, sh, &dw, &dh);

	src_x = sx;
	src_y = sy;
	win_x0 = dx;
	win_y0 = dy;
	right = dw + dx - 1;
	bottom = dh + dy - 1;
	if (overlap) {
		t = right;
		if (sx < dx) {
			fire |= 0x280;
			src_x = sx + sw - 1;
			t = dx;
			win_x0 = right;
		}
		right = t;
		if (sy < dy) {
			fire |= 0x500;
			src_y = sy + sh - 1;
			win_y0 = bottom;
			bottom = dy;
		}
	}
	if (flags & F_MIRROR_H)
		fire |= 0x80;
	if (flags & F_MIRROR_V)
		fire |= 0x100;
	win_x1 = right;
	win_y1 = bottom;
	if (flags & F_ROTATE)
		ge_set_rotate(ge, (flags >> 16) & 3);
	ge_wr(ge, 0x68, win_x0);
	ge_wr(ge, 0x69, win_y0);
	ge_wr(ge, 0x6a, win_x1);
	ge_wr(ge, 0x6b, win_y1);
	ge_wr(ge, 0x6c, src_x);
	ge_wr(ge, 0x6d, src_y);
	ge_wr(ge, 0x6e, sw);
	ge_wr(ge, 0x6f, sh);

	/* the window again for the turn: the engine walks it rotated */
	rot = ge_rd(ge, 0x59) & 3;
	switch (rot) {
	case 0:
		if (overlap)
			break;
		ge_wr(ge, 0x68, win_x0);
		ge_wr(ge, 0x6a, dw + win_x0 - 1);
		ge_wr(ge, 0x69, win_y0);
		ge_wr(ge, 0x6b, dh + win_y0 - 1);
		break;
	case 1:
		ge_wr(ge, 0x68, dh + win_x0 - 1);
		ge_wr(ge, 0x69, win_y0);
		ge_wr(ge, 0x6a, dw - 2 + win_x0 + dh);
		ge_wr(ge, 0x6b, dh + win_y0 - 1);
		break;
	case 2:
		ge_wr(ge, 0x68, dw + win_x0 - 1);
		ge_wr(ge, 0x69, dh + win_y0 - 1);
		ge_wr(ge, 0x6a, win_x0 + dw * 2 - 2);
		ge_wr(ge, 0x6b, win_y0 + dh * 2 - 2);
		break;
	case 3:
		ge_wr(ge, 0x68, win_x0);
		ge_wr(ge, 0x69, dw + win_y0 - 1);
		ge_wr(ge, 0x6a, dw + win_x0 - 1);
		ge_wr(ge, 0x6b, dw - 2 + win_y0 + dh);
		break;
	}

	t = ctrl1 | (ge_rd(ge, 1) & 0xf);
	if (GE_SPLIT_MODE)
		t |= 0x4000;
	ge_wr(ge, 1, t);

	/* GE_NonOnePixelModeCaps: one-pixel mode for a fractional start */
	v0 = ge_rd(ge, 0);
	ge_calc_scale(sw, sh, dw, dh, &caps);
	if (!(caps.init_x < 0x1000 && caps.init_y < 0x1000 && GE_FOUR_PIXEL_STABLE)) {
		if (!(v0 & 0x8000))
			ge_set_one_pixel(ge, true);
	} else if (v0 & 0x8000) {
		ge_set_one_pixel(ge, false);
	}

	/* HAL_GE_EnableCalcSrc_WidthHeight: the engine derives the source size
	 * unless it scales or turns */
	if (((flags & F_STRETCH) && (ge_rd(ge, 0x64) != 0x1000 || ge_rd(ge, 0x65) != 0x1000)) ||
	    rot) {
		ge_wr(ge, 0, ge_rd(ge, 0) & 0xdfff);
		if (!rot)
			ge_adjust_dst_win(ge, fire & 0x200);
	} else {
		t = ge_rd(ge, 0);
		if (t & 0x4000)
			ge_wr(ge, 0, t | 0x2000);
		ge_adjust_dst_win(ge, fire & 0x200);
	}
	ge_dither_off_if_same(ge);
	ge_wr(ge, 0x60, fire | 0x40);
	ge_set_one_pixel(ge, v0 & 0x8000);
	return 0;
}

/*
 * mi_gfx's BitBlit with both colour keys off: MApi_GFX_BitBlt's state, the
 * constant colour again (Ioctl_GFX_BitBlt), then MApi_GFX_BitBlt_U02.
 */
int ge_blit(struct chutney_ge *ge, const struct ge_blit_args *a, u16 *tag)
{
	u32 flags;
	int ret;

	if (!ge_surface_ok(&a->src, false) || !ge_surface_ok(&a->dst, true))
		return -EINVAL;
	ge_set_src(ge, &a->src);
	ge_set_dst(ge, &a->dst);
	ge_set_clip(ge, &a->dst);
	ge->const_b = a->const_color;
	ge->const_g = a->const_color >> 8;
	ge->const_r = a->const_color >> 16;
	ge->const_a = a->const_color >> 24;
	ge_set_blend(ge, a->src_blend, a->dst_blend, a->blend_flags);
	ge->mirror_x = a->mirror_x;
	ge->mirror_y = a->mirror_y;
	ge->rotate = a->rotate & 3;
	ge_set_const_color(ge);

	/* MApi_GFX_BitBlt_U02 */
	flags = (a->sw != a->dw || a->sh != a->dh) ? F_STRETCH : 0;
	flags |= (ge->mirror_x ? F_MIRROR_H : 0) | (ge->mirror_y ? F_MIRROR_V : 0) |
		 (u32)ge->rotate << 16 | (ge->nearest ? F_NEAREST : 0);
	if (!(flags & (F_STRETCH | F_MIRROR_H | F_MIRROR_V | F_ROTATE)))
		flags |= F_OVERLAP;
	ret = ge_bitblt(ge, a->sx, a->sy, a->sw, a->sh, a->dx, a->dy, a->dw, a->dh, flags);
	if (ret)
		return ret;
	*tag = ge_next_tag(ge);
	return 0;
}

/*
 * mi_gfx's QuickFill: ONE, ZERO with the last blit's constant colour; then
 * MDrv_GE_FillRect without a gradient.
 */
int ge_fill(struct chutney_ge *ge, const struct ge_fill_args *a, u16 *tag)
{
	u16 v;

	if (!ge_surface_ok(&a->dst, true))
		return -EINVAL;
	ge_set_dst(ge, &a->dst);
	ge_set_clip(ge, &a->dst);
	ge_set_blend(ge, 1, 0, 0);
	ge->mirror_x = ge->mirror_y = false;
	ge->rotate = 0;
	ge_set_const_color(ge);

	if (!a->w || !a->h ||
	    ge_clipped(ge, a->x, a->y, (u16)(a->x + a->w - 1), (u16)(a->y + a->h - 1)))
		return -EINVAL;
	ge_set_rotate(ge, 0);
	v = ge_rd(ge, 1);
	if (GE_SPLIT_MODE)
		v &= 0xbfff;
	ge_wr(ge, 1, v & 0xffaf);
	ge_wr(ge, 0x68, a->x);
	ge_wr(ge, 0x69, a->y);
	ge_wr(ge, 0x6a, a->x + a->w - 1);
	ge_wr(ge, 0x6b, a->y + a->h - 1);
	if (GE_FOUR_PIXEL_STABLE) {
		ge_wr(ge, 0x6e, a->w);
		ge_wr(ge, 0x6f, a->h);
		v = ge_rd(ge, 0x34) & 0x1f00;
		ge_wr(ge, 0x34, v | v >> 8);
	}
	ge_wr(ge, 0x70, a->color);
	ge_wr(ge, 0x71, a->color >> 16);
	ge_adjust_dst_win(ge, false);
	ge_wr(ge, 0x60, 0x30);
	*tag = ge_next_tag(ge);
	return 0;
}
