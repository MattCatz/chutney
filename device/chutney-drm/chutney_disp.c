// SPDX-License-Identifier: GPL-2.0
/*
 * The display device, as mhal.ko's DISP layers drive it. Register offsets
 * are from RIU phys 0x1F000000 (mhal's 0xFD000000 + x).
 *
 * Two interrupts come from the "sstar,disp" node: index 0 the vsync, which
 * the caller requests, and index 1 the time zones (vsync and data-enable
 * edges), which mhal took for itself and disp_create takes here; nothing
 * reads its flags but its own handler, which only acknowledges them.
 */
#include "chutney_disp.h"

#define disp_rd(d, o)	readw((d)->riu + (o))
#define disp_wr(d, o, v)	writew(v, (d)->riu + (o))

#define MACE_SRC	0x22501c	/* bit 0: video from the external path */
#define TZ_FLAG		0x225008	/* time-zone status, write 1 to clear */
#define TZ_MASK		0x22500c	/* 1 masks */
#define FRAME_COLOR	0x22526c	/* the background, RGB555 */
#define WIN_COLOR	0x225280	/* the display window's colour; bit 15 forces it */
#define CSC_CTRL	0x2252f0	/* bits 3:0 the YUV to RGB mode, bit 8 brightness on */
#define CSC_MATRIX	0x2252f4	/* 9 registers, sign-magnitude 1.12 */
#define BRI_RG		0x225318
#define BRI_B		0x22531c
#define VSYNC_FLAG	0x280a08	/* bit 0 */
#define VSYNC_MASK	0x280a30	/* bit 0: 1 masks */
#define PQ_HUE		0x280c3c	/* high bytes: the picture settings as last set */
#define PQ_SAT		0x280c7c
#define PQ_R		0x280cbc
#define PQ_G		0x280cfc
#define PQ_B		0x280d3c
#define PQ_CONTRAST	0x280d7c
#define MOPG		0x280a00	/* the MOP's global registers */
#define MOPG_DBF	0x280bfc	/* bit 8: latch the MOP's double buffer */
#define MOPG_GWIN0	0x280c00	/* window 0 (the logo's port 0) */
#define MOP_ROT		0x281a00

/* the sstar,disp clocks' rates (DrvDispIfDeviceCreateInstance's table) */
static const unsigned long disp_clk_rate[3] = { 320000000, 432000000, 216000000 };

/* tHDTVYuv2rgb and tVideoColorCorrectionMatrix */
static const s16 yuv_hdtv[9] = { 1836, 1192, 0, -547, 1192, -218, 0, 1192, 2166 };
static const s16 color_correction[9] = { 1061, -33, -3, -37, 1126, -64, -56, 20, 1059 };

/*
 * The picture settings DeviceInit applies: __HalDispIfPictureTransNonLinear
 * of the device's defaults (50 of 100 each). At hue 50 mhal's cosine and
 * sine tables give 1024 and 0.
 */
#define DEF_HUE		50
#define DEF_LEVEL	0x80
#define HUE_COS		1024
#define HUE_SIN		0

static void disp_rmw(struct chutney_disp *d, u32 off, u16 val, u16 mask)
{
	disp_wr(d, off, (disp_rd(d, off) & ~mask) | (val & mask));
}

/* ArrayMultiply: r = a x b, 0x400 = 1.0 */
static void mul3(const s16 *a, const s16 *b, s16 *r)
{
	int i, j;

	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++)
			r[i * 3 + j] = (s16)((a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] +
					      a[i * 3 + 2] * b[6 + j]) >> 10);
}

/* HalDispColorInitVar */
static void pq_init(struct disp_pq *p)
{
	static const s16 unity[9] = { 0x400, 0, 0, 0, 0x400, 0, 0, 0, 0x400 };

	memset(p, 0, sizeof(*p));
	p->r = p->g = p->b = p->contrast = p->sat = 0x80;
	p->bri_r = p->bri_g = p->bri_b = 0x80;
	p->sat_a = p->sat_b = 0x80;
	p->hue = 0x32;
	memcpy(p->yuv, unity, sizeof(unity));
	memcpy(p->sathue, unity, sizeof(unity));
	memcpy(p->con, unity, sizeof(unity));
	memcpy(p->ccm, unity, sizeof(unity));
}

/* SetVideoSatHueMatrix, for DEF_HUE */
static void pq_sathue(struct chutney_disp *d)
{
	struct disp_pq *p = &d->pq;
	int sc = p->sat * HUE_COS;
	s16 *m = p->sathue;

	m[8] = (s16)((sc * p->sat_a) >> 14);
	m[0] = (s16)((p->sat_b * sc) >> 14);
	m[1] = m[3] = m[5] = m[7] = 0;
	m[4] = 0x400;
	m[6] = (s16)((HUE_SIN * p->sat * p->sat_b) >> 14);
	m[2] = (s16)(-(p->sat * p->sat_a * HUE_SIN) >> 14);
	disp_rmw(d, PQ_HUE, p->hue << 8, 0xff00);
	disp_rmw(d, PQ_SAT, p->sat << 8, 0xff00);
}

/* SetVideoContrastMatrix */
static void pq_contrast(struct chutney_disp *d)
{
	struct disp_pq *p = &d->pq;

	p->con[0] = (s16)((p->r * p->contrast) >> 4);
	p->con[4] = (s16)((p->g * p->contrast) >> 4);
	p->con[8] = (s16)((p->b * p->contrast) >> 4);
	disp_rmw(d, PQ_R, p->r << 8, 0xff00);
	disp_rmw(d, PQ_G, p->g << 8, 0xff00);
	disp_rmw(d, PQ_B, p->b << 8, 0xff00);
	disp_rmw(d, PQ_CONTRAST, p->contrast << 8, 0xff00);
}

/* SetVideoColorMatrix and WriteColorMatrix */
static void pq_matrix(struct chutney_disp *d)
{
	struct disp_pq *p = &d->pq;
	s16 a[9], b[9];
	int i;

	mul3(p->yuv, p->sathue, a);
	mul3(p->con, a, b);
	mul3(p->ccm, b, a);
	for (i = 0; i < 9; i++) {
		u16 v = a[i];

		if ((s16)v < 0) {
			v = -v;
			if ((s16)v > 0xffe)
				v = 0xfff;
			v |= 0x1000;
		} else if ((s16)v > 0xffe) {
			v = 0xfff;
		}
		disp_wr(d, CSC_MATRIX + i * 4, v);
	}
	disp_rmw(d, CSC_CTRL, 0xb, 0xf);		/* a YUV source (HDTV): 1 is RGB */
}

/* _HalDispIfSetDeviceInit */
static void disp_hw_init(struct chutney_disp *d)
{
	struct disp_pq *p = &d->pq;

	disp_rmw(d, MACE_SRC, 1, 1);
	disp_rmw(d, FRAME_COLOR, 0x10 << 10 | 0x10, 0x7fff);
	disp_rmw(d, WIN_COLOR, 0x10 << 10 | 0x10, 0x7fff);
	disp_rmw(d, WIN_COLOR, 0x8000, 0x8000);
	if (!d->pq_ready) {
		pq_init(p);
		d->pq_ready = true;
	}
	memcpy(p->ccm, color_correction, sizeof(p->ccm));
	memcpy(p->yuv, yuv_hdtv, sizeof(p->yuv));
	/* HalDispColorAdjustHCS */
	p->sat = DEF_LEVEL;
	p->contrast = DEF_LEVEL;
	p->hue = DEF_HUE;
	pq_sathue(d);
	pq_contrast(d);
	pq_matrix(d);
	/* HalDispColorAdjustBrightness */
	p->bri_r = p->bri_g = p->bri_b = DEF_LEVEL;
	disp_rmw(d, CSC_CTRL, 0x100, 0x100);
	disp_rmw(d, BRI_RG, p->bri_r, 0xff);
	disp_rmw(d, BRI_RG, p->bri_g << 8, 0xff00);
	disp_rmw(d, BRI_B, p->bri_b, 0xff);
}

/* HalDispIrqIoCtl TIMEZONE_ENABLE for mhal's three time zones: vsync rise
 * (mask bit 3), data-enable rise (1) and fall (0) */
static void disp_tz_mask(struct chutney_disp *d, bool on)
{
	disp_rmw(d, TZ_MASK, on ? 0 : 0xb, 0xb);
}

/* DrvDispOsSetClkOn: each clock just above its rate, as mhal rounds it */
static int disp_clocks_on(struct chutney_disp *d)
{
	int i, ret;

	if (of_clk_get_parent_count(d->np) != 3)
		return -ENODEV;
	for (i = 0; i < 3; i++) {
		struct clk *c = of_clk_get(d->np, i);

		if (IS_ERR(c))
			return PTR_ERR(c);
		clk_set_rate(c, clk_round_rate(c, disp_clk_rate[i]) + 1000000);
		ret = clk_prepare_enable(c);
		if (ret) {
			clk_put(c);
			return ret;
		}
		d->clk[i] = c;
	}
	return 0;
}

/* DrvDispOsSetClkOff */
static void disp_clocks_off(struct chutney_disp *d)
{
	int i;

	if (!d->np || of_clk_get_parent_count(d->np) != 3)
		return;
	for (i = 0; i < 3; i++) {
		if (!d->clk[i])
			continue;
		clk_disable_unprepare(d->clk[i]);
		clk_put(d->clk[i]);
		d->clk[i] = NULL;
	}
}

static irqreturn_t disp_tz_isr(int irq, void *arg)
{
	disp_tz_irq(arg);
	return IRQ_HANDLED;
}

/* _DrvDispCreateTimeZoneIsr's request */
static int disp_tz_request(struct chutney_disp *d)
{
	d->tz_irq = irq_of_parse_and_map(d->np, 1);
	if (!d->tz_irq)
		return -ENODEV;
	return request_irq(d->tz_irq, disp_tz_isr, 0, "chutney-drm timezone", d);
}

static void disp_tz_free(struct chutney_disp *d)
{
	if (d->tz_irq)
		free_irq(d->tz_irq, d);
	d->tz_irq = 0;
}

/*
 * MHAL_DISP_DeviceCreateInstance. On an error the caller still calls
 * disp_destroy.
 */
int disp_create(struct chutney_disp *d)
{
	int ret;

	d->np = of_find_compatible_node(NULL, NULL, "sstar,disp");
	if (!d->np)
		return -ENODEV;
	d->vsync_irq = irq_of_parse_and_map(d->np, 0);
	if (!d->vsync_irq)
		return -ENODEV;
	ret = disp_clocks_on(d);
	if (ret)
		return ret;
	disp_hw_init(d);
	ret = disp_tz_request(d);
	if (ret)
		return ret;
	disp_tz_mask(d, true);
	return 0;
}

/* MHAL_DISP_DeviceDestroyInstance */
void disp_destroy(struct chutney_disp *d)
{
	disp_clocks_off(d);
	disp_tz_free(d);
	disp_tz_mask(d, false);
	of_node_put(d->np);
	d->np = NULL;
}

/* _DrvDispIrqTimeZoneCb */
void disp_tz_irq(struct chutney_disp *d)
{
	u16 found = disp_rd(d, TZ_FLAG) & 0xb;

	disp_wr(d, TZ_FLAG, disp_rd(d, TZ_FLAG) | found);
}

/* MHAL_DISP_EnableDevIrq */
void disp_vsync_enable(struct chutney_disp *d, bool on)
{
	disp_rmw(d, VSYNC_MASK, !on, 1);
}

/* MHAL_DISP_GetDevIrqFlag */
u32 disp_vsync_flag(struct chutney_disp *d)
{
	return disp_rd(d, VSYNC_FLAG) & 1;
}

/* MHAL_DISP_ClearDevInterrupt: mhal acknowledges by pulsing the mask bit,
 * and leaves it clear even when the interrupt was masked */
void disp_vsync_clear(struct chutney_disp *d, u32 flag)
{
	u16 bit = flag & 1;

	disp_wr(d, VSYNC_MASK, disp_rd(d, VSYNC_MASK) | bit);
	disp_wr(d, VSYNC_MASK, disp_rd(d, VSYNC_MASK) & ~bit);
}

/* MHAL_DISP_DeviceSetBackGroundColor: 0xVVYYUU, kept as RGB555 from its
 * bytes as they are (YUV black, 0x800080, is 0x10, 0, 0x10) */
void disp_set_background(struct chutney_disp *d, u32 yuv)
{
	u16 c = ((yuv >> 3) & 0x1f) << 10 | ((yuv >> 11) & 0x1f) << 5 | ((yuv >> 19) & 0x1f);

	disp_rmw(d, FRAME_COLOR, c, 0x7fff);
}

/* MHAL_DISP_DeviceEnable: the window colour forced over the picture while off */
void disp_enable(struct chutney_disp *d, bool on)
{
	disp_rmw(d, WIN_COLOR, on ? 0 : 0x8000, 0x8000);
}

/* MHAL_DISP_DeviceSetColorTempeture (HalDispColorAdjustVideoRGB): the gains
 * scale the contrast matrix; mhal ignores the offsets */
void disp_set_colortemp(struct chutney_disp *d, u8 r, u8 g, u8 b)
{
	d->pq.r = r;
	d->pq.g = g;
	d->pq.b = b;
	pq_contrast(d);
	pq_matrix(d);
}

/* HalDispMopDbBfWr */
static void mop_latch(struct chutney_disp *d)
{
	disp_rmw(d, MOPG_DBF, 0x100, 0x100);
	disp_rmw(d, MOPG_DBF, 0, 0x100);
}

/* HalDispMopgGwinEn, window 0 */
static void mop_gwin0(struct chutney_disp *d, bool on)
{
	disp_rmw(d, MOPG_GWIN0, on, 1);
	mop_latch(d);
}

/*
 * MHAL_DISP_InputPortCreateInstance for port 0 of video layer 0. Resetting
 * the MOP shows on a visible layer as torn lines.
 */
void disp_port_create(struct chutney_disp *d)
{
	static const u32 rot[4] = { 0x48, 0x88, 0xc8, 0x108 };
	int i;

	if (!d->mop_ready) {
		/* HalDispMopRotInit: the four rotation blocks */
		for (i = 0; i < 4; i++) {
			u32 r = MOP_ROT + rot[i];

			disp_rmw(d, r, 0x820, 0x3f3f);
			disp_rmw(d, r + 4, 0xa01f, 0xbfff);
			disp_rmw(d, r + 0x10, 0x801, 0x0f07);
		}
		disp_rmw(d, MOP_ROT + 4, 1, 1);		/* HalDispMopRot0DbfEn */
		disp_rmw(d, MOP_ROT + 4, 2, 2);		/* HalDispMopRot1DbfEn */
		/* HalDispMopgInit */
		disp_rmw(d, MOPG, 1, 1);			/* HalDispMopgSwReset */
		disp_rmw(d, MOPG, 0, 1);
		disp_rmw(d, MOPG + 4, 0x100, 0x100);
		disp_rmw(d, MOPG + 4, 0x200, 0x200);
		disp_rmw(d, MOPG + 4, 0x400, 0x400);		/* auto stretch window size */
		disp_rmw(d, MOPG + 4, 0x800, 0x800);
		disp_rmw(d, MOPG + 0xc, 10, 0x1f);		/* pipe delay */
		disp_rmw(d, MOPG + 0x10, 0xf8, 0xff);
		disp_rmw(d, MOPG + 0x14, 0xd0, 0xff);
		disp_rmw(d, MOPG + 0x18, 0xf0, 0xff);
		disp_rmw(d, MOPG + 0x2c, 0xf0, 0xff);
		disp_rmw(d, MOPG + 0x54, 0x80, 0x1fff);
		disp_rmw(d, MOPG + 0x100, 0x689, 0x7ff);
		mop_latch(d);
		d->mop_ready = true;
	}
	mop_gwin0(d, false);
	/* HalDispMopgSetSourceParam: 1x1 */
	disp_rmw(d, MOPG_GWIN0 + 0x2c, 0, 0x1fff);
	disp_rmw(d, MOPG_GWIN0 + 0x30, 0, 0x1fff);
	mop_latch(d);
	/* HalDispMopgSetGwinParam: at 0,0, 1x1 */
	disp_rmw(d, MOPG_GWIN0 + 0x18, 0, 0x1fff);
	disp_rmw(d, MOPG_GWIN0 + 0x1c, 0, 0x1fff);
	disp_rmw(d, MOPG_GWIN0 + 0x20, 0, 0x1fff);
	disp_rmw(d, MOPG_GWIN0 + 0x24, 0, 0x1fff);
	mop_latch(d);
}

/* MHAL_DISP_InputPortEnable(port, 0): no window left for the line buffers */
void disp_port_disable(struct chutney_disp *d)
{
	mop_gwin0(d, false);
}
