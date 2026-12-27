// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5705 fuel gauge
 *
 * The SM5705's fuel gauge has an I2C address of its own, often on another
 * bus than the rest of the PMIC. It runs its own algorithm on a model of
 * the battery, which has to be loaded into it once: it keeps it while it
 * has power, which it takes from the battery, so the model the bootloader
 * or another kernel loaded stays across reboots. This driver reports what
 * the gauge measures and computes from it, and only reads: with no model
 * loaded, the state of charge is unknown.
 *
 * The gauge doesn't measure the battery's temperature: a thermistor in the
 * battery does, through an ADC of the board's (an IIO channel), if there
 * is one. Against the battery's temperature limits, from the device tree,
 * it gives the battery's health.
 *
 * With its interrupt, the gauge wakes the system when the battery's voltage
 * falls too low, for userspace to shut down. In deep cold the voltage
 * collapses long before the state of charge is at 0: the driver then reports
 * the battery as empty, as Samsung's does.
 *
 * The register formats are those of Samsung's driver for the Galaxy Tab S6
 * (SM-T860).
 */

#include <linux/bits.h>
#include <linux/i2c.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/math.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>

#define SM5705_FG_REG_DEVICE_ID		0x00
#define SM5705_FG_REG_CNTL		0x01
#define SM5705_FG_CNTL_ALARMS		GENMASK(3, 0)
#define SM5705_FG_REG_INT		0x02	/* cleared by reading it */
#define SM5705_FG_REG_INT_MASK		0x03
#define SM5705_FG_REG_STATUS		0x04
#define SM5705_FG_ALARM_VOLTAGE		BIT(0)	/* in CNTL, INT and STATUS */
#define SM5705_FG_REG_SOC		0x05	/* percent, 8.8 */
#define SM5705_FG_REG_OCV		0x06	/* volts, 4.11 */
#define SM5705_FG_REG_VOLTAGE		0x07	/* volts, 3.11 */
#define SM5705_FG_REG_CURRENT		0x08	/* amperes, sign and 2.11 */
#define SM5705_FG_REG_V_ALARM		0x0c	/* volts, 8.8 */
#define SM5705_FG_REG_OP_STATUS		0x10
#define SM5705_FG_OP_STATUS_MODEL	BIT(4)	/* a battery model is loaded */
#define SM5705_FG_REG_RESET		0x91
#define SM5705_FG_RESET_DONE		GENMASK(15, 12)	/* 0 until initialised */

#define SM5705_FG_OCV_MASK		GENMASK(14, 0)
#define SM5705_FG_VOLTAGE_MASK		GENMASK(13, 0)
#define SM5705_FG_CURRENT_MASK		GENMASK(12, 0)
#define SM5705_FG_CURRENT_SIGN		BIT(15)

/* Below this, either way, the battery is neither charging nor discharging */
#define SM5705_FG_IDLE_CURRENT_UA	10000

/* Stock's charger charges again below this (battery,recharge_condition_soc) */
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

struct sm5705_fg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_battery_info *info;
	struct iio_channel *temp;	/* the battery's thermistor, if any */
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

static bool sm5705_fg_model_loaded(struct sm5705_fg *fg)
{
	unsigned int status, reset;

	if (sm5705_fg_read(fg, SM5705_FG_REG_OP_STATUS, &status) ||
	    sm5705_fg_read(fg, SM5705_FG_REG_RESET, &reset))
		return false;

	return (status & SM5705_FG_OP_STATUS_MODEL) &&
	       (reset & SM5705_FG_RESET_DONE);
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

	if (!sm5705_fg_model_loaded(fg))
		return -ENODATA;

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

	if (!fg->info || fg->info->charge_full_design_uah < 0 ||
	    !sm5705_fg_model_loaded(fg))
		return -ENODATA;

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

static irqreturn_t sm5705_fg_irq(int irq, void *data)
{
	struct sm5705_fg *fg = data;
	unsigned int events, status;

	if (sm5705_fg_read(fg, SM5705_FG_REG_INT, &events) ||
	    sm5705_fg_read(fg, SM5705_FG_REG_STATUS, &status))
		return IRQ_NONE;

	if (!(events & status & SM5705_FG_ALARM_VOLTAGE))
		return IRQ_HANDLED;

	dev_warn(fg->dev, "the battery's voltage is low\n");
	WRITE_ONCE(fg->low, true);
	pm_wakeup_event(fg->dev, SM5705_FG_ALARM_AWAKE_MS);
	power_supply_changed(fg->psy);
	return IRQ_HANDLED;
}

/* The voltage alarm only, as Samsung's */
static int sm5705_fg_setup_alarm(struct sm5705_fg *fg, int irq)
{
	unsigned int val;
	int ret;

	ret = regmap_write(fg->regmap, SM5705_FG_REG_INT_MASK,
			   SM5705_FG_CNTL_ALARMS & ~SM5705_FG_ALARM_VOLTAGE);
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

	psy_cfg.drv_data = fg;
	psy_cfg.fwnode = dev_fwnode(dev);
	fg->psy = devm_power_supply_register(dev, &sm5705_fg_desc, &psy_cfg);
	if (IS_ERR(fg->psy))
		return dev_err_probe(dev, PTR_ERR(fg->psy),
				     "cannot register the battery\n");

	/* Optional: the battery's design capacity, technology and limits */
	if (power_supply_get_battery_info(fg->psy, &fg->info))
		fg->info = NULL;

	if (sm5705_fg_model_loaded(fg))
		dev_dbg(dev, "device ID %#x, battery model loaded\n", id);
	else
		dev_warn(dev, "device ID %#x, no battery model loaded: state of charge unknown\n",
			 id);

	if (client->irq > 0) {
		ret = sm5705_fg_setup_alarm(fg, client->irq);
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot set up the voltage alarm\n");
	}

	return 0;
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
	},
	.probe = sm5705_fg_probe,
	.id_table = sm5705_fg_id,
};
module_i2c_driver(sm5705_fg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5705 fuel gauge driver");
MODULE_LICENSE("GPL");
