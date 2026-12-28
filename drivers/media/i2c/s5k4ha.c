// SPDX-License-Identifier: GPL-2.0
/*
 * Samsung S5K4HA and S5K5E9 image sensors
 *
 * The S5K4HA (ISOCELL 4HA) is an 8 megapixel sensor with 4 MIPI CSI-2 lanes,
 * the S5K5E9 (ISOCELL 5E9) a 5 megapixel one with 2 lanes; both output RAW10,
 * and share a register map close to MIPI CCS.
 *
 * The S5K4HA's initial settings and output windows are those of Samsung's
 * setfile (4HA_EVT00_Setfile_REV37, GPL-2.0, as in Samsung's Galaxy A34
 * kernel); its PLL and MIPI settings, and all of the S5K5E9's, are those of
 * Samsung's Galaxy Tab S6 (SM-T860) camera modules, for a 19.2 MHz MCLK.
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/iopoll.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/units.h>

#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>

#define S5K4HA_MCLK_FREQ_19M2		19200000

#define S5K4HA_REG_CHIP_ID		CCI_REG16(0x0000)
#define S5K4HA_CHIP_ID			0x48ab
#define S5K5E9_CHIP_ID			0x559b

/* The frame count: 0xff while in software standby */
#define S5K4HA_REG_FRAME_COUNT		CCI_REG8(0x0005)
#define S5K4HA_FRAME_COUNT_STANDBY	0xff

#define S5K4HA_REG_MODE_SELECT		CCI_REG8(0x0100)
#define S5K4HA_MODE_STREAMING		BIT(0)

#define S5K4HA_REG_ORIENTATION		CCI_REG8(0x0101)
#define S5K4HA_HFLIP			BIT(0)
#define S5K4HA_VFLIP			BIT(1)

#define S5K4HA_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5K4HA_EXPOSURE_MIN		4
#define S5K4HA_EXPOSURE_STEP		1

/* Lines between the longest exposure and the frame length */
#define S5K4HA_EXPOSURE_MARGIN		8
#define S5K5E9_EXPOSURE_MARGIN		4

/* Analogue gain: 32 is 1x, up to 16x */
#define S5K4HA_REG_AGAIN		CCI_REG16(0x0204)
#define S5K4HA_AGAIN_MIN		32
#define S5K4HA_AGAIN_MAX		512
#define S5K4HA_AGAIN_STEP		1
#define S5K4HA_AGAIN_DEFAULT		32

#define S5K4HA_REG_VTS			CCI_REG16(0x0340)
#define S5K4HA_VTS_MAX			0xffff

#define S5K4HA_REG_TEST_PATTERN		CCI_REG16(0x0600)

#define to_s5k4ha(_sd)			container_of(_sd, struct s5k4ha, sd)

/* List of supported formats to cover horizontal and vertical flip controls */
static const u32 s5k4ha_mbus_formats[] = {
	MEDIA_BUS_FMT_SGRBG10_1X10,	MEDIA_BUS_FMT_SRGGB10_1X10,
	MEDIA_BUS_FMT_SBGGR10_1X10,	MEDIA_BUS_FMT_SGBRG10_1X10,
};

struct s5k4ha_reg_list {
	const struct cci_reg_sequence *regs;
	unsigned int num_regs;
};

struct s5k4ha_mode {
	u32 width;			/* Frame width in pixels */
	u32 height;			/* Frame height in pixels */
	u32 hts;			/* Line length, in pixel clocks */
	u32 vts;			/* Default frame length, in lines */
	u32 exposure;			/* Default exposure, in lines */
	struct v4l2_rect crop;		/* Analogue crop */

	const struct s5k4ha_reg_list reg_list;	/* Sensor register setting */
};

struct s5k4ha_model {
	const char *name;
	const char *devname;		/* Subdevice name, which names the model */
	u16 chip_id;
	unsigned int lanes;
	s64 link_freq;			/* MIPI clock, Hz: half the lane rate */
	u64 pixel_rate;			/* Pixel array rate, Hz */
	u32 exposure_margin;		/* Lines short of the frame length */
	u32 array_width;
	u32 array_height;

	const struct s5k4ha_reg_list init;	/* Initial settings */
	const struct s5k4ha_reg_list common;	/* PLL, MIPI and readout */
	const struct s5k4ha_mode *modes;
	unsigned int num_modes;
};

static const char * const s5k4ha_test_pattern_menu[] = {
	"Disabled",
	"Solid colour",
	"Colour bars",
	"Fade to grey colour bars",
	"PN9",
};

static const char * const s5k4ha_supply_names[] = {
	"vddio",	/* Digital I/O power */
	"vdda",		/* Analog power */
	"vddd",		/* Digital core power */
};

#define S5K4HA_NUM_SUPPLIES	ARRAY_SIZE(s5k4ha_supply_names)

struct s5k4ha {
	struct device *dev;
	struct regmap *regmap;
	struct clk *mclk;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data supplies[S5K4HA_NUM_SUPPLIES];
	const struct s5k4ha_model *model;
	s64 link_freq_menu[1];

	struct v4l2_subdev sd;
	struct media_pad pad;

	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *vflip;
	struct v4l2_ctrl *hflip;

	const struct s5k4ha_mode *mode;
};

/* S5K4HA: Samsung's setfile, 4HA_EVT00_Setfile_REV37 */
static const struct cci_reg_sequence s5k4ha_init[] = {
	{ CCI_REG8(0x0100), 0x00 },
	{ CCI_REG8(0x0a02), 0x7f },
	{ CCI_REG8(0x3b45), 0x01 },
	{ CCI_REG8(0x3264), 0x01 },
	{ CCI_REG8(0x3290), 0x10 },
	{ CCI_REG8(0x0b05), 0x01 },
	{ CCI_REG8(0x3069), 0xc7 },
	{ CCI_REG8(0x3074), 0x06 },
	{ CCI_REG8(0x3075), 0x32 },
	{ CCI_REG8(0x3068), 0xf7 },
	{ CCI_REG8(0x30c6), 0x01 },
	{ CCI_REG8(0x301f), 0x20 },
	{ CCI_REG8(0x306b), 0x9a },
	{ CCI_REG8(0x3091), 0x1f },
	{ CCI_REG8(0x306e), 0x71 },
	{ CCI_REG8(0x306f), 0x28 },
	{ CCI_REG8(0x306d), 0x08 },
	{ CCI_REG8(0x3084), 0x16 },
	{ CCI_REG8(0x3070), 0x0f },
	{ CCI_REG8(0x306a), 0x79 },
	{ CCI_REG8(0x30b0), 0xff },
	{ CCI_REG8(0x30c2), 0x05 },
	{ CCI_REG8(0x30c4), 0x06 },
	{ CCI_REG8(0x3081), 0x07 },
	{ CCI_REG8(0x307b), 0x85 },
	{ CCI_REG8(0x307a), 0x0a },
	{ CCI_REG8(0x3079), 0x0a },
	{ CCI_REG8(0x308a), 0x20 },
	{ CCI_REG8(0x308b), 0x08 },
	{ CCI_REG8(0x308c), 0x0b },
	{ CCI_REG8(0x392f), 0x01 },
	{ CCI_REG8(0x3930), 0x00 },
	{ CCI_REG8(0x3924), 0x7f },
	{ CCI_REG8(0x3925), 0xfd },
	{ CCI_REG8(0x3c08), 0xff },
	{ CCI_REG8(0x3c09), 0xff },
	{ CCI_REG8(0x3c31), 0xff },
	{ CCI_REG8(0x3c32), 0xff },
};

/*
 * S5K4HA, from a 19.2 MHz MCLK: 278.4 MHz pixel clock, 4 lanes at 792 Mbps;
 * full readout, no binning, RAW10
 */
static const struct cci_reg_sequence s5k4ha_common[] = {
	{ CCI_REG8(0x0136), 0x13 },
	{ CCI_REG8(0x0137), 0x34 },
	{ CCI_REG8(0x0301), 0x04 },
	{ CCI_REG8(0x0305), 0x04 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0x74 },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x030d), 0x04 },
	{ CCI_REG8(0x030e), 0x00 },
	{ CCI_REG8(0x030f), 0xa5 },
	{ CCI_REG8(0x3c17), 0x00 },
	{ CCI_REG8(0x0381), 0x01 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0385), 0x01 },
	{ CCI_REG8(0x0387), 0x01 },
	{ CCI_REG8(0x0900), 0x00 },
	{ CCI_REG8(0x0901), 0x00 },
	{ CCI_REG8(0x0200), 0x0d },
	{ CCI_REG8(0x0201), 0xd8 },
	{ CCI_REG8(0x0820), 0x03 },
	{ CCI_REG8(0x0821), 0x18 },
	{ CCI_REG8(0x0822), 0x00 },
	{ CCI_REG8(0x0823), 0x00 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
	{ CCI_REG8(0x0114), 0x03 },
	{ CCI_REG8(0x3929), 0x3f },
	{ CCI_REG8(0x3941), 0x0b },
	{ CCI_REG8(0x3942), 0x41 },
};

static const struct cci_reg_sequence s5k4ha_3264x2448_mode[] = {
	{ CCI_REG8(0x0340), 0x09 },
	{ CCI_REG8(0x0341), 0xd4 },
	{ CCI_REG8(0x0342), 0x0e },
	{ CCI_REG8(0x0343), 0x68 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x08 },
	{ CCI_REG8(0x0348), 0x0c },
	{ CCI_REG8(0x0349), 0xc7 },
	{ CCI_REG8(0x034a), 0x09 },
	{ CCI_REG8(0x034b), 0x97 },
	{ CCI_REG8(0x034c), 0x0c },
	{ CCI_REG8(0x034d), 0xc0 },
	{ CCI_REG8(0x034e), 0x09 },
	{ CCI_REG8(0x034f), 0x90 },
};

static const struct cci_reg_sequence s5k4ha_3264x1836_mode[] = {
	{ CCI_REG8(0x0340), 0x09 },
	{ CCI_REG8(0x0341), 0xd4 },
	{ CCI_REG8(0x0342), 0x0e },
	{ CCI_REG8(0x0343), 0x68 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x08 },
	{ CCI_REG8(0x0346), 0x01 },
	{ CCI_REG8(0x0347), 0x3a },
	{ CCI_REG8(0x0348), 0x0c },
	{ CCI_REG8(0x0349), 0xc7 },
	{ CCI_REG8(0x034a), 0x08 },
	{ CCI_REG8(0x034b), 0x65 },
	{ CCI_REG8(0x034c), 0x0c },
	{ CCI_REG8(0x034d), 0xc0 },
	{ CCI_REG8(0x034e), 0x07 },
	{ CCI_REG8(0x034f), 0x2c },
};

static const struct s5k4ha_mode s5k4ha_modes[] = {
	{
		.width = 3264,
		.height = 2448,
		.hts = 3688,
		.vts = 2516,
		.exposure = 2516 - S5K4HA_EXPOSURE_MARGIN,
		.crop = { .left = 8, .top = 8, .width = 3264, .height = 2448 },
		.reg_list = {
			.regs = s5k4ha_3264x2448_mode,
			.num_regs = ARRAY_SIZE(s5k4ha_3264x2448_mode),
		},
	},
	{
		.width = 3264,
		.height = 1836,
		.hts = 3688,
		.vts = 2516,
		.exposure = 2516 - S5K4HA_EXPOSURE_MARGIN,
		.crop = { .left = 8, .top = 314, .width = 3264, .height = 1836 },
		.reg_list = {
			.regs = s5k4ha_3264x1836_mode,
			.num_regs = ARRAY_SIZE(s5k4ha_3264x1836_mode),
		},
	},
};

/* S5K5E9: the Galaxy Tab S6's module */
static const struct cci_reg_sequence s5k5e9_init[] = {
	{ CCI_REG8(0x0100), 0x00 },
	{ CCI_REG8(0x0a02), 0x3f },
	{ CCI_REG8(0x3b45), 0x01 },
	{ CCI_REG8(0x3290), 0x10 },
	{ CCI_REG8(0x0b05), 0x01 },
	{ CCI_REG8(0x3069), 0x87 },
	{ CCI_REG8(0x3074), 0x06 },
	{ CCI_REG8(0x3075), 0x2f },
	{ CCI_REG8(0x301f), 0x20 },
	{ CCI_REG8(0x306b), 0x9a },
	{ CCI_REG8(0x3091), 0x16 },
	{ CCI_REG8(0x306e), 0x71 },
	{ CCI_REG8(0x306f), 0x28 },
	{ CCI_REG8(0x306d), 0x08 },
	{ CCI_REG8(0x3084), 0x16 },
	{ CCI_REG8(0x3070), 0x0f },
	{ CCI_REG8(0x306a), 0x79 },
	{ CCI_REG8(0x30b0), 0xff },
	{ CCI_REG8(0x30c2), 0x05 },
	{ CCI_REG8(0x30c4), 0x06 },
	{ CCI_REG8(0x3012), 0x4e },
	{ CCI_REG8(0x3080), 0x08 },
	{ CCI_REG8(0x3083), 0x14 },
	{ CCI_REG8(0x3200), 0x01 },
	{ CCI_REG8(0x3081), 0x07 },
	{ CCI_REG8(0x307b), 0x85 },
	{ CCI_REG8(0x307a), 0x0a },
	{ CCI_REG8(0x3079), 0x0a },
	{ CCI_REG8(0x308a), 0x20 },
	{ CCI_REG8(0x308b), 0x08 },
	{ CCI_REG8(0x308c), 0x0b },
	{ CCI_REG8(0x392f), 0x01 },
	{ CCI_REG8(0x3930), 0x00 },
	{ CCI_REG8(0x3924), 0x7f },
	{ CCI_REG8(0x3925), 0xfd },
	{ CCI_REG8(0x3c08), 0xff },
	{ CCI_REG8(0x3c09), 0xff },
	{ CCI_REG8(0x3c31), 0xff },
	{ CCI_REG8(0x3c32), 0xff },
};

/*
 * S5K5E9, from a 19.2 MHz MCLK: 189.87 MHz pixel clock, 2 lanes at
 * 897.6 Mbps; full readout, no binning, RAW10
 */
static const struct cci_reg_sequence s5k5e9_common[] = {
	{ CCI_REG8(0x0136), 0x13 },
	{ CCI_REG8(0x0137), 0x33 },
	{ CCI_REG8(0x0301), 0x06 },
	{ CCI_REG8(0x0305), 0x03 },
	{ CCI_REG8(0x0306), 0x00 },
	{ CCI_REG8(0x0307), 0x59 },
	{ CCI_REG8(0x3c1f), 0x00 },
	{ CCI_REG8(0x030d), 0x04 },
	{ CCI_REG8(0x030e), 0x00 },
	{ CCI_REG8(0x030f), 0xbb },
	{ CCI_REG8(0x3c17), 0x00 },
	{ CCI_REG8(0x0381), 0x01 },
	{ CCI_REG8(0x0383), 0x01 },
	{ CCI_REG8(0x0385), 0x01 },
	{ CCI_REG8(0x0387), 0x01 },
	{ CCI_REG8(0x0900), 0x00 },
	{ CCI_REG8(0x0901), 0x00 },
	{ CCI_REG8(0x0200), 0x0b },
	{ CCI_REG8(0x0201), 0x9c },
	{ CCI_REG8(0x0820), 0x03 },
	{ CCI_REG8(0x0821), 0x81 },
	{ CCI_REG8(0x0822), 0x00 },
	{ CCI_REG8(0x0823), 0x00 },
	{ CCI_REG8(0x0112), 0x0a },
	{ CCI_REG8(0x0113), 0x0a },
	{ CCI_REG8(0x0114), 0x01 },
	{ CCI_REG8(0x3929), 0x0f },
	{ CCI_REG8(0x30b8), 0x2e },
	{ CCI_REG8(0x30ba), 0x36 },
	{ CCI_REG8(0x3941), 0x0b },
	{ CCI_REG8(0x3942), 0x41 },
	{ CCI_REG8(0x3400), 0x01 },
	{ CCI_REG8(0x3c0f), 0x01 },
};

static const struct cci_reg_sequence s5k5e9_2576x1932_mode[] = {
	{ CCI_REG8(0x0340), 0x07 },
	{ CCI_REG8(0x0341), 0xee },
	{ CCI_REG8(0x0342), 0x0c },
	{ CCI_REG8(0x0343), 0x28 },
	{ CCI_REG8(0x0344), 0x00 },
	{ CCI_REG8(0x0345), 0x10 },
	{ CCI_REG8(0x0346), 0x00 },
	{ CCI_REG8(0x0347), 0x0e },
	{ CCI_REG8(0x0348), 0x0a },
	{ CCI_REG8(0x0349), 0x1f },
	{ CCI_REG8(0x034a), 0x07 },
	{ CCI_REG8(0x034b), 0x99 },
	{ CCI_REG8(0x034c), 0x0a },
	{ CCI_REG8(0x034d), 0x10 },
	{ CCI_REG8(0x034e), 0x07 },
	{ CCI_REG8(0x034f), 0x8c },
};

static const struct s5k4ha_mode s5k5e9_modes[] = {
	{
		.width = 2576,
		.height = 1932,
		.hts = 3112,
		.vts = 2030,
		.exposure = 2030 - S5K5E9_EXPOSURE_MARGIN,
		.crop = { .left = 16, .top = 14, .width = 2576, .height = 1932 },
		.reg_list = {
			.regs = s5k5e9_2576x1932_mode,
			.num_regs = ARRAY_SIZE(s5k5e9_2576x1932_mode),
		},
	},
};

static const struct s5k4ha_model s5k4ha_model = {
	.name = "S5K4HA",
	.devname = "s5k4ha",
	.chip_id = S5K4HA_CHIP_ID,
	.lanes = 4,
	.link_freq = 396000000,
	.pixel_rate = 278400000,
	.exposure_margin = S5K4HA_EXPOSURE_MARGIN,
	.array_width = 3280,
	.array_height = 2464,
	.init = { s5k4ha_init, ARRAY_SIZE(s5k4ha_init) },
	.common = { s5k4ha_common, ARRAY_SIZE(s5k4ha_common) },
	.modes = s5k4ha_modes,
	.num_modes = ARRAY_SIZE(s5k4ha_modes),
};

static const struct s5k4ha_model s5k5e9_model = {
	.name = "S5K5E9",
	.devname = "s5k5e9",
	.chip_id = S5K5E9_CHIP_ID,
	.lanes = 2,
	.link_freq = 448800000,
	.pixel_rate = 189866667,
	.exposure_margin = S5K5E9_EXPOSURE_MARGIN,
	.array_width = 2608,
	.array_height = 1960,
	.init = { s5k5e9_init, ARRAY_SIZE(s5k5e9_init) },
	.common = { s5k5e9_common, ARRAY_SIZE(s5k5e9_common) },
	.modes = s5k5e9_modes,
	.num_modes = ARRAY_SIZE(s5k5e9_modes),
};

static int s5k4ha_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5k4ha *s5k4ha = container_of(ctrl->handler, struct s5k4ha,
					     ctrl_handler);
	const struct s5k4ha_mode *mode = s5k4ha->mode;
	s64 exposure_max;
	int ret;

	/* Propagate change of current control to all related controls */
	switch (ctrl->id) {
	case V4L2_CID_HFLIP:
	case V4L2_CID_VFLIP:
		/* The orientation settings are applied along with streaming */
		return 0;
	case V4L2_CID_VBLANK:
		/* Update max exposure while meeting expected vblanking */
		exposure_max = mode->height + ctrl->val -
			       s5k4ha->model->exposure_margin;
		__v4l2_ctrl_modify_range(s5k4ha->exposure,
					 s5k4ha->exposure->minimum,
					 exposure_max,
					 s5k4ha->exposure->step,
					 s5k4ha->exposure->default_value);
		break;
	}

	/* V4L2 controls are applied, when sensor is powered up for streaming */
	if (!pm_runtime_get_if_active(s5k4ha->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_ANALOGUE_GAIN:
		ret = cci_write(s5k4ha->regmap, S5K4HA_REG_AGAIN, ctrl->val,
				NULL);
		break;
	case V4L2_CID_EXPOSURE:
		ret = cci_write(s5k4ha->regmap, S5K4HA_REG_EXPOSURE, ctrl->val,
				NULL);
		break;
	case V4L2_CID_VBLANK:
		ret = cci_write(s5k4ha->regmap, S5K4HA_REG_VTS,
				ctrl->val + mode->height, NULL);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = cci_write(s5k4ha->regmap, S5K4HA_REG_TEST_PATTERN,
				ctrl->val, NULL);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(s5k4ha->dev);

	return ret;
}

static const struct v4l2_ctrl_ops s5k4ha_ctrl_ops = {
	.s_ctrl = s5k4ha_set_ctrl,
};

static int s5k4ha_init_controls(struct s5k4ha *s5k4ha)
{
	struct v4l2_ctrl_handler *ctrl_hdlr = &s5k4ha->ctrl_handler;
	const struct s5k4ha_mode *mode = s5k4ha->mode;
	u64 pixel_rate = s5k4ha->model->pixel_rate;
	s64 hblank, vblank, exposure_max;
	struct v4l2_fwnode_device_properties props;
	int ret;

	v4l2_ctrl_handler_init(ctrl_hdlr, 11);

	s5k4ha->link_freq = v4l2_ctrl_new_int_menu(ctrl_hdlr, &s5k4ha_ctrl_ops,
						   V4L2_CID_LINK_FREQ, 0, 0,
						   s5k4ha->link_freq_menu);
	if (s5k4ha->link_freq)
		s5k4ha->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	s5k4ha->pixel_rate = v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops,
					       V4L2_CID_PIXEL_RATE,
					       pixel_rate, pixel_rate, 1,
					       pixel_rate);

	hblank = mode->hts - mode->width;
	s5k4ha->hblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops,
					   V4L2_CID_HBLANK, hblank,
					   hblank, 1, hblank);
	if (s5k4ha->hblank)
		s5k4ha->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	vblank = mode->vts - mode->height;
	s5k4ha->vblank = v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops,
					   V4L2_CID_VBLANK, vblank,
					   S5K4HA_VTS_MAX - mode->height, 1,
					   vblank);

	v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5K4HA_AGAIN_MIN, S5K4HA_AGAIN_MAX,
			  S5K4HA_AGAIN_STEP, S5K4HA_AGAIN_DEFAULT);

	exposure_max = mode->vts - s5k4ha->model->exposure_margin;
	s5k4ha->exposure = v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops,
					     V4L2_CID_EXPOSURE,
					     S5K4HA_EXPOSURE_MIN,
					     exposure_max,
					     S5K4HA_EXPOSURE_STEP,
					     mode->exposure);

	v4l2_ctrl_new_std_menu_items(ctrl_hdlr, &s5k4ha_ctrl_ops,
				     V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5k4ha_test_pattern_menu) - 1,
				     0, 0, s5k4ha_test_pattern_menu);

	s5k4ha->hflip = v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops,
					  V4L2_CID_HFLIP, 0, 1, 1, 0);
	if (s5k4ha->hflip)
		s5k4ha->hflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	s5k4ha->vflip = v4l2_ctrl_new_std(ctrl_hdlr, &s5k4ha_ctrl_ops,
					  V4L2_CID_VFLIP, 0, 1, 1, 0);
	if (s5k4ha->vflip)
		s5k4ha->vflip->flags |= V4L2_CTRL_FLAG_MODIFY_LAYOUT;

	ret = v4l2_fwnode_device_parse(s5k4ha->dev, &props);
	if (ret)
		goto error_free_hdlr;

	ret = v4l2_ctrl_new_fwnode_properties(ctrl_hdlr, &s5k4ha_ctrl_ops,
					      &props);
	if (ret)
		goto error_free_hdlr;

	if (ctrl_hdlr->error) {
		ret = ctrl_hdlr->error;
		goto error_free_hdlr;
	}

	s5k4ha->sd.ctrl_handler = ctrl_hdlr;

	return 0;

error_free_hdlr:
	v4l2_ctrl_handler_free(ctrl_hdlr);

	return ret;
}

static int s5k4ha_enable_streams(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state, u32 pad,
				 u64 streams_mask)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	const struct s5k4ha_model *model = s5k4ha->model;
	const struct s5k4ha_reg_list *reg_list = &s5k4ha->mode->reg_list;
	int ret;

	ret = pm_runtime_resume_and_get(s5k4ha->dev);
	if (ret)
		return ret;

	ret = cci_multi_reg_write(s5k4ha->regmap, model->init.regs,
				  model->init.num_regs, NULL);
	cci_multi_reg_write(s5k4ha->regmap, model->common.regs,
			    model->common.num_regs, &ret);
	cci_multi_reg_write(s5k4ha->regmap, reg_list->regs,
			    reg_list->num_regs, &ret);
	if (ret)
		goto error;

	ret = __v4l2_ctrl_handler_setup(s5k4ha->sd.ctrl_handler);

	cci_write(s5k4ha->regmap, S5K4HA_REG_ORIENTATION,
		  (s5k4ha->vflip->val ? S5K4HA_VFLIP : 0) |
		  (s5k4ha->hflip->val ? S5K4HA_HFLIP : 0), &ret);
	cci_write(s5k4ha->regmap, S5K4HA_REG_MODE_SELECT,
		  S5K4HA_MODE_STREAMING, &ret);
	if (ret)
		goto error;

	return 0;

error:
	dev_err(s5k4ha->dev, "failed to start streaming: %d\n", ret);
	pm_runtime_put_autosuspend(s5k4ha->dev);

	return ret;
}

static int s5k4ha_disable_streams(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *state, u32 pad,
				  u64 streams_mask)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	const struct s5k4ha_mode *mode = s5k4ha->mode;
	u64 frame_us, val = 0;
	int ret;

	ret = cci_write(s5k4ha->regmap, S5K4HA_REG_MODE_SELECT, 0, NULL);
	if (ret) {
		dev_err(s5k4ha->dev, "failed to stop streaming: %d\n", ret);
		goto out;
	}

	/*
	 * As Samsung's driver: the frame ends, and the sensor is in standby.
	 * Long exposures make frames of close to a second.
	 */
	frame_us = div64_u64((u64)(mode->height + s5k4ha->vblank->val) *
			     mode->hts * USEC_PER_SEC,
			     s5k4ha->model->pixel_rate);
	ret = read_poll_timeout(cci_read, ret,
				ret || val == S5K4HA_FRAME_COUNT_STANDBY,
				USEC_PER_MSEC,
				frame_us + 200 * USEC_PER_MSEC, false,
				s5k4ha->regmap, S5K4HA_REG_FRAME_COUNT, &val,
				NULL);
	if (ret)
		dev_warn(s5k4ha->dev, "no standby after streaming: %d\n", ret);

out:
	pm_runtime_put_autosuspend(s5k4ha->dev);

	return ret;
}

static u32 s5k4ha_get_format_code(struct s5k4ha *s5k4ha)
{
	unsigned int i;

	i = (s5k4ha->vflip->val ? 2 : 0) | (s5k4ha->hflip->val ? 1 : 0);

	return s5k4ha_mbus_formats[i];
}

static void s5k4ha_update_pad_format(struct s5k4ha *s5k4ha,
				     const struct s5k4ha_mode *mode,
				     struct v4l2_mbus_framefmt *fmt)
{
	fmt->code = s5k4ha_get_format_code(s5k4ha);
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
	fmt->ycbcr_enc = V4L2_YCBCR_ENC_DEFAULT;
	fmt->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	fmt->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5k4ha_set_pad_format(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *state,
				 struct v4l2_subdev_format *fmt)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	const struct s5k4ha_model *model = s5k4ha->model;
	s64 hblank, vblank, exposure_max;
	const struct s5k4ha_mode *mode;

	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE &&
	    v4l2_subdev_is_streaming(sd))
		return -EBUSY;

	mode = v4l2_find_nearest_size(model->modes, model->num_modes,
				      width, height,
				      fmt->format.width, fmt->format.height);

	s5k4ha_update_pad_format(s5k4ha, mode, &fmt->format);

	/* Format code could be updated with respect to flip controls */
	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY || s5k4ha->mode == mode)
		goto set_format;

	/* Update limits and set FPS and exposure to default values */
	hblank = mode->hts - mode->width;
	__v4l2_ctrl_modify_range(s5k4ha->hblank, hblank, hblank, 1, hblank);

	vblank = mode->vts - mode->height;
	__v4l2_ctrl_modify_range(s5k4ha->vblank, vblank,
				 S5K4HA_VTS_MAX - mode->height, 1, vblank);
	__v4l2_ctrl_s_ctrl(s5k4ha->vblank, vblank);

	exposure_max = mode->vts - s5k4ha->model->exposure_margin;
	__v4l2_ctrl_modify_range(s5k4ha->exposure, S5K4HA_EXPOSURE_MIN,
				 exposure_max, S5K4HA_EXPOSURE_STEP,
				 mode->exposure);
	__v4l2_ctrl_s_ctrl(s5k4ha->exposure, mode->exposure);

	if (s5k4ha->sd.ctrl_handler->error)
		return s5k4ha->sd.ctrl_handler->error;

	s5k4ha->mode = mode;

set_format:
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;

	return 0;
}

static int s5k4ha_enum_mbus_code(struct v4l2_subdev *sd,
				 struct v4l2_subdev_state *sd_state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);

	/* Media bus code index is constant, but code formats are not */
	if (code->index > 0)
		return -EINVAL;

	code->code = s5k4ha_get_format_code(s5k4ha);

	return 0;
}

static int s5k4ha_enum_frame_size(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *sd_state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	const struct s5k4ha_model *model = s5k4ha->model;

	if (fse->index >= model->num_modes)
		return -EINVAL;

	if (fse->code != s5k4ha_get_format_code(s5k4ha))
		return -EINVAL;

	fse->min_width = model->modes[fse->index].width;
	fse->max_width = fse->min_width;
	fse->min_height = model->modes[fse->index].height;
	fse->max_height = fse->min_height;

	return 0;
}

static int s5k4ha_get_selection(struct v4l2_subdev *sd,
				struct v4l2_subdev_state *sd_state,
				struct v4l2_subdev_selection *sel)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	const struct s5k4ha_model *model = s5k4ha->model;

	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
		sel->r = s5k4ha->mode->crop;
		return 0;
	case V4L2_SEL_TGT_NATIVE_SIZE:
	case V4L2_SEL_TGT_CROP_BOUNDS:
	case V4L2_SEL_TGT_CROP_DEFAULT:
		sel->r.left = 0;
		sel->r.top = 0;
		sel->r.width = model->array_width;
		sel->r.height = model->array_height;
		return 0;
	default:
		return -EINVAL;
	}
}

static int s5k4ha_init_state(struct v4l2_subdev *sd,
			     struct v4l2_subdev_state *state)
{
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.pad = 0,
		.format = {
			/* Media bus code depends on current flip controls */
			.width = s5k4ha->mode->width,
			.height = s5k4ha->mode->height,
		},
	};

	s5k4ha_set_pad_format(sd, state, &fmt);

	return 0;
}

static const struct v4l2_subdev_video_ops s5k4ha_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5k4ha_pad_ops = {
	.set_fmt = s5k4ha_set_pad_format,
	.get_fmt = v4l2_subdev_get_fmt,
	.get_selection = s5k4ha_get_selection,
	.enum_mbus_code = s5k4ha_enum_mbus_code,
	.enum_frame_size = s5k4ha_enum_frame_size,
	.enable_streams = s5k4ha_enable_streams,
	.disable_streams = s5k4ha_disable_streams,
};

static const struct v4l2_subdev_ops s5k4ha_subdev_ops = {
	.video = &s5k4ha_video_ops,
	.pad = &s5k4ha_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5k4ha_internal_ops = {
	.init_state = s5k4ha_init_state,
};

static const struct media_entity_operations s5k4ha_subdev_entity_ops = {
	.link_validate = v4l2_subdev_link_validate,
};

static int s5k4ha_identify_sensor(struct s5k4ha *s5k4ha)
{
	u64 val;
	int ret;

	ret = cci_read(s5k4ha->regmap, S5K4HA_REG_CHIP_ID, &val, NULL);
	if (ret) {
		dev_err(s5k4ha->dev, "failed to read chip id: %d\n", ret);
		return ret;
	}

	if (val != s5k4ha->model->chip_id) {
		dev_err(s5k4ha->dev, "chip id mismatch: %x!=%llx\n",
			s5k4ha->model->chip_id, val);
		return -ENODEV;
	}

	return 0;
}

static int s5k4ha_check_hwcfg(struct s5k4ha *s5k4ha)
{
	struct fwnode_handle *fwnode = dev_fwnode(s5k4ha->dev), *ep;
	struct v4l2_fwnode_endpoint bus_cfg = {
		.bus_type = V4L2_MBUS_CSI2_DPHY,
	};
	unsigned long freq_bitmap;
	int ret;

	if (!fwnode)
		return -ENODEV;

	ep = fwnode_graph_get_next_endpoint(fwnode, NULL);
	if (!ep)
		return -EINVAL;

	ret = v4l2_fwnode_endpoint_alloc_parse(ep, &bus_cfg);
	fwnode_handle_put(ep);
	if (ret)
		return ret;

	if (bus_cfg.bus.mipi_csi2.num_data_lanes != s5k4ha->model->lanes) {
		dev_err(s5k4ha->dev, "Invalid number of data lanes: %u\n",
			bus_cfg.bus.mipi_csi2.num_data_lanes);
		ret = -EINVAL;
		goto endpoint_free;
	}

	ret = v4l2_link_freq_to_bitmap(s5k4ha->dev, bus_cfg.link_frequencies,
				       bus_cfg.nr_of_link_frequencies,
				       s5k4ha->link_freq_menu,
				       ARRAY_SIZE(s5k4ha->link_freq_menu),
				       &freq_bitmap);

endpoint_free:
	v4l2_fwnode_endpoint_free(&bus_cfg);

	return ret;
}

/*
 * As Samsung's modules: I/O, then analogue (and digital) power, then the
 * clock, and the reset released last
 */
static int s5k4ha_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	unsigned int i;
	int ret;

	for (i = 0; i < S5K4HA_NUM_SUPPLIES; i++) {
		ret = regulator_enable(s5k4ha->supplies[i].consumer);
		if (ret)
			goto disable_regulators;
		usleep_range(USEC_PER_MSEC, 2 * USEC_PER_MSEC);
	}

	ret = clk_prepare_enable(s5k4ha->mclk);
	if (ret)
		goto disable_regulators;

	usleep_range(USEC_PER_MSEC, 2 * USEC_PER_MSEC);
	gpiod_set_value_cansleep(s5k4ha->reset_gpio, 0);
	usleep_range(10 * USEC_PER_MSEC, 15 * USEC_PER_MSEC);

	return 0;

disable_regulators:
	while (i--)
		regulator_disable(s5k4ha->supplies[i].consumer);

	return ret;
}

static int s5k4ha_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);
	unsigned int i;

	gpiod_set_value_cansleep(s5k4ha->reset_gpio, 1);
	clk_disable_unprepare(s5k4ha->mclk);

	for (i = S5K4HA_NUM_SUPPLIES; i--;)
		regulator_disable(s5k4ha->supplies[i].consumer);

	return 0;
}

static int s5k4ha_probe(struct i2c_client *client)
{
	struct s5k4ha *s5k4ha;
	unsigned long freq;
	unsigned int i;
	int ret;

	s5k4ha = devm_kzalloc(&client->dev, sizeof(*s5k4ha), GFP_KERNEL);
	if (!s5k4ha)
		return -ENOMEM;

	s5k4ha->dev = &client->dev;
	s5k4ha->model = device_get_match_data(&client->dev);
	if (!s5k4ha->model)
		return -ENODEV;
	s5k4ha->link_freq_menu[0] = s5k4ha->model->link_freq;

	v4l2_i2c_subdev_init(&s5k4ha->sd, client, &s5k4ha_subdev_ops);
	v4l2_i2c_subdev_set_name(&s5k4ha->sd, client, s5k4ha->model->devname,
				 NULL);

	s5k4ha->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s5k4ha->regmap))
		return dev_err_probe(s5k4ha->dev, PTR_ERR(s5k4ha->regmap),
				     "failed to init CCI\n");

	s5k4ha->mclk = devm_v4l2_sensor_clk_get(s5k4ha->dev, NULL);
	if (IS_ERR(s5k4ha->mclk))
		return dev_err_probe(s5k4ha->dev, PTR_ERR(s5k4ha->mclk),
				     "failed to get MCLK clock\n");

	freq = clk_get_rate(s5k4ha->mclk);
	if (freq != S5K4HA_MCLK_FREQ_19M2)
		return dev_err_probe(s5k4ha->dev, -EINVAL,
				     "MCLK clock frequency %lu is not supported\n",
				     freq);

	ret = s5k4ha_check_hwcfg(s5k4ha);
	if (ret)
		return dev_err_probe(s5k4ha->dev, ret,
				     "failed to check HW configuration\n");

	s5k4ha->reset_gpio = devm_gpiod_get_optional(s5k4ha->dev, "reset",
						     GPIOD_OUT_HIGH);
	if (IS_ERR(s5k4ha->reset_gpio))
		return dev_err_probe(s5k4ha->dev, PTR_ERR(s5k4ha->reset_gpio),
				     "cannot get reset GPIO\n");

	for (i = 0; i < S5K4HA_NUM_SUPPLIES; i++)
		s5k4ha->supplies[i].supply = s5k4ha_supply_names[i];

	ret = devm_regulator_bulk_get(s5k4ha->dev, S5K4HA_NUM_SUPPLIES,
				      s5k4ha->supplies);
	if (ret)
		return dev_err_probe(s5k4ha->dev, ret,
				     "failed to get supply regulators\n");

	/* The sensor must be powered on to read the CHIP_ID register */
	ret = s5k4ha_power_on(s5k4ha->dev);
	if (ret)
		return ret;

	ret = s5k4ha_identify_sensor(s5k4ha);
	if (ret) {
		dev_err_probe(s5k4ha->dev, ret, "failed to find sensor\n");
		goto power_off;
	}

	s5k4ha->mode = &s5k4ha->model->modes[0];
	ret = s5k4ha_init_controls(s5k4ha);
	if (ret) {
		dev_err_probe(s5k4ha->dev, ret, "failed to init controls\n");
		goto power_off;
	}

	s5k4ha->sd.state_lock = s5k4ha->ctrl_handler.lock;
	s5k4ha->sd.internal_ops = &s5k4ha_internal_ops;
	s5k4ha->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s5k4ha->sd.entity.ops = &s5k4ha_subdev_entity_ops;
	s5k4ha->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s5k4ha->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&s5k4ha->sd.entity, 1, &s5k4ha->pad);
	if (ret) {
		dev_err_probe(s5k4ha->dev, ret,
			      "failed to init media entity pads\n");
		goto v4l2_ctrl_handler_free;
	}

	ret = v4l2_subdev_init_finalize(&s5k4ha->sd);
	if (ret < 0) {
		dev_err_probe(s5k4ha->dev, ret,
			      "failed to initialize the subdevice\n");
		goto media_entity_cleanup;
	}

	pm_runtime_set_active(s5k4ha->dev);
	pm_runtime_enable(s5k4ha->dev);

	ret = v4l2_async_register_subdev_sensor(&s5k4ha->sd);
	if (ret < 0) {
		dev_err_probe(s5k4ha->dev, ret,
			      "failed to register V4L2 subdev\n");
		goto subdev_cleanup;
	}

	pm_runtime_set_autosuspend_delay(s5k4ha->dev, 1000);
	pm_runtime_use_autosuspend(s5k4ha->dev);
	pm_runtime_idle(s5k4ha->dev);

	dev_dbg(s5k4ha->dev, "%s found\n", s5k4ha->model->name);

	return 0;

subdev_cleanup:
	v4l2_subdev_cleanup(&s5k4ha->sd);
	pm_runtime_disable(s5k4ha->dev);
	pm_runtime_set_suspended(s5k4ha->dev);

media_entity_cleanup:
	media_entity_cleanup(&s5k4ha->sd.entity);

v4l2_ctrl_handler_free:
	v4l2_ctrl_handler_free(s5k4ha->sd.ctrl_handler);

power_off:
	s5k4ha_power_off(s5k4ha->dev);

	return ret;
}

static void s5k4ha_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5k4ha *s5k4ha = to_s5k4ha(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(sd->ctrl_handler);
	pm_runtime_disable(s5k4ha->dev);

	if (!pm_runtime_status_suspended(s5k4ha->dev)) {
		s5k4ha_power_off(s5k4ha->dev);
		pm_runtime_set_suspended(s5k4ha->dev);
	}
}

static DEFINE_RUNTIME_DEV_PM_OPS(s5k4ha_pm_ops, s5k4ha_power_off,
				 s5k4ha_power_on, NULL);

static const struct of_device_id s5k4ha_of_match[] = {
	{ .compatible = "samsung,s5k4ha", .data = &s5k4ha_model },
	{ .compatible = "samsung,s5k5e9", .data = &s5k5e9_model },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, s5k4ha_of_match);

static struct i2c_driver s5k4ha_i2c_driver = {
	.driver = {
		.name = "s5k4ha",
		.pm = pm_ptr(&s5k4ha_pm_ops),
		.of_match_table = s5k4ha_of_match,
	},
	.probe = s5k4ha_probe,
	.remove = s5k4ha_remove,
};
module_i2c_driver(s5k4ha_i2c_driver);

MODULE_DESCRIPTION("Samsung S5K4HA and S5K5E9 image sensor driver");
MODULE_LICENSE("GPL");
