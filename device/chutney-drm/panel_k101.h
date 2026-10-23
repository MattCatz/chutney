/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The Miyoo Mini Plus panel, K101_IM2BVL. The values are Miyoo's /dev/l
 * built-in table; /appconfigs/LCM.ini names an SDK sample panel and is not
 * what the unit runs. Struct layouts are the 2021 SDK mhal.ko's DWARF.
 */
#ifndef PANEL_K101_H
#define PANEL_K101_H

#include <video/mipi_display.h>

struct pnl_param {			/* MhalPnlParamConfig_t */
	const char *name;
	u16 u16AlignmentDummy0;
	u8 u8Dither;
	u32 eLinkType;
	u8 u8DualPort, u8SwapPort, u8SwapOdd_ML, u8SwapEven_ML, u8SwapOdd_RB, u8SwapEven_RB;
	u8 u8SwapLVDS_POL, u8SwapLVDS_CH, u8PDP10BIT, u8LVDS_TI_MODE, u8DCLKDelay, u8InvDCLK;
	u8 u8InvDE, u8InvHSync, u8InvVSync, u8DCKLCurrent, u8DECurrent, u8ODDDataCurrent;
	u8 u8EvenDataCurrent;
	u16 u16OnTiming1, u16OnTiming2, u16OffTiming1, u16OffTiming2;
	u16 u16HSyncWidth, u16HSyncBackPorch, u16VSyncWidth, u16VSyncBackPorch;
	u16 u16HStart, u16VStart, u16Width, u16Height;
	u16 u16MaxHTotal, u16HTotal, u16MinHTotal, u16MaxVTotal, u16VTotal, u16MinVTotal;
	u16 u16MaxDCLK, u16DCLK, u16MinDCLK, u16SpreadSpectrumStep, u16SpreadSpectrumSpan;
	u8 u8PwmPeriodL, u8PwmPeriodH, u8PwmDuty, u8DeinterMode;
	u32 ePanelAspectRatio;
	u16 u16LVDSTxSwapValue;
	u32 eTiBitMode, eOutputFormatBitMode;
	u8 u8SwapOdd_RG, u8SwapEven_RG, u8SwapOdd_GB, u8SwapEven_GB, u8DoubleClk;
	u32 u32MaxSET, u32MinSET, eOutTimingMode;
	u8 u8NoiseDith;
	u32 eCh0, eCh1, eCh2, eCh3, eCh4, enPacketType;
};

struct pnl_dsi {			/* MhalPnlMipiDsiConfig_t */
	u8 u8HsTrail, u8HsPrpr, u8HsZero, u8ClkHsPrpr, u8ClkHsExit, u8ClkTrail, u8ClkZero;
	u8 u8ClkHsPost, u8DaHsExit, u8ContDet, u8Lpx, u8TaGet, u8TaSure, u8TaGo;
	u16 u16Hactive, u16Hpw, u16Hbp, u16Hfp, u16Vactive, u16Vpw, u16Vbp, u16Vfp, u16Bllp, u16Fps;
	u32 enLaneNum, enFormat, enCtrl;
	u8 *pu8CmdBuf;			/* the init commands below; mhal parses them */
	u32 u32CmdBufSize;
	u8 u8SyncCalibrate;
	u16 u16VirHsyncSt, u16VirHsyncEnd, u16VsyncRef, u16DataClkSkew;
	u8 u8PolCh0, u8PolCh1, u8PolCh2, u8PolCh3, u8PolCh4;
	u32 enPacketType;
};

static inline void panel_check_layouts(void)
{
	BUILD_BUG_ON(sizeof(struct pnl_param) != 148);
	BUILD_BUG_ON(offsetof(struct pnl_param, eLinkType) != 8);
	BUILD_BUG_ON(offsetof(struct pnl_param, u16OnTiming1) != 32);
	BUILD_BUG_ON(offsetof(struct pnl_param, u16HStart) != 48);
	BUILD_BUG_ON(offsetof(struct pnl_param, u8PwmPeriodL) != 78);
	BUILD_BUG_ON(offsetof(struct pnl_param, ePanelAspectRatio) != 84);
	BUILD_BUG_ON(offsetof(struct pnl_param, u16LVDSTxSwapValue) != 88);
	BUILD_BUG_ON(offsetof(struct pnl_param, u8SwapOdd_RG) != 100);
	BUILD_BUG_ON(offsetof(struct pnl_param, u32MaxSET) != 108);
	BUILD_BUG_ON(offsetof(struct pnl_param, u8NoiseDith) != 120);
	BUILD_BUG_ON(offsetof(struct pnl_param, eCh0) != 124);
	BUILD_BUG_ON(offsetof(struct pnl_param, enPacketType) != 144);
	BUILD_BUG_ON(sizeof(struct pnl_dsi) != 76);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, u16Hactive) != 14);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, enLaneNum) != 36);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, pu8CmdBuf) != 48);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, u8SyncCalibrate) != 56);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, u16VirHsyncSt) != 58);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, u8PolCh0) != 66);
	BUILD_BUG_ON(offsetof(struct pnl_dsi, enPacketType) != 72);
}

/* The SDK's enum values this panel uses (MhalPnl*_e) */
#define PNL_LINK_MIPI_DSI	11
#define PNL_TI_8BIT_MODE	2
#define PNL_OUTPUT_8BIT_MODE	2
#define PNL_CHG_HTOTAL		1	/* frame-rate changes stretch the line */
#define PNL_DSI_LANE_2		2
#define PNL_DSI_RGB888		3
#define PNL_DSI_SYNC_PULSE	1

#define K101_WIDTH	640
#define K101_HSYNC	20
#define K101_HBP	24
#define K101_HFP	96
#define K101_HEIGHT	480
#define K101_VSYNC	5
#define K101_VBP	13
#define K101_VFP	17

/*
 * The LVDS-looking fields (DualPort, TI mode, the currents, the PWM) are set
 * as /dev/l sets them, although the link is DSI.
 */
static struct pnl_param k101_param = {
	.name = "K101_IM2BVL",
	.eLinkType = PNL_LINK_MIPI_DSI,
	.u8DualPort = 1,
	.u8LVDS_TI_MODE = 1,
	.u8InvHSync = 1,
	.u8InvVSync = 1,
	.u8DCKLCurrent = 1,
	.u8DECurrent = 1,
	.u8ODDDataCurrent = 1,
	.u8EvenDataCurrent = 1,

	/* power sequence, ms */
	.u16OnTiming1 = 30,
	.u16OnTiming2 = 400,
	.u16OffTiming1 = 80,
	.u16OffTiming2 = 30,

	.u16Width = K101_WIDTH,
	.u16HSyncWidth = K101_HSYNC,
	.u16HSyncBackPorch = K101_HBP,
	.u16HTotal = K101_WIDTH + K101_HSYNC + K101_HBP + K101_HFP,
	.u16HStart = 42,		/* /dev/l's: 2 short of sync + back porch */
	.u16Height = K101_HEIGHT,
	.u16VSyncWidth = K101_VSYNC,
	.u16VSyncBackPorch = K101_VBP,
	.u16VTotal = K101_HEIGHT + K101_VSYNC + K101_VBP + K101_VFP,
	.u16VStart = K101_VSYNC + K101_VBP,
	.u16DCLK = 26,			/* MHz */
	.u32MaxSET = 1868942,		/* the pixel clock synthesizer's range */
	.u32MinSET = 1633113,
	.eOutTimingMode = PNL_CHG_HTOTAL,

	.u8PwmPeriodL = 160,
	.u8PwmPeriodH = 255,
	.u8PwmDuty = 80,

	.eTiBitMode = PNL_TI_8BIT_MODE,
	.eOutputFormatBitMode = PNL_OUTPUT_8BIT_MODE,

	/* which lane each DSI channel drives (E_MHAL_PNL_CH_SWAP_n) */
	.eCh0 = 2,
	.eCh1 = 4,
	.eCh2 = 3,
	.eCh3 = 1,
	.eCh4 = 0,
};

static struct pnl_dsi k101_dsi = {
	/* D-PHY timings, in the PHY's byte clocks */
	.u8HsTrail = 3,
	.u8HsPrpr = 2,
	.u8HsZero = 5,
	.u8ClkHsPrpr = 2,
	.u8ClkHsExit = 4,
	.u8ClkTrail = 4,
	.u8ClkZero = 10,
	.u8ClkHsPost = 10,
	.u8DaHsExit = 4,
	.u8Lpx = 16,
	.u8TaGet = 26,
	.u8TaSure = 22,
	.u8TaGo = 50,

	/* the video stream: its horizontal blanking is not the display timing's */
	.u16Hactive = K101_WIDTH,
	.u16Hpw = 120,
	.u16Hbp = 120,
	.u16Hfp = 120,
	.u16Vactive = K101_HEIGHT,
	.u16Vpw = K101_VSYNC,
	.u16Vbp = K101_VBP,
	.u16Vfp = K101_VFP,
	.u16Fps = 60,
	.enLaneNum = PNL_DSI_LANE_2,
	.enFormat = PNL_DSI_RGB888,
	.enCtrl = PNL_DSI_SYNC_PULSE,

	/* sync calibration between the display timing and the DSI stream */
	.u8SyncCalibrate = 1,
	.u16VirHsyncSt = 431,
	.u16VirHsyncEnd = 441,
	.u16VsyncRef = 32978,
	.u16DataClkSkew = 9,
};

/*
 * The controller takes Sitronix ST7703 commands (SETEXTC's F1 12 83 unlocks
 * the rest); the names are that controller's. Gamma, GIP and power values
 * are the panel maker's and are not documented.
 */
#define DSI_CMD(cmd, ...)	cmd, sizeof((u8[]){ __VA_ARGS__ }), __VA_ARGS__
#define DSI_DELAY(ms)		0xfe, 0xfe, ms
#define DSI_END			0xff, 0xff

#define ST7703_SETAPID		0xb1
#define ST7703_SETDISP		0xb2
#define ST7703_SETRGBIF		0xb3
#define ST7703_SETCYC		0xb4
#define ST7703_SETBGP		0xb5
#define ST7703_SETVCOM		0xb6
#define ST7703_SETPOWER_EXT	0xb8
#define ST7703_SETEXTC		0xb9
#define ST7703_SETMIPI		0xba
#define ST7703_SETVDC		0xbc
#define ST7703_UNKNOWN_BF	0xbf
#define ST7703_SETSCR		0xc0
#define ST7703_SETPOWER		0xc1
#define ST7703_SETECO		0xc6
#define ST7703_SETIO		0xc7
#define ST7703_SETCABC		0xc8
#define ST7703_SETPANEL		0xcc
#define ST7703_SETGAMMA		0xe0
#define ST7703_SETEQ		0xe3
#define ST7703_SETGIP1		0xe9
#define ST7703_SETGIP2		0xea
#define ST7703_UNKNOWN_EF	0xef

static u8 k101_dsi_cmds[] = {
	DSI_CMD(MIPI_DCS_SOFT_RESET, 0x00),
	DSI_DELAY(80),
	DSI_CMD(ST7703_SETEXTC, 0xf1, 0x12, 0x83),
	DSI_CMD(ST7703_SETAPID, 0x00, 0x00, 0x00, 0xda, 0x80),
	DSI_CMD(ST7703_SETDISP, 0x00, 0x13, 0x70),
	DSI_CMD(ST7703_SETRGBIF, 0x10, 0x10, 0x28, 0x28, 0x03, 0xff, 0x00, 0x00, 0x00, 0x00),
	DSI_CMD(ST7703_SETCYC, 0x82),
	DSI_CMD(ST7703_SETBGP, 0x0a, 0x0a),
	DSI_CMD(ST7703_SETVCOM, 0x8d, 0x8d),
	DSI_CMD(ST7703_SETPOWER_EXT, 0x2a, 0x62, 0xf0, 0x60),
	DSI_CMD(ST7703_SETMIPI,
		0x31, 0x81, 0x05, 0xf9, 0x0e, 0x0e, 0x20, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x44, 0x25, 0x00, 0x90, 0x0a, 0x00,
		0x00, 0x01, 0x4f, 0x01, 0x00, 0x00, 0x37),
	DSI_CMD(ST7703_SETVDC, 0x47),
	DSI_CMD(ST7703_UNKNOWN_BF, 0x02, 0x11, 0x00),
	DSI_CMD(ST7703_SETSCR, 0x73, 0x73, 0x50, 0x50, 0x00, 0x00, 0x12, 0x50, 0x00),
	DSI_CMD(ST7703_SETPOWER,
		0x53, 0x00, 0x32, 0x32, 0x77, 0xd1, 0xcc, 0xcc, 0x77, 0x77,
		0x33, 0x33),
	DSI_CMD(ST7703_SETECO, 0x82, 0x00, 0xbf, 0xff, 0x00, 0xff),
	DSI_CMD(ST7703_SETIO, 0xb8, 0x00, 0x0a, 0x00, 0x00, 0x00),
	DSI_CMD(ST7703_SETCABC, 0x10, 0x40, 0x1e, 0x02),
	DSI_CMD(ST7703_SETPANEL, 0x0b),
	DSI_CMD(MIPI_DCS_SET_ADDRESS_MODE, 0x00),	/* scan as mounted (upside down): clients draw upright, nothing rotates */
	DSI_CMD(ST7703_SETGAMMA,
		0x00, 0x07, 0x0d, 0x37, 0x35, 0x3f, 0x41, 0x44, 0x06, 0x0c,
		0x0d, 0x0f, 0x11, 0x10, 0x12, 0x14, 0x1a,
		0x00, 0x07, 0x0d, 0x37, 0x35, 0x3f, 0x41, 0x44, 0x06, 0x0c,
		0x0d, 0x0f, 0x11, 0x10, 0x12, 0x14, 0x1a),
	DSI_CMD(ST7703_SETEQ,
		0x07, 0x07, 0x0b, 0x0b, 0x0b, 0x0b, 0x00, 0x00, 0x00, 0x00,
		0xff, 0x00, 0xc0, 0x10),
	DSI_CMD(ST7703_SETGIP1,
		0xc8, 0x10, 0x02, 0x00, 0x00, 0xb0, 0xb1, 0x11, 0x31, 0x23,
		0x28, 0x80, 0xb0, 0xb1, 0x27, 0x08, 0x00, 0x04, 0x02, 0x00,
		0x00, 0x00, 0x00, 0x04, 0x02, 0x00, 0x00, 0x00, 0x88, 0x88,
		0xba, 0x60, 0x24, 0x08, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88,
		0x88, 0xba, 0x71, 0x35, 0x18, 0x88, 0x88, 0x88, 0x88, 0x88,
		0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00),
	DSI_CMD(ST7703_SETGIP2,
		0x97, 0x0a, 0x82, 0x02, 0x03, 0x07, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x81, 0x88, 0xba, 0x17, 0x53, 0x88, 0x88, 0x88,
		0x88, 0x88, 0x88, 0x80, 0x88, 0xba, 0x06, 0x42, 0x88, 0x88,
		0x88, 0x88, 0x88, 0x88, 0x23, 0x00, 0x00, 0x02, 0x80, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00),
	DSI_CMD(ST7703_UNKNOWN_EF, 0xff, 0xff, 0x01),
	DSI_CMD(MIPI_DCS_EXIT_SLEEP_MODE, 0x00),
	DSI_DELAY(150),
	DSI_CMD(MIPI_DCS_SET_DISPLAY_ON, 0x00),
	DSI_DELAY(20),
	DSI_END,
};

#endif
