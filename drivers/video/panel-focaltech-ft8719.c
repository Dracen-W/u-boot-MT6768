// SPDX-License-Identifier: GPL-2.0+
/*
 * FocalTech FT8719 MIPI-DSI panel driver (Xinli FHD+ 1080x2340)
 *
 * Based on downstream Xiaomi merlin LCM driver (ft8719_fhdp_dsi_vdo_xinli.c):
 * Copyright (C) 2015 MediaTek Inc.
 * Copyright (C) 2021 XiaoMi, Inc.
 */

#include <backlight.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <mipi_dsi.h>
#include <panel.h>
#include <asm/gpio.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <power/regulator.h>

static const char * const ft8719_regulator_names[] = {
	"vddio-supply",
	"vddpos-supply",
	"vddneg-supply",
};

struct ft8719_panel_desc {
	const struct drm_display_mode *display_mode;

	unsigned int width_mm;
	unsigned int height_mm;

	unsigned long mode_flags;
	enum mipi_dsi_pixel_format format;
	unsigned int lanes;

	int (*send_init_cmds)(struct mipi_dsi_device *dsi);
};

struct ft8719_panel {
	struct mipi_dsi_device *link;
	const struct ft8719_panel_desc *desc;

	struct udevice *supplies[ARRAY_SIZE(ft8719_regulator_names)];
	struct udevice *backlight;

	struct gpio_desc reset_gpio;
};

static void ft8719_panel_power_off(struct ft8719_panel *pinfo)
{
	int i;

	/* Assert reset (GPIO_ACTIVE_LOW: 1 = physical LOW) */
	dm_gpio_set_value(&pinfo->reset_gpio, 1);

	for (i = ARRAY_SIZE(pinfo->supplies) - 1; i >= 0; i--)
		regulator_set_enable_if_allowed(pinfo->supplies[i], false);
}

static int ft8719_panel_power_on(struct ft8719_panel *pinfo)
{
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(pinfo->supplies); i++) {
		ret = regulator_set_enable_if_allowed(pinfo->supplies[i], true);
		if (ret && ret != -ENOSYS)
			goto err_reg;
		if (i > 0)
			mdelay(5);
	}

	/*
	 * Reset sequence from downstream ft8719_fhdp_dsi_vdo_xinli.c:
	 * RST high (5 ms) -> low (1+ ms) -> high (15+ ms).
	 * With GPIO_ACTIVE_LOW, 0 drives the pin high and 1 drives it low.
	 */
	dm_gpio_set_value(&pinfo->reset_gpio, 0);
	mdelay(5);
	dm_gpio_set_value(&pinfo->reset_gpio, 1);
	mdelay(5);
	dm_gpio_set_value(&pinfo->reset_gpio, 0);
	mdelay(20);

	return 0;

err_reg:
	while (--i >= 0)
		regulator_set_enable_if_allowed(pinfo->supplies[i], false);
	return ret;
}

static int ft8719_panel_prepare(struct udevice *dev)
{
	struct ft8719_panel *pinfo = dev_get_priv(dev);
	int err;

	err = ft8719_panel_power_on(pinfo);
	if (err < 0)
		return err;

	if (pinfo->desc->send_init_cmds) {
		err = pinfo->desc->send_init_cmds(pinfo->link);
		if (err < 0)
			goto poweroff;
	}

	err = mipi_dsi_dcs_exit_sleep_mode(pinfo->link);
	if (err < 0)
		goto poweroff;

	mdelay(120);

	err = mipi_dsi_dcs_set_display_on(pinfo->link);
	if (err < 0)
		goto poweroff;

	mdelay(20);

	return 0;

poweroff:
	ft8719_panel_power_off(pinfo);
	return err;
}

static int ft8719_panel_set_backlight(struct udevice *dev, int percent)
{
	struct ft8719_panel *pinfo = dev_get_priv(dev);
	int ret;

	ret = backlight_enable(pinfo->backlight);
	if (ret)
		return ret;

	return backlight_set_brightness(pinfo->backlight, percent);
}

static int ft8719_panel_get_modes(struct udevice *dev,
				  const struct drm_display_mode **modes)
{
	struct ft8719_panel *pinfo = dev_get_priv(dev);

	*modes = pinfo->desc->display_mode;

	return 1;
}

static const struct panel_ops ft8719_panel_ops = {
	.enable_backlight = ft8719_panel_prepare,
	.set_backlight = ft8719_panel_set_backlight,
	.get_modes = ft8719_panel_get_modes,
};

static int xinli_ft8719_send_init_cmds(struct mipi_dsi_device *dsi)
{
	/* Unlock FT8719 CMD2 */
	mipi_dsi_dcs_write_seq(dsi, 0x00, 0x00);
	mipi_dsi_dcs_write_seq(dsi, 0xff, 0x87, 0x19, 0x01);
	mipi_dsi_dcs_write_seq(dsi, 0x00, 0x80);
	mipi_dsi_dcs_write_seq(dsi, 0xff, 0x87, 0x19);

	/* Xinli panel trim registers */
	mipi_dsi_dcs_write_seq(dsi, 0x00, 0x89);
	mipi_dsi_dcs_write_seq(dsi, 0xf5, 0x0d);
	mipi_dsi_dcs_write_seq(dsi, 0x00, 0x96);
	mipi_dsi_dcs_write_seq(dsi, 0xf5, 0x0d);

	/* Lock CMD2 */
	mipi_dsi_dcs_write_seq(dsi, 0x00, 0x00);
	mipi_dsi_dcs_write_seq(dsi, 0xff, 0x00, 0x00, 0x00);
	mipi_dsi_dcs_write_seq(dsi, 0x00, 0x80);
	mipi_dsi_dcs_write_seq(dsi, 0xff, 0x00, 0x00);

	/* Standard display setup */
	mipi_dsi_dcs_write_seq(dsi, 0xff, 0x10);
	mipi_dsi_dcs_write_seq(dsi, 0x35, 0x00);
	mipi_dsi_dcs_write_seq(dsi, 0x51, 0xff);
	mipi_dsi_dcs_write_seq(dsi, 0x53, 0x24);
	mipi_dsi_dcs_write_seq(dsi, 0x55, 0x00);

	return 0;
}

static const struct drm_display_mode xinli_ft8719_default_mode = {
	.clock		= 171051,

	.hdisplay	= 1080,
	.hsync_start	= 1080 + 40,
	.hsync_end	= 1080 + 40 + 4,
	.htotal		= 1080 + 40 + 4 + 20,

	.vdisplay	= 2340,
	.vsync_start	= 2340 + 120,
	.vsync_end	= 2340 + 120 + 4,
	.vtotal		= 2340 + 120 + 4 + 28,
};

static const struct ft8719_panel_desc xinli_ft8719_panel_desc = {
	.display_mode = &xinli_ft8719_default_mode,

	.width_mm = 69,
	.height_mm = 151,

	.mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_SYNC_PULSE |
		      MIPI_DSI_MODE_LPM,
	.format = MIPI_DSI_FMT_RGB888,
	.lanes = 4,
	.send_init_cmds = xinli_ft8719_send_init_cmds,
};

static int ft8719_panel_add(struct udevice *dev)
{
	struct ft8719_panel *pinfo = dev_get_priv(dev);
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(pinfo->supplies); i++) {
		ret = device_get_supply_regulator(dev, ft8719_regulator_names[i],
						  &pinfo->supplies[i]);
		if (ret) {
			dev_err(dev, "failed to get %s regulator: %d\n",
				ft8719_regulator_names[i], ret);
			return ret;
		}
	}

	ret = gpio_request_by_name(dev, "reset-gpios", 0, &pinfo->reset_gpio,
				   GPIOD_IS_OUT);
	if (ret) {
		dev_err(dev, "failed to get reset gpio from DT: %d\n", ret);
		return ret;
	}

	ret = uclass_get_device_by_phandle(UCLASS_PANEL_BACKLIGHT, dev,
					   "backlight", &pinfo->backlight);
	if (ret) {
		dev_err(dev, "failed to get backlight: %d\n", ret);
		return ret;
	}

	return 0;
}

static int ft8719_panel_probe(struct udevice *dev)
{
	struct mipi_dsi_panel_plat *plat = dev_get_plat(dev);
	struct ft8719_panel *pinfo = dev_get_priv(dev);
	const struct ft8719_panel_desc *desc;
	struct mipi_dsi_device *dsi = plat->device;
	int err;

	desc = (const struct ft8719_panel_desc *)dev_get_driver_data(dev);
	plat->mode_flags = desc->mode_flags;
	plat->format = desc->format;
	plat->lanes = desc->lanes;
	dsi->mode_flags = desc->mode_flags;
	dsi->format = desc->format;
	dsi->lanes = desc->lanes;
	pinfo->desc = desc;
	pinfo->link = dsi;

	err = ft8719_panel_add(dev);
	if (err < 0)
		return err;

	return mipi_dsi_attach(dsi);
}

static const struct udevice_id ft8719_of_match[] = {
	{ .compatible = "xinli,ft8719-fhdp", .data = (ulong)&xinli_ft8719_panel_desc },
	{ }
};

U_BOOT_DRIVER(ft8719_panel_driver) = {
	.name		= "panel-focaltech-ft8719",
	.id		= UCLASS_PANEL,
	.of_match	= ft8719_of_match,
	.ops		= &ft8719_panel_ops,
	.probe		= ft8719_panel_probe,
	.plat_auto	= sizeof(struct mipi_dsi_panel_plat),
	.priv_auto	= sizeof(struct ft8719_panel),
};
