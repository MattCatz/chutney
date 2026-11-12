// SPDX-License-Identifier: GPL-2.0
/*
 * chutney_drm: KMS for the Miyoo Mini Plus panel, GOPs and 2D engine.
 *
 * The panel is left as U-Boot set it up: reprogramming the DSI host rolls
 * the picture. A commit touching only the overlay plane sends no vblank event.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_reserved_mem.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_atomic_uapi.h>
#include <drm/drm_auth.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_file.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_modeset_helper.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_prime.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>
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
#define RIU_SIZE	0x400000
#define GOP_OFF		0x246200	/* RIU 0x123100: both planes' banks */
#define GE_CLKGEN_PHYS	0x1F001720
#define GE_MIU_CTRL_PHYS 0x1F000DF4
/* the GE's clock: bits 4:2 the parent, bit 0 gates. Written directly:
 * linux-chenxing's clkgen parent tables are incomplete. */
#define CLK_GE		0x207144

struct chutney {
	struct drm_device drm;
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
	struct reserved_mem *logo_mem;
	/* GEM objects: the next one created is cached (DRM_IOCTL_CHUTNEY_GEM_CREATE) */
	struct mutex gem_lock;
	bool next_cached;
	/* the GE: every chutney_ge call under ge_lock but ge_irq_clear */
	struct mutex ge_lock;
	struct chutney_ge ge;
	bool ge_clk_on;
	bool ge_nearest;
	void *ge_queue;
	dma_addr_t ge_queue_dma;
	u32 ge_irq;			/* 0: polled */
	atomic_t ge_irqs;		/* interrupts taken, for waiters */
	wait_queue_head_t ge_wq;
	struct list_head ge_ops;	/* queued operations, oldest first */
	struct delayed_work ge_reap;
};

#define to_chutney(d) container_of(d, struct chutney, drm)

/* Every object is the DMA helpers', contiguous. */
static u64 gem_miu(struct drm_gem_object *gem)
{
	return to_drm_gem_dma_obj(gem)->dma_addr - MIU_BASE;
}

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

static const struct drm_framebuffer_funcs chutney_fb_funcs = {
	.destroy = drm_gem_fb_destroy,
	.create_handle = drm_gem_fb_create_handle,
};

static const struct drm_mode_config_funcs chutney_mode_config_funcs = {
	.fb_create = drm_gem_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

/*
 * drm_atomic_helper_commit_tail with an interruptible vblank wait: the
 * helper's wait puts the flip kworker in D state, adding 1.0 to the load
 * average. A kworker takes no signals, so the interruptible wait behaves the same.
 */
static bool fb_changed(struct drm_atomic_state *state, struct drm_crtc *crtc)
{
	struct drm_plane_state *old, *new;
	struct drm_plane *plane;
	int i;

	for_each_oldnew_plane_in_state(state, plane, old, new, i)
		if (new->crtc == crtc && old->fb != new->fb)
			return true;
	return false;
}

static void chutney_wait_for_vblanks(struct drm_device *dev, struct drm_atomic_state *state)
{
	struct drm_crtc_state *new_cs;
	struct drm_crtc *crtc;
	u32 waiting = 0;
	int i;

	for_each_new_crtc_in_state(state, crtc, new_cs, i) {
		if (!new_cs->active || state->legacy_cursor_update || !fb_changed(state, crtc) ||
		    drm_crtc_vblank_get(crtc))
			continue;
		waiting |= drm_crtc_mask(crtc);
		state->crtcs[i].last_vblank_count = drm_crtc_vblank_count(crtc);
	}

	for_each_new_crtc_in_state(state, crtc, new_cs, i) {
		if (!(waiting & drm_crtc_mask(crtc)))
			continue;
		if (!wait_event_interruptible_timeout(drm_crtc_vblank_crtc(crtc)->queue,
				state->crtcs[i].last_vblank_count != drm_crtc_vblank_count(crtc),
				msecs_to_jiffies(50)))
			drm_warn(dev, "[CRTC:%d] vblank wait timed out\n", crtc->base.id);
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

static const struct drm_mode_config_helper_funcs chutney_mode_config_helpers = {
	.atomic_commit_tail = chutney_commit_tail,
};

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
	struct chutney *c = to_chutney(connector->dev);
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
					       const struct drm_display_mode *mode)
{
	return size_ok(to_chutney(connector->dev), mode->hdisplay, mode->vdisplay) ?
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

static void chutney_enable(struct drm_simple_display_pipe *pipe, struct drm_crtc_state *crtc_state,
			   struct drm_plane_state *plane_state)
{
	struct chutney *c = to_chutney(pipe->crtc.dev);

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
	struct chutney *c = to_chutney(pipe->crtc.dev);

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
	struct chutney *c = to_chutney(pipe->crtc.dev);
	struct drm_plane_state *state = pipe->plane.state;
	struct drm_crtc *crtc = &pipe->crtc;
	struct drm_pending_vblank_event *event = crtc->state->event;
	struct drm_framebuffer *fb = state->fb;

	if (fb) {
		u32 fmt = gop_format(fb->format->format);
		u32 w = state->src_w >> 16, h = state->src_h >> 16;
		u64 miu = drm_fb_dma_get_gem_addr(fb, state, 0) - MIU_BASE;

		mutex_lock(&c->hw_lock);
		if (fb->format->format != c->drm_format) {
			if (fmt != c->fmt) {
				gop_set_alpha_zero_opaque(&c->gop, GOP, false, false, fmt);
				gop_set_format(&c->gop, GOP, fmt);
				c->fmt = fmt;
				c->width = 0;
			}
			/* opaque, the pixels' alpha ignored */
			gop_set_alpha_type(&c->gop, GOP, GOP_ALPHA_CONSTANT, 0xff);
			c->drm_format = fb->format->format;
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

/* the interrupt runs from probe to remove */
static int chutney_enable_vblank(struct drm_simple_display_pipe *pipe)
{
	return 0;
}

static void chutney_disable_vblank(struct drm_simple_display_pipe *pipe)
{
}

static const struct drm_simple_display_pipe_funcs chutney_pipe_funcs = {
	.enable = chutney_enable,
	.disable = chutney_disable,
	.check = chutney_check,
	.update = chutney_update,
	.enable_vblank = chutney_enable_vblank,
	.disable_vblank = chutney_disable_vblank,
};

static const u32 overlay_formats[] = { DRM_FORMAT_ARGB1555 };

static void mode_size(struct chutney *c, const struct drm_crtc_state *cs, u32 *w, u32 *h)
{
	*w = cs && cs->mode.hdisplay ? cs->mode.hdisplay : c->timing_w;
	*h = cs && cs->mode.vdisplay ? cs->mode.vdisplay : c->timing_h;
}

static int overlay_check(struct drm_plane *plane, struct drm_atomic_state *state)
{
	struct drm_plane_state *ps = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *cs = NULL;

	if (ps->fb && (ps->fb->pitches[0] & 15))
		return -EINVAL;
	if (ps->crtc) {
		cs = drm_atomic_get_crtc_state(state, ps->crtc);
		if (IS_ERR(cs))
			return PTR_ERR(cs);
	}
	return drm_atomic_helper_check_plane_state(ps, cs, DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING, true, true);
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
static void overlay_update(struct drm_plane *plane, struct drm_atomic_state *atomic)
{
	struct chutney *c = to_chutney(plane->dev);
	struct drm_plane_state *state = plane->state;
	struct drm_framebuffer *fb = state->fb;
	u32 fmt, w, h, mw, mh, x, y;
	u64 miu;

	if (!fb || !state->visible) {
		overlay_off(c);
		return;
	}
	fmt = gop_format(fb->format->format);
	w = drm_rect_width(&state->src) >> 16;
	h = drm_rect_height(&state->src) >> 16;
	mode_size(c, state->crtc->state, &mw, &mh);
	x = (u32)state->dst.x1 * (c->timing_w ?: mw) / mw;
	y = (u32)state->dst.y1 * (c->timing_h ?: mh) / mh;
	miu = drm_fb_dma_get_gem_addr(fb, state, 0) - MIU_BASE;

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

static void overlay_disable(struct drm_plane *plane, struct drm_atomic_state *atomic)
{
	overlay_off(to_chutney(plane->dev));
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
 */
static void logo_work(struct work_struct *work)
{
	struct chutney *c = container_of(work, struct chutney, logo_work);
	struct reserved_mem *r = c->logo_mem;

	mutex_lock(&c->hw_lock);
	disp_port_create(&c->disp);
	disp_port_disable(&c->disp);
	mutex_unlock(&c->hw_lock);
	if (r) {
		unsigned long pfn;

		/* The region's top MiB lies past the RAM the kernel maps (it ends
		 * at a 2 MiB section below top@27f00000): a page from there
		 * would fault at its first use. */
		for (pfn = PHYS_PFN(r->base); pfn < PHYS_PFN(r->base + r->size); pfn++)
			if (page_is_ram(pfn))
				free_reserved_page(pfn_to_page(pfn));
		c->logo_mem = NULL;
	}
}

/*
 * The plane state holds the only reference to the logo's framebuffer, so the
 * first frame a client commits frees it.
 */
static int logo_show(struct chutney *c)
{
	struct drm_device *drm = &c->drm;
	struct drm_crtc *crtc = &c->pipe.crtc;
	struct drm_plane *plane = &c->pipe.plane;
	struct drm_mode_fb_cmd2 cmd = {
		.width = FB_W, .height = FB_H, .pixel_format = DRM_FORMAT_ARGB8888,
		.pitches = { FB_W * 4 },
	};
	const struct firmware *fw;
	struct drm_gem_dma_object *obj;
	struct drm_framebuffer *fb;
	struct drm_display_mode mode;
	struct drm_modeset_acquire_ctx ctx;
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
	mutex_lock(&c->gem_lock);
	obj = drm_gem_dma_create(drm, PAGE_ALIGN(fw->size));
	mutex_unlock(&c->gem_lock);
	if (IS_ERR(obj)) {
		release_firmware(fw);
		return PTR_ERR(obj);
	}
	memcpy(obj->vaddr, fw->data, fw->size);
	release_firmware(fw);
	fb = kzalloc(sizeof(*fb), GFP_KERNEL);
	if (!fb) {
		drm_gem_object_put(&obj->base);
		return -ENOMEM;
	}
	drm_helper_mode_fill_fb_struct(drm, fb, drm_format_info(cmd.pixel_format), &cmd);
	fb->obj[0] = &obj->base;   /* the framebuffer takes the object's reference */
	ret = drm_framebuffer_init(drm, fb, &chutney_fb_funcs);
	if (ret) {
		drm_gem_object_put(&obj->base);
		kfree(fb);
		return ret;
	}

	fill_mode(&mode, FB_W, FB_H);
	DRM_MODESET_LOCK_ALL_BEGIN(drm, ctx, 0, ret);
	state = drm_atomic_state_alloc(drm);
	if (!state) {
		ret = -ENOMEM;
		goto unlock;
	}
	state->acquire_ctx = &ctx;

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
	drm_atomic_set_fb_for_plane(ps, fb);
	ps->crtc_x = 0;
	ps->crtc_y = 0;
	ps->crtc_w = FB_W;
	ps->crtc_h = FB_H;
	ps->src_x = 0;
	ps->src_y = 0;
	ps->src_w = FB_W << 16;
	ps->src_h = FB_H << 16;

	ret = drm_atomic_commit(state);   /* blocking: returns after the vsync */
fail:
	drm_atomic_state_put(state);
unlock:
	DRM_MODESET_LOCK_ALL_END(drm, ctx, ret);
	drm_framebuffer_put(fb);
	return ret;
}

static int chutney_gem_miu(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_gem_miu *args = data;
	struct drm_gem_object *gem = drm_gem_object_lookup(file, args->handle);

	if (!gem)
		return -ENOENT;
	args->miu_addr = gem_miu(gem);
	drm_gem_object_put(gem);
	return 0;
}

/* setplane for the overlay without being master. The plane holds its own
 * reference to the framebuffer; removing the framebuffer (its client
 * exiting) takes the plane down. */
static int chutney_overlay(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = to_chutney(drm);
	struct drm_chutney_overlay *args = data;
	struct drm_plane *plane = &c->overlay;
	struct drm_modeset_acquire_ctx ctx;
	struct drm_framebuffer *fb = NULL;
	int ret;

	if (args->fb_id) {
		fb = drm_framebuffer_lookup(drm, file, args->fb_id);
		if (!fb)
			return -ENOENT;
	}
	DRM_MODESET_LOCK_ALL_BEGIN(drm, ctx, 0, ret);
	if (fb)
		ret = drm_atomic_helper_update_plane(plane, &c->pipe.crtc, fb, args->x, args->y,
						     fb->width, fb->height, 0, 0,
						     fb->width << 16, fb->height << 16, &ctx);
	else
		ret = drm_atomic_helper_disable_plane(plane, &ctx);
	DRM_MODESET_LOCK_ALL_END(drm, ctx, ret);
	if (fb)
		drm_framebuffer_put(fb);
	return ret;
}

/* An importer would map a cached object write-combined over our cached
 * mapping: mismatched attributes. */
static struct dma_buf *chutney_prime_export(struct drm_gem_object *gem, int flags)
{
	if (to_drm_gem_dma_obj(gem)->map_noncoherent)
		return ERR_PTR(-EINVAL);
	return drm_gem_prime_export(gem, flags);
}

static const struct drm_gem_object_funcs chutney_gem_funcs = {
	.free = drm_gem_dma_object_free,
	.print_info = drm_gem_dma_object_print_info,
	.get_sg_table = drm_gem_dma_object_get_sg_table,
	.vmap = drm_gem_dma_object_vmap,
	.mmap = drm_gem_dma_object_mmap,
	.export = chutney_prime_export,
	.vm_ops = &drm_gem_dma_vm_ops,
};

/* Every creation holds gem_lock: next_cached is for the one it makes. */
static struct drm_gem_object *chutney_gem_create_object(struct drm_device *drm, size_t size)
{
	struct drm_gem_dma_object *obj = kzalloc(sizeof(*obj), GFP_KERNEL);

	if (!obj)
		return ERR_PTR(-ENOMEM);
	obj->map_noncoherent = to_chutney(drm)->next_cached;
	obj->base.funcs = &chutney_gem_funcs;
	return &obj->base;
}

static int chutney_dumb_create(struct drm_file *file, struct drm_device *drm,
			       struct drm_mode_create_dumb *args)
{
	struct chutney *c = to_chutney(drm);
	int ret;

	mutex_lock(&c->gem_lock);
	ret = drm_gem_dma_dumb_create(file, drm, args);
	mutex_unlock(&c->gem_lock);
	return ret;
}

/* Cached for the CPU, mapped cached; the engine sees them through
 * DRM_IOCTL_CHUTNEY_GEM_SYNC. */
static int chutney_gem_create(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct chutney *c = to_chutney(drm);
	struct drm_chutney_gem_create *args = data;
	struct drm_gem_dma_object *obj;
	int ret;

	if (!args->size || args->size > SZ_64M)
		return -EINVAL;
	mutex_lock(&c->gem_lock);
	c->next_cached = true;
	obj = drm_gem_dma_create(drm, PAGE_ALIGN(args->size));
	c->next_cached = false;
	mutex_unlock(&c->gem_lock);
	if (IS_ERR(obj))
		return PTR_ERR(obj);
	ret = drm_gem_handle_create(file, &obj->base, &args->handle);
	drm_gem_object_put(&obj->base);	/* the handle's now, or freed */
	return ret;
}

static int chutney_gem_sync(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_gem_sync *args = data;
	struct drm_gem_dma_object *obj;
	struct drm_gem_object *gem;

	if (args->flags & ~(CHUTNEY_SYNC_CLEAN | CHUTNEY_SYNC_INVALIDATE))
		return -EINVAL;
	gem = drm_gem_object_lookup(file, args->handle);
	if (!gem)
		return -ENOENT;
	obj = to_drm_gem_dma_obj(gem);
	if (obj->map_noncoherent && (args->flags & CHUTNEY_SYNC_CLEAN))
		dma_sync_single_for_device(drm->dev, obj->dma_addr, gem->size, DMA_TO_DEVICE);
	if (obj->map_noncoherent && (args->flags & CHUTNEY_SYNC_INVALIDATE))
		dma_sync_single_for_cpu(drm->dev, obj->dma_addr, gem->size, DMA_FROM_DEVICE);
	drm_gem_object_put(gem);
	return 0;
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
		drm_gem_object_put(op->gem[0]);
		drm_gem_object_put(op->gem[1]);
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
		drm_gem_object_put(*gem);
		*gem = NULL;
		return -EINVAL;
	}
	*info = (struct ge_surface){
		.addr = gem_miu(*gem),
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
		drm_gem_object_put(op->gem[0]);
		drm_gem_object_put(op->gem[1]);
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
	struct chutney *c = to_chutney(drm);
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
		drm_gem_object_put(op->gem[0]);
		drm_gem_object_put(op->gem[1]);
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
	struct chutney *c = to_chutney(drm);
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
		drm_gem_object_put(op->gem[0]);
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
	struct chutney *c = to_chutney(drm);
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

static int ge_init(struct chutney *c)
{
	struct device *dev = &c->pdev->dev;
	int irq = platform_get_irq_optional(c->pdev, 2);
	int ret;

	c->ge.regs = devm_ioremap(dev, GE_PHYS, GE_NREGS * 4);
	c->ge.clkgen = devm_ioremap(dev, GE_CLKGEN_PHYS, 2);
	c->ge.miu_ctrl = devm_ioremap(dev, GE_MIU_CTRL_PHYS, 2);
	c->ge_queue = dma_alloc_coherent(dev, GE_QUEUE_SIZE, &c->ge_queue_dma, GFP_KERNEL);
	if (!c->ge.regs || !c->ge.clkgen || !c->ge.miu_ctrl || !c->ge_queue) {
		ret = -ENOMEM;
		goto err;
	}
	writew(0, c->riu + CLK_GE);
	c->ge_clk_on = true;

	ge_hw_init(&c->ge, c->ge_queue_dma - MIU_BASE);
	if (irq > 0) {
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
		drm_gem_object_put(op->gem[0]);
		drm_gem_object_put(op->gem[1]);
		kfree(op);
	}
	if (c->ge_irq) {
		ge_irq_disable(&c->ge);
		free_irq(c->ge_irq, c);
		c->ge_irq = 0;
	}
	dma_free_coherent(&c->pdev->dev, GE_QUEUE_SIZE, c->ge_queue, c->ge_queue_dma);
	c->ge_queue = NULL;
	if (c->ge_clk_on)
		writew(readw(c->riu + CLK_GE) | 1, c->riu + CLK_GE);
	c->ge_clk_on = false;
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

static void chutney_master_set(struct drm_device *drm, struct drm_file *file, bool from_open)
{
	struct chutney_file *cf = file->driver_priv;

	ge_filter(to_chutney(drm), cf->ge_nearest);
}

/* also when the master closes or dies */
static void chutney_master_drop(struct drm_device *drm, struct drm_file *file)
{
	ge_filter(to_chutney(drm), false);
}

static int chutney_ge_filter(struct drm_device *drm, void *data, struct drm_file *file)
{
	struct drm_chutney_ge_filter *args = data;
	struct chutney_file *cf = file->driver_priv;

	mutex_lock(&drm->master_mutex);
	cf->ge_nearest = args->nearest != 0;
	if (drm_is_current_master(file))
		ge_filter(to_chutney(drm), cf->ge_nearest);
	mutex_unlock(&drm->master_mutex);
	return 0;
}

static const struct drm_ioctl_desc chutney_ioctls[] = {
	DRM_IOCTL_DEF_DRV(CHUTNEY_GEM_MIU, chutney_gem_miu, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(CHUTNEY_OVERLAY, chutney_overlay, DRM_AUTH),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_FILTER, chutney_ge_filter, 0),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GEM_CREATE, chutney_gem_create, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GEM_SYNC, chutney_gem_sync, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_BLIT, chutney_ge_blit, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_FILL, chutney_ge_fill, DRM_AUTH | DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(CHUTNEY_GE_WAIT, chutney_ge_wait, DRM_AUTH | DRM_RENDER_ALLOW),
};

DEFINE_DRM_GEM_FOPS(chutney_fops);

static const struct drm_driver chutney_driver = {
	.driver_features = DRIVER_GEM | DRIVER_MODESET | DRIVER_ATOMIC,
	.open = chutney_open,
	.postclose = chutney_postclose,
	.master_set = chutney_master_set,
	.master_drop = chutney_master_drop,
	.fops = &chutney_fops,
	.ioctls = chutney_ioctls,
	.num_ioctls = ARRAY_SIZE(chutney_ioctls),
	.gem_create_object = chutney_gem_create_object,
	DRM_GEM_DMA_DRIVER_OPS_WITH_DUMB_CREATE(chutney_dumb_create),
	.name = "chutney",
	.desc = "Miyoo Mini Plus GOP",
	.major = 1,
	.minor = 0,
};

static int display_init(struct chutney *c)
{
	int ret;

	c->disp.riu = c->riu;
	c->disp.np = c->pdev->dev.of_node;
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
static bool dsi_streaming(struct chutney *c)
{
	void __iomem *r = c->riu + (DSI_CLK - RIU_PHYS);

	return (readl(r) & 1) && (readl(r + (DSI_CTRL - DSI_CLK)) & 3);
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

static int chutney_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct drm_device *drm;
	struct chutney *c;
	int ret;

	c = devm_drm_dev_alloc(dev, &chutney_driver, struct chutney, drm);
	if (IS_ERR(c))
		return PTR_ERR(c);
	drm = &c->drm;
	c->pdev = pdev;
	platform_set_drvdata(pdev, c);
	mutex_init(&c->hw_lock);
	INIT_WORK(&c->logo_work, logo_work);
	mutex_init(&c->gem_lock);
	mutex_init(&c->ge_lock);
	init_waitqueue_head(&c->ge_wq);
	INIT_LIST_HEAD(&c->ge_ops);
	INIT_DELAYED_WORK(&c->ge_reap, ge_reap_work);

	c->riu = devm_ioremap(dev, RIU_PHYS, RIU_SIZE);
	if (!c->riu)
		return -ENOMEM;
	np = of_parse_phandle(dev->of_node, "memory-region", 0);
	if (np) {
		c->logo_mem = of_reserved_mem_lookup(np);
		of_node_put(np);
	}
	ret = dma_coerce_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;
	drm->mode_config.min_width = 1;		/* overlay buffers; chutney_check floors the primary */
	drm->mode_config.min_height = 1;
	drm->mode_config.max_width = MAX_W;
	drm->mode_config.max_height = MAX_H;
	drm->mode_config.funcs = &chutney_mode_config_funcs;
	drm->mode_config.helper_private = &chutney_mode_config_helpers;
	ret = drm_connector_init(drm, &c->connector, &chutney_connector_funcs,
				 DRM_MODE_CONNECTOR_DPI);
	if (ret)
		return ret;
	drm_connector_helper_add(&c->connector, &chutney_connector_helper_funcs);
	ret = drm_simple_display_pipe_init(drm, &c->pipe, &chutney_pipe_funcs, formats,
					   ARRAY_SIZE(formats), NULL, &c->connector);
	if (ret)
		return ret;
	c->ov_fmt = ~0U;
	ret = drm_universal_plane_init(drm, &c->overlay, drm_crtc_mask(&c->pipe.crtc),
				       &overlay_funcs, overlay_formats, ARRAY_SIZE(overlay_formats),
				       NULL, DRM_PLANE_TYPE_OVERLAY, "gop0");
	if (ret)
		return ret;
	drm_plane_helper_add(&c->overlay, &overlay_helper_funcs);
	ret = drm_vblank_init(drm, 1);
	if (ret)
		return ret;
	drm_mode_config_reset(drm);

	/* display device first, then the panel */
	c->panel_up = dsi_streaming(c);
	ret = display_init(c);
	if (!ret)
		ret = panel_init(c);
	if (ret) {
		dev_err(dev, "display bring-up failed: %d\n", ret);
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
		dev_warn(dev, "no boot logo\n");
	ret = device_create_file(dev, &dev_attr_timing);
	if (!ret)
		ret = device_create_file(dev, &dev_attr_colortemp);
	if (ret)
		goto unregister;
	drm_info(drm, "%s %ux%u, vsync irq %u, GE irq %u%s\n", k101_param.name, c->timing_w,
		 c->timing_h, c->irq, c->ge_irq, c->panel_up ? ", panel on from U-Boot" : "");
	return 0;

unregister:
	drm_dev_unregister(drm);
ge:
	ge_fini(c);
display:
	display_fini(c);
	cancel_work_sync(&c->logo_work);
	return ret;
}

static void chutney_remove(struct platform_device *pdev)
{
	struct chutney *c = platform_get_drvdata(pdev);

	device_remove_file(&pdev->dev, &dev_attr_colortemp);
	device_remove_file(&pdev->dev, &dev_attr_timing);
	drm_dev_unregister(&c->drm);
	drm_atomic_helper_shutdown(&c->drm);
	ge_fini(c);
	display_fini(c);
	cancel_work_sync(&c->logo_work);
}

static const struct of_device_id chutney_of_match[] = {
	{ .compatible = "miyoo,chutney-drm" },
	{ }
};
MODULE_DEVICE_TABLE(of, chutney_of_match);

static struct platform_driver chutney_platform_driver = {
	.probe = chutney_probe,
	.remove = chutney_remove,
	.driver = {
		.name = "chutney-drm",
		.of_match_table = chutney_of_match,
	},
};
module_platform_driver(chutney_platform_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Miyoo Mini Plus display: panel, display device and KMS");
