// SPDX-License-Identifier: GPL-2.0-only
/*
 * Silicon Mitus SM5705 MUIC (Micro-USB Interface Controller)
 *
 * The MUIC block of the SM5705 power management IC sits between the D+/D-
 * lines of the USB connector and the SoC, and switches them to the USB PHY,
 * a UART or an audio path. Its automatic switching does not connect the USB
 * path in Type-C designs, so the vendor driver keeps it in manual mode and
 * connects D+/D- to USB itself; at shutdown it opens them again and returns
 * to automatic mode, so the IC can still tell chargers apart while the
 * device is off. Without a driver, USB therefore has no data lines.
 *
 * This driver connects D+/D- to the USB PHY while the kernel runs, and
 * hands the switch back to automatic mode at shutdown. The IC detects the
 * kind of port only in automatic mode, with the switch open: so while
 * unplugged the switch stays there, and on the next attach the driver
 * connects USB once the detection is done. It also reports the
 * USB port as a power supply: online while VBUS is up, with the kind of
 * port the MUIC detected (BC1.2: standard, charging or dedicated charging
 * port), so that user space, and the battery, know when the tablet is
 * plugged in. Register
 * layout taken from Samsung's SM-T860 kernel
 * (drivers/muic/universal/muic_regmap_sm5705.c).
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/devm-helpers.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>

#define SM5705_REG_DEVICE_ID		0x01
#define SM5705_REG_CONTROL		0x02
/* Set: automatic switching. Clear: MANUAL_SW1 selects the path. */
#define SM5705_CONTROL_AUTO_SW		BIT(2)
#define SM5705_CONTROL_MASK_INT		BIT(0)
/* Interrupts: read to clear */
#define SM5705_REG_INT1			0x03
#define SM5705_REG_INT2			0x04
#define SM5705_REG_INT3			0x05
#define SM5705_REG_INTMASK1		0x06
/* Unmasked: attach, detach and bit 5, as on stock */
#define SM5705_INTMASK1_VALUE		0xdc
#define SM5705_REG_INTMASK2		0x07
/* The port BC1.2 detection found */
#define SM5705_REG_CHG_TYPE		0x17
#define SM5705_CHG_TYPE_MASK		GENMASK(4, 0)
#define SM5705_CHG_TYPE_DCP		0x01
#define SM5705_CHG_TYPE_CDP		0x02
#define SM5705_CHG_TYPE_SDP		0x04
#define SM5705_CHG_TYPE_SDP_TIMEOUT	0x08	/* no data contact: a USB port */
/* From here: dedicated chargers (U200, AFC, LO TA, QC 2.0) */
#define SM5705_CHG_TYPE_U200		0x10
#define SM5705_CHG_TYPE_QC20		0x13
#define SM5705_REG_MANUAL_SW1		0x13
#define SM5705_MANUAL_SW1_DM		GENMASK(7, 5)
#define SM5705_MANUAL_SW1_DP		GENMASK(4, 2)
#define SM5705_REG_MAX			0x37

#define SM5705_REG_RESERVED_ID1		0x15
#define SM5705_RESERVED_ID1_VBUS_VALID	BIT(0)

#define SM5705_SW_OPEN			0x0
#define SM5705_SW_USB			0x1

/*
 * The longest a port's detection takes (BC1.2: data contact detection's
 * timeout, then primary and secondary detection), before USB is connected
 * all the same
 */
#define SM5705_DETECTION_MS		1000

struct sm5705_muic {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *usb;
	struct delayed_work connect_work;
};

static const struct regmap_config sm5705_muic_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = SM5705_REG_MAX,
};

static int sm5705_muic_connect_usb(struct regmap *regmap)
{
	int ret;

	/* Select the path first, so that the switch never sees a stale one */
	ret = regmap_write(regmap, SM5705_REG_MANUAL_SW1,
			   FIELD_PREP(SM5705_MANUAL_SW1_DM, SM5705_SW_USB) |
			   FIELD_PREP(SM5705_MANUAL_SW1_DP, SM5705_SW_USB));
	if (ret)
		return ret;

	return regmap_clear_bits(regmap, SM5705_REG_CONTROL,
				 SM5705_CONTROL_AUTO_SW);
}

static int sm5705_muic_release(struct regmap *regmap)
{
	int ret;

	ret = regmap_write(regmap, SM5705_REG_MANUAL_SW1,
			   FIELD_PREP(SM5705_MANUAL_SW1_DM, SM5705_SW_OPEN) |
			   FIELD_PREP(SM5705_MANUAL_SW1_DP, SM5705_SW_OPEN));
	if (ret)
		return ret;

	return regmap_set_bits(regmap, SM5705_REG_CONTROL,
			       SM5705_CONTROL_AUTO_SW);
}

static void sm5705_muic_release_action(void *data)
{
	sm5705_muic_release(data);
}

static int sm5705_muic_get_online(struct sm5705_muic *muic, int *online)
{
	unsigned int val;
	int ret;

	ret = regmap_read(muic->regmap, SM5705_REG_RESERVED_ID1, &val);
	if (ret)
		return ret;

	*online = !!(val & SM5705_RESERVED_ID1_VBUS_VALID);
	return 0;
}

/* Whether the IC has detected the kind of port */
static bool sm5705_muic_detected(struct sm5705_muic *muic)
{
	unsigned int val;

	return !regmap_read(muic->regmap, SM5705_REG_CHG_TYPE, &val) &&
	       (val & SM5705_CHG_TYPE_MASK);
}

static int sm5705_muic_get_usb_type(struct sm5705_muic *muic, int *type)
{
	unsigned int val;
	int ret;

	ret = regmap_read(muic->regmap, SM5705_REG_CHG_TYPE, &val);
	if (ret)
		return ret;

	val &= SM5705_CHG_TYPE_MASK;
	switch (val) {
	case SM5705_CHG_TYPE_DCP:
	case SM5705_CHG_TYPE_U200 ... SM5705_CHG_TYPE_QC20:
		*type = POWER_SUPPLY_USB_TYPE_DCP;
		break;
	case SM5705_CHG_TYPE_CDP:
		*type = POWER_SUPPLY_USB_TYPE_CDP;
		break;
	case SM5705_CHG_TYPE_SDP:
	case SM5705_CHG_TYPE_SDP_TIMEOUT:
		*type = POWER_SUPPLY_USB_TYPE_SDP;
		break;
	default:
		*type = POWER_SUPPLY_USB_TYPE_UNKNOWN;
		break;
	}
	return 0;
}

static int sm5705_muic_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct sm5705_muic *muic = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return sm5705_muic_get_online(muic, &val->intval);
	case POWER_SUPPLY_PROP_USB_TYPE:
		return sm5705_muic_get_usb_type(muic, &val->intval);
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property sm5705_muic_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
};

static const struct power_supply_desc sm5705_muic_usb_desc = {
	.name = "sm5705-usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN) |
		     BIT(POWER_SUPPLY_USB_TYPE_SDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_CDP) |
		     BIT(POWER_SUPPLY_USB_TYPE_DCP),
	.properties = sm5705_muic_properties,
	.num_properties = ARRAY_SIZE(sm5705_muic_properties),
	.get_property = sm5705_muic_get_property,
};

static void sm5705_muic_connect_work(struct work_struct *work)
{
	struct sm5705_muic *muic = container_of(to_delayed_work(work),
						struct sm5705_muic,
						connect_work);
	int ret;

	ret = sm5705_muic_connect_usb(muic->regmap);
	if (ret)
		dev_err(muic->dev, "cannot connect USB: %d\n", ret);

	power_supply_changed(muic->usb);
}

/*
 * A cable came or went, or VBUS changed: clear the interrupts. Unplugged,
 * hand the switch back to the IC, for the next attach's detection.
 * Plugged in, connect the USB path again, as stock does on each attach (an
 * attach can leave it open, and the host then doesn't see the device):
 * right away once the port is detected, else after the detection's time.
 */
static irqreturn_t sm5705_muic_irq(int irq, void *data)
{
	struct sm5705_muic *muic = data;
	unsigned int val;
	int online, ret;

	regmap_read(muic->regmap, SM5705_REG_INT1, &val);
	regmap_read(muic->regmap, SM5705_REG_INT2, &val);
	regmap_read(muic->regmap, SM5705_REG_INT3, &val);

	ret = sm5705_muic_get_online(muic, &online);
	if (ret) {
		dev_err(muic->dev, "cannot read VBUS: %d\n", ret);
		online = true;	/* keep USB connected */
	}

	if (!online) {
		cancel_delayed_work_sync(&muic->connect_work);
		ret = sm5705_muic_release(muic->regmap);
		if (ret)
			dev_err(muic->dev, "cannot release the switch: %d\n",
				ret);
	} else if (sm5705_muic_detected(muic)) {
		mod_delayed_work(system_wq, &muic->connect_work, 0);
	} else {
		mod_delayed_work(system_wq, &muic->connect_work,
				 msecs_to_jiffies(SM5705_DETECTION_MS));
	}

	power_supply_changed(muic->usb);

	return IRQ_HANDLED;
}

static int sm5705_muic_init_irq(struct sm5705_muic *muic, int irq)
{
	unsigned int val;
	int ret;

	/* Clear what is pending, unmask as stock does, then enable */
	regmap_read(muic->regmap, SM5705_REG_INT1, &val);
	regmap_read(muic->regmap, SM5705_REG_INT2, &val);
	regmap_read(muic->regmap, SM5705_REG_INT3, &val);

	ret = regmap_write(muic->regmap, SM5705_REG_INTMASK1,
			   SM5705_INTMASK1_VALUE);
	if (!ret)
		ret = regmap_write(muic->regmap, SM5705_REG_INTMASK2, 0);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(muic->dev, irq, NULL, sm5705_muic_irq,
					IRQF_ONESHOT, "sm5705-muic", muic);
	if (ret)
		return ret;

	return regmap_clear_bits(muic->regmap, SM5705_REG_CONTROL,
				 SM5705_CONTROL_MASK_INT);
}

static int sm5705_muic_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct power_supply_config psy_cfg = {};
	struct sm5705_muic *muic;
	struct regmap *regmap;
	unsigned int id;
	int ret;

	muic = devm_kzalloc(dev, sizeof(*muic), GFP_KERNEL);
	if (!muic)
		return -ENOMEM;

	regmap = devm_regmap_init_i2c(client, &sm5705_muic_regmap_config);
	if (IS_ERR(regmap))
		return dev_err_probe(dev, PTR_ERR(regmap),
				     "failed to initialise regmap\n");
	muic->dev = dev;
	muic->regmap = regmap;

	ret = regmap_read(regmap, SM5705_REG_DEVICE_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read the device ID\n");

	ret = sm5705_muic_connect_usb(regmap);
	if (ret)
		return dev_err_probe(dev, ret, "failed to connect D+/D- to USB\n");

	ret = devm_add_action_or_reset(dev, sm5705_muic_release_action, regmap);
	if (ret)
		return ret;

	/* Cancelled before the switch is released */
	ret = devm_delayed_work_autocancel(dev, &muic->connect_work,
					   sm5705_muic_connect_work);
	if (ret)
		return ret;

	i2c_set_clientdata(client, muic);
	dev_info(dev, "device ID %#04x, D+/D- connected to USB\n", id);

	psy_cfg.drv_data = muic;
	psy_cfg.fwnode = dev_fwnode(dev);
	muic->usb = devm_power_supply_register(dev, &sm5705_muic_usb_desc,
					       &psy_cfg);
	if (IS_ERR(muic->usb))
		return dev_err_probe(dev, PTR_ERR(muic->usb),
				     "failed to register the USB power supply\n");

	if (client->irq > 0) {
		ret = sm5705_muic_init_irq(muic, client->irq);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to set up the interrupt\n");
	}

	return 0;
}

static void sm5705_muic_shutdown(struct i2c_client *client)
{
	struct sm5705_muic *muic = i2c_get_clientdata(client);

	if (!muic)
		return;

	/* Nothing connects USB again */
	if (client->irq > 0)
		disable_irq(client->irq);
	cancel_delayed_work_sync(&muic->connect_work);

	sm5705_muic_release(muic->regmap);
}

static const struct of_device_id sm5705_muic_of_match[] = {
	{ .compatible = "siliconmitus,sm5705-muic" },
	{ }
};
MODULE_DEVICE_TABLE(of, sm5705_muic_of_match);

static const struct i2c_device_id sm5705_muic_id[] = {
	{ "sm5705-muic" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sm5705_muic_id);

static struct i2c_driver sm5705_muic_driver = {
	.driver = {
		.name = "sm5705-muic",
		.of_match_table = sm5705_muic_of_match,
	},
	.probe = sm5705_muic_probe,
	.shutdown = sm5705_muic_shutdown,
	.id_table = sm5705_muic_id,
};
module_i2c_driver(sm5705_muic_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5705 MUIC driver");
MODULE_LICENSE("GPL");
