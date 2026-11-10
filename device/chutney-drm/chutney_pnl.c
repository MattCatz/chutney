// SPDX-License-Identifier: GPL-2.0
/*
 * The panel output, as mhal.ko's PNL layers drive it; the names in the
 * comments are mhal's. The arithmetic is mhal's, in its widths: u16 sums
 * wrap, u32 products wrap.
 */
#include "chutney_pnl.h"
#include "panel_k101.h"

#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/string.h>
extern int mdrv_padmux_active(void);	/* the vendor kernel's padmux driver */
#define rd16(p, a)	readw((p)->riu + ((a) - 0x1F000000))
#define wr16(p, a, v)	writew(v, (p)->riu + ((a) - 0x1F000000))
#define rd32(p, a)	readl((p)->riu + ((a) - 0x1F000000))
#define wr32(p, a, v)	writel(v, (p)->riu + ((a) - 0x1F000000))
#define pnl_msleep(ms)	msleep(ms)
#define pnl_usleep(us)	usleep_range(us, (us) + 1)
#define padmux_active()	mdrv_padmux_active()

#define PNL_LINK_MIPI_DSI_HAL	11

#define TG_SWRST	0x1F225000	/* bits 15:8 */
#define TG_FIFO_RST	0x1F2250C0
#define TG_DSI_MODE	0x1F2250C8
#define TG_EXT_HS	0x1F225240
#define TG_HTT		0x1F225244
#define TG_VTT		0x1F225248
#define TG_HSYNC_ST	0x1F22524C
#define TG_HSYNC_END	0x1F225250
#define TG_VSYNC_ST	0x1F225254
#define TG_VSYNC_END	0x1F225258
#define TG_HFDE_ST	0x1F22525C
#define TG_HFDE_END	0x1F225260
#define TG_VFDE_ST	0x1F225264
#define TG_VFDE_END	0x1F225268
#define TG_HDE_ST	0x1F225270
#define TG_HDE_END	0x1F225274
#define TG_VDE_ST	0x1F225278
#define TG_VDE_END	0x1F22527C
#define TG_DITHER	0x1F2253D8
#define TG_RGB		0x1F2253F8	/* swap 5:0, mode 7:6, MSB/LSB swap 8 */
#define LPLL_SKEW	0x1F206710	/* bits 15:8 */
#define LPLL_SET_LO	0x1F206720
#define LPLL_SET_HI	0x1F206724
#define LPLL_SSC_STEP	0x1F206738	/* bit 15: SSC on */
#define LPLL_SSC_SPAN	0x1F20673C
#define CLK_SC_PIXEL	0x1F20718C
#define CHIP_PADS	0x1F203C24
#define TTL_PAD_IE	0x1F203CE0
#define CHIP_REV	0x1F003D9C
#define TTL_DSI_CTRL	0x1F00400C
#define TTL_DSI_STRAP	0x1F004014
#define DPHY_BASE	0x1F2A5000
#define DPHY_CH0	0x1F2A5018	/* the five lanes: +0, +0x10, +0x20, +0x70, +0x7c */
#define DSI_CLK		0x1F345200
#define DSI_STATUS	0x1F34520C	/* bit 1: the command sent */
#define DSI_RESET	0x1F345210
#define DSI_CTRL	0x1F345214
#define DSI_LANES	0x1F345218
#define DSI_HACT	0x1F34521C
#define DSI_VSA		0x1F345220
#define DSI_VBP		0x1F345224
#define DSI_VFP		0x1F345228
#define DSI_VACT	0x1F34522C
#define DSI_HSA		0x1F345250
#define DSI_HBP		0x1F345254
#define DSI_HFP		0x1F345258
#define DSI_BLLP	0x1F34525C
#define DSI_CMD_WORDS	0x1F345260
#define DSI_HS_CLK	0x1F345304
#define DSI_PHY_TIM	0x1F345310
#define DSI_CMD_FIFO	0x1F345400

/* DrvPnlOsSetClkOn: each clock's parent, by index */
static const u8 pnl_clk_parent[PNL_NCLK] = { 1, 1, 10, 0, 1 };

/* the LPLL for a DSI link: u16LoopGainDsi, u16LoopDivDsi, LPLLSettingTBL */
static const u16 lpll_gain[7] = { 16, 8, 4, 2, 1, 1, 1 };
static const u16 lpll_div[7] = { 1, 1, 1, 1, 1, 1, 1 };
static const struct { u32 reg; u16 val; } lpll_tbl[7][6] = {
#define LPLL_ROW(a, c, d) { { 0x1F206700, a }, { 0x1F206704, 0x420 }, { 0x1F206708, c }, \
			    { 0x1F20670C, d }, { 0x1F206728, 1 }, { 0x1F20672C, 0 } }
	LPLL_ROW(0x2201, 0x41, 0), LPLL_ROW(0x2201, 0x42, 1), LPLL_ROW(0x2201, 0x43, 2),
	LPLL_ROW(0x2201, 0x83, 3), LPLL_ROW(0x2301, 0xf1, 3), LPLL_ROW(0x2301, 0xf2, 3),
	LPLL_ROW(0x2301, 0xf3, 3),
#undef LPLL_ROW
};

static const u16 dphy_lane[5] = { 0x00, 0x10, 0x20, 0x70, 0x7c };

/* the DSI command FIFO's poll: mhal gives up after this many 1 us sleeps */
#define DSI_SPINS	255

static void rmw16(struct chutney_pnl *p, u32 a, u16 val, u16 mask)
{
	wr16(p, a, (rd16(p, a) & ~mask) | (val & mask));
}

static void rmw32(struct chutney_pnl *p, u32 a, u32 val, u32 mask)
{
	wr32(p, a, (rd32(p, a) & ~mask) | (val & mask));
}

/* a u32 division the way the kernel's __aeabi_uidiv takes a zero divisor */
static u32 udiv(u32 a, u32 b)
{
	return b ? a / b : 0;
}

static u32 umod(u32 a, u32 b)
{
	return b ? a % b : a;
}

/* (n * 1000) / d, rounded up when n is not a multiple of d: mhal's ns-to-cycles */
static u32 cycles(u32 n, u32 d)
{
	return udiv(n * 1000, d) + (umod(n, d) != 0);
}

static unsigned lane_count(u32 lanes)
{
	return lanes == 4 || lanes == 3 || lanes == 2 ? lanes : 1;
}

/* HalPnlSetClkScPixel: the scaler's pixel clock for rate Hz; bit 0 gates it */
static void clk_sc_pixel(struct chutney_pnl *p, bool en, u32 rate)
{
	static const u32 top[12] = { 9000000, 36000000, 54000000, 72000000, 86000000, 108000000,
				     123000000, 144000000, 172000000, 192000000, 216000000,
				     240000000 };
	static const u8 code[13] = { 0x3c, 0x38, 0x24, 0x20, 0x1c, 0x18, 0x14, 0x10, 0x0c, 0x08,
				     0x04, 0x00, 0x3c };
	u16 c;
	int i;

	if (rate == 10) {
		c = 0x28;
	} else {
		for (i = 0; i < 12 && rate > top[i]; i++)
			;
		c = code[i];
	}
	wr16(p, CLK_SC_PIXEL, c | (rd16(p, CLK_SC_PIXEL) & 0xffc0) | (en ? 0 : 1));
}

/*
 * MhalPnlCreateInstance: the five clocks onto their parents and on, then
 * HalPnlGetTtlMipiDsiSupported's strap check (_HalPnlIfSetInitConfig).
 */
static int pnl_clk_on(struct chutney_pnl *p)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "sstar,pnl");
	int i, ret = 0;

	if (!np)
		return -ENODEV;
	if (of_clk_get_parent_count(np) != PNL_NCLK) {
		of_node_put(np);
		return -ENODEV;
	}
	for (i = 0; i < PNL_NCLK; i++) {
		struct clk *clk = of_clk_get(np, i);
		struct clk_hw *parent;

		if (IS_ERR(clk)) {
			ret = PTR_ERR(clk);
			break;
		}
		parent = clk_hw_get_parent_by_index(__clk_get_hw(clk), pnl_clk_parent[i]);
		if (parent)
			clk_set_parent(clk, parent->clk);
		/* mhal goes on without a clock that does not start */
		if (clk_prepare_enable(clk)) {
			pr_warn("chutney_drm: panel clock %d did not start\n", i);
			clk_put(clk);
			continue;
		}
		p->clk[i] = clk;
	}
	of_node_put(np);
	if (ret)
		pnl_destroy(p);
	return ret;
}

int pnl_create(struct chutney_pnl *p, u32 link)
{
	u16 v;
	int ret;

	p->link = link;
	p->have_param = p->have_dsi = false;
	memset(&p->par, 0, sizeof(p->par));
	memset(&p->dsi, 0, sizeof(p->dsi));
	ret = pnl_clk_on(p);
	if (ret)
		return ret;
	rmw16(p, TTL_DSI_CTRL, 0, 0x100);
	v = rd16(p, TTL_DSI_STRAP);
	if (((v >> 5 & 3) == 0 || (v >> 5 & 3) == 3) && ((v >> 3 & 3) == 0 || (v >> 3 & 3) == 3) &&
	    (v & 7) == 1)
		clk_sc_pixel(p, false, 192000000);
	return 0;
}

/* MhalPnlDestroyInstance: the clocks off (DrvPnlOsSetClkOff) */
void pnl_destroy(struct chutney_pnl *p)
{
	int i;

	for (i = 0; i < PNL_NCLK; i++) {
		if (!p->clk[i])
			continue;
		clk_disable_unprepare(p->clk[i]);
		clk_put(p->clk[i]);
		p->clk[i] = NULL;
	}
}

/*
 * __HalPnlIfSetLpllConfig for a DSI link: the pixel PLL for the DSI byte
 * rate, at mhal's fixed 858x525 while sending commands (lp) and at the
 * stream's own size after. A rate past the PLL's ranges writes nothing.
 */
static void pnl_lpll(struct chutney_pnl *p, bool lp)
{
	unsigned lanes = lane_count(p->dsi.lanes);
	u32 bpp = p->dsi.fmt == 3 ? 24 : p->dsi.fmt == 0 ? 16 : 18;
	u32 h, v, dclk, ratio;
	unsigned idx;
	int i;

	if (!p->have_dsi)
		return;
	if (lp) {
		h = 0x35a;
		v = 0x20d;
	} else {
		h = (u16)(p->dsi.hpw + p->dsi.hbp + p->dsi.hfp + p->dsi.hact);
		v = (u16)(p->dsi.vpw + p->dsi.vbp + p->dsi.vfp + p->dsi.vact);
	}
	dclk = p->dsi.fps * v * h * bpp / lanes;
	/* HalPnlGetLpllIdx, in mhal's wrapping u32 range tests */
	if (dclk <= 100000000)
		return;
	if (dclk - 100000001 <= 99999999)
		idx = 3;
	else if (dclk - 200000001 <= 199999999)
		idx = 2;
	else if (dclk - 400000001 <= 399999999)
		idx = 1;
	else if (dclk - 800000001 <= 699999999)
		idx = 0;
	else
		return;
	ratio = (u32)(lpll_gain[idx] * 0xd800000u) / lpll_div[idx];
	ratio = udiv(ratio, dclk / 1000000);
	/* HalPnlDumpLpllSetting, HalPnlSetLpllSet */
	for (i = 0; i < 6; i++)
		wr16(p, lpll_tbl[idx][i].reg, lpll_tbl[idx][i].val);
	wr16(p, LPLL_SET_LO, (u16)ratio);
	wr16(p, LPLL_SET_HI, (u8)(ratio >> 16));
}

/* HalPnlSetVSyncSt and the rest: 13-bit fields */
static void tg_set(struct chutney_pnl *p, u32 a, u16 v)
{
	wr16(p, a, (rd16(p, a) & 0xe000) | (v & 0x1fff));
}

/* __HalPnlIfSetTimeGenConfig, for a DSI link */
static void pnl_timegen(struct chutney_pnl *p)
{
	u16 vs = (u16)((p->par.vstart ? p->par.vstart : p->par.vtotal) - p->par.vsw - p->par.vbp);
	u16 hs = (u16)((p->par.hstart ? p->par.hstart : p->par.htotal) - p->par.hsw - p->par.hbp);
	u16 hst = p->par.hstart > 0x3a ? p->par.hstart - 0x3a : p->par.hstart;

	tg_set(p, TG_VSYNC_ST, vs);
	tg_set(p, TG_VSYNC_END, p->par.vsw + vs - 1);
	tg_set(p, TG_VFDE_ST, p->par.vstart + 1);
	tg_set(p, TG_VFDE_END, p->par.height + p->par.vstart);
	tg_set(p, TG_VDE_ST, p->par.vstart + 1);
	tg_set(p, TG_VDE_END, p->par.height + p->par.vstart);
	tg_set(p, TG_VTT, p->par.vtotal);
	tg_set(p, TG_HSYNC_ST, hs);
	tg_set(p, TG_HSYNC_END, p->par.hsw + hs - 1);
	tg_set(p, TG_HFDE_ST, hst);
	tg_set(p, TG_HFDE_END, p->par.width + hst - 1);
	tg_set(p, TG_HDE_ST, hst);
	tg_set(p, TG_HDE_END, p->par.width + hst - 1);
	tg_set(p, TG_HTT, p->par.htotal - 1);
	/* HalPnlSetSwReste, HalPnlSetFifoRest */
	wr16(p, TG_SWRST, 1 << 8 | (rd16(p, TG_SWRST) & 0xff));
	rmw16(p, TG_FIFO_RST, 1, 1);
	rmw16(p, TG_FIFO_RST, 0, 1);
	wr16(p, TG_SWRST, rd16(p, TG_SWRST) & 0xff);
}

/* a channel number as _DrvPnlIfTransParamToHal takes it: 0-4, else 4 */
static u32 pnl_ch(u32 c)
{
	return c <= 4 ? c : 4;
}

/* HalPnlSetRgbSwap's field for one channel (E_HAL_PNL_RGB_SWAP_*: 0, B 1, G 2, R 3) */
static u16 rgb_code(u8 c)
{
	return c >= 1 && c <= 3 ? c : 0;
}

/* MhalPnlSetParamConfig (the clock and sync inversions are no-ops in mhal) */
int pnl_set_param(struct chutney_pnl *p, const struct pnl_param *a)
{
	u32 link = a->eLinkType <= 11 ? a->eLinkType : 0;
	u8 r = a->u8SwapOdd_RG, g = a->u8SwapEven_RG, b = a->u8SwapOdd_GB;
	bool ssc;

	/* _DrvPnlIfTransParamToHal, _HalPnlIfGetInfoParamConfig */
	p->have_param = true;
	p->par.dither = a->u8Dither;
	p->par.link = link;
	p->par.swap_odd_rg = r == 1 ? 3 : r == 2 ? 2 : r == 3 ? 1 : 3;
	p->par.swap_even_rg = g == 1 ? 3 : g == 3 ? 1 : 2;
	p->par.swap_odd_gb = b == 1 ? 3 : b == 2 ? 2 : 1;
	p->par.swap_even_gb = a->u8SwapEven_GB;
	p->par.out_fmt = a->eOutputFormatBitMode <= 2 ? a->eOutputFormatBitMode : 3;
	p->par.ch[0] = pnl_ch(a->eCh0);
	p->par.ch[1] = pnl_ch(a->eCh1);
	p->par.ch[2] = pnl_ch(a->eCh2);
	p->par.ch[3] = pnl_ch(a->eCh3);
	p->par.ch[4] = pnl_ch(a->eCh4);
	p->par.hsw = a->u16HSyncWidth;
	p->par.hbp = a->u16HSyncBackPorch;
	p->par.vsw = a->u16VSyncWidth;
	p->par.vbp = a->u16VSyncBackPorch;
	p->par.hstart = a->u16HStart;
	p->par.vstart = a->u16VStart;
	p->par.width = a->u16Width;
	p->par.height = a->u16Height;
	p->par.htotal = a->u16HTotal;
	p->par.vtotal = a->u16VTotal;
	p->par.ssc_step = a->u16SpreadSpectrumStep;
	p->par.ssc_span = a->u16SpreadSpectrumSpan;
	if (p->have_dsi)
		memcpy(p->dsi.ch, p->par.ch, sizeof(p->dsi.ch));
	/* mhal refuses a link other than the instance's; only DSI's is ported */
	if (p->link != link || link != PNL_LINK_MIPI_DSI_HAL)
		return -EINVAL;

	/* _HalPnlIfSetParamConfig */
	pnl_timegen(p);
	wr16(p, TG_RGB, rgb_code(p->par.swap_odd_gb) | rgb_code(p->par.swap_even_rg) << 2 |
			 rgb_code(p->par.swap_odd_rg) << 4 | (rd16(p, TG_RGB) & 0xffc0));
	rmw16(p, TG_RGB, p->par.swap_even_gb ? 0x100 : 0, 0x100);
	pnl_lpll(p, false);
	/* __HalPnlIfSetSscConfig */
	ssc = p->par.ssc_span && p->par.ssc_step;
	wr16(p, LPLL_SSC_STEP, (rd16(p, LPLL_SSC_STEP) & 0x7fff) | (ssc ? 0x8000 : 0));
	rmw16(p, LPLL_SSC_STEP, p->par.ssc_step, 0xfff);
	rmw16(p, LPLL_SSC_SPAN, p->par.ssc_span, 0x3fff);
	/* HalPnlSetRgbMode, HalPnlSetDitherEn */
	rmw16(p, TG_RGB, p->par.out_fmt == 3 ? 0x80 : p->par.out_fmt == 1 ? 0x40 : 0, 0xc0);
	rmw16(p, TG_DITHER, p->par.dither ? 1 : 0, 1);
	return 0;
}

/* HalPnlSetMipiDsiCtrlMode, after HalPnlResetMipiDsi */
static void dsi_ctrl_mode(struct chutney_pnl *p, u32 mode)
{
	wr32(p, DSI_RESET, 5);
	wr32(p, DSI_RESET, 0);
	if (mode <= 3)
		rmw32(p, DSI_CTRL, mode, 3);
}

/* HalPnlSetMpiDsiClkHsMode: the clock lane in high-speed mode */
static void dsi_hs_clk(struct chutney_pnl *p, bool on)
{
	if (!(rd32(p, DSI_HS_CLK) & 1) == !on)
		return;
	rmw32(p, DSI_HS_CLK, on, 1);
}

/* the end of HalPnlSetMipiDsiShortPacket and _LongPacket: send, wait, ack */
static void dsi_send(struct chutney_pnl *p, u8 words)
{
	int n = DSI_SPINS;

	rmw32(p, DSI_CMD_WORDS, words, 0xff);
	rmw32(p, DSI_CLK, 0, 1);
	rmw32(p, DSI_CLK, 1, 1);
	do {
		n--;
		pnl_usleep(1);
		if (rd32(p, DSI_STATUS) & 2)
			break;
	} while (n);
	rmw32(p, DSI_STATUS, 0, 2);
}

/* HalPnlSetMipiDsiShortPacket: s holds the command and count - 1 parameters */
static void dsi_short(struct chutney_pnl *p, u8 count, const u8 *s)
{
	u32 hdr = 0;

	if (count == 2)
		hdr = s[1] << 24 | s[0] << 16 | (p->dsi.generic ? 0x23 : 0x15) << 8;
	else if (count == 1)
		hdr = s[0] << 16 | (p->dsi.generic ? 0x13 : 0x05) << 8;
	rmw32(p, DSI_STATUS, 0, 2);
	wr32(p, DSI_CMD_FIFO, hdr);
	dsi_send(p, 1);
}

/* HalPnlSetMipiDsiLongPacket: the header word, then s in little-endian words */
static void dsi_long(struct chutney_pnl *p, u8 count, const u8 *s)
{
	unsigned q = count >> 2, r = count & 3, i;

	wr32(p, DSI_CMD_FIFO, count << 16 | (p->dsi.generic ? 0x29 : 0x39) << 8 | 2);
	for (i = 0; i < q; i++)
		wr32(p, DSI_CMD_FIFO + 4 + i * 4,
		     s[4 * i] | s[4 * i + 1] << 8 | s[4 * i + 2] << 16 | (u32)s[4 * i + 3] << 24);
	s += 4 * q;
	if (r == 3)
		wr32(p, DSI_CMD_FIFO + 4 + q * 4, s[0] | s[1] << 8 | s[2] << 16);
	else if (r == 2)
		wr32(p, DSI_CMD_FIFO + 4 + q * 4, s[0] | s[1] << 8);
	else if (r == 1)
		wr32(p, DSI_CMD_FIFO + 4 + q * 4, s[0]);
	rmw32(p, DSI_STATUS, 0, 2);
	dsi_send(p, q + 1 + (r != 0));
}

/*
 * __HalPnlIfSetMipiDsiPacket. An entry with no parameters takes three bytes,
 * not two (panel_k101.h's DSI_CMD pads it).
 */
static void dsi_packets(struct chutney_pnl *p)
{
	const u8 *d = p->dsi.cmds;
	u32 i = 0;

	while (i < p->dsi.ncmds - 1) {
		u8 cmd = d[i], n = d[i + 1];

		if (cmd == 0xff && n == 0xff)
			return;
		if (cmd == 0xfe && n == 0xfe) {
			pnl_msleep(d[i + 2]);
			i += 3;
			continue;
		}
		{
			u8 s[257];

			s[0] = cmd;
			memcpy(s + 1, d + i + 2, n);
			if (n + 1 < 3)
				dsi_short(p, n + 1, s);
			else
				dsi_long(p, (u8)(n + 1), s);
		}
		i += n ? n + 2 : 3;
	}
}

/*
 * HalPnlSetMipiDsiPhyTimConfig: the D-PHY timings, in byte clocks. A field
 * left 0 is derived from the unit interval, in ps (_HalPnlGetMipiUi).
 */
static void dsi_phy_timing(struct chutney_pnl *p)
{
	u32 lanes = lane_count(p->dsi.lanes);
	u32 bpp = p->dsi.fmt == 0 ? 16 : p->dsi.fmt == 1 ? 18 : 24;
	u32 px = (u32)(p->dsi.vact + p->dsi.vpw + p->dsi.vfp + p->dsi.vbp) * p->dsi.fps *
		 (u32)(p->dsi.bllp + p->dsi.hbp + p->dsi.hact + p->dsi.hpw + p->dsi.hfp);
	u32 ui = udiv(1000000000, udiv(bpp * (px / 1000), lanes));
	u32 d = ui * 8;
	u8 hs_trail, hs_prpr, hs_zero, lpx, ta_get, ta_sure, ta_go, da_exit;
	u8 clk_trail, clk_prpr, clk_zero, clk_exit, clk_post;
	u32 t;

	hs_trail = p->dsi.hs_trail ?: cycles(4 * (ui * lanes + 15), d);
	hs_prpr = p->dsi.hs_prpr ?: (cycles(5 * ui + 60, d) & 0xff ?: 1);
	if (p->dsi.hs_zero) {
		hs_zero = p->dsi.hs_zero;
	} else {
		t = 10 * ui - d * hs_prpr;
		hs_zero = udiv(t * 1000 + 200000, d) + (umod(t + 200, d) != 0);
	}
	lpx = p->dsi.lpx ?: (cycles(130, d) & 0xff ?: 1);
	ta_get = p->dsi.ta_get ?: lpx * 5;
	ta_sure = p->dsi.ta_sure ?: (lpx * 3) >> 1;
	ta_go = p->dsi.ta_go ?: lpx * 4;
	da_exit = p->dsi.da_hs_exit ?: lpx * 2;
	if (p->dsi.clk_trail)
		clk_trail = p->dsi.clk_trail + 10;
	else
		clk_trail = udiv(100000, d) + 10 + (umod(100, d) != 0);
	if (clk_trail < 2)
		clk_trail = 2;
	clk_prpr = p->dsi.clk_hs_prpr ?: (cycles(64, d) & 0xff ?: 1);
	if (p->dsi.clk_zero) {
		clk_zero = p->dsi.clk_zero;
	} else {
		t = clk_prpr * d;
		clk_zero = udiv(400 - t * 1000, d) + (umod(400 - t, d) != 0);
	}
	clk_exit = p->dsi.clk_hs_exit ?: lpx * 2;
	clk_post = p->dsi.clk_hs_post ?: cycles(52 * ui + 80, d);

	wr32(p, DSI_PHY_TIM, (u32)hs_trail << 24 | hs_zero << 16 | hs_prpr << 8 | lpx);
	wr32(p, DSI_PHY_TIM + 4, (u32)da_exit << 24 | ta_get << 16 | ta_sure << 8 | ta_go);
	wr32(p, DSI_PHY_TIM + 8, (u32)clk_trail << 24 | clk_zero << 16 | 1 << 8 | p->dsi.cont_det);
	wr32(p, DSI_PHY_TIM + 12, clk_exit << 16 | clk_post << 8 | clk_prpr);
}

/* a horizontal period in bytes, less the packet overhead, or 'none' when too short */
static u32 dsi_h(u32 bytes, u32 min, u32 less, u32 none)
{
	return bytes < min ? none : (bytes >> 3) - less;
}

/* HalPnlSetMipiDsiVideoTimingConfig: the video stream's periods, in bytes */
static void dsi_video_timing(struct chutney_pnl *p)
{
	u32 lanes = lane_count(p->dsi.lanes);
	u32 bpp = p->dsi.fmt == 0 ? 16 : p->dsi.fmt == 1 ? 18 : 24;
	u32 hsa, hbp, hfp, bllp, hact, phy;

	wr32(p, DSI_VACT, p->dsi.vact);
	wr32(p, DSI_VSA, p->dsi.vpw);
	wr32(p, DSI_VBP, p->dsi.vbp);
	wr32(p, DSI_VFP, p->dsi.vfp);
	if (p->dsi.ctrl == 2 || p->dsi.ctrl == 3) {	/* sync events, burst */
		hbp = dsi_h(bpp * (p->dsi.hbp + p->dsi.hpw), 0x50, 10, 1);
		hsa = 0;
	} else {
		hsa = dsi_h(bpp * p->dsi.hpw, 0x50, 10, 0);
		hbp = dsi_h(bpp * p->dsi.hbp, 0x50, 10, 0);
	}
	hfp = dsi_h(bpp * p->dsi.hfp, 0x68, 12, 0);
	bllp = dsi_h(bpp * p->dsi.bllp, 0x38, 6, 0);
	/* the front porch also carries the lanes' HS entry */
	phy = lanes * (p->dsi.clk_hs_exit + p->dsi.lpx + p->dsi.hs_prpr + p->dsi.hs_zero);
	hfp = phy < hfp ? hfp - phy : 1;
	hact = bpp * p->dsi.hact < 8 ? 1 : bpp * p->dsi.hact >> 3;
	wr32(p, DSI_HSA, ((hsa ?: 1) + 3) & ~3u);
	wr32(p, DSI_HBP, ((hbp ?: 1) + 3) & ~3u);
	wr32(p, DSI_HFP, (hfp + 3) & ~3u);
	wr32(p, DSI_BLLP, (bllp + 3) & ~3u);
	wr32(p, DSI_HACT, (rd32(p, DSI_HACT) & 0xffffc000) | ((hact + 3) & 0x3ffc));
	if (p->dsi.fmt <= 3)
		rmw32(p, DSI_HACT, p->dsi.fmt << 16, 0x30000);
}

/* MhalPnlSetMipiDsiConfig */
int pnl_set_dsi(struct chutney_pnl *p, const struct pnl_dsi *a)
{
	u32 h, v, rate;
	bool bad;
	int i;

	/* _DrvPnlIfTransMipiDsiConfigToHal, _HalPnlIfGetInfoMipiDsiParamConfig */
	p->have_dsi = true;
	p->dsi.hs_trail = a->u8HsTrail;
	p->dsi.hs_prpr = a->u8HsPrpr;
	p->dsi.hs_zero = a->u8HsZero;
	p->dsi.clk_hs_prpr = a->u8ClkHsPrpr;
	p->dsi.clk_hs_exit = a->u8ClkHsExit;
	p->dsi.clk_trail = a->u8ClkTrail;
	p->dsi.clk_zero = a->u8ClkZero;
	p->dsi.clk_hs_post = a->u8ClkHsPost;
	p->dsi.da_hs_exit = a->u8DaHsExit;
	p->dsi.cont_det = a->u8ContDet;
	p->dsi.lpx = a->u8Lpx;
	p->dsi.ta_get = a->u8TaGet;
	p->dsi.ta_sure = a->u8TaSure;
	p->dsi.ta_go = a->u8TaGo;
	p->dsi.hact = a->u16Hactive;
	p->dsi.hpw = a->u16Hpw;
	p->dsi.hbp = a->u16Hbp;
	p->dsi.hfp = a->u16Hfp;
	p->dsi.vact = a->u16Vactive;
	p->dsi.vpw = a->u16Vpw;
	p->dsi.vbp = a->u16Vbp;
	p->dsi.vfp = a->u16Vfp;
	p->dsi.bllp = a->u16Bllp;
	p->dsi.fps = a->u16Fps;
	p->dsi.lanes = a->enLaneNum <= 4 ? a->enLaneNum : 0;
	p->dsi.fmt = a->enFormat <= 2 ? a->enFormat : 3;
	p->dsi.ctrl = a->enCtrl <= 3 ? a->enCtrl : 0;
	p->dsi.cmds = a->pu8CmdBuf;
	p->dsi.ncmds = a->u32CmdBufSize;
	p->dsi.skew = a->u16DataClkSkew;
	p->dsi.pol[0] = a->u8PolCh0 != 2;
	p->dsi.pol[1] = a->u8PolCh1 != 2;
	p->dsi.pol[2] = a->u8PolCh2 != 2;
	p->dsi.pol[3] = a->u8PolCh3 != 2;
	p->dsi.pol[4] = a->u8PolCh4 != 2;
	p->dsi.generic = a->enPacketType == 1;
	if (p->have_param)
		memcpy(p->dsi.ch, p->par.ch, sizeof(p->dsi.ch));
	else
		memset(p->dsi.ch, 0, sizeof(p->dsi.ch));
	bad = !p->dsi.lanes || p->link != PNL_LINK_MIPI_DSI_HAL;
	/* HalPnlGetRevision: the first revision has no burst mode */
	if (!(rd16(p, CHIP_REV) & 0x100) && p->dsi.ctrl == 3)
		bad = true;
	if (bad)
		return -EINVAL;

	/* _HalPnlIfSetMipiDsiParamConfig */
	h = (u16)(p->dsi.hpw + p->dsi.hbp + p->dsi.hfp + p->dsi.hact);
	v = (u16)(p->dsi.vpw + p->dsi.vbp + p->dsi.vfp + p->dsi.vact);
	rate = p->dsi.fps * v * h;
	if (!padmux_active()) {
		/* HalPnlSetMipiDisPadMux */
		wr16(p, CHIP_PADS, 0);
		wr16(p, CHIP_PADS + 0x18, 0);
		wr16(p, CHIP_PADS + 0x10, p->dsi.lanes == 2 ? 0x2000 : 0x1000);
	}
	for (i = 0; i < 5; i++)		/* HalPnlSetMipiDsiChPolarity */
		rmw16(p, DPHY_CH0 + dphy_lane[i], p->dsi.pol[i], 1);
	for (i = 0; i < 8; i++)		/* HalPnlSetTtlPadCotnrol(0, 0, 0, 0) */
		wr16(p, TTL_PAD_IE + i * 4, 0);
	clk_sc_pixel(p, true, rate);
	rmw16(p, TG_EXT_HS, 4, 4);
	wr16(p, LPLL_SKEW, (p->dsi.skew ?: 7) << 8 | (rd16(p, LPLL_SKEW) & 0xff));
	rmw16(p, TG_DSI_MODE, 1, 1);
	pnl_lpll(p, true);

	/* HalPnlInitMipiDsiDphy */
	wr16(p, DPHY_BASE, 1);
	pnl_msleep(100);
	wr16(p, DPHY_BASE + 0x04, 0);
	wr16(p, DPHY_BASE + 0x0c, 0xf93);
	wr16(p, DPHY_BASE + 0x50, 0x80);
	wr16(p, DPHY_BASE + 0x70, 0xc000);
	wr16(p, DPHY_BASE + 0x74, 0x80);
	for (i = 0; i < 5; i++)
		wr16(p, DPHY_BASE + 0x10 + dphy_lane[i], 0);
	wr16(p, DPHY_BASE + 0xd4, 0);
	for (i = 0; i < 5; i++)
		rmw16(p, DPHY_CH0 + dphy_lane[i], 0, 0x1e);

	/* HalPnlSetMipiDsiChSel: which lane each channel drives */
	rmw16(p, DPHY_BASE + 0x0c, ((1 << (p->dsi.ch[0] + 2)) & 0xfc) | 0x80, 0xfc);
	for (i = 0; i < 5; i++)
		rmw16(p, DPHY_CH0 + dphy_lane[i], (p->dsi.ch[i] << 2 | p->dsi.ch[i] << 12) & 0x701c,
		      0x701c);

	/* HalPnlSetMipiDsiLaneNum */
	if (p->dsi.lanes == 4)
		rmw32(p, DSI_LANES, 0x3c, 0x3c);
	else
		rmw32(p, DSI_LANES, p->dsi.lanes == 3 ? 0x1c : p->dsi.lanes == 2 ? 0xc :
				    p->dsi.lanes == 1 ? 4 : 0, 0x3c);
	if (p->dsi.cmds && p->dsi.ncmds) {
		dsi_ctrl_mode(p, 0);
		dsi_hs_clk(p, false);
		dsi_packets(p);
	}
	dsi_hs_clk(p, true);
	pnl_lpll(p, false);
	dsi_phy_timing(p);
	dsi_video_timing(p);
	dsi_ctrl_mode(p, p->dsi.ctrl);
	/* HalPnlEnableMipiDsiClk */
	rmw32(p, DSI_CLK, 0, 1);
	rmw32(p, DSI_CLK, 1, 1);
	return 0;
}
