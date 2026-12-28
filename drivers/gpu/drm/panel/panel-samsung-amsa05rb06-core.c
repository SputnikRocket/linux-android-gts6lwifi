// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung AMSA05RB06 10.5" 2560x1600 AMOLED panel with an Anapass ANA38401
 * display driver IC, as found in the Samsung Galaxy Tab S6 (SM-T860).
 *
 * The panel runs in command mode over two DSI links, each carrying one
 * 1280x1600 half. Commands go to the DDI over the first link only.
 *
 * Power sequence, register writes and timings follow Samsung's SM-T860
 * kernel (ss_dsi_panel_ANA38401_AMSA05RB06 and its panel dtsi).
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/ktime.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_graph.h>
#include <linux/ratelimit.h>
#include <linux/regulator/consumer.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#include <video/mipi_display.h>

#include <drm/drm_atomic_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_drv.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

#include "panel-samsung-amsa05rb06-dimming.h"

/* ANA38401 registers */
#define ANA38401_GPARA		0xb0	/* offset for the next 0xb2 write */
#define ANA38401_GPARA_DATA	0xb2
#define ANA38401_GAMMA		0x83	/* brightness condition (gamma offsets) */
#define ANA38401_AOR		0x90	/* AMOLED off ratio */

/* Global parameter offsets (in the 0xb2 bank) */
#define ANA38401_GP_UPDATE	0x35	/* write 0x01 to latch new settings */
#define ANA38401_GP_ACL		0x36
#define ANA38401_GP_ACL_START	0x49
#define ANA38401_GP_ACL_FRAMES	0x4d
#define ANA38401_GP_ELVSS	0x67
#define ANA38401_GP_ELVSS_SET	0x70	/* set for HBM on, and back for off */
#define ANA38401_GP_TSP_SYNC	0x7f
#define ANA38401_GP_GAMMA_IDX	0xbc

/*
 * Samsung's automatic current limit (ACL): when the average of the last
 * frames is above 60% of a white screen, the panel is dimmed gradually, by
 * at most the percentage set. Stock has it on, at 15%, and at 8% in the high
 * brightness mode.
 */
#define ANA38401_ACL_15_PERCENT		0x12
#define ANA38401_ACL_8_PERCENT		0x11
#define ANA38401_ACL_START_60_PERCENT	0x99
#define ANA38401_ACL_32_FRAMES		0x05

/* Samsung's "TSP_HTE, TSP_VTE Setting" */
#define ANA38401_TSP_SYNC_ON	0x15

/*
 * The backlight device has Samsung's platform levels, each set as
 * Samsung's driver sets it: 0 to 255 from 2 nits (0, the dimmest the panel
 * goes, not off) to 360 (ana38401_platform_levels), and on to 355 for the
 * panel's high brightness mode, in 8 steps from 378 to 500 nits from level
 * 268 (ana38401_hbm_levels). Stock's framework starts at level 125, 162
 * nits, and goes above 255 only in bright light.
 *
 * Until the system sets a level, the panel takes the top of the normal
 * range, 255: 360 nits, the brightest gamma short of the high brightness
 * mode, from its first power-on in the kernel.
 *
 * With the sunlight boost on (the panel device's sunlight_boost attribute),
 * the top of the normal range, where userspace stays outside bright light,
 * goes on to the high brightness mode's top, 500 nits, as a manual setting
 * for the outdoors.
 */
#define AMSA05RB06_BL_MAX	ANA38401_HBM_PLATFORM_MAX
#define AMSA05RB06_BL_DEFAULT	255
#define AMSA05RB06_BL_NORMAL_MAX	255

/*
 * Until the panel's calibration has been read (or if it can't be), the
 * brightness is set with the AMOLED off ratio alone, at the gamma the
 * panel is calibrated for at 360 nits. The AOR counts in units of 4 lines,
 * and Samsung's interpolation counts the frame as its 1600 lines and 16
 * lines of porches, so the emission duty is (404 - AOR) / 404. Samsung's
 * own tables use AOR 0x00e at 360 nits and at most 0x18d (2 nits); stay
 * within that.
 */
#define AMSA05RB06_AOR_FRAME	404
#define AMSA05RB06_AOR_MIN	0x00e
#define AMSA05RB06_AOR_MAX	0x18d
#define AMSA05RB06_MAX_NITS	360

/*
 * The gamma register: per colour, V11, V23, V35, V51, V87, V151, V203,
 * V255[7:0], V3, V255[8], VT. The panel's factory calibration (MTP) has
 * the same layout.
 */
#define ANA38401_GAMMA_LEN	ANA38401_DIMMING_GAMMA_LEN
#define ANA38401_MTP		0xd8	/* at offset 0x5a */
#define ANA38401_MTP_OFFSET	0x5a

/*
 * For the high brightness mode: its gamma (with the same layout), and the
 * ELVSS settings for it on and off
 */
#define ANA38401_HBM_GAMMA		0xd4
#define ANA38401_HBM_GAMMA_OFFSET	0x5b
#define ANA38401_HBM_ELVSS		0xd8
#define ANA38401_HBM_ELVSS_OFFSET	0x81
#define ANA38401_ELVSS			0xd2
#define ANA38401_ELVSS_OFFSET		0x70

/* The white point measured in the factory: CIE x and y, in 1/10000 */
#define ANA38401_COORD			0xd8
#define ANA38401_COORD_OFFSET		0x7b

/*
 * Samsung's init commands carry this placeholder gamma, which its driver
 * replaces right after with one from the panel's calibration (with the
 * gamma offset index at 4, the DDI does not add the calibration itself).
 * With the placeholder, this panel shows its dark greys far too dark, so
 * it is only used until the calibration has been read.
 *
 * On top of it, Samsung's smart dimming: each of its 65 brightness levels
 * has a gamma computed from the calibration (for gamma 2.15 below 360
 * nits, with corrections for each level), and its own AOR and ELVSS.
 * Without it, the 360-nit gamma dimmed with the AOR alone turns the greys
 * red at mid brightness and black at the bottom.
 */
static const u8 ana38401_gamma_nominal[ANA38401_GAMMA_LEN] = {
	0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x80, 0x80, 0x00,
	0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x80, 0x80, 0x00,
	0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x80, 0x80, 0x00,
};

/* What is left to do after Display On, from a work item: amsa05rb06_calib_work() */
#define AMSA05RB06_CALIB_DELAY_MS	1000

/*
 * The boot has two power-ons, the console's and Android's. Don't read the
 * calibration after later ones, see there.
 */
#define AMSA05RB06_CALIB_TRIES		2

/* Display On must not be sent earlier than this after reset (TCON_RDY) */
#define AMSA05RB06_DISPLAY_ON_DELAY_MS	220

/*
 * ... nor before the host has sent the first frame, which it starts right
 * after enabling the panel: allow three frames
 */
#define AMSA05RB06_FIRST_FRAME_MS	50

/*
 * Once powered off, the panel stays off this long. The touchscreen
 * controller senses through the panel: after a power cycle of the panel of
 * 0.4 s or less, as when Android starts its display, it senses nothing;
 * after 0.75 s or more, as after a screen off and on, it does again.
 */
#define AMSA05RB06_MIN_OFF_MS		1000

/* Restarts of the panel after an error, at most 3 in a minute */
#define AMSA05RB06_RESTART_INTERVAL	(60 * HZ)
#define AMSA05RB06_RESTART_BURST	3

/*
 * The DDI's colour engine (Samsung's mDNIe), with Samsung's modes. auto is
 * Samsung's default ("Vivid"): the panel's native wide gamut, which shows
 * sRGB content too saturated, and on this tablet the same as the DDI's
 * own state after reset. natural maps it to sRGB, but also moves the white
 * point to a warmer one, so it looks tinted. natural_cool is natural's sRGB
 * gamut with the panel's own white point, as in auto; on the tablet it looks
 * darker than auto rather than less saturated. srgb, the default, is the
 * default mode of the stock display calibration instead (Qualcomm's QDCM, in
 * the stock vendor partition), which maps sRGB onto the panel's gamut without
 * darkening the primaries as much, and leaves white and the greys alone.
 *
 * As in Samsung's driver, each mode's white is then corrected for this
 * panel, from the white point measured in the factory (ana38401_white).
 *
 * The panel device's screen_mode attribute changes it at run time, as
 * userspace's colour modes do.
 */
static char *screen_mode = "srgb";
module_param(screen_mode, charp, 0444);
MODULE_PARM_DESC(screen_mode,
		 "Colour mode at boot: srgb (the stock calibration's sRGB mode; default); Samsung's for the UI, auto (Samsung's default, \"Vivid\"), natural (sRGB), standard, dynamic, movie; natural_cool (natural's gamut, the panel's white); or off (the DDI's own state after reset)");

/* The colour mode "off": none written, the DDI's own state after reset */
#define AMSA05RB06_SCREEN_MODE_OFF	-1

struct amsa05rb06 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi[2];
	struct regulator_bulk_data *supplies;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *tcon_rdy_gpio;
	struct gpio_desc *err_fg_gpio;
	struct delayed_work display_on_work;
	struct delayed_work calib_work;
	/* Raised by ERR_FG, on from Display On until Display Off */
	int err_irq;
	bool err_irq_on;
	struct work_struct restart_work;
	struct ratelimit_state restart_limit;
	/* From get_modes(), for the restart to find the CRTC */
	struct drm_connector *connector;
	/* Command sequences (0xb0 offset, then a write or read) stay whole */
	struct mutex cmd_lock;
	/* The gamma for 360 nits, from the calibration */
	u8 gamma[ANA38401_GAMMA_LEN];
	bool gamma_calibrated;
	unsigned int calib_tries;
	/* ... and for each brightness level (ana38401_levels) */
	u8 level_gamma[ANA38401_DIMMING_LEVELS][ANA38401_GAMMA_LEN];
	bool level_gamma_ok;
	/* ... for each HBM level, and the ELVSS settings for HBM on and off */
	u8 hbm_gamma[ANA38401_HBM_LEVELS][ANA38401_GAMMA_LEN];
	u8 hbm_elvss_on;
	u8 hbm_elvss_off;
	bool hbm_ok;
	/* The DDI is in HBM: the ELVSS setting must go back when leaving it */
	bool hbm_on;
	ktime_t reset_released;
	ktime_t powered_off;
	bool prepared;
	/* The supplies are taken: from probe, or prepare, until unprepare */
	bool powered;
	/* Still as the bootloader left it, until the first prepare */
	bool from_bootloader;
	/* The correction of white (ana38401_white), or -1 until it is known */
	int white;
	/* The colour mode: an ana38401_mdnie_modes index, or ..._OFF */
	int screen_mode;
	bool sunlight_boost;
};

static const struct regulator_bulk_data amsa05rb06_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vdd" },
};

static inline struct amsa05rb06 *to_amsa05rb06(struct drm_panel *panel)
{
	return container_of(panel, struct amsa05rb06, panel);
}

/*
 * mipi_dsi_dcs_write_buffer() sends a two byte write as a DCS short write.
 * The DDI takes global parameter data (0xb2) as a DCS long write only:
 * Samsung's command tables send "b0 <offset>" short and "b2 <value>" long,
 * every time. Send it the same way.
 */
static void ana38401_dcs_write_long(struct mipi_dsi_multi_context *dsi_ctx,
				    const u8 *data, size_t len)
{
	struct mipi_dsi_device *dsi = dsi_ctx->dsi;
	struct mipi_dsi_msg msg = {
		.channel = dsi->channel,
		.type = MIPI_DSI_DCS_LONG_WRITE,
		.tx_buf = data,
		.tx_len = len,
	};
	ssize_t ret;

	if (dsi_ctx->accum_err)
		return;

	if (dsi->mode_flags & MIPI_DSI_MODE_LPM)
		msg.flags |= MIPI_DSI_MSG_USE_LPM;

	ret = dsi->host->ops->transfer(dsi->host, &msg);
	if (ret < 0) {
		dev_err(&dsi->dev, "sending dcs data %*ph failed: %zd\n",
			(int)len, data, ret);
		dsi_ctx->accum_err = ret;
	}
}

static void ana38401_gpara_write(struct mipi_dsi_multi_context *dsi_ctx,
				 u8 offset, u8 value)
{
	const u8 sel[] = { ANA38401_GPARA, offset };
	const u8 data[] = { ANA38401_GPARA_DATA, value };

	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, sel, sizeof(sel));
	ana38401_dcs_write_long(dsi_ctx, data, sizeof(data));
}

/* The AOR for a luminance at the 360 nit gamma */
static u16 amsa05rb06_nits_to_aor(unsigned int nits)
{
	unsigned int aor;

	aor = AMSA05RB06_AOR_FRAME -
	      DIV_ROUND_CLOSEST(nits * (AMSA05RB06_AOR_FRAME - AMSA05RB06_AOR_MIN),
				AMSA05RB06_MAX_NITS);

	return clamp(aor, AMSA05RB06_AOR_MIN, AMSA05RB06_AOR_MAX);
}

static void amsa05rb06_write_aor(struct mipi_dsi_multi_context *dsi_ctx,
				 u16 aor)
{
	const u8 cmd[] = { ANA38401_AOR, aor >> 8, 0x00, aor & 0xff };

	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, cmd, sizeof(cmd));
}

static void amsa05rb06_reset(struct amsa05rb06 *ctx)
{
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	msleep(70);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	ctx->reset_released = ktime_get();
}

/* The DDI raises TCON_RDY once out of reset; carry on if it never does */
static void amsa05rb06_wait_tcon_ready(struct amsa05rb06 *ctx)
{
	struct device *dev = &ctx->dsi[0]->dev;
	int ret, val;

	if (!ctx->tcon_rdy_gpio)
		return;

	ret = read_poll_timeout(gpiod_get_value_cansleep, val, val != 0,
				1000, 200000, false, ctx->tcon_rdy_gpio);
	if (ret)
		dev_warn(dev, "TCON_RDY did not go high, continuing\n");
	else
		dev_dbg(dev, "TCON_RDY high %lld ms after reset\n",
			ktime_ms_delta(ktime_get(), ctx->reset_released));
}

/*
 * Samsung's mDNIe tables for the UI, from its SM-T860 kernel
 * (ss_dsi_mdnie_ANA38401_AMSA05RB06.h, Copyright (C) 2017 Samsung
 * Electronics, GPL-2.0). Each is two 0xb9 writes: the gamut mapping
 * (SCR) at global parameter offset 0xa8, then the enable bits, curves
 * and the rest at offset 0x42.
 */
static const u8 ana38401_mdnie_dynamic_1[] = {
	0xb9, 0x20, 0x67, 0xa9, 0x37, 0x29, 0x19, 0x47, 0x00, 0x25, 0x3d, 0x00,
	0x31, 0xf4, 0x00, 0x51, 0xec, 0x00, 0x1c, 0xd8, 0xff, 0x60, 0x82, 0xff,
	0xff, 0x00, 0xff, 0x00, 0xff, 0xff, 0xf4, 0xff, 0x66, 0xdf, 0xfc, 0x00,
	0xf3, 0x00, 0xf2, 0x54, 0x00, 0xff, 0xf4, 0x00, 0xf5, 0x2f, 0xf1, 0x32,
	0x00, 0xea, 0xff, 0x00, 0xfc, 0x00, 0xf6, 0x00,
};

static const u8 ana38401_mdnie_dynamic_2[] = {
	0xb9, 0x01, 0x00, 0x3c, 0x98, 0x24, 0x00, 0xb3, 0x01, 0x0e, 0x01, 0x00,
	0x66, 0x17, 0x03, 0x96, 0x07, 0xff, 0x00, 0x10, 0x02, 0x00, 0x02, 0x00,
	0x14, 0x00, 0x0a, 0x00, 0x32, 0x01, 0xf4, 0x0b, 0x8a, 0x20, 0x2d, 0x6e,
	0x99, 0x1b, 0x17, 0x14, 0x1e, 0x02, 0x5f, 0x02, 0xc8, 0x03, 0x33, 0x02,
	0x22, 0x10, 0x10, 0x07, 0x07, 0x01, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0xff,
};

static const u8 ana38401_mdnie_standard_1[] = {
	0xb9, 0x20, 0x67, 0xa9, 0x17, 0x29, 0x19, 0x27, 0x00, 0x59, 0x0b, 0x00,
	0x31, 0xf4, 0x00, 0x51, 0xec, 0x00, 0x34, 0x83, 0xff, 0x50, 0x60, 0xff,
	0xff, 0x00, 0xff, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0xee, 0xec, 0x28,
	0xe6, 0x2e, 0xfd, 0x00, 0x4a, 0xda, 0xe9, 0x10, 0xee, 0x2c, 0xea, 0x30,
	0x44, 0xd4, 0xff, 0x00, 0xf7, 0x00, 0xef, 0x00,
};

static const u8 ana38401_mdnie_standard_2[] = {
	0xb9, 0x01, 0x00, 0x3c, 0x98, 0x24, 0x00, 0xb3, 0x01, 0x0e, 0x01, 0x00,
	0x66, 0x17, 0x03, 0x96, 0x00, 0xff, 0x00, 0x00, 0x07, 0xff, 0x07, 0xff,
	0x14, 0x00, 0x0a, 0x00, 0x32, 0x01, 0xf4, 0x0b, 0x8a, 0x20, 0x2d, 0x6e,
	0x99, 0x1b, 0x17, 0x14, 0x1e, 0x02, 0x5f, 0x02, 0xc8, 0x03, 0x33, 0x02,
	0x22, 0x10, 0x10, 0x07, 0x07, 0x01, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x09,
	0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0xff,
};

static const u8 ana38401_mdnie_natural_1[] = {
	0xb9, 0x20, 0x67, 0xa9, 0x17, 0x29, 0x19, 0x27, 0x00, 0x59, 0x0b, 0x00,
	0x31, 0xf4, 0x00, 0x51, 0xec, 0x00, 0x34, 0x83, 0xff, 0x50, 0x60, 0xff,
	0xff, 0x00, 0xff, 0x00, 0xff, 0xff, 0xff, 0xff, 0x8c, 0xc2, 0xe8, 0x1c,
	0xe2, 0x24, 0xd8, 0x88, 0x3f, 0xda, 0xda, 0x46, 0xe4, 0x26, 0xde, 0x2e,
	0x4a, 0xc8, 0xff, 0x00, 0xf7, 0x00, 0xef, 0x00,
};

static const u8 ana38401_mdnie_natural_2[] = {
	0xb9, 0x01, 0x00, 0x3c, 0x98, 0x24, 0x00, 0xb3, 0x01, 0x0e, 0x01, 0x00,
	0x66, 0x17, 0x03, 0x96, 0x00, 0xff, 0x00, 0x00, 0x07, 0xff, 0x07, 0xff,
	0x14, 0x00, 0x0a, 0x00, 0x32, 0x01, 0xf4, 0x0b, 0x8a, 0x20, 0x2d, 0x6e,
	0x99, 0x1b, 0x17, 0x14, 0x1e, 0x02, 0x5f, 0x02, 0xc8, 0x03, 0x33, 0x02,
	0x22, 0x10, 0x10, 0x07, 0x07, 0x01, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x09,
	0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0xff,
};

static const u8 ana38401_mdnie_movie_1[] = {
	0xb9, 0x00, 0x67, 0xa9, 0x0c, 0x0c, 0x0c, 0x0c, 0x00, 0xaa, 0xab, 0x00,
	0xaa, 0xab, 0x00, 0xaa, 0xab, 0x00, 0xaa, 0xab, 0xd5, 0x2c, 0x2a, 0xff,
	0xf5, 0x63, 0xfe, 0x4a, 0xff, 0xff, 0xf9, 0xf8, 0x00, 0xff, 0xff, 0x00,
	0xff, 0x00, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00,
	0x00, 0xff, 0xff, 0x00, 0xf9, 0x00, 0xe9, 0x00,
};

static const u8 ana38401_mdnie_movie_2[] = {
	0xb9, 0x01, 0x00, 0x00, 0x98, 0x24, 0x00, 0xb3, 0x01, 0x0e, 0x01, 0x00,
	0x66, 0x17, 0x03, 0x96, 0x00, 0xff, 0x00, 0x00, 0x07, 0xff, 0x07, 0xff,
	0x14, 0x00, 0x0a, 0x00, 0x32, 0x01, 0xf4, 0x0b, 0x8a, 0x20, 0x2d, 0x6e,
	0x99, 0x1b, 0x17, 0x14, 0x1e, 0x02, 0x5f, 0x02, 0xc8, 0x03, 0x33, 0x02,
	0x22, 0x10, 0x10, 0x07, 0x07, 0x01, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x09,
	0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0xff,
};

static const u8 ana38401_mdnie_auto_1[] = {
	0xb9, 0x00, 0x67, 0xa9, 0x17, 0x29, 0x19, 0x27, 0x00, 0x59, 0x0b, 0x00,
	0x31, 0xf4, 0x00, 0x51, 0xec, 0x00, 0x34, 0x83, 0xff, 0x5c, 0x68, 0xff,
	0xff, 0x00, 0xff, 0x00, 0xff, 0xff, 0xf8, 0xff, 0x00, 0xff, 0xf2, 0x00,
	0xff, 0x00, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00,
	0x00, 0xff, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00,
};

static const u8 ana38401_mdnie_auto_2[] = {
	0xb9, 0x01, 0x00, 0x3c, 0x98, 0x24, 0x00, 0xb3, 0x01, 0x0e, 0x01, 0x00,
	0x66, 0x17, 0x03, 0x96, 0x00, 0xff, 0x00, 0x15, 0x00, 0xa0, 0x00, 0xa0,
	0x14, 0x00, 0x01, 0x00, 0x01, 0x00, 0x70, 0x01, 0xc0, 0x28, 0x3c, 0xa9,
	0x67, 0x27, 0x19, 0x29, 0x17, 0x01, 0xa4, 0x02, 0x8f, 0x01, 0x90, 0x02,
	0xc8, 0x20, 0x20, 0x07, 0x07, 0x01, 0x00, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x02, 0x1b, 0x09,
	0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x09, 0xa6, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0x20, 0x00,
	0x20, 0x00, 0x20, 0x00, 0x20, 0x00, 0xff,
};

/*
 * The gamut mapping (SCR) in the first part: the colour each corner of the
 * RGB cube is shown as, as pairs of red, green and blue values for cyan and
 * red, magenta and green, yellow and blue, then white and black (ascr_Cr,
 * Rr, Cg, Rg, Cb, Rb, Mr, Gr, ..., Wb, Kb). natural's first byte has
 * linear_on, for interpolating between the corners in linear light.
 */
#define ANA38401_MDNIE_SCR	32
#define ANA38401_MDNIE_SCR_LEN	24
#define ANA38401_MDNIE_WHITE	50

/*
 * The stock calibration's default (sRGB) mode, as SCR corners: its 3D LUT
 * (in linear light, between an sRGB decode and encode) applied to each
 * corner. Its grey axis is the identity.
 */
static const u8 ana38401_scr_qdcm_srgb[ANA38401_MDNIE_SCR_LEN] = {
	0x72, 0xef, 0xfa, 0x39, 0xfe, 0x28,	/* cyan, red */
	0xec, 0x72, 0x2e, 0xfe, 0xf9, 0x4b,	/* magenta, green */
	0xff, 0x10, 0xff, 0x00, 0x54, 0xf9,	/* yellow, blue */
	0xff, 0x00, 0xff, 0x00, 0xff, 0x00,	/* white, black */
};

static const struct ana38401_mdnie_mode {
	const char *name;
	const u8 *scr;
	size_t scr_len;
	const u8 *ctrl;
	size_t ctrl_len;
	bool panel_white;	/* keep the panel's white point (ff ff ff) */
	bool warm_white;	/* Samsung's warmer white (ana38401_white[1]) */
	const u8 *scr_override;	/* other SCR corners */
} ana38401_mdnie_modes[] = {
	{ "srgb",
	  ana38401_mdnie_natural_1, sizeof(ana38401_mdnie_natural_1),
	  ana38401_mdnie_natural_2, sizeof(ana38401_mdnie_natural_2),
	  .scr_override = ana38401_scr_qdcm_srgb },
#define ANA38401_MDNIE_MODE(n, ...) { #n, \
	ana38401_mdnie_##n##_1, sizeof(ana38401_mdnie_##n##_1), \
	ana38401_mdnie_##n##_2, sizeof(ana38401_mdnie_##n##_2), __VA_ARGS__ }
	ANA38401_MDNIE_MODE(auto),
	{ "natural_cool",
	  ana38401_mdnie_natural_1, sizeof(ana38401_mdnie_natural_1),
	  ana38401_mdnie_natural_2, sizeof(ana38401_mdnie_natural_2),
	  .panel_white = true },
	ANA38401_MDNIE_MODE(natural, .warm_white = true),
	ANA38401_MDNIE_MODE(standard, .warm_white = true),
	ANA38401_MDNIE_MODE(dynamic, .warm_white = true),
	ANA38401_MDNIE_MODE(movie),
#undef ANA38401_MDNIE_MODE
};

static_assert(ANA38401_MDNIE_SCR + ANA38401_MDNIE_SCR_LEN <=
	      sizeof(ana38401_mdnie_natural_1));

/*
 * White as red, green and blue, for each of the nine areas that Samsung's
 * driver divides the panels' white points into (its coordinate_data_1 and
 * _2): for the modes with the panel's white, and for those with a warmer one.
 */
static const u8 ana38401_white[2][9][3] = {
	{
		{ 0xff, 0xfb, 0xfb }, { 0xff, 0xfc, 0xff }, { 0xfb, 0xf9, 0xff },
		{ 0xff, 0xfe, 0xfc }, { 0xff, 0xff, 0xff }, { 0xfb, 0xfc, 0xff },
		{ 0xfd, 0xff, 0xfa }, { 0xfc, 0xff, 0xfc }, { 0xfb, 0xff, 0xff },
	}, {
		{ 0xff, 0xf4, 0xec }, { 0xff, 0xf5, 0xef }, { 0xff, 0xf6, 0xf2 },
		{ 0xff, 0xf6, 0xed }, { 0xff, 0xf7, 0xef }, { 0xff, 0xf8, 0xf2 },
		{ 0xff, 0xf9, 0xed }, { 0xff, 0xf9, 0xef }, { 0xff, 0xfa, 0xf2 },
	},
};

/*
 * The area of a white point. Two lines along the locus of white light divide
 * the points by their tint (green, neutral, magenta), and two across it by
 * their temperature (cool, neutral, warm); the rounding is Samsung's.
 */
static int ana38401_white_area(int x, int y)
{
	int tint, temperature;

	if (y - 353 * x / 326 + 30 > 0)
		tint = 0;
	else if (y - 20 * x / 19 - 14 < 0)
		tint = 2;
	else
		tint = 1;

	if (y + 185 * x / 42 - 16412 > 0)
		temperature = 2;
	else if (y + 337 * x / 106 - 12601 < 0)
		temperature = 0;
	else
		temperature = 1;

	return 3 * tint + temperature;
}

/* A colour mode by name: an ana38401_mdnie_modes index, ..._OFF, or -EINVAL */
static int amsa05rb06_find_screen_mode(const char *name)
{
	int i;

	if (sysfs_streq(name, "off"))
		return AMSA05RB06_SCREEN_MODE_OFF;

	for (i = 0; i < ARRAY_SIZE(ana38401_mdnie_modes); i++)
		if (sysfs_streq(name, ana38401_mdnie_modes[i].name))
			return i;

	return -EINVAL;
}

static void amsa05rb06_set_screen_mode(struct amsa05rb06 *ctx,
				       struct mipi_dsi_multi_context *dsi_ctx)
{
	static const u8 sel_scr[] = { ANA38401_GPARA, 0xa8 };
	static const u8 sel_ctrl[] = { ANA38401_GPARA, 0x42 };
	const struct ana38401_mdnie_mode *mode;
	u8 scr[sizeof(ana38401_mdnie_natural_1)];
	int i;

	if (ctx->screen_mode == AMSA05RB06_SCREEN_MODE_OFF)
		return;
	mode = &ana38401_mdnie_modes[ctx->screen_mode];

	memcpy(scr, mode->scr, min(mode->scr_len, sizeof(scr)));
	if (mode->scr_override)
		memcpy(&scr[ANA38401_MDNIE_SCR], mode->scr_override,
		       ANA38401_MDNIE_SCR_LEN);
	if (mode->panel_white)
		for (i = 0; i < 3; i++)
			scr[ANA38401_MDNIE_WHITE + 2 * i] = 0xff;
	if (ctx->white >= 0)
		for (i = 0; i < 3; i++)
			scr[ANA38401_MDNIE_WHITE + 2 * i] =
				ana38401_white[mode->warm_white][ctx->white][i];

	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, sel_scr, sizeof(sel_scr));
	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, scr,
					min(mode->scr_len, sizeof(scr)));
	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, sel_ctrl, sizeof(sel_ctrl));
	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, mode->ctrl, mode->ctrl_len);
}

static void ana38401_write_gamma(struct mipi_dsi_multi_context *dsi_ctx,
				 const u8 *gamma)
{
	u8 cmd[1 + ANA38401_GAMMA_LEN] = { ANA38401_GAMMA };

	memcpy(&cmd[1], gamma, ANA38401_GAMMA_LEN);
	mipi_dsi_dcs_write_buffer_multi(dsi_ctx, cmd, sizeof(cmd));
}

/* The HBM level for a backlight value, or -1 */
static int amsa05rb06_hbm_level(const struct amsa05rb06 *ctx, unsigned int bl)
{
	int i;

	if (!ctx->hbm_ok)
		return -1;

	for (i = ANA38401_HBM_LEVELS - 1; i >= 0; i--)
		if (bl >= ana38401_hbm_levels[i].platform)
			return i;

	return -1;
}

/* The level shown for a backlight value: with the sunlight boost, see above */
static unsigned int amsa05rb06_shown_level(const struct amsa05rb06 *ctx,
					   unsigned int bl)
{
	if (ctx->sunlight_boost && bl >= AMSA05RB06_BL_NORMAL_MAX &&
	    bl < ana38401_hbm_levels[0].platform)
		return AMSA05RB06_BL_MAX;
	return bl;
}

/* The level shown for the backlight's value now */
static unsigned int amsa05rb06_level_now(struct amsa05rb06 *ctx)
{
	return amsa05rb06_shown_level(ctx,
				      backlight_get_brightness(ctx->panel.backlight));
}

/*
 * Gamma, AOR and ELVSS for a backlight value, latched together. They go in
 * the order of Samsung's brightness packets: for HBM, gamma, AOR, ELVSS
 * setting, ELVSS, update; otherwise the ELVSS setting back if leaving HBM,
 * then AOR, ELVSS, gamma, update. Of the ACL settings, only the limit
 * differs in HBM; the others are from amsa05rb06_on().
 */
static void amsa05rb06_set_brightness(struct amsa05rb06 *ctx,
				      struct mipi_dsi_multi_context *dsi_ctx,
				      unsigned int bl)
{
	const struct ana38401_platform_level *p =
		&ana38401_platform_levels[min(bl, ANA38401_PLATFORM_LEVELS - 1)];
	int hbm = amsa05rb06_hbm_level(ctx, bl);

	if (hbm >= 0) {
		ctx->hbm_on = true;
		ana38401_write_gamma(dsi_ctx, ctx->hbm_gamma[hbm]);
		amsa05rb06_write_aor(dsi_ctx, AMSA05RB06_AOR_MIN);
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ELVSS_SET,
				     ctx->hbm_elvss_on);
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ELVSS,
				     ana38401_hbm_levels[hbm].elvss);
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ACL,
				     ANA38401_ACL_8_PERCENT);
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_UPDATE, 0x01);
		return;
	}

	if (ctx->hbm_on) {
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ELVSS_SET,
				     ctx->hbm_elvss_off);
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ACL,
				     ANA38401_ACL_15_PERCENT);
		if (!dsi_ctx->accum_err)
			ctx->hbm_on = false;
	}

	if (ctx->level_gamma_ok) {
		amsa05rb06_write_aor(dsi_ctx, p->aor);
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ELVSS,
				     ana38401_levels[p->level].elvss);
		ana38401_write_gamma(dsi_ctx, ctx->level_gamma[p->level]);
	} else {
		amsa05rb06_write_aor(dsi_ctx, amsa05rb06_nits_to_aor(p->cd));
		ana38401_gpara_write(dsi_ctx, ANA38401_GP_ELVSS, 0x0f);
		ana38401_write_gamma(dsi_ctx, ctx->gamma);
	}
	ana38401_gpara_write(dsi_ctx, ANA38401_GP_UPDATE, 0x01);
}

static int amsa05rb06_on(struct amsa05rb06 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };

	/* Out of reset, the DDI isn't in HBM */
	ctx->hbm_on = false;
	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_TSP_SYNC, ANA38401_TSP_SYNC_ON);
	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_GAMMA_IDX, 0x04);
	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_ACL_FRAMES,
			     ANA38401_ACL_32_FRAMES);
	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_ACL_START,
			     ANA38401_ACL_START_60_PERCENT);
	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_ACL,
			     ANA38401_ACL_15_PERCENT);
	/* Latches the above, too, and sets the limit for HBM if it is on */
	amsa05rb06_set_brightness(ctx, &dsi_ctx, amsa05rb06_level_now(ctx));
	amsa05rb06_set_screen_mode(ctx, &dsi_ctx);
	mipi_dsi_dcs_set_tear_on_multi(&dsi_ctx, MIPI_DSI_DCS_TEAR_MODE_VBLANK);

	return dsi_ctx.accum_err;
}

/*
 * Reads of the DDI's calibration, as Samsung's driver does them: in parts
 * of at most 10 bytes, each with the offset into the register set first
 * (0xb0) and the length as the second parameter of a generic read.
 */
#define ANA38401_READ_MAX	10

static int ana38401_read(struct mipi_dsi_device *dsi, u8 reg, u8 offset,
			 u8 *buf, size_t len)
{
	size_t done = 0;

	while (done < len) {
		u8 n = min_t(size_t, len - done, ANA38401_READ_MAX);
		const u8 pos[] = { ANA38401_GPARA, offset + done };
		const u8 params[] = { reg, n };
		ssize_t ret;

		ret = mipi_dsi_dcs_write_buffer(dsi, pos, sizeof(pos));
		if (ret < 0)
			return ret;

		ret = mipi_dsi_generic_read(dsi, params, sizeof(params),
					    buf + done, n);
		if (ret < 0)
			return ret;
		if (ret != n)
			return -EIO;

		done += n;
	}

	return 0;
}

/*
 * What the high brightness mode needs from the DDI, read as Samsung's
 * driver reads it, and its gamma for each level
 */
static int amsa05rb06_read_hbm(struct amsa05rb06 *ctx, const u8 *mtp)
{
	struct mipi_dsi_device *dsi = ctx->dsi[0];
	u8 hbm[ANA38401_GAMMA_LEN];
	int ret;

	ret = ana38401_read(dsi, ANA38401_HBM_GAMMA, ANA38401_HBM_GAMMA_OFFSET,
			    hbm, sizeof(hbm));
	if (ret)
		return ret;
	if (!memchr_inv(hbm, 0, sizeof(hbm)) ||
	    !memchr_inv(hbm, 0xff, sizeof(hbm)))
		return -ENODATA;

	ret = ana38401_read(dsi, ANA38401_HBM_ELVSS, ANA38401_HBM_ELVSS_OFFSET,
			    &ctx->hbm_elvss_on, 1);
	if (ret)
		return ret;

	ret = ana38401_read(dsi, ANA38401_ELVSS, ANA38401_ELVSS_OFFSET,
			    &ctx->hbm_elvss_off, 1);
	if (ret)
		return ret;

	ana38401_hbm_gamma(mtp, hbm, ctx->gamma, ctx->hbm_gamma);
	ctx->hbm_ok = true;
	dev_dbg(&dsi->dev, "HBM gamma %*ph, ELVSS setting %#x on, %#x off\n",
		ANA38401_GAMMA_LEN, hbm, ctx->hbm_elvss_on, ctx->hbm_elvss_off);

	return 0;
}

/* The panel's white point, and with it the correction of white */
static int amsa05rb06_read_white(struct amsa05rb06 *ctx)
{
	struct mipi_dsi_device *dsi = ctx->dsi[0];
	__be16 coord[2];
	int x, y, ret;

	ret = ana38401_read(dsi, ANA38401_COORD, ANA38401_COORD_OFFSET,
			    (u8 *)coord, sizeof(coord));
	if (ret)
		return ret;

	x = be16_to_cpu(coord[0]);
	y = be16_to_cpu(coord[1]);
	/* Not measured, or not white: leave it alone */
	if (!in_range(x, 2500, 1000) || !in_range(y, 2500, 1000))
		return -ENODATA;

	ctx->white = ana38401_white_area(x, y);
	dev_dbg(&dsi->dev, "white point %d, %d: area %d\n", x, y, ctx->white);

	return 0;
}

/*
 * By its name in Samsung's tables, this setting turns on the sync signals
 * that the DDI gives the touchscreen controller. It is the first command
 * after a reset, as in Samsung's sequence. After a boot, the DDI doesn't have
 * it: the picture doesn't show that, but touch is dead. Send it again once
 * the panel is on.
 */
static void amsa05rb06_repeat_tsp_sync(struct amsa05rb06 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };

	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_TSP_SYNC, ANA38401_TSP_SYNC_ON);
	ana38401_gpara_write(&dsi_ctx, ANA38401_GP_UPDATE, 0x01);
}

/*
 * After each Display On, repeat the touchscreen's setting. After the first,
 * also read the calibration, once, from this work item: reading the panel
 * goes through a bus turnaround, and the first power-on runs inside this
 * driver's probe (from mipi_dsi_attach()), where reads have kept the probe
 * from finishing, and storage and USB from probing after it. Then apply its
 * gamma right away, and at every power-on.
 *
 * Only read the panel this early after a boot: once it has been off for a
 * while, it doesn't answer, and its left half then stays as it is until the
 * next power-on.
 */
static void amsa05rb06_calib_work(struct work_struct *work)
{
	struct amsa05rb06 *ctx = container_of(to_delayed_work(work),
					      struct amsa05rb06, calib_work);
	struct mipi_dsi_device *dsi = ctx->dsi[0];
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };
	u8 mtp[ANA38401_GAMMA_LEN];
	int ret;

	guard(mutex)(&ctx->cmd_lock);

	if (!ctx->prepared)
		return;

	amsa05rb06_repeat_tsp_sync(ctx);
	if (ctx->gamma_calibrated || ctx->calib_tries >= AMSA05RB06_CALIB_TRIES)
		return;
	ctx->calib_tries++;

	ret = ana38401_read(dsi, ANA38401_MTP, ANA38401_MTP_OFFSET, mtp,
			    sizeof(mtp));
	if (ret) {
		dev_warn(&dsi->dev, "cannot read the gamma calibration: %d\n",
			 ret);
		return;
	}
	if (!memchr_inv(mtp, 0, sizeof(mtp)) ||
	    !memchr_inv(mtp, 0xff, sizeof(mtp))) {
		dev_warn(&dsi->dev, "no gamma calibration in the panel\n");
		return;
	}

	ana38401_calibrated_gamma(mtp, ctx->gamma);
	ctx->gamma_calibrated = true;
	dev_dbg(&dsi->dev, "gamma from the panel's calibration: %*ph\n",
		ANA38401_GAMMA_LEN, ctx->gamma);

	ret = ana38401_dimming_gamma(mtp, ctx->level_gamma);
	if (ret)
		dev_warn(&dsi->dev, "no smart dimming: %d\n", ret);
	else
		ctx->level_gamma_ok = true;

	if (ctx->level_gamma_ok) {
		ret = amsa05rb06_read_hbm(ctx, mtp);
		if (ret)
			dev_warn(&dsi->dev, "no high brightness mode: %d\n", ret);
	}

	ret = amsa05rb06_read_white(ctx);
	if (ret)
		dev_warn(&dsi->dev, "white isn't corrected: %d\n", ret);
	else
		amsa05rb06_set_screen_mode(ctx, &dsi_ctx);

	amsa05rb06_set_brightness(ctx, &dsi_ctx, amsa05rb06_level_now(ctx));
}

/*
 * The bootloader leaves the panel on, showing its splash, with its supplies
 * taken since the probe. Switch it off as a screen off does before the
 * power sequence resets it: held in reset while still lit, the panel shows
 * white bars. Its supplies stay on: cut here, even briefly, they leave the
 * bars up for as long, and the I/O supply is the touchscreen controller's
 * too, which then senses nothing until it is set up again.
 */
static void amsa05rb06_take_over(struct amsa05rb06 *ctx)
{
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };
	struct device *dev = &ctx->dsi[0]->dev;
	int ready = ctx->tcon_rdy_gpio ? gpiod_get_value_cansleep(ctx->tcon_rdy_gpio) : 1;
	int error = ctx->err_fg_gpio ? gpiod_get_value_cansleep(ctx->err_fg_gpio) : 0;

	if (ready != 1 || error != 0)
		dev_info(dev, "Bootloader's panel: TCON_RDY %d, ERR_FG %d\n", ready, error);
	if (ready != 1)
		return;

	mutex_lock(&ctx->cmd_lock);
	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 100);
	mutex_unlock(&ctx->cmd_lock);
	if (dsi_ctx.accum_err)
		dev_warn(dev, "Failed to switch the bootloader's panel off: %d\n",
			 dsi_ctx.accum_err);
}

static void amsa05rb06_power_off(struct amsa05rb06 *ctx)
{
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(5000, 6000);
	regulator_bulk_disable(ARRAY_SIZE(amsa05rb06_supplies), ctx->supplies);
	ctx->powered = false;
	ctx->powered_off = ktime_get();
}

static int amsa05rb06_prepare(struct drm_panel *panel)
{
	struct amsa05rb06 *ctx = to_amsa05rb06(panel);
	struct device *dev = &ctx->dsi[0]->dev;
	int ret;

	if (ctx->from_bootloader) {
		ctx->from_bootloader = false;
		amsa05rb06_take_over(ctx);
	}

	if (!ctx->powered) {
		s64 off = ktime_ms_delta(ktime_get(), ctx->powered_off);

		if (off < AMSA05RB06_MIN_OFF_MS)
			msleep(AMSA05RB06_MIN_OFF_MS - off);

		ret = regulator_bulk_enable(ARRAY_SIZE(amsa05rb06_supplies),
					    ctx->supplies);
		if (ret < 0)
			return ret;
		ctx->powered = true;
		msleep(20);
	}

	/* Anapass power sequence: VDD on, LP-11, reset, TCON_RDY, HS */
	amsa05rb06_reset(ctx);
	amsa05rb06_wait_tcon_ready(ctx);

	mutex_lock(&ctx->cmd_lock);
	ret = amsa05rb06_on(ctx);
	if (ret < 0) {
		mutex_unlock(&ctx->cmd_lock);
		dev_err(dev, "Failed to initialize panel: %d\n", ret);
		amsa05rb06_power_off(ctx);
		return ret;
	}
	ctx->prepared = true;
	mutex_unlock(&ctx->cmd_lock);

	return 0;
}

static void amsa05rb06_display_on_work(struct work_struct *work)
{
	struct amsa05rb06 *ctx = container_of(to_delayed_work(work),
					      struct amsa05rb06,
					      display_on_work);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };

	guard(mutex)(&ctx->cmd_lock);

	if (!ctx->prepared)
		return;

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	if (dsi_ctx.accum_err) {
		dev_err(&ctx->dsi[0]->dev, "Failed to switch the display on: %d\n",
			dsi_ctx.accum_err);
		return;
	}

	schedule_delayed_work(&ctx->calib_work,
			      msecs_to_jiffies(AMSA05RB06_CALIB_DELAY_MS));
	if (ctx->err_irq && !ctx->err_irq_on) {
		ctx->err_irq_on = true;
		enable_irq(ctx->err_irq);
	}
}

/*
 * The DDI raises its error flag when it has lost its state, to a static
 * discharge for one, and then shows garbage or nothing until it is reset. As
 * Samsung's driver does, have the display go off and on again.
 */
static irqreturn_t amsa05rb06_err_irq(int irq, void *data)
{
	struct amsa05rb06 *ctx = data;

	if (gpiod_get_value_cansleep(ctx->err_fg_gpio) > 0)
		schedule_work(&ctx->restart_work);

	return IRQ_HANDLED;
}

static int amsa05rb06_restart(struct drm_connector *connector)
{
	struct drm_device *drm = connector->dev;
	struct drm_modeset_acquire_ctx acquire_ctx;
	int ret;

	DRM_MODESET_LOCK_ALL_BEGIN(drm, acquire_ctx, 0, ret);
	/* Switched off meanwhile, the panel starts afresh as it is */
	if (connector->state && connector->state->crtc &&
	    connector->state->crtc->state->active)
		ret = drm_atomic_helper_reset_crtc(connector->state->crtc,
						   &acquire_ctx);
	DRM_MODESET_LOCK_ALL_END(drm, acquire_ctx, ret);

	return ret;
}

static void amsa05rb06_restart_work(struct work_struct *work)
{
	struct amsa05rb06 *ctx = container_of(work, struct amsa05rb06, restart_work);
	struct device *dev = &ctx->dsi[0]->dev;
	int ret;

	if (!ctx->connector)
		return;

	if (!__ratelimit(&ctx->restart_limit)) {
		dev_err(dev, "The panel keeps reporting errors, leaving it\n");
		return;
	}

	dev_warn(dev, "The panel reports an error, restarting it\n");
	ret = amsa05rb06_restart(ctx->connector);
	if (ret)
		dev_err(dev, "Failed to restart the panel: %d\n", ret);
}

/*
 * Switch the display on once the host has sent the first frame, as
 * Samsung's driver does: until then, the panel's memory holds whatever it
 * powered on with.
 */
static int amsa05rb06_enable(struct drm_panel *panel)
{
	struct amsa05rb06 *ctx = to_amsa05rb06(panel);
	s64 elapsed = ktime_ms_delta(ktime_get(), ctx->reset_released);
	s64 delay = max(AMSA05RB06_DISPLAY_ON_DELAY_MS - elapsed,
			AMSA05RB06_FIRST_FRAME_MS);

	schedule_delayed_work(&ctx->display_on_work, msecs_to_jiffies(delay));

	return 0;
}

static int amsa05rb06_disable(struct drm_panel *panel)
{
	struct amsa05rb06 *ctx = to_amsa05rb06(panel);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };

	cancel_delayed_work_sync(&ctx->display_on_work);
	cancel_delayed_work_sync(&ctx->calib_work);
	/* The restart ends up here: leave its work item alone */
	if (ctx->err_irq_on) {
		disable_irq(ctx->err_irq);
		ctx->err_irq_on = false;
	}

	/* Not in the middle of a brightness change */
	scoped_guard(mutex, &ctx->cmd_lock)
		mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 100);

	/*
	 * The panel loses its power next, whether it took the command or not.
	 * With an error, DRM would count it as still enabled, and leave it
	 * dark when it is switched on again.
	 */
	return 0;
}

static int amsa05rb06_unprepare(struct drm_panel *panel)
{
	struct amsa05rb06 *ctx = to_amsa05rb06(panel);

	mutex_lock(&ctx->cmd_lock);
	ctx->prepared = false;
	mutex_unlock(&ctx->cmd_lock);
	amsa05rb06_power_off(ctx);

	return 0;
}

/*
 * Two 1280x1600 halves. The bonded DSI host halves the horizontal timings,
 * so per link this is the stock 1280 + 110 + 42 + 110 at 898 Mbps/lane.
 */
static const struct drm_display_mode amsa05rb06_mode = {
	.clock = (2560 + 220 + 84 + 220) * (1600 + 10 + 2 + 6) * 60 / 1000,
	.hdisplay = 2560,
	.hsync_start = 2560 + 220,
	.hsync_end = 2560 + 220 + 84,
	.htotal = 2560 + 220 + 84 + 220,
	.vdisplay = 1600,
	.vsync_start = 1600 + 10,
	.vsync_end = 1600 + 10 + 2,
	.vtotal = 1600 + 10 + 2 + 6,
	.width_mm = 227,
	.height_mm = 142,
	.type = DRM_MODE_TYPE_DRIVER,
};

static int amsa05rb06_get_modes(struct drm_panel *panel,
				struct drm_connector *connector)
{
	struct amsa05rb06 *ctx = to_amsa05rb06(panel);

	ctx->connector = connector;
	/* What the link carries: tells the display controller to dither */
	connector->display_info.bpc = 8;

	return drm_connector_helper_get_modes_fixed(connector, &amsa05rb06_mode);
}

static const struct drm_panel_funcs amsa05rb06_panel_funcs = {
	.prepare = amsa05rb06_prepare,
	.enable = amsa05rb06_enable,
	.disable = amsa05rb06_disable,
	.unprepare = amsa05rb06_unprepare,
	.get_modes = amsa05rb06_get_modes,
};

static int amsa05rb06_bl_update_status(struct backlight_device *bl)
{
	struct amsa05rb06 *ctx = bl_get_data(bl);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };

	guard(mutex)(&ctx->cmd_lock);

	/* Applied by amsa05rb06_on() when the panel is next powered */
	if (!ctx->prepared)
		return 0;

	amsa05rb06_set_brightness(ctx, &dsi_ctx,
				  amsa05rb06_shown_level(ctx, backlight_get_brightness(bl)));

	return dsi_ctx.accum_err;
}

static ssize_t screen_mode_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct amsa05rb06 *ctx = dev_get_drvdata(dev);

	guard(mutex)(&ctx->cmd_lock);

	if (ctx->screen_mode == AMSA05RB06_SCREEN_MODE_OFF)
		return sysfs_emit(buf, "off\n");
	return sysfs_emit(buf, "%s\n", ana38401_mdnie_modes[ctx->screen_mode].name);
}

/* Applied at once while the panel is on; off takes the next power-on */
static ssize_t screen_mode_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct amsa05rb06 *ctx = dev_get_drvdata(dev);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };
	int mode = amsa05rb06_find_screen_mode(buf);

	if (mode == -EINVAL)
		return -EINVAL;

	guard(mutex)(&ctx->cmd_lock);

	if (mode == ctx->screen_mode)
		return count;
	ctx->screen_mode = mode;
	if (ctx->prepared)
		amsa05rb06_set_screen_mode(ctx, &dsi_ctx);

	return dsi_ctx.accum_err ?: count;
}
static DEVICE_ATTR_RW(screen_mode);

static ssize_t sunlight_boost_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct amsa05rb06 *ctx = dev_get_drvdata(dev);

	guard(mutex)(&ctx->cmd_lock);
	return sysfs_emit(buf, "%d\n", ctx->sunlight_boost);
}

static ssize_t sunlight_boost_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct amsa05rb06 *ctx = dev_get_drvdata(dev);
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = ctx->dsi[0] };
	bool boost;
	int ret;

	ret = kstrtobool(buf, &boost);
	if (ret)
		return ret;

	guard(mutex)(&ctx->cmd_lock);

	if (boost == ctx->sunlight_boost)
		return count;
	ctx->sunlight_boost = boost;
	if (ctx->prepared)
		amsa05rb06_set_brightness(ctx, &dsi_ctx, amsa05rb06_level_now(ctx));

	return dsi_ctx.accum_err ?: count;
}
static DEVICE_ATTR_RW(sunlight_boost);

static struct attribute *amsa05rb06_attrs[] = {
	&dev_attr_screen_mode.attr,
	&dev_attr_sunlight_boost.attr,
	NULL
};
ATTRIBUTE_GROUPS(amsa05rb06);

static const struct backlight_ops amsa05rb06_bl_ops = {
	.update_status = amsa05rb06_bl_update_status,
};

static struct backlight_device *amsa05rb06_create_backlight(struct amsa05rb06 *ctx)
{
	struct device *dev = &ctx->dsi[0]->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.scale = BACKLIGHT_SCALE_LINEAR,
		.brightness = AMSA05RB06_BL_DEFAULT,
		.max_brightness = AMSA05RB06_BL_MAX,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, ctx,
					      &amsa05rb06_bl_ops, &props);
}

/* Unbound before the first prepare: let the bootloader's supplies go */
static void amsa05rb06_put_boot_power(void *data)
{
	struct amsa05rb06 *ctx = data;

	if (ctx->powered)
		regulator_bulk_disable(ARRAY_SIZE(amsa05rb06_supplies),
				       ctx->supplies);
}

static int amsa05rb06_request_err_irq(struct amsa05rb06 *ctx)
{
	struct device *dev = &ctx->dsi[0]->dev;
	unsigned long trigger = gpiod_is_active_low(ctx->err_fg_gpio) ?
				IRQF_TRIGGER_FALLING : IRQF_TRIGGER_RISING;
	int irq, ret;

	irq = gpiod_to_irq(ctx->err_fg_gpio);
	if (irq < 0)
		return dev_err_probe(dev, irq, "Failed to get the err-fg interrupt\n");

	/*
	 * The flag also changes as the panel goes off: mask the interrupt while
	 * it is disabled, rather than have it come once enabled again.
	 */
	irq_set_status_flags(irq, IRQ_DISABLE_UNLAZY);
	ret = devm_request_threaded_irq(dev, irq, NULL, amsa05rb06_err_irq,
					trigger | IRQF_ONESHOT | IRQF_NO_AUTOEN,
					"amsa05rb06-err-fg", ctx);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to request the err-fg interrupt\n");
	ctx->err_irq = irq;

	return 0;
}

static int amsa05rb06_probe(struct mipi_dsi_device *dsi)
{
	static const struct mipi_dsi_device_info dsi1_info = {
		.type = "AMSA05RB06 DSI1",
	};
	struct device *dev = &dsi->dev;
	struct device_node *dsi1_node;
	struct mipi_dsi_host *dsi1_host;
	struct amsa05rb06 *ctx;
	int ret, i;

	ctx = devm_drm_panel_alloc(dev, struct amsa05rb06, panel,
				   &amsa05rb06_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ctx->dsi[0] = dsi;

	ret = devm_regulator_bulk_get_const(dev,
					    ARRAY_SIZE(amsa05rb06_supplies),
					    amsa05rb06_supplies,
					    &ctx->supplies);
	if (ret < 0)
		return ret;

	/*
	 * The bootloader left the panel on: keep its supplies on through the
	 * first prepare, whoever else uses them meanwhile. The splash
	 * framebuffer lets go of them when the display driver takes over,
	 * before that.
	 */
	ret = regulator_bulk_enable(ARRAY_SIZE(amsa05rb06_supplies),
				    ctx->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "Failed to enable the supplies\n");
	ctx->powered = true;
	ctx->from_bootloader = true;

	ret = devm_add_action_or_reset(dev, amsa05rb06_put_boot_power, ctx);
	if (ret)
		return ret;

	/* Out of reset: the panel keeps showing the bootloader's splash */
	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->tcon_rdy_gpio = devm_gpiod_get_optional(dev, "tcon-rdy", GPIOD_IN);
	if (IS_ERR(ctx->tcon_rdy_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->tcon_rdy_gpio),
				     "Failed to get tcon-rdy-gpios\n");

	ctx->err_fg_gpio = devm_gpiod_get_optional(dev, "err-fg", GPIOD_IN);
	if (IS_ERR(ctx->err_fg_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->err_fg_gpio),
				     "Failed to get err-fg-gpios\n");

	INIT_DELAYED_WORK(&ctx->display_on_work, amsa05rb06_display_on_work);
	INIT_DELAYED_WORK(&ctx->calib_work, amsa05rb06_calib_work);
	ret = devm_mutex_init(dev, &ctx->cmd_lock);
	if (ret)
		return ret;
	INIT_WORK(&ctx->restart_work, amsa05rb06_restart_work);
	ratelimit_state_init(&ctx->restart_limit, AMSA05RB06_RESTART_INTERVAL,
			     AMSA05RB06_RESTART_BURST);
	ratelimit_set_flags(&ctx->restart_limit, RATELIMIT_MSG_ON_RELEASE);
	memcpy(ctx->gamma, ana38401_gamma_nominal, ANA38401_GAMMA_LEN);

	ctx->white = -1;
	ctx->screen_mode = amsa05rb06_find_screen_mode(screen_mode ?: "");
	if (ctx->screen_mode == -EINVAL) {
		dev_warn(dev, "unknown screen_mode %s, using %s\n", screen_mode,
			 ana38401_mdnie_modes[0].name);
		ctx->screen_mode = 0;
	}

	if (ctx->err_fg_gpio) {
		ret = amsa05rb06_request_err_irq(ctx);
		if (ret)
			return ret;
	}

	dsi1_node = of_graph_get_remote_node(dev->of_node, 1, -1);
	if (!dsi1_node)
		return dev_err_probe(dev, -ENODEV,
				     "Missing port@1 (second DSI link)\n");

	dsi1_host = of_find_mipi_dsi_host_by_node(dsi1_node);
	of_node_put(dsi1_node);
	if (!dsi1_host)
		return dev_err_probe(dev, -EPROBE_DEFER,
				     "Cannot get secondary DSI host\n");

	ctx->dsi[1] = devm_mipi_dsi_device_register_full(dev, dsi1_host,
							 &dsi1_info);
	if (IS_ERR(ctx->dsi[1]))
		return dev_err_probe(dev, PTR_ERR(ctx->dsi[1]),
				     "Cannot register secondary DSI device\n");

	mipi_dsi_set_drvdata(dsi, ctx);
	mipi_dsi_set_drvdata(ctx->dsi[1], ctx);

	/* Initialize the panel with the DSI link up (in LP-11) */
	ctx->panel.prepare_prev_first = true;

	ctx->panel.backlight = amsa05rb06_create_backlight(ctx);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to create backlight\n");

	drm_panel_add(&ctx->panel);

	for (i = 0; i < ARRAY_SIZE(ctx->dsi); i++) {
		ctx->dsi[i]->lanes = 4;
		ctx->dsi[i]->format = MIPI_DSI_FMT_RGB888;
		/* Command mode, continuous HS clock, commands in HS */
		ctx->dsi[i]->mode_flags = 0;

		ret = devm_mipi_dsi_attach(dev, ctx->dsi[i]);
		if (ret < 0) {
			drm_panel_remove(&ctx->panel);
			return dev_err_probe(dev, ret,
					     "Failed to attach to DSI%d\n", i);
		}
	}

	return 0;
}

static void amsa05rb06_remove(struct mipi_dsi_device *dsi)
{
	struct amsa05rb06 *ctx = mipi_dsi_get_drvdata(dsi);

	cancel_delayed_work_sync(&ctx->display_on_work);
	cancel_delayed_work_sync(&ctx->calib_work);
	if (ctx->err_irq_on)
		disable_irq(ctx->err_irq);
	cancel_work_sync(&ctx->restart_work);
	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id amsa05rb06_of_match[] = {
	{ .compatible = "samsung,amsa05rb06" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, amsa05rb06_of_match);

static struct mipi_dsi_driver amsa05rb06_driver = {
	.probe = amsa05rb06_probe,
	.remove = amsa05rb06_remove,
	.driver = {
		.name = "panel-samsung-amsa05rb06",
		.of_match_table = amsa05rb06_of_match,
		.dev_groups = amsa05rb06_groups,
	},
};
module_mipi_dsi_driver(amsa05rb06_driver);

MODULE_DESCRIPTION("DRM driver for the Samsung AMSA05RB06 (ANA38401) AMOLED panel");
MODULE_LICENSE("GPL");
