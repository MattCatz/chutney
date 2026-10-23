/*
 * Power off through the Miyoo Mini Plus's AXP223 PMIC.
 *
 * The write is in a reboot notifier: pm_power_off runs with interrupts off,
 * and the SigmaStar I2C transfer takes a mutex. pm_power_off must still be
 * set: without it, reboot(2) turns a power-off into a halt and the notifier
 * never sees SYS_POWER_OFF.
 *
 * Userspace (Onion, axp_test) reaches the chip with I2C_RDWR, which ignores
 * this driver's claim on the address.
 *
 * SPDX-License-Identifier: GPL-2.0
 */

#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/reboot.h>

#define AXP_IC_TYPE	0x03
#define AXP_OFF_CTRL	0x32
#define AXP_OFF		BIT(7)

struct axp223_poweroff {
	struct i2c_client *client;
	struct notifier_block nb;
};

static int axp223_poweroff_notify(struct notifier_block *nb,
				  unsigned long action, void *data)
{
	struct axp223_poweroff *p = container_of(nb, struct axp223_poweroff, nb);
	int v;

	if (action != SYS_POWER_OFF)
		return NOTIFY_DONE;
	v = i2c_smbus_read_byte_data(p->client, AXP_OFF_CTRL);
	if (v < 0 || i2c_smbus_write_byte_data(p->client, AXP_OFF_CTRL, v | AXP_OFF) < 0)
		dev_err(&p->client->dev, "power off failed\n");
	return NOTIFY_DONE;
}

/* Reached only if the notifier's write did not cut power. */
static void axp223_power_off(void)
{
	pr_emerg("axp223-poweroff: still powered\n");
}

static int axp223_poweroff_probe(struct i2c_client *client,
				 const struct i2c_device_id *id)
{
	struct axp223_poweroff *p;
	int type = i2c_smbus_read_byte_data(client, AXP_IC_TYPE);

	if (type < 0)
		return type;
	p = devm_kzalloc(&client->dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->client = client;
	p->nb.notifier_call = axp223_poweroff_notify;
	i2c_set_clientdata(client, p);
	dev_info(&client->dev, "IC type 0x%02x, power off through it\n", type);
	if (!pm_power_off)
		pm_power_off = axp223_power_off;
	return register_reboot_notifier(&p->nb);
}

static int axp223_poweroff_remove(struct i2c_client *client)
{
	struct axp223_poweroff *p = i2c_get_clientdata(client);

	if (pm_power_off == axp223_power_off)
		pm_power_off = NULL;
	return unregister_reboot_notifier(&p->nb);
}

static const struct of_device_id axp223_poweroff_of_match[] = {
	{ .compatible = "x-powers,axp223" },
	{ }
};
MODULE_DEVICE_TABLE(of, axp223_poweroff_of_match);

static const struct i2c_device_id axp223_poweroff_id[] = {
	{ "axp223" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, axp223_poweroff_id);

static struct i2c_driver axp223_poweroff_driver = {
	.driver = {
		.name = "axp223-poweroff",
		.of_match_table = axp223_poweroff_of_match,
	},
	.probe = axp223_poweroff_probe,
	.remove = axp223_poweroff_remove,
	.id_table = axp223_poweroff_id,
};
module_i2c_driver(axp223_poweroff_driver);

MODULE_DESCRIPTION("Power off through the Miyoo Mini Plus's AXP223");
MODULE_LICENSE("GPL");
