// SPDX-License-Identifier: GPL-2.0
/*
 * Switches the GE's stretch blit to nearest neighbour through mhal.ko's
 * MApi_GFX_SetNearestMode, which mi_gfx never calls.
 *
 * The setting is mhal's global GFX state: every scaled GE blit on the system
 * follows it. It is refused (0x104) until something has opened MI GFX.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/string.h>

/* MStar utopia: MS_BOOL is an unsigned char; GFX_Result 1 is success */
extern int MApi_GFX_SetNearestMode(unsigned char enable);

static bool nearest;

static int nearest_set(const char *val, const struct kernel_param *kp)
{
	bool on;
	int ret = strtobool(val, &on);

	if (ret)
		return ret;
	ret = MApi_GFX_SetNearestMode(on);
	pr_info("ge_nearest: MApi_GFX_SetNearestMode(%d) = 0x%x\n", on, ret);
	if (ret != 1)
		return -EIO;
	nearest = on;
	return 0;
}

static const struct kernel_param_ops nearest_ops = {
	.set = nearest_set,
	.get = param_get_bool,
};
module_param_cb(nearest, &nearest_ops, &nearest, 0644);
MODULE_PARM_DESC(nearest, "1: GE stretch blits nearest neighbour, 0: bilinear");

static int __init ge_nearest_init(void)
{
	return 0;
}

/* back to mhal's default, so unloading undoes the test */
static void __exit ge_nearest_exit(void)
{
	if (nearest)
		MApi_GFX_SetNearestMode(0);
}

module_init(ge_nearest_init);
module_exit(ge_nearest_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("GE nearest-neighbour stretch test");
