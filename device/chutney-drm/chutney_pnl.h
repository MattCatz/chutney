/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The SSD202D's panel output (timing generator, LPLL, MIPI DSI host and
 * D-PHY). Only a MIPI DSI link is ported (the K101's); pnl_set_param refuses
 * others.
 */
#ifndef CHUTNEY_PNL_H
#define CHUTNEY_PNL_H

#define PNL_NCLK	5	/* the "sstar,pnl" node's clocks */

struct pnl_param;
struct pnl_dsi;

struct chutney_pnl {
	void __iomem *riu;		/* RIU, phys 0x1F000000, 4 MiB: the caller's mapping */
	struct clk *clk[PNL_NCLK];	/* on from pnl_create to pnl_destroy */
	u32 link;
	bool have_param, have_dsi;	/* E_HAL_PNL_CTX_FLAG_PARAM, _MIPIDSI */
	/* what mhal keeps of the two configs, in its HAL's terms */
	struct {
		u8 dither, swap_odd_rg, swap_even_rg, swap_odd_gb, swap_even_gb;
		u32 link, out_fmt, ch[5];
		u16 hsw, hbp, vsw, vbp, hstart, vstart, width, height, htotal, vtotal;
		u16 ssc_step, ssc_span;
	} par;
	struct {
		u8 hs_trail, hs_prpr, hs_zero, clk_hs_prpr, clk_hs_exit, clk_trail, clk_zero;
		u8 clk_hs_post, da_hs_exit, cont_det, lpx, ta_get, ta_sure, ta_go;
		u16 hact, hpw, hbp, hfp, vact, vpw, vbp, vfp, bllp, fps;
		u32 lanes, fmt, ctrl, ch[5];
		const u8 *cmds;
		u32 ncmds;
		u16 skew;
		u8 pol[5];
		bool generic;		/* generic packets, not DCS */
	} dsi;
};

/* Each returns 0, or a negative errno where mhal's call returns false. */
int pnl_create(struct chutney_pnl *p, u32 link);	/* MhalPnlCreateInstance */
int pnl_set_param(struct chutney_pnl *p, const struct pnl_param *param);	/* MhalPnlSetParamConfig */
int pnl_set_dsi(struct chutney_pnl *p, const struct pnl_dsi *dsi);	/* MhalPnlSetMipiDsiConfig */
void pnl_destroy(struct chutney_pnl *p);		/* MhalPnlDestroyInstance */

#endif
