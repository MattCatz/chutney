/* pagecheck [out.ppm]: reads the page the CRTC is scanning out (root: GETFB
 * hands a handle to CAP_SYS_ADMIN) and says whether it is an exact 2x of a
 * half-size picture. Nearest 2x makes every 2x2 block at even coordinates one
 * colour; a filtered stretch does that only where the picture is flat, and
 * the blocks at odd coordinates tell flat from doubled. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r < 0 && errno == EINTR);
	return r;
}

/* blocks at (ox, oy) + even coordinates whose four pixels match */
static double uniform(const uint8_t *p, unsigned pitch, unsigned w, unsigned h, unsigned ox, unsigned oy)
{
	unsigned long n = 0, same = 0;
	unsigned x, y;

	for (y = oy; y + 1 < h; y += 2) {
		const uint32_t *r0 = (const uint32_t *)(p + y * pitch);
		const uint32_t *r1 = (const uint32_t *)(p + (y + 1) * pitch);
		for (x = ox; x + 1 < w; x += 2) {
			const uint32_t c = r0[x] & 0xffffff;
			n++;
			same += (r0[x + 1] & 0xffffff) == c && (r1[x] & 0xffffff) == c && (r1[x + 1] & 0xffffff) == c;
		}
	}
	return n ? 100.0 * same / n : 0;
}

int main(int argc, char **argv)
{
	struct drm_mode_card_res res = { 0 };
	struct drm_mode_crtc crtc = { 0 };
	struct drm_mode_fb_cmd fb = { 0 };
	struct drm_mode_map_dumb map = { 0 };
	uint32_t crtcs[4];
	uint8_t *p;
	size_t size;
	double even, odd;
	int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);

	if (fd < 0) {
		perror("/dev/dri/card0");
		return 1;
	}
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0 || !res.count_crtcs || res.count_crtcs > 4) {
		perror("GETRESOURCES");
		return 1;
	}
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.count_fbs = res.count_connectors = res.count_encoders = 0;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0) {
		perror("GETRESOURCES");
		return 1;
	}
	crtc.crtc_id = crtcs[0];
	if (xioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) < 0 || !crtc.fb_id) {
		fprintf(stderr, "no framebuffer on the CRTC\n");
		return 1;
	}
	fb.fb_id = crtc.fb_id;
	if (xioctl(fd, DRM_IOCTL_MODE_GETFB, &fb) < 0 || !fb.handle) {
		perror("GETFB (needs root)");
		return 1;
	}
	if (fb.bpp != 32) {
		fprintf(stderr, "fb %u: %u bpp, not 32\n", fb.fb_id, fb.bpp);
		return 1;
	}
	map.handle = fb.handle;
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) < 0) {
		perror("MAP_DUMB");
		return 1;
	}
	size = (size_t)fb.pitch * fb.height;
	p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, map.offset);
	if (p == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	/* the page is write-combined: one copy, then the checks */
	{
		static uint8_t copy[2048 * 2048 * 4];

		if (size > sizeof(copy))
			return 1;
		memcpy(copy, p, size);
		munmap(p, size);
		p = copy;
	}
	even = uniform(p, fb.pitch, fb.width, fb.height, 0, 0);
	odd = uniform(p, fb.pitch, fb.width, fb.height, 1, 1);
	printf("fb %u: %ux%u, mode %ux%u\n", fb.fb_id, fb.width, fb.height, crtc.mode.hdisplay, crtc.mode.vdisplay);
	printf("  uniform 2x2 blocks: %.1f%% at even coordinates, %.1f%% at odd\n", even, odd);
	printf("  %s\n", even > 99.9 ? "exact 2x (nearest)" :
		      even > odd + 5 ? "mostly 2x, not exact" : "not a 2x picture (filtered, or not scaled)");
	if (argc > 1) {
		FILE *f = fopen(argv[1], "wb");
		unsigned x, y;

		if (!f) {
			perror(argv[1]);
			return 1;
		}
		fprintf(f, "P6\n%u %u\n255\n", fb.width, fb.height);
		for (y = 0; y < fb.height; y++) {
			const uint32_t *r = (const uint32_t *)(p + y * fb.pitch);
			for (x = 0; x < fb.width; x++) {
				const uint8_t rgb[3] = { r[x] >> 16, r[x] >> 8, r[x] };
				fwrite(rgb, 1, 3, f);
			}
		}
		fclose(f);
		printf("  page written to %s\n", argv[1]);
	}
	return 0;
}
