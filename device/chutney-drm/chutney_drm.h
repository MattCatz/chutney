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

/* The 2D engine's filter for this client's scaled MI GFX blits: nearest or
 * bilinear (0, the default). The engine has one setting for every process:
 * this client's is in force while it is the DRM master. */
struct drm_chutney_ge_filter {
	__u32 nearest;
	__u32 pad;
};

#define DRM_CHUTNEY_GEM_MIU 0x00
#define DRM_CHUTNEY_OVERLAY 0x01
#define DRM_CHUTNEY_GE_FILTER 0x02
#define DRM_IOCTL_CHUTNEY_GEM_MIU \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_CHUTNEY_GEM_MIU, struct drm_chutney_gem_miu)
#define DRM_IOCTL_CHUTNEY_OVERLAY \
	DRM_IOW(DRM_COMMAND_BASE + DRM_CHUTNEY_OVERLAY, struct drm_chutney_overlay)
#define DRM_IOCTL_CHUTNEY_GE_FILTER \
	DRM_IOW(DRM_COMMAND_BASE + DRM_CHUTNEY_GE_FILTER, struct drm_chutney_ge_filter)

#endif
