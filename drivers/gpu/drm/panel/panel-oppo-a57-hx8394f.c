// SPDX-License-Identifier: GPL-2.0
/*
 * BOE HX8394F 720x1280 video-mode panel, as fitted to the OPPO A57 (16061).
 *
 * Ported to the ACK 7.3 / mainline DRM panel model from the downstream OPPO
 * vendor tree used by the 4.19 and 4.9 branches of this repository:
 *   arch/arm64/boot/dts/qcom/oppo-msm8937/dsi-panel-oppo16061boe_hx8394f_720p_video.dtsi
 * The vendor packs its init stream as, per DCS packet:
 *   [0] packet type  0x05 = short write, 0x15 = short write + 1 param,
 *                    0x39 = long write
 *   [1] flags  [2] virtual channel  [3] stream
 *   [4..5] delay in ms, little endian
 *   [6] payload length, followed by that many payload bytes
	 * The payload always starts with the DCS command byte. Vendor type 0x05
	 * (DCS short write, no parameter) is replayed with mipi_dsi_dcs_write();
	 * the rest goes through mipi_dsi_dcs_write_buffer(), which itself picks
	 * short-write / short-write-with-param / long-write from the payload
	 * length. The DCS command and its parameters are therefore delivered
	 * exactly as in the vendor stream; the only difference is that a handful
	 * of 2-byte vendor "0x39" packets go out as SHORT_WRITE(+PARAM) instead
	 * of LONG_WRITE, which the controller treats identically. Byte values are
	 * kept exactly as in the vendor file - do not "clean up" the page-select
	 * dance, the controller needs it.
 *
 * Timing from the same vendor node: hfront 148, hback 140, hpulse 10,
 * vfront 15, vback 12, vpulse 4 @ 60 Hz -> 80076 kHz pixel clock.
 */

#include <drm/drm_connector.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>
#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <video/mipi_display.h>

struct oppo_panel_cmd {
	const u8 *data;
	u8 len;
	u16 delay_ms;
	bool dcs0;
};

struct oppo_panel {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct regulator *vdd;
	struct regulator *vddio;
	struct gpio_desc *reset;
	struct gpio_desc *enable;
	struct gpio_desc *bklight_en;
	struct gpio_desc *ldo_1p8;
	bool prepared;
};

static inline struct oppo_panel *to_oppo_panel(struct drm_panel *panel)
{
	return container_of(panel, struct oppo_panel, panel);
}

static const u8 a57_hx8394f_on_0[] = {
	0xb9, 0xff, 0x83, 0x94,
};
static const u8 a57_hx8394f_on_1[] = {
	0xba, 0x63, 0x03, 0x68, 0x6b, 0xb2, 0xc0,
};
static const u8 a57_hx8394f_on_2[] = {
	0xb1, 0x48, 0x0b, 0x6b, 0x09, 0x33, 0x54, 0x71, 0x31, 0x4d, 0x2f,
};
static const u8 a57_hx8394f_on_3[] = {
	0xcc, 0x07,
};
static const u8 a57_hx8394f_on_4[] = {
	0xe0, 0x00, 0x04, 0x0c, 0x12, 0x14, 0x18, 0x1b, 0x19, 0x33, 0x42, 0x54, 0x54, 0x5b, 0x71, 0x79, 0x7b, 0x89, 0x8c, 0x88, 0x97, 0xa8, 0x53, 0x53, 0x58, 0x5d, 0x62, 0x6b, 0x78, 0x7f, 0x00, 0x04, 0x0c, 0x12, 0x14, 0x18, 0x1b, 0x19, 0x33, 0x42, 0x54, 0x54, 0x5b, 0x71, 0x79, 0x7b, 0x89, 0x8c, 0x88, 0x97, 0xa8, 0x53, 0x53, 0x58, 0x5d, 0x62, 0x6b, 0x78, 0x7f,
};
static const u8 a57_hx8394f_on_5[] = {
	0xd2, 0x22,
};
static const u8 a57_hx8394f_on_6[] = {
	0xb2, 0x00, 0x80, 0x64, 0x0c, 0x06, 0x2f,
};
static const u8 a57_hx8394f_on_7[] = {
	0xb4, 0x21, 0x7f, 0x21, 0x7f, 0x21, 0x7f, 0x01, 0x0c, 0x84, 0x35, 0x00, 0x3f, 0x21, 0x7f, 0x21, 0x7f, 0x21, 0x7f, 0x01, 0x0c, 0x84, 0x3f,
};
static const u8 a57_hx8394f_on_8[] = {
	0xd3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x08, 0x32, 0x10, 0x05, 0x00, 0x05, 0x32, 0x13, 0xc1, 0x00, 0x01, 0x32, 0x10, 0x08, 0x00, 0x00, 0x37, 0x03, 0x07, 0x07, 0x37, 0x05, 0x05, 0x37, 0x0c, 0x40,
};
static const u8 a57_hx8394f_on_9[] = {
	0xd5, 0x18, 0x18, 0x18, 0x18, 0x22, 0x23, 0x20, 0x21, 0x04, 0x05, 0x06, 0x07, 0x00, 0x01, 0x02, 0x03, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x19, 0x19, 0x19, 0x19,
};
static const u8 a57_hx8394f_on_10[] = {
	0xd6, 0x18, 0x18, 0x19, 0x19, 0x21, 0x20, 0x23, 0x22, 0x03, 0x02, 0x01, 0x00, 0x07, 0x06, 0x05, 0x04, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x19, 0x19, 0x18, 0x18,
};
static const u8 a57_hx8394f_on_11[] = {
	0xc0, 0x1f, 0x31,
};
static const u8 a57_hx8394f_on_12[] = {
	0xb6, 0x90, 0x90,
};
static const u8 a57_hx8394f_on_13[] = {
	0xd4, 0x02,
};
static const u8 a57_hx8394f_on_14[] = {
	0xbd, 0x00,
};
static const u8 a57_hx8394f_on_15[] = {
	0xc6, 0xef,
};
static const u8 a57_hx8394f_on_16[] = {
	0x51, 0xff,
};
static const u8 a57_hx8394f_on_17[] = {
	0x53, 0x24,
};
static const u8 a57_hx8394f_on_18[] = {
	0x55, 0x01,
};
static const u8 a57_hx8394f_on_19[] = {
	0x35, 0x00,
};
static const u8 a57_hx8394f_on_20[] = {
	0x11, 0x00,
};
static const u8 a57_hx8394f_on_21[] = {
	0xc9, 0x13, 0x00, 0x0a, 0x05, 0xb1, 0x05, 0x00,
};
static const u8 a57_hx8394f_on_22[] = {
	0x29, 0x00,
};

static const struct oppo_panel_cmd a57_hx8394f_on_cmds[] = {
	{ .data = a57_hx8394f_on_0, .len = 4, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_1, .len = 7, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_2, .len = 11, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_3, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_4, .len = 59, .delay_ms = 20, .dcs0 = false },
	{ .data = a57_hx8394f_on_5, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_6, .len = 7, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_7, .len = 23, .delay_ms = 5, .dcs0 = false },
	{ .data = a57_hx8394f_on_8, .len = 34, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_9, .len = 45, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_10, .len = 45, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_11, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_12, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_13, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_14, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_15, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_16, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_17, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_18, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_19, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_20, .len = 2, .delay_ms = 120, .dcs0 = true },
	{ .data = a57_hx8394f_on_21, .len = 8, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_hx8394f_on_22, .len = 2, .delay_ms = 10, .dcs0 = true },
};

static const u8 a57_hx8394f_off_0[] = {
	0x28, 0x00,
};
static const u8 a57_hx8394f_off_1[] = {
	0xb0, 0x00, 0x11, 0x7c, 0x0b,
};
static const u8 a57_hx8394f_off_2[] = {
	0x10, 0x00,
};

static const struct oppo_panel_cmd a57_hx8394f_off_cmds[] = {
	{ .data = a57_hx8394f_off_0, .len = 2, .delay_ms = 20, .dcs0 = true },
	{ .data = a57_hx8394f_off_1, .len = 5, .delay_ms = 50, .dcs0 = false },
	{ .data = a57_hx8394f_off_2, .len = 2, .delay_ms = 100, .dcs0 = true },
};

static int a57_hx8394f_send(struct oppo_panel *ctx,
			      const struct oppo_panel_cmd *cmds, size_t n)
{
	size_t i;
	int ret;

	for (i = 0; i < n; i++) {
		if (cmds[i].dcs0)
			ret = mipi_dsi_dcs_write(ctx->dsi, cmds[i].data[0],
						 NULL, 0);
		else
			ret = mipi_dsi_dcs_write_buffer(ctx->dsi, cmds[i].data,
							cmds[i].len);
		if (ret < 0) {
			dev_err(&ctx->dsi->dev, "panel write failed: %d\n", ret);
			return ret;
		}
		if (cmds[i].delay_ms)
			msleep(cmds[i].delay_ms);
	}

	return 0;
}

static int a57_hx8394f_power_on(struct oppo_panel *ctx)
{
	int ret;

	if (ctx->vdd) {
		ret = regulator_enable(ctx->vdd);
		if (ret)
			return ret;
	}

	if (ctx->vddio) {
		ret = regulator_enable(ctx->vddio);
		if (ret)
			goto err_vdd;
	}

	/* ENP (5 V) / ENN (backlight) / LDO 1.8 V, in the vendor order. */
	gpiod_set_value_cansleep(ctx->ldo_1p8, 1);
	gpiod_set_value_cansleep(ctx->enable, 1);
	gpiod_set_value_cansleep(ctx->bklight_en, 1);
	usleep_range(5000, 6000);

	/*
	 * Vendor "qcom,mdss-dsi-reset-sequence = <1 5>, <0 5>, <1 5>":
	 * three levels with 5 ms in between, ending deasserted.
	 */
	gpiod_set_value_cansleep(ctx->reset, 1);
	msleep(5);
	gpiod_set_value_cansleep(ctx->reset, 0);
	msleep(5);
	gpiod_set_value_cansleep(ctx->reset, 1);
	msleep(5);

	return 0;

err_vdd:
	if (ctx->vdd)
		regulator_disable(ctx->vdd);
	return ret;
}

static void a57_hx8394f_power_off(struct oppo_panel *ctx)
{
	gpiod_set_value_cansleep(ctx->reset, 0);
	gpiod_set_value_cansleep(ctx->bklight_en, 0);
	gpiod_set_value_cansleep(ctx->enable, 0);
	gpiod_set_value_cansleep(ctx->ldo_1p8, 0);

	if (ctx->vddio)
		regulator_disable(ctx->vddio);
	if (ctx->vdd)
		regulator_disable(ctx->vdd);
}

static int a57_hx8394f_prepare(struct drm_panel *panel)
{
	struct oppo_panel *ctx = to_oppo_panel(panel);
	int ret;

	if (ctx->prepared)
		return 0;

	ret = a57_hx8394f_power_on(ctx);
	if (ret)
		return ret;

	ret = a57_hx8394f_send(ctx, a57_hx8394f_on_cmds,
				 ARRAY_SIZE(a57_hx8394f_on_cmds));
	if (ret)
		goto err_power_off;

	ctx->prepared = true;
	return 0;

err_power_off:
	a57_hx8394f_power_off(ctx);
	return ret;
}

static int a57_hx8394f_unprepare(struct drm_panel *panel)
{
	struct oppo_panel *ctx = to_oppo_panel(panel);
	int ret;

	if (!ctx->prepared)
		return 0;

	ret = a57_hx8394f_send(ctx, a57_hx8394f_off_cmds,
				 ARRAY_SIZE(a57_hx8394f_off_cmds));
	if (ret)
		dev_err(&ctx->dsi->dev, "failed to send off sequence: %d\n", ret);

	a57_hx8394f_power_off(ctx);
	ctx->prepared = false;

	return 0;
}

static int a57_hx8394f_enable(struct drm_panel *panel)
{
	return 0;
}

static int a57_hx8394f_disable(struct drm_panel *panel)
{
	return 0;
}

static const struct drm_display_mode a57_hx8394f_mode = {
	.clock = 80076,
	.hdisplay = 720,
	.hsync_start = 720 + 148,
	.hsync_end = 720 + 148 + 10,
	.htotal = 720 + 148 + 10 + 140,
	.vdisplay = 1280,
	.vsync_start = 1280 + 15,
	.vsync_end = 1280 + 15 + 4,
	.vtotal = 1280 + 15 + 4 + 12,
	.width_mm = 65,
	.height_mm = 115,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int a57_hx8394f_get_modes(struct drm_panel *panel,
				   struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &a57_hx8394f_mode);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.bpc = 8;
	connector->display_info.width_mm = 65;
	connector->display_info.height_mm = 115;

	return 1;
}

static const struct drm_panel_funcs a57_hx8394f_funcs = {
	.prepare = a57_hx8394f_prepare,
	.unprepare = a57_hx8394f_unprepare,
	.enable = a57_hx8394f_enable,
	.disable = a57_hx8394f_disable,
	.get_modes = a57_hx8394f_get_modes,
};

static int a57_hx8394f_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	int ret;

	ret = mipi_dsi_dcs_set_display_brightness(dsi, backlight_get_brightness(bl));
	if (ret < 0)
		return ret;

	return 0;
}

static int a57_hx8394f_bl_get_brightness(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u16 brightness;
	int ret;

	ret = mipi_dsi_dcs_get_display_brightness(dsi, &brightness);
	if (ret < 0)
		return ret;

	return brightness & 0xff;
}

static const struct backlight_ops a57_hx8394f_bl_ops = {
	.update_status = a57_hx8394f_bl_update_status,
	.get_brightness = a57_hx8394f_bl_get_brightness,
};

static int a57_hx8394f_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct backlight_device *bl;
	struct oppo_panel *ctx;
	int ret;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 255,
		.max_brightness = 255,
	};

	ctx = devm_drm_panel_alloc(dev, struct oppo_panel, panel,
				   &a57_hx8394f_funcs, DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->dsi = dsi;
	mipi_dsi_set_drvdata(dsi, ctx);

	/*
	 * The vendor rails are optional: the A57 board node wires only the four
	 * GPIOs (reset / enable / bklight-en / ldo-1p8), the LCD bias comes from
	 * the PMI8950 LAB/IBB rails. devm_regulator_get_optional() returns
	 * ERR_PTR(-ENODEV) when the property is absent - that is NOT an error,
	 * it just means "no such rail on this board". Only a real failure
	 * (-EPROBE_DEFER, -EINVAL, ...) should fail probe; treating -ENODEV as
	 * fatal would leave the panel unregistered and the screen dark.
	 */
	ctx->vdd = devm_regulator_get_optional(dev, "vdd");
	if (IS_ERR(ctx->vdd)) {
		if (PTR_ERR(ctx->vdd) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(ctx->vdd),
					     "failed to get vdd\n");
		ctx->vdd = NULL;
	}

	ctx->vddio = devm_regulator_get_optional(dev, "vddio");
	if (IS_ERR(ctx->vddio)) {
		if (PTR_ERR(ctx->vddio) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(ctx->vddio),
					     "failed to get vddio\n");
		ctx->vddio = NULL;
	}

	ctx->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->reset))
		return dev_err_probe(dev, PTR_ERR(ctx->reset), "failed to get reset gpio\n");

	ctx->enable = devm_gpiod_get_optional(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->enable))
		return dev_err_probe(dev, PTR_ERR(ctx->enable), "failed to get enable gpio\n");

	ctx->bklight_en = devm_gpiod_get_optional(dev, "bklight-en", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->bklight_en))
		return dev_err_probe(dev, PTR_ERR(ctx->bklight_en),
				     "failed to get bklight-en gpio\n");

	ctx->ldo_1p8 = devm_gpiod_get_optional(dev, "ldo-1p8", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->ldo_1p8))
		return dev_err_probe(dev, PTR_ERR(ctx->ldo_1p8), "failed to get ldo-1p8 gpio\n");

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB888;
	/*
	 * Vendor: qcom,mdss-dsi-traffic-mode = "burst_mode", and both
	 * qcom,mdss-dsi-on-command-state and -off-command-state are "dsi_lp_mode".
	 * MIPI_DSI_MODE_LPM makes drm_mipi_dsi emit the init/off sequences with
	 * MIPI_DSI_MSG_USE_LPM, matching the vendor's lp_mode choice.
	 */
	dsi->mode_flags = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
			  MIPI_DSI_MODE_LPM;

	bl = devm_backlight_device_register(dev, dev_name(dev), dev, dsi,
					    &a57_hx8394f_bl_ops, &props);
	if (IS_ERR(bl))
		return dev_err_probe(dev, PTR_ERR(bl), "failed to register backlight\n");

	ctx->panel.backlight = bl;
	ctx->panel.prepare_prev_first = true;

	/*
	 * devm_drm_panel_add() instead of drm_panel_add(): it also registers a
	 * devres action (drm_panel_remove) that unlinks the panel, so a probe
	 * failure after this point cannot leave a dangling panel on the global
	 * list. Because devres owns the remove, we must NOT call
	 * drm_panel_remove() ourselves anywhere - that would drop the reference
	 * twice. Every other in-tree devm_drm_panel_add() user does the same.
	 *
	 * We also deliberately do not call drm_panel_unprepare() from remove():
	 * drm_panel.c warns about exactly that ("Your panel driver incorrectly
	 * calls drm_panel_unprepare() in its shutdown routine").
	 */
	ret = devm_drm_panel_add(dev, &ctx->panel);
	if (ret)
		return dev_err_probe(dev, ret, "failed to add panel\n");

	return mipi_dsi_attach(dsi);
}

static void a57_hx8394f_remove(struct mipi_dsi_device *dsi)
{
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "failed to detach from DSI host: %d\n", ret);

	/* 面板本体由 devm_drm_panel_add() 注册的 devres 动作负责 unlink，
	 * 这里不能再 drm_panel_remove()（会多 release 一次引用）。 */
}

static const struct of_device_id a57_hx8394f_of_match[] = {
	{ .compatible = "oppo,a57-hx8394f-video" },
	{ }
};
MODULE_DEVICE_TABLE(of, a57_hx8394f_of_match);

static struct mipi_dsi_driver a57_hx8394f_driver = {
	.probe = a57_hx8394f_probe,
	.remove = a57_hx8394f_remove,
	.driver = {
		.name = "panel-oppo-a57-hx8394f",
		.of_match_table = a57_hx8394f_of_match,
	},
};
module_mipi_dsi_driver(a57_hx8394f_driver);

MODULE_DESCRIPTION("OPPO A57 (BOE HX8394F) 720x1280 MIPI-DSI panel driver");
MODULE_LICENSE("GPL");
