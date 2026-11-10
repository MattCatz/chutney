/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The SSD202D's two graphics planes (GOP 0 and 1, one window each).
 * GOP 1 scales its window up to the base window; GOP 0 cannot scale.
 */
#ifndef CHUTNEY_GOP_H
#define CHUTNEY_GOP_H

/* MHAL_RGN_GopPixelFormat_e */
enum { GOP_ARGB1555 = 0, GOP_ARGB4444 = 1, GOP_I2 = 2, GOP_I4 = 3, GOP_I8 = 4, GOP_RGB565 = 5,
       GOP_ARGB8888 = 6, GOP_UV8Y8 = 7 };
enum { GOP_ALPHA_CONSTANT = 0, GOP_ALPHA_PIXEL = 1 };

struct gop_rect { u16 x, y, w, h; };

/* what mhal's driver layer keeps per GOP, to skip writes that change nothing */
struct gop_plane {
	u8 key_en, key_r, key_g, key_b;
	struct gop_rect base_src, base_dst;
	bool on;
	u8 fmt;				/* DrvGopGwinSrcFmtType_e */
	struct gop_rect win;
	u32 addr;
	u32 pitch;
	u8 alpha_type;
	u8 alpha0;			/* also the constant alpha: one byte in mhal */
	u8 alpha1;
	u16 shadow[2];			/* window registers +0 and +0x10, as last written */
};

struct chutney_gop {
	void __iomem *regs;		/* RIU 0x123100-0x1236ff */
	struct gop_plane p[2];
};

void gop_init(struct chutney_gop *g);
int gop_set_base_window(struct chutney_gop *g, unsigned gop, const struct gop_rect *src,
			const struct gop_rect *dst);
int gop_set_colorkey(struct chutney_gop *g, unsigned gop, bool en, u8 r, u8 gr, u8 b);
int gop_set_alpha_zero_opaque(struct chutney_gop *g, unsigned gop, bool en, bool const_alpha,
			      unsigned fmt);
int gop_set_format(struct chutney_gop *g, unsigned gop, unsigned fmt);
int gop_set_alpha_type(struct chutney_gop *g, unsigned gop, unsigned type, u8 val);
int gop_set_argb1555_alpha(struct chutney_gop *g, unsigned gop, unsigned level, u8 val);
int gop_set_window(struct chutney_gop *g, unsigned gop, u16 w, u16 h, u32 pitch, u16 x, u16 y);
int gop_set_buffer(struct chutney_gop *g, unsigned gop, u32 miu);
int gop_enable(struct chutney_gop *g, unsigned gop, bool on);

#endif
