// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2020 Daniel Palmer <daniel@thingy.jp>
 */

#include <linux/module.h>
#include <linux/pinctrl/pinconf-generic.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/pinctrl/pinmux.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/mfd/syscon.h>
#include <soc/mstar/pmsleep.h>
#include <dt-bindings/pinctrl/mstar.h>

#include "../core.h"
#include "../devicetree.h"
#include "../pinconf.h"
#include "../pinmux.h"

#include "pinctrl-mstar.h"

#define DRIVER_NAME "pinctrl-msc313-pm"

#define GROUPNAME_PM_UART	"pm_uart"
#define GROUPNAME_PM_SPI	"pm_spi"
#define GROUPNAME_PM_LED_MODE1	"pm_led_mode1"
#define GROUPNAME_PM_IRIN	"pm_irin"
#define GROUPNAME_PM_SD_CDZ	"pm_sd_cdz"

#define FUNCTIONNAME_PM_UART	GROUPNAME_PM_UART
#define FUNCTIONNAME_PM_SPI	GROUPNAME_PM_SPI
#define FUNCTIONNAME_PM_LED	"pm_led"
#define FUNCTIONNAME_PM_IRIN	GROUPNAME_PM_IRIN

static const char * const pm_uart_groups[] = {
	GROUPNAME_PM_UART,
};

static const char * const pm_spi_groups[] = {
	GROUPNAME_PM_SPI,
};

static const char * const pm_irin_groups[] = {
	GROUPNAME_PM_IRIN,
};

/* Functions that all chips have */
#define COMMON_FUNCTIONS \
	COMMON_FIXED_FUNCTION(PM_UART, pm_uart), \
	COMMON_FIXED_FUNCTION(PM_SPI, pm_spi), \
	COMMON_FIXED_FUNCTION(PM_IRIN, pm_irin)

/* ssd20xd */
/* pinctrl pins */
static const struct pinctrl_pin_desc ssd20xd_pins[] = {
	SSD20XD_COMMON_PIN(PM_UART_RX),
	SSD20XD_COMMON_PIN(PM_UART_TX),
	SSD20XD_COMMON_PIN(PM_SPI_CZ),
	SSD20XD_COMMON_PIN(PM_SPI_CK),
	SSD20XD_COMMON_PIN(PM_SPI_DI),
	SSD20XD_COMMON_PIN(PM_SPI_DO),
	SSD20XD_COMMON_PIN(PM_SPI_HLD),
	SSD20XD_COMMON_PIN(PM_SPI_WPZ),
	SSD20XD_COMMON_PIN(PM_LED0),
	SSD20XD_COMMON_PIN(PM_LED1),
	SSD20XD_COMMON_PIN(PM_IRIN),
	SSD20XD_COMMON_PIN(PM_SD_CDZ),
};

/* mux pin groupings */
static const int ssd20xd_pm_uart_pins[] = {
	PIN_SSD20XD_PM_UART_RX,
	PIN_SSD20XD_PM_UART_TX,
};

static const int ssd20xd_pm_spi_pins[] = {
	PIN_SSD20XD_PM_SPI_CZ,
	PIN_SSD20XD_PM_SPI_DI,
	PIN_SSD20XD_PM_SPI_WPZ,
	PIN_SSD20XD_PM_SPI_DO,
	PIN_SSD20XD_PM_SPI_CK,
	PIN_SSD20XD_PM_SPI_HLD,
};

static const int ssd20xd_pm_led_mode1_pins[] = {
	PIN_SSD20XD_PM_LED0,
	PIN_SSD20XD_PM_LED1,
};

static const int ssd20xd_pm_irin_pins[] = {
	PIN_SSD20XD_PM_IRIN,
};

static const int ssd20xd_pm_sd_cdz_pins[] = {
	PIN_SSD20XD_PM_SD_CDZ
};

static const struct msc313_pinctrl_group ssd20xd_pinctrl_groups[] = {
	SSD20XD_PINCTRL_GROUP(PM_UART, pm_uart),
	SSD20XD_PINCTRL_GROUP(PM_SPI, pm_spi),
	SSD20XD_PINCTRL_GROUP(PM_LED_MODE1, pm_led_mode1),
	SSD20XD_PINCTRL_GROUP(PM_IRIN, pm_irin),
	SSD20XD_PINCTRL_GROUP(PM_SD_CDZ, pm_sd_cdz),
};

/* chip specific functions */
#define REG_SSD20XD_PM_LED MSTAR_PMSLEEP_PMLED
#define SHIFT_SSD20XD_PM_LED 4
#define WIDTH_SSD20XD_PM_LED 2
#define MASK_SSD20XD_PM_LED MAKEMASK(SSD20XD_PM_LED)

static const char * const ssd20xd_pm_led_groups[] = {
	GROUPNAME_PM_LED_MODE1,
};

static const u16 ssd20xd_pm_led_values[] = {
	SSD20XD_MODE(PM_LED, 1),
};

static const struct msc313_pinctrl_function ssd20xd_pinctrl_functions[] = {
	COMMON_FUNCTIONS,
	SSD20XD_FUNCTION(PM_LED, pm_led),
};

static const struct msc313_pinctrl_pinconf ssd20xd_configurable_pins[] = {
};

MSTAR_PINCTRL_INFO(ssd20xd);


static int msc313_pinctrl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct msc313_pinctrl *pinctrl;
	const struct msc313_pinctrl_info *match_data;
	int ret;

	match_data = of_device_get_match_data(&pdev->dev);
	if (!match_data)
		return -EINVAL;

	pinctrl = devm_kzalloc(&pdev->dev, sizeof(*pinctrl), GFP_KERNEL);
	if (!pinctrl)
		return -ENOMEM;

	platform_set_drvdata(pdev, pinctrl);

	pinctrl->dev = &pdev->dev;
	pinctrl->info = match_data;

	pinctrl->regmap = syscon_node_to_regmap(dev->parent->of_node);
	if (IS_ERR(pinctrl->regmap))
		return PTR_ERR(pinctrl->regmap);

	pinctrl->desc.name = DRIVER_NAME;
	pinctrl->desc.pctlops = &msc313_pinctrl_ops;
	pinctrl->desc.pmxops = &mstar_pinmux_ops;
	pinctrl->desc.owner = THIS_MODULE;
	pinctrl->desc.pins = pinctrl->info->pins;
	pinctrl->desc.npins = pinctrl->info->npins;

	ret = devm_pinctrl_register_and_init(pinctrl->dev, &pinctrl->desc,
					     pinctrl, &pinctrl->pctl);
	if (ret) {
		dev_err(pinctrl->dev, "failed to register pinctrl\n");
		return ret;
	}

	ret = mstar_pinctrl_parse_functions(pinctrl);
	ret = mstar_pinctrl_parse_groups(pinctrl);

	ret = pinctrl_enable(pinctrl->pctl);
	if (ret)
		dev_err(pinctrl->dev, "failed to enable pinctrl\n");

	return 0;
}

static const struct of_device_id msc313_pinctrl_pm_of_match[] = {
	{
		.compatible	= "sstar,ssd20xd-pm-pinctrl",
		.data		= &ssd20xd_info,
	},
	{ }
};
MODULE_DEVICE_TABLE(of, msc313_pinctrl_pm_of_match);

static struct platform_driver msc313_pinctrl_pm_driver = {
	.driver = {
		.name = DRIVER_NAME,
		.of_match_table = msc313_pinctrl_pm_of_match,
	},
	.probe = msc313_pinctrl_probe,
};
module_platform_driver(msc313_pinctrl_pm_driver);

MODULE_AUTHOR("Daniel Palmer <daniel@0x0f.com>");
MODULE_DESCRIPTION("PM Pin controller driver for MStar SoCs");
MODULE_LICENSE("GPL v2");
