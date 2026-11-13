// SPDX-License-Identifier: GPL-2.0
/*
 * Power off through the Miyoo Mini Plus's AXP223 PMIC.
 *
 * The write is a power-off-prepare handler, which runs in process context:
 * the I2C transfer sleeps. The power-off handler proper is still needed:
 * without one, reboot(2) turns a power-off into a halt before the prepare
 * chain runs.
 *
 * Userspace (osd, axp_test) reaches the chip with I2C_RDWR, which ignores
 * this driver's claim on the address.
 */

#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/reboot.h>

#define AXP_IC_TYPE	0x03
#define AXP_OFF_CTRL	0x32
#define AXP_OFF		BIT(7)

static int axp223_poweroff_prepare(struct sys_off_data *data)
{
	struct i2c_client *client = data->cb_data;
	int v = i2c_smbus_read_byte_data(client, AXP_OFF_CTRL);

	if (v < 0 || i2c_smbus_write_byte_data(client, AXP_OFF_CTRL, v | AXP_OFF) < 0)
		dev_err(&client->dev, "power off failed\n");
	return NOTIFY_DONE;
}

/* Reached only if the prepare handler's write did not cut power. */
static int axp223_poweroff(struct sys_off_data *data)
{
	pr_emerg("axp223-poweroff: still powered\n");
	return NOTIFY_DONE;
}

static int axp223_poweroff_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	int type = i2c_smbus_read_byte_data(client, AXP_IC_TYPE);
	int ret;

	if (type < 0)
		return type;
	ret = devm_register_sys_off_handler(dev, SYS_OFF_MODE_POWER_OFF_PREPARE,
					    SYS_OFF_PRIO_DEFAULT,
					    axp223_poweroff_prepare, client);
	if (ret)
		return ret;
	ret = devm_register_sys_off_handler(dev, SYS_OFF_MODE_POWER_OFF,
					    SYS_OFF_PRIO_LOW, axp223_poweroff, NULL);
	if (ret)
		return ret;
	dev_info(dev, "IC type 0x%02x, power off through it\n", type);
	return 0;
}

static const struct of_device_id axp223_poweroff_of_match[] = {
	{ .compatible = "x-powers,axp223" },
	{ }
};
MODULE_DEVICE_TABLE(of, axp223_poweroff_of_match);

static struct i2c_driver axp223_poweroff_driver = {
	.driver = {
		.name = "axp223-poweroff",
		.of_match_table = axp223_poweroff_of_match,
	},
	.probe = axp223_poweroff_probe,
};
module_i2c_driver(axp223_poweroff_driver);

MODULE_DESCRIPTION("AXP223 power off for the Miyoo Mini Plus");
MODULE_LICENSE("GPL");
