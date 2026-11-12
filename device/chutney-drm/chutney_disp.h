/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The SSD202D's display device (DISP: the output colour pipeline, its
 * interrupts and the MOP layer U-Boot's logo sits on).
 */
#ifndef CHUTNEY_DISP_H
#define CHUTNEY_DISP_H

/* mhal's colour state for its video path (gstHwPqCtx, id 1) */
struct disp_pq {
	u8 r, g, b;			/* colour temperature gains, 0x80 = 1.0 */
	u8 contrast, sat, hue;
	u8 bri_r, bri_g, bri_b;
	u8 sat_a, sat_b;		/* the saturation's two factors, 0x80 */
	s16 yuv[9], sathue[9], con[9], ccm[9];	/* 3x3, 0x400 = 1.0 */
};

struct chutney_disp {
	void __iomem *riu;		/* RIU phys 0x1F000000; register x at riu + x */
	struct device_node *np;		/* the caller's: the interrupts */
	bool clocks_on;
	unsigned int tz_irq;
	unsigned int vsync_irq;		/* for the caller to request (disp_create sets it) */
	bool pq_ready;			/* HalDispColorInitVar ran: once per load, as mhal */
	bool mop_ready;			/* the MOP's one-time setup ran */
	struct disp_pq pq;
};

int disp_create(struct chutney_disp *d);
void disp_destroy(struct chutney_disp *d);
void disp_tz_irq(struct chutney_disp *d);
void disp_vsync_enable(struct chutney_disp *d, bool on);
u32 disp_vsync_flag(struct chutney_disp *d);
void disp_vsync_clear(struct chutney_disp *d, u32 flag);
void disp_set_background(struct chutney_disp *d, u32 yuv);
void disp_enable(struct chutney_disp *d, bool on);
void disp_set_colortemp(struct chutney_disp *d, u8 r, u8 g, u8 b);
void disp_port_create(struct chutney_disp *d);
void disp_port_disable(struct chutney_disp *d);

#endif
