// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5705 fuel gauge
 *
 * The SM5705's fuel gauge has an I2C address of its own, often on another
 * bus than the rest of the PMIC. It runs its own algorithm on a model of
 * the battery, which has to be loaded into it once: it keeps it while it
 * has power, which it takes from the battery, so the model the bootloader
 * or another kernel loaded stays across reboots. After the battery was
 * disconnected, or its protection cut it off, the model is gone: this driver
 * then loads the one from the device tree, if there is one, the way Samsung's
 * does, also when the gauge loses it while the system runs. It leaves a gauge
 * that has a model alone. With none, the state of charge is unknown.
 *
 * The model is for a battery and a gauge at 25 degrees. Every half minute, as
 * Samsung's driver does, this one corrects the gauge's calibration for their
 * temperatures and for the current, and sets the resistance that the gauge
 * takes the battery to have, for the state of charge to reach 0 as the
 * voltage does. When the state of charge changed, it tells userspace. It
 * averages the current then, too, for how long a charge takes.
 *
 * The gauge doesn't measure the battery's temperature: a thermistor in the
 * battery does, through an ADC of the board's (an IIO channel), if there
 * is one. Against the battery's temperature limits, from the device tree,
 * it gives the battery's health.
 *
 * With its interrupt, the gauge wakes the system when the battery's voltage
 * falls too low, for userspace to shut down. In deep cold the voltage
 * collapses long before the state of charge is at 0: the driver then reports
 * the battery as empty, as Samsung's does. In suspend, the gauge also wakes
 * the system as the state of charge gets low, so that userspace doesn't have
 * to check it often.
 *
 * The register formats are those of Samsung's driver for the Galaxy Tab S6
 * (SM-T860).
 */

#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/limits.h>
#include <linux/math.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

#define SM5705_FG_REG_DEVICE_ID		0x00
#define SM5705_FG_REG_CNTL		0x01
#define SM5705_FG_CNTL_MIX_MODE		BIT(15)	/* current and voltage */
#define SM5705_FG_CNTL_MEASURE_TEMP	BIT(14)	/* the gauge's own */
#define SM5705_FG_CNTL_MANUAL_RS	BIT(11)	/* takes RS_MAN */
#define SM5705_FG_CNTL_MANUAL_OCV	BIT(10)	/* starts from IOCV_MAN */
#define SM5705_FG_CNTL_ALARMS		GENMASK(3, 0)
#define SM5705_FG_REG_INT		0x02	/* cleared by reading it */
#define SM5705_FG_REG_INT_MASK		0x03
#define SM5705_FG_REG_STATUS		0x04
#define SM5705_FG_ALARM_VOLTAGE		BIT(0)	/* in CNTL, INT and STATUS */
#define SM5705_FG_ALARM_SOC		BIT(3)
#define SM5705_FG_REG_SOC		0x05	/* percent, 8.8 */
#define SM5705_FG_REG_OCV		0x06	/* volts, 4.11 */
#define SM5705_FG_REG_VOLTAGE		0x07	/* volts, 3.11 */
#define SM5705_FG_REG_CURRENT		0x08	/* amperes, sign and 2.11 */
#define SM5705_FG_REG_TEMP		0x09	/* degrees, sign and 7.8 */
#define SM5705_FG_REG_SOC_CYCLE		0x0a
#define SM5705_FG_REG_V_ALARM		0x0c	/* volts, 8.8 */
#define SM5705_FG_REG_SOC_ALARM		0x0e	/* percent, 8.8 */
#define SM5705_FG_REG_OP_STATUS		0x10
#define SM5705_FG_OP_STATUS_MODEL	BIT(4)	/* a battery model is loaded */
#define SM5705_FG_REG_TOPOFF_SOC	0x12
#define SM5705_FG_REG_PARAM_CTRL	0x13
#define SM5705_FG_PARAM_UNLOCK		0x3700
#define SM5705_FG_PARAM_LOCK		0x0000
#define SM5705_FG_PARAM_TABLE_LAST	(SM5705_FG_TABLE_LEN - 1)
#define SM5705_FG_REG_PARAM_RUN_UPDATE	0x14
#define SM5705_FG_REG_SOC_CYCLE_CFG	0x15
#define SM5705_FG_REG_VIT_PERIOD	0x1a
#define SM5705_FG_REG_MIX_RATE		0x1b
#define SM5705_FG_REG_MIX_INIT_BLANK	0x1c
#define SM5705_FG_REG_RCE0		0x20
#define SM5705_FG_REG_RCE1		0x21
#define SM5705_FG_REG_RCE2		0x22
#define SM5705_FG_REG_DTCD		0x23
#define SM5705_FG_REG_AUTO_RS_MAN	0x24
#define SM5705_FG_REG_RS_MIX_FACTOR	0x25
#define SM5705_FG_REG_RS_MAX		0x26
#define SM5705_FG_REG_RS_MIN		0x27
#define SM5705_FG_REG_RS_MAN		0x29
#define SM5705_FG_REG_IOCV_MAN		0x2e	/* volts, 4.11 */
#define SM5705_FG_REG_IOCV_STATUS	0x2f
#define SM5705_FG_IOCV_LATER		BIT(4)	/* the later samples are there */
#define SM5705_FG_IOCV_COUNT		GENMASK(3, 0)
/* Samples from when the gauge started: voltages, and currents 0x10 above */
#define SM5705_FG_REG_IOCV_FIRST	0x30
#define SM5705_FG_REG_IOCV_LATER	0x36
#define SM5705_FG_IOCV_SAMPLES		6
#define SM5705_FG_IOCV_TO_IOCI		0x10
#define SM5705_FG_IOCI_SIGN		BIT(14)
#define SM5705_FG_IOCI_MASK		GENMASK(13, 0)
#define SM5705_FG_REG_VOLT_CAL		0x50
#define SM5705_FG_REG_CURR_OFFSET	0x51
#define SM5705_FG_REG_CURR_P_SLOPE	0x52
#define SM5705_FG_REG_CURR_N_SLOPE	0x53
#define SM5705_FG_REG_MISC		0x90
#define SM5705_FG_REG_RESET		0x91
#define SM5705_FG_RESET_DONE		GENMASK(15, 12)	/* 0 until initialised */
#define SM5705_FG_RESET_MARK		0xa000
#define SM5705_FG_RESET_CODE		0x00a6
#define SM5705_FG_RESET_OTP_CODE	0x01a6	/* its factory settings too */
#define SM5705_FG_REG_TABLES		0xa0	/* voltages, then charges */
#define SM5705_FG_TABLE_LEN		16

#define SM5705_FG_OCV_MASK		GENMASK(14, 0)
#define SM5705_FG_VOLTAGE_MASK		GENMASK(13, 0)
#define SM5705_FG_CURRENT_MASK		GENMASK(12, 0)
#define SM5705_FG_CURRENT_SIGN		BIT(15)
#define SM5705_FG_TEMP_MASK		GENMASK(14, 0)
#define SM5705_FG_TEMP_SIGN		BIT(15)
#define SM5705_FG_SOC_CYCLE_MASK	GENMASK(9, 0)

/* VOLT_CAL: a slope above an offset; the offsets are a sign and 7 bits */
#define SM5705_FG_VOLT_CAL_SLOPE_ONE	0x100
#define SM5705_FG_VOLT_CAL_OFFSET	GENMASK(7, 0)
#define SM5705_FG_OFFSET_SIGN		BIT(7)
#define SM5705_FG_OFFSET_MAX		GENMASK(6, 0)

/* Below this, either way, the battery is neither charging nor discharging */
#define SM5705_FG_IDLE_CURRENT_UA	10000

/*
 * Below this, the battery isn't full any more: the charger charges it again
 * at a voltage, which by the battery's model it has at about 100%
 */
#define SM5705_FG_RECHARGE_PERCENT	98

/*
 * Samsung's low voltage alarm (battery0,v_alarm), the voltage at which it is
 * over, and the temperature, in tenths of a degree, below which it means an
 * empty battery
 */
#define SM5705_FG_ALARM_MV		3000
#define SM5705_FG_ALARM_OVER_UV		3400000
#define SM5705_FG_ALARM_EMPTY_DECIDEG	(-100)
/* For userspace to see the battery's state before the system suspends again */
#define SM5705_FG_ALARM_AWAKE_MS	5000

/*
 * In suspend, the state of charge to wake the system at, for Android's low
 * battery warning, and then at every percent below
 */
#define SM5705_FG_ALARM_SOC_PERCENT	15

/* How often the gauge is corrected: Samsung's */
#define SM5705_FG_UPDATE_MS		30000

/*
 * The average current is the mean of the last updates' currents, once there
 * are enough of them since a charger was plugged in or out. The current varies
 * much from one to the next.
 */
#define SM5705_FG_AVG_MIN		3
#define SM5705_FG_AVG_WINDOW		8

/*
 * Samsung's running corrections (battery0,* of its device tree for the
 * Galaxy Tab S6). Temperatures are in degrees, voltages in uV and currents
 * in uA.
 */
#define SM5705_FG_TEMP_STD		25	/* the model's */
#define SM5705_FG_CYCLE_CFG		0x7103	/* what counts as a cycle */
/* RS_MIX_FACTOR while charging or at a high load; otherwise the model's */
#define SM5705_FG_RS_MIX_LOADED		0x147
#define SM5705_FG_LOAD_UA		(-2000000)
#define SM5705_FG_CHARGING_UA		30000
/*
 * The voltage that the charge current adds on the way to the battery: a step
 * of VOLT_CAL's offset for each 130 mA
 */
#define SM5705_FG_CANCEL_MIN_UA		100000
#define SM5705_FG_CANCEL_STEP_UA	130000
/*
 * The battery is nearly empty below these voltages, warm and cold, and more
 * so 50 mV further down
 */
#define SM5705_FG_WARM			15
#define SM5705_FG_LOW_WARM_UV		3380000
#define SM5705_FG_LOW_COLD_UV		3320000
#define SM5705_FG_VERY_LOW_UV		50000
/*
 * With next to no current, or at the end of a charge, the battery's voltage
 * is close to its open-circuit voltage: if the gauge's is off by more, for
 * more than so many checks, and the voltage is steady, it is the gauge
 */
#define SM5705_FG_REST_UA		40000
#define SM5705_FG_TOPOFF_UA		350000
#define SM5705_FG_TOPOFF_PERCENT	15
#define SM5705_FG_OCV_OFF_UV		30000
#define SM5705_FG_OCV_OFF_CHECKS	5
#define SM5705_FG_OCV_STEADY_UV		15000

/* Up to this (some 50 mA), a current barely moves the battery's voltage */
#define SM5705_FG_IOCI_IDLE		0x67

/*
 * The registers of the battery's model, in the order that the device tree
 * gives their values in, after those of the two tables
 */
static const u8 sm5705_fg_model_regs[] = {
	SM5705_FG_REG_RCE0,
	SM5705_FG_REG_RCE1,
	SM5705_FG_REG_RCE2,
	SM5705_FG_REG_DTCD,
	SM5705_FG_REG_AUTO_RS_MAN,
	SM5705_FG_REG_VIT_PERIOD,
	/* Those after the tables */
	SM5705_FG_REG_RS_MIX_FACTOR,
	SM5705_FG_REG_RS_MAX,
	SM5705_FG_REG_RS_MIN,
	SM5705_FG_REG_MIX_RATE,
	SM5705_FG_REG_MIX_INIT_BLANK,
	SM5705_FG_REG_VOLT_CAL,
	SM5705_FG_REG_CURR_OFFSET,
	SM5705_FG_REG_CURR_P_SLOPE,
	SM5705_FG_REG_CURR_N_SLOPE,
	SM5705_FG_REG_MISC,
	SM5705_FG_REG_TOPOFF_SOC,
};

#define SM5705_FG_REGS_BEFORE_TABLES	6
#define SM5705_FG_TABLES_LEN		(2 * SM5705_FG_TABLE_LEN)
#define SM5705_FG_MODEL_LEN		(SM5705_FG_TABLES_LEN + \
					 ARRAY_SIZE(sm5705_fg_model_regs))

struct sm5705_fg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_battery_info *info;
	struct iio_channel *temp;	/* the battery's thermistor, if any */
	struct mutex lock;	/* the loading of the model */
	struct delayed_work work;
	ktime_t updated;	/* when the work last ran */
	u16 model[SM5705_FG_MODEL_LEN];
	bool have_model;	/* the device tree has the model */
	bool model_failed;	/* the model couldn't be loaded */
	unsigned int ocv;	/* the last open-circuit voltage, as the register */
	int uv;			/* the last voltage */
	int avg_ua;		/* the average current */
	unsigned int avg_count;	/* of the currents in it, up to the window */
	int supplied;		/* whether plugged in, that it is for */
	unsigned int ocv_off;	/* checks that found the gauge's voltage off */
	int percent;		/* the last state of charge, or an error */
	bool full;	/* charged full, and still plugged in */
	bool low;	/* the voltage fell to the alarm's, and hasn't recovered */
};

/* Fixed point with 11 fractional bits, in micro units */
static int sm5705_fg_to_micro(unsigned int val)
{
	return DIV_ROUND_CLOSEST(val * 15625, 32);	/* val * 1000000 / 2048 */
}

static int sm5705_fg_read(struct sm5705_fg *fg, unsigned int reg,
			  unsigned int *val)
{
	int ret = regmap_read(fg->regmap, reg, val);

	if (ret)
		dev_err(fg->dev, "cannot read register %#x: %d\n", reg, ret);
	return ret;
}

static int sm5705_fg_check_model(struct sm5705_fg *fg)
{
	unsigned int status, reset;
	int ret;

	ret = sm5705_fg_read(fg, SM5705_FG_REG_OP_STATUS, &status);
	if (!ret)
		ret = sm5705_fg_read(fg, SM5705_FG_REG_RESET, &reset);
	if (ret)
		return ret;

	return (status & SM5705_FG_OP_STATUS_MODEL) &&
	       (reset & SM5705_FG_RESET_DONE);
}

static bool sm5705_fg_model_loaded(struct sm5705_fg *fg)
{
	return sm5705_fg_check_model(fg) > 0;
}

/*
 * The voltage that the gauge starts to work the state of charge out from: of
 * the samples it took as it started, the later ones if it has them, the
 * highest that no charging raised. If the battery was charging throughout,
 * their average. The gauge corrects what is off as it goes.
 */
static int sm5705_fg_get_initial_ocv(struct sm5705_fg *fg, unsigned int *ocv)
{
	unsigned int base = SM5705_FG_REG_IOCV_FIRST;
	unsigned int status, count, i, volt, curr, sum = 0, highest = 0;
	int ret;

	ret = regmap_read(fg->regmap, SM5705_FG_REG_IOCV_STATUS, &status);
	if (ret)
		return ret;

	count = min(status & SM5705_FG_IOCV_COUNT, SM5705_FG_IOCV_SAMPLES);
	if (status & SM5705_FG_IOCV_LATER) {
		base = SM5705_FG_REG_IOCV_LATER;
		count = SM5705_FG_IOCV_SAMPLES;
	}
	if (!count)
		return -ENODATA;

	for (i = 0; i < count; i++) {
		ret = regmap_read(fg->regmap, base + i, &volt);
		if (!ret)
			ret = regmap_read(fg->regmap,
					  base + i + SM5705_FG_IOCV_TO_IOCI, &curr);
		if (ret)
			return ret;

		sum += volt;
		if ((curr & SM5705_FG_IOCI_SIGN) ||
		    (curr & SM5705_FG_IOCI_MASK) <= SM5705_FG_IOCI_IDLE)
			highest = max(highest, volt);
	}

	*ocv = highest ?: sum / count;
	return 0;
}

/* The tables take a moment to write, and Samsung's driver checks each value */
static int sm5705_fg_write_table(struct sm5705_fg *fg, unsigned int reg,
				 unsigned int val)
{
	unsigned int tries, read;
	int ret;

	for (tries = 0; tries < 3; tries++) {
		ret = regmap_write(fg->regmap, reg, val);
		if (ret)
			return ret;
		msleep(10);
		ret = regmap_read(fg->regmap, reg, &read);
		if (ret)
			return ret;
		if (read == val)
			return 0;
	}
	return -EIO;
}

static int sm5705_fg_write_regs(struct sm5705_fg *fg, const u16 *model,
				unsigned int first, unsigned int end)
{
	unsigned int i;
	int ret;

	for (i = first; i < end; i++) {
		ret = regmap_write(fg->regmap, sm5705_fg_model_regs[i],
				   model[SM5705_FG_TABLES_LEN + i]);
		if (ret)
			return ret;
	}
	return 0;
}

/*
 * In the order of Samsung's driver. The state of charge starts from the
 * open-circuit voltage ocv, or if it is 0, from the gauge's samples.
 */
static int sm5705_fg_write_model(struct sm5705_fg *fg, unsigned int ocv)
{
	const u16 *model = fg->model;
	unsigned int val, i;
	int ret;

	ret = regmap_read(fg->regmap, SM5705_FG_REG_PARAM_CTRL, &val);
	if (ret)
		return ret;
	if (val != (SM5705_FG_PARAM_LOCK | SM5705_FG_PARAM_TABLE_LAST)) {
		ret = regmap_write(fg->regmap, SM5705_FG_REG_RESET,
				   SM5705_FG_RESET_CODE);
		if (ret)
			return ret;
		msleep(800);
	}

	ret = regmap_write(fg->regmap, SM5705_FG_REG_RESET, SM5705_FG_RESET_MARK);
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_PARAM_CTRL,
				   SM5705_FG_PARAM_UNLOCK);
	if (!ret)
		ret = sm5705_fg_write_regs(fg, model, 0,
					   SM5705_FG_REGS_BEFORE_TABLES);
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_PARAM_CTRL,
				   SM5705_FG_PARAM_UNLOCK |
				   SM5705_FG_PARAM_TABLE_LAST);
	if (ret)
		return ret;

	for (i = 0; i < SM5705_FG_TABLES_LEN; i++) {
		ret = sm5705_fg_write_table(fg, SM5705_FG_REG_TABLES + i, model[i]);
		if (ret)
			return ret;
	}

	ret = sm5705_fg_write_regs(fg, model, SM5705_FG_REGS_BEFORE_TABLES,
				   ARRAY_SIZE(sm5705_fg_model_regs));
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_CNTL,
				   SM5705_FG_CNTL_MIX_MODE |
				   SM5705_FG_CNTL_MEASURE_TEMP |
				   SM5705_FG_CNTL_MANUAL_OCV);
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_PARAM_CTRL,
				   SM5705_FG_PARAM_LOCK |
				   SM5705_FG_PARAM_TABLE_LAST);
	if (!ret && !ocv)
		ret = sm5705_fg_get_initial_ocv(fg, &ocv);
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_IOCV_MAN, ocv);
	if (ret)
		return ret;

	msleep(20);
	return sm5705_fg_model_loaded(fg) ? 0 : -EIO;
}

/* The value that the battery's model has for a register */
static unsigned int sm5705_fg_model_reg(struct sm5705_fg *fg, unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(sm5705_fg_model_regs); i++)
		if (sm5705_fg_model_regs[i] == reg)
			return fg->model[SM5705_FG_TABLES_LEN + i];
	return 0;
}

/* The voltage alarm only, as Samsung's; the state of charge's in suspend */
static int sm5705_fg_enable_alarm(struct sm5705_fg *fg)
{
	unsigned int val;
	int ret;

	ret = regmap_write(fg->regmap, SM5705_FG_REG_INT_MASK,
			   SM5705_FG_CNTL_ALARMS & ~(SM5705_FG_ALARM_VOLTAGE |
						     SM5705_FG_ALARM_SOC));
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_V_ALARM,
				   SM5705_FG_ALARM_MV * 256 / 1000);
	if (!ret)
		ret = regmap_update_bits(fg->regmap, SM5705_FG_REG_CNTL,
					 SM5705_FG_CNTL_ALARMS,
					 SM5705_FG_ALARM_VOLTAGE);
	/* What was pending would hold the interrupt's line */
	if (!ret)
		ret = regmap_read(fg->regmap, SM5705_FG_REG_INT, &val);
	return ret;
}

/*
 * Checks that the gauge has the battery's model, and if a dip of its supply
 * reset it, starts it again as Samsung's driver does, from the last
 * open-circuit voltage. Once that failed, only the periodic update retries.
 */
static int sm5705_fg_ensure_model(struct sm5705_fg *fg, bool retry)
{
	int ret;

	guard(mutex)(&fg->lock);

	ret = sm5705_fg_check_model(fg);
	if (ret)
		return ret < 0 ? ret : 0;
	if (!fg->have_model || (fg->model_failed && !retry))
		return -ENODATA;

	ret = regmap_write(fg->regmap, SM5705_FG_REG_RESET,
			   SM5705_FG_RESET_OTP_CODE);
	if (!ret) {
		msleep(100);
		ret = sm5705_fg_write_model(fg, fg->ocv);
	}
	if (!ret)
		ret = regmap_write(fg->regmap, SM5705_FG_REG_SOC_CYCLE_CFG,
				   SM5705_FG_CYCLE_CFG);
	if (!ret && to_i2c_client(fg->dev)->irq > 0)
		ret = sm5705_fg_enable_alarm(fg);

	fg->model_failed = ret;
	if (ret) {
		dev_err_ratelimited(fg->dev,
				    "cannot load the battery model again: %d\n",
				    ret);
		return -ENODATA;
	}
	dev_warn(fg->dev, "the gauge was reset: loaded the battery model again\n");
	return 0;
}

static int sm5705_fg_get_voltage(struct sm5705_fg *fg, int *uv)
{
	unsigned int val;
	int ret;

	ret = sm5705_fg_read(fg, SM5705_FG_REG_VOLTAGE, &val);
	if (ret)
		return ret;

	*uv = sm5705_fg_to_micro(val & SM5705_FG_VOLTAGE_MASK);
	return 0;
}

static int sm5705_fg_get_temp(struct sm5705_fg *fg, int *decidegrees)
{
	int ret;

	if (!fg->temp)
		return -ENODATA;

	ret = iio_read_channel_processed(fg->temp, decidegrees);
	if (ret)
		return ret;

	*decidegrees /= 100;	/* from millidegrees */
	return 0;
}

/* Whether the cold has the battery empty before its state of charge is at 0 */
static bool sm5705_fg_empty_from_cold(struct sm5705_fg *fg)
{
	int uv, temp;

	if (!READ_ONCE(fg->low))
		return false;

	if (!sm5705_fg_get_voltage(fg, &uv) && uv > SM5705_FG_ALARM_OVER_UV) {
		WRITE_ONCE(fg->low, false);
		return false;
	}

	return !sm5705_fg_get_temp(fg, &temp) &&
	       temp < SM5705_FG_ALARM_EMPTY_DECIDEG;
}

static int sm5705_fg_get_capacity(struct sm5705_fg *fg, int *percent)
{
	unsigned int val;
	int ret;

	if (sm5705_fg_empty_from_cold(fg)) {
		*percent = 0;
		return 0;
	}

	ret = sm5705_fg_ensure_model(fg, false);
	if (ret)
		return ret;

	ret = sm5705_fg_read(fg, SM5705_FG_REG_SOC, &val);
	if (ret)
		return ret;

	*percent = min(DIV_ROUND_CLOSEST(val, 256), 100);
	return 0;
}

/*
 * The charge left, from the state of charge and the design capacity, as
 * Samsung's drivers for other fuel gauges report it: the gauge doesn't
 * count charge itself.
 */
static int sm5705_fg_get_charge_counter(struct sm5705_fg *fg, int *uah)
{
	unsigned int val;
	int ret;

	if (!fg->info || fg->info->charge_full_design_uah < 0)
		return -ENODATA;

	ret = sm5705_fg_ensure_model(fg, false);
	if (ret)
		return ret;

	ret = sm5705_fg_read(fg, SM5705_FG_REG_SOC, &val);
	if (ret)
		return ret;

	/* The state of charge is in 1/256 % */
	*uah = div_u64((u64)fg->info->charge_full_design_uah * min(val, 100U * 256),
		       100 * 256);
	return 0;
}

static int sm5705_fg_get_current(struct sm5705_fg *fg, int *ua)
{
	unsigned int val;
	int ret;

	ret = sm5705_fg_read(fg, SM5705_FG_REG_CURRENT, &val);
	if (ret)
		return ret;

	*ua = sm5705_fg_to_micro(val & SM5705_FG_CURRENT_MASK);
	if (val & SM5705_FG_CURRENT_SIGN)
		*ua = -*ua;
	return 0;
}

/* The limits are in degrees, INT_MIN or INT_MAX if there are none */
static bool sm5705_fg_above(int decidegrees, int limit)
{
	return limit != INT_MAX && decidegrees > limit * 10;
}

static bool sm5705_fg_below(int decidegrees, int limit)
{
	return limit != INT_MIN && decidegrees < limit * 10;
}

static int sm5705_fg_get_health(struct sm5705_fg *fg, int *health)
{
	struct power_supply_battery_info *info = fg->info;
	int temp, ret;

	if (!info)
		return -ENODATA;

	ret = sm5705_fg_get_temp(fg, &temp);
	if (ret)
		return ret;

	/*
	 * Outside its operating range, the battery mustn't charge; past its
	 * alert temperatures it charges slower (JEITA's warm and cool)
	 */
	if (sm5705_fg_above(temp, info->temp_max))
		*health = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if (sm5705_fg_below(temp, info->temp_min))
		*health = POWER_SUPPLY_HEALTH_COLD;
	else if (sm5705_fg_above(temp, info->temp_alert_max))
		*health = POWER_SUPPLY_HEALTH_WARM;
	else if (sm5705_fg_below(temp, info->temp_alert_min))
		*health = POWER_SUPPLY_HEALTH_COOL;
	else
		*health = POWER_SUPPLY_HEALTH_GOOD;

	return 0;
}

/*
 * From whether a supply is online (the USB port, from the device tree's
 * power-supplies): the charger charges whenever there is one. On a weak
 * port, a PC's, the current through the battery goes back and forth around
 * 0 as the tablet draws more than the port gives, but the battery is
 * charging all the same, as stock reports it. Once charged full, the
 * battery stays full until it is unplugged or the charger would charge it
 * again: at full charge, the current goes back and forth around 0 too, as
 * the charger tops it off and the tablet draws from it.
 */
static int sm5705_fg_get_status(struct sm5705_fg *fg, int *status)
{
	int ua, percent, supplied, health, ret;
	union power_supply_propval limit;
	bool known;

	ret = sm5705_fg_get_current(fg, &ua);
	if (ret)
		return ret;

	known = !sm5705_fg_get_capacity(fg, &percent);
	supplied = power_supply_am_i_supplied(fg->psy);
	if (supplied < 0) {
		/* No supply described: from the current alone */
		if (ua > SM5705_FG_IDLE_CURRENT_UA)
			*status = POWER_SUPPLY_STATUS_CHARGING;
		else if (ua > -SM5705_FG_IDLE_CURRENT_UA && known && percent == 100)
			*status = POWER_SUPPLY_STATUS_FULL;
		else
			*status = POWER_SUPPLY_STATUS_DISCHARGING;
		return 0;
	}

	if (!supplied || !known || percent < SM5705_FG_RECHARGE_PERCENT)
		WRITE_ONCE(fg->full, false);
	else if (percent == 100)
		WRITE_ONCE(fg->full, true);

	if (!supplied)
		*status = POWER_SUPPLY_STATUS_DISCHARGING;
	else if (ua <= 0 &&
		 !power_supply_get_property_from_supplier(fg->psy,
							  POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
							  &limit) &&
		 !limit.intval)
		/* Userspace wants nothing from the port, and no dock charges it */
		*status = POWER_SUPPLY_STATUS_NOT_CHARGING;
	else if (READ_ONCE(fg->full))
		*status = POWER_SUPPLY_STATUS_FULL;
	else if (!sm5705_fg_get_health(fg, &health) &&
		 (health == POWER_SUPPLY_HEALTH_OVERHEAT ||
		  health == POWER_SUPPLY_HEALTH_COLD))
		/* The charger doesn't charge it there */
		*status = POWER_SUPPLY_STATUS_NOT_CHARGING;
	else
		*status = POWER_SUPPLY_STATUS_CHARGING;

	return 0;
}

static int sm5705_fg_get_property(struct power_supply *psy,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	struct sm5705_fg *fg = power_supply_get_drvdata(psy);
	unsigned int reg;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		return sm5705_fg_get_status(fg, &val->intval);
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		return sm5705_fg_get_health(fg, &val->intval);
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = fg->info ? fg->info->technology :
					 POWER_SUPPLY_TECHNOLOGY_UNKNOWN;
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY:
		return sm5705_fg_get_capacity(fg, &val->intval);
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		return sm5705_fg_get_voltage(fg, &val->intval);
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		ret = sm5705_fg_read(fg, SM5705_FG_REG_OCV, &reg);
		if (!ret)
			val->intval = sm5705_fg_to_micro(reg & SM5705_FG_OCV_MASK);
		return ret;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		return sm5705_fg_get_current(fg, &val->intval);
	case POWER_SUPPLY_PROP_CURRENT_AVG:
		if (READ_ONCE(fg->avg_count) < SM5705_FG_AVG_MIN ||
		    READ_ONCE(fg->supplied) != power_supply_am_i_supplied(psy))
			return -ENODATA;
		val->intval = READ_ONCE(fg->avg_ua);
		return 0;
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		/* From when the gauge last lost its power */
		ret = sm5705_fg_read(fg, SM5705_FG_REG_SOC_CYCLE, &reg);
		if (!ret)
			val->intval = reg & SM5705_FG_SOC_CYCLE_MASK;
		return ret;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		if (!fg->info || fg->info->charge_full_design_uah < 0)
			return -ENODATA;
		val->intval = fg->info->charge_full_design_uah;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		return sm5705_fg_get_charge_counter(fg, &val->intval);
	case POWER_SUPPLY_PROP_TEMP:
		return sm5705_fg_get_temp(fg, &val->intval);
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property sm5705_fg_properties[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_AVG,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_TEMP,
};

static const struct power_supply_desc sm5705_fg_desc = {
	.name = "sm5705-fuel-gauge",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = sm5705_fg_properties,
	.num_properties = ARRAY_SIZE(sm5705_fg_properties),
	.get_property = sm5705_fg_get_property,
	/* Plugged in or out: the status changes */
	.external_power_changed = power_supply_changed,
};

/*
 * Takes a current into the average, which starts over as a charger is plugged
 * in or out: the current before tells nothing of the one after. Returns whether
 * the average has just become known.
 */
static bool sm5705_fg_average(struct sm5705_fg *fg, int ua)
{
	int supplied = power_supply_am_i_supplied(fg->psy);
	unsigned int count = fg->avg_count;

	if (supplied != fg->supplied) {
		/* The current may not have settled yet: leave it out */
		WRITE_ONCE(fg->avg_count, 0);
		WRITE_ONCE(fg->supplied, supplied);
		return false;
	}

	if (count < SM5705_FG_AVG_WINDOW)
		count++;
	WRITE_ONCE(fg->avg_ua, count == 1 ? ua :
		   fg->avg_ua + (ua - fg->avg_ua) / (int)count);
	if (count == fg->avg_count)
		return false;

	WRITE_ONCE(fg->avg_count, count);
	return count == SM5705_FG_AVG_MIN;
}

static int sm5705_fg_get_offset(unsigned int val)
{
	int offset = val & SM5705_FG_OFFSET_MAX;

	return val & SM5705_FG_OFFSET_SIGN ? -offset : offset;
}

static unsigned int sm5705_fg_make_offset(int offset)
{
	unsigned int val = min(abs(offset), SM5705_FG_OFFSET_MAX);

	return offset < 0 ? val | SM5705_FG_OFFSET_SIGN : val;
}

/* Writes a register that doesn't have the value yet */
static int sm5705_fg_set(struct sm5705_fg *fg, unsigned int reg,
			 unsigned int val)
{
	return regmap_update_bits(fg->regmap, reg, U16_MAX, val);
}

/*
 * The calibration of the voltage and the current: the model's, with
 * Samsung's corrections for the current and for how far the gauge (gauge)
 * and the battery (battery) are from the model's temperature, in degrees
 */
static int sm5705_fg_calibrate(struct sm5705_fg *fg, int ua, int gauge,
			       int battery)
{
	unsigned int volt_cal = sm5705_fg_model_reg(fg, SM5705_FG_REG_VOLT_CAL);
	int volt_offset = sm5705_fg_get_offset(volt_cal);
	int curr_offset = sm5705_fg_get_offset(sm5705_fg_model_reg(fg,
						SM5705_FG_REG_CURR_OFFSET));
	int charge = sm5705_fg_model_reg(fg, SM5705_FG_REG_CURR_P_SLOPE);
	int discharge = sm5705_fg_model_reg(fg, SM5705_FG_REG_CURR_N_SLOPE);
	unsigned int mix;
	int ret;

	if (ua > SM5705_FG_CANCEL_MIN_UA)
		volt_offset -= ua / SM5705_FG_CANCEL_STEP_UA;
	volt_cal &= ~SM5705_FG_VOLT_CAL_OFFSET;
	volt_cal += gauge / 15 * SM5705_FG_VOLT_CAL_SLOPE_ONE;
	volt_cal |= sm5705_fg_make_offset(volt_offset);

	if (gauge > 0) {
		curr_offset += gauge / 11;
		charge += gauge / 6;
		discharge -= gauge / 11;
	} else {
		curr_offset -= -gauge / 8;
		charge += -gauge / 6;
		discharge += -gauge / 9;
	}

	if (battery > 0) {
		discharge += battery / 3;
	} else {
		charge += -battery / 2 * 3;
		discharge += -battery / 2 * 3;
	}

	if (ua >= SM5705_FG_CHARGING_UA || ua < SM5705_FG_LOAD_UA)
		mix = SM5705_FG_RS_MIX_LOADED;
	else
		mix = sm5705_fg_model_reg(fg, SM5705_FG_REG_RS_MIX_FACTOR);

	ret = sm5705_fg_set(fg, SM5705_FG_REG_RS_MIX_FACTOR, mix);
	if (!ret)
		ret = sm5705_fg_set(fg, SM5705_FG_REG_VOLT_CAL, volt_cal);
	if (!ret)
		ret = sm5705_fg_set(fg, SM5705_FG_REG_CURR_OFFSET,
				    sm5705_fg_make_offset(curr_offset));
	if (!ret)
		ret = sm5705_fg_set(fg, SM5705_FG_REG_CURR_P_SLOPE, charge);
	if (!ret)
		ret = sm5705_fg_set(fg, SM5705_FG_REG_CURR_N_SLOPE, discharge);
	return ret;
}

/*
 * The battery's resistance: the gauge works it out by itself, or with a
 * given low one, trusts the voltage more
 */
static int sm5705_fg_set_resistance(struct sm5705_fg *fg, unsigned int rs)
{
	unsigned int val;
	int ret, ret2;

	if (!rs)
		return regmap_clear_bits(fg->regmap, SM5705_FG_REG_CNTL,
					 SM5705_FG_CNTL_MANUAL_RS);

	ret = regmap_read(fg->regmap, SM5705_FG_REG_RS_MAN, &val);
	if (ret)
		return ret;
	if (val != rs) {
		ret = regmap_write(fg->regmap, SM5705_FG_REG_PARAM_RUN_UPDATE, 1);
		if (!ret)
			ret = regmap_write(fg->regmap, SM5705_FG_REG_RS_MAN, rs);
		/* Left at 1, the gauge would stop */
		ret2 = regmap_write(fg->regmap, SM5705_FG_REG_PARAM_RUN_UPDATE, 0);
		if (ret || ret2)
			return ret ?: ret2;
	}
	return regmap_set_bits(fg->regmap, SM5705_FG_REG_CNTL,
			       SM5705_FG_CNTL_MANUAL_RS);
}

/* The resistance to set: 0, for the gauge's own, but near empty or when off */
static unsigned int sm5705_fg_resistance(struct sm5705_fg *fg, int ua, int uv,
					 int percent, int degrees)
{
	unsigned int rs = sm5705_fg_model_reg(fg, SM5705_FG_REG_AUTO_RS_MAN);
	int ocv = sm5705_fg_to_micro(fg->ocv);
	int highest = max(uv, fg->uv);
	int low;

	if (abs(ua) >= SM5705_FG_REST_UA &&
	    (ua <= SM5705_FG_TOPOFF_UA / 3 || ua >= SM5705_FG_TOPOFF_UA ||
	     percent < SM5705_FG_TOPOFF_PERCENT))
		fg->ocv_off = 0;
	else if (abs(ocv - uv) > SM5705_FG_OCV_OFF_UV &&
		 fg->ocv_off <= SM5705_FG_OCV_OFF_CHECKS)
		fg->ocv_off++;

	if (fg->ocv_off > SM5705_FG_OCV_OFF_CHECKS) {
		if (abs(uv - fg->uv) <= SM5705_FG_OCV_STEADY_UV)
			return rs;
		fg->ocv_off = 0;
		return 0;
	}

	low = degrees > SM5705_FG_WARM ? SM5705_FG_LOW_WARM_UV :
					 SM5705_FG_LOW_COLD_UV;
	/* Both this voltage and the last */
	if (!fg->uv || ua >= SM5705_FG_CHARGING_UA || highest >= low)
		return 0;
	return highest < low - SM5705_FG_VERY_LOW_UV ? rs / 2 : rs;
}

/* With the model's own values to correct */
static int sm5705_fg_correct(struct sm5705_fg *fg, int ua, int percent)
{
	int degrees = SM5705_FG_TEMP_STD, gauge, uv, ret;
	unsigned int val;

	ret = sm5705_fg_get_voltage(fg, &uv);
	if (!ret)
		ret = sm5705_fg_read(fg, SM5705_FG_REG_OCV, &val);
	if (ret)
		return ret;
	fg->ocv = val & SM5705_FG_OCV_MASK;

	ret = sm5705_fg_read(fg, SM5705_FG_REG_TEMP, &val);
	if (ret)
		return ret;
	gauge = (val & SM5705_FG_TEMP_MASK) / 256;
	if (val & SM5705_FG_TEMP_SIGN)
		gauge = -gauge;

	if (!sm5705_fg_get_temp(fg, &degrees))
		degrees /= 10;

	ret = sm5705_fg_set_resistance(fg, sm5705_fg_resistance(fg, ua, uv,
								percent,
								degrees));
	fg->uv = uv;
	if (ret)
		return ret;

	/* As Samsung's: an update that was left open stops the gauge */
	ret = sm5705_fg_set(fg, SM5705_FG_REG_PARAM_RUN_UPDATE, 0);
	if (ret)
		return ret;

	return sm5705_fg_calibrate(fg, ua, gauge - SM5705_FG_TEMP_STD,
				   degrees - SM5705_FG_TEMP_STD);
}

static void sm5705_fg_work(struct work_struct *work)
{
	struct sm5705_fg *fg = container_of(to_delayed_work(work),
					    struct sm5705_fg, work);
	int percent, ua, ret;
	bool changed = false;

	fg->updated = ktime_get_boottime();

	ret = sm5705_fg_ensure_model(fg, true);
	if (!ret)
		ret = sm5705_fg_get_current(fg, &ua);
	if (!ret) {
		changed = sm5705_fg_average(fg, ua);
		ret = sm5705_fg_get_capacity(fg, &percent);
	}
	if (!ret && fg->have_model) {
		ret = sm5705_fg_correct(fg, ua, percent);
		if (ret)
			dev_err_ratelimited(fg->dev,
					    "cannot correct the gauge: %d\n", ret);
		ret = 0;
	}

	if (ret)
		percent = ret;
	if (percent != fg->percent) {
		fg->percent = percent;
		changed = true;
	}
	if (changed)
		power_supply_changed(fg->psy);

	queue_delayed_work(system_freezable_power_efficient_wq, &fg->work,
			   msecs_to_jiffies(SM5705_FG_UPDATE_MS));
}

static void sm5705_fg_stop(void *data)
{
	struct sm5705_fg *fg = data;

	cancel_delayed_work_sync(&fg->work);
}

static irqreturn_t sm5705_fg_irq(int irq, void *data)
{
	struct sm5705_fg *fg = data;
	unsigned int events, status;

	if (sm5705_fg_read(fg, SM5705_FG_REG_INT, &events) ||
	    sm5705_fg_read(fg, SM5705_FG_REG_STATUS, &status))
		return IRQ_NONE;

	/* Once: held by it, the line couldn't tell of a low voltage */
	if (events & SM5705_FG_ALARM_SOC)
		regmap_clear_bits(fg->regmap, SM5705_FG_REG_CNTL,
				  SM5705_FG_ALARM_SOC);

	if (events & status & SM5705_FG_ALARM_VOLTAGE) {
		dev_warn(fg->dev, "the battery's voltage is low\n");
		WRITE_ONCE(fg->low, true);
	} else if (!(events & SM5705_FG_ALARM_SOC)) {
		return IRQ_HANDLED;
	}

	pm_wakeup_event(fg->dev, SM5705_FG_ALARM_AWAKE_MS);
	power_supply_changed(fg->psy);
	return IRQ_HANDLED;
}

static int sm5705_fg_setup_alarm(struct sm5705_fg *fg, int irq)
{
	int ret;

	ret = sm5705_fg_enable_alarm(fg);
	if (ret)
		return ret;

	ret = devm_device_init_wakeup(fg->dev);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(fg->dev, irq, NULL, sm5705_fg_irq,
					IRQF_ONESHOT, dev_name(fg->dev), fg);
	if (ret)
		return ret;

	return devm_pm_set_wake_irq(fg->dev, irq);
}

/* For the next percent that userspace has to know of at once */
static int sm5705_fg_suspend(struct device *dev)
{
	struct sm5705_fg *fg = i2c_get_clientdata(to_i2c_client(dev));
	unsigned int soc, percent;
	int ret;

	if (to_i2c_client(dev)->irq <= 0 || !device_may_wakeup(dev))
		return 0;

	ret = regmap_read(fg->regmap, SM5705_FG_REG_SOC, &soc);
	if (ret)
		goto err;

	percent = DIV_ROUND_CLOSEST(soc, 256);
	if (percent < 2) {
		ret = regmap_clear_bits(fg->regmap, SM5705_FG_REG_CNTL,
					SM5705_FG_ALARM_SOC);
	} else {
		/* Below the half that is rounded up to the percent before */
		percent = min(percent - 1, SM5705_FG_ALARM_SOC_PERCENT);
		ret = sm5705_fg_set(fg, SM5705_FG_REG_SOC_ALARM,
				    percent * 256 + 127);
		if (!ret)
			ret = regmap_set_bits(fg->regmap, SM5705_FG_REG_CNTL,
					      SM5705_FG_ALARM_SOC);
	}
err:
	/* Not worth staying awake for: the voltage alarm is still there */
	if (ret)
		dev_warn(dev, "cannot set the low battery alarm: %d\n", ret);
	return 0;
}

/* The work's timer doesn't count the time in suspend */
static int sm5705_fg_resume(struct device *dev)
{
	struct sm5705_fg *fg = i2c_get_clientdata(to_i2c_client(dev));

	if (ktime_ms_delta(ktime_get_boottime(), fg->updated) >=
	    SM5705_FG_UPDATE_MS)
		mod_delayed_work(system_freezable_power_efficient_wq, &fg->work, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(sm5705_fg_pm_ops, sm5705_fg_suspend,
				sm5705_fg_resume);

static const struct regmap_config sm5705_fg_regmap_config = {
	.reg_bits = 8,
	.val_bits = 16,
	.val_format_endian = REGMAP_ENDIAN_LITTLE,
	.max_register = 0xff,
	.cache_type = REGCACHE_NONE,
};

static int sm5705_fg_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct power_supply_config psy_cfg = {};
	struct sm5705_fg *fg;
	unsigned int id;
	int ret;

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;

	fg->dev = dev;
	fg->percent = -ENODATA;
	fg->supplied = -EINPROGRESS;	/* not looked at yet */
	i2c_set_clientdata(client, fg);
	INIT_DEFERRABLE_WORK(&fg->work, sm5705_fg_work);
	ret = devm_mutex_init(dev, &fg->lock);
	if (ret)
		return ret;

	fg->regmap = devm_regmap_init_i2c(client, &sm5705_fg_regmap_config);
	if (IS_ERR(fg->regmap))
		return dev_err_probe(dev, PTR_ERR(fg->regmap),
				     "cannot set up the registers\n");

	ret = regmap_read(fg->regmap, SM5705_FG_REG_DEVICE_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the device ID\n");

	fg->temp = devm_iio_channel_get(dev, "temp");
	if (IS_ERR(fg->temp)) {
		if (PTR_ERR(fg->temp) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(fg->temp),
					     "cannot get the temperature channel\n");
		fg->temp = NULL;
	}

	ret = device_property_read_u16_array(dev, "siliconmitus,battery-model",
					     fg->model, ARRAY_SIZE(fg->model));
	if (ret && ret != -EINVAL)
		return dev_err_probe(dev, ret, "invalid battery model\n");
	fg->have_model = !ret;

	ret = sm5705_fg_check_model(fg);
	if (ret < 0)
		return dev_err_probe(dev, ret, "cannot read the gauge's state\n");
	if (ret) {
		dev_dbg(dev, "device ID %#x, battery model loaded\n", id);
	} else {
		ret = fg->have_model ? sm5705_fg_write_model(fg, 0) : -ENODATA;
		fg->model_failed = ret;
		if (ret)
			dev_warn(dev,
				 "device ID %#x, no battery model loaded (%d): state of charge unknown\n",
				 id, ret);
		else
			dev_info(dev, "device ID %#x, loaded the battery model\n",
				 id);
	}

	ret = sm5705_fg_set(fg, SM5705_FG_REG_SOC_CYCLE_CFG, SM5705_FG_CYCLE_CFG);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up the cycle count\n");

	psy_cfg.drv_data = fg;
	psy_cfg.fwnode = dev_fwnode(dev);
	fg->psy = devm_power_supply_register(dev, &sm5705_fg_desc, &psy_cfg);
	if (IS_ERR(fg->psy))
		return dev_err_probe(dev, PTR_ERR(fg->psy),
				     "cannot register the battery\n");

	/* Optional: the battery's design capacity, technology and limits */
	if (power_supply_get_battery_info(fg->psy, &fg->info))
		fg->info = NULL;

	if (client->irq > 0) {
		ret = sm5705_fg_setup_alarm(fg, client->irq);
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot set up the alarms\n");
	}

	ret = devm_add_action_or_reset(dev, sm5705_fg_stop, fg);
	if (ret)
		return ret;
	queue_delayed_work(system_freezable_power_efficient_wq, &fg->work, 0);

	return 0;
}

/* The gauge goes on by itself; the bus doesn't */
static void sm5705_fg_shutdown(struct i2c_client *client)
{
	sm5705_fg_stop(i2c_get_clientdata(client));
}

static const struct of_device_id sm5705_fg_of_match[] = {
	{ .compatible = "siliconmitus,sm5705-fuel-gauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5705_fg_of_match);

static const struct i2c_device_id sm5705_fg_id[] = {
	{ "sm5705-fuel-gauge" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sm5705_fg_id);

static struct i2c_driver sm5705_fg_driver = {
	.driver = {
		.name = "sm5705-fuel-gauge",
		.of_match_table = sm5705_fg_of_match,
		.pm = pm_sleep_ptr(&sm5705_fg_pm_ops),
	},
	.probe = sm5705_fg_probe,
	.shutdown = sm5705_fg_shutdown,
	.id_table = sm5705_fg_id,
};
module_i2c_driver(sm5705_fg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5705 fuel gauge driver");
MODULE_LICENSE("GPL");
