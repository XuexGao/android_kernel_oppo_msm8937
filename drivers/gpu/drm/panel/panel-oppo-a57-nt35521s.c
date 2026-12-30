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

#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <linux/mutex.h>

/*
 * 4.19 同款 cont_splash 接管闸门：bootloader/lk2nd 交出内核时已完成
 * panel 上电、复位与初始化，cmdline 里的
 *     mdss_mdp.panel=1:dsi:0:<面板名>:...
 * 就是它的标记（4.19 用 module_param_string(panel, mdss_mdp_panel, ...)
 * + of_find_node_by_name() 运行时选面板）。此时拉 reset / 重发
 * on-command 会打断正在跑的 DSI video 流（实测表现为
 * dsi_cmds2buf_tx wait for video done timed out）。
 * 对应 4.19 mdss_dsi_panel_reset() 里
 *     if (!pinfo->cont_splash_enabled)
 * 的闸门；只在首次 prepare 生效，之后照常走完整流程。
 */
static bool cont_splash = true;
module_param(cont_splash, bool, 0444);
MODULE_PARM_DESC(cont_splash, "Adopt live bootloader panel state (mdss_mdp.panel cmdline)");


static bool a57_cmdline_panel_is(const char *needle)
{
	const char *p = strstr(saved_command_line, "mdss_mdp.panel=");
	size_t n = strlen(needle);
	const char *name, *end, *i;

	if (!p)
		return false;
	p += sizeof("mdss_mdp.panel=") - 1;
	if (strncmp(p, "1:dsi:0:", 8) != 0)
		return false;
	name = p + 8;
	end = strchr(name, ':');
	if (!end)
		end = name + strlen(name);
	for (i = name; i + n <= end; i++)
		if (strncmp(i, needle, n) == 0)
			return true;
	return false;
}


/*
 * Panel auto-selection: 4.19 mdss_mdp.panel=1:dsi:0:<panel> cmdline
 * picks the command table and timings at probe time (single driver,
 * multiple panels - the runtime analogue of 4.19's
 * of_find_node_by_name(mdss_node, panel_name)).
 */
struct a57_panel_variant {
	const char *match;
	/* optional second cmdline needle (e.g. lk2nd spells it with a dash) */
	const char *match2;
	const struct oppo_panel_cmd *on_cmds;
	int on_len;
	const struct oppo_panel_cmd *off_cmds;
	int off_len;
	const struct drm_display_mode *mode;
};

static bool a57_variant_cmdline_matches(const struct a57_panel_variant *v)
{
	if (a57_cmdline_panel_is(v->match))
		return true;
	return v->match2 && a57_cmdline_panel_is(v->match2);
}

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
	bool splash_adopt;
	bool splash_done;
	/* A5 式背光保护：面板断电后停止向 DSI 发亮度命令 */
	struct mutex bl_lock;
	bool bl_active;
	struct regulator *lab;
	struct regulator *ibb;
	const struct a57_panel_variant *variant;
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

/*
 * 驱动一根面板控制线到指定电平。描述符以 GPIOD_ASIS 申请，方向由这里
 * 第一次确定；gpiod_direction_output() 先设置输出电平再切方向，
 * 对尚未是输出的线也能生效（gpiod_set_value 会因 !IS_OUT 返回 -EPERM）。
 * 描述符可空（可选 GPIO 没在 DT 里给出）。
 */
static void a57_gpio_drive(struct oppo_panel *ctx, struct gpio_desc *desc,
			   int value)
{
	int ret;

	if (!desc)
		return;
	ret = gpiod_direction_output(desc, value);
	if (ret)
		dev_warn(&ctx->dsi->dev, "gpio drive %d failed: %d\n", value, ret);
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

	if (ctx->lab) {
		ret = regulator_enable(ctx->lab);
		if (ret)
			goto err_vddio_lab;
	}
	if (ctx->ibb) {
		ret = regulator_enable(ctx->ibb);
		if (ret)
			goto err_lab;
	}

	/*
	 * ENP (5 V) / ENN (backlight) / LDO 1.8 V, in the vendor order.
	 * 用 gpiod_direction_output() 而不是 gpiod_set_value_cansleep()：
	 * 接管 bootloader splash 时这三根线是以 GPIOD_ASIS 申请的（见 probe），
	 * 那时还不是 output，直接 set_value 会返回 -EPERM 且不生效；
	 * direction_output 会先设电平再切方向，对已是 output 的线也只是
	 * 重写一次相同电平，不会产生毛刺。
	 */
	a57_gpio_drive(ctx, ctx->ldo_1p8, 1);
	a57_gpio_drive(ctx, ctx->enable, 1);
	a57_gpio_drive(ctx, ctx->bklight_en, 1);
	usleep_range(5000, 6000);

	/*
	 * Vendor "qcom,mdss-dsi-reset-sequence = <1 5>, <0 5>, <1 5>":
	 * three levels with 5 ms in between, ending deasserted.
	 */
	a57_gpio_drive(ctx, ctx->reset, 1);
	msleep(5);
	a57_gpio_drive(ctx, ctx->reset, 0);
	msleep(5);
	a57_gpio_drive(ctx, ctx->reset, 1);
	msleep(5);

	return 0;

err_lab:
	if (ctx->lab)
		regulator_disable(ctx->lab);
err_vddio_lab:
	if (ctx->vddio)
		regulator_disable(ctx->vddio);
err_vdd:
	if (ctx->vdd)
		regulator_disable(ctx->vdd);
	return ret;
}

static void a57_nt35521s_power_off(struct oppo_panel *ctx)
{
	a57_gpio_drive(ctx, ctx->reset, 0);
	a57_gpio_drive(ctx, ctx->bklight_en, 0);
	a57_gpio_drive(ctx, ctx->enable, 0);
	a57_gpio_drive(ctx, ctx->ldo_1p8, 0);

	if (ctx->ibb)
		regulator_disable(ctx->ibb);
	if (ctx->lab)
		regulator_disable(ctx->lab);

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

	if (ctx->splash_adopt && !ctx->splash_done) {
		/* bootloader/lk2nd 已把面板点亮在刷 splash：跳过复位和
		 * 全部 on-command，让 DRM 直接接管 live 链路（4.19 同款）。
		 * 仅首次启动生效；此后的 prepare/off 走完整流程。
		 */
		/* keep LCD bias: bootloader already enabled it; hold a reference so
		 * regulator_late_cleanup does not kill it (ibb: disabling) */
		ret = 0;
		if (ctx->lab)
			ret = regulator_enable(ctx->lab);
		if (!ret && ctx->ibb)
			ret = regulator_enable(ctx->ibb);
		if (ret)
			dev_warn(&ctx->dsi->dev,
				 "bias enable failed: %d (adopting anyway)\n", ret);
		/*
		 * 这三根电源使能线是 bootloader 拉高的；probe 里以 GPIOD_ASIS
		 * 申请（没有动过电平/方向）。这里显式把它们设为 output-high，
		 * 既保证方向是输出，也不会把正在亮的屏断电。
		 */
		a57_gpio_drive(ctx, ctx->ldo_1p8, 1);
		a57_gpio_drive(ctx, ctx->enable, 1);
		a57_gpio_drive(ctx, ctx->bklight_en, 1);
		a57_gpio_drive(ctx, ctx->reset, 1);
		ctx->splash_done = true;
		ctx->bl_active = true;
		ctx->prepared = true;
		dev_info(&ctx->dsi->dev,
			 "adopting live bootloader panel (mdss_mdp.panel cmdline)\n");
		return 0;
	}

	ret = a57_nt35521s_power_on(ctx);
	if (ret)
		return ret;

	ret = a57_nt35521s_send(ctx, ctx->variant->on_cmds,
					ctx->variant->on_len);
	if (ret)
		goto err_power_off;

	ctx->bl_active = true;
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

	ret = a57_nt35521s_send(ctx, ctx->variant->off_cmds,
					ctx->variant->off_len);
	if (ret)
		dev_err(&ctx->dsi->dev, "failed to send off sequence: %d\n", ret);

	a57_nt35521s_power_off(ctx);
	ctx->bl_active = false;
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

/*
 * ---- BOE HX8394F (the other panel fitted to A57 units) ----
 * From 4.9 dsi-panel-oppo16061boe_hx8394f_720p_video.dtsi:
 * hfront 148, hback 140, hpulse 10, vfront 15, vback 12, vpulse 4
 * @ 60 Hz -> 80076 kHz pixel clock.
 */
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


/*
 * ---- BOE NT35521S-B8 720x1280 video-mode panel (this A57 unit is b8) ----
 * From 4.19 dsi-panel-oppo16061boe_nt35521s_b8_720p_video.dtsi:
 * hfront 174, hback 184, hpulse 12, vfront 14, vback 15, vpulse 1 @ 60 Hz
 * -> pixel clock 1090 * 1310 * 60 = 85674 kHz.
 * The b8 init sequence has 105 commands and differs from the non-b8 BOE
 * panel (93 commands) in 88 positions, so it needs its own tables.
 */
static const u8 a57_nt35521s_b8_on_0[] = {
	0xff, 0xaa, 0x55, 0x25, 0x01,
};
static const u8 a57_nt35521s_b8_on_1[] = {
	0xfc, 0x08,
};
static const u8 a57_nt35521s_b8_on_2[] = {
	0xfc, 0x00,
};
static const u8 a57_nt35521s_b8_on_3[] = {
	0xff, 0xaa, 0x55, 0x25, 0x00,
};
static const u8 a57_nt35521s_b8_on_4[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00,
};
static const u8 a57_nt35521s_b8_on_5[] = {
	0xd9, 0x01, 0x01, 0x4d,
};
static const u8 a57_nt35521s_b8_on_6[] = {
	0xec, 0x05,
};
static const u8 a57_nt35521s_b8_on_7[] = {
	0xb1, 0x68, 0x21,
};
static const u8 a57_nt35521s_b8_on_8[] = {
	0xb6, 0x0e,
};
static const u8 a57_nt35521s_b8_on_9[] = {
	0xb8, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_10[] = {
	0xbb, 0x11, 0x11,
};
static const u8 a57_nt35521s_b8_on_11[] = {
	0xbc, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_12[] = {
	0xc8, 0x83,
};
static const u8 a57_nt35521s_b8_on_13[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01,
};
static const u8 a57_nt35521s_b8_on_14[] = {
	0xb3, 0x19, 0x19,
};
static const u8 a57_nt35521s_b8_on_15[] = {
	0xb4, 0x19, 0x19,
};
static const u8 a57_nt35521s_b8_on_16[] = {
	0xb5, 0x03, 0x03,
};
static const u8 a57_nt35521s_b8_on_17[] = {
	0xb8, 0x05, 0x05,
};
static const u8 a57_nt35521s_b8_on_18[] = {
	0xb9, 0x15, 0x15,
};
static const u8 a57_nt35521s_b8_on_19[] = {
	0xba, 0x05, 0x05,
};
static const u8 a57_nt35521s_b8_on_20[] = {
	0xbc, 0x58, 0x00,
};
static const u8 a57_nt35521s_b8_on_21[] = {
	0xbd, 0x58, 0x00,
};
static const u8 a57_nt35521s_b8_on_22[] = {
	0xc0, 0x0c,
};
static const u8 a57_nt35521s_b8_on_23[] = {
	0xca, 0x00,
};
static const u8 a57_nt35521s_b8_on_24[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x02,
};
static const u8 a57_nt35521s_b8_on_25[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x06,
};
static const u8 a57_nt35521s_b8_on_26[] = {
	0xb0, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_b8_on_27[] = {
	0xb1, 0x02, 0x00,
};
static const u8 a57_nt35521s_b8_on_28[] = {
	0xb2, 0x16, 0x18,
};
static const u8 a57_nt35521s_b8_on_29[] = {
	0xb3, 0x10, 0x12,
};
static const u8 a57_nt35521s_b8_on_30[] = {
	0xb4, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_31[] = {
	0xb5, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_32[] = {
	0xb6, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_33[] = {
	0xb7, 0x34, 0x2e,
};
static const u8 a57_nt35521s_b8_on_34[] = {
	0xb8, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_b8_on_35[] = {
	0xb9, 0x2d, 0x2d,
};
static const u8 a57_nt35521s_b8_on_36[] = {
	0xba, 0x2d, 0x2d,
};
static const u8 a57_nt35521s_b8_on_37[] = {
	0xbb, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_b8_on_38[] = {
	0xbc, 0x2e, 0x34,
};
static const u8 a57_nt35521s_b8_on_39[] = {
	0xbd, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_40[] = {
	0xbe, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_41[] = {
	0xbf, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_42[] = {
	0xc0, 0x13, 0x11,
};
static const u8 a57_nt35521s_b8_on_43[] = {
	0xc1, 0x19, 0x17,
};
static const u8 a57_nt35521s_b8_on_44[] = {
	0xc2, 0x01, 0x03,
};
static const u8 a57_nt35521s_b8_on_45[] = {
	0xc3, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_b8_on_46[] = {
	0xe5, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_47[] = {
	0xc4, 0x2e, 0x2d,
};
static const u8 a57_nt35521s_b8_on_48[] = {
	0xc5, 0x01, 0x03,
};
static const u8 a57_nt35521s_b8_on_49[] = {
	0xc6, 0x13, 0x11,
};
static const u8 a57_nt35521s_b8_on_50[] = {
	0xc7, 0x19, 0x17,
};
static const u8 a57_nt35521s_b8_on_51[] = {
	0xc8, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_52[] = {
	0xc9, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_53[] = {
	0xca, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_54[] = {
	0xcb, 0x34, 0x2e,
};
static const u8 a57_nt35521s_b8_on_55[] = {
	0xcc, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_b8_on_56[] = {
	0xcd, 0x2d, 0x2e,
};
static const u8 a57_nt35521s_b8_on_57[] = {
	0xce, 0x2e, 0x2d,
};
static const u8 a57_nt35521s_b8_on_58[] = {
	0xcf, 0x2e, 0x2e,
};
static const u8 a57_nt35521s_b8_on_59[] = {
	0xd0, 0x2e, 0x34,
};
static const u8 a57_nt35521s_b8_on_60[] = {
	0xd1, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_61[] = {
	0xd2, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_62[] = {
	0xd3, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_63[] = {
	0xd4, 0x16, 0x18,
};
static const u8 a57_nt35521s_b8_on_64[] = {
	0xd5, 0x10, 0x12,
};
static const u8 a57_nt35521s_b8_on_65[] = {
	0xd6, 0x02, 0x00,
};
static const u8 a57_nt35521s_b8_on_66[] = {
	0xd7, 0x2d, 0x2e,
};
static const u8 a57_nt35521s_b8_on_67[] = {
	0xd8, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_68[] = {
	0xd9, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_69[] = {
	0xe6, 0x34, 0x34,
};
static const u8 a57_nt35521s_b8_on_70[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x05,
};
static const u8 a57_nt35521s_b8_on_71[] = {
	0xc0, 0x09,
};
static const u8 a57_nt35521s_b8_on_72[] = {
	0xc1, 0x07,
};
static const u8 a57_nt35521s_b8_on_73[] = {
	0xc8, 0x07, 0x20,
};
static const u8 a57_nt35521s_b8_on_74[] = {
	0xc9, 0x03, 0x20,
};
static const u8 a57_nt35521s_b8_on_75[] = {
	0xd1, 0x00, 0x04, 0xfd, 0x07, 0x00,
};
static const u8 a57_nt35521s_b8_on_76[] = {
	0xd2, 0x00, 0x05, 0x05, 0x03, 0x00,
};
static const u8 a57_nt35521s_b8_on_77[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x03,
};
static const u8 a57_nt35521s_b8_on_78[] = {
	0xb0, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_79[] = {
	0xb1, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_80[] = {
	0xb2, 0x05, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_81[] = {
	0xb3, 0x05, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_82[] = {
	0xba, 0x53, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_83[] = {
	0xbb, 0x53, 0x01, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_84[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x04,
};
static const u8 a57_nt35521s_b8_on_85[] = {
	0xc3, 0x83,
};
static const u8 a57_nt35521s_b8_on_86[] = {
	0xe5, 0x18,
};
static const u8 a57_nt35521s_b8_on_87[] = {
	0xea, 0x00, 0x01, 0x00, 0x4c,
};
static const u8 a57_nt35521s_b8_on_88[] = {
	0x53, 0x24,
};
static const u8 a57_nt35521s_b8_on_89[] = {
	0x55, 0x01,
};
static const u8 a57_nt35521s_b8_on_90[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x00,
};
static const u8 a57_nt35521s_b8_on_91[] = {
	0xd6, 0x22,
};
static const u8 a57_nt35521s_b8_on_92[] = {
	0xd5, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const u8 a57_nt35521s_b8_on_93[] = {
	0xd9, 0x01, 0x01, 0x4d,
};
static const u8 a57_nt35521s_b8_on_94[] = {
	0x51, 0xff,
};
static const u8 a57_nt35521s_b8_on_95[] = {
	0x55, 0x01,
};
static const u8 a57_nt35521s_b8_on_96[] = {
	0x53, 0x2c,
};
static const u8 a57_nt35521s_b8_on_97[] = {
	0x35, 0x00,
};
static const u8 a57_nt35521s_b8_on_98[] = {
	0x11, 0x00,
};
static const u8 a57_nt35521s_b8_on_99[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01,
};
static const u8 a57_nt35521s_b8_on_100[] = {
	0xb9, 0x35, 0x35,
};
static const u8 a57_nt35521s_b8_on_101[] = {
	0xba, 0x25, 0x25,
};
static const u8 a57_nt35521s_b8_on_102[] = {
	0xf0, 0x55, 0xaa, 0x52, 0x08, 0x04,
};
static const u8 a57_nt35521s_b8_on_103[] = {
	0xea, 0x00, 0x00, 0x00, 0x4c,
};
static const u8 a57_nt35521s_b8_on_104[] = {
	0x29, 0x00,
};

static const struct oppo_panel_cmd a57_nt35521s_b8_on_cmds[] = {
	{ .data = a57_nt35521s_b8_on_0, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_1, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_2, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_3, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_4, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_5, .len = 4, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_6, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_7, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_8, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_9, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_10, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_11, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_12, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_13, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_14, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_15, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_16, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_17, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_18, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_19, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_20, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_21, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_22, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_23, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_24, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_25, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_26, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_27, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_28, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_29, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_30, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_31, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_32, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_33, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_34, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_35, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_36, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_37, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_38, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_39, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_40, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_41, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_42, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_43, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_44, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_45, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_46, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_47, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_48, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_49, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_50, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_51, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_52, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_53, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_54, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_55, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_56, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_57, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_58, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_59, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_60, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_61, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_62, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_63, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_64, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_65, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_66, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_67, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_68, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_69, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_70, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_71, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_72, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_73, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_74, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_75, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_76, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_77, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_78, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_79, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_80, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_81, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_82, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_83, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_84, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_85, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_86, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_87, .len = 5, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_88, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_89, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_90, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_91, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_92, .len = 14, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_93, .len = 4, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_94, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_95, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_96, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_97, .len = 2, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_98, .len = 2, .delay_ms = 120, .dcs0 = true },
	{ .data = a57_nt35521s_b8_on_99, .len = 6, .delay_ms = 10, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_100, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_101, .len = 3, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_102, .len = 6, .delay_ms = 0, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_103, .len = 5, .delay_ms = 10, .dcs0 = false },
	{ .data = a57_nt35521s_b8_on_104, .len = 2, .delay_ms = 10, .dcs0 = true },
};

static const u8 a57_nt35521s_b8_off_0[] = {
	0x28, 0x00,
};
static const u8 a57_nt35521s_b8_off_1[] = {
	0x10, 0x00,
};

static const struct oppo_panel_cmd a57_nt35521s_b8_off_cmds[] = {
	{ .data = a57_nt35521s_b8_off_0, .len = 2, .delay_ms = 50, .dcs0 = true },
	{ .data = a57_nt35521s_b8_off_1, .len = 2, .delay_ms = 100, .dcs0 = true },
};

static const struct drm_display_mode a57_nt35521s_b8_mode = {
	.clock = 85674,
	.hdisplay = 720,
	.hsync_start = 720 + 174,
	.hsync_end = 720 + 174 + 12,
	.htotal = 720 + 174 + 12 + 184,
	.vdisplay = 1280,
	.vsync_start = 1280 + 14,
	.vsync_end = 1280 + 14 + 1,
	.vtotal = 1280 + 14 + 1 + 15,
	.width_mm = 65,
	.height_mm = 115,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static const struct a57_panel_variant a57_panel_variants[] = {
	{
		/*
		 * BOE NT35521S-B8 first: the vendor name is
		 * oppo16061boe_nt35521s_b8_720p_video (underscore) while
		 * lk2nd spells the cmdline panel name nt35521s-b8 (dash).
		 * Its init stream (105 cmds) and timings differ from the
		 * non-b8 BOE NT35521S, and "nt35521s" is a substring of both
		 * names, so b8 must be tried before the generic one.
		 */
		.match = "nt35521s_b8",
		.match2 = "nt35521s-b8",
		.on_cmds = a57_nt35521s_b8_on_cmds,
		.on_len = ARRAY_SIZE(a57_nt35521s_b8_on_cmds),
		.off_cmds = a57_nt35521s_b8_off_cmds,
		.off_len = ARRAY_SIZE(a57_nt35521s_b8_off_cmds),
		.mode = &a57_nt35521s_b8_mode,
	},
	{
		.match = "nt35521s",
		.on_cmds = a57_nt35521s_on_cmds,
		.on_len = ARRAY_SIZE(a57_nt35521s_on_cmds),
		.off_cmds = a57_nt35521s_off_cmds,
		.off_len = ARRAY_SIZE(a57_nt35521s_off_cmds),
		.mode = &a57_nt35521s_mode,
	},
	{
		.match = "hx8394f",
		.on_cmds = a57_hx8394f_on_cmds,
		.on_len = ARRAY_SIZE(a57_hx8394f_on_cmds),
		.off_cmds = a57_hx8394f_off_cmds,
		.off_len = ARRAY_SIZE(a57_hx8394f_off_cmds),
		.mode = &a57_hx8394f_mode,
	},
};

static const struct a57_panel_variant *a57_pick_variant(struct device *dev)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(a57_panel_variants); i++)
		if (a57_variant_cmdline_matches(&a57_panel_variants[i]))
			return &a57_panel_variants[i];

	/*
	 * No panel named in cmdline: keep the previous behaviour and use the
	 * generic non-b8 NT35521S tables. The b8 entry must stay first in the
	 * array (it is the only way to disambiguate its name from the generic
	 * "nt35521s" substring), so do not use index 0 here.
	 */
	for (i = 0; i < ARRAY_SIZE(a57_panel_variants); i++)
		if (!strcmp(a57_panel_variants[i].match, "nt35521s")) {
			dev_warn(dev,
				 "panel not named in cmdline mdss_mdp.panel; using %s\n",
				 a57_panel_variants[i].match);
			return &a57_panel_variants[i];
		}

	dev_warn(dev, "panel not named in cmdline mdss_mdp.panel; using %s\n",
		 a57_panel_variants[0].match);
	return &a57_panel_variants[0];
}

static int a57_nt35521s_get_modes(struct drm_panel *panel,
				   struct drm_connector *connector)
{
	struct oppo_panel *ctx = to_oppo_panel(panel);
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, ctx->variant->mode);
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
	struct oppo_panel *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	/* 面板未准备好（断电/未接管）时不得向 DSI 发亮度命令 */
	mutex_lock(&ctx->bl_lock);
	if (ctx->bl_active)
		ret = mipi_dsi_dcs_set_display_brightness(
				dsi, backlight_get_brightness(bl));
	else
		ret = 0;
	mutex_unlock(&ctx->bl_lock);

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

	/*
	 * 四根面板控制线一律以 GPIOD_ASIS 申请：probe 阶段不改变
	 * bootloader 留下的方向与电平。以前 enable/bklight-en/ldo-1p8
	 * 用 GPIOD_OUT_LOW 申请，会在 probe 时把 bootloader 已经拉高的
	 * 5V ENP / -5V ENN / LDO 1.8V 直接拉低 —— splash 当场熄灭，
	 * 而 splash_adopt 路径又跳过 power_on()，屏幕再也回不来。
	 * 真正需要时由 power_on()/power_off()/adopt 分支显式驱动。
	 */
	ctx->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(ctx->reset))
		return dev_err_probe(dev, PTR_ERR(ctx->reset), "failed to get reset gpio\n");

	ctx->enable = devm_gpiod_get_optional(dev, "enable", GPIOD_ASIS);
	if (IS_ERR(ctx->enable))
		return dev_err_probe(dev, PTR_ERR(ctx->enable), "failed to get enable gpio\n");

	ctx->bklight_en = devm_gpiod_get_optional(dev, "bklight-en", GPIOD_ASIS);
	if (IS_ERR(ctx->bklight_en))
		return dev_err_probe(dev, PTR_ERR(ctx->bklight_en),
				     "failed to get bklight-en gpio\n");

	ctx->ldo_1p8 = devm_gpiod_get_optional(dev, "ldo-1p8", GPIOD_ASIS);
	if (IS_ERR(ctx->ldo_1p8))
		return dev_err_probe(dev, PTR_ERR(ctx->ldo_1p8), "failed to get ldo-1p8 gpio\n");

	ctx->variant = a57_pick_variant(dev);
	dev_info(dev, "panel variant: %s\n", ctx->variant->match);
	ctx->splash_adopt = cont_splash && a57_variant_cmdline_matches(ctx->variant);
	if (ctx->splash_adopt)
		dev_info(dev, "cmdline marks live bootloader splash; will adopt\n");
	mutex_init(&ctx->bl_lock);

	ctx->lab = devm_regulator_get_optional(dev, "lab");
	if (IS_ERR(ctx->lab)) {
		if (PTR_ERR(ctx->lab) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(ctx->lab), "failed to get lab\n");
		ctx->lab = NULL;
	}
	ctx->ibb = devm_regulator_get_optional(dev, "ibb");
	if (IS_ERR(ctx->ibb)) {
		if (PTR_ERR(ctx->ibb) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(ctx->ibb), "failed to get ibb\n");
		ctx->ibb = NULL;
	}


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

	/*
	 * fbcon 阶段没有用户态点背光：让 DRM enable 时通过 DT 引用
	 * （a57_backlight -> led-backlight -> LM3697）自动 backlight_enable。
	 * 面板自己的 DCS bl 仍注册，仅作为 DT 无引用时的兜底。
	 */
	ctx->panel.backlight = devm_of_find_backlight(dev);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "failed to find DT backlight\n");
	if (!ctx->panel.backlight)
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
