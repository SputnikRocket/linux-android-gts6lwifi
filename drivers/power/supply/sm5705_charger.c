// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5705 charger
 *
 * The SM5705's charger is in its main block, at the PMIC's I2C address. It
 * takes the USB port's power (VBUS) up to an input current limit, runs the
 * system from it, and charges the battery with what is left, up to a fast
 * charge current and a float voltage. The PMIC's MUIC tells the port's type.
 *
 * This driver sets the input current limit for the port's type, with the
 * values of Samsung's driver for the Galaxy Tab S6 (SM-T860), and turns on
 * the charger's input voltage regulation (AICL) as Samsung's does: it lowers
 * the limit while a charger can't supply it. Without the driver the limit
 * stays at its default, which can be less than the system takes.
 *
 * It leaves the charging itself as the bootloader set it up (the fast charge
 * current, the float voltage and the charge enable pin) and only reports it:
 * Samsung's battery driver also slows and stops the charging by the
 * battery's temperature, which nothing here does yet.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>

#define SM5705_REG_STATUS1		0x08
#define SM5705_STATUS1_VBUSPOK		BIT(0)
#define SM5705_STATUS1_VBUSUVLO		BIT(1)
#define SM5705_STATUS1_VBUSOVP		BIT(2)
#define SM5705_REG_STATUS2		0x09
#define SM5705_STATUS2_BATOVP		BIT(1)
#define SM5705_STATUS2_CHGON		BIT(3)
#define SM5705_STATUS2_TOPOFF		BIT(5)
#define SM5705_STATUS2_DONE		BIT(6)
#define SM5705_REG_STATUS3		0x0a
#define SM5705_STATUS3_THEMSHDN		BIT(1)
#define SM5705_REG_STATUS4		0x0b
#define SM5705_REG_CNTL			0x0c
#define SM5705_CNTL_OPMODE		GENMASK(2, 0)
#define SM5705_REG_VBUSCNTL		0x0d
#define SM5705_VBUSCNTL_LIMIT		GENMASK(6, 0)	/* 100 mA + 25 mA steps */
#define SM5705_REG_CHGCNTL1		0x0f
#define SM5705_REG_CHGCNTL2		0x10
#define SM5705_CHGCNTL2_FASTCHG		GENMASK(5, 0)	/* 100 mA + 50 mA steps */
#define SM5705_REG_CHGCNTL4		0x12
#define SM5705_CHGCNTL4_BATREG		GENMASK(5, 0)
#define SM5705_REG_CHGCNTL5		0x13
#define SM5705_CHGCNTL5_TOPOFF		GENMASK(3, 0)	/* 100 mA + 25 mA steps */
#define SM5705_REG_CHGCNTL7		0x15
#define SM5705_CHGCNTL7_AICLTH		GENMASK(7, 6)	/* 4.5 V + 0.1 V steps */
#define SM5705_CHGCNTL7_AICLEN		BIT(5)
#define SM5705_REG_CHGCNTL8		0x16
#define SM5705_REG_DEVICEID		0x37

#define SM5705_LIMIT_MIN_MA		100
#define SM5705_LIMIT_STEP_MA		25
#define SM5705_LIMIT_MAX_MA		3275

/* Samsung's input current limits (cable-info in its device tree), in mA */
#define SM5705_LIMIT_SDP_MA		475
#define SM5705_LIMIT_CDP_MA		1000
#define SM5705_LIMIT_DCP_MA		1800

struct sm5705_chg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct mutex lock;	/* the input limit's updates */
	int usb_type;		/* that the limit was set for, or -1 */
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

static unsigned int sm5705_chg_limit_from_reg(unsigned int reg)
{
	return SM5705_LIMIT_MIN_MA + SM5705_LIMIT_STEP_MA *
	       FIELD_GET(SM5705_VBUSCNTL_LIMIT, reg);
}

static unsigned int sm5705_chg_fastchg_from_reg(unsigned int reg)
{
	return 100 + 50 * FIELD_GET(SM5705_CHGCNTL2_FASTCHG, reg);
}

static unsigned int sm5705_chg_topoff_from_reg(unsigned int reg)
{
	return 100 + 25 * FIELD_GET(SM5705_CHGCNTL5_TOPOFF, reg);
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

	dev_info(chg->dev,
		 "%s: VBUS %s, input limit %u mA, fast charge %u mA, float %u mV, AICL %s, mode %u, status %#04x %#04x\n",
		 when, status1 & SM5705_STATUS1_VBUSPOK ? "on" : "off",
		 sm5705_chg_limit_from_reg(vbus),
		 sm5705_chg_fastchg_from_reg(fastchg),
		 sm5705_chg_batreg_from_reg(batreg),
		 chgcntl7 & SM5705_CHGCNTL7_AICLEN ? "on" : "off",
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

static void sm5705_chg_update(struct sm5705_chg *chg)
{
	int usb_type, ret;

	mutex_lock(&chg->lock);

	usb_type = sm5705_chg_usb_type(chg);
	if (usb_type == chg->usb_type)
		goto out;
	chg->usb_type = usb_type;

	/* Unplugged, the limit stays for the next charger, until its type */
	if (usb_type >= 0) {
		ret = sm5705_chg_set_limit(chg, sm5705_chg_limit_ma(usb_type));
		if (ret)
			dev_err(chg->dev, "cannot set the input limit: %d\n",
				ret);
	}
	sm5705_chg_log_state(chg, usb_type >= 0 ? "plugged in" : "unplugged");

out:
	mutex_unlock(&chg->lock);
}

static void sm5705_chg_external_power_changed(struct power_supply *psy)
{
	sm5705_chg_update(power_supply_get_drvdata(psy));
	power_supply_changed(psy);
}

static int sm5705_chg_get_property(struct power_supply *psy,
				   enum power_supply_property psp,
				   union power_supply_propval *val)
{
	struct sm5705_chg *chg = power_supply_get_drvdata(psy);
	unsigned int status1, status2, status3, reg;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1);
		if (ret)
			return ret;
		val->intval = !!(status1 & SM5705_STATUS1_VBUSPOK);
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1) ?:
		      sm5705_chg_read(chg, SM5705_REG_STATUS2, &status2);
		if (ret)
			return ret;
		if (!(status1 & SM5705_STATUS1_VBUSPOK))
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		else if (status2 & SM5705_STATUS2_DONE)
			val->intval = POWER_SUPPLY_STATUS_FULL;
		else if (status2 & SM5705_STATUS2_CHGON)
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
		else
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_HEALTH:
		ret = sm5705_chg_read(chg, SM5705_REG_STATUS1, &status1) ?:
		      sm5705_chg_read(chg, SM5705_REG_STATUS2, &status2) ?:
		      sm5705_chg_read(chg, SM5705_REG_STATUS3, &status3);
		if (ret)
			return ret;
		if (status1 & SM5705_STATUS1_VBUSOVP)
			val->intval = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
		else if (status2 & SM5705_STATUS2_BATOVP)
			val->intval = POWER_SUPPLY_HEALTH_OVERVOLTAGE;
		else if (status3 & SM5705_STATUS3_THEMSHDN)
			val->intval = POWER_SUPPLY_HEALTH_OVERHEAT;
		else
			val->intval = POWER_SUPPLY_HEALTH_GOOD;
		return 0;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		ret = sm5705_chg_read(chg, SM5705_REG_VBUSCNTL, &reg);
		if (ret)
			return ret;
		val->intval = sm5705_chg_limit_from_reg(reg) * 1000;
		return 0;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		ret = sm5705_chg_read(chg, SM5705_REG_CHGCNTL2, &reg);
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
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property sm5705_chg_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
};

/*
 * Of no type userspace counts as a power source: the MUIC's power supply
 * is the port, which Android shows
 */
static const struct power_supply_desc sm5705_chg_desc = {
	.name = "sm5705-charger",
	.type = POWER_SUPPLY_TYPE_UNKNOWN,
	.properties = sm5705_chg_properties,
	.num_properties = ARRAY_SIZE(sm5705_chg_properties),
	.get_property = sm5705_chg_get_property,
	.external_power_changed = sm5705_chg_external_power_changed,
};

static const struct regmap_config sm5705_chg_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = SM5705_REG_DEVICEID,
};

static int sm5705_chg_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {};
	struct device *dev = &client->dev;
	struct sm5705_chg *chg;
	u8 regs[SM5705_REG_CHGCNTL8 - SM5705_REG_STATUS1 + 1];
	unsigned int id;
	int ret;

	chg = devm_kzalloc(dev, sizeof(*chg), GFP_KERNEL);
	if (!chg)
		return -ENOMEM;

	chg->dev = dev;
	chg->usb_type = -1;
	ret = devm_mutex_init(dev, &chg->lock);
	if (ret)
		return ret;

	chg->regmap = devm_regmap_init_i2c(client, &sm5705_chg_regmap_config);
	if (IS_ERR(chg->regmap))
		return dev_err_probe(dev, PTR_ERR(chg->regmap),
				     "cannot set up the registers\n");

	ret = regmap_read(chg->regmap, SM5705_REG_DEVICEID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the device ID\n");

	/* What the bootloader left, for comparison with stock */
	ret = regmap_bulk_read(chg->regmap, SM5705_REG_STATUS1, regs,
			       ARRAY_SIZE(regs));
	if (!ret)
		dev_info(dev, "device ID %#04x, registers %#04x-%#04x: %*ph\n",
			 id, SM5705_REG_STATUS1, SM5705_REG_CHGCNTL8,
			 (int)ARRAY_SIZE(regs), regs);
	sm5705_chg_log_state(chg, "at boot");

	/* As Samsung's: AICL at 4.5 V */
	ret = regmap_update_bits(chg->regmap, SM5705_REG_CHGCNTL7,
				 SM5705_CHGCNTL7_AICLTH | SM5705_CHGCNTL7_AICLEN,
				 FIELD_PREP(SM5705_CHGCNTL7_AICLTH, 0) |
				 SM5705_CHGCNTL7_AICLEN);
	if (ret)
		return dev_err_probe(dev, ret, "cannot turn AICL on\n");

	psy_cfg.drv_data = chg;
	psy_cfg.fwnode = dev_fwnode(dev);
	chg->psy = devm_power_supply_register(dev, &sm5705_chg_desc, &psy_cfg);
	if (IS_ERR(chg->psy))
		return dev_err_probe(dev, PTR_ERR(chg->psy),
				     "cannot register the power supply\n");

	sm5705_chg_update(chg);

	return 0;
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
	.id_table = sm5705_chg_id,
};
module_i2c_driver(sm5705_chg_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5705 charger driver");
MODULE_LICENSE("GPL");
