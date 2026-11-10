/* SPDX-License-Identifier: GPL-2.0 */
/* The SSD202D 2D engine (GE). */
#ifndef CHUTNEY_GE_H
#define CHUTNEY_GE_H

#define GE_NREGS	0x80

struct chutney_ge {
	void __iomem *regs;		/* the GE bank, 16-bit register N at +N*4 */
	void __iomem *clkgen;		/* RIU 0x1720: bit 0 gates the GE clock off */
	void __iomem *miu_ctrl;		/* RIU 0xdf4 */
	u16 reg[GE_NREGS];		/* every value written, by register */
	u16 tag;			/* the last tag handed out; never 0 */
	bool timed_out;			/* the last wait gave up; reported once */
	/* mi_gfx state an operation applies, as mhal keeps it between calls */
	u8 const_a, const_r, const_g, const_b;	/* the last blit's constant colour */
	bool nearest;			/* nearest-neighbour stretch */
	u16 clip_l, clip_r, clip_t, clip_b;
	u32 src_addr, dst_addr;		/* MIU, for the overlap check */
	u8 rotate;			/* quarter turns of the last operation */
	bool mirror_x, mirror_y;
};

/* GE_Format values (chutney_drm's ge_format) */
#define GE_FMT_RGB565		0x08
#define GE_FMT_ARGB1555		0x09
#define GE_FMT_ARGB4444		0x0a
#define GE_FMT_ARGB1555_DST	0x0c
#define GE_FMT_ARGB8888		0x0f
#define GE_FMT_ABGR8888		0x1f

struct ge_surface {
	u32 addr;			/* MIU */
	u16 width, height, pitch;
	u8 fmt;
};

struct ge_blit_args {
	struct ge_surface src, dst;
	u16 sx, sy, sw, sh;		/* source rect, sx/sy its first pixel read */
	u16 dx, dy, dw, dh;
	u8 src_blend, dst_blend;	/* CHUTNEY_GE_BLD_* */
	u8 blend_flags;			/* CHUTNEY_GE_BLEND_* */
	u32 const_color;		/* ARGB */
	u8 rotate;			/* quarter turns */
	bool mirror_x, mirror_y;
};

struct ge_fill_args {
	struct ge_surface dst;
	u16 x, y, w, h;
	u32 color;			/* drm_chutney_ge_fill's, as mi_gfx's QuickFill takes it */
};

/* Each returns 0, or -EINVAL for what mhal would leave undrawn or misdraw. */
void ge_hw_init(struct chutney_ge *ge, u32 queue_miu);
int ge_blit(struct chutney_ge *ge, const struct ge_blit_args *a, u16 *tag);
int ge_fill(struct chutney_ge *ge, const struct ge_fill_args *a, u16 *tag);
u16 ge_next_tag(struct chutney_ge *ge);
bool ge_tag_done(struct chutney_ge *ge, u16 tag);
void ge_irq_enable(struct chutney_ge *ge);
void ge_irq_disable(struct chutney_ge *ge);
void ge_irq_clear(struct chutney_ge *ge);

#endif
