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
 * This driver keeps the switch in manual mode, as stock does: D+/D- open
 * while unplugged, so that on the next attach the IC can tell the kind of
 * port (BC1.2: standard, charging or dedicated charging port), then
 * connected to the USB PHY once it has, or after the detection's time. When
 * the detection found nothing, the driver has the IC run it again, as stock
 * does. A charger gets no data lines, as on stock. At shutdown the switch
 * goes back to automatic mode. The driver also reports the USB port as a
 * power supply: online while VBUS is up, with the kind of port the MUIC
 * detected, so that user space, and the battery, know when the tablet is
 * plugged in. Register layout taken from Samsung's SM-T860 kernel
 * (drivers/muic/universal/muic_regmap_sm5705.c).
 *
 * With a USB Type-C port controller, the switch is a USB role switch in the
 * way from the connector to the USB controller, and passes the role on. As
 * the host, the tablet powers the port: D+/D- go to USB at once, with no
 * port to detect, as stock does for USB OTG, and the port isn't a supply.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>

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
#define SM5705_REG_DEVICE_TYPE1		0x0a
#define SM5705_REG_DEVICE_TYPE3		0x0c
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
#define SM5705_REG_RESERVED_ID2		0x16
/* Stock's value on boards with a Type-C port (reset value: 0x24) */
#define SM5705_RESERVED_ID2_INIT	0x26
/* Set, then cleared: detect the port again */
#define SM5705_RESERVED_ID2_BCD_RESCAN	BIT(4)

#define SM5705_SW_OPEN			0x0
#define SM5705_SW_USB			0x1

/*
 * The longest a port's detection takes (BC1.2: data contact detection's
 * timeout, then primary and secondary detection), before the driver has the
 * IC detect it again, and then connects USB all the same
 */
#define SM5705_DETECTION_MS		1000

struct sm5705_muic {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *usb;
	struct delayed_work attach_work;
	/* Serialises the cable's updates, from the interrupt and from probe */
	struct mutex lock;
	/* Since the last detach: the detection was run again */
	bool rescanned;
	/* Since the last detach: the port is set up */
	bool attached;
	/* With a port controller: the role it gave, and the USB controller's switch */
	enum usb_role role;
	struct usb_role_switch *usb_sw;
	/*
	 * Since the host role came, until VBUS goes or the device role comes:
	 * VBUS, the tablet's as a rule, is no port to detect or charge from
	 */
	bool host_session;
};

/* Reading the interrupts clears them */
static bool sm5705_muic_precious_reg(struct device *dev, unsigned int reg)
{
	return reg >= SM5705_REG_INT1 && reg <= SM5705_REG_INT3;
}

static const struct regmap_config sm5705_muic_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = SM5705_REG_MAX,
	.precious_reg = sm5705_muic_precious_reg,
};

static int sm5705_muic_set_path(struct regmap *regmap, unsigned int path)
{
	return regmap_write(regmap, SM5705_REG_MANUAL_SW1,
			    FIELD_PREP(SM5705_MANUAL_SW1_DM, path) |
			    FIELD_PREP(SM5705_MANUAL_SW1_DP, path));
}

/* Open the path, then select manual mode, so the switch never sees a stale one */
static int sm5705_muic_take(struct regmap *regmap)
{
	int ret;

	ret = sm5705_muic_set_path(regmap, SM5705_SW_OPEN);
	if (ret)
		return ret;

	return regmap_clear_bits(regmap, SM5705_REG_CONTROL,
				 SM5705_CONTROL_AUTO_SW);
}

static int sm5705_muic_release(struct regmap *regmap)
{
	int ret;

	ret = sm5705_muic_set_path(regmap, SM5705_SW_OPEN);
	if (ret)
		return ret;

	return regmap_set_bits(regmap, SM5705_REG_CONTROL,
			       SM5705_CONTROL_AUTO_SW);
}

static void sm5705_muic_release_action(void *data)
{
	sm5705_muic_release(data);
}

/* Have the IC detect the port again, as stock does */
static int sm5705_muic_rescan(struct regmap *regmap)
{
	int ret;

	ret = regmap_set_bits(regmap, SM5705_REG_RESERVED_ID2,
			      SM5705_RESERVED_ID2_BCD_RESCAN);
	if (ret)
		return ret;

	usleep_range(1000, 2000);

	return regmap_clear_bits(regmap, SM5705_REG_RESERVED_ID2,
				 SM5705_RESERVED_ID2_BCD_RESCAN);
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

static int sm5705_muic_get_chg_type(struct sm5705_muic *muic,
				    unsigned int *type)
{
	int ret;

	ret = regmap_read(muic->regmap, SM5705_REG_CHG_TYPE, type);
	if (ret)
		return ret;

	*type &= SM5705_CHG_TYPE_MASK;
	return 0;
}

static bool sm5705_muic_is_charger(unsigned int type)
{
	return type == SM5705_CHG_TYPE_DCP ||
	       (type >= SM5705_CHG_TYPE_U200 && type <= SM5705_CHG_TYPE_QC20);
}

static int sm5705_muic_get_usb_type(struct sm5705_muic *muic, int *type)
{
	unsigned int val;
	int ret;

	ret = sm5705_muic_get_chg_type(muic, &val);
	if (ret)
		return ret;

	if (sm5705_muic_is_charger(val)) {
		*type = POWER_SUPPLY_USB_TYPE_DCP;
		return 0;
	}

	switch (val) {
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

/* What the port may supply by its type, as USB Battery Charging 1.2 has it */
static int sm5705_muic_get_current_max(struct sm5705_muic *muic, int *ua)
{
	int online, type, ret;

	ret = sm5705_muic_get_online(muic, &online);
	if (ret)
		return ret;
	if (!online || READ_ONCE(muic->host_session)) {
		*ua = 0;
		return 0;
	}

	ret = sm5705_muic_get_usb_type(muic, &type);
	if (ret)
		return ret;

	switch (type) {
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_CDP:
		*ua = 1500000;
		break;
	default:
		*ua = 500000;
		break;
	}
	return 0;
}

static int sm5705_muic_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct sm5705_muic *muic = power_supply_get_drvdata(psy);

	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		/* As the host, the tablet powers the port */
		ret = sm5705_muic_get_online(muic, &val->intval);
		if (!ret && READ_ONCE(muic->host_session))
			val->intval = 0;
		return ret;
	case POWER_SUPPLY_PROP_USB_TYPE:
		return sm5705_muic_get_usb_type(muic, &val->intval);
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		return sm5705_muic_get_current_max(muic, &val->intval);
	default:
		return -EINVAL;
	}
}

static const enum power_supply_property sm5705_muic_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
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

/*
 * Once the port is detected, or the detection's time is up: if nothing was
 * detected, have the IC detect the port again, once. Then connect USB, unless
 * the port is a charger, as stock does. Stock connects USB again on each
 * attach event (an attach can leave it open, and the host then doesn't see
 * the device), so this runs on each one.
 */
static void sm5705_muic_attach_work(struct work_struct *work)
{
	struct sm5705_muic *muic = container_of(to_delayed_work(work),
						struct sm5705_muic,
						attach_work);
	unsigned int type = 0, devt1 = 0, devt3 = 0;
	int ret;

	ret = sm5705_muic_get_chg_type(muic, &type);
	if (ret)
		dev_err(muic->dev, "cannot read the port type: %d\n", ret);

	if (!ret && !type && !muic->rescanned) {
		muic->rescanned = true;
		ret = sm5705_muic_rescan(muic->regmap);
		if (!ret) {
			queue_delayed_work(system_dfl_wq, &muic->attach_work,
					   msecs_to_jiffies(SM5705_DETECTION_MS));
			return;
		}
		dev_err(muic->dev, "cannot detect the port again: %d\n", ret);
	}

	if (!muic->attached) {
		regmap_read(muic->regmap, SM5705_REG_DEVICE_TYPE1, &devt1);
		regmap_read(muic->regmap, SM5705_REG_DEVICE_TYPE3, &devt3);
		dev_info(muic->dev,
			 "attached: type %#04x, device type %#04x %#04x%s\n",
			 type, devt1, devt3,
			 muic->rescanned ? ", after a rescan" : "");
		muic->attached = true;
	}

	if (!sm5705_muic_is_charger(type)) {
		ret = sm5705_muic_set_path(muic->regmap, SM5705_SW_USB);
		if (ret)
			dev_err(muic->dev, "cannot connect USB: %d\n", ret);
	}

	power_supply_changed(muic->usb);
}

/*
 * A cable came or went, or VBUS changed. Unplugged, open the switch, for the
 * next attach's detection. Plugged in, set the port up: right away once it
 * is detected, else after the detection's time.
 */
static void sm5705_muic_update(struct sm5705_muic *muic)
{
	unsigned int type;
	int online, ret;

	guard(mutex)(&muic->lock);

	ret = sm5705_muic_get_online(muic, &online);
	if (ret) {
		dev_err(muic->dev, "cannot read VBUS: %d\n", ret);
		online = true;	/* keep USB connected */
	}

	if (muic->role == USB_ROLE_HOST) {
		/* The tablet's device, on the tablet's VBUS: nothing to detect */
		cancel_delayed_work_sync(&muic->attach_work);
		muic->rescanned = false;
		muic->attached = false;
		ret = sm5705_muic_set_path(muic->regmap, SM5705_SW_USB);
		if (ret)
			dev_err(muic->dev, "cannot connect USB: %d\n", ret);
	} else if (!online) {
		cancel_delayed_work_sync(&muic->attach_work);
		muic->rescanned = false;
		muic->attached = false;
		WRITE_ONCE(muic->host_session, false);
		ret = sm5705_muic_set_path(muic->regmap, SM5705_SW_OPEN);
		if (ret)
			dev_err(muic->dev, "cannot open the switch: %d\n",
				ret);
	} else if (muic->host_session) {
		/* The host's VBUS, until it goes: nothing to detect */
		cancel_delayed_work_sync(&muic->attach_work);
	} else if (!sm5705_muic_get_chg_type(muic, &type) && type) {
		mod_delayed_work(system_dfl_wq, &muic->attach_work, 0);
	} else {
		queue_delayed_work(system_dfl_wq, &muic->attach_work,
				   msecs_to_jiffies(SM5705_DETECTION_MS));
	}

	power_supply_changed(muic->usb);
}

static irqreturn_t sm5705_muic_irq(int irq, void *data)
{
	struct sm5705_muic *muic = data;
	unsigned int int1 = 0, int2 = 0, int3 = 0;

	regmap_read(muic->regmap, SM5705_REG_INT1, &int1);
	regmap_read(muic->regmap, SM5705_REG_INT2, &int2);
	regmap_read(muic->regmap, SM5705_REG_INT3, &int3);
	dev_dbg(muic->dev, "interrupts %#04x %#04x %#04x\n", int1, int2, int3);

	sm5705_muic_update(muic);

	return IRQ_HANDLED;
}

static int sm5705_muic_init_irq(struct sm5705_muic *muic, int irq)
{
	unsigned int val;
	int ret;

	/*
	 * Mask, clear what is pending, unmask as stock does. The interrupt is
	 * enabled once a cable that came before is set up.
	 */
	ret = regmap_set_bits(muic->regmap, SM5705_REG_CONTROL,
			      SM5705_CONTROL_MASK_INT);
	if (ret)
		return ret;

	regmap_read(muic->regmap, SM5705_REG_INT1, &val);
	regmap_read(muic->regmap, SM5705_REG_INT2, &val);
	regmap_read(muic->regmap, SM5705_REG_INT3, &val);

	ret = regmap_write(muic->regmap, SM5705_REG_INTMASK1,
			   SM5705_INTMASK1_VALUE);
	if (!ret)
		ret = regmap_write(muic->regmap, SM5705_REG_INTMASK2, 0);
	if (ret)
		return ret;

	return devm_request_threaded_irq(muic->dev, irq, NULL, sm5705_muic_irq,
					 IRQF_ONESHOT, "sm5705-muic", muic);
}

/* The port controller's role: set the switch for it, then pass it on */
static int sm5705_muic_set_role(struct usb_role_switch *sw, enum usb_role role)
{
	struct sm5705_muic *muic = usb_role_switch_get_drvdata(sw);

	mutex_lock(&muic->lock);
	WRITE_ONCE(muic->role, role);
	if (role == USB_ROLE_HOST)
		WRITE_ONCE(muic->host_session, true);
	else if (role == USB_ROLE_DEVICE)
		WRITE_ONCE(muic->host_session, false);
	mutex_unlock(&muic->lock);

	sm5705_muic_update(muic);

	return usb_role_switch_set_role(muic->usb_sw, role);
}

static void sm5705_muic_put_usb_sw(void *data)
{
	usb_role_switch_put(data);
}

static void sm5705_muic_unregister_role_sw(void *data)
{
	usb_role_switch_unregister(data);
}

/* Between a port controller and the USB controller, as the D+/D- lines are */
static int sm5705_muic_init_role_sw(struct sm5705_muic *muic)
{
	struct usb_role_switch_desc desc = {};
	struct usb_role_switch *sw;
	struct device *dev = muic->dev;
	int ret;

	muic->usb_sw = usb_role_switch_get(dev);
	if (IS_ERR(muic->usb_sw))
		return dev_err_probe(dev, PTR_ERR(muic->usb_sw),
				     "cannot get the USB controller's role switch\n");
	ret = devm_add_action_or_reset(dev, sm5705_muic_put_usb_sw,
				       muic->usb_sw);
	if (ret)
		return ret;

	desc.fwnode = dev_fwnode(dev);
	desc.set = sm5705_muic_set_role;
	desc.driver_data = muic;
	sw = usb_role_switch_register(dev, &desc);
	if (IS_ERR(sw))
		return dev_err_probe(dev, PTR_ERR(sw),
				     "cannot register the role switch\n");

	return devm_add_action_or_reset(dev, sm5705_muic_unregister_role_sw,
					sw);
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

	ret = devm_mutex_init(dev, &muic->lock);
	if (ret)
		return ret;

	ret = regmap_read(regmap, SM5705_REG_DEVICE_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read the device ID\n");

	ret = regmap_write(regmap, SM5705_REG_RESERVED_ID2,
			   SM5705_RESERVED_ID2_INIT);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set up detection\n");

	ret = sm5705_muic_take(regmap);
	if (ret)
		return dev_err_probe(dev, ret, "failed to take the switch\n");

	ret = devm_add_action_or_reset(dev, sm5705_muic_release_action, regmap);
	if (ret)
		return ret;

	i2c_set_clientdata(client, muic);
	dev_info(dev, "device ID %#04x\n", id);

	psy_cfg.drv_data = muic;
	psy_cfg.fwnode = dev_fwnode(dev);
	muic->usb = devm_power_supply_register(dev, &sm5705_muic_usb_desc,
					       &psy_cfg);
	if (IS_ERR(muic->usb))
		return dev_err_probe(dev, PTR_ERR(muic->usb),
				     "failed to register the USB power supply\n");

	/* Cancelled before the power supply goes, and the switch is released */
	ret = devm_delayed_work_autocancel(dev, &muic->attach_work,
					   sm5705_muic_attach_work);
	if (ret)
		return ret;

	if (client->irq <= 0) {
		/* Nothing tells when a cable comes: keep USB connected */
		ret = sm5705_muic_set_path(regmap, SM5705_SW_USB);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to connect D+/D- to USB\n");
		return 0;
	}

	ret = sm5705_muic_init_irq(muic, client->irq);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set up the interrupt\n");

	/* A cable that came before the driver */
	sm5705_muic_update(muic);

	ret = regmap_clear_bits(regmap, SM5705_REG_CONTROL,
				SM5705_CONTROL_MASK_INT);
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable the interrupt\n");

	if (device_property_present(dev, "usb-role-switch"))
		return sm5705_muic_init_role_sw(muic);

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
	cancel_delayed_work_sync(&muic->attach_work);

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
