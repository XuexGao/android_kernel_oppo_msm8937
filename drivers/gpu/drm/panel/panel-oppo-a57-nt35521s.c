// SPDX-License-Identifier: GPL-2.0
/*
 * BOE NT35521S 720x1280 video-mode panel, as fitted to the OPPO A57 (16061).
 *
 * Ported to the ACK 7.3 / mainline DRM panel model from the downstream OPPO
 * vendor tree used by the 4.19 and 4.9 branches of this repository:
 *   arch/arm64/boot/dts/qcom/oppo-msm8937/dsi-panel-oppo16061boe_nt35521s_720p_video.dtsi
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
 * Timing from the same vendor node: hfront 148, hback 138, hpulse 12,
 * vfront 14, vback 15, vpulse 1 @ 60 Hz -> 80015 kHz pixel clock.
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

static const u8 a57_nt35521s_on_0[] = {
	0xff, 0xaa, 0x55, 0x25, 0x01,
};
static const u8 a57_nt35521s_on_1[] = {
	0xfc, 0x08,
};
static const u8 a57_nt35521s_on_2[] = {
	0xfc, 0x00,
};
static const u8 a57_nt35521s_on_3[] = {
	0xff, 0xaa, 0x55, 0x25, 0x00,
};
static const u8 a57_nt35521s_on_4[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00,
};
static const u8 a57_nt35521s_on_5[] = {
	0xb1, 0x68, 0x27,
};
static const u8 a57_nt35521s_on_6[] = {
	0xb6, 0x0e,
};
static const u8 a57_nt35521s_on_7[] = {
	0xb8, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_8[] = {
	0xbb, 0x11, 0x11,
};
static const u8 a57_nt35521s_on_9[] = {
	0xbc, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_10[] = {
	0xc8, 0x80,
};
static const u8 a57_nt35521s_on_11[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01,
};
static const u8 a57_nt35521s_on_12[] = {
	0xb3, 0x19, 0x19,
};
static const u8 a57_nt35521s_on_13[] = {
	0xb4, 0x19, 0x19,
};
static const u8 a57_nt35521s_on_14[] = {
	0xb9, 0x25, 0x25,
};
static const u8 a57_nt35521s_on_15[] = {
	0xba, 0x25, 0x25,
};
static const u8 a57_nt35521s_on_16[] = {
	0xbc, 0x4e, 0x00,
};
static const u8 a57_nt35521s_on_17[] = {
	0xbd, 0x62, 0x00,
};
static const u8 a57_nt35521s_on_18[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x02,
};
static const u8 a57_nt35521s_on_19[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x06,
};
static const u8 a57_nt35521s_on_20[] = {
	0xb0, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_on_21[] = {
	0xb1, 0x02, 0x00,
};
static const u8 a57_nt35521s_on_22[] = {
	0xb2, 0x16, 0x18,
};
static const u8 a57_nt35521s_on_23[] = {
	0xb3, 0x10, 0x12,
};
static const u8 a57_nt35521s_on_24[] = {
	0xb4, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_25[] = {
	0xb5, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_26[] = {
	0xb6, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_27[] = {
	0xb7, 0x34, 0x2e,
};
static const u8 a57_nt35521s_on_28[] = {
	0xb8, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_on_29[] = {
	0xb9, 0x2d, 0x2d,
};
static const u8 a57_nt35521s_on_30[] = {
	0xba, 0x2d, 0x2d,
};
static const u8 a57_nt35521s_on_31[] = {
	0xbb, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_on_32[] = {
	0xbc, 0x2e, 0x34,
};
static const u8 a57_nt35521s_on_33[] = {
	0xbd, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_34[] = {
	0xbe, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_35[] = {
	0xbf, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_36[] = {
	0xc0, 0x13, 0x11,
};
static const u8 a57_nt35521s_on_37[] = {
	0xc1, 0x19, 0x17,
};
static const u8 a57_nt35521s_on_38[] = {
	0xc2, 0x01, 0x03,
};
static const u8 a57_nt35521s_on_39[] = {
	0xc3, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_on_40[] = {
	0xe5, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_41[] = {
	0xc4, 0x2e, 0x2d,
};
static const u8 a57_nt35521s_on_42[] = {
	0xc5, 0x01, 0x03,
};
static const u8 a57_nt35521s_on_43[] = {
	0xc6, 0x13, 0x11,
};
static const u8 a57_nt35521s_on_44[] = {
	0xc7, 0x19, 0x17,
};
static const u8 a57_nt35521s_on_45[] = {
	0xc8, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_46[] = {
	0xc9, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_47[] = {
	0xca, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_48[] = {
	0xcb, 0x34, 0x2e,
};
static const u8 a57_nt35521s_on_49[] = {
	0xcc, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_on_50[] = {
	0xcd, 0x2d, 0x2e,
};
static const u8 a57_nt35521s_on_51[] = {
	0xce, 0x2e, 0x2d,
};
static const u8 a57_nt35521s_on_52[] = {
	0xcf, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_on_53[] = {
	0xd0, 0x2e, 0x34,
};
static const u8 a57_nt35521s_on_54[] = {
	0xd1, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_55[] = {
	0xd2, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_56[] = {
	0xd3, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_57[] = {
	0xd4, 0x16, 0x18,
};
static const u8 a57_nt35521s_on_58[] = {
	0xd5, 0x10, 0x12,
};
static const u8 a57_nt35521s_on_59[] = {
	0xd6, 0x02, 0x00,
};
static const u8 a57_nt35521s_on_60[] = {
	0xd7, 0x2d, 0x2e,
};
static const u8 a57_nt35521s_on_61[] = {
	0xd8, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_62[] = {
	0xd9, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_63[] = {
	0xe6, 0x34, 0x34,
};
static const u8 a57_nt35521s_on_64[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x05,
};
static const u8 a57_nt35521s_on_65[] = {
	0xc0, 0x09,
};
static const u8 a57_nt35521s_on_66[] = {
	0xc1, 0x07,
};
static const u8 a57_nt35521s_on_67[] = {
	0xc8, 0x07, 0x20,
};
static const u8 a57_nt35521s_on_68[] = {
	0xc9, 0x03, 0x20,
};
static const u8 a57_nt35521s_on_69[] = {
	0xd1, 0x00, 0x04, 0xfd, 0x07, 0x00,
};
static const u8 a57_nt35521s_on_70[] = {
	0xd2, 0x00, 0x05, 0x05, 0x03, 0x00,
};
static const u8 a57_nt35521s_on_71[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x03,
};
static const u8 a57_nt35521s_on_72[] = {
	0xb0, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_73[] = {
	0xb1, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_74[] = {
	0xb2, 0x05, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_75[] = {
	0xb3, 0x05, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_76[] = {
	0xba, 0x53, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_77[] = {
	0xbb, 0x53, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_78[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x04,
};
static const u8 a57_nt35521s_on_79[] = {
	0xc3, 0x83,
};
static const u8 a57_nt35521s_on_80[] = {
	0xe5, 0x18,
};
static const u8 a57_nt35521s_on_81[] = {
	0xea, 0x00, 0x00, 0x20, 0x4c,
};
static const u8 a57_nt35521s_on_82[] = {
	0x51, 0xff,
};
static const u8 a57_nt35521s_on_83[] = {
	0x53, 0x24,
};
static const u8 a57_nt35521s_on_84[] = {
	0x55, 0x01,
};
static const u8 a57_nt35521s_on_85[] = {
	0x35, 0x00,
};
static const u8 a57_nt35521s_on_86[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00,
};
static const u8 a57_nt35521s_on_87[] = {
	0xd6, 0x22,
};
static const u8 a57_nt35521s_on_88[] = {
	0xd5, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_on_89[] = {
	0xec, 0x05,
};
static const u8 a57_nt35521s_on_90[] = {
	0xd9, 0x01, 0x01, 0x4d,
};
static const u8 a57_nt35521s_on_91[] = {
	0x11, 0x00,
};
static const u8 a57_nt35521s_on_92[] = {
	0x29, 0x00,
};

static const struct oppo_panel_cmd a57_nt35521s_on_cmds[] = {
	{ .data = a57_nt35521s_on_0, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_1, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_2, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_3, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_4, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_5, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_6, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_7, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_8, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_9, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_10, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_11, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_12, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_13, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_14, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_15, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_16, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_17, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_18, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_19, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_20, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_21, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_22, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_23, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_24, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_25, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_26, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_27, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_28, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_29, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_30, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_31, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_32, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_33, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_34, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_35, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_36, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_37, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_38, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_39, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_40, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_41, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_42, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_43, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_44, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_45, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_46, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_47, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_48, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_49, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_50, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_51, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_52, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_53, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_54, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_55, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_56, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_57, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_58, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_59, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_60, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_61, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_62, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_63, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_64, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_65, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_66, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_67, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_68, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_69, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_70, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_71, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_72, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_73, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_74, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_75, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_76, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_77, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_78, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_79, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_80, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_81, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_82, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_83, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_84, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_85, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_86, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_87, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_88, .len = 14, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_89, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_90, .len = 4, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_on_91, .len = 2, .delay_ms = 120, .dcs0 = true },
	{ .data = a57_nt35521s_on_92, .len = 2, .delay_ms = 10, .dcs0 = true },
};

static const u8 a57_nt35521s_off_0[] = {
	0x28, 0x00,
};
static const u8 a57_nt35521s_off_1[] = {
	0x10, 0x00,
};

static const struct oppo_panel_cmd a57_nt35521s_off_cmds[] = {
	{ .data = a57_nt35521s_off_0, .len = 2, .delay_ms = 50, .dcs0 = true },
	{ .data = a57_nt35521s_off_1, .len = 2, .delay_ms = 100, .dcs0 = true },
};

static int a57_nt35521s_send(struct oppo_panel *ctx,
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

static int a57_nt35521s_power_on(struct oppo_panel *ctx)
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

static void a57_nt35521s_power_off(struct oppo_panel *ctx)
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

static int a57_nt35521s_prepare(struct drm_panel *panel)
{
	struct oppo_panel *ctx = to_oppo_panel(panel);
	int ret;

	if (ctx->prepared)
		return 0;

	ret = a57_nt35521s_power_on(ctx);
	if (ret)
		return ret;

	ret = a57_nt35521s_send(ctx, a57_nt35521s_on_cmds,
				 ARRAY_SIZE(a57_nt35521s_on_cmds));
	if (ret)
		goto err_power_off;

	ctx->prepared = true;
	return 0;

err_power_off:
	a57_nt35521s_power_off(ctx);
	return ret;
}

static int a57_nt35521s_unprepare(struct drm_panel *panel)
{
	struct oppo_panel *ctx = to_oppo_panel(panel);
	int ret;

	if (!ctx->prepared)
		return 0;

	ret = a57_nt35521s_send(ctx, a57_nt35521s_off_cmds,
				 ARRAY_SIZE(a57_nt35521s_off_cmds));
	if (ret)
		dev_err(&ctx->dsi->dev, "failed to send off sequence: %d\n", ret);

	a57_nt35521s_power_off(ctx);
	ctx->prepared = false;

	return 0;
}

static int a57_nt35521s_enable(struct drm_panel *panel)
{
	return 0;
}

static int a57_nt35521s_disable(struct drm_panel *panel)
{
	return 0;
}

static const struct drm_display_mode a57_nt35521s_mode = {
	.clock = 80015,
	.hdisplay = 720,
	.hsync_start = 720 + 148,
	.hsync_end = 720 + 148 + 12,
	.htotal = 720 + 148 + 12 + 138,
	.vdisplay = 1280,
	.vsync_start = 1280 + 14,
	.vsync_end = 1280 + 14 + 1,
	.vtotal = 1280 + 14 + 1 + 15,
	.width_mm = 65,
	.height_mm = 115,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int a57_nt35521s_get_modes(struct drm_panel *panel,
				   struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &a57_nt35521s_mode);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.bpc = 8;
	connector->display_info.width_mm = 65;
	connector->display_info.height_mm = 115;

	return 1;
}

static const struct drm_panel_funcs a57_nt35521s_funcs = {
	.prepare = a57_nt35521s_prepare,
	.unprepare = a57_nt35521s_unprepare,
	.enable = a57_nt35521s_enable,
	.disable = a57_nt35521s_disable,
	.get_modes = a57_nt35521s_get_modes,
};

static int a57_nt35521s_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	int ret;

	ret = mipi_dsi_dcs_set_display_brightness(dsi, backlight_get_brightness(bl));
	if (ret < 0)
		return ret;

	return 0;
}

static int a57_nt35521s_bl_get_brightness(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	u16 brightness;
	int ret;

	ret = mipi_dsi_dcs_get_display_brightness(dsi, &brightness);
	if (ret < 0)
		return ret;

	return brightness & 0xff;
}

static const struct backlight_ops a57_nt35521s_bl_ops = {
	.update_status = a57_nt35521s_bl_update_status,
	.get_brightness = a57_nt35521s_bl_get_brightness,
};

static int a57_nt35521s_probe(struct mipi_dsi_device *dsi)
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
				   &a57_nt35521s_funcs, DRM_MODE_CONNECTOR_DSI);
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
					    &a57_nt35521s_bl_ops, &props);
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

static void a57_nt35521s_remove(struct mipi_dsi_device *dsi)
{
	int ret;

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "failed to detach from DSI host: %d\n", ret);

	/* 面板本体由 devm_drm_panel_add() 注册的 devres 动作负责 unlink，
	 * 这里不能再 drm_panel_remove()（会多 release 一次引用）。 */
}

static const struct of_device_id a57_nt35521s_of_match[] = {
	{ .compatible = "oppo,a57-nt35521s-video" },
	{ }
};
MODULE_DEVICE_TABLE(of, a57_nt35521s_of_match);

static struct mipi_dsi_driver a57_nt35521s_driver = {
	.probe = a57_nt35521s_probe,
	.remove = a57_nt35521s_remove,
	.driver = {
		.name = "panel-oppo-a57-nt35521s",
		.of_match_table = a57_nt35521s_of_match,
	},
};
module_mipi_dsi_driver(a57_nt35521s_driver);

MODULE_DESCRIPTION("OPPO A57 (BOE NT35521S) 720x1280 MIPI-DSI panel driver");
MODULE_LICENSE("GPL");
