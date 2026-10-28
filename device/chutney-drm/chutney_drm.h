/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/* chutney_drm's own ioctls. */
#ifndef CHUTNEY_DRM_H
#define CHUTNEY_DRM_H

#include <linux/types.h>
#include <drm/drm.h>

/* A GEM buffer's MIU address: what MI_GFX and the other MI blocks take as
 * MI_PHY (CPU physical address - 0x20000000). Every chutney_drm buffer is
 * physically contiguous. */
struct drm_chutney_gem_miu {
	__u32 handle;
	__u32 pad;
	__u64 miu_addr;
};

/* The overlay plane (GOP 0) from a client that is not the DRM master: fb_id
 * (an ARGB1555 framebuffer of this client's, or 0 to take the plane down)
 * at x, y of the CRTC's mode, unscaled. A client's framebuffers leave with
 * it, and the plane with them. */
struct drm_chutney_overlay {
	__u32 fb_id;
	__s32 x;
	__s32 y;
	__u32 pad;
};

/* The 2D engine's filter for this client's scaled blits: nearest or
 * bilinear (0, the default). The engine has one setting for every process:
 * this client's is in force while it is the DRM master. */
struct drm_chutney_ge_filter {
	__u32 nearest;
	__u32 pad;
};

/* Mapped cached through DRM_IOCTL_MODE_MAP_DUMB's offset; the CPU's view and
 * the engine's agree only through DRM_IOCTL_CHUTNEY_GEM_SYNC. It cannot be
 * exported. */
struct drm_chutney_gem_create {
	__u64 size;
	__u32 handle;			/* out */
	__u32 pad;
};

/* Cache maintenance on a cached buffer, whole: CLEAN before the engine
 * reads or writes it (no dirty line left to land on the engine's output),
 * INVALIDATE before the CPU reads what the engine wrote. A no-op on any
 * other buffer. */
#define CHUTNEY_SYNC_CLEAN	(1 << 0)
#define CHUTNEY_SYNC_INVALIDATE	(1 << 1)
struct drm_chutney_gem_sync {
	__u32 handle;
	__u32 flags;
};

/* An engine operand: a whole buffer of this client's. format is a
 * DRM_FORMAT_*: [AX]RGB8888, [AX]BGR8888, RGB565, [AX]RGB1555, [AX]RGB4444. */
struct drm_chutney_ge_surface {
	__u32 handle;
	__u32 format;
	__u32 width;
	__u32 height;
	__u32 pitch;
	__u32 pad;
};

struct drm_chutney_ge_rect {
	__s32 x;
	__s32 y;
	__u32 w;
	__u32 h;
};

/* Blend factors, MI GFX's numbering (MI_GFX_DfbBldOp_e), which the engine
 * takes as they are. A plain copy is ONE, ZERO. */
#define CHUTNEY_GE_BLD_ZERO		0x0
#define CHUTNEY_GE_BLD_ONE		0x1
#define CHUTNEY_GE_BLD_SRCCOLOR		0x2
#define CHUTNEY_GE_BLD_INVSRCCOLOR	0x3
#define CHUTNEY_GE_BLD_SRCALPHA		0x4
#define CHUTNEY_GE_BLD_INVSRCALPHA	0x5
#define CHUTNEY_GE_BLD_DESTALPHA	0x6
#define CHUTNEY_GE_BLD_INVDESTALPHA	0x7
#define CHUTNEY_GE_BLD_DESTCOLOR	0x8
#define CHUTNEY_GE_BLD_INVDESTCOLOR	0x9
#define CHUTNEY_GE_BLD_SRCALPHASAT	0xa

/* Blend flags (MI_Gfx_DfbBlendFlags_e). COLORIZE and SRC_PREMULTCOLOR are
 * dropped when const_color is 0. */
#define CHUTNEY_GE_BLEND_COLORALPHA	0x01
#define CHUTNEY_GE_BLEND_ALPHACHANNEL	0x02
#define CHUTNEY_GE_BLEND_COLORIZE	0x04
#define CHUTNEY_GE_BLEND_SRC_PREMULTIPLY 0x08
#define CHUTNEY_GE_BLEND_SRC_PREMULTCOLOR 0x10
#define CHUTNEY_GE_BLEND_DST_PREMULTIPLY 0x20
#define CHUTNEY_GE_BLEND_XOR		0x40
#define CHUTNEY_GE_BLEND_DEMULTIPLY	0x80

#define CHUTNEY_GE_MIRROR_X	(1 << 0)
#define CHUTNEY_GE_MIRROR_Y	(1 << 1)

/* A turned copy (rotate: quarter turns clockwise) has its corner at
 * dst_rect's x, y and its size before turning in dst_rect's w, h. Nothing
 * is drawn outside dst. */
struct drm_chutney_ge_blit {
	struct drm_chutney_ge_surface src;
	struct drm_chutney_ge_surface dst;
	struct drm_chutney_ge_rect src_rect;
	struct drm_chutney_ge_rect dst_rect;
	__u32 src_blend;
	__u32 dst_blend;
	__u32 blend_flags;
	__u32 const_color;		/* ARGB */
	__u32 rotate;
	__u32 mirror;
	__u32 fence;			/* out */
	__u32 pad;
};

struct drm_chutney_ge_fill {
	struct drm_chutney_ge_surface dst;
	struct drm_chutney_ge_rect rect;
	__u32 color;			/* ARGB8888 */
	__u32 fence;			/* out */
};

/* Until fence's operation is done (the engine works in order: and every
 * one before it), or, with all, every operation handed to the engine so
 * far, any client's. ETIMEDOUT after a second. */
struct drm_chutney_ge_wait {
	__u32 fence;
	__u32 all;
};

#define DRM_CHUTNEY_GEM_MIU 0x00
#define DRM_CHUTNEY_OVERLAY 0x01
#define DRM_CHUTNEY_GE_FILTER 0x02
#define DRM_CHUTNEY_GEM_CREATE 0x03
#define DRM_CHUTNEY_GEM_SYNC 0x04
#define DRM_CHUTNEY_GE_BLIT 0x05
#define DRM_CHUTNEY_GE_FILL 0x06
#define DRM_CHUTNEY_GE_WAIT 0x07
#define DRM_IOCTL_CHUTNEY_GEM_MIU \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_CHUTNEY_GEM_MIU, struct drm_chutney_gem_miu)
#define DRM_IOCTL_CHUTNEY_OVERLAY \
	DRM_IOW(DRM_COMMAND_BASE + DRM_CHUTNEY_OVERLAY, struct drm_chutney_overlay)
#define DRM_IOCTL_CHUTNEY_GE_FILTER \
	DRM_IOW(DRM_COMMAND_BASE + DRM_CHUTNEY_GE_FILTER, struct drm_chutney_ge_filter)
#define DRM_IOCTL_CHUTNEY_GEM_CREATE \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_CHUTNEY_GEM_CREATE, struct drm_chutney_gem_create)
#define DRM_IOCTL_CHUTNEY_GEM_SYNC \
	DRM_IOW(DRM_COMMAND_BASE + DRM_CHUTNEY_GEM_SYNC, struct drm_chutney_gem_sync)
#define DRM_IOCTL_CHUTNEY_GE_BLIT \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_CHUTNEY_GE_BLIT, struct drm_chutney_ge_blit)
#define DRM_IOCTL_CHUTNEY_GE_FILL \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_CHUTNEY_GE_FILL, struct drm_chutney_ge_fill)
#define DRM_IOCTL_CHUTNEY_GE_WAIT \
	DRM_IOW(DRM_COMMAND_BASE + DRM_CHUTNEY_GE_WAIT, struct drm_chutney_ge_wait)

#endif
