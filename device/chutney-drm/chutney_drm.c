// SPDX-License-Identifier: GPL-2.0
/*
 * chutney_drm: the Miyoo Mini Plus display, from the kernel: the panel, the
 * display device and KMS, in place of Miyoo's /dev/l, mi_disp.ko,
 * mi_panel.ko and fbdev.ko.
 *
 *
 * Scan-out is one GOP graphics window (GOP 1, GWIN 0: fbdev.ini's layer) at
 * the panel's mode, programmed with the arguments Miyoo's 0628 fbdev.ko
 * layer 0, below the GOP; at load the rootfs's logo goes up on the GOP over
 * it, and that layer is taken down and its memory given back to the kernel
 * a vsync later. The rootfs's logo is a buffer only the plane holds: the
 * first client's frame replaces it, and that frees it.
 *
 * The other GOP (GOP 0, also one window, no scaling) is an overlay plane,
 * ARGB1555 with pixel alpha (it takes no 565 or 32-bit source, and
 * this kernel's DRM core knows no 4444), placed in panel-timing pixels. The
 * master sets it with the legacy setplane ioctl; any other client (batmon,
 * under whatever owns the screen) through DRM_IOCTL_CHUTNEY_OVERLAY, the
 * same update without the master check. A commit that touches only this
 * plane sends no vblank event, the primary's update owns the CRTC's event.
 *
 * /sys/devices/platform/chutney-drm/timing reports the panel size and
 * .../colortemp takes the blue light's B G R gains (128 = 1.0).
 *
 *
 * Needs DRM. mi_gfx must not load beside it:
 * its first MI_GFX_Open re-initialises the engine, moves the queue and asks
 * for the same interrupt.
 */
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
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
#include "chutney_ge.c"
#include "chutney_gop.c"
#include "chutney_disp.c"
#include "chutney_pnl.c"
#include "panel_k101.h"

#define MIU_BASE	0x20000000	/* CPU physical address of MIU address 0 */
#define GOP		1		/* fbdev.ini FB_HWLAYER_ID */
#define OVERLAY_GOP	0		/* one window, cannot scale */
#define FB_W		640		/* fbdev.ini FB_WIDTH, FB_HEIGHT */
#define FB_H		480
#define MAX_W		752		/* the newer panel */
#define MAX_H		560

#define GE_QUEUE_SIZE	0x20000		/* mi_gfx's */
#define GE_PHYS		0x1F281200
#define RIU_PHYS	0x1F000000
#define RIU_PHYS	0x1F000000	/* every register bank; the kernel maps it statically */
#define RIU_SIZE	0x400000
#define GOP_OFF		0x246200	/* RIU 0x123100: both planes' banks */
#define GE_CLKGEN_PHYS	0x1F001720
#define GE_MIU_CTRL_PHYS 0x1F000DF4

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
	void __iomem *riu;
	struct chutney_disp disp;
	struct chutney_pnl pnl;
	bool disp_made, pnl_made;	/* disp_create, pnl_create tried / succeeded */
	bool panel_up;			/* U-Boot left the panel on (dsi_streaming) */
	u32 irq;
	u16 timing_w, timing_h;		/* the panel's */
	/* hardware state last programmed, under hw_lock */
	struct mutex hw_lock;
	struct chutney_gop gop;
	u32 fmt, drm_format, width, height, pitch;
	bool gwin_on;
	u32 ov_fmt, ov_w, ov_h, ov_pitch, ov_x, ov_y;
	bool ov_on;
	/* the boot logo's reserved area: 0 shown, 1 our buffer set, 2 freed */
	int logo;
	struct work_struct logo_work;
	/* the GE: every chutney_ge call under ge_lock but ge_irq_clear */
	struct mutex ge_lock;
	struct chutney_ge ge;
	struct clk *ge_clk;
	bool ge_nearest;
	void *ge_queue;
	dma_addr_t ge_queue_dma;
	u32 ge_irq;			/* 0: polled */
	atomic_t ge_irqs;		/* interrupts taken, for waiters */
	wait_queue_head_t ge_wq;
	struct list_head ge_ops;	/* queued operations, oldest first */
	struct delayed_work ge_reap;
};

/* A GEM object: the CMA helpers' (dumb buffers, the boot logo, imports),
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

static u32 gop_format(u32 drm_format)
{
	switch (drm_format) {
	case DRM_FORMAT_ARGB8888:
	case DRM_FORMAT_XRGB8888:
		return GOP_ARGB8888;
	case DRM_FORMAT_RGB565:
		return GOP_RGB565;
	case DRM_FORMAT_ARGB1555:
	case DRM_FORMAT_XRGB1555:
		return GOP_ARGB1555;
	case DRM_FORMAT_ARGB4444:
	case DRM_FORMAT_XRGB4444:
		return GOP_ARGB4444;
	}
	return GOP_ARGB8888;
}

static const u32 formats[] = {
	DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, DRM_FORMAT_RGB565,
	DRM_FORMAT_XRGB1555, DRM_FORMAT_ARGB1555, DRM_FORMAT_XRGB4444, DRM_FORMAT_ARGB4444,
};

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
	struct gop_rect src = { 0, 0, c->width, c->height };
	struct gop_rect dst = { 0, 0, c->timing_w ?: c->width, c->timing_h ?: c->height };

	gop_set_base_window(&c->gop, GOP, &src, &dst);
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
	gop_set_colorkey(&c->gop, GOP, false, 0, 0, 0);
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
	gop_enable(&c->gop, GOP, false);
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
				gop_set_alpha_zero_opaque(&c->gop, GOP, false, false, fmt);
				gop_set_format(&c->gop, GOP, fmt);
				c->fmt = fmt;
				c->width = 0;
			}
			/* opaque, the pixels' alpha ignored */
			gop_set_alpha_type(&c->gop, GOP, GOP_ALPHA_CONSTANT, 0xff);
			c->drm_format = fb->pixel_format;
		}
		if (w != c->width || h != c->height || fb->pitches[0] != c->pitch) {
			gop_set_window(&c->gop, GOP, w, h, fb->pitches[0], 0, 0);
			c->width = w;
			c->height = h;
			c->pitch = fb->pitches[0];
			set_base_window(c);
		}
		gop_set_buffer(&c->gop, GOP, miu);
		if (!c->gwin_on) {
			gop_enable(&c->gop, GOP, true);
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
		gop_enable(&c->gop, OVERLAY_GOP, false);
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
		struct gop_rect full = { 0, 0, c->timing_w ?: mw, c->timing_h ?: mh };

		gop_set_colorkey(&c->gop, OVERLAY_GOP, false, 0, 0, 0);
		gop_set_base_window(&c->gop, OVERLAY_GOP, &full, &full);
	}
	if (fmt != c->ov_fmt) {
		gop_set_alpha_zero_opaque(&c->gop, OVERLAY_GOP, false, false, fmt);
		gop_set_format(&c->gop, OVERLAY_GOP, fmt);
		gop_set_alpha_type(&c->gop, OVERLAY_GOP, GOP_ALPHA_PIXEL, 0xff);
		/* both levels come up opaque: A=0 pixels showed black */
		gop_set_argb1555_alpha(&c->gop, OVERLAY_GOP, 0, 0x00);
		gop_set_argb1555_alpha(&c->gop, OVERLAY_GOP, 1, 0xff);
		c->ov_fmt = fmt;
		c->ov_w = 0;
	}
	if (w != c->ov_w || h != c->ov_h || fb->pitches[0] != c->ov_pitch || x != c->ov_x ||
	    y != c->ov_y) {
		gop_set_window(&c->gop, OVERLAY_GOP, w, h, fb->pitches[0], x, y);
		c->ov_w = w;
		c->ov_h = h;
		c->ov_pitch = fb->pitches[0];
		c->ov_x = x;
		c->ov_y = y;
	}
	gop_set_buffer(&c->gop, OVERLAY_GOP, miu);
	if (!c->ov_on) {
		gop_enable(&c->gop, OVERLAY_GOP, true);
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

	disp_vsync_clear(&c->disp, disp_vsync_flag(&c->disp));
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
	disp_port_create(&c->disp);
	disp_port_disable(&c->disp);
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


/*
 * The plane state holds the only reference to the logo's framebuffer, so the
 * first frame a client commits frees it.
 */
static int logo_show(struct chutney *c)
{
	struct drm_device *drm = c->drm;
	struct drm_crtc *crtc = &c->pipe.crtc;
	struct drm_plane *plane = &c->pipe.plane;
	struct drm_mode_fb_cmd2 cmd = {
		.width = FB_W, .height = FB_H, .pixel_format = DRM_FORMAT_ARGB8888,
		.pitches = { FB_W * 4 },
	};
	const struct firmware *fw;
	struct drm_gem_cma_object *obj;
	struct chutney_fb *cfb;
	struct drm_display_mode mode;
	struct drm_atomic_state *state;
	struct drm_crtc_state *cs;
	struct drm_plane_state *ps;
	struct drm_connector_state *conn;
	int ret;

	if (request_firmware(&fw, "chutney-logo.argb", &c->pdev->dev))
		return -ENOENT;
	if (fw->size != FB_W * FB_H * 4) {
		release_firmware(fw);
		return -EINVAL;
	}
	obj = drm_gem_cma_create(drm, PAGE_ALIGN(fw->size));
	if (IS_ERR(obj)) {
		release_firmware(fw);
		return PTR_ERR(obj);
	}
	memcpy(obj->vaddr, fw->data, fw->size);
	release_firmware(fw);
	cfb = chutney_fb_alloc(drm, &cmd, obj);   /* takes the object's reference */
	if (IS_ERR(cfb)) {
		drm_gem_object_unreference_unlocked(&obj->base);
		return PTR_ERR(cfb);
	}

	fill_mode(&mode, FB_W, FB_H);
	drm_modeset_lock_all(drm);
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
	drm_atomic_set_fb_for_plane(ps, &cfb->base);
	ps->crtc_x = 0;
	ps->crtc_y = 0;
	ps->crtc_w = FB_W;
	ps->crtc_h = FB_H;
	ps->src_x = 0;
	ps->src_y = 0;
	ps->src_w = FB_W << 16;
	ps->src_h = FB_H << 16;

	ret = drm_atomic_commit(state);   /* blocking: returns after the vsync */
	if (ret == 0)
		goto unlock;              /* the commit owns the state */
fail:
	drm_atomic_state_free(state);
unlock:
	drm_modeset_unlock_all(drm);
	drm_framebuffer_unreference(&cfb->base);
	return ret;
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

static irqreturn_t ge_isr(int irq, void *arg)
{
	struct chutney *c = arg;

	ge_irq_clear(&c->ge);
	atomic_inc(&c->ge_irqs);
	wake_up_all(&c->ge_wq);
	return IRQ_HANDLED;
}

static bool ge_done(struct chutney *c, u16 tag)
{
	bool done;

	mutex_lock(&c->ge_lock);
	done = ge_tag_done(&c->ge, tag);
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
		if (!ge_tag_done(&c->ge, op->tag))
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

/* The filter is engine state every operation shares. */
static void ge_filter(struct chutney *c, bool nearest)
{
	mutex_lock(&c->ge_lock);
	c->ge_nearest = c->ge.nearest = nearest;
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
		      struct drm_gem_object **gem, struct ge_surface *info)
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
	*info = (struct ge_surface){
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
	struct ge_blit_args g;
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
	ret = ge_operand(file, &a->src, false, &op->gem[0], &g.src);
	if (!ret)
		ret = ge_operand(file, &a->dst, true, &op->gem[1], &g.dst);
	if (!ret && !ge_rect_in(&sr, g.src.width, g.src.height))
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
	g.sx = sr.x;
	g.sy = sr.y;
	g.sw = sr.w;
	g.sh = sr.h;
	g.dx = dr->x;
	g.dy = dr->y;
	g.dw = dr->w;
	g.dh = dr->h;
	g.src_blend = a->src_blend;
	g.dst_blend = a->dst_blend;
	g.blend_flags = flags;
	g.const_color = a->const_color;
	g.rotate = a->rotate;
	g.mirror_x = a->mirror & CHUTNEY_GE_MIRROR_X;
	g.mirror_y = a->mirror & CHUTNEY_GE_MIRROR_Y;

	mutex_lock(&c->ge_lock);
	ok = !ge_blit(&c->ge, &g, &tag);
	ret = ge_queued(c, op, ok, tag);
	a->fence = tag;
	return ret;
}

static int chutney_ge_fill(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = drm->dev_private;
	struct drm_chutney_ge_fill *a = data;
	struct ge_fill_args g;
	struct ge_op *op;
	u16 tag = 0;
	bool ok;
	int ret;

	op = kzalloc(sizeof(*op), GFP_KERNEL);
	if (!op)
		return -ENOMEM;
	ret = ge_operand(file, &a->dst, true, &op->gem[0], &g.dst);
	if (!ret && !ge_rect_in(&a->rect, g.dst.width, g.dst.height))
		ret = -EINVAL;
	if (ret) {
		drm_gem_object_unreference_unlocked(op->gem[0]);
		kfree(op);
		return ret;
	}
	g.x = a->rect.x;
	g.y = a->rect.y;
	g.w = a->rect.w;
	g.h = a->rect.h;
	g.color = a->color;

	mutex_lock(&c->ge_lock);
	ok = !ge_fill(&c->ge, &g, &tag);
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
		tag = ge_next_tag(&c->ge);
		mutex_unlock(&c->ge_lock);
	}
	ret = ge_wait(c, tag);
	ge_reap(c);
	return ret;
}

/* mi_gfx's Open, the queue from CMA in place of MMA. The "sstar,ge" node's
 * clock goes onto its first parent before it is enabled, as mhal's
 * DrvGeOsSetClkOn has it. */
static int ge_init(struct chutney *c)
{
	struct device *dev = &c->pdev->dev;
	struct device_node *np;
	struct clk_hw *parent;
	u32 irq;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "sstar,ge");
	if (!np)
		return -ENODEV;
	c->ge_clk = of_clk_get(np, 0);
	irq = irq_of_parse_and_map(np, 0);
	of_node_put(np);
	if (IS_ERR(c->ge_clk)) {
		ret = PTR_ERR(c->ge_clk);
		c->ge_clk = NULL;
		return ret;
	}
	c->ge.regs = devm_ioremap(dev, GE_PHYS, GE_NREGS * 4);
	c->ge.clkgen = devm_ioremap(dev, GE_CLKGEN_PHYS, 2);
	c->ge.miu_ctrl = devm_ioremap(dev, GE_MIU_CTRL_PHYS, 2);
	c->ge_queue = dma_alloc_coherent(dev, GE_QUEUE_SIZE, &c->ge_queue_dma, GFP_KERNEL);
	if (!c->ge.regs || !c->ge.clkgen || !c->ge.miu_ctrl || !c->ge_queue) {
		ret = -ENOMEM;
		goto err;
	}
	parent = clk_hw_get_parent_by_index(__clk_get_hw(c->ge_clk), 0);
	if (parent)
		clk_set_parent(c->ge_clk, parent->clk);
	ret = clk_prepare_enable(c->ge_clk);
	if (ret)
		goto err;

	ge_hw_init(&c->ge, c->ge_queue_dma - MIU_BASE);
	if (irq) {
		ret = request_irq(irq, ge_isr, 0, "chutney-ge", c);
		if (ret)
			pr_warn("chutney_drm: GE irq %u: %d, polling\n", irq, ret);
		else
			c->ge_irq = irq;
	}
	if (c->ge_irq)
		ge_irq_enable(&c->ge);
	return 0;
err:
	if (c->ge_queue)
		dma_free_coherent(dev, GE_QUEUE_SIZE, c->ge_queue, c->ge_queue_dma);
	c->ge_queue = NULL;
	clk_put(c->ge_clk);
	c->ge_clk = NULL;
	return ret;
}

static void ge_fini(struct chutney *c)
{
	struct ge_op *op, *n;
	u16 tag;

	if (!c->ge_queue)
		return;
	mutex_lock(&c->ge_lock);
	tag = ge_next_tag(&c->ge);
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
		ge_irq_disable(&c->ge);
		free_irq(c->ge_irq, c);
		c->ge_irq = 0;
	}
	dma_free_coherent(&c->pdev->dev, GE_QUEUE_SIZE, c->ge_queue, c->ge_queue_dma);
	c->ge_queue = NULL;
	clk_disable_unprepare(c->ge_clk);
	clk_put(c->ge_clk);
	c->ge_clk = NULL;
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

static int display_init(struct chutney *c)
{
	int ret;

	c->riu = devm_ioremap(&c->pdev->dev, RIU_PHYS, RIU_SIZE);
	if (!c->riu)
		return -ENOMEM;
	c->disp.riu = c->riu;
	c->pnl.riu = c->riu;
	c->disp_made = true;
	ret = disp_create(&c->disp);
	if (ret)
		return ret;
	ret = request_irq(c->disp.vsync_irq, chutney_vsync, IRQF_SHARED | IRQF_ONESHOT, "chutney-drm", c);
	if (ret)
		return ret;
	c->irq = c->disp.vsync_irq;
	disp_vsync_enable(&c->disp, true);
	disp_set_background(&c->disp, 0x800080);	/* YUV black */
	disp_enable(&c->disp, true);
	c->timing_w = k101_param.u16Width;
	c->timing_h = k101_param.u16Height;
	return 0;
}

/*
 * Whether U-Boot's bootlogo left the DSI host streaming video. DSI_CLK bit 0
 * is the lane clock; DSI_CTRL bits 1:0 are 0 in command mode, else a video mode.
 */
static bool dsi_streaming(void)
{
	void __iomem *r = ioremap(DSI_CLK, 0x20);
	bool on;

	if (!r)
		return false;
	on = (readl(r) & 1) && (readl(r + (DSI_CTRL - DSI_CLK)) & 3);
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
	int ret;

	panel_check_layouts();
	if (!c->panel_up) {
		k101_dsi.pu8CmdBuf = k101_dsi_cmds;
		k101_dsi.u32CmdBufSize = sizeof(k101_dsi_cmds);
	}
	ret = pnl_create(&c->pnl, k101_param.eLinkType);
	if (ret)
		return ret;
	c->pnl_made = true;
	if (c->panel_up)
		return 0;
	ret = pnl_set_param(&c->pnl, &k101_param);
	if (!ret)
		ret = pnl_set_dsi(&c->pnl, &k101_dsi);
	return ret;
}

static void display_fini(struct chutney *c)
{
	if (c->pnl_made)
		pnl_destroy(&c->pnl);
	if (c->irq) {
		disp_vsync_enable(&c->disp, false);
		free_irq(c->irq, c);
		disp_enable(&c->disp, false);
	}
	if (c->disp_made)
		disp_destroy(&c->disp);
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
	unsigned int b, g, r;

	if (sscanf(buf, "%u %u %u", &b, &g, &r) != 3 || b > 255 || g > 255 || r > 255)
		return -EINVAL;
	mutex_lock(&c->hw_lock);
	disp_set_colortemp(&c->disp, r, g, b);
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
	drm->mode_config.max_height = MAX_H;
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
	c->gop.regs = c->riu + GOP_OFF;
	gop_init(&c->gop);
	ret = ge_init(c);
	if (ret)
		goto display;
	ret = drm_dev_register(drm, 0);
	if (ret)
		goto ge;
	/* the logo stays up until userspace draws; without it, U-Boot's */
	if (logo_show(c))
		pr_warn("chutney_drm: no boot logo\n");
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
