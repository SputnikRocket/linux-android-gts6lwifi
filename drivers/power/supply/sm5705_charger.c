// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5705 charger
 *
 * The SM5705's charger is in its main block, at the PMIC's I2C address. It
 * takes the USB port's power (VBUS) up to an input current limit, runs the
 * system from it, and charges the battery with what is left, up to a fast
 * charge current and a float voltage. The PMIC's MUIC tells the port's type.
 *
 * This driver sets the input current limit and the fast charge current for
 * the port's type, with the values of Samsung's driver for the Galaxy Tab S6
 * (SM-T860), and turns on the charger's input voltage regulation (AICL) as
 * Samsung's does: it lowers the limit while a charger can't supply it.
 * Without the driver the limit stays at its default, which can be less than
 * the system takes. A port that offers more (a USB Type-C or Power Delivery
 * source's current, or 9 V from a Samsung AFC or Quick Charge charger) gets
 * as much of it as Samsung's 15 W, up to 3 A, and from 12 W Samsung's fast
 * charge current for a fast charger. For 9 V, the charger's VBUS
 * overvoltage protection is at its higher threshold, as Samsung's sets it.
 * As a cooling device, the charger takes less for heat, at the levels
 * userspace's thermal management asks for, after Samsung's limits.
 *
 * The charger has no input for the battery's thermistor. Given one (an IIO
 * channel) and the battery's limits, the driver follows the battery's
 * temperature, as Samsung's battery driver does: no charging outside the
 * battery's operating range, and the battery's own charge current and
 * voltage above or below its alert temperatures (JEITA's warm and cool
 * regions). It checks every 30 seconds while the battery charges, waking the
 * system from suspend for it, and less often once it is charged. It turns the
 * charging off with the charge enable pin.
 *
 * Once the battery is charged, the charger stops by itself, and doesn't
 * start again until the pin is toggled. With the battery's fuel gauge given,
 * the driver does so once the battery's voltage has fallen far enough, as
 * Samsung's does.
 *
 * Userspace can hold the charging off while the port powers the system
 * (charge_behaviour inhibit-charge), with the same pin: to keep the battery
 * below a charge limit, for one. It can also lower the float voltage
 * (constant_charge_voltage), as an ageing battery takes less: the charger
 * then charges to the lower of that and the battery's own for its
 * temperature. And it can lower the charge current
 * (constant_charge_current), to charge with less heat while the screen is on.
 *
 * The port can have its own input current limit (the USB power supply's
 * input_current_limit), as userspace may not want its power at all: below
 * what the charger can limit to, it is suspended, as Samsung's driver does
 * to run the tablet from the battery with a charger plugged in.
 *
 * The charger also powers the USB port, for USB OTG: it then runs as a
 * boost converter from the battery. The driver registers this as the
 * port's VBUS regulator, with Samsung's settings: 5.1 V, up to 1.5 A.
 *
 * A second input (WPCIN), made for a wireless charger, can take a charging
 * dock's 5 V instead, from pogo pins. The driver registers it as a power
 * supply of its own. From the dock, the charger can charge the battery while
 * it powers the USB port.
 *
 * With its interrupt, the charger tells at once of power coming or going, of
 * the end of a charge, and of an overloaded USB port, which the driver then
 * turns off, as Samsung's does.
 */

#include <linux/alarmtimer.h>
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/iio/consumer.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_wakeirq.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/string_choices.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#define SM5705_REG_INT1			0x00	/* 4, cleared by reading them */
#define SM5705_REG_INTMSK1		0x04	/* 4, with the bits of STATUS */
#define SM5705_NUM_INT_REGS		4
#define SM5705_REG_STATUS1		0x08
#define SM5705_STATUS1_VBUSPOK		BIT(0)
#define SM5705_STATUS1_VBUSUVLO		BIT(1)
#define SM5705_STATUS1_VBUSOVP		BIT(2)
#define SM5705_STATUS1_WPCINPOK		BIT(4)
#define SM5705_STATUS1_WPCINUVLO	BIT(5)
#define SM5705_REG_STATUS2		0x09
#define SM5705_STATUS2_BATOVP		BIT(1)
#define SM5705_STATUS2_CHGON		BIT(3)
#define SM5705_STATUS2_TOPOFF		BIT(5)
#define SM5705_STATUS2_DONE		BIT(6)
#define SM5705_REG_STATUS3		0x0a
#define SM5705_STATUS3_THEMSHDN		BIT(1)
#define SM5705_STATUS3_OTGFAIL		BIT(2)
#define SM5705_REG_STATUS4		0x0b
#define SM5705_REG_CNTL			0x0c
#define SM5705_CNTL_OPMODE		GENMASK(2, 0)
#define SM5705_OPMODE_SUSPEND		0
#define SM5705_OPMODE_WPC_OTG_CHG_ON	3	/* from WPCIN, and USB OTG */
#define SM5705_OPMODE_CHG_ON		5
#define SM5705_OPMODE_USB_OTG		7
#define SM5705_REG_VBUSCNTL		0x0d
#define SM5705_VBUSCNTL_LIMIT		GENMASK(6, 0)	/* 100 mA + 25 mA steps */
#define SM5705_REG_WPCINCNTL		0x0e
#define SM5705_WPCINCNTL_LIMIT		GENMASK(5, 0)	/* as VBUSCNTL's */
#define SM5705_REG_CHGCNTL1		0x0f
#define SM5705_REG_CHGCNTL2		0x10	/* from VBUS */
#define SM5705_REG_CHGCNTL3		0x11	/* from WPCIN */
#define SM5705_CHGCNTL_FASTCHG		GENMASK(5, 0)	/* 100 mA + 50 mA steps */
#define SM5705_FASTCHG_BASE_MA		100
#define SM5705_FASTCHG_STEP_MA		50
#define SM5705_FASTCHG_MIN_MA		200
#define SM5705_FASTCHG_MAX_MA		3250
#define SM5705_REG_CHGCNTL4		0x12
#define SM5705_CHGCNTL4_AUTOSTOP	BIT(6)	/* off once charged */
#define SM5705_CHGCNTL4_BATREG		GENMASK(5, 0)
#define SM5705_REG_CHGCNTL5		0x13
#define SM5705_CHGCNTL5_FREQSEL		GENMASK(5, 4)
#define SM5705_FREQSEL_3MHZ		0
#define SM5705_FREQSEL_1_5MHZ		2
#define SM5705_CHGCNTL5_TOPOFF		GENMASK(3, 0)	/* 100 mA + 25 mA steps */
#define SM5705_TOPOFF_BASE_MA		100
#define SM5705_TOPOFF_STEP_MA		25
#define SM5705_TOPOFF_MAX_MA		475
#define SM5705_REG_CHGCNTL6		0x14
#define SM5705_CHGCNTL6_OTG_CURRENT	GENMASK(3, 2)
#define SM5705_OTG_CURRENT_500MA	0
#define SM5705_OTG_CURRENT_1500MA	3
#define SM5705_CHGCNTL6_BST_IQ3LIMIT	GENMASK(1, 0)	/* the boost's own current */
#define SM5705_BST_IQ3LIMIT_3500MA	2
#define SM5705_REG_CHGCNTL7		0x15
#define SM5705_CHGCNTL7_AICLTH		GENMASK(7, 6)	/* 4.5 V + 0.1 V steps */
#define SM5705_CHGCNTL7_AICLEN		BIT(5)
#define SM5705_CHGCNTL7_OVPSEL		BIT(2)	/* VBUS overvoltage for 9 V */
#define SM5705_CHGCNTL7_AUTOSET		BIT(1)
#define SM5705_REG_CHGCNTL8		0x16
#define SM5705_CHGCNTL8_TOPOFF_TIMER	GENMASK(4, 3)
#define SM5705_TOPOFF_TIMER_45MIN	3
#define SM5705_REG_FLEDCNTL6		0x20
#define SM5705_FLEDCNTL6_BSTOUT		GENMASK(3, 0)	/* 4.0 V + 0.1 V steps */
#define SM5705_BSTOUT_4500MV		0x5
#define SM5705_BSTOUT_5100MV		0xb
#define SM5705_REG_DEVICEID		0x37

#define SM5705_LIMIT_MIN_MA		100
#define SM5705_LIMIT_STEP_MA		25
#define SM5705_LIMIT_MAX_MA		3275

#define SM5705_BATREG_MIN_MV		4010
#define SM5705_BATREG_MAX_MV		4620

/*
 * Samsung's input current limits and fast charge currents (cable-info in
 * its device tree), in mA
 */
#define SM5705_LIMIT_SDP_MA		475
#define SM5705_LIMIT_CDP_MA		1000
#define SM5705_LIMIT_DCP_MA		1800
#define SM5705_CHARGE_SDP_MA		475
#define SM5705_CHARGE_CDP_MA		1000
#define SM5705_CHARGE_DCP_MA		2100
/* From a charging dock on the pogo pins */
#define SM5705_LIMIT_DOCK_MA		1500
#define SM5705_CHARGE_DOCK_MA		1500

/*
 * For a port that offers more: Samsung's 15 W (pd_charging_charge_power), up
 * to 3 A (max_input_current), and its fast charge current for a fast
 * charger, which takes 12 W or more
 */
#define SM5705_PORT_MAX_MW		15000
#define SM5705_PORT_MAX_MA		3000
#define SM5705_CHARGE_FAST_MA		3000
#define SM5705_FAST_MIN_MW		12000
/* Above this, the port gives only what it offers */
#define SM5705_PORT_5V_MAX_MV		5500

/*
 * Charging for heat, as the cooling device's levels: the most input power
 * and fast charge current. 1: less than a fast charger's; 2: Samsung's for
 * the screen's or an app's heat (siop_*_limit_current: 1.2 A at 5 V, 0.7 A
 * at 9 V, 1 A of charge); 3: next to none.
 */
static const struct {
	unsigned int mw;
	unsigned int charge_ma;
} sm5705_chg_cooling[] = {
	{ UINT_MAX, UINT_MAX },
	{ 9000, SM5705_CHARGE_DCP_MA },
	{ 6000, 1000 },
	{ 2500, 500 },
};

/*
 * How often the battery's temperature is checked while plugged in, and once
 * the battery is charged or held off from charging, its voltage
 */
#define SM5705_CHG_POLL_SEC		30
#define SM5705_CHG_POLL_IDLE_SEC	300

/*
 * How far back past a limit, in tenths of a degree, the temperature has to
 * be before the charging changes back: Samsung's
 */
#define SM5705_CHG_HYST_DECIDEG		50
#define SM5705_CHG_HYST_WARM_DECIDEG	20

/*
 * How far the battery's voltage falls below the float voltage before it is
 * charged again, normally and past its alert temperatures: Samsung's
 * (recharge_condition_vcell and swelling_low_rechg_thr)
 */
#define SM5705_CHG_RECHARGE_UV		70000
#define SM5705_CHG_RECHARGE_ALERT_UV	150000

/*
 * In the cool region, a battery is charged to a lower voltage too below
 * this: Samsung's (swelling_low_temp_block_2nd, swelling_drop_float_voltage)
 */
#define SM5705_CHG_VERY_COOL_DECIDEG	50
#define SM5705_CHG_VERY_COOL_UV		4150000

/* How long the charging is off for the charger to start it again */
#define SM5705_CHG_TOGGLE_MS		10

/* The battery's temperature regions, coldest first */
enum sm5705_chg_zone {
	SM5705_ZONE_COLD,	/* below the operating range: no charging */
	SM5705_ZONE_VERY_COOL,	/* well below the low alert temperature */
	SM5705_ZONE_COOL,	/* below the low alert temperature */
	SM5705_ZONE_NORMAL,
	SM5705_ZONE_WARM,	/* above the high alert temperature */
	SM5705_ZONE_HOT,	/* above the operating range: no charging */
};

static const char * const sm5705_chg_zone_names[] = {
	[SM5705_ZONE_COLD] = "cold",
	[SM5705_ZONE_VERY_COOL] = "very cool",
	[SM5705_ZONE_COOL] = "cool",
	[SM5705_ZONE_NORMAL] = "normal",
	[SM5705_ZONE_WARM] = "warm",
	[SM5705_ZONE_HOT] = "hot",
};

/* What the interrupt is for: see sm5705_chg_irq() */
static const u8 sm5705_chg_events[SM5705_NUM_INT_REGS] = {
	SM5705_STATUS1_VBUSPOK | SM5705_STATUS1_VBUSOVP |
	SM5705_STATUS1_WPCINPOK | SM5705_STATUS1_WPCINUVLO,
	SM5705_STATUS2_DONE,
	SM5705_STATUS3_THEMSHDN | SM5705_STATUS3_OTGFAIL,
};

struct sm5705_chg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply *dock_psy;	/* WPCIN's, if there is a dock */
	struct regulator_dev *otg_rdev;
	struct power_supply_battery_info *info;	/* NULL with no battery */
	struct iio_channel *temp;	/* the battery's thermistor, if any */
	struct gpio_desc *enable;	/* the charge enable pin, if any */
	struct work_struct work;
	struct alarm alarm;
	struct mutex lock;	/* the charger's settings */
	int usb_type;		/* that the charger was set for, or -1 */
	unsigned int limit_ma;	/* the input current limit for the port */
	unsigned int charge_ma;	/* the fast charge current for the port */
	unsigned int dock_limit_ma;	/* the same for the dock, 0 with none */
	unsigned int dock_charge_ma;
	enum sm5705_chg_zone zone;	/* the temperature region, plugged in */
	bool charging_set;	/* the charging was set for the port and zone */
	bool done;		/* charged, as of the last check */
	bool inhibit;		/* charge_behaviour is inhibit-charge */
	int health;		/* as of the last check */
	int float_max_uv;	/* userspace's float voltage, 0 for none */
	unsigned int charge_max_ma;	/* and fast charge current */
	unsigned long cooling;	/* the cooling device's level */
	bool stopping;		/* no more updates */
	struct mutex opmode_lock;	/* the operating mode; taken after lock */
	bool otg;		/* powers the USB port */
	bool docked;		/* takes power from the dock */
	bool suspended;		/* takes none from the port */
};

static unsigned int sm5705_chg_limit_ma(int usb_type)
{
	switch (usb_type) {
	case POWER_SUPPLY_USB_TYPE_DCP:
		return SM5705_LIMIT_DCP_MA;
	case POWER_SUPPLY_USB_TYPE_CDP:
		return SM5705_LIMIT_CDP_MA;
	default:
		return SM5705_LIMIT_SDP_MA;
	}
}

static unsigned int sm5705_chg_charge_ma(int usb_type)
{
	switch (usb_type) {
	case POWER_SUPPLY_USB_TYPE_DCP:
		return SM5705_CHARGE_DCP_MA;
	case POWER_SUPPLY_USB_TYPE_CDP:
		return SM5705_CHARGE_CDP_MA;
	default:
		return SM5705_CHARGE_SDP_MA;
	}
}

static unsigned int sm5705_chg_limit_from_reg(unsigned int reg)
{
	return SM5705_LIMIT_MIN_MA + SM5705_LIMIT_STEP_MA *
	       FIELD_GET(SM5705_VBUSCNTL_LIMIT, reg);
}

static unsigned int sm5705_chg_fastchg_from_reg(unsigned int reg)
{
	return SM5705_FASTCHG_BASE_MA + SM5705_FASTCHG_STEP_MA *
	       FIELD_GET(SM5705_CHGCNTL_FASTCHG, reg);
}

static unsigned int sm5705_chg_topoff_from_reg(unsigned int reg)
{
	return SM5705_TOPOFF_BASE_MA + SM5705_TOPOFF_STEP_MA *
	       FIELD_GET(SM5705_CHGCNTL5_TOPOFF, reg);
}

/* The float voltage, in mV: 3.8 V, 4.0 V, then 4.01 V in 10 mV steps */
static unsigned int sm5705_chg_batreg_from_reg(unsigned int reg)
{
	unsigned int val = FIELD_GET(SM5705_CHGCNTL4_BATREG, reg);

	if (val == 0)
		return 3800;
	if (val == 1)
		return 4000;
	return 4010 + (val - 2) * 10;
}

static int sm5705_chg_read(struct sm5705_chg *chg, unsigned int reg,
			   unsigned int *val)
{
	int ret = regmap_read(chg->regmap, reg, val);

	if (ret)
		dev_err(chg->dev, "cannot read register %#x: %d\n", reg, ret);
	return ret;
}

static void sm5705_chg_log_state(struct sm5705_chg *chg, const char *when)
{
	unsigned int status1, status2, cntl, vbus, fastchg, batreg, chgcntl7;

	if (sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1) ||
	    sm5705_chg_read(chg, SM5705_REG_STATUS2, &status2) ||
	    sm5705_chg_read(chg, SM5705_REG_CNTL, &cntl) ||
	    sm5705_chg_read(chg, SM5705_REG_VBUSCNTL, &vbus) ||
	    sm5705_chg_read(chg, SM5705_REG_CHGCNTL2, &fastchg) ||
	    sm5705_chg_read(chg, SM5705_REG_CHGCNTL4, &batreg) ||
	    sm5705_chg_read(chg, SM5705_REG_CHGCNTL7, &chgcntl7))
		return;

	dev_dbg(chg->dev,
		"%s: VBUS %s, input limit %u mA, fast charge %u mA, float %u mV, AICL %s, mode %u, status %#04x %#04x\n",
		when, str_on_off(status1 & SM5705_STATUS1_VBUSPOK),
		sm5705_chg_limit_from_reg(vbus),
		sm5705_chg_fastchg_from_reg(fastchg),
		sm5705_chg_batreg_from_reg(batreg),
		str_on_off(chgcntl7 & SM5705_CHGCNTL7_AICLEN),
		(unsigned int)FIELD_GET(SM5705_CNTL_OPMODE, cntl),
		status1, status2);
}

static int sm5705_chg_set_limit(struct sm5705_chg *chg, unsigned int ma)
{
	unsigned int val;

	ma = clamp(ma, SM5705_LIMIT_MIN_MA, SM5705_LIMIT_MAX_MA);
	val = (ma - SM5705_LIMIT_MIN_MA) / SM5705_LIMIT_STEP_MA;

	return regmap_update_bits(chg->regmap, SM5705_REG_VBUSCNTL,
				  SM5705_VBUSCNTL_LIMIT,
				  FIELD_PREP(SM5705_VBUSCNTL_LIMIT, val));
}

static int sm5705_chg_set_dock_limit(struct sm5705_chg *chg, unsigned int ma)
{
	unsigned int val;

	ma = clamp(ma, SM5705_LIMIT_MIN_MA, SM5705_LIMIT_DOCK_MA);
	val = (ma - SM5705_LIMIT_MIN_MA) / SM5705_LIMIT_STEP_MA;

	return regmap_update_bits(chg->regmap, SM5705_REG_WPCINCNTL,
				  SM5705_WPCINCNTL_LIMIT,
				  FIELD_PREP(SM5705_WPCINCNTL_LIMIT, val));
}

/* The fast charge current from the input whose register is given */
static int sm5705_chg_set_fastchg(struct sm5705_chg *chg, unsigned int reg,
				  unsigned int ma)
{
	unsigned int val;

	ma = clamp(ma, SM5705_FASTCHG_MIN_MA, SM5705_FASTCHG_MAX_MA);
	val = (ma - SM5705_FASTCHG_BASE_MA) / SM5705_FASTCHG_STEP_MA;

	return regmap_update_bits(chg->regmap, reg,
				  SM5705_CHGCNTL_FASTCHG,
				  FIELD_PREP(SM5705_CHGCNTL_FASTCHG, val));
}

static int sm5705_chg_set_batreg(struct sm5705_chg *chg, unsigned int mv)
{
	unsigned int val;

	mv = clamp(mv, SM5705_BATREG_MIN_MV, SM5705_BATREG_MAX_MV);
	val = (mv - SM5705_BATREG_MIN_MV) / 10 + 2;

	return regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL4,
				  SM5705_CHGCNTL4_BATREG,
				  FIELD_PREP(SM5705_CHGCNTL4_BATREG, val));
}

/*
 * The end of the charge: once the current falls to the battery's charge
 * termination current, the charger goes on for 45 minutes, as Samsung's
 * driver sets it, and stops. Kept at the float voltage for longer, a full
 * battery would age faster.
 */
static int sm5705_chg_set_termination(struct sm5705_chg *chg)
{
	int ua = chg->info->charge_term_current_ua;
	unsigned int ma, val;
	int ret;

	if (ua <= 0)
		return 0;

	ma = clamp(ua / 1000, SM5705_TOPOFF_BASE_MA, SM5705_TOPOFF_MAX_MA);
	val = (ma - SM5705_TOPOFF_BASE_MA) / SM5705_TOPOFF_STEP_MA;

	ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL5,
				 SM5705_CHGCNTL5_TOPOFF,
				 FIELD_PREP(SM5705_CHGCNTL5_TOPOFF, val));
	if (ret)
		return ret;

	ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL8,
				 SM5705_CHGCNTL8_TOPOFF_TIMER,
				 FIELD_PREP(SM5705_CHGCNTL8_TOPOFF_TIMER,
					    SM5705_TOPOFF_TIMER_45MIN));
	if (ret)
		return ret;

	return regmap_set_bits(chg->regmap, SM5705_REG_CHGCNTL4,
			       SM5705_CHGCNTL4_AUTOSTOP);
}

/*
 * As Samsung's: the converter switches at 3 MHz to charge or to power the
 * port, and at 1.5 MHz, which loses less, to only power the system
 */
static int sm5705_chg_set_freq(struct sm5705_chg *chg, bool fast)
{
	return regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL5,
				  SM5705_CHGCNTL5_FREQSEL,
				  FIELD_PREP(SM5705_CHGCNTL5_FREQSEL,
					     fast ? SM5705_FREQSEL_3MHZ :
						    SM5705_FREQSEL_1_5MHZ));
}

/* The charge enable pin, and the converter's frequency for it */
static int sm5705_chg_set_enable(struct sm5705_chg *chg, bool enable)
{
	int ret;

	ret = sm5705_chg_set_freq(chg, enable || READ_ONCE(chg->otg));
	if (ret)
		return ret;

	return gpiod_direction_output(chg->enable, enable);
}

/* The battery's temperature, in tenths of a degree */
static int sm5705_chg_get_temp(struct sm5705_chg *chg, int *decidegrees)
{
	int ret;

	ret = iio_read_channel_processed(chg->temp, decidegrees);
	if (ret < 0)
		return ret;

	*decidegrees /= 100;	/* from millidegrees */
	return 0;
}

/*
 * The temperature region, from the battery's limits (in degrees; INT_MIN or
 * INT_MAX if it has none), coming back from the one before only once past
 * its limit by the hysteresis, whatever else changed the charging meanwhile
 */
static enum sm5705_chg_zone sm5705_chg_zone(struct sm5705_chg *chg, int temp)
{
	const struct power_supply_battery_info *info = chg->info;
	enum sm5705_chg_zone zone = chg->zone;

	if (info->temp_max != INT_MAX &&
	    temp > info->temp_max * 10 -
		    (zone == SM5705_ZONE_HOT ? SM5705_CHG_HYST_DECIDEG : 0))
		return SM5705_ZONE_HOT;
	if (info->temp_min != INT_MIN &&
	    temp < info->temp_min * 10 +
		    (zone == SM5705_ZONE_COLD ? SM5705_CHG_HYST_DECIDEG : 0))
		return SM5705_ZONE_COLD;
	if (info->temp_alert_max != INT_MAX &&
	    temp > info->temp_alert_max * 10 -
		    (zone >= SM5705_ZONE_WARM ? SM5705_CHG_HYST_WARM_DECIDEG : 0))
		return SM5705_ZONE_WARM;
	if (info->temp_alert_min != INT_MIN &&
	    temp <= SM5705_CHG_VERY_COOL_DECIDEG +
		    (zone <= SM5705_ZONE_VERY_COOL ? SM5705_CHG_HYST_DECIDEG : 0))
		return SM5705_ZONE_VERY_COOL;
	if (info->temp_alert_min != INT_MIN &&
	    temp < info->temp_alert_min * 10 +
		    (zone <= SM5705_ZONE_COOL ? SM5705_CHG_HYST_DECIDEG : 0))
		return SM5705_ZONE_COOL;
	return SM5705_ZONE_NORMAL;
}

/* The fast charge currents of the inputs, up to the battery's (0 for none) */
static int sm5705_chg_set_currents(struct sm5705_chg *chg, unsigned int max_ma)
{
	unsigned int dock_ma = chg->dock_charge_ma, ma = chg->charge_ma;
	int ret;

	if (max_ma) {
		ma = min(ma, max_ma);
		dock_ma = min(dock_ma, max_ma);
	}

	ret = sm5705_chg_set_fastchg(chg, SM5705_REG_CHGCNTL2, ma);
	if (!ret && chg->dock_psy)
		ret = sm5705_chg_set_fastchg(chg, SM5705_REG_CHGCNTL3, dock_ma);
	return ret;
}

/*
 * Sets the fast charge current and the float voltage for the port and the
 * temperature region, and turns the charging on or off. The battery's
 * values are -EINVAL if it has none.
 */
static int sm5705_chg_set_charging(struct sm5705_chg *chg,
				   enum sm5705_chg_zone zone, int temp)
{
	const struct power_supply_battery_info *info = chg->info;
	int ua = info->constant_charge_current_max_ua;
	int uv = info->constant_charge_voltage_max_uv;
	bool enable = zone != SM5705_ZONE_COLD && zone != SM5705_ZONE_HOT &&
		      !chg->inhibit;
	int ret;

	if (zone == SM5705_ZONE_COOL || zone == SM5705_ZONE_VERY_COOL) {
		if (info->alert_low_temp_charge_current_ua > 0)
			ua = info->alert_low_temp_charge_current_ua;
		if (info->alert_low_temp_charge_voltage_uv > 0)
			uv = info->alert_low_temp_charge_voltage_uv;
		if (zone == SM5705_ZONE_VERY_COOL &&
		    (uv <= 0 || uv > SM5705_CHG_VERY_COOL_UV))
			uv = SM5705_CHG_VERY_COOL_UV;
	} else if (zone == SM5705_ZONE_WARM) {
		if (info->alert_high_temp_charge_current_ua > 0)
			ua = info->alert_high_temp_charge_current_ua;
		if (info->alert_high_temp_charge_voltage_uv > 0)
			uv = info->alert_high_temp_charge_voltage_uv;
	}

	if (chg->float_max_uv && (uv <= 0 || chg->float_max_uv < uv))
		uv = chg->float_max_uv;

	/* With no charge enable pin, as little as the charger charges */
	if (!enable && !chg->enable)
		ua = SM5705_FASTCHG_MIN_MA * 1000;

	ret = sm5705_chg_set_currents(chg, max(ua, 0) / 1000);
	if (!ret && uv > 0)
		ret = sm5705_chg_set_batreg(chg, uv / 1000);
	if (!ret && chg->enable)
		ret = sm5705_chg_set_enable(chg, enable);
	if (ret)
		return ret;

	if (zone != SM5705_ZONE_NORMAL)
		dev_info(chg->dev, "battery %s (%s%d.%d C): %s\n",
			 sm5705_chg_zone_names[zone], temp < 0 ? "-" : "",
			 abs(temp) / 10, abs(temp) % 10,
			 enable ? "charging slower" : "not charging");
	else if (chg->zone != SM5705_ZONE_NORMAL)
		dev_info(chg->dev, "battery back to normal (%s%d.%d C)\n",
			 temp < 0 ? "-" : "", abs(temp) / 10, abs(temp) % 10);
	return 0;
}

/* The port's type, from the MUIC; -1 with nothing plugged in */
static int sm5705_chg_usb_type(struct sm5705_chg *chg)
{
	union power_supply_propval val;
	int ret;

	ret = power_supply_get_property_from_supplier(chg->psy,
						      POWER_SUPPLY_PROP_ONLINE,
						      &val);
	if (ret || !val.intval)
		return -1;

	ret = power_supply_get_property_from_supplier(chg->psy,
						      POWER_SUPPLY_PROP_USB_TYPE,
						      &val);
	if (ret)
		return POWER_SUPPLY_USB_TYPE_UNKNOWN;
	return val.intval;
}

struct sm5705_chg_input {
	int usb_type;		/* -1 with nothing plugged in */
	unsigned int limit_ma;
	unsigned int charge_ma;
	unsigned int dock_limit_ma;	/* 0 with no dock */
	unsigned int dock_charge_ma;
	bool suspend;		/* the port's limit is less than the charger's least */
};

/* Less for heat, and up to userspace's current */
static void sm5705_chg_limit_input(struct sm5705_chg *chg, unsigned int mv,
				   unsigned int *limit_ma,
				   unsigned int *charge_ma)
{
	if (chg->cooling) {
		*limit_ma = min(*limit_ma,
				sm5705_chg_cooling[chg->cooling].mw * 1000 / mv);
		*charge_ma = min(*charge_ma,
				 sm5705_chg_cooling[chg->cooling].charge_ma);
	}
	if (chg->charge_max_ma)
		*charge_ma = min(*charge_ma, chg->charge_max_ma);
}

static bool sm5705_chg_dock_present(struct sm5705_chg *chg)
{
	unsigned int status;

	return chg->dock_psy &&
	       !sm5705_chg_read(chg, SM5705_REG_STATUS1, &status) &&
	       (status & SM5705_STATUS1_WPCINPOK);
}

/*
 * The input current limit and the fast charge current for the port:
 * Samsung's for its type, or for a port that offers more, as much as Samsung
 * takes of it. Above 5 V, only what the port offers; and never more than the
 * port's own limit.
 */
static void sm5705_chg_get_input(struct sm5705_chg *chg,
				 struct sm5705_chg_input *in)
{
	union power_supply_propval val;
	unsigned int ma = 0, mv = 5000, max_ma = SM5705_PORT_MAX_MA;

	*in = (struct sm5705_chg_input){ .usb_type = sm5705_chg_usb_type(chg) };

	/* It holds for the next charger too */
	if (!power_supply_get_property_from_supplier(chg->psy,
						     POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
						     &val) && val.intval >= 0)
		max_ma = val.intval / 1000;
	in->suspend = max_ma < SM5705_LIMIT_MIN_MA;

	if (sm5705_chg_dock_present(chg)) {
		in->dock_limit_ma = SM5705_LIMIT_DOCK_MA;
		in->dock_charge_ma = SM5705_CHARGE_DOCK_MA;
		sm5705_chg_limit_input(chg, mv, &in->dock_limit_ma,
				       &in->dock_charge_ma);
	}

	if (in->usb_type < 0)
		return;

	in->limit_ma = sm5705_chg_limit_ma(in->usb_type);
	in->charge_ma = sm5705_chg_charge_ma(in->usb_type);

	if (!power_supply_get_property_from_supplier(chg->psy,
						     POWER_SUPPLY_PROP_CURRENT_MAX,
						     &val) && val.intval > 0)
		ma = val.intval / 1000;
	if (!power_supply_get_property_from_supplier(chg->psy,
						     POWER_SUPPLY_PROP_VOLTAGE_MAX,
						     &val) && val.intval > 0)
		mv = val.intval / 1000;

	ma = min3(ma, SM5705_PORT_MAX_MA, SM5705_PORT_MAX_MW * 1000 / mv);
	if (mv > SM5705_PORT_5V_MAX_MV)
		in->limit_ma = ma;
	else
		in->limit_ma = max(in->limit_ma, ma);

	in->limit_ma = min(in->limit_ma, max_ma);

	if (in->limit_ma * mv >= SM5705_FAST_MIN_MW * 1000)
		in->charge_ma = SM5705_CHARGE_FAST_MA;

	sm5705_chg_limit_input(chg, mv, &in->limit_ma, &in->charge_ma);
}

static void sm5705_chg_update_charging(struct sm5705_chg *chg)
{
	enum sm5705_chg_zone zone;
	int temp, ret;

	ret = sm5705_chg_get_temp(chg, &temp);
	if (ret) {
		/* Keep the charging as it was, until the next check */
		dev_err_ratelimited(chg->dev,
				    "cannot read the battery's temperature: %d\n",
				    ret);
		return;
	}

	zone = sm5705_chg_zone(chg, temp);
	if (chg->charging_set && zone == chg->zone)
		return;

	ret = sm5705_chg_set_charging(chg, zone, temp);
	if (ret) {
		dev_err(chg->dev, "cannot set the charging: %d\n", ret);
		chg->charging_set = false;
		return;
	}
	chg->zone = zone;
	chg->charging_set = true;
}

/* The battery's voltage, from its fuel gauge */
static int sm5705_chg_get_vbat(struct sm5705_chg *chg, int *uv)
{
	union power_supply_propval val;
	struct power_supply *gauge;
	int ret;

	gauge = power_supply_get_by_reference(dev_fwnode(chg->dev),
					      "siliconmitus,fuel-gauge");
	if (IS_ERR(gauge))
		return PTR_ERR(gauge);
	if (!gauge)
		return -ENODEV;

	ret = power_supply_get_property(gauge, POWER_SUPPLY_PROP_VOLTAGE_NOW,
					&val);
	power_supply_put(gauge);
	if (ret)
		return ret;

	*uv = val.intval;
	return 0;
}

/*
 * Starts the charging again once a charged battery's voltage has fallen.
 * Returns whether the battery got charged or is charged again since the last
 * check.
 */
static bool sm5705_chg_check_done(struct sm5705_chg *chg)
{
	unsigned int status, batreg;
	bool done, changed;
	int below, uv;

	if (sm5705_chg_read(chg, SM5705_REG_STATUS2, &status))
		return false;

	done = status & SM5705_STATUS2_DONE;
	if (done && chg->enable && chg->charging_set && !chg->inhibit &&
	    chg->zone != SM5705_ZONE_COLD && chg->zone != SM5705_ZONE_HOT &&
	    !sm5705_chg_get_vbat(chg, &uv) &&
	    !sm5705_chg_read(chg, SM5705_REG_CHGCNTL4, &batreg)) {
		below = chg->zone == SM5705_ZONE_NORMAL ?
			SM5705_CHG_RECHARGE_UV : SM5705_CHG_RECHARGE_ALERT_UV;
		if (uv <= (int)sm5705_chg_batreg_from_reg(batreg) * 1000 - below) {
			gpiod_set_value_cansleep(chg->enable, 0);
			msleep(SM5705_CHG_TOGGLE_MS);
			gpiod_set_value_cansleep(chg->enable, 1);
			dev_dbg(chg->dev, "charging again from %d uV\n", uv);
			done = false;
		}
	}

	changed = done != chg->done;
	chg->done = done;
	return changed;
}

/*
 * The operating mode, for whether the charger powers the USB port, and
 * whether from the dock or the battery; or suspended, to take nothing from
 * the port, unless there is a dock, as that would take its power too. As
 * Samsung's: from USB OTG, a tenth of a second suspended for the battery's
 * regulation to settle.
 */
static int sm5705_chg_set_opmode(struct sm5705_chg *chg)
{
	unsigned int val, mode = SM5705_OPMODE_CHG_ON;
	int ret;

	lockdep_assert_held(&chg->opmode_lock);

	if (chg->otg)
		mode = chg->docked ? SM5705_OPMODE_WPC_OTG_CHG_ON :
				     SM5705_OPMODE_USB_OTG;
	else if (chg->suspended && !chg->docked)
		mode = SM5705_OPMODE_SUSPEND;

	ret = regmap_read(chg->regmap, SM5705_REG_CNTL, &val);
	if (ret)
		return ret;
	val = FIELD_GET(SM5705_CNTL_OPMODE, val);
	if (val == mode)
		return 0;

	if (val == SM5705_OPMODE_USB_OTG && mode == SM5705_OPMODE_CHG_ON) {
		ret = regmap_update_bits(chg->regmap, SM5705_REG_CNTL,
					 SM5705_CNTL_OPMODE,
					 SM5705_OPMODE_SUSPEND);
		if (ret)
			return ret;
		msleep(100);
	}

	return regmap_update_bits(chg->regmap, SM5705_REG_CNTL,
				  SM5705_CNTL_OPMODE, mode);
}

/* Takes the dock's power, or stops to */
static void sm5705_chg_set_dock(struct sm5705_chg *chg, unsigned int limit_ma)
{
	int ret = 0;

	if (limit_ma)
		ret = sm5705_chg_set_dock_limit(chg, limit_ma);
	if (ret)
		dev_err(chg->dev, "cannot set the dock's input limit: %d\n", ret);

	guard(mutex)(&chg->opmode_lock);
	if (chg->docked == !!limit_ma)
		return;

	chg->docked = limit_ma;
	/* Otherwise the charger takes either input by itself */
	if (chg->otg || chg->suspended) {
		ret = sm5705_chg_set_opmode(chg);
		if (ret)
			dev_err(chg->dev, "cannot set the mode: %d\n", ret);
	}
	dev_info(chg->dev, "dock %s\n",
		 chg->docked ? "connected" : "disconnected");
}

/* Whether to take nothing from the port */
static int sm5705_chg_set_suspended(struct sm5705_chg *chg, bool suspended)
{
	bool before = chg->suspended;
	int ret;

	guard(mutex)(&chg->opmode_lock);

	chg->suspended = suspended;
	ret = sm5705_chg_set_opmode(chg);
	if (ret) {
		chg->suspended = before;
		dev_err(chg->dev, "cannot %s the charger: %d\n",
			suspended ? "suspend" : "resume", ret);
		return ret;
	}

	dev_info(chg->dev, "%s the port's power\n",
		 suspended ? "not taking" : "taking");
	return 0;
}

static int sm5705_chg_get_health(struct sm5705_chg *chg, int *health)
{
	unsigned int status1, status2, status3;
	int ret;

	ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1) ?:
	      sm5705_chg_read(chg, SM5705_REG_STATUS2, &status2) ?:
	      sm5705_chg_read(chg, SM5705_REG_STATUS3, &status3);
	if (ret)
		return ret;

	if (status1 & SM5705_STATUS1_VBUSOVP)
		*health = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else if (status2 & SM5705_STATUS2_BATOVP)
		*health = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else if (status3 & SM5705_STATUS3_THEMSHDN)
		*health = POWER_SUPPLY_HEALTH_OVERHEAT;
	else
		*health = POWER_SUPPLY_HEALTH_GOOD;
	return 0;
}

/* Sets the charger for its inputs and the battery's temperature */
static bool sm5705_chg_update(struct sm5705_chg *chg)
{
	struct sm5705_chg_input in;
	bool plugged, changed = false;
	int usb_type, health, ret;

	guard(mutex)(&chg->lock);

	sm5705_chg_get_input(chg, &in);
	usb_type = in.usb_type;
	plugged = usb_type >= 0 || in.dock_limit_ma;

	if (in.dock_limit_ma != chg->dock_limit_ma ||
	    in.dock_charge_ma != chg->dock_charge_ma) {
		changed = !in.dock_limit_ma != !chg->dock_limit_ma;
		sm5705_chg_set_dock(chg, in.dock_limit_ma);
		chg->dock_limit_ma = in.dock_limit_ma;
		chg->dock_charge_ma = in.dock_charge_ma;
		chg->charging_set = false;
		if (changed)
			power_supply_changed(chg->dock_psy);
	}

	if (in.suspend != chg->suspended)
		changed |= !sm5705_chg_set_suspended(chg, in.suspend);

	if (usb_type != chg->usb_type || in.limit_ma != chg->limit_ma ||
	    in.charge_ma != chg->charge_ma) {
		chg->usb_type = usb_type;
		chg->limit_ma = in.limit_ma;
		chg->charge_ma = in.charge_ma;
		chg->charging_set = false;
		changed = true;

		/*
		 * Unplugged, the limit stays for the next charger, until its
		 * type
		 */
		if (usb_type >= 0) {
			ret = sm5705_chg_set_limit(chg, in.limit_ma);
			if (ret)
				dev_err(chg->dev,
					"cannot set the input limit: %d\n", ret);
			else
				dev_info(chg->dev,
					 "input limit %u mA, fast charge %u mA\n",
					 in.limit_ma, in.charge_ma);
		}
	}

	if (!plugged) {
		/* It doesn't go by the temperature until the next charger */
		chg->zone = SM5705_ZONE_NORMAL;
		chg->done = false;
	} else if (chg->info) {
		enum sm5705_chg_zone zone = chg->zone;
		bool set = chg->charging_set;

		sm5705_chg_update_charging(chg);
		changed |= !set || zone != chg->zone;
		changed |= sm5705_chg_check_done(chg);
	} else if (!chg->temp && !chg->charging_set) {
		/* With no thermistor, the charge current for the port */
		ret = sm5705_chg_set_currents(chg, 0);
		if (!ret && chg->enable)
			ret = sm5705_chg_set_enable(chg, !chg->inhibit);
		if (ret)
			dev_err(chg->dev, "cannot set the charging: %d\n", ret);
		chg->charging_set = !ret;
	}

	if (!sm5705_chg_get_health(chg, &health) && health != chg->health) {
		if (health != POWER_SUPPLY_HEALTH_GOOD)
			dev_warn(chg->dev, "charger or its input %s\n",
				 health == POWER_SUPPLY_HEALTH_OVERHEAT ?
				 "too hot" : "over voltage");
		chg->health = health;
		changed = true;
	}

	if (changed)
		sm5705_chg_log_state(chg, plugged ? "plugged in" : "unplugged");

	/* Check again while plugged in, from suspend too */
	if (plugged && chg->info)
		alarm_start_timer(&chg->alarm,
				  ktime_set(chg->done || chg->inhibit ?
					    SM5705_CHG_POLL_IDLE_SEC :
					    SM5705_CHG_POLL_SEC, 0), true);
	else
		alarm_try_to_cancel(&chg->alarm);

	return changed;
}

static void sm5705_chg_work(struct work_struct *work)
{
	struct sm5705_chg *chg = container_of(work, struct sm5705_chg, work);

	if (sm5705_chg_update(chg))
		power_supply_changed(chg->psy);
	pm_relax(chg->dev);
}

/* Keeps the system up until the charger is set */
static void sm5705_chg_queue_update(struct sm5705_chg *chg)
{
	if (READ_ONCE(chg->stopping))
		return;

	pm_stay_awake(chg->dev);
	queue_work(system_freezable_wq, &chg->work);
}

static void sm5705_chg_alarm(struct alarm *alarm, ktime_t now)
{
	sm5705_chg_queue_update(container_of(alarm, struct sm5705_chg, alarm));
}

static void sm5705_chg_external_power_changed(struct power_supply *psy)
{
	sm5705_chg_queue_update(power_supply_get_drvdata(psy));
}

/* Whether the charging is off: held off, suspended, or for the temperature */
static bool sm5705_chg_stopped(struct sm5705_chg *chg)
{
	guard(mutex)(&chg->lock);

	return chg->inhibit || (chg->suspended && !chg->docked) ||
	       (chg->charging_set && chg->info &&
		(chg->zone == SM5705_ZONE_COLD || chg->zone == SM5705_ZONE_HOT));
}

static bool sm5705_chg_powered(struct sm5705_chg *chg, unsigned int status1)
{
	return status1 & (SM5705_STATUS1_VBUSPOK |
			  (chg->dock_psy ? SM5705_STATUS1_WPCINPOK : 0));
}

/* Whether the dock is the only source */
static bool sm5705_chg_from_dock(struct sm5705_chg *chg)
{
	guard(mutex)(&chg->lock);

	return chg->dock_limit_ma && chg->usb_type < 0;
}

static int sm5705_chg_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct sm5705_chg *chg = power_supply_get_drvdata(psy);
	unsigned int status1, status2, reg;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1);
		if (ret)
			return ret;
		val->intval = sm5705_chg_powered(chg, status1);
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1) ?:
		      sm5705_chg_read(chg, SM5705_REG_STATUS2, &status2);
		if (ret)
			return ret;
		if (!sm5705_chg_powered(chg, status1))
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else if (sm5705_chg_stopped(chg))
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		else if (status2 & SM5705_STATUS2_DONE)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if (status2 & SM5705_STATUS2_CHGON)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		return sm5705_chg_get_health(chg, &val->intval);
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		if (sm5705_chg_from_dock(chg))
			ret = sm5705_chg_read(chg, SM5705_REG_WPCINCNTL, &reg);
		else
			ret = sm5705_chg_read(chg, SM5705_REG_VBUSCNTL, &reg);
		if (ret)
			return ret;
		val->intval = sm5705_chg_limit_from_reg(reg) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		ret = sm5705_chg_read(chg, sm5705_chg_from_dock(chg) ?
				      SM5705_REG_CHGCNTL3 : SM5705_REG_CHGCNTL2,
				      &reg);
		if (ret)
			return ret;
		val->intval = sm5705_chg_fastchg_from_reg(reg) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		ret = sm5705_chg_read(chg, SM5705_REG_CHGCNTL4, &reg);
		if (ret)
			return ret;
		val->intval = sm5705_chg_batreg_from_reg(reg) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
		ret = sm5705_chg_read(chg, SM5705_REG_CHGCNTL5, &reg);
		if (ret)
			return ret;
		val->intval = sm5705_chg_topoff_from_reg(reg) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR:
		scoped_guard(mutex, &chg->lock)
			val->intval = chg->inhibit ?
				POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE :
				POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO;
		return 0;
	default:
		return -EINVAL;
	}
}

static int sm5705_chg_set_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   const union power_supply_propval *val)
{
	struct sm5705_chg *chg = power_supply_get_drvdata(psy);
	bool inhibit;

	switch (psp) {
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		/* Followed with the battery's temperature, so with its limits */
		if (!chg->info)
			return -EOPNOTSUPP;
		if (val->intval < SM5705_BATREG_MIN_MV * 1000 ||
		    val->intval > SM5705_BATREG_MAX_MV * 1000)
			return -EINVAL;

		scoped_guard(mutex, &chg->lock) {
			if (val->intval == chg->float_max_uv)
				return 0;
			chg->float_max_uv = val->intval;
			chg->charging_set = false;
		}
		dev_dbg(chg->dev, "float voltage at most %d uV\n", val->intval);
		sm5705_chg_queue_update(chg);
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		if (val->intval < SM5705_FASTCHG_MIN_MA * 1000 ||
		    val->intval > SM5705_FASTCHG_MAX_MA * 1000)
			return -EINVAL;

		scoped_guard(mutex, &chg->lock)
			chg->charge_max_ma = val->intval / 1000;
		dev_dbg(chg->dev, "charge current at most %d uA\n", val->intval);
		sm5705_chg_queue_update(chg);
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR:
		/* The pin is what holds the charging off */
		if (!chg->enable)
			return -EOPNOTSUPP;

		inhibit = val->intval ==
			  POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE;
		scoped_guard(mutex, &chg->lock) {
			if (inhibit == chg->inhibit)
				return 0;
			chg->inhibit = inhibit;
			chg->charging_set = false;
		}
		dev_dbg(chg->dev, "charging %s\n", inhibit ? "held off" : "allowed");
		sm5705_chg_queue_update(chg);
		return 0;
	default:
		return -EINVAL;
	}
}

static int sm5705_chg_property_is_writeable(struct power_supply *psy,
					    enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE ||
	       psp == POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT ||
	       psp == POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR;
}

static const enum power_supply_property sm5705_chg_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
	POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR,
};

/*
 * Of no type userspace counts as a power source: the MUIC's power supply
 * is the port, which Android shows
 */
static const struct power_supply_desc sm5705_chg_desc = {
	.name = "sm5705-charger",
	.type = POWER_SUPPLY_TYPE_UNKNOWN,
	.charge_behaviours = BIT(POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO) |
			     BIT(POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE),
	.properties = sm5705_chg_properties,
	.num_properties = ARRAY_SIZE(sm5705_chg_properties),
	.get_property = sm5705_chg_get_property,
	.set_property = sm5705_chg_set_property,
	.property_is_writeable = sm5705_chg_property_is_writeable,
	.external_power_changed = sm5705_chg_external_power_changed,
};

static int sm5705_dock_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct sm5705_chg *chg = power_supply_get_drvdata(psy);
	unsigned int status;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status);
		if (ret)
			return ret;
		val->intval = !!(status & SM5705_STATUS1_WPCINPOK);
		return 0;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		val->intval = SM5705_LIMIT_DOCK_MA * 1000;
		return 0;
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property sm5705_dock_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
};

static const struct power_supply_desc sm5705_dock_desc = {
	.name = "sm5705-dock",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = sm5705_dock_properties,
	.num_properties = ARRAY_SIZE(sm5705_dock_properties),
	.get_property = sm5705_dock_get_property,
};

static int sm5705_chg_get_max_state(struct thermal_cooling_device *cdev,
				    unsigned long *state)
{
	*state = ARRAY_SIZE(sm5705_chg_cooling) - 1;
	return 0;
}

static int sm5705_chg_get_cur_state(struct thermal_cooling_device *cdev,
				    unsigned long *state)
{
	struct sm5705_chg *chg = cdev->devdata;

	guard(mutex)(&chg->lock);
	*state = chg->cooling;
	return 0;
}

static int sm5705_chg_set_cur_state(struct thermal_cooling_device *cdev,
				    unsigned long state)
{
	struct sm5705_chg *chg = cdev->devdata;

	if (state >= ARRAY_SIZE(sm5705_chg_cooling))
		return -EINVAL;

	scoped_guard(mutex, &chg->lock) {
		if (state == chg->cooling)
			return 0;
		chg->cooling = state;
	}
	dev_dbg(chg->dev, "cooling level %lu\n", state);
	sm5705_chg_queue_update(chg);
	return 0;
}

static const struct thermal_cooling_device_ops sm5705_chg_cooling_ops = {
	.get_max_state = sm5705_chg_get_max_state,
	.get_cur_state = sm5705_chg_get_cur_state,
	.set_cur_state = sm5705_chg_set_cur_state,
};

/* As Samsung's: the boost at 5.1 V and up to 1.5 A, then the charger's mode */
static int sm5705_otg_enable(struct regulator_dev *rdev)
{
	struct sm5705_chg *chg = rdev_get_drvdata(rdev);
	int ret;

	guard(mutex)(&chg->opmode_lock);

	ret = sm5705_chg_set_freq(chg, true);
	if (!ret)
		ret = regmap_update_bits(chg->regmap, SM5705_REG_FLEDCNTL6,
					 SM5705_FLEDCNTL6_BSTOUT,
					 SM5705_BSTOUT_5100MV);
	if (!ret)
		ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL6,
					 SM5705_CHGCNTL6_OTG_CURRENT,
					 FIELD_PREP(SM5705_CHGCNTL6_OTG_CURRENT,
						    SM5705_OTG_CURRENT_1500MA));
	if (ret)
		return ret;

	WRITE_ONCE(chg->otg, true);
	ret = sm5705_chg_set_opmode(chg);
	if (ret)
		WRITE_ONCE(chg->otg, false);
	return ret;
}

/* The mode for charging, then the boost's settings for it */
static int sm5705_otg_turn_off(struct sm5705_chg *chg)
{
	int ret;

	lockdep_assert_held(&chg->opmode_lock);

	WRITE_ONCE(chg->otg, false);
	ret = sm5705_chg_set_opmode(chg);
	if (!ret)
		ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL6,
					 SM5705_CHGCNTL6_OTG_CURRENT,
					 FIELD_PREP(SM5705_CHGCNTL6_OTG_CURRENT,
						    SM5705_OTG_CURRENT_500MA));
	if (!ret)
		ret = regmap_update_bits(chg->regmap, SM5705_REG_FLEDCNTL6,
					 SM5705_FLEDCNTL6_BSTOUT,
					 SM5705_BSTOUT_4500MV);
	return ret;
}

static int sm5705_otg_disable(struct regulator_dev *rdev)
{
	struct sm5705_chg *chg = rdev_get_drvdata(rdev);

	guard(mutex)(&chg->opmode_lock);
	return sm5705_otg_turn_off(chg);
}

static int sm5705_otg_is_enabled(struct regulator_dev *rdev)
{
	struct sm5705_chg *chg = rdev_get_drvdata(rdev);

	guard(mutex)(&chg->opmode_lock);
	return chg->otg;
}

static const struct regulator_ops sm5705_otg_ops = {
	.enable = sm5705_otg_enable,
	.disable = sm5705_otg_disable,
	.is_enabled = sm5705_otg_is_enabled,
};

static const struct regulator_desc sm5705_otg_desc = {
	.name = "usb-otg-vbus",
	.of_match = "usb-otg-vbus",
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.ops = &sm5705_otg_ops,
	.fixed_uV = 5100000,
	.n_voltages = 1,
};

/*
 * The boost gave up, for what is plugged into the USB port takes too much.
 * It stays off until the port turns it on again, for the next device.
 */
static void sm5705_otg_failed(struct sm5705_chg *chg)
{
	int ret;

	scoped_guard(mutex, &chg->opmode_lock) {
		if (!chg->otg)
			return;
		ret = sm5705_otg_turn_off(chg);
	}

	dev_warn(chg->dev, "USB port overloaded, its power is off (%d)\n", ret);
	regulator_notifier_call_chain(chg->otg_rdev,
				      REGULATOR_EVENT_OVER_CURRENT, NULL);
}

static irqreturn_t sm5705_chg_irq(int irq, void *data)
{
	struct sm5705_chg *chg = data;
	bool failed = false, handled = false;
	unsigned int status;
	int i;

	for (i = 0; i < SM5705_NUM_INT_REGS; i++) {
		if (regmap_read(chg->regmap, SM5705_REG_INT1 + i, &status))
			continue;
		status &= sm5705_chg_events[i];
		handled |= status;
		failed |= i == 2 && (status & SM5705_STATUS3_OTGFAIL);
	}
	if (!handled)
		return IRQ_NONE;

	if (failed &&
	    !sm5705_chg_read(chg, SM5705_REG_STATUS3, &status) &&
	    (status & SM5705_STATUS3_OTGFAIL))
		sm5705_otg_failed(chg);

	/* The rest goes by the state, whatever came before it */
	sm5705_chg_queue_update(chg);
	return IRQ_HANDLED;
}

static int sm5705_chg_setup_irq(struct sm5705_chg *chg, int irq)
{
	unsigned int val;
	int i, ret;

	for (i = 0; i < SM5705_NUM_INT_REGS; i++) {
		ret = regmap_write(chg->regmap, SM5705_REG_INTMSK1 + i,
				   (u8)~sm5705_chg_events[i]);
		/* What came before doesn't matter: an update follows */
		if (!ret)
			ret = regmap_read(chg->regmap, SM5705_REG_INT1 + i, &val);
		if (ret)
			return ret;
	}

	ret = devm_request_threaded_irq(chg->dev, irq, NULL, sm5705_chg_irq,
					IRQF_ONESHOT, dev_name(chg->dev), chg);
	if (ret)
		return ret;

	return devm_pm_set_wake_irq(chg->dev, irq);
}

/* The dock's input, a supply of its own: the fuel gauge's is one, too */
static int sm5705_chg_register_dock(struct sm5705_chg *chg)
{
	struct power_supply_config cfg = { .drv_data = chg };
	struct power_supply *psy;

	cfg.fwnode = device_get_named_child_node(chg->dev, "dock");
	if (!cfg.fwnode)
		return 0;

	/*
	 * The dock's node gets a device from the power supply, which never
	 * binds to a driver. Don't have fw_devlink hold the fuel gauge's probe
	 * back for that.
	 */
	fwnode_dev_initialized(cfg.fwnode, true);

	psy = devm_power_supply_register(chg->dev, &sm5705_dock_desc, &cfg);
	fwnode_handle_put(cfg.fwnode);
	if (IS_ERR(psy))
		return PTR_ERR(psy);

	scoped_guard(mutex, &chg->lock)
		chg->dock_psy = psy;
	return 0;
}

static const struct regmap_config sm5705_chg_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = SM5705_REG_DEVICEID,
};

/*
 * Before the power supply goes, and again after it, for what an update
 * queued meanwhile may have started
 */
static void sm5705_chg_stop(void *data)
{
	struct sm5705_chg *chg = data;

	WRITE_ONCE(chg->stopping, true);
	alarm_cancel(&chg->alarm);
	cancel_work_sync(&chg->work);
	/* The update may have set the alarm again */
	alarm_cancel(&chg->alarm);
	pm_relax(chg->dev);
}

static int sm5705_chg_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {};
	struct regulator_config rcfg = {};
	struct device *dev = &client->dev;
	struct thermal_cooling_device *cdev;
	struct sm5705_chg *chg;
	u8 regs[SM5705_REG_CHGCNTL8 - SM5705_REG_STATUS1 + 1];
	unsigned int id, mode;
	int ret;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	i2c_set_clientdata(client, chg);
	chg->usb_type = -1;
	chg->zone = SM5705_ZONE_NORMAL;
	chg->health = POWER_SUPPLY_HEALTH_GOOD;
	INIT_WORK(&chg->work, sm5705_chg_work);
	alarm_init(&chg->alarm, ALARM_BOOTTIME, sm5705_chg_alarm);
	ret = devm_mutex_init(dev, &chg->lock) ?:
	      devm_mutex_init(dev, &chg->opmode_lock);
	if (ret)
		return ret;

	chg->temp = devm_iio_channel_get(dev, "temp");
	if (IS_ERR(chg->temp)) {
		ret = PTR_ERR(chg->temp);
		if (ret != -ENODEV)
			return dev_err_probe(dev, ret,
					     "cannot get the thermistor\n");
		chg->temp = NULL;
	}

	/* As the bootloader left it, until the battery's temperature is known */
	chg->enable = devm_gpiod_get_optional(dev, "charge-enable", GPIOD_ASIS);
	if (IS_ERR(chg->enable))
		return dev_err_probe(dev, PTR_ERR(chg->enable),
				     "cannot get the charge enable pin\n");

	chg->regmap = devm_regmap_init_i2c(client, &sm5705_chg_regmap_config);
	if (IS_ERR(chg->regmap))
		return dev_err_probe(dev, PTR_ERR(chg->regmap),
				     "cannot set up the registers\n");

	ret = regmap_read(chg->regmap, SM5705_REG_DEVICEID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the device ID\n");

	/* If the bootloader left the port powered, the regulator is on */
	ret = regmap_read(chg->regmap, SM5705_REG_CNTL, &mode);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the mode\n");
	mode = FIELD_GET(SM5705_CNTL_OPMODE, mode);
	chg->otg = mode == SM5705_OPMODE_USB_OTG ||
		   mode == SM5705_OPMODE_WPC_OTG_CHG_ON;

	/* What the bootloader left */
	ret = regmap_bulk_read(chg->regmap, SM5705_REG_STATUS1, regs,
			       ARRAY_SIZE(regs));
	if (!ret)
		dev_dbg(dev, "device ID %#04x, registers %#04x-%#04x: %*ph\n",
			id, SM5705_REG_STATUS1, SM5705_REG_CHGCNTL8,
			(int)ARRAY_SIZE(regs), regs);
	/* After a restart that skipped shutdown: the first update resumes it */
	chg->suspended = !ret &&
		FIELD_GET(SM5705_CNTL_OPMODE,
			  regs[SM5705_REG_CNTL - SM5705_REG_STATUS1]) ==
		SM5705_OPMODE_SUSPEND;
	sm5705_chg_log_state(chg, "at boot");

	/*
	 * As Samsung's: AICL at 4.5 V, VBUS overvoltage protection at its
	 * threshold for 9 V chargers, and no automatic input current setting
	 */
	ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL7,
				 SM5705_CHGCNTL7_AICLTH | SM5705_CHGCNTL7_AICLEN |
				 SM5705_CHGCNTL7_OVPSEL | SM5705_CHGCNTL7_AUTOSET,
				 FIELD_PREP(SM5705_CHGCNTL7_AICLTH, 0) |
				 SM5705_CHGCNTL7_AICLEN | SM5705_CHGCNTL7_OVPSEL);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up the input\n");

	/*
	 * As Samsung's: the boost may take 3.5 A from the battery, which it
	 * needs for 1.5 A at VBUS. At less, it cuts out under load, and starts
	 * again twice a second.
	 */
	ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL6,
				 SM5705_CHGCNTL6_BST_IQ3LIMIT,
				 FIELD_PREP(SM5705_CHGCNTL6_BST_IQ3LIMIT,
					    SM5705_BST_IQ3LIMIT_3500MA));
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up the boost\n");

	ret = devm_device_init_wakeup(dev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set up wakeups\n");

	ret = devm_add_action_or_reset(dev, sm5705_chg_stop, chg);
	if (ret)
		return ret;

	psy_cfg.drv_data = chg;
	psy_cfg.fwnode = dev_fwnode(dev);
	chg->psy = devm_power_supply_register(dev, &sm5705_chg_desc, &psy_cfg);
	if (IS_ERR(chg->psy))
		return dev_err_probe(dev, PTR_ERR(chg->psy),
				     "cannot register the power supply\n");

	ret = sm5705_chg_register_dock(chg);
	if (ret)
		return dev_err_probe(dev, ret, "cannot register the dock\n");

	/* Charging still works without it: only throttling for heat goes */
	cdev = devm_thermal_of_cooling_device_register(dev, 0, "sm5705-charger",
						       chg,
						       &sm5705_chg_cooling_ops);
	if (IS_ERR(cdev))
		dev_warn(dev, "cannot register the cooling device: %pe\n", cdev);

	/* The battery's limits, which following its temperature takes */
	if (chg->temp) {
		struct power_supply_battery_info *info;

		ret = power_supply_get_battery_info(chg->psy, &info);
		if (ret)
			return dev_err_probe(dev, ret,
					     "a thermistor, but no battery\n");
		if (!chg->enable)
			dev_warn(dev,
				 "no charge enable pin: charging can't stop by temperature\n");

		/* The MUIC may have had the charger set already */
		scoped_guard(mutex, &chg->lock) {
			chg->info = info;
			chg->charging_set = false;
			ret = sm5705_chg_set_termination(chg);
		}
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot set up the charge's end\n");
	}

	rcfg.dev = dev;
	rcfg.driver_data = chg;
	rcfg.regmap = chg->regmap;
	chg->otg_rdev = devm_regulator_register(dev, &sm5705_otg_desc, &rcfg);
	if (IS_ERR(chg->otg_rdev))
		return dev_err_probe(dev, PTR_ERR(chg->otg_rdev),
				     "cannot register the USB OTG regulator\n");

	/* Without its interrupt, the charger is checked every 30 seconds */
	if (client->irq > 0) {
		ret = sm5705_chg_setup_irq(chg, client->irq);
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot set up the interrupt\n");
	}

	sm5705_chg_queue_update(chg);

	return 0;
}

/*
 * The charger goes on by itself, as it is set, but for the port's limit,
 * which goes with the system. Another update, for what the
 * other drivers change as they shut down, would find the bus closed.
 */
static void sm5705_chg_shutdown(struct i2c_client *client)
{
	struct sm5705_chg *chg = i2c_get_clientdata(client);

	if (client->irq > 0)
		disable_irq(client->irq);
	sm5705_chg_stop(chg);

	/* Switched off, the tablet is to charge again */
	guard(mutex)(&chg->lock);
	if (chg->suspended)
		sm5705_chg_set_suspended(chg, false);
}

static const struct of_device_id sm5705_chg_of_match[] = {
	{ .compatible = "siliconmitus,sm5705-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5705_chg_of_match);

static const struct i2c_device_id sm5705_chg_id[] = {
	{ "sm5705-charger" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sm5705_chg_id);

static struct i2c_driver sm5705_chg_driver = {
	.driver = {
		.name = "sm5705-charger",
		.of_match_table = sm5705_chg_of_match,
	},
	.probe = sm5705_chg_probe,
	.shutdown = sm5705_chg_shutdown,
	.id_table = sm5705_chg_id,
};
module_i2c_driver(sm5705_chg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5705 charger driver");
MODULE_LICENSE("GPL");
