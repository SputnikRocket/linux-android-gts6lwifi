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
 * the host, or while the tablet powers the port, D+/D- go to USB at once,
 * with no port to detect, as stock does for USB OTG. The port is a supply
 * only while the port controller is a sink: a power role swap can make the
 * host the sink, and the device the source.
 *
 * Userspace can limit what the tablet draws from the port, down to nothing
 * (input_current_limit): the charger goes by it.
 *
 * The MUIC also does Samsung's Adaptive Fast Charging (AFC) and Quick
 * Charge 2.0: on a dedicated charger that answers on D+/D-, it asks for
 * 9 V, as stock does (stock's muic_afc.c and muic_regmap_sm5705.c). The
 * port then reports 9 V and the charger's current, and before that, while
 * the voltage changes, little current, so that the charger draws less
 * first. As stock, with a Type-C port controller this is only over a legacy
 * cable (the controller sees the default Rp): a Type-C charger advertises
 * its current on CC, which the port reports instead, as it does a Power
 * Delivery contract, where more than USB Battery Charging 1.2's.
 *
 * The MUIC also measures the resistor on its ID pin. On the Galaxy Tab S6,
 * whose USB port has no such pin, it is wired to the connector for the
 * keyboard cover, which has a 49.9 kOhm resistor there: the driver reports
 * the cover as a dock (EXTCON_DOCK), whatever is on the USB port.
 *
 * The USB controller disconnects from a computer for a system suspend. So
 * the driver keeps the system awake while it is on a computer's port, but
 * not on a charger, as stock's USB driver does.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/extcon-provider.h>
#include <linux/fwnode.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kstrtox.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regmap.h>
#include <linux/sysfs.h>
#include <linux/usb/role.h>
#include <linux/workqueue.h>

#define SM5705_REG_DEVICE_ID		0x01
#define SM5705_DEVICE_ID_QC20		BIT(3)	/* Quick Charge 2.0 */
#define SM5705_REG_CONTROL		0x02
/* Set: automatic switching. Clear: MANUAL_SW1 selects the path. */
#define SM5705_CONTROL_AUTO_SW		BIT(2)
#define SM5705_CONTROL_MASK_INT		BIT(0)
/* Interrupts: read to clear */
#define SM5705_REG_INT1			0x03
#define SM5705_INT1_ATTACH		BIT(0)
#define SM5705_REG_INT2			0x04
#define SM5705_REG_INT3			0x05
#define SM5705_INT3_AFC_TA_ATTACHED	BIT(0)	/* an AFC charger answered */
#define SM5705_INT3_AFC_ACCEPTED	BIT(1)	/* it took the request */
#define SM5705_INT3_AFC_VBUS_UPDATE	BIT(2)	/* VBUS measured */
#define SM5705_INT3_AFC_MULTI_BYTE	BIT(3)	/* it offers several voltages */
#define SM5705_INT3_AFC_ERROR		BIT(5)
#define SM5705_REG_INTMASK1		0x06
/* Unmasked: attach, detach and bit 5, as on stock */
#define SM5705_INTMASK1_VALUE		0xdc
#define SM5705_REG_INTMASK2		0x07
#define SM5705_REG_INTMASK3		0x08
/* The resistor on the ID pin */
#define SM5705_REG_ADC			0x09
#define SM5705_ADC_MASK			GENMASK(4, 0)
#define SM5705_ADC_KEYBOARD		0x11	/* 49.9 kOhm */
#define SM5705_ADC_OPEN			0x1f
#define SM5705_REG_DEVICE_TYPE1		0x0a
#define SM5705_DEVICE_TYPE1_DCP		BIT(6)
#define SM5705_REG_DEVICE_TYPE3		0x0c
#define SM5705_DEVICE_TYPE3_QC20_TA	BIT(1)
#define SM5705_DEVICE_TYPE3_AFC_TA	BIT(7)
/* The port BC1.2 detection found */
#define SM5705_REG_CHG_TYPE		0x17
#define SM5705_CHG_TYPE_MASK		GENMASK(4, 0)
#define SM5705_CHG_TYPE_DCP		0x01
#define SM5705_CHG_TYPE_CDP		0x02
#define SM5705_CHG_TYPE_SDP		0x04
#define SM5705_CHG_TYPE_SDP_TIMEOUT	0x08	/* no data contact: a USB port */
/* From here: dedicated chargers (U200, AFC, LO TA, QC 2.0) */
#define SM5705_CHG_TYPE_U200		0x10
#define SM5705_CHG_TYPE_AFC		0x11
#define SM5705_CHG_TYPE_QC20		0x13
#define SM5705_REG_TIMING_SET1		0x0d
/* Stock's: measure the ID resistor for 200 ms */
#define SM5705_TIMING_SET1_INIT		0x03
#define SM5705_REG_MANUAL_SW1		0x13
#define SM5705_MANUAL_SW1_DM		GENMASK(7, 5)
#define SM5705_MANUAL_SW1_DP		GENMASK(4, 2)

#define SM5705_REG_RESERVED_ID1		0x15
#define SM5705_RESERVED_ID1_VBUS_VALID	BIT(0)
/* Stock's: measure the ID resistor while there is VBUS too */
#define SM5705_RESERVED_ID1_INIT	0x80
#define SM5705_REG_RESERVED_ID2		0x16
/* Stock's value on boards with a Type-C port (reset value: 0x24) */
#define SM5705_RESERVED_ID2_INIT	0x26
/* Set, then cleared: measure the ID resistor again */
#define SM5705_RESERVED_ID2_ADC_RESCAN	BIT(0)
/* D+ sourced, for an AFC charger to answer */
#define SM5705_RESERVED_ID2_VDP_SRC_EN	BIT(3)
/* Set, then cleared: detect the port again */
#define SM5705_RESERVED_ID2_BCD_RESCAN	BIT(4)

/* AFC */
#define SM5705_REG_AFC_CNTL		0x18
#define SM5705_AFC_CNTL_ENAFC		BIT(0)	/* send the request */
#define SM5705_AFC_CNTL_VBUS_READ	BIT(3)	/* set, then cleared: measure */
#define SM5705_AFC_CNTL_DIS_AFC		BIT(5)	/* set, then cleared: back to 5 V */
#define SM5705_AFC_CNTL_ENQC20		BIT(6)	/* Quick Charge 2.0's 9 V */
/* The request: voltage 5 V + 1 V steps, current 0.75 A + 0.15 A steps */
#define SM5705_REG_AFC_TXD		0x19
#define SM5705_AFC_TXD_VOLTAGE		GENMASK(7, 4)
#define SM5705_AFC_TXD_CURRENT		GENMASK(3, 0)
#define SM5705_AFC_TXD_9V_1650MA	0x46	/* stock's */
#define SM5705_REG_AFC_STATUS		0x1a	/* read to clear */
#define SM5705_REG_VBUS_STATUS		0x1b
#define SM5705_VBUS_STATUS_VOLTAGE	GENMASK(3, 0)	/* as the request's */
/* What a charger with several voltages offers, as requests */
#define SM5705_REG_AFC_RXD1		0x1c
#define SM5705_AFC_RXD_COUNT		6
#define SM5705_REG_AFC_CNTL2		0x32
#define SM5705_AFC_CNTL2_INIT		0x40	/* stock's: sync check */
#define SM5705_REG_AFC_DMCNTL		0x37
#define SM5705_AFC_DMCNTL_INIT		0x20	/* stock's: D- hysteresis */
#define SM5705_REG_ADC_STATUS		0x3b
#define SM5705_ADC_STATUS_FAIL		BIT(1)
#define SM5705_REG_MAX			0x3b

#define SM5705_SW_OPEN			0x0
#define SM5705_SW_USB			0x1

/*
 * The longest a port's detection takes (BC1.2: data contact detection's
 * timeout, then primary and secondary detection), before the driver has the
 * IC detect it again, and then connects USB all the same
 */
#define SM5705_DETECTION_MS		1000
/* ... and with that, how long the system stays awake for it */
#define SM5705_ATTACH_AWAKE_MS		(3 * SM5705_DETECTION_MS)

/* What a USB port supplies by default, and by BC1.2 as a charging port */
#define SM5705_USB_UV			5000000
#define SM5705_USB_UA			500000
#define SM5705_BC12_UA			1500000
/* The most the tablet draws from any port: Samsung's max_input_current */
#define SM5705_MAX_UA			3000000
/* The least the charger can limit it to, but for nothing */
#define SM5705_MIN_UA			100000

/*
 * Stock's AFC timing: D+ reset every 1.7 s, 25 times, while a dedicated
 * charger doesn't answer; 5 s for the 9 V; 5 tries at each step. Before the
 * request, the charger draws 500 mA at most.
 */
#define SM5705_AFC_DETECT_MS		1700
#define SM5705_AFC_DETECT_TRIES		25
#define SM5705_AFC_PREPARE_MS		200
#define SM5705_AFC_REQUEST_MS		5000
#define SM5705_AFC_TRIES		5
#define SM5705_AFC_PREPARE_UA		500000
#define SM5705_AFC_VOLTAGE_9V		4	/* as requests code it */

/* How often in a row stock measures an ID resistor again that it can't tell */
#define SM5705_ADC_RESCANS		5

enum sm5705_afc_state {
	SM5705_AFC_IDLE,	/* no dedicated charger, or not yet */
	SM5705_AFC_DETECT,	/* D+ sourced, for a charger to answer */
	SM5705_AFC_PREPARE,	/* one did: the charger draws less first */
	SM5705_AFC_REQUEST,	/* 9 V asked for */
	SM5705_AFC_HV,		/* at 9 V */
	SM5705_AFC_DONE,	/* at 5 V, until the next attach */
};

struct sm5705_muic {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *usb;
	struct extcon_dev *edev;
	/* Of the ID resistor, in a row: only the interrupt counts */
	unsigned int adc_rescans;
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
	/* Keeps the USB controller's role in step with the two that give it */
	struct mutex role_lock;
	/* Userspace turned USB data off: D+/D- stay open, for charging only */
	bool data_off;
	/*
	 * Detached, until VBUS goes: it is what is left of the tablet's own, no
	 * port to detect or charge from
	 */
	bool own_vbus;
	/* The port controller, if any: the parent of port@0's connector */
	struct fwnode_handle *typec;
	struct notifier_block psy_nb;
	/* AFC: the state and counts under the lock, the supply also read without */
	struct work_struct afc_start_work;
	struct delayed_work afc_work;
	enum sm5705_afc_state afc;
	bool dedicated;		/* the port is a dedicated charger */
	unsigned int afc_tries;
	unsigned int afc_reads;
	int afc_uv;
	int afc_ua;
	/* What userspace lets the tablet draw */
	int limit_ua;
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

/* D+/D- to the USB PHY, unless userspace wants no data */
static int sm5705_muic_connect_usb(struct sm5705_muic *muic)
{
	return sm5705_muic_set_path(muic->regmap, READ_ONCE(muic->data_off) ?
				    SM5705_SW_OPEN : SM5705_SW_USB);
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

/* Have the IC measure the ID resistor again: an attach interrupt follows */
static int sm5705_muic_rescan_adc(struct regmap *regmap)
{
	int ret;

	ret = regmap_set_bits(regmap, SM5705_REG_RESERVED_ID2,
			      SM5705_RESERVED_ID2_ADC_RESCAN);
	if (ret)
		return ret;

	return regmap_clear_bits(regmap, SM5705_REG_RESERVED_ID2,
				 SM5705_RESERVED_ID2_ADC_RESCAN);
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

/* A computer's port, or a hub's */
static bool sm5705_muic_is_host(unsigned int type)
{
	return type == SM5705_CHG_TYPE_CDP || type == SM5705_CHG_TYPE_SDP ||
	       type == SM5705_CHG_TYPE_SDP_TIMEOUT;
}

/*
 * Whether the port still looks like a dedicated charger that hasn't answered
 * AFC. With the keyboard cover attached, the IC leaves the device type empty.
 */
static bool sm5705_muic_is_plain_dcp(struct sm5705_muic *muic)
{
	unsigned int val;

	if (!regmap_read(muic->regmap, SM5705_REG_DEVICE_TYPE1, &val) &&
	    val == SM5705_DEVICE_TYPE1_DCP)
		return true;

	return extcon_get_state(muic->edev, EXTCON_DOCK) > 0 &&
	       !sm5705_muic_get_chg_type(muic, &val) &&
	       sm5705_muic_is_charger(val);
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

/*
 * What the port controller says of the port: its Rp, or a PD contract, and
 * whether the cable takes more than 5 V
 */
struct sm5705_muic_typec {
	struct fwnode_handle *fwnode;
	bool online;
	int health;
	int usb_type;
	int ua;
	int uv;
};

static bool sm5705_muic_is_typec(struct sm5705_muic *muic,
				 struct power_supply *psy)
{
	return muic->typec && psy->dev.parent &&
	       dev_fwnode(psy->dev.parent) == muic->typec;
}

static int sm5705_muic_typec_query(struct power_supply *psy, void *data)
{
	struct sm5705_muic_typec *typec = data;
	union power_supply_propval val;

	if (!psy->dev.parent || dev_fwnode(psy->dev.parent) != typec->fwnode)
		return 0;

	if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &val))
		typec->online = val.intval;
	if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_HEALTH, &val))
		typec->health = val.intval;
	if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_USB_TYPE, &val))
		typec->usb_type = val.intval;
	if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_CURRENT_MAX, &val))
		typec->ua = val.intval;
	if (!power_supply_get_property(psy, POWER_SUPPLY_PROP_VOLTAGE_MAX, &val))
		typec->uv = val.intval;
	return 1;
}

/*
 * The port controller's power supply, looked up each time rather than
 * linked: the controller takes the USB role from this driver's role switch,
 * so it comes later. False if there is none, or it isn't a sink.
 */
static bool sm5705_muic_get_typec(struct sm5705_muic *muic,
				  struct sm5705_muic_typec *typec)
{
	*typec = (struct sm5705_muic_typec) {
		.fwnode = muic->typec,
		.health = POWER_SUPPLY_HEALTH_UNKNOWN,
		.usb_type = POWER_SUPPLY_USB_TYPE_UNKNOWN,
	};
	if (!muic->typec)
		return false;

	power_supply_for_each_psy(typec, sm5705_muic_typec_query);
	return typec->online;
}

/*
 * Whether VBUS, if there is any, is the partner's rather than the tablet's
 * own. While attached, the port controller knows.
 */
static bool sm5705_muic_is_sink(struct sm5705_muic *muic)
{
	enum usb_role role = READ_ONCE(muic->role);
	struct sm5705_muic_typec typec;

	if (role == USB_ROLE_NONE)
		return !READ_ONCE(muic->own_vbus);
	if (muic->typec)
		return sm5705_muic_get_typec(muic, &typec);
	return role != USB_ROLE_HOST;
}

/* Whether the port powers the tablet */
static int sm5705_muic_get_supplied(struct sm5705_muic *muic, int *supplied)
{
	int ret;

	ret = sm5705_muic_get_online(muic, supplied);
	if (!ret && *supplied)
		*supplied = sm5705_muic_is_sink(muic);
	return ret;
}

/*
 * What the port may supply: while AFC asks for 9 V, little; at 9 V, the
 * charger's current. Else what a Type-C source advertises (its Rp, or a
 * Power Delivery contract), where that is more than what USB Battery
 * Charging 1.2 allows the port's type. A bad cable's Rp can't be told from
 * the short, so that counts only for a contract; with moisture in the
 * connector, only what any USB port gives.
 */
static int sm5705_muic_get_supply(struct sm5705_muic *muic, int *ua, int *uv)
{
	struct sm5705_muic_typec typec;
	int supplied, type, ret;
	bool sink, bad;

	*uv = SM5705_USB_UV;

	ret = sm5705_muic_get_supplied(muic, &supplied);
	if (ret)
		return ret;
	if (!supplied) {
		*ua = 0;
		return 0;
	}

	switch (READ_ONCE(muic->afc)) {
	case SM5705_AFC_PREPARE:
	case SM5705_AFC_REQUEST:
	case SM5705_AFC_HV:
		*ua = READ_ONCE(muic->afc_ua);
		*uv = READ_ONCE(muic->afc_uv);
		return 0;
	default:
		break;
	}

	ret = sm5705_muic_get_usb_type(muic, &type);
	if (ret)
		return ret;

	switch (type) {
	case POWER_SUPPLY_USB_TYPE_DCP:
	case POWER_SUPPLY_USB_TYPE_CDP:
		*ua = SM5705_BC12_UA;
		break;
	default:
		*ua = SM5705_USB_UA;
		break;
	}

	sink = sm5705_muic_get_typec(muic, &typec);
	bad = typec.health == POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;

	if (sink && (!bad || typec.usb_type == POWER_SUPPLY_USB_TYPE_PD) &&
	    (typec.ua > *ua || typec.uv > *uv)) {
		*ua = typec.ua;
		if (typec.uv > 0)
			*uv = typec.uv;
	}

	/* Moisture: nothing is attached for the port controller, but VBUS is up */
	if (bad && !sink)
		*ua = min(*ua, SM5705_USB_UA);
	return 0;
}

static int sm5705_muic_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct sm5705_muic *muic = power_supply_get_drvdata(psy);
	int ua, uv, ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		return sm5705_muic_get_supplied(muic, &val->intval);
	case POWER_SUPPLY_PROP_USB_TYPE:
		return sm5705_muic_get_usb_type(muic, &val->intval);
	case POWER_SUPPLY_PROP_CURRENT_MAX:
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		ret = sm5705_muic_get_supply(muic, &ua, &uv);
		if (!ret)
			val->intval = psp == POWER_SUPPLY_PROP_CURRENT_MAX ? ua : uv;
		return ret;
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		val->intval = READ_ONCE(muic->limit_ua);
		return 0;
	default:
		return -EINVAL;
	}
}

static int sm5705_muic_set_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    const union power_supply_propval *val)
{
	struct sm5705_muic *muic = power_supply_get_drvdata(psy);
	int ua = min(val->intval, SM5705_MAX_UA);

	if (psp != POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT || ua < 0)
		return -EINVAL;

	WRITE_ONCE(muic->limit_ua, ua < SM5705_MIN_UA ? 0 : ua);
	/* The charger, which it supplies, and userspace read it again */
	power_supply_changed(psy);
	return 0;
}

static int sm5705_muic_property_is_writeable(struct power_supply *psy,
					     enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT;
}

static const enum power_supply_property sm5705_muic_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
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
	.set_property = sm5705_muic_set_property,
	.property_is_writeable = sm5705_muic_property_is_writeable,
};

/*
 * AFC and Quick Charge 2.0, as stock does them. The interrupt and the works
 * take the lock; the supply is also read without it.
 */

static int sm5705_afc_cntl(struct sm5705_muic *muic, unsigned int bits,
			   bool set)
{
	return regmap_assign_bits(muic->regmap, SM5705_REG_AFC_CNTL, bits, set);
}

/* A D+ reset: the charger goes back to 5 V, and may be asked again */
static void sm5705_afc_dp_reset(struct sm5705_muic *muic)
{
	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_DIS_AFC, true);
	msleep(60);
	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_DIS_AFC, false);
}

/* Measures VBUS: the VBUS update interrupt says when */
static void sm5705_afc_read_vbus(struct sm5705_muic *muic)
{
	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_VBUS_READ, true);
	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_VBUS_READ, false);
}

static void sm5705_afc_set_state(struct sm5705_muic *muic,
				 enum sm5705_afc_state state)
{
	if (state == muic->afc)
		return;

	WRITE_ONCE(muic->afc, state);
	power_supply_changed(muic->usb);
}

/* Done asking: the charger is at 9 V, or (reset) back at 5 V */
static void sm5705_afc_stop(struct sm5705_muic *muic, bool reset)
{
	cancel_delayed_work(&muic->afc_work);
	regmap_clear_bits(muic->regmap, SM5705_REG_RESERVED_ID2,
			  SM5705_RESERVED_ID2_VDP_SRC_EN);
	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC | SM5705_AFC_CNTL_ENQC20,
			false);
	if (reset)
		sm5705_afc_dp_reset(muic);
}

static void sm5705_afc_give_up(struct sm5705_muic *muic, const char *why)
{
	dev_info(muic->dev, "fast charger at 5 V: %s\n", why);
	sm5705_afc_stop(muic, true);
	sm5705_afc_set_state(muic, SM5705_AFC_DONE);
}

/* The port is gone, or the tablet is the host */
static void sm5705_afc_reset(struct sm5705_muic *muic)
{
	cancel_delayed_work(&muic->afc_work);
	muic->dedicated = false;
	if (muic->afc == SM5705_AFC_IDLE)
		return;

	sm5705_afc_stop(muic, false);
	WRITE_ONCE(muic->afc, SM5705_AFC_IDLE);
}

/*
 * As stock: with a port controller, only over a legacy cable, where the
 * controller sees the default Rp. A Type-C charger advertises its current on
 * CC instead. And only once the controller has checked the cable: one that
 * lacks its Rp, or shorts VBUS to CC or SBU, could do damage with 9 V.
 */
static bool sm5705_afc_allowed(struct sm5705_muic *muic)
{
	struct sm5705_muic_typec typec;
	int supplied;

	if (sm5705_muic_get_supplied(muic, &supplied) || !supplied)
		return false;
	if (!muic->typec)
		return true;

	return sm5705_muic_get_typec(muic, &typec) &&
	       typec.health == POWER_SUPPLY_HEALTH_GOOD &&
	       typec.usb_type == POWER_SUPPLY_USB_TYPE_C &&
	       typec.ua <= SM5705_USB_UA;
}

/* The port controller found the cable bad, or moisture in the connector */
static bool sm5705_afc_is_unsafe(struct sm5705_muic *muic)
{
	struct sm5705_muic_typec typec;

	sm5705_muic_get_typec(muic, &typec);
	return typec.health == POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
}

/*
 * A dedicated charger: source D+ for an AFC charger to answer. If the cable
 * turns out bad later, back to 5 V.
 */
static void sm5705_afc_start_work(struct work_struct *work)
{
	struct sm5705_muic *muic = container_of(work, struct sm5705_muic,
						afc_start_work);

	guard(mutex)(&muic->lock);

	if (muic->afc >= SM5705_AFC_DETECT && muic->afc <= SM5705_AFC_HV &&
	    sm5705_afc_is_unsafe(muic)) {
		sm5705_afc_give_up(muic, "the cable isn't safe for more");
		return;
	}

	if (muic->afc != SM5705_AFC_IDLE || !muic->dedicated ||
	    !sm5705_afc_allowed(muic))
		return;

	muic->afc_tries = 0;
	regmap_set_bits(muic->regmap, SM5705_REG_RESERVED_ID2,
			SM5705_RESERVED_ID2_VDP_SRC_EN);
	WRITE_ONCE(muic->afc, SM5705_AFC_DETECT);
	queue_delayed_work(system_dfl_wq, &muic->afc_work,
			   msecs_to_jiffies(SM5705_AFC_DETECT_MS));
}

/* The steps that wait */
static void sm5705_afc_work(struct work_struct *work)
{
	struct sm5705_muic *muic = container_of(to_delayed_work(work),
						struct sm5705_muic, afc_work);

	guard(mutex)(&muic->lock);

	switch (muic->afc) {
	case SM5705_AFC_DETECT:
		/* No answer yet: a D+ reset for the charger to try again */
		if (muic->afc_tries++ < SM5705_AFC_DETECT_TRIES &&
		    sm5705_muic_is_plain_dcp(muic)) {
			sm5705_afc_dp_reset(muic);
			queue_delayed_work(system_dfl_wq, &muic->afc_work,
					   msecs_to_jiffies(SM5705_AFC_DETECT_MS));
		} else {
			/* A plain dedicated charger */
			sm5705_afc_stop(muic, false);
			sm5705_afc_set_state(muic, SM5705_AFC_DONE);
		}
		break;
	case SM5705_AFC_PREPARE:
		/* The charger draws little by now: ask for 9 V */
		muic->afc_tries = 0;
		muic->afc_reads = 0;
		regmap_write(muic->regmap, SM5705_REG_AFC_TXD,
			     SM5705_AFC_TXD_9V_1650MA);
		sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC, true);
		WRITE_ONCE(muic->afc, SM5705_AFC_REQUEST);
		queue_delayed_work(system_dfl_wq, &muic->afc_work,
				   msecs_to_jiffies(SM5705_AFC_REQUEST_MS));
		break;
	case SM5705_AFC_REQUEST:
		sm5705_afc_give_up(muic, "no 9 V in time");
		break;
	default:
		break;
	}
}

/* An AFC charger answered: first the charger draws less, then 9 V */
static void sm5705_afc_attached(struct sm5705_muic *muic)
{
	unsigned int val;

	regmap_read(muic->regmap, SM5705_REG_AFC_STATUS, &val);
	regmap_clear_bits(muic->regmap, SM5705_REG_RESERVED_ID2,
			  SM5705_RESERVED_ID2_VDP_SRC_EN);
	cancel_delayed_work(&muic->afc_work);

	if (muic->afc >= SM5705_AFC_PREPARE)
		return;
	if (!sm5705_afc_allowed(muic)) {
		/* Not asked: perhaps later, once the cable is checked */
		if (muic->afc != SM5705_AFC_IDLE)
			sm5705_afc_set_state(muic, SM5705_AFC_DONE);
		return;
	}

	WRITE_ONCE(muic->afc_uv, SM5705_USB_UV +
		   SM5705_AFC_VOLTAGE_9V * 1000000);
	WRITE_ONCE(muic->afc_ua, SM5705_AFC_PREPARE_UA);
	sm5705_afc_set_state(muic, SM5705_AFC_PREPARE);
	queue_delayed_work(system_dfl_wq, &muic->afc_work,
			   msecs_to_jiffies(SM5705_AFC_PREPARE_MS));
}

static bool sm5705_afc_is_qc20(struct sm5705_muic *muic)
{
	unsigned int id, devt3, type;

	return !regmap_read(muic->regmap, SM5705_REG_DEVICE_ID, &id) &&
	       (id & SM5705_DEVICE_ID_QC20) &&
	       !regmap_read(muic->regmap, SM5705_REG_DEVICE_TYPE3, &devt3) &&
	       !sm5705_muic_get_chg_type(muic, &type) &&
	       ((devt3 & SM5705_DEVICE_TYPE3_QC20_TA) ||
		type == SM5705_CHG_TYPE_QC20);
}

/* The charger took the request: measure VBUS */
static void sm5705_afc_accepted(struct sm5705_muic *muic)
{
	unsigned int devt3, type;

	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC, false);

	if (!regmap_read(muic->regmap, SM5705_REG_DEVICE_TYPE3, &devt3) &&
	    !sm5705_muic_get_chg_type(muic, &type) &&
	    ((devt3 & SM5705_DEVICE_TYPE3_AFC_TA) ||
	     type == SM5705_CHG_TYPE_AFC || type == SM5705_CHG_TYPE_QC20))
		sm5705_afc_read_vbus(muic);
}

/* VBUS measured: within a step of the voltage asked for, it's done */
static void sm5705_afc_vbus_update(struct sm5705_muic *muic)
{
	unsigned int vbus, txd, want;

	if (regmap_read(muic->regmap, SM5705_REG_VBUS_STATUS, &vbus) ||
	    regmap_read(muic->regmap, SM5705_REG_AFC_TXD, &txd))
		return;
	vbus = FIELD_GET(SM5705_VBUS_STATUS_VOLTAGE, vbus);
	want = FIELD_GET(SM5705_AFC_TXD_VOLTAGE, txd);

	if (vbus + 1 >= want && vbus <= want + 1) {
		sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC, false);
		cancel_delayed_work(&muic->afc_work);
		WRITE_ONCE(muic->afc_uv, SM5705_USB_UV + want * 1000000);
		WRITE_ONCE(muic->afc_ua, 750000 + 150000 *
			   FIELD_GET(SM5705_AFC_TXD_CURRENT, txd));
		dev_info(muic->dev, "fast charger at %u V\n", 5 + want);
		sm5705_afc_set_state(muic, SM5705_AFC_HV);
	} else if (muic->afc_reads++ < SM5705_AFC_TRIES) {
		sm5705_afc_read_vbus(muic);
		msleep(100);
	} else {
		sm5705_afc_give_up(muic, "VBUS didn't rise");
	}
}

/* The charger offers several voltages: take the 9 V one */
static void sm5705_afc_multi_byte(struct sm5705_muic *muic)
{
	u8 rxd[SM5705_AFC_RXD_COUNT];
	int i, best = -1;

	if (regmap_bulk_read(muic->regmap, SM5705_REG_AFC_RXD1, rxd,
			     sizeof(rxd)))
		return;

	for (i = 0; i < ARRAY_SIZE(rxd); i++) {
		if (FIELD_GET(SM5705_AFC_TXD_VOLTAGE, rxd[i]) !=
		    SM5705_AFC_VOLTAGE_9V)
			continue;
		if (best < 0 || FIELD_GET(SM5705_AFC_TXD_CURRENT, rxd[i]) >
				FIELD_GET(SM5705_AFC_TXD_CURRENT, rxd[best]))
			best = i;
	}

	if (best < 0 || muic->afc_tries++ >= SM5705_AFC_TRIES) {
		sm5705_afc_give_up(muic, "no 9 V offered");
		return;
	}

	regmap_write(muic->regmap, SM5705_REG_AFC_TXD, rxd[best]);
	sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC, true);
}

/* The exchange failed: again, or Quick Charge 2.0's 9 V for its chargers */
static void sm5705_afc_error(struct sm5705_muic *muic)
{
	unsigned int val;

	regmap_read(muic->regmap, SM5705_REG_AFC_STATUS, &val);

	if (muic->afc_tries++ >= SM5705_AFC_TRIES) {
		sm5705_afc_give_up(muic, "the charger kept failing");
		return;
	}

	if (sm5705_afc_is_qc20(muic)) {
		sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC, false);
		sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENQC20, true);
		sm5705_afc_read_vbus(muic);
	} else {
		msleep(100);
		sm5705_afc_cntl(muic, SM5705_AFC_CNTL_ENAFC, true);
	}
}

static void sm5705_afc_irq(struct sm5705_muic *muic, unsigned int int3)
{
	guard(mutex)(&muic->lock);

	if (int3 & SM5705_INT3_AFC_TA_ATTACHED)
		sm5705_afc_attached(muic);

	/* The rest only answer the request */
	if (muic->afc != SM5705_AFC_REQUEST)
		return;

	if (int3 & SM5705_INT3_AFC_MULTI_BYTE)
		sm5705_afc_multi_byte(muic);
	if (int3 & SM5705_INT3_AFC_ERROR)
		sm5705_afc_error(muic);
	if (int3 & SM5705_INT3_AFC_ACCEPTED)
		sm5705_afc_accepted(muic);
	if (int3 & SM5705_INT3_AFC_VBUS_UPDATE)
		sm5705_afc_vbus_update(muic);
}

/* The port controller's Rp or contract changed */
static int sm5705_muic_psy_notifier(struct notifier_block *nb,
				    unsigned long event, void *data)
{
	struct sm5705_muic *muic = container_of(nb, struct sm5705_muic,
						psy_nb);

	if (event != PSY_EVENT_PROP_CHANGED ||
	    !sm5705_muic_is_typec(muic, data))
		return NOTIFY_DONE;

	queue_work(system_dfl_wq, &muic->afc_start_work);
	power_supply_changed(muic->usb);
	return NOTIFY_OK;
}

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
		dev_dbg(muic->dev,
			"attached: type %#04x, device type %#04x %#04x%s\n",
			type, devt1, devt3,
			muic->rescanned ? ", after a rescan" : "");
		muic->attached = true;
	}

	if (sm5705_muic_is_host(type) && !READ_ONCE(muic->data_off))
		pm_stay_awake(muic->dev);

	if (!sm5705_muic_is_charger(type)) {
		ret = sm5705_muic_connect_usb(muic);
		if (ret)
			dev_err(muic->dev, "cannot connect USB: %d\n", ret);
	} else if (type == SM5705_CHG_TYPE_DCP) {
		/* Perhaps an AFC charger */
		WRITE_ONCE(muic->dedicated, true);
		queue_work(system_dfl_wq, &muic->afc_start_work);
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
	bool sink;

	guard(mutex)(&muic->lock);

	ret = sm5705_muic_get_online(muic, &online);
	if (ret) {
		dev_err(muic->dev, "cannot read VBUS: %d\n", ret);
		online = true;	/* keep USB connected */
	}

	sink = sm5705_muic_is_sink(muic);

	if (muic->role == USB_ROLE_HOST ||
	    (muic->role == USB_ROLE_DEVICE && !sink)) {
		/*
		 * The tablet's device, or the tablet's VBUS: nothing to detect.
		 * If the tablet's VBUS drops out, USB stays connected: the
		 * port loses its role when the partner is gone.
		 */
		cancel_delayed_work_sync(&muic->attach_work);
		muic->rescanned = false;
		muic->attached = false;
		pm_relax(muic->dev);
		sm5705_afc_reset(muic);
		ret = sm5705_muic_connect_usb(muic);
		if (ret)
			dev_err(muic->dev, "cannot connect USB: %d\n", ret);
	} else if (!online) {
		cancel_delayed_work_sync(&muic->attach_work);
		muic->rescanned = false;
		muic->attached = false;
		pm_relax(muic->dev);
		sm5705_afc_reset(muic);
		WRITE_ONCE(muic->own_vbus, false);
		ret = sm5705_muic_set_path(muic->regmap, SM5705_SW_OPEN);
		if (ret)
			dev_err(muic->dev, "cannot open the switch: %d\n",
				ret);
	} else if (!sink) {
		/* What is left of the tablet's VBUS: nothing to detect */
		cancel_delayed_work_sync(&muic->attach_work);
	} else {
		/* The work holds it from there if there is a computer */
		pm_wakeup_event(muic->dev, SM5705_ATTACH_AWAKE_MS);

		if (!sm5705_muic_get_chg_type(muic, &type) && type)
			mod_delayed_work(system_dfl_wq, &muic->attach_work, 0);
		else
			queue_delayed_work(system_dfl_wq, &muic->attach_work,
					   msecs_to_jiffies(SM5705_DETECTION_MS));
	}

	power_supply_changed(muic->usb);
}

static const unsigned int sm5705_muic_cables[] = {
	EXTCON_DOCK,
	EXTCON_NONE,
};

/* Whether the ID resistor is the keyboard cover's */
static int sm5705_muic_update_dock(struct sm5705_muic *muic, unsigned int *adc)
{
	int ret;

	ret = regmap_read(muic->regmap, SM5705_REG_ADC, adc);
	if (ret)
		return ret;

	*adc &= SM5705_ADC_MASK;
	return extcon_set_state_sync(muic->edev, EXTCON_DOCK,
				     *adc == SM5705_ADC_KEYBOARD);
}

/*
 * The keyboard cover came or went. If nothing but an attach is pending and
 * the resistor couldn't be measured, measure it again, as stock does.
 */
static void sm5705_muic_dock_irq(struct sm5705_muic *muic, bool attach_only)
{
	unsigned int adc, status;
	int ret;

	ret = sm5705_muic_update_dock(muic, &adc);
	if (ret) {
		dev_err(muic->dev, "cannot update the dock's state: %d\n", ret);
		return;
	}

	if (!attach_only || adc != SM5705_ADC_OPEN) {
		muic->adc_rescans = 0;
		return;
	}

	if (muic->adc_rescans >= SM5705_ADC_RESCANS ||
	    regmap_read(muic->regmap, SM5705_REG_ADC_STATUS, &status) ||
	    !(status & SM5705_ADC_STATUS_FAIL))
		return;

	muic->adc_rescans++;
	ret = sm5705_muic_rescan_adc(muic->regmap);
	if (ret)
		dev_err(muic->dev, "cannot measure the ID resistor again: %d\n",
			ret);
}

static irqreturn_t sm5705_muic_irq(int irq, void *data)
{
	struct sm5705_muic *muic = data;
	unsigned int int1 = 0, int2 = 0, int3 = 0;

	regmap_read(muic->regmap, SM5705_REG_INT1, &int1);
	regmap_read(muic->regmap, SM5705_REG_INT2, &int2);
	regmap_read(muic->regmap, SM5705_REG_INT3, &int3);
	dev_dbg(muic->dev, "interrupts %#04x %#04x %#04x\n", int1, int2, int3);

	sm5705_muic_dock_irq(muic, int1 == SM5705_INT1_ATTACH && !int2 && !int3);
	sm5705_muic_update(muic);
	if (int3)
		sm5705_afc_irq(muic, int3);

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
	if (!ret)
		ret = regmap_write(muic->regmap, SM5705_REG_INTMASK3, 0);
	if (ret)
		return ret;

	return devm_request_threaded_irq(muic->dev, irq, NULL, sm5705_muic_irq,
					 IRQF_ONESHOT, "sm5705-muic", muic);
}

/* The port controller's role: set the switch for it, then pass it on */
static int sm5705_muic_set_role(struct usb_role_switch *sw, enum usb_role role)
{
	struct sm5705_muic *muic = usb_role_switch_get_drvdata(sw);

	guard(mutex)(&muic->role_lock);

	scoped_guard(mutex, &muic->lock) {
		if (role == USB_ROLE_NONE && muic->role != USB_ROLE_NONE)
			WRITE_ONCE(muic->own_vbus, !sm5705_muic_is_sink(muic));
		WRITE_ONCE(muic->role, role);
	}

	sm5705_muic_update(muic);

	return usb_role_switch_set_role(muic->usb_sw, muic->data_off ?
					USB_ROLE_NONE : role);
}

static ssize_t usb_data_enabled_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct sm5705_muic *muic = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", !READ_ONCE(muic->data_off));
}

/*
 * Off, the USB controller has no role and D+/D- are open, whatever is on the
 * port. Charging goes on, and so does the detection of the port's type.
 */
static ssize_t usb_data_enabled_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct sm5705_muic *muic = dev_get_drvdata(dev);
	bool enable;
	int ret;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;

	guard(mutex)(&muic->role_lock);

	if (enable == !muic->data_off)
		return count;

	scoped_guard(mutex, &muic->lock) {
		WRITE_ONCE(muic->data_off, !enable);
		if (!enable) {
			/* It may be about to connect USB */
			cancel_delayed_work_sync(&muic->attach_work);
			ret = sm5705_muic_set_path(muic->regmap,
						   SM5705_SW_OPEN);
			if (ret) {
				WRITE_ONCE(muic->data_off, false);
				return ret;
			}
			pm_relax(muic->dev);
		}
	}

	if (muic->usb_sw) {
		ret = usb_role_switch_set_role(muic->usb_sw, enable ?
					       muic->role : USB_ROLE_NONE);
		if (ret)
			dev_err(dev, "cannot set the USB role: %d\n", ret);
	}

	/* Set the port up again: what is on it gets D+/D- back, or charges */
	sm5705_muic_update(muic);

	return count;
}
static DEVICE_ATTR_RW(usb_data_enabled);

static struct attribute *sm5705_muic_attrs[] = {
	&dev_attr_usb_data_enabled.attr,
	NULL
};
ATTRIBUTE_GROUPS(sm5705_muic);

static void sm5705_muic_put_usb_sw(void *data)
{
	usb_role_switch_put(data);
}

static void sm5705_muic_unregister_role_sw(void *data)
{
	usb_role_switch_unregister(data);
}

/*
 * The USB controller's role switch, which the controller registers as it
 * probes: before the chip is touched, so that a probe this defers leaves the
 * chip as it was, with nothing queued
 */
static int sm5705_muic_get_usb_sw(struct sm5705_muic *muic)
{
	struct device *dev = muic->dev;

	muic->usb_sw = usb_role_switch_get(dev);
	if (IS_ERR(muic->usb_sw))
		return dev_err_probe(dev, PTR_ERR(muic->usb_sw),
				     "cannot get the USB controller's role switch\n");

	return devm_add_action_or_reset(dev, sm5705_muic_put_usb_sw,
					muic->usb_sw);
}

/* Between a port controller and the USB controller, as the D+/D- lines are */
static int sm5705_muic_init_role_sw(struct sm5705_muic *muic)
{
	struct usb_role_switch_desc desc = {};
	struct usb_role_switch *sw;
	struct device *dev = muic->dev;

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

static void sm5705_muic_put_fwnode(void *data)
{
	fwnode_handle_put(data);
}

/* The port controller: the parent of the Type-C connector at port@0 */
static int sm5705_muic_get_typec_node(struct sm5705_muic *muic)
{
	struct fwnode_handle *ep, *connector;

	ep = fwnode_graph_get_endpoint_by_id(dev_fwnode(muic->dev), 0, 0, 0);
	connector = fwnode_graph_get_remote_port_parent(ep);
	fwnode_handle_put(ep);
	if (!connector)
		return 0;

	if (fwnode_device_is_compatible(connector, "usb-c-connector"))
		muic->typec = fwnode_get_parent(connector);
	fwnode_handle_put(connector);
	if (!muic->typec)
		return 0;

	return devm_add_action_or_reset(muic->dev, sm5705_muic_put_fwnode,
					muic->typec);
}

static void sm5705_muic_unreg_notifier(void *data)
{
	power_supply_unreg_notifier(data);
}

static int sm5705_muic_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct power_supply_config psy_cfg = {};
	struct sm5705_muic *muic;
	struct regmap *regmap;
	unsigned int id, adc;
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
	ret = devm_mutex_init(dev, &muic->role_lock);
	if (ret)
		return ret;

	if (device_property_present(dev, "usb-role-switch")) {
		ret = sm5705_muic_get_usb_sw(muic);
		if (ret)
			return ret;
	}

	ret = regmap_read(regmap, SM5705_REG_DEVICE_ID, &id);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read the device ID\n");

	ret = regmap_write(regmap, SM5705_REG_TIMING_SET1,
			   SM5705_TIMING_SET1_INIT) ?:
	      regmap_write(regmap, SM5705_REG_RESERVED_ID1,
			   SM5705_RESERVED_ID1_INIT) ?:
	      regmap_write(regmap, SM5705_REG_RESERVED_ID2,
			   SM5705_RESERVED_ID2_INIT);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set up detection\n");

	/* AFC as stock sets it up */
	ret = regmap_write(regmap, SM5705_REG_AFC_TXD,
			   SM5705_AFC_TXD_9V_1650MA) ?:
	      regmap_write(regmap, SM5705_REG_AFC_CNTL2,
			   SM5705_AFC_CNTL2_INIT) ?:
	      regmap_write(regmap, SM5705_REG_AFC_DMCNTL,
			   SM5705_AFC_DMCNTL_INIT);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set up AFC\n");

	ret = sm5705_muic_get_typec_node(muic);
	if (ret)
		return ret;

	ret = sm5705_muic_take(regmap);
	if (ret)
		return dev_err_probe(dev, ret, "failed to take the switch\n");

	ret = devm_add_action_or_reset(dev, sm5705_muic_release_action, regmap);
	if (ret)
		return ret;

	ret = devm_device_init_wakeup(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set up wakeups\n");

	i2c_set_clientdata(client, muic);
	dev_info(dev, "device ID %#04x\n", id);

	muic->edev = devm_extcon_dev_allocate(dev, sm5705_muic_cables);
	if (IS_ERR(muic->edev))
		return dev_err_probe(dev, PTR_ERR(muic->edev),
				     "failed to allocate the extcon device\n");

	ret = devm_extcon_dev_register(dev, muic->edev);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to register the extcon device\n");

	muic->limit_ua = SM5705_MAX_UA;
	psy_cfg.drv_data = muic;
	psy_cfg.fwnode = dev_fwnode(dev);
	muic->usb = devm_power_supply_register(dev, &sm5705_muic_usb_desc,
					       &psy_cfg);
	if (IS_ERR(muic->usb))
		return dev_err_probe(dev, PTR_ERR(muic->usb),
				     "failed to register the USB power supply\n");

	/*
	 * Cancelled before the power supply goes, and the switch is released,
	 * in the order they queue each other: the attach, which may start AFC,
	 * then the start, which queues AFC's steps
	 */
	ret = devm_delayed_work_autocancel(dev, &muic->afc_work,
					   sm5705_afc_work) ?:
	      devm_work_autocancel(dev, &muic->afc_start_work,
				   sm5705_afc_start_work) ?:
	      devm_delayed_work_autocancel(dev, &muic->attach_work,
					   sm5705_muic_attach_work);
	if (ret)
		return ret;

	if (muic->typec) {
		muic->psy_nb.notifier_call = sm5705_muic_psy_notifier;
		ret = power_supply_reg_notifier(&muic->psy_nb);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to follow the port controller\n");
		ret = devm_add_action_or_reset(dev, sm5705_muic_unreg_notifier,
					       &muic->psy_nb);
		if (ret)
			return ret;
	}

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

	/* A cable, or a keyboard cover, that came before the driver */
	sm5705_muic_update(muic);
	ret = sm5705_muic_update_dock(muic, &adc);
	if (ret)
		return dev_err_probe(dev, ret, "failed to read the ID resistor\n");

	ret = regmap_clear_bits(regmap, SM5705_REG_CONTROL,
				SM5705_CONTROL_MASK_INT);
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable the interrupt\n");

	/* Stock measures the ID resistor again once after boot */
	if (adc != SM5705_ADC_KEYBOARD) {
		ret = sm5705_muic_rescan_adc(regmap);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to measure the ID resistor\n");
	}

	if (device_property_present(dev, "usb-role-switch"))
		return sm5705_muic_init_role_sw(muic);

	return 0;
}

static void sm5705_muic_shutdown(struct i2c_client *client)
{
	struct sm5705_muic *muic = i2c_get_clientdata(client);

	if (!muic)
		return;

	/* Nothing connects USB again, or asks for 9 V */
	if (client->irq > 0)
		disable_irq(client->irq);
	cancel_delayed_work_sync(&muic->attach_work);
	cancel_work_sync(&muic->afc_start_work);
	cancel_delayed_work_sync(&muic->afc_work);

	/* A fast charger back at 5 V, for the bootloader's detection */
	scoped_guard(mutex, &muic->lock) {
		if (muic->afc >= SM5705_AFC_PREPARE && muic->afc <= SM5705_AFC_HV)
			sm5705_afc_stop(muic, true);
	}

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
		.dev_groups = sm5705_muic_groups,
		.of_match_table = sm5705_muic_of_match,
	},
	.probe = sm5705_muic_probe,
	.shutdown = sm5705_muic_shutdown,
	.id_table = sm5705_muic_id,
};
module_i2c_driver(sm5705_muic_driver);

MODULE_DESCRIPTION("Silicon Mitus SM5705 MUIC driver");
MODULE_LICENSE("GPL");
