// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung S2MM005 USB Type-C and Power Delivery controller
 *
 * The S2MM005 runs the Type-C state machine, USB Power Delivery and the
 * DisplayPort alternate mode's VDM exchange in its own firmware, and reports
 * them over I2C: a function state (the PD policy engine's state and the
 * roles), and status words for the messages sent and received, which an
 * interrupt announces. This driver follows them: it registers the Type-C
 * port and its partner, switches the USB controller's role, the plug's
 * orientation and the SuperSpeed lines' mode, turns VBUS on as a source, and
 * reports the DisplayPort hot plug to the display driver. For DisplayPort it
 * picks the pin assignment, as the chip leaves that to the host.
 *
 * As a sink, the port is a power supply, with the source's Rp current or the
 * Power Delivery contract. The chip asks for the source's first PDO, 5 V;
 * as Samsung's battery driver does, the driver then asks for the fixed PDO
 * up to 9 V that gives the most power, up to 15 W, if that is another. The
 * capabilities of both sides are in the USB Power Delivery class.
 *
 * The chip also tells when there is moisture in the connector, and when an
 * analog audio adapter is plugged in.
 *
 * The register interface is from Samsung's driver for the Galaxy Tab S6
 * (SM-T860), drivers/ccic/s2mm005*.c and ccic_alternate.c.
 */

#include <drm/bridge/aux-bridge.h>
#include <linux/array_size.h>
#include <linux/auxiliary_bus.h>
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/completion.h>
#include <linux/container_of.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kstrtox.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/string_choices.h>
#include <linux/sysfs.h>
#include <linux/unaligned.h>
#include <linux/usb/pd.h>
#include <linux/usb/pd_vdo.h>
#include <linux/usb/role.h>
#include <linux/usb/typec.h>
#include <linux/usb/typec_altmode.h>
#include <linux/usb/typec_dp.h>
#include <linux/usb/typec_mux.h>
#include <linux/usb/typec_retimer.h>

/* Registers: 16-bit addresses, little-endian 32-bit words */
#define S2MM005_REG_HW_VERSION		0x0000
#define S2MM005_REG_SW_VERSION		0x0008
#define S2MM005_REG_CMD			0x0010
#define S2MM005_REG_FUNC_STATE		0x0020
/* Sync, control, data and extended message status, then the interrupts */
#define S2MM005_REG_STATUS		0x0030
#define S2MM005_STATUS_WORDS		8
#define S2MM005_STATUS_MSG_IRQ		4
#define S2MM005_STATUS_VDM_IRQ		5
#define S2MM005_STATUS_AP_REQ		7
/* The low power state, and what the chip measured in it */
#define S2MM005_REG_LP_STATE		0x0060
#define S2MM005_LP_AUTO			BIT(0)
#define S2MM005_LP_WATER		BIT(3)
#define S2MM005_LP_DRY			BIT(5)
#define S2MM005_LP_CABLE_ONLY		BIT(8)
#define S2MM005_LP_SBU_CHECKED		BIT(9)
/* Both CC lines at Ra: an analog audio adapter */
#define S2MM005_LP_AUDIO		BIT(11)
/* Messages received: message header, VDM header, VDOs */
#define S2MM005_REG_RX_DIS_ID		0x0520
#define S2MM005_REG_RX_DIS_SVID		0x0540
#define S2MM005_REG_RX_MODE		0x0560
#define S2MM005_REG_RX_ENTER_MODE	0x0580
#define S2MM005_REG_RX_ATTENTION	0x05c0
#define S2MM005_REG_RX_DP_STATUS	0x0600
#define S2MM005_REG_RX_DP_CONFIGURE	0x0620
#define S2MM005_MSG_LEN			32
#define S2MM005_MSG_HEADER		0
#define S2MM005_MSG_VDM_HEADER		1
#define S2MM005_MSG_VDO			2
/*
 * The sink capabilities the chip gives a source, the request it sent, and
 * the source's capabilities: data objects
 */
#define S2MM005_REG_TX_SINK_CAPS	0x0220
#define S2MM005_REG_TX_REQUEST		0x0240
#define S2MM005_REG_RX_SRC_CAPS		0x0260
#define S2MM005_MSG_OBJ			1

/* The function state */
#define S2MM005_FUNC_PD_STATE		GENMASK(7, 0)
/* Each CC line's plug state: in the normal orientation CC1 2, CC2 4 */
#define S2MM005_FUNC_CC1_STATE		GENMASK(10, 8)
#define S2MM005_FUNC_CC2_STATE		GENMASK(14, 12)
/* The CC line the plug's CC is on reads this; the other one, VCONN's, 4 */
#define S2MM005_CC_STATE_CC		2
#define S2MM005_CC_STATE_VCONN		4
#define S2MM005_FUNC_IS_DFP		BIT(26)
#define S2MM005_FUNC_RP_LEVEL		GENMASK(28, 27)
/* The cable shorts VBUS to CC, or to SBU */
#define S2MM005_FUNC_VBUS_CC_SHORT	BIT(29)
#define S2MM005_FUNC_VBUS_SBU_SHORT	BIT(30)
#define S2MM005_FUNC_RESET		BIT(31)

/* The PD policy engine's states the driver acts on */
#define S2MM005_PD_DETACHED		0
#define S2MM005_PD_SRC_STARTUP		1
#define S2MM005_PD_SRC_DISCOVERY	2
#define S2MM005_PD_SRC_SEND_CAP		3
#define S2MM005_PD_SRC_TRANSITION	5
#define S2MM005_PD_SRC_READY		6
#define S2MM005_PD_SRC_DISABLED		7
#define S2MM005_PD_SRC_CAP_RESPONSE	8
#define S2MM005_PD_SRC_GIVE_CAP		12
#define S2MM005_PD_SRC_GET_SINK_CAP	13
#define S2MM005_PD_SRC_WAIT_NEW_CAP	14
#define S2MM005_PD_SNK_WAIT_CAP		17
#define S2MM005_PD_SNK_EVALUATE_CAP	18
#define S2MM005_PD_SNK_SELECT_CAP	19
#define S2MM005_PD_SNK_TRANSITION	20
#define S2MM005_PD_SNK_READY		21
#define S2MM005_PD_SNK_GIVE_SINK_CAP	24
#define S2MM005_PD_SNK_GET_SRC_CAP	25
#define S2MM005_PD_ERROR_RECOVERY	29
/* Power role swap: the source's VBUS off, and the new source's on */
#define S2MM005_PD_PRS_SRC_OFF		52
#define S2MM005_PD_PRS_SRC_ON		64

/* The Rp current the source advertises */
#define S2MM005_RP_DEFAULT		1
#define S2MM005_RP_1_5A			2
#define S2MM005_RP_3_0A			3

/* Message interrupts */
#define S2MM005_MSG_IRQ_REJECT		BIT(4)
#define S2MM005_MSG_IRQ_PS_RDY		BIT(6)
#define S2MM005_MSG_IRQ_DR_SWAP		BIT(9)
#define S2MM005_MSG_IRQ_PR_SWAP		BIT(10)
#define S2MM005_MSG_IRQ_SRC_CAP		BIT(17)

/* VDM interrupts */
#define S2MM005_VDM_IRQ_DISCOVER_ID	BIT(1)
#define S2MM005_VDM_IRQ_DISCOVER_SVIDS	BIT(2)
#define S2MM005_VDM_IRQ_DISCOVER_MODES	BIT(3)
#define S2MM005_VDM_IRQ_ENTER_MODE	BIT(4)
#define S2MM005_VDM_IRQ_EXIT_MODE	BIT(5)
#define S2MM005_VDM_IRQ_ATTENTION	BIT(6)
#define S2MM005_VDM_IRQ_DP_STATUS	BIT(16)
#define S2MM005_VDM_IRQ_DP_CONFIGURE	BIT(17)

/* What the host has asked of the chip, as the chip reports it */
#define S2MM005_AP_REQ_ALT_MODE		GENMASK(29, 28)
#define S2MM005_AP_REQ_DPM_START	BIT(30)

/* Commands, written to the command register */
#define S2MM005_CMD_INT_CLEAR		0x01
#define S2MM005_CMD_REG_WRITE		0x02
#define S2MM005_CMD_MODE		0x03
#define S2MM005_MODE_PD_STATE		0x02	/* then the state to go to */
#define S2MM005_MODE_SELECT_PDO		0x03	/* then the PDO to ask for */
#define S2MM005_MODE_PR_SWAP		0x10
#define S2MM005_MODE_DR_SWAP		0x11
#define S2MM005_MODE_DETACH		0x12
#define S2MM005_MODE_SOURCE		0x13
#define S2MM005_MODE_SINK		0x14
#define S2MM005_MODE_DP_PIN		0x30
#define S2MM005_MODE_ALT_START		0x31
#define S2MM005_MODE_DISCOVER_DONE	0x32
#define S2MM005_MODE_POWER_NEGO		0x42
#define S2MM005_CMD_LPM			0x0f
#define S2MM005_LPM_AUTO		0x06
#define S2MM005_LPM_WATER		0x09
#define S2MM005_LPM_OFF_ATTACHED	0x0b
#define S2MM005_LPM_CABLE_ONLY		0x0d

/* The chip takes 16 bytes at a time */
#define S2MM005_MAX_WRITE		16
/* Asleep, the chip may not answer the first transfers */
#define S2MM005_I2C_TRIES		5

#define S2MM005_SWAP_TIMEOUT_MS		5000
/* A fixed role: the chip detaches for this long first */
#define S2MM005_PORT_TYPE_DETACH_MS	1000

/* As a sink, as Samsung's battery driver: up to 9 V, and up to 15 W */
#define S2MM005_SINK_MAX_MV		9000
#define S2MM005_SINK_MAX_MW		15000
/* While the source changes its voltage */
#define S2MM005_SINK_CHANGE_MA		500

struct s2mm005 {
	struct device *dev;
	struct i2c_client *client;
	/* Serialises the chip's state and the port's, from the IRQ and sysfs */
	struct mutex lock;

	struct typec_port *port;
	struct typec_partner *partner;
	struct usb_pd_identity partner_ident;
	/* What the port takes as a sink, and what the partner offers as a source */
	struct usb_power_delivery *pd;
	struct usb_power_delivery_capabilities *sink_caps;
	struct usb_power_delivery *partner_pd;
	struct usb_power_delivery_capabilities *partner_caps;
	struct usb_role_switch *role_sw;
	struct typec_retimer *retimer;
	struct typec_mux *mux;
	struct gpio_desc *orientation;
	struct regulator *vbus;
	struct power_supply *psy;
	struct auxiliary_device *hpd_bridge;
	struct typec_altmode dp_alt;
	/* The SuperSpeed lines' mode, and with DisplayPort the partner's status */
	unsigned long mode;
	bool mode_dp;
	u32 mode_dp_status;
	/* Userspace turned USB data off: the SuperSpeed lines are safe */
	bool data_off;

	u32 func_state;
	/* Moisture in the connector: nothing is attached until it is dry */
	bool wet;
	/* As a sink, the cable: POWER_SUPPLY_HEALTH_x */
	int health;
	bool attached;
	/* The partner is an analog audio adapter; not attached with it */
	bool audio;
	bool vbus_on;
	/* A role swap since the attach: the roles are the chip's, from now */
	bool swapped;
	enum typec_role pwr_role;
	enum typec_data_role data_role;
	enum typec_pwr_opmode opmode;
	/*
	 * As a sink, the contract, 0 without; whether it is being negotiated
	 * again; and a PDO asked for since the source's capabilities, whether
	 * the source still has to answer, and the contract before it
	 */
	unsigned int pd_mv;
	unsigned int pd_ma;
	bool renegotiating;
	bool pdo_asked;
	bool pdo_pending;
	unsigned int pd_prev_mv;
	unsigned int pd_prev_ma;
	/*
	 * The source's capabilities, as last read and as registered, and its
	 * Power Delivery revision, as the class has it
	 */
	u32 src_pdos[PDO_MAX_OBJECTS];
	u32 partner_pdos[PDO_MAX_OBJECTS];
	u16 src_pd_rev;
	/* A swap asked for, and the roles before it */
	struct completion swap_done;
	bool swap_pending;
	enum typec_role swap_pwr_role;
	enum typec_data_role swap_data_role;

	/* DisplayPort */
	bool dp_svid;		/* the partner has the DisplayPort SVID */
	u32 dp_vdo;		/* the partner's DisplayPort capabilities, or 0 */
	u8 dp_pins;		/* the partner's pin assignments, DP_PIN_ASSIGN_x bits */
	int dp_pin;		/* the pin assignment chosen, or -1 */
	bool dp_configured;
	bool hpd;
};

static int s2mm005_read(struct s2mm005 *s, u16 reg, void *buf, size_t len)
{
	u8 addr[2] = { reg >> 8, reg & 0xff };
	struct i2c_msg msgs[] = {
		{ .addr = s->client->addr, .len = sizeof(addr), .buf = addr },
		{
			.addr = s->client->addr, .flags = I2C_M_RD,
			.len = len, .buf = buf,
		},
	};
	int tries = S2MM005_I2C_TRIES;
	int ret;

	do {
		ret = i2c_transfer(s->client->adapter, msgs, ARRAY_SIZE(msgs));
	} while (ret != ARRAY_SIZE(msgs) && --tries);

	if (ret < 0)
		return ret;
	return ret == ARRAY_SIZE(msgs) ? 0 : -EIO;
}

static int s2mm005_write(struct s2mm005 *s, u16 reg, const u8 *buf,
			 size_t len)
{
	u8 data[2 + S2MM005_MAX_WRITE];
	int tries = S2MM005_I2C_TRIES;
	int ret;

	if (len > S2MM005_MAX_WRITE)
		return -EINVAL;

	put_unaligned_be16(reg, data);
	memcpy(data + 2, buf, len);

	do {
		ret = i2c_master_send(s->client, data, len + 2);
	} while (ret != len + 2 && --tries);

	if (ret < 0)
		return ret;
	return ret == len + 2 ? 0 : -EIO;
}

#define s2mm005_cmd(s, ...) ({						\
	static const u8 __cmd[] = { __VA_ARGS__ };			\
	s2mm005_write(s, S2MM005_REG_CMD, __cmd, sizeof(__cmd));	\
})

/* Asleep in low power mode, the chip wakes up on I2C traffic, as stock has it */
static void s2mm005_wake(struct s2mm005 *s)
{
	u8 dummy;
	int i;

	for (i = 0; i < S2MM005_I2C_TRIES; i++)
		s2mm005_read(s, S2MM005_REG_SW_VERSION, &dummy, 1);
	usleep_range(10, 20);
}

static void s2mm005_set_lpm(struct s2mm005 *s, u8 mode)
{
	const u8 cmd[] = { S2MM005_CMD_LPM, mode };
	int ret;

	s2mm005_wake(s);
	ret = s2mm005_write(s, S2MM005_REG_CMD, cmd, sizeof(cmd));
	if (ret)
		dev_err(s->dev, "cannot set low power mode %#x: %d\n", mode,
			ret);
}

/* A message the chip received: little-endian words */
static int s2mm005_read_msg(struct s2mm005 *s, u16 reg,
			    u32 words[S2MM005_MSG_LEN / 4])
{
	__le32 raw[S2MM005_MSG_LEN / 4];
	int ret, i;

	ret = s2mm005_read(s, reg, raw, sizeof(raw));
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(raw); i++)
		words[i] = le32_to_cpu(raw[i]);
	return 0;
}

/*
 * The sink capabilities, as Samsung's driver sets them at each boot for this
 * tablet: the chip's own, but for the last data object, with the third a
 * variable supply of 5 to 9 V at up to 2 A. The chip keeps them until it
 * restarts, which a restart of the tablet that skips shutdown doesn't do:
 * with the third already set, they are as Samsung's, and dropping another
 * object would take one the chip gives.
 */
static void s2mm005_set_sink_caps(struct s2mm005 *s)
{
	u32 msg[S2MM005_MSG_LEN / 4];
	__le32 raw[S2MM005_MSG_LEN / 4];
	unsigned int n;
	int ret, i;

	ret = s2mm005_read_msg(s, S2MM005_REG_TX_SINK_CAPS, msg);
	if (ret)
		goto err;

	n = pd_header_cnt(msg[S2MM005_MSG_HEADER]);
	if (msg[S2MM005_MSG_OBJ + 2] == PDO_VAR(5000, 9000, 2000)) {
		dev_dbg(s->dev, "sink capabilities already set: %u PDOs\n", n);
		return;
	}
	if (n < 3) {
		dev_info(s->dev, "sink capabilities left as they are: %u PDOs\n", n);
		return;
	}

	msg[S2MM005_MSG_HEADER] &= ~(PD_HEADER_CNT_MASK << PD_HEADER_CNT_SHIFT);
	msg[S2MM005_MSG_HEADER] |= (n - 1) << PD_HEADER_CNT_SHIFT;
	msg[S2MM005_MSG_OBJ + 2] = PDO_VAR(5000, 9000, 2000);

	for (i = 0; i < ARRAY_SIZE(raw); i++)
		raw[i] = cpu_to_le32(msg[i]);

	/* 16 bytes at a time */
	ret = s2mm005_write(s, S2MM005_REG_TX_SINK_CAPS, (u8 *)raw,
			    S2MM005_MAX_WRITE);
	if (!ret)
		ret = s2mm005_write(s, S2MM005_REG_TX_SINK_CAPS + S2MM005_MAX_WRITE,
				    (u8 *)raw + S2MM005_MAX_WRITE,
				    sizeof(raw) - S2MM005_MAX_WRITE);
	if (ret)
		goto err;

	dev_info(s->dev, "sink capabilities: %*ph\n", (int)(n * sizeof(u32)),
		 &raw[S2MM005_MSG_OBJ]);
	return;
err:
	dev_err(s->dev, "cannot set the sink capabilities: %d\n", ret);
}

/* The data objects of a capabilities message; returns how many */
static unsigned int s2mm005_msg_pdos(const u32 msg[S2MM005_MSG_LEN / 4],
				     u32 pdos[PDO_MAX_OBJECTS])
{
	unsigned int n = pd_header_cnt(msg[S2MM005_MSG_HEADER]);

	BUILD_BUG_ON(S2MM005_MSG_LEN / 4 - S2MM005_MSG_OBJ != PDO_MAX_OBJECTS);

	memset(pdos, 0, PDO_MAX_OBJECTS * sizeof(*pdos));
	memcpy(pdos, &msg[S2MM005_MSG_OBJ], n * sizeof(*pdos));
	return n;
}

/* The Power Delivery revision of a message's sender, as the class has it */
static u16 s2mm005_msg_rev(const u32 msg[S2MM005_MSG_LEN / 4])
{
	return pd_header_rev(msg[S2MM005_MSG_HEADER]) >= PD_REV30 ? 0x300 : 0x200;
}

/* The capabilities, in the Power Delivery class; without them, no @pd either */
static struct usb_power_delivery_capabilities *
s2mm005_register_caps(struct usb_power_delivery *pd, enum typec_role role,
		      const u32 pdos[PDO_MAX_OBJECTS])
{
	struct usb_power_delivery_capabilities_desc desc = { .role = role };
	struct usb_power_delivery_capabilities *caps;

	if (IS_ERR(pd))
		return ERR_CAST(pd);

	memcpy(desc.pdo, pdos, sizeof(desc.pdo));
	caps = usb_power_delivery_register_capabilities(pd, &desc);
	if (IS_ERR(caps))
		usb_power_delivery_unregister(pd);
	return caps;
}

/* The source's capabilities, for the partner, while they are of use */
static void s2mm005_remove_partner_pd(struct s2mm005 *s)
{
	if (!s->partner_pd)
		return;

	typec_partner_set_usb_power_delivery(s->partner, NULL);
	usb_power_delivery_unregister_capabilities(s->partner_caps);
	usb_power_delivery_unregister(s->partner_pd);
	s->partner_caps = NULL;
	s->partner_pd = NULL;
}

static void s2mm005_update_partner_pd(struct s2mm005 *s)
{
	bool known = s->partner && s->pwr_role == TYPEC_SINK &&
		     s->opmode == TYPEC_PWR_MODE_PD && s->src_pdos[0];
	struct usb_power_delivery_desc desc = { .revision = s->src_pd_rev };
	struct usb_power_delivery_capabilities *caps;
	struct usb_power_delivery *pd;

	if (known == !!s->partner_pd &&
	    (!known || !memcmp(s->src_pdos, s->partner_pdos,
			       sizeof(s->partner_pdos))))
		return;

	s2mm005_remove_partner_pd(s);
	if (known) {
		pd = typec_partner_usb_power_delivery_register(s->partner, &desc);
		caps = s2mm005_register_caps(pd, TYPEC_SOURCE, s->src_pdos);
		if (IS_ERR(caps)) {
			dev_err(s->dev, "cannot register the source's capabilities: %pe\n",
				caps);
			return;
		}
		s->partner_pd = pd;
		s->partner_caps = caps;
		memcpy(s->partner_pdos, s->src_pdos, sizeof(s->partner_pdos));
		typec_partner_set_usb_power_delivery(s->partner, pd);
		typec_partner_set_pd_revision(s->partner, s->src_pd_rev);
	}

	/* Userspace reads them again on the uevent */
	power_supply_changed(s->psy);
}

/* Has the chip do the DisplayPort alternate mode, and the power negotiation */
static void s2mm005_start_alt_mode(struct s2mm005 *s)
{
	int ret;

	ret = s2mm005_cmd(s, S2MM005_CMD_MODE, S2MM005_MODE_ALT_START);
	if (!ret)
		ret = s2mm005_cmd(s, S2MM005_CMD_MODE,
				  S2MM005_MODE_POWER_NEGO);
	if (ret)
		dev_err(s->dev, "cannot start the alternate mode: %d\n", ret);
}

/*
 * The orientation, from the CC lines' plug states, as Samsung's driver
 * takes it: the orientation GPIO reads normal in both orientations while
 * the port is a source. The GPIO is only the fallback.
 */
static enum typec_orientation s2mm005_orientation(struct s2mm005 *s)
{
	u32 cc1 = FIELD_GET(S2MM005_FUNC_CC1_STATE, s->func_state);
	u32 cc2 = FIELD_GET(S2MM005_FUNC_CC2_STATE, s->func_state);
	int val;

	if (cc1 == S2MM005_CC_STATE_CC && cc2 == S2MM005_CC_STATE_VCONN)
		return TYPEC_ORIENTATION_NORMAL;
	if (cc1 == S2MM005_CC_STATE_VCONN && cc2 == S2MM005_CC_STATE_CC)
		return TYPEC_ORIENTATION_REVERSE;

	if (!s->orientation)
		return TYPEC_ORIENTATION_NONE;

	val = gpiod_get_value_cansleep(s->orientation);
	if (val < 0)
		return TYPEC_ORIENTATION_NONE;

	return val ? TYPEC_ORIENTATION_REVERSE : TYPEC_ORIENTATION_NORMAL;
}

/* Sets the SuperSpeed lines' mode: the one of the port, or safe */
static void s2mm005_apply_mode(struct s2mm005 *s)
{
	unsigned long mode = s->data_off ? TYPEC_STATE_SAFE : s->mode;
	struct typec_displayport_data dp_data = {};
	struct typec_retimer_state retimer = {};
	struct typec_mux_state mux = {};
	int ret;

	if (s->mode_dp && !s->data_off) {
		dp_data.status = s->mode_dp_status;
		dp_data.conf = DP_CONF_SET_PIN_ASSIGN(BIT(s->dp_pin));
		mux.alt = &s->dp_alt;
		mux.data = &dp_data;
		retimer.alt = &s->dp_alt;
		retimer.data = &dp_data;
	}
	mux.mode = mode;
	retimer.mode = mode;

	ret = typec_retimer_set(s->retimer, &retimer);
	if (ret)
		dev_err(s->dev, "cannot set the redriver's mode: %d\n", ret);

	ret = typec_mux_set(s->mux, &mux);
	if (ret)
		dev_err(s->dev, "cannot set the mux's mode: %d\n", ret);
}

/* The SuperSpeed lines: USB, DisplayPort with a pin assignment, or safe */
static void s2mm005_set_mode(struct s2mm005 *s, unsigned long mode,
			     bool dp, u32 dp_status)
{
	s->mode = mode;
	s->mode_dp = dp;
	s->mode_dp_status = dp_status;
	s2mm005_apply_mode(s);
}

static void s2mm005_notify_hpd(struct s2mm005 *s, bool hpd)
{
	s->hpd = hpd;

	if (s->hpd_bridge && !s->data_off)
		drm_aux_hpd_bridge_notify(&s->hpd_bridge->dev,
					  hpd ? connector_status_connected :
						connector_status_disconnected);
}

/* The displayport attributes changed: userspace reads them on the uevent */
static void s2mm005_dp_changed(struct s2mm005 *s)
{
	kobject_uevent(&s->dev->kobj, KOBJ_CHANGE);
}

static void s2mm005_dp_reset(struct s2mm005 *s)
{
	bool changed = s->dp_vdo;

	if (s->dp_configured && s->hpd)
		s2mm005_notify_hpd(s, false);

	s->dp_svid = false;
	s->dp_vdo = 0;
	s->dp_pins = 0;
	s->dp_pin = -1;
	s->dp_configured = false;
	s->hpd = false;

	if (changed)
		s2mm005_dp_changed(s);
}

static int s2mm005_set_vbus(struct s2mm005 *s, bool on)
{
	int ret;

	if (!s->vbus || s->vbus_on == on)
		return 0;

	ret = on ? regulator_enable(s->vbus) : regulator_disable(s->vbus);
	if (ret) {
		dev_err(s->dev, "cannot turn VBUS %s: %d\n",
			str_on_off(on), ret);
		return ret;
	}

	s->vbus_on = on;
	return 0;
}

static void s2mm005_set_data_role(struct s2mm005 *s,
				  enum typec_data_role role)
{
	int ret;

	s->data_role = role;
	typec_set_data_role(s->port, role);

	ret = usb_role_switch_set_role(s->role_sw, role == TYPEC_HOST ?
				       USB_ROLE_HOST : USB_ROLE_DEVICE);
	if (ret)
		dev_err(s->dev, "cannot set the USB role: %d\n", ret);
}

static void s2mm005_set_pwr_role(struct s2mm005 *s, enum typec_role role)
{
	s->pwr_role = role;
	typec_set_pwr_role(s->port, role);
	s2mm005_set_vbus(s, role == TYPEC_SOURCE);
	power_supply_changed(s->psy);
}

/* The states between two contracts, or with one: PD goes on in them */
static bool s2mm005_keeps_pd(u8 pd_state)
{
	switch (pd_state) {
	case S2MM005_PD_SRC_SEND_CAP ... S2MM005_PD_SRC_TRANSITION:
	case S2MM005_PD_SRC_CAP_RESPONSE:
	case S2MM005_PD_SRC_GIVE_CAP:
	case S2MM005_PD_SRC_GET_SINK_CAP:
	case S2MM005_PD_SNK_EVALUATE_CAP ... S2MM005_PD_SNK_TRANSITION:
	case S2MM005_PD_SNK_GIVE_SINK_CAP:
	case S2MM005_PD_SNK_GET_SRC_CAP:
		return true;
	default:
		return false;
	}
}

static enum typec_pwr_opmode s2mm005_opmode(struct s2mm005 *s)
{
	u8 pd_state = FIELD_GET(S2MM005_FUNC_PD_STATE, s->func_state);

	if (pd_state == S2MM005_PD_SNK_READY ||
	    pd_state == S2MM005_PD_SRC_READY)
		return TYPEC_PWR_MODE_PD;

	if (s->opmode == TYPEC_PWR_MODE_PD && s2mm005_keeps_pd(pd_state))
		return TYPEC_PWR_MODE_PD;

	switch (FIELD_GET(S2MM005_FUNC_RP_LEVEL, s->func_state)) {
	case S2MM005_RP_3_0A:
		return TYPEC_PWR_MODE_3_0A;
	case S2MM005_RP_1_5A:
		return TYPEC_PWR_MODE_1_5A;
	default:
		return TYPEC_PWR_MODE_USB;
	}
}

/* The source's next capabilities are to be chosen from afresh */
static void s2mm005_drop_contract(struct s2mm005 *s)
{
	WRITE_ONCE(s->pd_mv, 0);
	WRITE_ONCE(s->pd_ma, 0);
	memset(s->src_pdos, 0, sizeof(s->src_pdos));
	s->renegotiating = false;
	s->pdo_asked = false;
	s->pdo_pending = false;
}

/* The power a fixed PDO gives, up to what the tablet takes; 0 for others */
static unsigned int s2mm005_pdo_mw(u32 pdo)
{
	unsigned int mv;

	if (pdo_type(pdo) != PDO_TYPE_FIXED)
		return 0;

	mv = pdo_fixed_voltage(pdo);
	if (mv > S2MM005_SINK_MAX_MV)
		return 0;
	return min(mv * pdo_max_current(pdo) / 1000, S2MM005_SINK_MAX_MW);
}

/*
 * The contract, as a sink: the request the chip sent, against the source's
 * capabilities. If another fixed PDO gives more power, ask for it, once for
 * the capabilities; until the new contract, the port supplies little.
 */
static void s2mm005_update_contract(struct s2mm005 *s)
{
	u32 req[S2MM005_MSG_LEN / 4], caps[S2MM005_MSG_LEN / 4];
	const u32 *pdos = s->src_pdos;
	unsigned int n, i, pos, best;
	u32 rdo;
	int ret;

	s->pdo_pending = false;

	if (s2mm005_read_msg(s, S2MM005_REG_TX_REQUEST, req) ||
	    s2mm005_read_msg(s, S2MM005_REG_RX_SRC_CAPS, caps)) {
		dev_err(s->dev, "cannot read the contract\n");
		return;
	}

	rdo = req[S2MM005_MSG_OBJ];
	pos = rdo_index(rdo);
	n = s2mm005_msg_pdos(caps, s->src_pdos);
	s->src_pd_rev = s2mm005_msg_rev(caps);
	if (!pos || pos > n || pdo_type(pdos[pos - 1]) != PDO_TYPE_FIXED) {
		dev_dbg(s->dev, "no fixed contract: request %#010x\n", rdo);
		return;
	}

	WRITE_ONCE(s->pd_mv, pdo_fixed_voltage(pdos[pos - 1]));
	WRITE_ONCE(s->pd_ma, rdo_op_current(rdo));
	dev_dbg(s->dev, "contract: PDO %u of %u, %u mV, %u mA\n", pos, n,
		s->pd_mv, s->pd_ma);

	if (s->pdo_asked)
		return;

	/* Not over a cable that has VBUS where it doesn't belong */
	if (s->health == POWER_SUPPLY_HEALTH_UNSPEC_FAILURE)
		return;

	best = pos;
	for (i = 1; i <= n; i++) {
		if (s2mm005_pdo_mw(pdos[i - 1]) > s2mm005_pdo_mw(pdos[best - 1]))
			best = i;
	}
	if (best == pos)
		return;

	s->pdo_asked = true;
	s->pd_prev_mv = s->pd_mv;
	s->pd_prev_ma = s->pd_ma;
	WRITE_ONCE(s->pd_mv, max(s->pd_mv, pdo_fixed_voltage(pdos[best - 1])));
	WRITE_ONCE(s->pd_ma, min(s->pd_ma, S2MM005_SINK_CHANGE_MA));
	power_supply_changed(s->psy);

	ret = s2mm005_write(s, S2MM005_REG_CMD,
			    (u8 []){ S2MM005_CMD_MODE, S2MM005_MODE_SELECT_PDO,
				     best }, 3) ?:
	      s2mm005_cmd(s, S2MM005_CMD_MODE, S2MM005_MODE_PD_STATE,
			  S2MM005_PD_SNK_SELECT_CAP);
	if (ret) {
		dev_err(s->dev, "cannot ask for PDO %u: %d\n", best, ret);
		WRITE_ONCE(s->pd_mv, s->pd_prev_mv);
		WRITE_ONCE(s->pd_ma, s->pd_prev_ma);
		return;
	}

	s->pdo_pending = true;
	dev_info(s->dev, "asking for %u mV, %u mA\n",
		 pdo_fixed_voltage(pdos[best - 1]),
		 pdo_max_current(pdos[best - 1]));
}

/*
 * As a sink: a new contract, or new capabilities to choose from; or the
 * source refused the PDO asked for, and the contract stays. While a contract
 * is negotiated again, on the source's initiative too, the port supplies
 * little, as VBUS may be on its way to another voltage.
 */
static void s2mm005_update_sink(struct s2mm005 *s, u8 pd_state, u32 msg_irq)
{
	if (pd_state == S2MM005_PD_SNK_SELECT_CAP ||
	    pd_state == S2MM005_PD_SNK_TRANSITION) {
		if (s->pd_mv && !s->renegotiating) {
			s->renegotiating = true;
			WRITE_ONCE(s->pd_ma, min(s->pd_ma,
						 S2MM005_SINK_CHANGE_MA));
			power_supply_changed(s->psy);
		}
		return;
	}

	if (pd_state != S2MM005_PD_SNK_READY)
		return;

	if (msg_irq & S2MM005_MSG_IRQ_SRC_CAP)
		s->pdo_asked = false;

	if (s->pdo_pending && msg_irq & S2MM005_MSG_IRQ_REJECT) {
		dev_info(s->dev, "the source refused the PDO\n");
		s->pdo_pending = false;
		WRITE_ONCE(s->pd_mv, s->pd_prev_mv);
		WRITE_ONCE(s->pd_ma, s->pd_prev_ma);
		power_supply_changed(s->psy);
	} else if (!s->pd_mv || s->renegotiating ||
		   msg_irq & (S2MM005_MSG_IRQ_PS_RDY | S2MM005_MSG_IRQ_SRC_CAP)) {
		s2mm005_update_contract(s);
		power_supply_changed(s->psy);
	}
	s->renegotiating = false;
}

static void s2mm005_attach(struct s2mm005 *s, enum typec_role pwr_role)
{
	struct typec_partner_desc desc = {
		.accessory = TYPEC_ACCESSORY_NONE,
		.identity = &s->partner_ident,
	};
	enum typec_orientation orientation = s2mm005_orientation(s);
	struct typec_partner *partner;
	int ret;

	dev_dbg(s->dev, "attached as %s, orientation %d (function state %#010x)\n",
		pwr_role == TYPEC_SOURCE ? "source" : "sink", orientation,
		s->func_state);

	s->attached = true;
	s->swapped = false;
	memset(&s->partner_ident, 0, sizeof(s->partner_ident));

	/* The lines first, so that USB comes up on the right pair */
	ret = typec_set_orientation(s->port, orientation);
	if (ret)
		dev_err(s->dev, "cannot set the orientation: %d\n", ret);
	s2mm005_set_mode(s, TYPEC_STATE_USB, false, 0);

	/*
	 * As stock: a source is the host, a sink the device, until a swap.
	 * The role first, so that the USB switch knows the VBUS that comes
	 * for a source is the tablet's.
	 */
	s2mm005_set_data_role(s, pwr_role == TYPEC_SOURCE ? TYPEC_HOST :
							     TYPEC_DEVICE);
	s2mm005_set_pwr_role(s, pwr_role);

	s->opmode = s2mm005_opmode(s);
	typec_set_pwr_opmode(s->port, s->opmode);
	if (pwr_role == TYPEC_SINK && s->opmode == TYPEC_PWR_MODE_PD) {
		s2mm005_update_contract(s);
		power_supply_changed(s->psy);
	}

	/* Before the driver, or on a swap, the contract may come first */
	desc.usb_pd = s->opmode == TYPEC_PWR_MODE_PD;
	partner = typec_register_partner(s->port, &desc);
	if (IS_ERR(partner))
		dev_err(s->dev, "cannot register the partner: %pe\n", partner);
	else
		s->partner = partner;
	s2mm005_update_partner_pd(s);
}

static void s2mm005_detach(struct s2mm005 *s)
{
	int ret;

	dev_dbg(s->dev, "detached\n");

	s2mm005_dp_reset(s);

	s2mm005_remove_partner_pd(s);
	if (s->partner) {
		typec_unregister_partner(s->partner);
		s->partner = NULL;
	}

	s2mm005_set_vbus(s, false);

	/*
	 * The lines first: without a role, the USB controller restarts as a
	 * device, and must find its PHY on the way back to USB. A display that
	 * was on keeps the PHY until userspace has turned it off, and the PHY's
	 * driver makes the controller wait for that.
	 */
	s2mm005_set_mode(s, TYPEC_STATE_SAFE, false, 0);

	ret = usb_role_switch_set_role(s->role_sw, USB_ROLE_NONE);
	if (ret)
		dev_err(s->dev, "cannot set the USB role: %d\n", ret);

	typec_set_orientation(s->port, TYPEC_ORIENTATION_NONE);

	s->attached = false;
	s->swapped = false;
	s->pwr_role = TYPEC_SINK;
	s->data_role = TYPEC_DEVICE;
	s->opmode = TYPEC_PWR_MODE_USB;
	s2mm005_drop_contract(s);
	typec_set_pwr_role(s->port, TYPEC_SINK);
	typec_set_data_role(s->port, TYPEC_DEVICE);
	typec_set_pwr_opmode(s->port, TYPEC_PWR_MODE_USB);
	power_supply_changed(s->psy);

	if (s->swap_pending) {
		s->swap_pending = false;
		complete(&s->swap_done);
	}
}

/*
 * An analog audio adapter. The tablet has no switch to put its headphones on
 * the connector's data lines, so there is only a partner to tell the user of:
 * the port keeps its roles and its lines, and gives no VBUS.
 */
static void s2mm005_update_audio(struct s2mm005 *s, bool audio)
{
	struct typec_partner_desc desc = {
		.accessory = TYPEC_ACCESSORY_AUDIO,
	};
	struct typec_partner *partner;

	if (audio == s->audio)
		return;

	if (audio) {
		partner = typec_register_partner(s->port, &desc);
		if (IS_ERR(partner)) {
			dev_err(s->dev, "cannot register the audio adapter: %pe\n",
				partner);
			return;
		}
		s->partner = partner;
	} else {
		typec_unregister_partner(s->partner);
		s->partner = NULL;
	}

	s->audio = audio;
	dev_dbg(s->dev, "analog audio adapter %s\n",
		audio ? "attached" : "detached");
}

static bool s2mm005_is_source_state(u8 pd_state)
{
	return pd_state >= S2MM005_PD_SRC_STARTUP &&
	       pd_state <= S2MM005_PD_SRC_DISABLED &&
	       pd_state != S2MM005_PD_SRC_DISCOVERY;
}

static bool s2mm005_is_sink_state(u8 pd_state)
{
	return pd_state == S2MM005_PD_SNK_WAIT_CAP ||
	       pd_state == S2MM005_PD_SNK_EVALUATE_CAP ||
	       pd_state == S2MM005_PD_SNK_READY ||
	       pd_state == S2MM005_PD_ERROR_RECOVERY;
}

/*
 * After a swap, the roles are the chip's. The power role is so in each state
 * of a source or a sink, not only once there is a contract: if there never is
 * one, VBUS must not stay on with the chip a sink, or off with it a source.
 */
static void s2mm005_sync_roles(struct s2mm005 *s, u8 pd_state)
{
	enum typec_data_role data_role = s->func_state & S2MM005_FUNC_IS_DFP ?
					 TYPEC_HOST : TYPEC_DEVICE;
	enum typec_role pwr_role;

	if (s2mm005_is_source_state(pd_state))
		pwr_role = TYPEC_SOURCE;
	else if (s2mm005_is_sink_state(pd_state))
		pwr_role = TYPEC_SINK;
	else
		return;

	if (pwr_role != s->pwr_role) {
		dev_dbg(s->dev, "power role swapped: %s\n",
			pwr_role == TYPEC_SOURCE ? "source" : "sink");
		s2mm005_set_pwr_role(s, pwr_role);
	}

	/* The data role, once the chip is ready again */
	if (pd_state != S2MM005_PD_SNK_READY && pd_state != S2MM005_PD_SRC_READY)
		return;

	/* DisplayPort needs the host role, which the chip keeps */
	if (data_role != s->data_role && !s->dp_configured) {
		dev_dbg(s->dev, "data role swapped: %s\n",
			data_role == TYPEC_HOST ? "host" : "device");
		s2mm005_set_data_role(s, data_role);
	}
}

/* The attach, the detach and the role swaps, from the function state */
static void s2mm005_update_port(struct s2mm005 *s, u32 msg_irq)
{
	u8 pd_state = FIELD_GET(S2MM005_FUNC_PD_STATE, s->func_state);
	enum typec_pwr_opmode opmode;

	if (pd_state == S2MM005_PD_DETACHED) {
		if (s->attached)
			s2mm005_detach(s);
		return;
	}

	if (!s->attached) {
		if (s2mm005_is_source_state(pd_state))
			s2mm005_attach(s, TYPEC_SOURCE);
		else if (s2mm005_is_sink_state(pd_state))
			s2mm005_attach(s, TYPEC_SINK);
		return;
	}

	/* A power role swap: the old source's VBUS goes, the new one's comes */
	if (pd_state == S2MM005_PD_PRS_SRC_OFF) {
		s->swapped = true;
		s2mm005_set_vbus(s, false);
	} else if (pd_state == S2MM005_PD_PRS_SRC_ON) {
		s->swapped = true;
		s2mm005_set_pwr_role(s, TYPEC_SOURCE);
	}

	if (msg_irq & (S2MM005_MSG_IRQ_PR_SWAP | S2MM005_MSG_IRQ_DR_SWAP))
		s->swapped = true;

	if (s->swapped)
		s2mm005_sync_roles(s, pd_state);

	/*
	 * With no swap, a source that became a sink (an error recovery), or
	 * the other way round, is a new attach, as stock has it
	 */
	if (!s->swapped) {
		if (s->pwr_role == TYPEC_SOURCE && s2mm005_is_sink_state(pd_state)) {
			s2mm005_detach(s);
			s2mm005_attach(s, TYPEC_SINK);
		} else if (s->pwr_role == TYPEC_SINK &&
			   s2mm005_is_source_state(pd_state)) {
			s2mm005_detach(s);
			s2mm005_attach(s, TYPEC_SOURCE);
		}
	}

	opmode = s2mm005_opmode(s);
	if (opmode != s->opmode) {
		s->opmode = opmode;
		typec_set_pwr_opmode(s->port, opmode);
		if (opmode != TYPEC_PWR_MODE_PD)
			s2mm005_drop_contract(s);
		power_supply_changed(s->psy);
	}

	if (s->pwr_role == TYPEC_SINK)
		s2mm005_update_sink(s, pd_state, msg_irq);
	s2mm005_update_partner_pd(s);

	/* A swap asked for is done once a role changed, or the partner refused */
	if (s->swap_pending && (s->pwr_role != s->swap_pwr_role ||
				s->data_role != s->swap_data_role ||
				msg_irq & S2MM005_MSG_IRQ_REJECT)) {
		s->swap_pending = false;
		complete(&s->swap_done);
	}
}

static void s2mm005_discover_identity(struct s2mm005 *s)
{
	u32 msg[S2MM005_MSG_LEN / 4];
	unsigned int i, n;

	if (s2mm005_read_msg(s, S2MM005_REG_RX_DIS_ID, msg))
		return;

	s->partner_ident.id_header = msg[S2MM005_MSG_VDO];
	s->partner_ident.cert_stat = msg[S2MM005_MSG_VDO + 1];
	s->partner_ident.product = msg[S2MM005_MSG_VDO + 2];
	/* The product type's VDOs, as many as there are */
	n = S2MM005_MSG_VDM_HEADER + pd_header_cnt(msg[S2MM005_MSG_HEADER]);
	for (i = 0; i < ARRAY_SIZE(s->partner_ident.vdo); i++)
		s->partner_ident.vdo[i] = S2MM005_MSG_VDO + 3 + i < n ?
					  msg[S2MM005_MSG_VDO + 3 + i] : 0;
	if (s->partner) {
		typec_partner_set_pd_revision(s->partner, s2mm005_msg_rev(msg));
		typec_partner_set_identity(s->partner);
	}

	dev_dbg(s->dev, "partner %04x:%04x\n",
		PD_IDH_VID(s->partner_ident.id_header),
		PD_PRODUCT_PID(s->partner_ident.product));
}

static void s2mm005_discover_svids(struct s2mm005 *s)
{
	u32 msg[S2MM005_MSG_LEN / 4];
	unsigned int i, n, svids = 0;

	if (s2mm005_read_msg(s, S2MM005_REG_RX_DIS_SVID, msg))
		return;

	/* Two in each VDO, of which there is at least one */
	n = clamp_t(unsigned int, S2MM005_MSG_VDM_HEADER +
		    pd_header_cnt(msg[S2MM005_MSG_HEADER]),
		    S2MM005_MSG_VDO + 1, ARRAY_SIZE(msg));
	s->dp_svid = false;
	for (i = S2MM005_MSG_VDO; i < n; i++) {
		if (msg[i] >> 16 == USB_TYPEC_DP_SID ||
		    (msg[i] & 0xffff) == USB_TYPEC_DP_SID)
			s->dp_svid = true;
		/* A 0 ends them */
		svids += !!(msg[i] >> 16) + !!(msg[i] & 0xffff);
		dev_dbg(s->dev, "partner SVIDs %04x %04x\n", msg[i] >> 16,
			msg[i] & 0xffff);
	}

	if (s->partner)
		typec_partner_set_num_altmodes(s->partner, svids);
}

static void s2mm005_discover_modes(struct s2mm005 *s)
{
	u32 msg[S2MM005_MSG_LEN / 4];
	u32 vdo;
	int ret;

	if (s2mm005_read_msg(s, S2MM005_REG_RX_MODE, msg))
		return;

	if (PD_VDO_VID(msg[S2MM005_MSG_VDM_HEADER]) == USB_TYPEC_DP_SID &&
	    pd_header_cnt(msg[S2MM005_MSG_HEADER]) > 1) {
		vdo = msg[S2MM005_MSG_VDO];
		s->dp_vdo = vdo;
		/* As stock: an adapter may only say that it is a source */
		if (DP_CAP_CAPABILITY(vdo) & DP_CAP_UFP_D)
			s->dp_pins = DP_CAP_PIN_ASSIGN_UFP_D(vdo);
		else if (DP_CAP_CAPABILITY(vdo) & DP_CAP_DFP_D)
			s->dp_pins = DP_CAP_PIN_ASSIGN_DFP_D(vdo);
		dev_dbg(s->dev, "DisplayPort capabilities %#010x: pins %#04x\n",
			vdo, s->dp_pins);
		s2mm005_dp_changed(s);
	}

	/* As stock: the chip waits for this before it enters the mode */
	ret = s2mm005_cmd(s, S2MM005_CMD_MODE, S2MM005_MODE_DISCOVER_DONE);
	if (ret)
		dev_err(s->dev, "cannot end the discovery: %d\n", ret);
}

static void s2mm005_enter_mode(struct s2mm005 *s)
{
	u32 msg[S2MM005_MSG_LEN / 4];
	u32 header;

	if (s2mm005_read_msg(s, S2MM005_REG_RX_ENTER_MODE, msg))
		return;

	header = msg[S2MM005_MSG_VDM_HEADER];
	dev_dbg(s->dev, "Enter Mode %04x: %s\n", PD_VDO_VID(header),
		PD_VDO_CMDT(header) == CMDT_RSP_ACK ? "ACK" : "NAK");
}

/*
 * As stock: a preference for USB as well (multi-function) takes D, then B,
 * then F; else the four lane assignments first. Unlike stock, a partner with
 * that preference but none of those assignments gets one of the others.
 */
static int s2mm005_pick_pin(u8 pins, bool multi_function)
{
	static const u8 multi[] = {
		DP_PIN_ASSIGN_D, DP_PIN_ASSIGN_B, DP_PIN_ASSIGN_F,
	};
	static const u8 any[] = {
		DP_PIN_ASSIGN_C, DP_PIN_ASSIGN_E, DP_PIN_ASSIGN_A,
		DP_PIN_ASSIGN_D, DP_PIN_ASSIGN_B, DP_PIN_ASSIGN_F,
	};
	int i;

	for (i = 0; multi_function && i < ARRAY_SIZE(multi); i++)
		if (pins & BIT(multi[i]))
			return multi[i];
	for (i = 0; i < ARRAY_SIZE(any); i++)
		if (pins & BIT(any[i]))
			return any[i];
	return -1;
}

/* The partner's DisplayPort status, from a Status Update or an Attention */
static void s2mm005_dp_status(struct s2mm005 *s, u16 reg)
{
	u32 msg[S2MM005_MSG_LEN / 4];
	bool changed;
	u32 status;
	int pin, ret;

	if (s2mm005_read_msg(s, reg, msg))
		return;

	status = msg[S2MM005_MSG_VDO];
	dev_dbg(s->dev, "DisplayPort status %#010x\n", status);

	/*
	 * As stock: an Attention stands for a display, even from an adapter that
	 * doesn't say that it is connected
	 */
	if (s->dp_pin < 0 && !DP_STATUS_CONNECTION(status) &&
	    reg != S2MM005_REG_RX_ATTENTION)
		return;

	if (s->dp_pin < 0) {
		pin = s2mm005_pick_pin(s->dp_pins,
				       status & DP_STATUS_PREFER_MULTI_FUNC);
		if (pin < 0) {
			dev_err(s->dev, "no pin assignment to pick from %#04x\n",
				s->dp_pins);
			return;
		}

		ret = s2mm005_write(s, S2MM005_REG_CMD,
				    (u8[]){ S2MM005_CMD_MODE,
					    S2MM005_MODE_DP_PIN, BIT(pin) }, 3);
		if (ret) {
			dev_err(s->dev, "cannot select the pin assignment: %d\n",
				ret);
			return;
		}

		s->dp_pin = pin;
		dev_dbg(s->dev, "DisplayPort pin assignment %c\n", 'A' + pin);
	}

	/* The hot plug, once the lines are DisplayPort's */
	if (s->dp_configured) {
		changed = !!(status & DP_STATUS_HPD_STATE) != s->hpd;
		if (status & DP_STATUS_IRQ_HPD || changed)
			s2mm005_notify_hpd(s, status & DP_STATUS_HPD_STATE);
		if (changed)
			s2mm005_dp_changed(s);
	} else {
		s->hpd = status & DP_STATUS_HPD_STATE;
	}
}

static void s2mm005_dp_configure(struct s2mm005 *s)
{
	bool hpd = s->hpd;

	if (s->dp_pin < 0)
		return;

	dev_dbg(s->dev, "DisplayPort configured\n");

	s->dp_configured = true;
	s2mm005_set_mode(s, TYPEC_MODAL_STATE(s->dp_pin), true,
			 DP_STATUS_ENABLED | (hpd ? DP_STATUS_HPD_STATE : 0));

	if (hpd)
		s2mm005_notify_hpd(s, true);
	s2mm005_dp_changed(s);
}

static void s2mm005_exit_mode(struct s2mm005 *s)
{
	bool configured = s->dp_configured;

	dev_dbg(s->dev, "Exit Mode\n");

	s2mm005_dp_reset(s);
	if (configured)
		s2mm005_set_mode(s, TYPEC_STATE_USB, false, 0);
}

/* As stock, in the order of the exchange */
static void s2mm005_handle_vdm(struct s2mm005 *s, u32 vdm_irq)
{
	if (vdm_irq & S2MM005_VDM_IRQ_DISCOVER_ID)
		s2mm005_discover_identity(s);
	if (vdm_irq & S2MM005_VDM_IRQ_DISCOVER_SVIDS)
		s2mm005_discover_svids(s);
	if (vdm_irq & S2MM005_VDM_IRQ_DISCOVER_MODES)
		s2mm005_discover_modes(s);
	if (vdm_irq & S2MM005_VDM_IRQ_ENTER_MODE)
		s2mm005_enter_mode(s);
	if (s->dp_svid && vdm_irq & S2MM005_VDM_IRQ_DP_STATUS)
		s2mm005_dp_status(s, S2MM005_REG_RX_DP_STATUS);
	if (s->dp_svid && vdm_irq & S2MM005_VDM_IRQ_DP_CONFIGURE)
		s2mm005_dp_configure(s);
	if (s->dp_svid && vdm_irq & S2MM005_VDM_IRQ_ATTENTION)
		s2mm005_dp_status(s, S2MM005_REG_RX_ATTENTION);
	if (vdm_irq & S2MM005_VDM_IRQ_EXIT_MODE)
		s2mm005_exit_mode(s);
}

static void s2mm005_clear_irq(struct s2mm005 *s)
{
	int ret;

	ret = s2mm005_cmd(s, S2MM005_CMD_INT_CLEAR);
	if (ret)
		dev_err(s->dev, "cannot clear the interrupt: %d\n", ret);
}

/*
 * The chip looks for moisture while nothing is attached, and interrupts as it
 * comes and goes. Until the connector has dried, nothing is attached, as
 * stock has it, and the chip measures in low power mode.
 */
static void s2mm005_update_moisture(struct s2mm005 *s, u32 lp_state)
{
	bool wet = lp_state & S2MM005_LP_WATER || !(lp_state & S2MM005_LP_DRY);

	if (wet == s->wet)
		return;

	dev_info(s->dev, "%s (low power state %#010x)\n",
		 wet ? "moisture in the connector" : "the connector is dry",
		 lp_state);
	WRITE_ONCE(s->wet, wet);
	/* Userspace reads it again on the uevent */
	power_supply_changed(s->psy);
}

/*
 * Whether the cable takes more than 5 V. Unknown until the chip has checked
 * it for shorts, and for one that lacks its Rp, as stock has it. What the chip
 * says of SBU means nothing before that check.
 */
static void s2mm005_update_health(struct s2mm005 *s, u32 lp_state)
{
	bool checked = lp_state & S2MM005_LP_SBU_CHECKED;
	int health;

	if (s->wet || s->func_state & S2MM005_FUNC_VBUS_CC_SHORT ||
	    (checked && s->func_state & S2MM005_FUNC_VBUS_SBU_SHORT))
		health = POWER_SUPPLY_HEALTH_UNSPEC_FAILURE;
	else if (checked && FIELD_GET(S2MM005_FUNC_RP_LEVEL, s->func_state))
		health = POWER_SUPPLY_HEALTH_GOOD;
	else
		health = POWER_SUPPLY_HEALTH_UNKNOWN;

	if (health == s->health)
		return;

	if (health == POWER_SUPPLY_HEALTH_UNSPEC_FAILURE && !s->wet)
		dev_warn(s->dev, "the cable shorts VBUS to %s (function state %#010x, low power state %#010x)\n",
			 s->func_state & S2MM005_FUNC_VBUS_CC_SHORT ?
			 "CC" : "SBU", s->func_state, lp_state);
	WRITE_ONCE(s->health, health);
	power_supply_changed(s->psy);
}

static void s2mm005_update(struct s2mm005 *s)
{
	u32 status[S2MM005_STATUS_WORDS] = {};
	__le32 raw[S2MM005_STATUS_WORDS];
	bool have_status;
	__le32 func, lp;
	u32 lp_state;
	u8 pd_state;
	int ret, i;

	ret = s2mm005_read(s, S2MM005_REG_LP_STATE, &lp, sizeof(lp));
	if (ret) {
		dev_err(s->dev, "cannot read the low power state: %d\n", ret);
		return;
	}
	lp_state = le32_to_cpu(lp);

	ret = s2mm005_read(s, S2MM005_REG_FUNC_STATE, &func, sizeof(func));
	if (ret) {
		dev_err(s->dev, "cannot read the function state: %d\n", ret);
		return;
	}
	s->func_state = le32_to_cpu(func);
	pd_state = FIELD_GET(S2MM005_FUNC_PD_STATE, s->func_state);

	s2mm005_update_moisture(s, lp_state);
	s2mm005_update_health(s, lp_state);
	if (s->wet) {
		s2mm005_update_audio(s, false);
		if (s->attached && pd_state == S2MM005_PD_DETACHED)
			s2mm005_detach(s);
		s2mm005_clear_irq(s);
		if (lp_state & S2MM005_LP_WATER)
			s2mm005_set_lpm(s, S2MM005_LPM_WATER);
		return;
	}

	ret = s2mm005_read(s, S2MM005_REG_STATUS, raw, sizeof(raw));
	have_status = !ret;
	if (have_status) {
		for (i = 0; i < ARRAY_SIZE(raw); i++)
			status[i] = le32_to_cpu(raw[i]);
	} else {
		dev_err(s->dev, "cannot read the status: %d\n", ret);
	}

	s2mm005_clear_irq(s);

	dev_dbg(s->dev, "function state %#010x, low power state %#010x, interrupts %#010x %#010x, requests %#010x\n",
		s->func_state, lp_state, status[S2MM005_STATUS_MSG_IRQ],
		status[S2MM005_STATUS_VDM_IRQ], status[S2MM005_STATUS_AP_REQ]);

	/* The chip restarted: back to automatic low power mode, as stock */
	if (s->func_state & S2MM005_FUNC_RESET) {
		dev_dbg(s->dev, "the controller restarted\n");
		if (!(lp_state & S2MM005_LP_AUTO))
			s2mm005_set_lpm(s, S2MM005_LPM_AUTO);
		s2mm005_start_alt_mode(s);
	}

	s2mm005_update_audio(s, !s->attached &&
			     pd_state == S2MM005_PD_SRC_WAIT_NEW_CAP &&
			     (lp_state & (S2MM005_LP_AUDIO |
					  S2MM005_LP_CABLE_ONLY)) ==
			     S2MM005_LP_AUDIO);

	/* A cable with nothing at its other end: the chip can sleep, as stock */
	if (pd_state == S2MM005_PD_SRC_WAIT_NEW_CAP &&
	    lp_state & S2MM005_LP_CABLE_ONLY) {
		s2mm005_set_lpm(s, S2MM005_LPM_CABLE_ONLY);
		return;
	}

	s2mm005_update_port(s, status[S2MM005_STATUS_MSG_IRQ]);

	if (s->attached && status[S2MM005_STATUS_VDM_IRQ])
		s2mm005_handle_vdm(s, status[S2MM005_STATUS_VDM_IRQ]);

	/* The chip forgot the alternate mode: ask again, as stock does */
	if (have_status &&
	    (!(status[S2MM005_STATUS_AP_REQ] & S2MM005_AP_REQ_ALT_MODE) ||
	     !(status[S2MM005_STATUS_AP_REQ] & S2MM005_AP_REQ_DPM_START)))
		s2mm005_start_alt_mode(s);
}

static irqreturn_t s2mm005_irq(int irq, void *data)
{
	struct s2mm005 *s = data;

	pm_wakeup_event(s->dev, 1000);

	guard(mutex)(&s->lock);
	s2mm005_update(s);

	return IRQ_HANDLED;
}

static int s2mm005_swap(struct s2mm005 *s, u8 mode)
{
	const u8 cmd[] = { S2MM005_CMD_MODE, mode };
	bool swapped;
	int ret;

	scoped_guard(mutex, &s->lock) {
		if (!s->attached || s->swap_pending)
			return -EBUSY;
		/* Only USB PD has the messages */
		if (s->opmode != TYPEC_PWR_MODE_PD)
			return -EOPNOTSUPP;

		reinit_completion(&s->swap_done);
		s->swap_pending = true;
		s->swap_pwr_role = s->pwr_role;
		s->swap_data_role = s->data_role;
		/* The roles are the chip's from now */
		swapped = s->swapped;
		s->swapped = true;
		ret = s2mm005_write(s, S2MM005_REG_CMD, cmd, sizeof(cmd));
		if (ret) {
			s->swap_pending = false;
			s->swapped = swapped;
			return ret;
		}
	}

	wait_for_completion_timeout(&s->swap_done,
				    msecs_to_jiffies(S2MM005_SWAP_TIMEOUT_MS));

	guard(mutex)(&s->lock);
	/* No swap after all, or a detach, which forgot the ones before */
	if (s->pwr_role == s->swap_pwr_role && s->data_role == s->swap_data_role)
		s->swapped = s->swapped && swapped;
	if (s->swap_pending) {
		s->swap_pending = false;
		return -ETIMEDOUT;
	}
	return 0;
}

static int s2mm005_dr_set(struct typec_port *port, enum typec_data_role role)
{
	struct s2mm005 *s = typec_get_drvdata(port);
	int ret;

	if (role == s->data_role)
		return 0;

	ret = s2mm005_swap(s, S2MM005_MODE_DR_SWAP);
	if (ret)
		return ret;

	return s->data_role == role ? 0 : -EIO;
}

static int s2mm005_pr_set(struct typec_port *port, enum typec_role role)
{
	struct s2mm005 *s = typec_get_drvdata(port);
	int ret;

	if (role == s->pwr_role)
		return 0;

	ret = s2mm005_swap(s, S2MM005_MODE_PR_SWAP);
	if (ret)
		return ret;

	return s->pwr_role == role ? 0 : -EIO;
}

/*
 * As stock: a fixed role is a detach, then a second of the role; a dual
 * role port toggles again
 */
static int s2mm005_port_type_set(struct typec_port *port,
				 enum typec_port_type type)
{
	struct s2mm005 *s = typec_get_drvdata(port);
	const u8 cmd[] = {
		S2MM005_CMD_MODE,
		type == TYPEC_PORT_SRC ? S2MM005_MODE_SOURCE : S2MM005_MODE_SINK,
	};
	int ret;

	scoped_guard(mutex, &s->lock) {
		s2mm005_wake(s);
		if (type == TYPEC_PORT_DRP)
			return s2mm005_cmd(s, S2MM005_CMD_REG_WRITE, 0x01, 0x00,
					   0x50, 0x03);

		ret = s2mm005_cmd(s, S2MM005_CMD_MODE, S2MM005_MODE_DETACH);
		if (ret)
			return ret;
	}

	msleep(S2MM005_PORT_TYPE_DETACH_MS);

	guard(mutex)(&s->lock);
	return s2mm005_write(s, S2MM005_REG_CMD, cmd, sizeof(cmd));
}

static const struct typec_operations s2mm005_typec_ops = {
	.dr_set = s2mm005_dr_set,
	.pr_set = s2mm005_pr_set,
	.port_type_set = s2mm005_port_type_set,
};

/*
 * The port as a power supply: online while a sink, at the source's Rp
 * current, or the contract's voltage and current; good if the cable takes
 * more than 5 V
 */
static int s2mm005_psy_get_property(struct power_supply *psy,
				    enum power_supply_property psp,
				    union power_supply_propval *val)
{
	struct s2mm005 *s = power_supply_get_drvdata(psy);
	/*
	 * Without the lock: the supplied (the USB switch) asks from the
	 * role switch's callback, which the interrupt calls with it held
	 */
	bool sink = READ_ONCE(s->attached) &&
		    READ_ONCE(s->pwr_role) == TYPEC_SINK;
	enum typec_pwr_opmode opmode = READ_ONCE(s->opmode);
	unsigned int pd_mv = READ_ONCE(s->pd_mv);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = sink;
		break;
	case POWER_SUPPLY_PROP_USB_TYPE:
		val->intval = opmode == TYPEC_PWR_MODE_PD ?
			      POWER_SUPPLY_USB_TYPE_PD :
			      POWER_SUPPLY_USB_TYPE_C;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
		if (!sink)
			val->intval = 0;
		else if (opmode == TYPEC_PWR_MODE_PD && pd_mv)
			val->intval = READ_ONCE(s->pd_ma) * 1000;
		else if (opmode == TYPEC_PWR_MODE_3_0A)
			val->intval = 3000000;
		else if (opmode == TYPEC_PWR_MODE_1_5A)
			val->intval = 1500000;
		else
			val->intval = 500000;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		if (!sink)
			val->intval = 0;
		else if (opmode == TYPEC_PWR_MODE_PD && pd_mv)
			val->intval = pd_mv * 1000;
		else
			val->intval = 5000000;
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		val->intval = READ_ONCE(s->health);
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static const enum power_supply_property s2mm005_psy_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_HEALTH,
};

static ssize_t moisture_detected_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	struct s2mm005 *s = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(s->wet));
}
static DEVICE_ATTR_RO(moisture_detected);

static ssize_t usb_data_enabled_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct s2mm005 *s = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", !READ_ONCE(s->data_off));
}

/*
 * Off, the SuperSpeed lines are safe, for USB and for DisplayPort, whatever
 * is attached; the display is unplugged as on a detach. Charging goes on.
 */
static ssize_t usb_data_enabled_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct s2mm005 *s = dev_get_drvdata(dev);
	bool enable, hpd;
	int ret;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;

	guard(mutex)(&s->lock);

	if (enable == !s->data_off)
		return count;

	hpd = s->dp_configured && s->hpd;
	if (enable) {
		WRITE_ONCE(s->data_off, false);
		s2mm005_apply_mode(s);
		if (hpd)
			s2mm005_notify_hpd(s, true);
	} else {
		if (hpd)
			s2mm005_notify_hpd(s, false);
		/* The partner's, for when data is back */
		s->hpd = hpd;
		WRITE_ONCE(s->data_off, true);
		s2mm005_apply_mode(s);
	}

	return count;
}
static DEVICE_ATTR_RW(usb_data_enabled);

static struct attribute *s2mm005_attrs[] = {
	&dev_attr_moisture_detected.attr,
	&dev_attr_usb_data_enabled.attr,
	NULL
};

static const struct attribute_group s2mm005_group = {
	.attrs = s2mm005_attrs,
};

/*
 * The DisplayPort alternate mode, with the typec_displayport driver's
 * attributes. That driver itself would send the mode's messages, which this
 * chip does.
 */
static ssize_t vdo_show(struct device *dev, struct device_attribute *attr,
			char *buf)
{
	struct s2mm005 *s = dev_get_drvdata(dev);

	guard(mutex)(&s->lock);
	return sysfs_emit(buf, "0x%08x\n", s->dp_vdo);
}
static DEVICE_ATTR_RO(vdo);

static ssize_t pin_assignment_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct s2mm005 *s = dev_get_drvdata(dev);
	const char *sep = "";
	ssize_t len = 0;
	int i;

	guard(mutex)(&s->lock);
	for (i = DP_PIN_ASSIGN_A; i <= DP_PIN_ASSIGN_F; i++) {
		if (!(s->dp_pins & BIT(i)))
			continue;
		len += sysfs_emit_at(buf, len,
				     s->dp_configured && i == s->dp_pin ?
				     "%s[%c]" : "%s%c", sep, 'A' + i);
		sep = " ";
	}

	return len + sysfs_emit_at(buf, len, "\n");
}
static DEVICE_ATTR_RO(pin_assignment);

static ssize_t hpd_show(struct device *dev, struct device_attribute *attr,
			char *buf)
{
	struct s2mm005 *s = dev_get_drvdata(dev);

	guard(mutex)(&s->lock);
	return sysfs_emit(buf, "%d\n", s->dp_configured && s->hpd);
}
static DEVICE_ATTR_RO(hpd);

static struct attribute *s2mm005_dp_attrs[] = {
	&dev_attr_vdo.attr,
	&dev_attr_pin_assignment.attr,
	&dev_attr_hpd.attr,
	NULL
};

static const struct attribute_group s2mm005_dp_group = {
	.name = "displayport",
	.attrs = s2mm005_dp_attrs,
};

static const struct attribute_group *s2mm005_groups[] = {
	&s2mm005_group,
	&s2mm005_dp_group,
	NULL
};

static const struct power_supply_desc s2mm005_psy_desc = {
	.name = "s2mm005-typec",
	.type = POWER_SUPPLY_TYPE_USB,
	.usb_types = BIT(POWER_SUPPLY_USB_TYPE_C) |
		     BIT(POWER_SUPPLY_USB_TYPE_PD),
	.properties = s2mm005_psy_props,
	.num_properties = ARRAY_SIZE(s2mm005_psy_props),
	.get_property = s2mm005_psy_get_property,
};

static void s2mm005_put_fwnode(void *data)
{
	fwnode_handle_put(data);
}

static void s2mm005_put_role_switch(void *data)
{
	usb_role_switch_put(data);
}

static void s2mm005_put_retimer(void *data)
{
	typec_retimer_put(data);
}

static void s2mm005_put_mux(void *data)
{
	typec_mux_put(data);
}

static void s2mm005_unregister_port(void *data)
{
	typec_unregister_port(data);
}

static void s2mm005_remove_sink_pd(void *data)
{
	struct s2mm005 *s = data;

	typec_port_set_usb_power_delivery(s->port, NULL);
	usb_power_delivery_unregister_capabilities(s->sink_caps);
	usb_power_delivery_unregister(s->pd);
}

/* The sink capabilities, as the chip has them now, in the class */
static int s2mm005_add_sink_pd(struct s2mm005 *s)
{
	struct usb_power_delivery_desc desc = { .revision = 0x300 };
	u32 msg[S2MM005_MSG_LEN / 4], pdos[PDO_MAX_OBJECTS];
	struct usb_power_delivery_capabilities *caps;
	struct usb_power_delivery *pd;
	int ret;

	ret = s2mm005_read_msg(s, S2MM005_REG_TX_SINK_CAPS, msg);
	if (ret)
		return ret;
	if (!s2mm005_msg_pdos(msg, pdos))
		return -ENODATA;

	pd = usb_power_delivery_register(s->dev, &desc);
	caps = s2mm005_register_caps(pd, TYPEC_SINK, pdos);
	if (IS_ERR(caps))
		return PTR_ERR(caps);
	s->pd = pd;
	s->sink_caps = caps;

	ret = typec_port_set_usb_power_delivery(s->port, pd);
	if (ret) {
		s2mm005_remove_sink_pd(s);
		return ret;
	}

	return devm_add_action_or_reset(s->dev, s2mm005_remove_sink_pd, s);
}

/* Back to the boot state: the port as on a detach, with VBUS off */
static void s2mm005_stop(void *data)
{
	struct s2mm005 *s = data;

	disable_irq(s->client->irq);

	guard(mutex)(&s->lock);
	s2mm005_update_audio(s, false);
	if (s->attached)
		s2mm005_detach(s);
}

static int s2mm005_get_switches(struct s2mm005 *s,
				struct fwnode_handle *connector)
{
	struct device *dev = s->dev;
	int ret;

	s->role_sw = fwnode_usb_role_switch_get(connector);
	if (IS_ERR(s->role_sw))
		return dev_err_probe(dev, PTR_ERR(s->role_sw),
				     "cannot get the USB role switch\n");
	ret = devm_add_action_or_reset(dev, s2mm005_put_role_switch,
				       s->role_sw);
	if (ret)
		return ret;

	s->retimer = fwnode_typec_retimer_get(connector);
	if (IS_ERR(s->retimer))
		return dev_err_probe(dev, PTR_ERR(s->retimer),
				     "cannot get the redriver\n");
	ret = devm_add_action_or_reset(dev, s2mm005_put_retimer, s->retimer);
	if (ret)
		return ret;

	s->mux = fwnode_typec_mux_get(connector);
	if (IS_ERR(s->mux))
		return dev_err_probe(dev, PTR_ERR(s->mux),
				     "cannot get the mode switch\n");
	return devm_add_action_or_reset(dev, s2mm005_put_mux, s->mux);
}

static int s2mm005_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {};
	struct typec_capability cap = {};
	struct device *dev = &client->dev;
	struct fwnode_handle *connector;
	u8 hw[4], sw[4];
	struct s2mm005 *s;
	int ret;

	if (!client->irq)
		return dev_err_probe(dev, -EINVAL, "no interrupt\n");

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;

	s->dev = dev;
	s->client = client;
	s->pwr_role = TYPEC_SINK;
	s->data_role = TYPEC_DEVICE;
	s->opmode = TYPEC_PWR_MODE_USB;
	s->dp_pin = -1;
	s->mode = TYPEC_STATE_SAFE;
	s->dp_alt.svid = USB_TYPEC_DP_SID;
	s->dp_alt.mode = USB_TYPEC_DP_MODE;
	init_completion(&s->swap_done);
	ret = devm_mutex_init(dev, &s->lock);
	if (ret)
		return ret;
	i2c_set_clientdata(client, s);

	s2mm005_wake(s);
	ret = s2mm005_read(s, S2MM005_REG_HW_VERSION, hw, sizeof(hw));
	if (!ret)
		ret = s2mm005_read(s, S2MM005_REG_SW_VERSION, sw, sizeof(sw));
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the versions\n");
	dev_info(dev, "hardware %02x.%02x.%02x, firmware %02x.%02x.%02x, boot %02x\n",
		 hw[2], hw[1], hw[0], sw[2], sw[1], sw[0], sw[3]);

	s->orientation = devm_gpiod_get_optional(dev, "orientation", GPIOD_IN);
	if (IS_ERR(s->orientation))
		return dev_err_probe(dev, PTR_ERR(s->orientation),
				     "cannot get the orientation GPIO\n");

	s->vbus = devm_regulator_get_optional(dev, "vbus");
	if (IS_ERR(s->vbus)) {
		ret = PTR_ERR(s->vbus);
		if (ret != -ENODEV)
			return dev_err_probe(dev, ret, "cannot get VBUS\n");
		s->vbus = NULL;
	}

	connector = device_get_named_child_node(dev, "connector");
	if (!connector)
		return dev_err_probe(dev, -ENODEV, "no connector\n");
	ret = devm_add_action_or_reset(dev, s2mm005_put_fwnode, connector);
	if (ret)
		return ret;

	ret = s2mm005_get_switches(s, connector);
	if (ret)
		return ret;

	if (IS_ENABLED(CONFIG_DRM_AUX_HPD_BRIDGE) && is_of_node(connector)) {
		s->hpd_bridge = devm_drm_dp_hpd_bridge_alloc(dev,
							     to_of_node(connector));
		if (IS_ERR(s->hpd_bridge))
			return dev_err_probe(dev, PTR_ERR(s->hpd_bridge),
					     "cannot set up the hot plug\n");
	}

	cap.type = TYPEC_PORT_DRP;
	cap.data = TYPEC_PORT_DRD;
	cap.revision = USB_TYPEC_REV_1_2;
	cap.pd_revision = 0x300;
	cap.prefer_role = TYPEC_NO_PREFERRED_ROLE;
	cap.orientation_aware = true;
	cap.fwnode = connector;
	cap.driver_data = s;
	cap.ops = &s2mm005_typec_ops;

	ret = typec_get_fw_cap(&cap, connector);
	if (ret)
		return dev_err_probe(dev, ret, "cannot read the connector\n");

	s->port = typec_register_port(dev, &cap);
	if (IS_ERR(s->port))
		return dev_err_probe(dev, PTR_ERR(s->port),
				     "cannot register the port\n");
	ret = devm_add_action_or_reset(dev, s2mm005_unregister_port, s->port);
	if (ret)
		return ret;

	psy_cfg.drv_data = s;
	psy_cfg.fwnode = dev_fwnode(dev);
	s->psy = devm_power_supply_register(dev, &s2mm005_psy_desc, &psy_cfg);
	if (IS_ERR(s->psy))
		return dev_err_probe(dev, PTR_ERR(s->psy),
				     "cannot register the power supply\n");

	if (s->hpd_bridge) {
		ret = devm_drm_dp_hpd_bridge_add(dev, s->hpd_bridge);
		if (ret)
			return dev_err_probe(dev, ret,
					     "cannot add the hot plug bridge\n");
	}

	ret = devm_device_init_wakeup(dev);
	if (ret)
		return ret;

	/* Once nothing can defer the probe any more */
	s2mm005_set_sink_caps(s);
	ret = s2mm005_add_sink_pd(s);
	if (ret)
		dev_warn(dev, "cannot show the sink capabilities: %d\n", ret);

	/* As stock: low power mode while detached, and the alternate mode */
	s2mm005_set_lpm(s, S2MM005_LPM_AUTO);
	s2mm005_start_alt_mode(s);

	ret = devm_request_threaded_irq(dev, client->irq, NULL, s2mm005_irq,
					IRQF_ONESHOT, dev_name(dev), s);
	if (ret)
		return dev_err_probe(dev, ret, "cannot request the interrupt\n");

	ret = devm_add_action_or_reset(dev, s2mm005_stop, s);
	if (ret)
		return ret;

	/* What happened before the interrupt was there */
	scoped_guard(mutex, &s->lock)
		s2mm005_update(s);

	return 0;
}

/* As stock: the controller restarts, to detect the port afresh at boot */
static void s2mm005_shutdown(struct i2c_client *client)
{
	struct s2mm005 *s = i2c_get_clientdata(client);

	disable_irq(client->irq);

	guard(mutex)(&s->lock);
	s2mm005_set_vbus(s, false);
	s2mm005_wake(s);
	if (FIELD_GET(S2MM005_FUNC_PD_STATE, s->func_state)) {
		s2mm005_set_lpm(s, S2MM005_LPM_OFF_ATTACHED);
		msleep(110);
		s2mm005_wake(s);
	}
	s2mm005_cmd(s, S2MM005_CMD_REG_WRITE, 0x01, 0x1c, 0x10, 0x01);
	msleep(100);
}

static int s2mm005_suspend(struct device *dev)
{
	struct s2mm005 *s = dev_get_drvdata(dev);

	if (device_may_wakeup(dev))
		enable_irq_wake(s->client->irq);
	disable_irq(s->client->irq);

	return 0;
}

static int s2mm005_resume(struct device *dev)
{
	struct s2mm005 *s = dev_get_drvdata(dev);

	enable_irq(s->client->irq);
	if (device_may_wakeup(dev))
		disable_irq_wake(s->client->irq);

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(s2mm005_pm_ops, s2mm005_suspend,
				s2mm005_resume);

static const struct of_device_id s2mm005_of_match[] = {
	{ .compatible = "samsung,s2mm005" },
	{ }
};
MODULE_DEVICE_TABLE(of, s2mm005_of_match);

static const struct i2c_device_id s2mm005_id[] = {
	{ "s2mm005" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, s2mm005_id);

static struct i2c_driver s2mm005_driver = {
	.driver = {
		.name = "s2mm005",
		.of_match_table = s2mm005_of_match,
		.dev_groups = s2mm005_groups,
		.pm = pm_sleep_ptr(&s2mm005_pm_ops),
	},
	.probe = s2mm005_probe,
	.shutdown = s2mm005_shutdown,
	.id_table = s2mm005_id,
};
module_i2c_driver(s2mm005_driver);

MODULE_DESCRIPTION("Samsung S2MM005 USB Type-C and PD controller driver");
MODULE_LICENSE("GPL");
