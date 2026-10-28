// SPDX-License-Identifier: GPL-2.0
/*
 * chutney_drm: the Miyoo Mini Plus display, from the kernel: the panel, the
 * display device and KMS, in place of Miyoo's /dev/l, mi_disp.ko,
 * mi_panel.ko and fbdev.ko.
 *
 * At load it brings the display device up through mhal.ko, as mi_disp did
 * on /dev/l's behalf, with the panel's timing (panel_k101.h), and owns the
 * device's interrupt (vsync), which mi_disp acknowledged before. The panel
 * itself is left as U-Boot brought it up: its table (device/logo) carries
 * this driver's timing, and reprogramming the DSI host would roll the
 * picture. Only a panel U-Boot left off gets the parameters, the DSI setup
 * and the init commands from here.
 *
 * Scan-out is one GOP graphics window (GOP 1, GWIN 0: fbdev.ini's layer) at
 * the panel's mode, programmed with the arguments Miyoo's 0628 fbdev.ko
 * passes. Buffers come from CMA, and so does the display device's own memory
 * (mhal's allocation callbacks). U-Boot's bootlogo shows its logo on video
 * layer 0, below the GOP; at load the rootfs's logo goes up on the GOP over
 * it, and that layer is taken down and its memory given back to the kernel
 * a vsync later.
 *
 * The other GOP (GOP 0, also one window, no scaling) is an overlay plane,
 * ARGB1555 with pixel alpha (mhal takes no 565 or 32-bit source on it, and
 * this kernel's DRM core knows no 4444), placed in panel-timing pixels. The
 * master sets it with the legacy setplane ioctl; any other client (batmon,
 * under whatever owns the screen) through DRM_IOCTL_CHUTNEY_OVERLAY, the
 * same update without the master check. A commit that touches only this
 * plane sends no vblank event, the primary's update owns the CRTC's event.
 *
 * /dev/fb0 is this driver's own emulation, not DRM's fbdev helpers (those
 * need FB_DEFERRED_IO, which reshapes struct fb_info under the stock
 * fbdev.ko): ARGB8888 pages with MIU addresses in smem_start, panned by
 * atomic commits, plus FBIO_WAITFORVSYNC and the global-alpha ioctls.
 * /sys/devices/platform/chutney-drm/timing reports the panel size and
 * .../colortemp takes the blue light's B G R gains (128 = 1.0).
 *
 * queue comes from CMA, its interrupt is ours, and clients blit and fill
 * between their own buffers (DRM_IOCTL_CHUTNEY_GE_*) in the order mi_gfx
 * drove mhal. A queued operation holds its buffers until the engine is
 * done with them. Buffers the CPU reads back are cached
 *
 * Needs only mhal.ko (and DRM), with device/mhal's exports. mi_gfx must not
 * load beside it: its first MI_GFX_Open re-initialises the engine, moves
 * the queue and asks for the same interrupt.
 */
#include <linux/dma-mapping.h>
#include <linux/fb.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <drm/drmP.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_auth.h>
#include <drm/drm_crtc_helper.h>
#include <drm/drm_gem_cma_helper.h>
#include <drm/drm_modeset_helper.h>
#include <drm/drm_plane_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include "chutney_drm.h"
#include "panel_k101.h"

#define MIU_BASE	0x20000000	/* CPU physical address of MIU address 0 */
#define GOP		1		/* fbdev.ini FB_HWLAYER_ID */
#define GWIN		0
#define OVERLAY_GOP	0		/* one window, cannot scale */
#define FB_W		640		/* fbdev.ini FB_WIDTH, FB_HEIGHT */
#define FB_H		480
#define MAX_W		752		/* the newer panel */
#define MAX_H		560

/* mhal.ko, as Miyoo's 0628 build takes them; the MS_BOOL calls return 1. */
enum { RGN_ARGB1555 = 0, RGN_ARGB4444 = 1, RGN_RGB565 = 5, RGN_ARGB8888 = 6 };
enum { RGN_ALPHA_CONSTANT = 0, RGN_ALPHA_PIXEL = 1 };
struct rgn_window { u32 x, y, width, height; };
struct disp_alloc {			/* MHAL_DISP_AllocPhyMem_t */
	s32 (*alloc)(u8 *name, u32 size, u64 *miu);
	s32 (*free)(u64 miu);
};
struct disp_panel_config {		/* MHAL_DISP_PanelConfig_t */
	u8 attr[96];
	u32 timing, output_dev;
	u8 valid;
};
struct disp_sync {			/* MHAL_DISP_SyncInfo_t */
	u8 bSynm, bIop, u8Intfb;
	u16 u16Vact, u16Vbb, u16Vfb, u16Hact, u16Hbb, u16Hfb, u16Hmid;
	u16 u16Bvact, u16Bvbb, u16Bvfb, u16Hpw, u16Vpw;
	u8 bIdv, bIhs, bIvs;
	u32 u32FrameRate;
};
struct disp_timing { u32 timing; struct disp_sync *sync; };
struct disp_irq_flag { u32 mask, flag; };
struct disp_colortemp { u16 r_off, g_off, b_off, r, g, b; };
extern u8 MHAL_DISP_InitPanelConfig(struct disp_panel_config *cfg, u8 n);
extern u8 MHAL_DISP_DeviceCreateInstance(const struct disp_alloc *alloc, u32 id, void **ctx);
extern u8 MHAL_DISP_DeviceDestroyInstance(void *ctx);
extern u8 MHAL_DISP_GetDevIrq(void *ctx, u32 *irq);
extern u8 MHAL_DISP_EnableDevIrq(void *ctx, u32 irq, u8 en);
extern u8 MHAL_DISP_GetDevIrqFlag(void *ctx, struct disp_irq_flag *flag);
extern u8 MHAL_DISP_ClearDevInterrupt(void *ctx, void *flag);
extern u8 MHAL_DISP_DeviceSetBackGroundColor(void *ctx, u32 color);
extern u8 MHAL_DISP_DeviceAddOutInterface(void *ctx, u32 intf);
extern u8 MHAL_DISP_DeviceSetOutputTiming(void *ctx, u32 intf, const struct disp_timing *t);
extern u8 MHAL_DISP_DeviceSetTimeZoneConfig(void *ctx, u16 *zone);
extern u8 MHAL_DISP_DeviceEnable(void *ctx, u8 en);
extern u8 MHAL_DISP_DeviceSetColorTempeture(void *ctx, const struct disp_colortemp *ct);
extern u8 MHAL_DISP_VideoLayerCreateInstance(const struct disp_alloc *alloc, u32 id, void **ctx);
extern u8 MHAL_DISP_VideoLayerDestoryInstance(void *ctx);
extern u8 MHAL_DISP_VideoLayerBind(void *ctx, void *dev);
extern u8 MHAL_DISP_VideoLayerUnBind(void *ctx, void *dev);
extern u8 MHAL_DISP_VideoLayerEnable(void *ctx, u8 en);
extern u8 MHAL_DISP_InputPortCreateInstance(const struct disp_alloc *alloc, void *layer, u32 port,
					    void **ctx);
extern u8 MHAL_DISP_InputPortDestroyInstance(void *ctx);
extern u8 MHAL_DISP_InputPortEnable(void *ctx, u8 en);
extern bool MhalPnlCreateInstance(void **ctx, u32 link);
extern bool MhalPnlDestroyInstance(void *ctx);
extern bool MhalPnlSetParamConfig(void *ctx, struct pnl_param *param);
extern bool MhalPnlSetMipiDsiConfig(void *ctx, struct pnl_dsi *dsi);
extern s32 MHAL_RGN_GopInit(void);
extern s32 MHAL_RGN_GopSetBaseWindow(u32 gop, struct rgn_window *src, struct rgn_window *dst);
extern s32 MHAL_RGN_GopSetColorkey(u32 gop, u8 en, u8 r, u8 g, u8 b, u32 fmt, u8 en2);
extern s32 MHAL_RGN_GopSetAlphaType(u32 gop, u32 gwin, u32 type, u8 val);
/* ARGB1555's alpha for A=0 (level 0) and A=1 (level 1) pixels; GOP 0 only */
extern s32 MHAL_RGN_GopSetArgb1555AlphaVal(u32 gop, u32 gwin, u32 level, u8 val);
extern s32 MHAL_RGN_GopSetAlphaZeroOpaque(u32 gop, u8 en, u8 const_alpha, u32 fmt);
extern s32 MHAL_RGN_GopGwinSetPixelFormat(u32 gop, u32 gwin, u32 fmt);
extern s32 MHAL_RGN_GopGwinSetWindow(u32 gop, u32 gwin, u32 w, u32 h, u32 stride, u32 x, u32 y);
extern s32 MHAL_RGN_GopGwinSetBuffer(u32 gop, u32 gwin, u64 miu_addr);
extern s32 MHAL_RGN_GopGwinEnable(u32 gop, u32 gwin);
extern s32 MHAL_RGN_GopGwinDisable(u32 gop, u32 gwin);
extern int MApi_GFX_SetNearestMode(u8 enable);	/* exported by device/mhal */

/* mhal.ko's GFX API (apiGFX.c), as Miyoo's 0628 build takes it; the
 * GFX_Result calls return GFX_SUCCESS, and GFX_INIT_FAIL before
 * MApi_GFX_Init. */
#define GFX_SUCCESS	1
#define GFX_VCMD_128K	5		/* GFX_VcmqBufSize */
#define GFX_CKEY_ARGB_EQ 4		/* GFX_ColorKeyMode, what mi_gfx passes with a key off */
#define GE_QUEUE_SIZE	0x20000		/* mi_gfx's */
#define GE_PHYS		0x1F281200
#define RIU_PHYS	0x1F000000
struct gfx_config {			/* GFX_Config */
	u8 miu, dither;
	u32 vcmdq_size;
	u64 vcmdq_addr;			/* MIU */
	u8 is_hk, is_compt;
} __packed;
struct gfx_buffer_info {		/* GFX_BufferInfo */
	u64 addr;			/* MIU */
	u32 width, height, pitch, fmt;
};
struct gfx_block { u16 x, y, width, height; };
union gfx_dst_block {			/* a GFX_Block, or the unused GFX_Trapezoid */
	struct gfx_block blk;
	u8 trapezoid[12];
};
struct gfx_draw_rect {			/* GFX_DrawRect */
	struct gfx_block src;
	union gfx_dst_block dst;
};
struct gfx_rgb { u8 b, g, r, a; };	/* GFX_RgbColor */
struct gfx_rect_fill {			/* GFX_RectFillInfo */
	union gfx_dst_block dst;
	u32 fmt;
	struct gfx_rgb start, end;
	u32 flag;
};
struct gfx_point { u16 x, y; };
extern void MApi_GFX_Init(struct gfx_config *cfg);
extern u32 MApi_GFX_SetVCmdBuffer(u64 addr, u32 size);
extern u32 MApi_GFX_EnableVCmdQueue(u16 enable);
extern u32 MApi_GFX_EnableAlphaBlending(u8 enable);
extern u32 MApi_GFX_EnableDFBBlending(u8 enable);
extern u32 MApi_GFX_SetDFBBldOP(u32 src, u32 dst);
extern u32 MApi_GFX_SetDFBBldConstColor(struct gfx_rgb color);
extern u32 MApi_GFX_SetDFBBldFlags(u16 flags);
extern u32 MApi_GFX_SetSrcColorKey(u8 enable, u32 mode, u32 fmt, void *start, void *end);
extern u32 MApi_GFX_SetDstColorKey(u8 enable, u32 mode, u32 fmt, void *start, void *end);
extern u32 MApi_GFX_SetRotate(u32 quarter_turns);
extern u32 MApi_GFX_SetMirror(u8 x, u8 y);
extern u32 MApi_GFX_SetSrcBufferInfo(struct gfx_buffer_info *info, u32 offset);
extern u32 MApi_GFX_SetDstBufferInfo(struct gfx_buffer_info *info, u32 offset);
extern u32 MApi_GFX_SetClip(struct gfx_point *v0, struct gfx_point *v1);
extern u32 MApi_GFX_BeginDraw(void);
extern u32 MApi_GFX_EndDraw(void);
extern u32 MApi_GFX_BitBlt(struct gfx_draw_rect *rect, u32 drawflag);
extern u32 MApi_GFX_RectFill(struct gfx_rect_fill *fill);
extern u16 MApi_GFX_SetNextTAGID(void);
extern u8 MApi_GE_TagIsFinish(u16 tag);
extern u8 MApi_GE_SupportInterrupt(void);
extern u32 MAPI_GE_GetIrqNum(u32 *irq);
extern u32 MApi_GE_EnableInterrupt(void);
extern u32 MApi_GE_DisableInterrupt(void);
extern u32 MApi_GE_ClearInterrupt(void);

/* The kernel's mmap_reserved= areas (drivers/sstar/mma_heap): the boot logo
 * is "fb". The same table mi_sys's FreeMMAPReservedArea walks. */
struct mmap_reserved {
	int miu;
	unsigned long size;
	char name[32];
	unsigned long max_start, max_end;
	phys_addr_t start;
};
extern struct mmap_reserved mmap_reserved_config[];
extern int mstar_driver_boot_mmap_reserved_buffer_num;

/* Miyoo's MI_FB_GlobalAlpha_t and the ioctls `l` calls. */
struct mi_fb_global_alpha {
	u8 enable, channel, alpha0, alpha1, global, reserved;
};
#define FBIOGET_GLOBAL_ALPHA _IOR('F', 0x64, struct mi_fb_global_alpha)
#define FBIOSET_GLOBAL_ALPHA _IOW('F', 0x65, struct mi_fb_global_alpha)

struct chutney_fb {
	struct drm_framebuffer base;
	struct drm_gem_cma_object *obj;
};
#define to_chutney_fb(f) container_of(f, struct chutney_fb, base)

struct chutney {
	struct drm_device *drm;
	struct platform_device *pdev;
	struct drm_simple_display_pipe pipe;
	struct drm_plane overlay;
	struct drm_connector connector;
	void *disp, *pnl;		/* mhal's display device and panel */
	void *logo_layer, *logo_port;	/* video layer 0 and its port 0 (from the first frame) */
	bool panel_up;			/* U-Boot left the panel on (dsi_streaming) */
	u32 irq;
	u16 timing_w, timing_h;		/* the panel's */
	/* hardware state last programmed, under hw_lock */
	struct mutex hw_lock;
	u32 fmt, drm_format, width, height, pitch;
	bool gwin_on;
	u32 ov_fmt, ov_w, ov_h, ov_pitch, ov_x, ov_y;
	bool ov_on;
	/* the boot logo's reserved area: 0 shown, 1 our buffer set, 2 freed */
	int logo;
	struct work_struct logo_work;
	struct mi_fb_global_alpha alpha;
	/* /dev/fb0 */
	struct fb_info *info;
	struct drm_gem_cma_object *fbdev_obj;
	struct chutney_fb *fbdev_fb;
	/* the GE: every mhal GFX call under ge_lock */
	struct mutex ge_lock;
	bool ge_nearest;
	void *ge_queue;
	dma_addr_t ge_queue_dma;
	u32 ge_irq;			/* 0: polled */
	atomic_t ge_irqs;		/* interrupts taken, for waiters */
	wait_queue_head_t ge_wq;
	struct list_head ge_ops;	/* queued operations, oldest first */
	struct delayed_work ge_reap;
};

/* A GEM object: the CMA helpers' (dumb buffers, /dev/fb0's, imports),
 * write-combined, or a cached one of DRM_IOCTL_CHUTNEY_GEM_CREATE's. */
struct chutney_bo {
	struct drm_gem_cma_object cma;	/* first: the CMA helpers kfree it as theirs */
	void *cookie;			/* cached: the DMA API's handle; cma.vaddr is NULL */
};
#define to_chutney_bo(g) container_of(to_drm_gem_cma_obj(g), struct chutney_bo, cma)

/* An operation handed to the GE, holding its buffers until its tag is done:
 * a client that dies mid-blit must not free pages the engine still writes. */
struct ge_op {
	struct list_head node;
	u16 tag;
	struct drm_gem_object *gem[2];
};

struct chutney_file {
	bool ge_nearest;		/* the GE filter it asked for */
};

static const struct disp_alloc disp_alloc_ops;	/* mhal's memory, from CMA (below) */

static u32 gop_format(u32 drm_format)
{
	switch (drm_format) {
	case DRM_FORMAT_ARGB8888:
	case DRM_FORMAT_XRGB8888:
		return RGN_ARGB8888;
	case DRM_FORMAT_RGB565:
		return RGN_RGB565;
	case DRM_FORMAT_ARGB1555:
	case DRM_FORMAT_XRGB1555:
		return RGN_ARGB1555;
	case DRM_FORMAT_ARGB4444:
	case DRM_FORMAT_XRGB4444:
		return RGN_ARGB4444;
	}
	return RGN_ARGB8888;
}

static bool has_alpha(u32 drm_format)
{
	switch (drm_format) {
	case DRM_FORMAT_ARGB8888:
	case DRM_FORMAT_ARGB1555:
	case DRM_FORMAT_ARGB4444:
		return true;
	}
	return false;
}

static const u32 formats[] = {
	DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, DRM_FORMAT_RGB565,
	DRM_FORMAT_XRGB1555, DRM_FORMAT_ARGB1555, DRM_FORMAT_XRGB4444, DRM_FORMAT_ARGB4444,
};

/* Formats with alpha follow the global-alpha setting (constant 0xff by
 * default, as /dev/l left it); the X formats are opaque. */
static void apply_alpha(struct chutney *c, u32 drm_format)
{
	const struct mi_fb_global_alpha *a = &c->alpha;

	if (has_alpha(drm_format) && a->enable && a->channel)
		MHAL_RGN_GopSetAlphaType(GOP, GWIN, RGN_ALPHA_PIXEL, a->global);
	else if (has_alpha(drm_format))
		MHAL_RGN_GopSetAlphaType(GOP, GWIN, RGN_ALPHA_CONSTANT, a->global);
	else
		MHAL_RGN_GopSetAlphaType(GOP, GWIN, RGN_ALPHA_CONSTANT, 0xff);
}

/* ---- framebuffers ---- */

static void chutney_fb_destroy(struct drm_framebuffer *fb)
{
	struct chutney_fb *cfb = to_chutney_fb(fb);

	drm_framebuffer_cleanup(fb);
	drm_gem_object_unreference_unlocked(&cfb->obj->base);
	kfree(cfb);
}

static int chutney_fb_create_handle(struct drm_framebuffer *fb, struct drm_file *file,
				    unsigned int *handle)
{
	return drm_gem_handle_create(file, &to_chutney_fb(fb)->obj->base, handle);
}

static const struct drm_framebuffer_funcs chutney_fb_funcs = {
	.destroy = chutney_fb_destroy,
	.create_handle = chutney_fb_create_handle,
};

/* Takes over the caller's reference to obj. */
static struct chutney_fb *chutney_fb_alloc(struct drm_device *drm,
					   const struct drm_mode_fb_cmd2 *cmd,
					   struct drm_gem_cma_object *obj)
{
	struct chutney_fb *cfb = kzalloc(sizeof(*cfb), GFP_KERNEL);
	int ret;

	if (!cfb)
		return ERR_PTR(-ENOMEM);
	drm_helper_mode_fill_fb_struct(&cfb->base, cmd);
	cfb->obj = obj;
	ret = drm_framebuffer_init(drm, &cfb->base, &chutney_fb_funcs);
	if (ret) {
		kfree(cfb);
		return ERR_PTR(ret);
	}
	return cfb;
}

static struct drm_framebuffer *chutney_fb_create(struct drm_device *drm, struct drm_file *file,
						 const struct drm_mode_fb_cmd2 *cmd)
{
	int cpp = drm_format_plane_cpp(cmd->pixel_format, 0);
	struct drm_gem_object *gem;
	struct chutney_fb *cfb;
	size_t need;

	if (!cpp || drm_format_num_planes(cmd->pixel_format) != 1 || !cmd->width || !cmd->height)
		return ERR_PTR(-EINVAL);
	gem = drm_gem_object_lookup(file, cmd->handles[0]);
	if (!gem)
		return ERR_PTR(-ENOENT);
	need = (size_t)cmd->offsets[0] + (size_t)cmd->pitches[0] * (cmd->height - 1) +
	       cmd->width * cpp;
	if (gem->size < need) {
		drm_gem_object_unreference_unlocked(gem);
		return ERR_PTR(-EINVAL);
	}
	cfb = chutney_fb_alloc(drm, cmd, to_drm_gem_cma_obj(gem));
	if (IS_ERR(cfb)) {
		drm_gem_object_unreference_unlocked(gem);
		return ERR_CAST(cfb);
	}
	return &cfb->base;
}

static const struct drm_mode_config_funcs chutney_mode_config_funcs = {
	.fb_create = chutney_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

/*
 * drm_atomic_helper_commit_tail with an interruptible vblank wait: the
 * helper's wait puts the flip kworker in D state, adding 1.0 to the load
 * average. A kworker takes no signals, so the interruptible wait behaves the same.
 */
static void chutney_wait_for_vblanks(struct drm_device *dev, struct drm_atomic_state *old_state)
{
	struct drm_crtc *crtc;
	struct drm_crtc_state *old_crtc_state;
	int i;

	for_each_crtc_in_state(old_state, crtc, old_crtc_state, i) {
		/* the helper's trick: ->enable marks a held vblank reference */
		old_crtc_state->enable = false;
		if (!crtc->state->enable || old_state->legacy_cursor_update ||
		    !drm_atomic_helper_framebuffer_changed(dev, old_state, crtc) ||
		    drm_crtc_vblank_get(crtc))
			continue;
		old_crtc_state->enable = true;
		old_crtc_state->last_vblank_count = drm_crtc_vblank_count(crtc);
	}

	for_each_crtc_in_state(old_state, crtc, old_crtc_state, i) {
		if (!old_crtc_state->enable)
			continue;
		if (!wait_event_interruptible_timeout(dev->vblank[i].queue,
				old_crtc_state->last_vblank_count != drm_crtc_vblank_count(crtc),
				msecs_to_jiffies(50)))
			WARN(1, "[CRTC:%d] vblank wait timed out\n", crtc->base.id);
		drm_crtc_vblank_put(crtc);
	}
}

static void chutney_commit_tail(struct drm_atomic_state *state)
{
	struct drm_device *dev = state->dev;

	drm_atomic_helper_commit_modeset_disables(dev, state);
	drm_atomic_helper_commit_planes(dev, state, 0);
	drm_atomic_helper_commit_modeset_enables(dev, state);
	drm_atomic_helper_commit_hw_done(state);
	chutney_wait_for_vblanks(dev, state);
	drm_atomic_helper_cleanup_planes(dev, state);
}

static struct drm_mode_config_helper_funcs chutney_mode_config_helpers = {
	.atomic_commit_tail = chutney_commit_tail,
};

/* ---- the panel ---- */
/* A mode for a source size; the GOP stretches it over the panel timing. */
static void fill_mode(struct drm_display_mode *m, u16 w, u16 h)
{
	memset(m, 0, sizeof(*m));
	m->hdisplay = w;
	m->hsync_start = w + 16;
	m->hsync_end = w + 32;
	m->htotal = w + 64;
	m->vdisplay = h;
	m->vsync_start = h + 2;
	m->vsync_end = h + 4;
	m->vtotal = h + 8;
	m->clock = m->htotal * m->vtotal * 60 / 1000;
	m->type = DRM_MODE_TYPE_DRIVER;
	drm_mode_set_name(m);
	drm_mode_set_crtcinfo(m, 0);   /* vblank timestamps need crtc_clock */
}

static bool size_ok(struct chutney *c, u32 w, u32 h)
{
	return (w == FB_W && h == FB_H) ||
	       (w == c->timing_w && h == c->timing_h && w <= MAX_W && h <= MAX_H);
}

static int chutney_get_modes(struct drm_connector *connector)
{
	struct chutney *c = connector->dev->dev_private;
	struct drm_display_mode *m;
	int n = 0;

	m = drm_mode_create(connector->dev);
	if (m) {
		fill_mode(m, FB_W, FB_H);
		m->type |= DRM_MODE_TYPE_PREFERRED;
		drm_mode_probed_add(connector, m);
		n++;
	}
	if (c->timing_w && size_ok(c, c->timing_w, c->timing_h) &&
	    (c->timing_w != FB_W || c->timing_h != FB_H)) {
		m = drm_mode_create(connector->dev);
		if (m) {
			fill_mode(m, c->timing_w, c->timing_h);
			drm_mode_probed_add(connector, m);
			n++;
		}
	}
	return n;
}

static enum drm_mode_status chutney_mode_valid(struct drm_connector *connector,
					       struct drm_display_mode *mode)
{
	return size_ok(connector->dev->dev_private, mode->hdisplay, mode->vdisplay) ?
	       MODE_OK : MODE_BAD;
}

static const struct drm_connector_helper_funcs chutney_connector_helper_funcs = {
	.get_modes = chutney_get_modes,
	.mode_valid = chutney_mode_valid,
};

static enum drm_connector_status chutney_detect(struct drm_connector *connector, bool force)
{
	return connector_status_connected;
}

static const struct drm_connector_funcs chutney_connector_funcs = {
	.dpms = drm_atomic_helper_connector_dpms,
	.detect = chutney_detect,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.reset = drm_atomic_helper_connector_reset,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

/* The window over the whole panel: stretched when the timing is larger. */
static void set_base_window(struct chutney *c)
{
	struct rgn_window src = { 0, 0, c->width, c->height };
	struct rgn_window dst = { 0, 0, c->timing_w ?: c->width, c->timing_h ?: c->height };

	MHAL_RGN_GopSetBaseWindow(GOP, &src, &dst);
}

static int chutney_check(struct drm_simple_display_pipe *pipe,
			 struct drm_plane_state *plane_state, struct drm_crtc_state *crtc_state)
{
	struct drm_framebuffer *fb = plane_state->fb;

	/* the window's address is set in bytes; MI blocks want 16-byte pitches */
	if (fb && (fb->pitches[0] & 15))
		return -EINVAL;
	/* the mode config's floor is the overlay's; the primary stretches up only */
	if (fb && (fb->width < FB_W || fb->height < FB_H))
		return -EINVAL;
	return 0;
}

static void chutney_enable(struct drm_simple_display_pipe *pipe, struct drm_crtc_state *crtc_state)
{
	struct chutney *c = pipe->crtc.dev->dev_private;

	mutex_lock(&c->hw_lock);
	MHAL_RGN_GopSetColorkey(GOP, 0, 0, 0, 0, 0, 0);
	c->fmt = ~0U;
	c->drm_format = 0;
	c->width = 0;
	mutex_unlock(&c->hw_lock);
	drm_crtc_vblank_on(&pipe->crtc);
}

static void chutney_disable(struct drm_simple_display_pipe *pipe)
{
	struct chutney *c = pipe->crtc.dev->dev_private;

	drm_crtc_vblank_off(&pipe->crtc);
	mutex_lock(&c->hw_lock);
	MHAL_RGN_GopGwinDisable(GOP, GWIN);
	c->gwin_on = false;
	mutex_unlock(&c->hw_lock);
}

/*
 * The GOP latches the window registers at vsync; the commit's event goes
 * out at that vsync.
 */
static void chutney_update(struct drm_simple_display_pipe *pipe, struct drm_plane_state *old)
{
	struct chutney *c = pipe->crtc.dev->dev_private;
	struct drm_plane_state *state = pipe->plane.state;
	struct drm_crtc *crtc = &pipe->crtc;
	struct drm_pending_vblank_event *event = crtc->state->event;
	struct drm_framebuffer *fb = state->fb;

	if (fb) {
		int cpp = drm_format_plane_cpp(fb->pixel_format, 0);
		u32 fmt = gop_format(fb->pixel_format);
		u32 w = state->src_w >> 16, h = state->src_h >> 16;
		u64 miu = to_chutney_fb(fb)->obj->paddr - MIU_BASE + fb->offsets[0] +
			  (state->src_y >> 16) * fb->pitches[0] + (state->src_x >> 16) * cpp;

		mutex_lock(&c->hw_lock);
		if (fb->pixel_format != c->drm_format) {
			if (fmt != c->fmt) {
				MHAL_RGN_GopSetAlphaZeroOpaque(GOP, 0, 0, fmt);
				MHAL_RGN_GopGwinSetPixelFormat(GOP, GWIN, fmt);
				c->fmt = fmt;
				c->width = 0;
			}
			apply_alpha(c, fb->pixel_format);
			c->drm_format = fb->pixel_format;
		}
		if (w != c->width || h != c->height || fb->pitches[0] != c->pitch) {
			MHAL_RGN_GopGwinSetWindow(GOP, GWIN, w, h, fb->pitches[0], 0, 0);
			c->width = w;
			c->height = h;
			c->pitch = fb->pitches[0];
			set_base_window(c);
		}
		MHAL_RGN_GopGwinSetBuffer(GOP, GWIN, miu);
		if (!c->gwin_on) {
			MHAL_RGN_GopGwinEnable(GOP, GWIN);
			c->gwin_on = true;
		}
		if (!READ_ONCE(c->logo)) {
			/* the GOP covers the logo from this frame's vsync; logo_work
			 * then takes its layer down unseen */
			WRITE_ONCE(c->logo, 1);
		}
		mutex_unlock(&c->hw_lock);
	}

	if (event) {
		crtc->state->event = NULL;
		spin_lock_irq(&crtc->dev->event_lock);
		if (crtc->state->active && drm_crtc_vblank_get(crtc) == 0)
			drm_crtc_arm_vblank_event(crtc, event);
		else
			drm_crtc_send_vblank_event(crtc, event);
		spin_unlock_irq(&crtc->dev->event_lock);
	}
}

static const struct drm_simple_display_pipe_funcs chutney_pipe_funcs = {
	.enable = chutney_enable,
	.disable = chutney_disable,
	.check = chutney_check,
	.update = chutney_update,
};

static const u32 overlay_formats[] = { DRM_FORMAT_ARGB1555 };

static void mode_size(struct chutney *c, const struct drm_crtc_state *cs, u32 *w, u32 *h)
{
	*w = cs && cs->mode.hdisplay ? cs->mode.hdisplay : c->timing_w;
	*h = cs && cs->mode.vdisplay ? cs->mode.vdisplay : c->timing_h;
}

static int overlay_check(struct drm_plane *plane, struct drm_plane_state *state)
{
	struct chutney *c = plane->dev->dev_private;
	struct drm_crtc_state *cs = NULL;
	struct drm_rect clip = { 0 };
	u32 w, h;

	if (state->fb && (state->fb->pitches[0] & 15))
		return -EINVAL;
	if (state->crtc)
		cs = drm_atomic_get_existing_crtc_state(state->state, state->crtc) ?: state->crtc->state;
	mode_size(c, cs, &w, &h);
	clip.x2 = w;
	clip.y2 = h;
	return drm_plane_helper_check_state(state, &clip, DRM_PLANE_HELPER_NO_SCALING,
					    DRM_PLANE_HELPER_NO_SCALING, true, true);
}

static void overlay_off(struct chutney *c)
{
	mutex_lock(&c->hw_lock);
	if (c->ov_on)
		MHAL_RGN_GopGwinDisable(OVERLAY_GOP, 0);
	c->ov_on = false;
	c->ov_fmt = ~0U;
	c->ov_w = 0;
	mutex_unlock(&c->hw_lock);
}

/*
 * GOP 0 cannot scale, so its base window is the panel timing itself and the
 * window is placed where the plane's CRTC position lands in timing pixels;
 * its size stays in pixels (unstretched, unlike the primary).
 */
static void overlay_update(struct drm_plane *plane, struct drm_plane_state *old)
{
	struct chutney *c = plane->dev->dev_private;
	struct drm_plane_state *state = plane->state;
	struct drm_framebuffer *fb = state->fb;
	u32 fmt, w, h, mw, mh, x, y;
	u64 miu;

	if (!fb || !state->visible) {
		overlay_off(c);
		return;
	}
	fmt = gop_format(fb->pixel_format);
	w = drm_rect_width(&state->src) >> 16;
	h = drm_rect_height(&state->src) >> 16;
	mode_size(c, state->crtc->state, &mw, &mh);
	x = (u32)state->dst.x1 * (c->timing_w ?: mw) / mw;
	y = (u32)state->dst.y1 * (c->timing_h ?: mh) / mh;
	miu = to_chutney_fb(fb)->obj->paddr - MIU_BASE + fb->offsets[0] +
	      (state->src.y1 >> 16) * fb->pitches[0] +
	      (state->src.x1 >> 16) * drm_format_plane_cpp(fb->pixel_format, 0);

	mutex_lock(&c->hw_lock);
	if (!c->ov_on) {
		struct rgn_window full = { 0, 0, c->timing_w ?: mw, c->timing_h ?: mh };

		MHAL_RGN_GopSetColorkey(OVERLAY_GOP, 0, 0, 0, 0, 0, 0);
		MHAL_RGN_GopSetBaseWindow(OVERLAY_GOP, &full, &full);
	}
	if (fmt != c->ov_fmt) {
		MHAL_RGN_GopSetAlphaZeroOpaque(OVERLAY_GOP, 0, 0, fmt);
		MHAL_RGN_GopGwinSetPixelFormat(OVERLAY_GOP, 0, fmt);
		MHAL_RGN_GopSetAlphaType(OVERLAY_GOP, 0, RGN_ALPHA_PIXEL, 0xff);
		/* both levels come up opaque: A=0 pixels showed black */
		MHAL_RGN_GopSetArgb1555AlphaVal(OVERLAY_GOP, 0, 0, 0x00);
		MHAL_RGN_GopSetArgb1555AlphaVal(OVERLAY_GOP, 0, 1, 0xff);
		c->ov_fmt = fmt;
		c->ov_w = 0;
	}
	if (w != c->ov_w || h != c->ov_h || fb->pitches[0] != c->ov_pitch || x != c->ov_x ||
	    y != c->ov_y) {
		MHAL_RGN_GopGwinSetWindow(OVERLAY_GOP, 0, w, h, fb->pitches[0], x, y);
		c->ov_w = w;
		c->ov_h = h;
		c->ov_pitch = fb->pitches[0];
		c->ov_x = x;
		c->ov_y = y;
	}
	MHAL_RGN_GopGwinSetBuffer(OVERLAY_GOP, 0, miu);
	if (!c->ov_on) {
		MHAL_RGN_GopGwinEnable(OVERLAY_GOP, 0);
		c->ov_on = true;
	}
	mutex_unlock(&c->hw_lock);
}

static void overlay_disable(struct drm_plane *plane, struct drm_plane_state *old)
{
	overlay_off(plane->dev->dev_private);
}

static const struct drm_plane_funcs overlay_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static const struct drm_plane_helper_funcs overlay_helper_funcs = {
	.atomic_check = overlay_check,
	.atomic_update = overlay_update,
	.atomic_disable = overlay_disable,
};

static irqreturn_t chutney_vsync(int irq, void *arg)
{
	struct chutney *c = arg;
	struct disp_irq_flag flag = { 0 };

	MHAL_DISP_GetDevIrqFlag(c->disp, &flag);
	MHAL_DISP_ClearDevInterrupt(c->disp, &flag);
	/* the GOP's buffer latches at vsync: the logo is hidden now */
	if (READ_ONCE(c->logo) == 1) {
		WRITE_ONCE(c->logo, 2);
		schedule_work(&c->logo_work);
	}
	drm_crtc_handle_vblank(&c->pipe.crtc);
	return IRQ_HANDLED;
}

/*
 * Runs once the GOP hides U-Boot's logo: creating the input port resets the
 * video layer, which shows as torn lines while it is visible.
 * visible), and its mmap_reserved area goes to the page allocator, as
 * mi_sys's FreeMMAPReservedArea("fb") does, with its start cleared so that
 * call finds nothing left to free.
 */
static void logo_work(struct work_struct *work)
{
	struct chutney *c = container_of(work, struct chutney, logo_work);
	int i;

	BUILD_BUG_ON(sizeof(struct mmap_reserved) != 52);
	mutex_lock(&c->hw_lock);
	if (MHAL_DISP_InputPortCreateInstance(&disp_alloc_ops, c->logo_layer, 0, &c->logo_port) == 1 &&
	    c->logo_port)
		MHAL_DISP_InputPortEnable(c->logo_port, 0);
	MHAL_DISP_VideoLayerEnable(c->logo_layer, 0);
	mutex_unlock(&c->hw_lock);
	for (i = 0; i < mstar_driver_boot_mmap_reserved_buffer_num; i++) {
		struct mmap_reserved *r = &mmap_reserved_config[i];

		if (strcmp(r->name, "fb") || !r->start || r->start == 0xffffffff)
			continue;
		free_reserved_area(phys_to_virt(r->start), phys_to_virt(r->start + r->size), 0, "fb");
		r->start = 0;
	}
}

static int chutney_enable_vblank(struct drm_device *drm, unsigned int pipe)
{
	return 0;   /* the interrupt runs from load to unload */
}

static void chutney_disable_vblank(struct drm_device *drm, unsigned int pipe)
{
}

/* ---- /dev/fb0 ---- */

/*
 * Room for three 640x480 or two 752x560 ARGB8888 pages: what fbdev.ko's
 * 4 MiB held of either (yres_virtual = yres * pages, at most 3).
 */
#define FBDEV_SIZE PAGE_ALIGN(3 * FB_W * FB_H * 4)

static u32 fbdev_pages(u32 w, u32 h)
{
	return min_t(u32, FBDEV_SIZE / (w * h * 4), 3);
}

/* The DRM framebuffer /dev/fb0 scans out of, for its current geometry. */
static int fbdev_set_fb(struct chutney *c, u32 w, u32 h)
{
	struct drm_mode_fb_cmd2 cmd = {
		.width = w, .height = h * fbdev_pages(w, h), .pixel_format = DRM_FORMAT_ARGB8888,
		.pitches = { w * 4 },
	};
	struct drm_gem_cma_object *obj = c->fbdev_obj;
	struct chutney_fb *cfb;

	if (c->fbdev_fb && c->fbdev_fb->base.width == w && c->fbdev_fb->base.pitches[0] == w * 4)
		return 0;
	drm_gem_object_reference(&obj->base);
	cfb = chutney_fb_alloc(c->drm, &cmd, obj);
	if (IS_ERR(cfb)) {
		drm_gem_object_unreference_unlocked(&obj->base);
		return PTR_ERR(cfb);
	}
	if (c->fbdev_fb)
		drm_framebuffer_unreference(&c->fbdev_fb->base);
	c->fbdev_fb = cfb;
	return 0;
}

/* Shows the fbdev buffer; does nothing while a DRM master drives the display. */
static int fbdev_commit(struct chutney *c, struct fb_var_screeninfo *var)
{
	struct drm_device *drm = c->drm;
	struct drm_crtc *crtc = &c->pipe.crtc;
	struct drm_plane *plane = &c->pipe.plane;
	struct drm_display_mode mode;
	struct drm_atomic_state *state;
	struct drm_crtc_state *cs;
	struct drm_plane_state *ps;
	struct drm_connector_state *conn;
	int ret;

	if (READ_ONCE(drm->master))
		return 0;
	fill_mode(&mode, var->xres, var->yres);
	drm_modeset_lock_all(drm);
	ret = fbdev_set_fb(c, var->xres, var->yres);
	if (ret)
		goto unlock;
	state = drm_atomic_state_alloc(drm);
	if (!state) {
		ret = -ENOMEM;
		goto unlock;
	}
	state->acquire_ctx = drm->mode_config.acquire_ctx;

	cs = drm_atomic_get_crtc_state(state, crtc);
	ret = PTR_ERR_OR_ZERO(cs);
	if (ret)
		goto fail;
	ret = drm_atomic_set_mode_for_crtc(cs, &mode);
	if (ret)
		goto fail;
	cs->active = true;

	conn = drm_atomic_get_connector_state(state, &c->connector);
	ret = PTR_ERR_OR_ZERO(conn);
	if (ret)
		goto fail;
	ret = drm_atomic_set_crtc_for_connector(conn, crtc);
	if (ret)
		goto fail;

	ps = drm_atomic_get_plane_state(state, plane);
	ret = PTR_ERR_OR_ZERO(ps);
	if (ret)
		goto fail;
	ret = drm_atomic_set_crtc_for_plane(ps, crtc);
	if (ret)
		goto fail;
	drm_atomic_set_fb_for_plane(ps, &c->fbdev_fb->base);
	ps->crtc_x = 0;
	ps->crtc_y = 0;
	ps->crtc_w = var->xres;
	ps->crtc_h = var->yres;
	ps->src_x = 0;
	ps->src_y = var->yoffset << 16;
	ps->src_w = var->xres << 16;
	ps->src_h = var->yres << 16;

	ret = drm_atomic_commit(state);   /* blocking: returns after the vsync */
	if (ret == 0)
		goto unlock;              /* the commit owns the state */
fail:
	drm_atomic_state_free(state);
unlock:
	drm_modeset_unlock_all(drm);
	return ret;
}

static int fbdev_check_var(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct chutney *c = info->par;
	u32 pages;

	if (var->bits_per_pixel != 32 || !size_ok(c, var->xres, var->yres) || var->xoffset)
		return -EINVAL;
	pages = fbdev_pages(var->xres, var->yres);
	var->xres_virtual = var->xres;
	var->yres_virtual = clamp(var->yres_virtual, var->yres, var->yres * pages);
	if (var->yoffset + var->yres > var->yres_virtual)
		return -EINVAL;
	var->red = info->var.red;
	var->green = info->var.green;
	var->blue = info->var.blue;
	var->transp = info->var.transp;
	return 0;
}

static int fbdev_set_par(struct fb_info *info)
{
	struct chutney *c = info->par;

	info->fix.line_length = info->var.xres * 4;
	return fbdev_commit(c, &info->var);
}

/*
 * Returns once the new page is on screen (the commit waits for the vsync),
 * as fbdev.ko's pan did: its callers draw into the other page next.
 */
static int fbdev_pan_display(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct chutney *c = info->par;
	/* the fb core copies var's offsets into info->var only after this returns */
	struct fb_var_screeninfo v = info->var;
	int ret;

	v.xoffset = var->xoffset;
	v.yoffset = var->yoffset;
	ret = fbdev_commit(c, &v);
	return ret;
}

static int fbdev_ioctl(struct fb_info *info, unsigned int cmd, unsigned long arg)
{
	struct chutney *c = info->par;
	struct mi_fb_global_alpha a;
	struct drm_crtc *crtc = &c->pipe.crtc;

	switch (cmd) {
	case FBIO_WAITFORVSYNC:
		if (!crtc->state || !crtc->state->active)
			return -EBUSY;
		drm_crtc_wait_one_vblank(crtc);
		return 0;
	case FBIOGET_GLOBAL_ALPHA:
		return copy_to_user((void __user *)arg, &c->alpha, sizeof(a)) ? -EFAULT : 0;
	case FBIOSET_GLOBAL_ALPHA:
		if (copy_from_user(&a, (void __user *)arg, sizeof(a)))
			return -EFAULT;
		mutex_lock(&c->hw_lock);
		c->alpha = a;
		if (crtc->primary->state && crtc->primary->state->fb)
			apply_alpha(c, crtc->primary->state->fb->pixel_format);
		mutex_unlock(&c->hw_lock);
		return 0;
	}
	return -ENOTTY;
}

/* MIU address in smem_start, as fbdev.ko: map the CPU address behind it. */
static int fbdev_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
	unsigned long size = vma->vm_end - vma->vm_start;
	unsigned long off = vma->vm_pgoff << PAGE_SHIFT;

	if (off > info->fix.smem_len || size > info->fix.smem_len - off)
		return -EINVAL;
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);
	return remap_pfn_range(vma, vma->vm_start,
			       ((info->fix.smem_start + MIU_BASE) >> PAGE_SHIFT) + vma->vm_pgoff,
			       size, vma->vm_page_prot);
}

static struct fb_ops fbdev_ops = {
	.owner = THIS_MODULE,
	.fb_check_var = fbdev_check_var,
	.fb_set_par = fbdev_set_par,
	.fb_pan_display = fbdev_pan_display,
	.fb_ioctl = fbdev_ioctl,
	.fb_mmap = fbdev_mmap,
};

/*
 * The boot logo the rootfs carries (/lib/firmware/chutney-logo.argb, from
 * device/logo): a 640x480 ARGB8888 frame as /dev/fb0 holds one, into its
 * page 0.
 */
static bool logo_load(struct chutney *c)
{
	const struct firmware *fw;
	bool ok;

	if (request_firmware(&fw, "chutney-logo.argb", &c->pdev->dev))
		return false;
	ok = fw->size == FB_W * FB_H * 4;
	if (ok)
		memcpy(c->fbdev_obj->vaddr, fw->data, fw->size);
	release_firmware(fw);
	return ok;
}

static int fbdev_init(struct chutney *c)
{
	struct drm_gem_cma_object *obj;
	struct fb_info *info;
	int ret;

	obj = drm_gem_cma_create(c->drm, FBDEV_SIZE);   /* zeroed by the DMA API */
	if (IS_ERR(obj))
		return PTR_ERR(obj);
	c->fbdev_obj = obj;

	info = framebuffer_alloc(0, c->drm->dev);
	if (!info)
		return -ENOMEM;
	c->info = info;
	info->par = c;
	info->fbops = &fbdev_ops;
	info->flags = FBINFO_DEFAULT | FBINFO_HWACCEL_YPAN;
	info->screen_base = obj->vaddr;
	info->screen_size = obj->base.size;
	strlcpy(info->fix.id, "MStar FB0", sizeof(info->fix.id));
	info->fix.smem_start = obj->paddr - MIU_BASE;
	info->fix.smem_len = obj->base.size;
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_TRUECOLOR;
	info->fix.ypanstep = 1;
	info->fix.line_length = FB_W * 4;
	info->fix.accel = FB_ACCEL_NONE;
	/* fbdev.ko's var for its ARGB8888 layer */
	info->var.xres = info->var.xres_virtual = FB_W;
	info->var.yres = FB_H;
	info->var.yres_virtual = FB_H * fbdev_pages(FB_W, FB_H);
	info->var.bits_per_pixel = 32;
	info->var.blue = (struct fb_bitfield){ 0, 8, 0 };
	info->var.green = (struct fb_bitfield){ 8, 8, 0 };
	info->var.red = (struct fb_bitfield){ 16, 8, 0 };
	info->var.transp = (struct fb_bitfield){ 24, 8, 0 };
	info->var.height = info->var.width = -1;
	info->var.pixclock = 8037;
	info->var.left_margin = info->var.right_margin = info->var.hsync_len = 64;
	info->var.upper_margin = info->var.lower_margin = 32;
	info->var.vsync_len = 2;
	info->var.activate = FB_ACTIVATE_NOW;

	ret = register_framebuffer(info);
	if (ret)
		return ret;
	/* The logo goes up on the GOP, over U-Boot's, and stays until userspace
	 * draws. */
	if (logo_load(c))
		fbdev_commit(c, &info->var);
	return 0;
}

static void fbdev_fini(struct chutney *c)
{
	if (c->info) {
		if (c->info->dev)
			unregister_framebuffer(c->info);
		framebuffer_release(c->info);
	}
	if (c->fbdev_fb)
		drm_framebuffer_unreference(&c->fbdev_fb->base);
	if (c->fbdev_obj)
		drm_gem_object_unreference_unlocked(&c->fbdev_obj->base);
}

/* A DRM client went away: /dev/fb0 is the display again. */
static void chutney_lastclose(struct drm_device *drm)
{
	struct chutney *c = drm->dev_private;

	if (c->info)
		fbdev_commit(c, &c->info->var);
}

/* ---- the driver ---- */

static int chutney_gem_miu(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_gem_miu *args = data;
	struct drm_gem_object *gem = drm_gem_object_lookup(file, args->handle);

	if (!gem)
		return -ENOENT;
	args->miu_addr = to_drm_gem_cma_obj(gem)->paddr - MIU_BASE;
	drm_gem_object_unreference_unlocked(gem);
	return 0;
}

/* setplane for the overlay without being master: what __setplane_internal
 * does for the legacy ioctl, the format and source checks left to the atomic
 * check. plane->fb and plane->crtc are kept as the legacy path keeps them
 * (the lookup's reference moves into plane->fb): this DRM core turns a
 * plane off when its framebuffer is removed only by looking at plane->fb,
 * and that is what takes the icon down when its client exits. */
static int chutney_overlay(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = drm->dev_private;
	struct drm_chutney_overlay *args = data;
	struct drm_plane *plane = &c->overlay;
	struct drm_framebuffer *fb = NULL;
	int ret;

	if (args->fb_id) {
		fb = drm_framebuffer_lookup(drm, args->fb_id);
		if (!fb)
			return -ENOENT;
	}
	drm_modeset_lock_all(drm);
	plane->old_fb = plane->fb;
	if (fb)
		ret = plane->funcs->update_plane(plane, &c->pipe.crtc, fb, args->x, args->y,
						 fb->width, fb->height, 0, 0,
						 fb->width << 16, fb->height << 16);
	else
		ret = plane->funcs->disable_plane(plane);
	if (!ret) {
		plane->crtc = fb ? &c->pipe.crtc : NULL;
		plane->fb = fb;
		fb = NULL;
	} else {
		plane->old_fb = NULL;
	}
	if (fb)
		drm_framebuffer_unreference(fb);
	if (plane->old_fb)
		drm_framebuffer_unreference(plane->old_fb);
	plane->old_fb = NULL;
	drm_modeset_unlock_all(drm);
	return ret;
}

/* ---- GEM: CMA, cached or write-combined ---- */

static struct drm_gem_object *chutney_gem_create_object(struct drm_device *drm, size_t size)
{
	struct chutney_bo *bo = kzalloc(sizeof(*bo), GFP_KERNEL);

	return bo ? &bo->cma.base : NULL;
}

static void chutney_gem_free(struct drm_gem_object *gem)
{
	struct chutney_bo *bo = to_chutney_bo(gem);

	if (!bo->cookie) {
		drm_gem_cma_free_object(gem);
		return;
	}
	dma_free_attrs(gem->dev->dev, gem->size, bo->cookie, bo->cma.paddr,
		       DMA_ATTR_NO_KERNEL_MAPPING);
	drm_gem_object_release(gem);
	kfree(bo);
}

/* With no kernel mapping the pages keep the linear map's cacheable
 * attributes, matching the user's cached mapping (the coherent allocator
 * would remap them uncached under it). */
static int chutney_gem_create(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_gem_create *args = data;
	struct chutney_bo *bo;
	size_t size;
	int ret;

	if (!args->size || args->size > SZ_64M)
		return -EINVAL;
	size = PAGE_ALIGN(args->size);
	bo = kzalloc(sizeof(*bo), GFP_KERNEL);
	if (!bo)
		return -ENOMEM;
	ret = drm_gem_object_init(drm, &bo->cma.base, size);
	if (ret) {
		kfree(bo);
		return ret;
	}
	bo->cookie = dma_alloc_attrs(drm->dev, size, &bo->cma.paddr, GFP_KERNEL | __GFP_NOWARN,
				     DMA_ATTR_NO_KERNEL_MAPPING);
	ret = bo->cookie ? drm_gem_create_mmap_offset(&bo->cma.base) : -ENOMEM;
	if (!ret)
		ret = drm_gem_handle_create(file, &bo->cma.base, &args->handle);
	drm_gem_object_unreference_unlocked(&bo->cma.base);	/* the handle's now, or freed */
	return ret;
}

static int chutney_gem_sync(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_gem_sync *args = data;
	struct drm_gem_object *gem;
	struct chutney_bo *bo;

	if (args->flags & ~(CHUTNEY_SYNC_CLEAN | CHUTNEY_SYNC_INVALIDATE))
		return -EINVAL;
	gem = drm_gem_object_lookup(file, args->handle);
	if (!gem)
		return -ENOENT;
	bo = to_chutney_bo(gem);
	if (bo->cookie && (args->flags & CHUTNEY_SYNC_CLEAN))
		dma_sync_single_for_device(drm->dev, bo->cma.paddr, gem->size, DMA_TO_DEVICE);
	if (bo->cookie && (args->flags & CHUTNEY_SYNC_INVALIDATE))
		dma_sync_single_for_cpu(drm->dev, bo->cma.paddr, gem->size, DMA_FROM_DEVICE);
	drm_gem_object_unreference_unlocked(gem);
	return 0;
}

/* drm_gem_cma_mmap, but a cached object mapped cached. */
static int chutney_mmap(struct file *filp, struct vm_area_struct *vma)
{
	unsigned long size = vma->vm_end - vma->vm_start;
	struct chutney_bo *bo;
	int ret;

	ret = drm_gem_mmap(filp, vma);
	if (ret)
		return ret;
	bo = to_chutney_bo(vma->vm_private_data);
	vma->vm_flags &= ~VM_PFNMAP;
	vma->vm_pgoff = 0;
	if (bo->cookie) {
		vma->vm_page_prot = vm_get_page_prot(vma->vm_flags);
		ret = remap_pfn_range(vma, vma->vm_start, bo->cma.paddr >> PAGE_SHIFT, size,
				      vma->vm_page_prot);
	} else {
		ret = dma_mmap_wc(bo->cma.base.dev->dev, vma, bo->cma.vaddr, bo->cma.paddr, size);
	}
	if (ret)
		drm_gem_vm_close(vma);
	return ret;
}

/* An importer would map a cached object write-combined over our cached
 * mapping: mismatched attributes. */
static struct dma_buf *chutney_prime_export(struct drm_device *drm, struct drm_gem_object *gem,
					    int flags)
{
	if (to_chutney_bo(gem)->cookie)
		return ERR_PTR(-EINVAL);
	return drm_gem_prime_export(drm, gem, flags);
}

/* ---- the GE: mi_gfx's calls into mhal, in its order ---- */
static irqreturn_t ge_isr(int irq, void *arg)
{
	struct chutney *c = arg;

	MApi_GE_ClearInterrupt();
	atomic_inc(&c->ge_irqs);
	wake_up_all(&c->ge_wq);
	return IRQ_HANDLED;
}

static bool ge_done(struct chutney *c, u16 tag)
{
	bool done;

	mutex_lock(&c->ge_lock);
	done = MApi_GE_TagIsFinish(tag);
	mutex_unlock(&c->ge_lock);
	return done;
}

static int ge_wait(struct chutney *c, u16 tag)
{
	const long nap = c->ge_irq ? msecs_to_jiffies(20) : 1;
	unsigned long end = jiffies + HZ;

	for (;;) {
		int seen = atomic_read(&c->ge_irqs);
		long ret;

		if (ge_done(c, tag))
			return 0;
		if (time_after(jiffies, end))
			return -ETIMEDOUT;
		ret = wait_event_interruptible_timeout(c->ge_wq, atomic_read(&c->ge_irqs) != seen, nap);
		if (ret < 0)
			return ret;
	}
}

/* Drops the buffers of the operations the engine has finished. It works in
 * order: the first one not done ends the walk. Reschedules itself while
 * any are left, so a client that died waiting releases them too. */
static void ge_reap(struct chutney *c)
{
	struct ge_op *op, *n;
	LIST_HEAD(done);

	mutex_lock(&c->ge_lock);
	list_for_each_entry_safe(op, n, &c->ge_ops, node) {
		if (!MApi_GE_TagIsFinish(op->tag))
			break;
		list_move_tail(&op->node, &done);
	}
	if (!list_empty(&c->ge_ops))
		schedule_delayed_work(&c->ge_reap, msecs_to_jiffies(20));
	mutex_unlock(&c->ge_lock);
	list_for_each_entry_safe(op, n, &done, node) {
		drm_gem_object_unreference_unlocked(op->gem[0]);
		drm_gem_object_unreference_unlocked(op->gem[1]);
		kfree(op);
	}
}

static void ge_reap_work(struct work_struct *work)
{
	ge_reap(container_of(to_delayed_work(work), struct chutney, ge_reap));
}

/* The filter is mhal state every operation shares. */
static void ge_filter(struct chutney *c, bool nearest)
{
	mutex_lock(&c->ge_lock);
	if (c->ge_nearest != nearest && MApi_GFX_SetNearestMode(nearest) == GFX_SUCCESS)
		c->ge_nearest = nearest;
	mutex_unlock(&c->ge_lock);
}

/* 0 for none. An ARGB1555 destination is the engine's 1555 "DST" format,
 * as mi_gfx gives it. */
static u32 ge_format(u32 drm_format, bool dst, u32 *cpp)
{
	*cpp = 2;
	switch (drm_format) {
	case DRM_FORMAT_XRGB8888:
	case DRM_FORMAT_ARGB8888:
		*cpp = 4;
		return 0xf;
	case DRM_FORMAT_XBGR8888:
	case DRM_FORMAT_ABGR8888:
		*cpp = 4;
		return 0x1f;
	case DRM_FORMAT_RGB565:
		return 0x8;
	case DRM_FORMAT_XRGB1555:
	case DRM_FORMAT_ARGB1555:
		return dst ? 0xc : 0x9;
	case DRM_FORMAT_XRGB4444:
	case DRM_FORMAT_ARGB4444:
		return 0xa;
	}
	return 0;
}

/* A client's buffer as the engine's operand; the reference is the caller's. */
static int ge_operand(struct drm_file *file, const struct drm_chutney_ge_surface *s, bool dst,
		      struct drm_gem_object **gem, struct gfx_buffer_info *info)
{
	u32 cpp, fmt = ge_format(s->format, dst, &cpp);

	if (!fmt || !s->width || !s->height || s->width > 0xffff || s->height > 0xffff ||
	    s->pitch < s->width * cpp)
		return -EINVAL;
	*gem = drm_gem_object_lookup(file, s->handle);
	if (!*gem)
		return -ENOENT;
	if ((u64)s->pitch * (s->height - 1) + s->width * cpp > (*gem)->size) {
		drm_gem_object_unreference_unlocked(*gem);
		*gem = NULL;
		return -EINVAL;
	}
	*info = (struct gfx_buffer_info){
		.addr = to_drm_gem_cma_obj(*gem)->paddr - MIU_BASE,
		.width = s->width,
		.height = s->height,
		.pitch = s->pitch,
		.fmt = fmt,
	};
	return 0;
}

static bool ge_rect_in(const struct drm_chutney_ge_rect *r, u32 w, u32 h)
{
	return r->x >= 0 && r->y >= 0 && r->w && r->h && (u64)r->x + r->w <= w &&
	       (u64)r->y + r->h <= h;
}

/* The operation's tag on the list with its buffers (whose references it
 * takes), or the buffers dropped when the engine refused it. */
static int ge_queued(struct chutney *c, struct ge_op *op, bool ok, u16 tag)
{
	if (ok) {
		op->tag = tag;
		list_add_tail(&op->node, &c->ge_ops);
	}
	mutex_unlock(&c->ge_lock);
	if (!ok) {
		drm_gem_object_unreference_unlocked(op->gem[0]);
		drm_gem_object_unreference_unlocked(op->gem[1]);
		kfree(op);
		return -EIO;
	}
	ge_reap(c);
	return 0;
}

/* dst_rect is not checked against dst, since a turned copy's footprint is
 * not dst_rect's; the clip, the whole of dst, keeps the engine inside dst's
 * buffer. */
static int chutney_ge_blit(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = drm->dev_private;
	struct drm_chutney_ge_blit *a = data;
	struct drm_chutney_ge_rect sr = a->src_rect;
	const struct drm_chutney_ge_rect *dr = &a->dst_rect;
	struct gfx_buffer_info s, d;
	struct gfx_rgb zero = { 0 };
	struct gfx_rgb cc = { a->const_color, a->const_color >> 8, a->const_color >> 16,
			      a->const_color >> 24 };
	struct gfx_point v0 = { 0, 0 }, v1;
	struct gfx_draw_rect rect;
	struct ge_op *op;
	u16 flags, tag = 0;
	bool ok;
	int ret;

	if (a->src_blend > 0xa || a->dst_blend > 0xa || a->blend_flags & ~0xffu || a->rotate > 3 ||
	    a->mirror & ~(CHUTNEY_GE_MIRROR_X | CHUTNEY_GE_MIRROR_Y) ||
	    dr->x < 0 || dr->y < 0 || dr->x > 0xffff || dr->y > 0xffff ||
	    !dr->w || !dr->h || dr->w > 0xffff || dr->h > 0xffff)
		return -EINVAL;
	op = kzalloc(sizeof(*op), GFP_KERNEL);
	if (!op)
		return -ENOMEM;
	ret = ge_operand(file, &a->src, false, &op->gem[0], &s);
	if (!ret)
		ret = ge_operand(file, &a->dst, true, &op->gem[1], &d);
	if (!ret && !ge_rect_in(&sr, s.width, s.height))
		ret = -EINVAL;
	if (ret) {
		drm_gem_object_unreference_unlocked(op->gem[0]);
		drm_gem_object_unreference_unlocked(op->gem[1]);
		kfree(op);
		return ret;
	}
	/* COLORIZE and SRC_PREMULTCOLOR only with a constant colour */
	flags = a->blend_flags & ~(CHUTNEY_GE_BLEND_COLORIZE | CHUTNEY_GE_BLEND_SRC_PREMULTCOLOR);
	if (a->const_color)
		flags = a->blend_flags;
	/* a mirrored copy reads its source from the far edge */
	if (a->mirror & CHUTNEY_GE_MIRROR_X)
		sr.x += sr.w - 1;
	if (a->mirror & CHUTNEY_GE_MIRROR_Y)
		sr.y += sr.h - 1;
	rect.src = (struct gfx_block){ sr.x, sr.y, sr.w, sr.h };
	memset(&rect.dst, 0, sizeof(rect.dst));
	rect.dst.blk = (struct gfx_block){ dr->x, dr->y, dr->w, dr->h };
	v1 = (struct gfx_point){ d.width - 1, d.height - 1 };

	mutex_lock(&c->ge_lock);
	MApi_GFX_BeginDraw();
	MApi_GFX_SetSrcColorKey(0, GFX_CKEY_ARGB_EQ, 0xf, &zero, &zero);
	MApi_GFX_SetDstColorKey(0, GFX_CKEY_ARGB_EQ, 0xf, &zero, &zero);
	MApi_GFX_EnableAlphaBlending(1);
	MApi_GFX_SetDFBBldOP(a->src_blend, a->dst_blend);
	MApi_GFX_EnableDFBBlending(1);
	MApi_GFX_SetDFBBldConstColor(cc);
	MApi_GFX_SetDFBBldFlags(flags);
	MApi_GFX_SetRotate(a->rotate);
	MApi_GFX_SetMirror(!!(a->mirror & CHUTNEY_GE_MIRROR_X), !!(a->mirror & CHUTNEY_GE_MIRROR_Y));
	MApi_GFX_SetSrcBufferInfo(&s, 0);
	MApi_GFX_SetDstBufferInfo(&d, 0);
	MApi_GFX_SetClip(&v0, &v1);
	/* drawflag 1: scale, the only bit mi_gfx sets */
	ok = MApi_GFX_BitBlt(&rect, sr.w != dr->w || sr.h != dr->h) == GFX_SUCCESS;
	if (ok)
		tag = MApi_GFX_SetNextTAGID();
	MApi_GFX_EndDraw();
	ret = ge_queued(c, op, ok, tag);
	a->fence = tag;
	return ret;
}

/* mi_gfx's QuickFill: a plain ONE, ZERO fill, colour keys off. The turn and
 * mirror the last blit left are reset (mi_gfx left them). */
static int chutney_ge_fill(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = drm->dev_private;
	struct drm_chutney_ge_fill *a = data;
	struct gfx_rgb zero = { 0 };
	struct gfx_rgb color = { a->color, a->color >> 8, a->color >> 16, a->color >> 24 };
	struct gfx_point v0 = { 0, 0 }, v1;
	struct gfx_buffer_info d;
	struct gfx_rect_fill fill;
	struct ge_op *op;
	u16 tag = 0;
	bool ok;
	int ret;

	op = kzalloc(sizeof(*op), GFP_KERNEL);
	if (!op)
		return -ENOMEM;
	ret = ge_operand(file, &a->dst, true, &op->gem[0], &d);
	if (!ret && !ge_rect_in(&a->rect, d.width, d.height))
		ret = -EINVAL;
	if (ret) {
		drm_gem_object_unreference_unlocked(op->gem[0]);
		kfree(op);
		return ret;
	}
	memset(&fill, 0, sizeof(fill));
	fill.dst.blk = (struct gfx_block){ a->rect.x, a->rect.y, a->rect.w, a->rect.h };
	fill.fmt = d.fmt;
	fill.start = fill.end = color;
	v1 = (struct gfx_point){ d.width - 1, d.height - 1 };

	mutex_lock(&c->ge_lock);
	MApi_GFX_EnableAlphaBlending(1);
	MApi_GFX_SetDFBBldOP(CHUTNEY_GE_BLD_ONE, CHUTNEY_GE_BLD_ZERO);
	MApi_GFX_SetDFBBldFlags(0);
	MApi_GFX_EnableDFBBlending(1);
	MApi_GFX_SetSrcColorKey(0, GFX_CKEY_ARGB_EQ, 0xf, &zero, &zero);
	MApi_GFX_SetDstColorKey(0, GFX_CKEY_ARGB_EQ, 0xf, &zero, &zero);
	MApi_GFX_BeginDraw();
	MApi_GFX_SetRotate(0);
	MApi_GFX_SetMirror(0, 0);
	MApi_GFX_SetClip(&v0, &v1);
	MApi_GFX_SetDstBufferInfo(&d, 0);
	ok = MApi_GFX_RectFill(&fill) == GFX_SUCCESS;
	if (ok)
		tag = MApi_GFX_SetNextTAGID();
	MApi_GFX_EndDraw();
	ret = ge_queued(c, op, ok, tag);
	a->fence = tag;
	return ret;
}

static int chutney_ge_wait(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = drm->dev_private;
	struct drm_chutney_ge_wait *a = data;
	u16 tag = a->fence;
	int ret;

	if (a->all) {
		mutex_lock(&c->ge_lock);
		tag = MApi_GFX_SetNextTAGID();
		mutex_unlock(&c->ge_lock);
	}
	ret = ge_wait(c, tag);
	ge_reap(c);
	return ret;
}

/* mi_gfx's Open, the queue from CMA in place of MMA: the GE answers
 * GFX_INIT_FAIL until this. */
static int ge_init(struct chutney *c)
{
	struct gfx_config cfg = { .vcmdq_size = GE_QUEUE_SIZE, .is_hk = 1, .is_compt = 1 };
	u32 irq = 0;
	int ret;

	BUILD_BUG_ON(sizeof(struct gfx_config) != 0x10);
	BUILD_BUG_ON(sizeof(struct gfx_buffer_info) != 0x18);
	BUILD_BUG_ON(sizeof(struct gfx_draw_rect) != 0x14);
	BUILD_BUG_ON(sizeof(struct gfx_rect_fill) != 0x1c);
	c->ge_queue = dma_alloc_coherent(&c->pdev->dev, GE_QUEUE_SIZE, &c->ge_queue_dma, GFP_KERNEL);
	if (!c->ge_queue)
		return -ENOMEM;
	cfg.vcmdq_addr = c->ge_queue_dma - MIU_BASE;
	MApi_GFX_Init(&cfg);
	MApi_GFX_EnableVCmdQueue(MApi_GFX_SetVCmdBuffer(cfg.vcmdq_addr, GFX_VCMD_128K) == GFX_SUCCESS);
	/* mi_gfx's state after Open; every operation sets its own */
	MApi_GFX_EnableAlphaBlending(0);
	MApi_GFX_SetDFBBldOP(0xb, CHUTNEY_GE_BLD_DESTALPHA);
	MApi_GFX_EnableDFBBlending(1);
	if (MApi_GE_SupportInterrupt()) {
		MAPI_GE_GetIrqNum(&irq);
		if (irq) {
			ret = request_irq(irq, ge_isr, 0, "chutney-ge", c);
			if (ret)
				pr_warn("chutney_drm: GE irq %u: %d, polling\n", irq, ret);
			else
				c->ge_irq = irq;
		}
	}
	if (c->ge_irq)
		MApi_GE_EnableInterrupt();
	return 0;
}

static void ge_fini(struct chutney *c)
{
	struct ge_op *op, *n;
	u16 tag;

	if (!c->ge_queue)
		return;
	mutex_lock(&c->ge_lock);
	tag = MApi_GFX_SetNextTAGID();
	mutex_unlock(&c->ge_lock);
	ge_wait(c, tag);
	cancel_delayed_work_sync(&c->ge_reap);
	ge_reap(c);
	cancel_delayed_work_sync(&c->ge_reap);
	list_for_each_entry_safe(op, n, &c->ge_ops, node) {	/* an engine that never finished */
		drm_gem_object_unreference_unlocked(op->gem[0]);
		drm_gem_object_unreference_unlocked(op->gem[1]);
		kfree(op);
	}
	if (c->ge_irq) {
		MApi_GE_DisableInterrupt();
		free_irq(c->ge_irq, c);
	}
	dma_free_coherent(&c->pdev->dev, GE_QUEUE_SIZE, c->ge_queue, c->ge_queue_dma);
	c->ge_queue = NULL;
}

static int chutney_open(struct drm_device *drm, struct drm_file *file)
{
	file->driver_priv = kzalloc(sizeof(struct chutney_file), GFP_KERNEL);
	return file->driver_priv ? 0 : -ENOMEM;
}

static void chutney_postclose(struct drm_device *drm, struct drm_file *file)
{
	kfree(file->driver_priv);
}

static int chutney_master_set(struct drm_device *drm, struct drm_file *file, bool from_open)
{
	struct chutney_file *cf = file->driver_priv;

	ge_filter(drm->dev_private, cf->ge_nearest);
	return 0;
}

/* also when the master closes or dies */
static void chutney_master_drop(struct drm_device *drm, struct drm_file *file)
{
	ge_filter(drm->dev_private, false);
}

static int chutney_ge_filter(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_ge_filter *args = data;
	struct chutney_file *cf = file->driver_priv;

	mutex_lock(&drm->master_mutex);
	cf->ge_nearest = args->nearest != 0;
	if (drm_is_current_master(file))
		ge_filter(drm->dev_private, cf->ge_nearest);
	mutex_unlock(&drm->master_mutex);
	return 0;
}

static const struct drm_ioctl_desc chutney_ioctls[] = {
	DRM_IOCTL_DEF_DRV(CHUTNEY_GEM_MIU, chutney_gem_miu, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(CHUTNEY_OVERLAY, chutney_overlay, DRM_AUTH | DRM_UNLOCKED),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_FILTER, chutney_ge_filter, DRM_UNLOCKED),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GEM_CREATE, chutney_gem_create, DRM_AUTH | DRM_RENDER_ALLOW | DRM_UNLOCKED),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GEM_SYNC, chutney_gem_sync, DRM_AUTH | DRM_RENDER_ALLOW | DRM_UNLOCKED),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_BLIT, chutney_ge_blit, DRM_AUTH | DRM_RENDER_ALLOW | DRM_UNLOCKED),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_FILL, chutney_ge_fill, DRM_AUTH | DRM_RENDER_ALLOW | DRM_UNLOCKED),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_WAIT, chutney_ge_wait, DRM_AUTH | DRM_RENDER_ALLOW | DRM_UNLOCKED),
};

static const struct file_operations chutney_fops = {
	.owner = THIS_MODULE,
	.open = drm_open,
	.release = drm_release,
	.unlocked_ioctl = drm_ioctl,
	.poll = drm_poll,
	.read = drm_read,
	.llseek = no_llseek,
	.mmap = chutney_mmap,
};

static struct drm_driver chutney_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC | DRIVER_PRIME,
	.lastclose = chutney_lastclose,
	.open = chutney_open,
	.postclose = chutney_postclose,
	.master_set = chutney_master_set,
	.master_drop = chutney_master_drop,
	.fops = &chutney_fops,
	.ioctls = chutney_ioctls,
	.num_ioctls = ARRAY_SIZE(chutney_ioctls),
	.gem_create_object = chutney_gem_create_object,
	.gem_free_object_unlocked = chutney_gem_free,
	.gem_vm_ops = &drm_gem_cma_vm_ops,
	.prime_handle_to_fd = drm_gem_prime_handle_to_fd,
	.prime_fd_to_handle = drm_gem_prime_fd_to_handle,
	.gem_prime_export = chutney_prime_export,
	.gem_prime_import = drm_gem_prime_import,
	.gem_prime_get_sg_table = drm_gem_cma_prime_get_sg_table,
	.gem_prime_import_sg_table = drm_gem_cma_prime_import_sg_table,
	.gem_prime_vmap = drm_gem_cma_prime_vmap,
	.gem_prime_vunmap = drm_gem_cma_prime_vunmap,
	.gem_prime_mmap = drm_gem_cma_prime_mmap,
	.dumb_create = drm_gem_cma_dumb_create,
	.dumb_map_offset = drm_gem_cma_dumb_map_offset,
	.dumb_destroy = drm_gem_dumb_destroy,
	.get_vblank_counter = drm_vblank_no_hw_counter,
	.enable_vblank = chutney_enable_vblank,
	.disable_vblank = chutney_disable_vblank,
	.name = "chutney",
	.desc = "Miyoo Mini Plus GOP",
	.date = "20261016",
	.major = 1,
	.minor = 0,
};

/* ---- mhal's memory: CMA, as MIU addresses (mi_disp gave it MMA) ---- */

struct cma_buf {
	struct list_head node;
	void *vaddr;
	dma_addr_t dma;
	size_t size;
};
static struct device *cma_dev;
static LIST_HEAD(cma_bufs);
static DEFINE_MUTEX(cma_lock);

static s32 disp_alloc(u8 *name, u32 size, u64 *miu)
{
	struct cma_buf *b = kzalloc(sizeof(*b), GFP_KERNEL);

	if (!b)
		return -ENOMEM;
	b->size = PAGE_ALIGN(size);
	b->vaddr = dma_alloc_coherent(cma_dev, b->size, &b->dma, GFP_KERNEL);
	if (!b->vaddr) {
		kfree(b);
		return -ENOMEM;
	}
	mutex_lock(&cma_lock);
	list_add(&b->node, &cma_bufs);
	mutex_unlock(&cma_lock);
	*miu = b->dma - MIU_BASE;
	return 0;
}

static s32 disp_free(u64 miu)
{
	struct cma_buf *b;

	mutex_lock(&cma_lock);
	list_for_each_entry(b, &cma_bufs, node) {
		if (b->dma - MIU_BASE == miu) {
			list_del(&b->node);
			mutex_unlock(&cma_lock);
			dma_free_coherent(cma_dev, b->size, b->vaddr, b->dma);
			kfree(b);
			return 0;
		}
	}
	mutex_unlock(&cma_lock);
	return -EINVAL;
}

static const struct disp_alloc disp_alloc_ops = { disp_alloc, disp_free };

#define DISP_INTF_LCD	16	/* mi_disp's map of /dev/l's E_MI_DISP_INTF_LCD */
#define DISP_TIMING_USER 30	/* ... and of E_MI_DISP_OUTPUT_USER */

/*
 * mi_disp's table of the 31 standard timings, with no panel info on this
 * unit: each entry invalid, holding only its timing and output device.
 */
static void init_panel_configs(void)
{
	static const u8 dev[31] = {
		2, 2, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 4,
		4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 1, 1, 0,
	};
	struct disp_panel_config *cfg = kcalloc(31, sizeof(*cfg), GFP_KERNEL);
	int i;

	BUILD_BUG_ON(sizeof(*cfg) != 108);
	if (!cfg)
		return;
	for (i = 0; i < 31; i++) {
		cfg[i].timing = i;
		cfg[i].output_dev = dev[i];
	}
	MHAL_DISP_InitPanelConfig(cfg, 31);
	kfree(cfg);
}

/* The device and its timing: mi_disp's Init, /dev/l's SetPubAttr, Enable. */
static int display_init(struct chutney *c)
{
	const struct pnl_param *p = &k101_param;
	struct disp_sync sync = {
		.u16Vact = p->u16Height,
		.u16Vbb = p->u16VSyncBackPorch,
		.u16Vfb = p->u16VTotal - (p->u16VSyncWidth + p->u16Height + p->u16VSyncBackPorch),
		.u16Hact = p->u16Width,
		.u16Hbb = p->u16HSyncBackPorch,
		.u16Hfb = p->u16HTotal - (p->u16HSyncWidth + p->u16Width + p->u16HSyncBackPorch),
		.u16Hpw = p->u16HSyncWidth,
		.u16Vpw = p->u16VSyncWidth,
		.u32FrameRate = p->u16DCLK * 1000000 / (p->u16HTotal * p->u16VTotal),
	};
	struct disp_timing timing = { DISP_TIMING_USER, &sync };
	u16 zone[5] = { 0 };
	int ret;

	BUILD_BUG_ON(sizeof(struct disp_sync) != 36);
	BUILD_BUG_ON(offsetof(struct disp_sync, u16Vact) != 4);
	BUILD_BUG_ON(offsetof(struct disp_sync, bIdv) != 28);
	BUILD_BUG_ON(offsetof(struct disp_sync, u32FrameRate) != 32);
	init_panel_configs();
	if (MHAL_DISP_DeviceCreateInstance(&disp_alloc_ops, 0, &c->disp) != 1 || !c->disp)
		return -ENODEV;
	if (MHAL_DISP_GetDevIrq(c->disp, &c->irq) != 1)
		return -ENODEV;
	ret = request_irq(c->irq, chutney_vsync, IRQF_SHARED | IRQF_ONESHOT, "chutney-drm", c);
	if (ret)
		return ret;
	if (MHAL_DISP_EnableDevIrq(c->disp, c->irq, 1) != 1 ||
	    MHAL_DISP_DeviceSetBackGroundColor(c->disp, 0x800080) != 1 ||   /* YUV black */
	    MHAL_DISP_DeviceAddOutInterface(c->disp, DISP_INTF_LCD) != 1 ||
	    MHAL_DISP_DeviceSetOutputTiming(c->disp, DISP_INTF_LCD, &timing) != 1)
		return -EIO;
	MHAL_DISP_DeviceSetTimeZoneConfig(c->disp, zone);
	if (MHAL_DISP_DeviceEnable(c->disp, 1) != 1)
		return -EIO;
	/* U-Boot's logo layer, as mi_disp creates and binds it; left showing.
	 * Its input port comes with the first frame (chutney_update): creating
	 * the port turns it off. */
	if (MHAL_DISP_VideoLayerCreateInstance(&disp_alloc_ops, 0, &c->logo_layer) != 1 ||
	    !c->logo_layer)
		return -ENODEV;
	if (MHAL_DISP_VideoLayerBind(c->logo_layer, c->disp) != 1)
		return -EIO;
	c->timing_w = p->u16Width;
	c->timing_h = p->u16Height;
	return 0;
}

#define DSI_BASE	0x1f345200	/* the DSI host (mhal maps it at 0xfd345200) */
#define DSI_CLK		0x00		/* bit 0: lane clock on */
#define DSI_CTRL	0x14		/* bits 1:0: 0 command mode, else a video mode */
/* Whether the DSI host is streaming video: U-Boot's bootlogo left the panel
 * on, initialised with the same commands (its LOGO partition's DISP table). */
static bool dsi_streaming(void)
{
	void __iomem *r = ioremap(DSI_BASE, 0x20);
	bool on;

	if (!r)
		return false;
	on = (readl(r + DSI_CLK) & 1) && (readl(r + DSI_CTRL) & 3);
	iounmap(r);
	return on;
}

/*
 * A panel U-Boot brought up is left exactly as it is: programming the timing
 * resets the DSI host and the panel rolls until it locks again. U-Boot's
 * table (device/logo) carries this driver's timing.
 */
static int panel_init(struct chutney *c)
{
	panel_check_layouts();
	if (!c->panel_up) {
		k101_dsi.pu8CmdBuf = k101_dsi_cmds;
		k101_dsi.u32CmdBufSize = sizeof(k101_dsi_cmds);
	}
	if (!MhalPnlCreateInstance(&c->pnl, k101_param.eLinkType) || !c->pnl)
		return -ENODEV;
	if (c->panel_up)
		return 0;
	if (!MhalPnlSetParamConfig(c->pnl, &k101_param) ||
	    !MhalPnlSetMipiDsiConfig(c->pnl, &k101_dsi))
		return -EIO;
	return 0;
}

static void display_fini(struct chutney *c)
{
	if (c->pnl)
		MhalPnlDestroyInstance(c->pnl);
	if (c->logo_port)
		MHAL_DISP_InputPortDestroyInstance(c->logo_port);
	if (c->logo_layer) {
		MHAL_DISP_VideoLayerUnBind(c->logo_layer, c->disp);
		MHAL_DISP_VideoLayerDestoryInstance(c->logo_layer);
	}
	if (c->disp) {
		MHAL_DISP_EnableDevIrq(c->disp, c->irq, 0);
		if (c->irq)
			free_irq(c->irq, c);
		MHAL_DISP_DeviceEnable(c->disp, 0);
		MHAL_DISP_DeviceDestroyInstance(c->disp);
	}
}

static ssize_t timing_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct chutney *c = dev_get_drvdata(dev);

	return sprintf(buf, "%ux%u\n", c->timing_w, c->timing_h);
}
static DEVICE_ATTR_RO(timing);

/* Blue, green and red gains, 128 = 1.0. */
static ssize_t colortemp_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t len)
{
	struct chutney *c = dev_get_drvdata(dev);
	struct disp_colortemp ct = { 0 };
	unsigned int b, g, r;

	if (sscanf(buf, "%u %u %u", &b, &g, &r) != 3 || b > 255 || g > 255 || r > 255)
		return -EINVAL;
	ct.b = b;
	ct.g = g;
	ct.r = r;
	mutex_lock(&c->hw_lock);
	MHAL_DISP_DeviceSetColorTempeture(c->disp, &ct);
	mutex_unlock(&c->hw_lock);
	return len;
}
static DEVICE_ATTR_WO(colortemp);

static struct chutney *the;

static int __init chutney_init(void)
{
	struct platform_device *pdev;
	struct drm_device *drm;
	struct chutney *c;
	int ret;

	c = kzalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	/* what /dev/l set at boot: constant alpha 0xff, the window opaque */
	c->alpha = (struct mi_fb_global_alpha){ 0, 1, 0xff, 0xff, 0xff, 0 };
	mutex_init(&c->hw_lock);
	INIT_WORK(&c->logo_work, logo_work);
	mutex_init(&c->ge_lock);
	init_waitqueue_head(&c->ge_wq);
	INIT_LIST_HEAD(&c->ge_ops);
	INIT_DELAYED_WORK(&c->ge_reap, ge_reap_work);

	/* CMA comes through the DMA API of a device of our own */
	pdev = platform_device_register_simple("chutney-drm", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		ret = PTR_ERR(pdev);
		goto free;
	}
	c->pdev = pdev;
	cma_dev = &pdev->dev;
	platform_set_drvdata(pdev, c);
	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		goto pdev;

	drm = drm_dev_alloc(&chutney_driver, &pdev->dev);
	if (IS_ERR(drm)) {
		ret = PTR_ERR(drm);
		goto pdev;
	}
	c->drm = drm;
	drm->dev_private = c;
	drm_mode_config_init(drm);
	drm->mode_config.min_width = 1;		/* overlay buffers; chutney_check floors the primary */
	drm->mode_config.min_height = 1;
	drm->mode_config.max_width = MAX_W;
	drm->mode_config.max_height = MAX_H * 3;   /* fbdev's paged buffer */
	drm->mode_config.funcs = &chutney_mode_config_funcs;
	drm->mode_config.helper_private = &chutney_mode_config_helpers;
	ret = drm_connector_init(drm, &c->connector, &chutney_connector_funcs,
				 DRM_MODE_CONNECTOR_DPI);
	if (ret)
		goto drm;
	drm_connector_helper_add(&c->connector, &chutney_connector_helper_funcs);
	ret = drm_simple_display_pipe_init(drm, &c->pipe, &chutney_pipe_funcs, formats,
					   ARRAY_SIZE(formats), &c->connector);
	if (ret)
		goto drm;
	c->ov_fmt = ~0U;
	ret = drm_universal_plane_init(drm, &c->overlay, drm_crtc_mask(&c->pipe.crtc),
				       &overlay_funcs, overlay_formats, ARRAY_SIZE(overlay_formats),
				       DRM_PLANE_TYPE_OVERLAY, "gop0");
	if (ret)
		goto drm;
	drm_plane_helper_add(&c->overlay, &overlay_helper_funcs);
	ret = drm_vblank_init(drm, 1);
	if (ret)
		goto drm;
	drm->irq_enabled = true;   /* the interrupt is display_init's, not drm_irq_install's */
	drm_mode_config_reset(drm);

	/* display device first, then the panel */
	c->panel_up = dsi_streaming();
	ret = display_init(c);
	if (!ret)
		ret = panel_init(c);
	if (ret) {
		pr_err("chutney_drm: display bring-up failed: %d\n", ret);
		goto display;
	}
	MHAL_RGN_GopInit();
	ret = ge_init(c);
	if (ret)
		goto display;
	ret = drm_dev_register(drm, 0);
	if (ret)
		goto ge;
	ret = fbdev_init(c);
	if (ret)
		goto unregister;
	ret = device_create_file(&pdev->dev, &dev_attr_timing);
	if (!ret)
		ret = device_create_file(&pdev->dev, &dev_attr_colortemp);
	if (ret)
		goto unregister;
	the = c;
	DRM_INFO("%s %ux%u, vsync irq %u, GE irq %u%s\n", k101_param.name, c->timing_w, c->timing_h,
		 c->irq, c->ge_irq, c->panel_up ? ", panel on from U-Boot" : "");
	return 0;

unregister:
	fbdev_fini(c);
	drm_dev_unregister(drm);
ge:
	ge_fini(c);
display:
	display_fini(c);
	cancel_work_sync(&c->logo_work);
drm:
	drm_mode_config_cleanup(drm);
	drm_dev_unref(drm);
pdev:
	platform_device_unregister(pdev);
free:
	kfree(c);
	return ret;
}

static void __exit chutney_exit(void)
{
	struct chutney *c = the;

	fbdev_fini(c);
	drm_dev_unregister(c->drm);
	drm_modeset_lock_all(c->drm);
	drm_atomic_helper_disable_all(c->drm, c->drm->mode_config.acquire_ctx);
	drm_modeset_unlock_all(c->drm);
	ge_fini(c);
	display_fini(c);
	cancel_work_sync(&c->logo_work);
	drm_mode_config_cleanup(c->drm);
	drm_dev_unref(c->drm);
	platform_device_unregister(c->pdev);
	kfree(c);
}

module_init(chutney_init);
module_exit(chutney_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Miyoo Mini Plus display: panel, display device and KMS");
