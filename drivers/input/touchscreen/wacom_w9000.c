// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Wacom W9000-series penabled I2C touchscreen driver
 *
 * Copyright (c) 2026 Hendrik Noack <hendrik-noack@gmx.de>
 *
 * Partially based on vendor driver:
 *	Copyright (C) 2012, Samsung Electronics Co. Ltd.
 */

#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/extcon.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/lockdep.h>
#include <linux/minmax.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/regulator/consumer.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#include <drm/drm_panel.h>

/* Some chips have flaky firmware that requires many retries before responding. */
#define CMD_QUERY_RETRIES	8

/* Message length */
#define CMD_QUERY_POS_MAX	16
#define CMD_QUERY_NUM_MAX	15
#define MSG_COORD_NUM_MAX	17

/* Commands */
#define CMD_QUERY		0x2a
#define CMD_SURVEY_SCREEN	0x2b	/* watch for gestures of the pen as well */
#define CMD_SURVEY_EXIT		0x2d	/* scan for the pen on the screen */
#define CMD_SCAN_STOP		0x30
#define CMD_SCAN_START		0x31	/* 133 times a second, the default */
#define CMD_SURVEY_SLOT		0x3b	/* sense the pen in its slot only */
#define CMD_COVER_OFF		0x80
#define CMD_COVER_ON		0x81	/* compensate for the keyboard cover */
#define CMD_CHARGE_OFF		0xe8	/* the pen in its slot */
#define CMD_CHARGE_ON		0xe9	/* the default */
#define CMD_CHARGE_RESET	0xea	/* the pen's radio, then charge for a minute */
#define CMD_CHARGE_START	0xeb	/* have the pen take the charge, for a minute */
#define CMD_CHARGE_KEEP_OFF	0xed
#define CMD_CHARGE_QUERY	0xee
#define CMD_CHARGE_FULL		0xf3	/* go on until the pen is full */

/* The controller takes this long to go into the survey mode */
#define SURVEY_DELAY_MS		300

/* The controller takes this long to stop scanning */
#define SCAN_STOP_DELAY_MS	50

/* The pen settles in its slot, before its charger is started */
#define CHARGE_INSERTED_DELAY_MS 1000

/* The charger needs this long between two commands */
#define CHARGE_DELAY_MS		600

/* The pen's radio is reset, and starts again */
#define CHARGE_RESET_DELAY_MS	5000

/* The pen is searched this often, not charged and then charged each time */
#define CHARGE_SEARCHES		20
#define CHARGE_SEARCH_OFF_MS	1500
#define CHARGE_SEARCH_ON_MS	800

/* How long to leave the controller without power to reset it */
#define RESET_OFF_MS		100

/* Message types, where messages have one */
#define MSG_TYPE_MASK		GENMASK(3, 0)
#define MSG_TYPE_COORD		1
#define MSG_TYPE_GESTURE	3
#define MSG_TYPE_NOTICE		13
#define MSG_TYPE_REPLY		14

/* A gesture's message, sent in the survey mode with gestures */
#define MSG_GESTURE_BUTTON	BIT(5)		/* byte 0: with the side button */
#define MSG_GESTURE_ID_MASK	GENMASK(3, 0)	/* byte 6 */
#define MSG_GESTURE_HOVER	2
#define MSG_GESTURE_DOUBLE_TAP	4

/* Notices, by byte 1 */
#define MSG_NOTICE_ERROR	0
#define MSG_NOTICE_CHARGE	4
/* An error, bytes 4 and 5: the controller stopped charging the pen */
#define MSG_ERROR_CHARGE_OFF	0x1011

/* Replies, by byte 1 */
#define MSG_REPLY_CHARGE	6

/* The charger's state, in its notice and its reply */
#define MSG_CHARGE_STATE_MASK	GENMASK(3, 0)	/* byte 2 */
#define MSG_CHARGE_FAILED	(BIT(6) | BIT(4)) /* byte 4, as Samsung's driver has it */
#define MSG_CHARGE_NUM		16

#define CHARGE_QUERY_RETRIES	5

/* The pressure in messages that have a type: the bits above it aren't part of it */
#define MSG_TYPED_PRESSURE_MASK	GENMASK(11, 0)

/*
 * @cmd_query_pos: where the answer to a query starts. If not 0, it follows the
 *		   coordinates in what the controller sends, without a command.
 * @msg_typed: messages say what they are in their first byte's lower half
 * @has_tilt: the query has the tilt's range, and messages have the tilt
 * @has_survey: has survey modes, in which it only senses the pen in its slot,
 *		or also watches for a few gestures of the pen on the screen
 * @has_charger: charges the pen in its slot, for its button's Bluetooth radio
 * @has_cover: can compensate for the metal and the magnets of a keyboard cover
 */
struct wacom_w9000_variant {
	const u8 cmd_query_pos;
	const u8 cmd_query_num;
	const u8 msg_coord_num;
	const bool msg_typed;
	const bool has_tilt;
	const bool has_survey;
	const bool has_charger;
	const bool has_cover;
	const char *name;
};

/*
 * What Samsung's software sends the charger. A pen that is only put into its
 * slot doesn't charge, or at most for a minute: its charge has to be started,
 * and told to go on. Reset, the pen forgets the host it was paired with. It can
 * then be found over Bluetooth as its charge starts, so Samsung's software
 * starts and stops that until it has found the pen.
 */
static const struct {
	u8 command;
	unsigned int delay_ms;
} wacom_w9000_charge_steps[] = {
#define CHARGE_STEP_RESET	0
	{ CMD_CHARGE_KEEP_OFF, CHARGE_DELAY_MS },
	{ CMD_CHARGE_START, CHARGE_DELAY_MS + 100 },
	{ CMD_CHARGE_RESET, CHARGE_RESET_DELAY_MS },
#define CHARGE_STEP_SEARCH	3
	{ CMD_CHARGE_KEEP_OFF, CHARGE_SEARCH_OFF_MS },
	{ CMD_CHARGE_START, CHARGE_SEARCH_ON_MS },
#define CHARGE_STEP_START	5
	{ CMD_CHARGE_KEEP_OFF, CHARGE_DELAY_MS },
#define CHARGE_STEP_FOUND	6
	{ CMD_CHARGE_START, CHARGE_DELAY_MS },
	{ CMD_CHARGE_FULL, CHARGE_DELAY_MS },
};

#define CHARGE_STEPS_DONE	ARRAY_SIZE(wacom_w9000_charge_steps)

enum wacom_w9000_mode {
	WACOM_W9000_OFF,
	/* Powered, sensing the pen in its slot only */
	WACOM_W9000_SURVEY,
	/* The same, and watching for the pen's gestures on the dark screen */
	WACOM_W9000_SURVEY_GESTURES,
	/* Scanning for the pen on the screen */
	WACOM_W9000_SCAN,
};

struct wacom_w9000_data {
	struct i2c_client *client;
	struct input_dev *input_dev;
	const struct wacom_w9000_variant *variant;
	u16 fw_version;

	struct touchscreen_properties prop;
	u16 max_pressure;
	u8 max_tilt_x;
	u8 max_tilt_y;

	struct regulator *regulator;

	struct gpio_desc *flash_mode_gpio;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *pen_inserted_gpio;

	unsigned int irq;
	unsigned int pen_inserted_irq;

	bool pen_proximity;

	struct drm_panel_follower panel_follower;
	struct work_struct update_work;

	/* Says whether there is a keyboard cover, or NULL */
	struct extcon_dev *edev;
	struct notifier_block edev_nb;
	/* The controller was told that there is one */
	bool cover;

	/* The pen's charger, or NULL */
	struct power_supply *charger;
	/* The pen isn't to be charged */
	bool charge_inhibit;
	/* The controller doesn't charge it: it was told so, or stopped */
	bool charge_off;
	/* The pen was put into its slot, or the controller started */
	bool charge_restart;
	/* The charger was sent a command, and userspace not told of it yet */
	bool charge_busy;
	/* The next of wacom_w9000_charge_steps */
	unsigned int charge_step;
	/* How often the pen is still to be searched */
	unsigned int charge_searches;
	/* When the charger takes its next command, in jiffies */
	unsigned long charge_time;
	struct delayed_work charge_work;

	/* The panel is on, or not followed */
	bool panel_on;
	enum wacom_w9000_mode mode;
	/* When the controller is in the survey mode it was sent to, in jiffies */
	unsigned long survey_time;
	/* The controller stopped answering */
	bool reset_pending;
	/* Left as it is, whatever the panel and the input device do */
	bool suspended;
	/* The pen-inserted interrupt was armed to wake the system */
	bool pen_inserted_wake;
};

static int wacom_w9000_recv(struct i2c_client *client, u8 len, u8 *data)
{
	int res;

	res = i2c_master_recv(client, data, len);
	if (res != len)
		return res < 0 ? res : -EIO;

	return 0;
}

static int wacom_w9000_read(struct i2c_client *client, u8 command, u8 len, u8 *data)
{
	int error, res;
	struct i2c_msg msg[] = {
		{
			.addr = client->addr,
			.flags = 0,
			.buf = &command,
			.len = sizeof(command),
		}, {
			.addr = client->addr,
			.flags = I2C_M_RD,
			.buf = data,
			.len = len,
		}
	};

	res = i2c_transfer(client->adapter, msg, ARRAY_SIZE(msg));
	if (res != ARRAY_SIZE(msg)) {
		error = res < 0 ? res : -EIO;
		dev_err(&client->dev, "%s: i2c transfer failed: %d (%d)\n",
			__func__, error, res);
		return error;
	}

	return 0;
}

static int wacom_w9000_query(struct wacom_w9000_data *wacom_data)
{
	const struct wacom_w9000_variant *variant = wacom_data->variant;
	struct i2c_client *client = wacom_data->client;
	struct device *dev = &wacom_data->client->dev;
	u8 buf[CMD_QUERY_POS_MAX + CMD_QUERY_NUM_MAX];
	u8 *data = buf + variant->cmd_query_pos;
	int retry;
	int error;

	for (retry = 0; retry < CMD_QUERY_RETRIES; retry++) {
		if (variant->cmd_query_pos)
			error = wacom_w9000_recv(client,
						 variant->cmd_query_pos +
						 variant->cmd_query_num, buf);
		else
			error = wacom_w9000_read(client, CMD_QUERY,
						 variant->cmd_query_num, data);
		if (!error && data[0] == 0x0f)
			break;
	}

	if (error)
		return error;

	if (data[0] != 0x0f)
		return -EIO;

	dev_dbg(dev, "query: %*ph, %d\n", variant->cmd_query_num, data, retry);

	wacom_data->prop.max_x = get_unaligned_be16(&data[1]);
	wacom_data->prop.max_y = get_unaligned_be16(&data[3]);
	wacom_data->max_pressure = get_unaligned_be16(&data[5]);
	wacom_data->fw_version = get_unaligned_be16(&data[7]);
	if (variant->has_tilt) {
		wacom_data->max_tilt_x = data[11];
		wacom_data->max_tilt_y = data[12];
	}

	dev_dbg(dev, "max_x:%d, max_y:%d, max_pressure:%d, fw:%#x\n",
		wacom_data->prop.max_x, wacom_data->prop.max_y,
		wacom_data->max_pressure, wacom_data->fw_version);

	return 0;
}

static void wacom_w9000_release_pen(struct wacom_w9000_data *wacom_data)
{
	if (!wacom_data->pen_proximity)
		return;

	input_report_abs(wacom_data->input_dev, ABS_PRESSURE, 0);

	if (wacom_data->variant->msg_coord_num > 7)
		input_report_abs(wacom_data->input_dev, ABS_DISTANCE, 255);

	input_report_key(wacom_data->input_dev, BTN_STYLUS, 0);
	input_report_key(wacom_data->input_dev, BTN_TOUCH, 0);
	input_report_key(wacom_data->input_dev, BTN_TOOL_PEN, 0);
	input_report_key(wacom_data->input_dev, BTN_TOOL_RUBBER, 0);
	input_sync(wacom_data->input_dev);

	wacom_data->pen_proximity = false;
}

static void wacom_w9000_report_pen_inserted(struct wacom_w9000_data *wacom_data)
{
	int inserted = gpiod_get_value_cansleep(wacom_data->pen_inserted_gpio);

	if (inserted < 0) {
		dev_err_ratelimited(&wacom_data->client->dev,
				    "Failed to read the pen-inserted gpio: %d\n", inserted);
		return;
	}

	if (wacom_data->charger &&
	    !!test_bit(SW_PEN_INSERTED, wacom_data->input_dev->sw) != !!inserted) {
		if (inserted)
			WRITE_ONCE(wacom_data->charge_restart, true);
		power_supply_changed(wacom_data->charger);
	}

	input_report_switch(wacom_data->input_dev, SW_PEN_INSERTED, inserted);
	input_sync(wacom_data->input_dev);

	/* The pen is charged in its slot, and makes no gestures there */
	schedule_work(&wacom_data->update_work);
}

static void wacom_w9000_enable_irqs(struct wacom_w9000_data *wacom_data)
{
	enable_irq(wacom_data->irq);
	if (wacom_data->pen_inserted_gpio) {
		enable_irq(wacom_data->pen_inserted_irq);
		/* It may have changed meanwhile */
		wacom_w9000_report_pen_inserted(wacom_data);
	}
}

static void wacom_w9000_disable_irqs(struct wacom_w9000_data *wacom_data)
{
	disable_irq(wacom_data->irq);
	if (wacom_data->pen_inserted_gpio)
		disable_irq(wacom_data->pen_inserted_irq);
}

/* Once powered, the controller scans */
static int wacom_w9000_power_on(struct wacom_w9000_data *wacom_data)
{
	int error;

	lockdep_assert_held(&wacom_data->input_dev->mutex);

	error = regulator_enable(wacom_data->regulator);
	if (error) {
		dev_err(&wacom_data->client->dev, "Failed to enable regulators: %d\n", error);
		return error;
	}

	msleep(200);

	gpiod_set_value_cansleep(wacom_data->reset_gpio, 0);
	wacom_data->mode = WACOM_W9000_SCAN;
	wacom_data->cover = false;
	WRITE_ONCE(wacom_data->charge_off, false);
	WRITE_ONCE(wacom_data->charge_restart, true);
	wacom_w9000_enable_irqs(wacom_data);

	return 0;
}

static void wacom_w9000_power_off(struct wacom_w9000_data *wacom_data)
{
	lockdep_assert_held(&wacom_data->input_dev->mutex);

	wacom_w9000_disable_irqs(wacom_data);
	gpiod_set_value_cansleep(wacom_data->reset_gpio, 1);
	regulator_disable(wacom_data->regulator);
	wacom_data->mode = WACOM_W9000_OFF;

	wacom_w9000_release_pen(wacom_data);
}

static bool wacom_w9000_is_survey(enum wacom_w9000_mode mode)
{
	return mode == WACOM_W9000_SURVEY || mode == WACOM_W9000_SURVEY_GESTURES;
}

/* The controller takes no command while it goes into a survey mode */
static void wacom_w9000_wait_survey(struct wacom_w9000_data *wacom_data)
{
	unsigned long now = jiffies;

	if (wacom_w9000_is_survey(wacom_data->mode) &&
	    time_before(now, wacom_data->survey_time))
		msleep(jiffies_to_msecs(wacom_data->survey_time - now));
}

/* Switch between the survey and scan modes, with the controller powered */
static int wacom_w9000_send_mode(struct wacom_w9000_data *wacom_data,
				 enum wacom_w9000_mode mode)
{
	struct i2c_client *client = wacom_data->client;
	bool survey = wacom_w9000_is_survey(mode);
	u8 command;
	int res;

	if (mode == WACOM_W9000_SURVEY_GESTURES)
		command = CMD_SURVEY_SCREEN;
	else
		command = survey ? CMD_SURVEY_SLOT : CMD_SURVEY_EXIT;

	wacom_w9000_wait_survey(wacom_data);

	disable_irq(wacom_data->irq);

	res = i2c_master_send(client, &command, sizeof(command));
	if (res == sizeof(command)) {
		wacom_data->mode = mode;
		if (survey) {
			wacom_data->survey_time = jiffies + msecs_to_jiffies(SURVEY_DELAY_MS);
			wacom_w9000_release_pen(wacom_data);
		}
	}

	enable_irq(wacom_data->irq);

	if (res != sizeof(command)) {
		dev_err(&client->dev, "Failed to %s the survey mode: %d\n",
			survey ? "enter" : "leave", res);
		return res < 0 ? res : -EIO;
	}

	return 0;
}

/* On failure, the controller is left off */
static int wacom_w9000_set_mode(struct wacom_w9000_data *wacom_data,
				enum wacom_w9000_mode mode)
{
	bool was_off = wacom_data->mode == WACOM_W9000_OFF;
	int error;

	if (mode == wacom_data->mode)
		return 0;

	if (mode == WACOM_W9000_OFF) {
		wacom_w9000_power_off(wacom_data);
		return 0;
	}

	if (!was_off) {
		error = wacom_w9000_send_mode(wacom_data, mode);
		if (!error)
			return 0;

		/* Try again with the controller reset */
		wacom_w9000_power_off(wacom_data);
		msleep(RESET_OFF_MS);
	}

	error = wacom_w9000_power_on(wacom_data);
	if (error)
		return error;

	if (wacom_w9000_is_survey(mode)) {
		error = wacom_w9000_send_mode(wacom_data, mode);
		if (error)
			wacom_w9000_power_off(wacom_data);
	}

	return error;
}

static int wacom_w9000_send_cover(struct wacom_w9000_data *wacom_data, bool cover)
{
	static const u8 stop = CMD_SCAN_STOP, start = CMD_SCAN_START;
	const u8 command = cover ? CMD_COVER_ON : CMD_COVER_OFF;
	/* Samsung's driver stops the scan again after the change */
	const struct {
		const u8 *command;
		unsigned int delay_ms;
	} steps[] = {
		{ &stop, SCAN_STOP_DELAY_MS },
		{ &command, 0 },
		{ &stop, SCAN_STOP_DELAY_MS },
		{ &start, 0 },
	};
	int res;

	for (unsigned int i = 0; i < ARRAY_SIZE(steps); i++) {
		res = i2c_master_send(wacom_data->client, steps[i].command, 1);
		if (res != 1)
			return res < 0 ? res : -EIO;
		if (steps[i].delay_ms)
			msleep(steps[i].delay_ms);
	}

	return 0;
}

/* Tell the controller, while it scans, when a keyboard cover came or went */
static int wacom_w9000_update_cover(struct wacom_w9000_data *wacom_data)
{
	bool cover;
	int error;

	if (!wacom_data->edev || wacom_data->mode != WACOM_W9000_SCAN)
		return 0;

	cover = extcon_get_state(wacom_data->edev, EXTCON_DOCK) > 0;
	if (cover == wacom_data->cover)
		return 0;

	error = wacom_w9000_send_cover(wacom_data, cover);
	if (error) {
		dev_err(&wacom_data->client->dev,
			"Failed to set the keyboard cover's compensation: %d\n", error);

		/* It may have stopped scanning */
		wacom_w9000_power_off(wacom_data);
		msleep(RESET_OFF_MS);
		error = wacom_w9000_power_on(wacom_data);
		if (error)
			return error;
	} else {
		/* A pen may have left while it didn't scan */
		disable_irq(wacom_data->irq);
		wacom_w9000_release_pen(wacom_data);
		enable_irq(wacom_data->irq);
	}

	/* If it failed, not tried again before the next change */
	wacom_data->cover = cover;

	return 0;
}

/*
 * Send the pen's charger its next command, if there is one and the controller
 * is powered, and come back for the one after it
 */
static void wacom_w9000_update_charge(struct wacom_w9000_data *wacom_data)
{
	struct device *dev = &wacom_data->client->dev;
	bool inhibit = wacom_data->charge_inhibit;
	unsigned int delay_ms = CHARGE_DELAY_MS;
	unsigned long now = jiffies;
	bool toggle;
	u8 command;
	int res;

	lockdep_assert_held(&wacom_data->input_dev->mutex);

	/* Goes on with the next update otherwise */
	if (!wacom_data->charger || wacom_data->suspended ||
	    wacom_data->mode == WACOM_W9000_OFF)
		return;

	if (xchg(&wacom_data->charge_restart, false)) {
		wacom_data->charge_step = CHARGE_STEP_START;
		wacom_data->charge_time = now + msecs_to_jiffies(CHARGE_INSERTED_DELAY_MS);
	}

	if (gpiod_get_value_cansleep(wacom_data->pen_inserted_gpio) <= 0)
		wacom_data->charge_step = CHARGE_STEPS_DONE;

	toggle = READ_ONCE(wacom_data->charge_off) != inhibit;
	if (!toggle && !wacom_data->charge_busy &&
	    (inhibit || wacom_data->charge_step == CHARGE_STEPS_DONE))
		return;

	if (time_before(now, wacom_data->charge_time)) {
		unsigned long delay = wacom_data->charge_time - now;

		pm_wakeup_event(dev, jiffies_to_msecs(delay));
		schedule_delayed_work(&wacom_data->charge_work, delay);
		return;
	}

	if (toggle) {
		command = inhibit ? CMD_CHARGE_OFF : CMD_CHARGE_ON;
	} else if (!inhibit && wacom_data->charge_step < CHARGE_STEPS_DONE) {
		command = wacom_w9000_charge_steps[wacom_data->charge_step].command;
		delay_ms = wacom_w9000_charge_steps[wacom_data->charge_step].delay_ms;
	} else {
		wacom_data->charge_busy = false;
		power_supply_changed(wacom_data->charger);
		return;
	}

	wacom_w9000_wait_survey(wacom_data);

	res = i2c_master_send(wacom_data->client, &command, sizeof(command));
	if (res != sizeof(command)) {
		dev_err(dev, "Failed to send the pen's charger %#x: %d\n", command, res);
		wacom_data->charge_step = CHARGE_STEPS_DONE;
		wacom_data->charge_busy = false;
		return;
	}

	dev_dbg(dev, "charger: sent %#x\n", command);

	if (toggle)
		WRITE_ONCE(wacom_data->charge_off, inhibit);
	else if (++wacom_data->charge_step == CHARGE_STEP_START &&
		 --wacom_data->charge_searches)
		wacom_data->charge_step = CHARGE_STEP_SEARCH;

	wacom_data->charge_busy = true;
	wacom_data->charge_time = jiffies + msecs_to_jiffies(delay_ms);
	pm_wakeup_event(dev, delay_ms);
	schedule_delayed_work(&wacom_data->charge_work, msecs_to_jiffies(delay_ms));
}

static void wacom_w9000_charge_work(struct work_struct *work)
{
	struct wacom_w9000_data *wacom_data =
		container_of(to_delayed_work(work), struct wacom_w9000_data, charge_work);

	guard(mutex)(&wacom_data->input_dev->mutex);

	wacom_w9000_update_charge(wacom_data);
}

/*
 * With the screen off, watch for the pen's gestures if they may wake the
 * system, unless the pen is in its slot: that takes less power.
 */
static enum wacom_w9000_mode wacom_w9000_idle_mode(struct wacom_w9000_data *wacom_data)
{
	bool gestures = wacom_data->variant->has_survey &&
			device_may_wakeup(&wacom_data->client->dev);

	if (!wacom_data->pen_inserted_gpio)
		return gestures ? WACOM_W9000_SURVEY_GESTURES : WACOM_W9000_OFF;

	if (gestures && !gpiod_get_value_cansleep(wacom_data->pen_inserted_gpio))
		return WACOM_W9000_SURVEY_GESTURES;

	return WACOM_W9000_SURVEY;
}

/* Bring the controller to the mode it should be in */
static int wacom_w9000_update(struct wacom_w9000_data *wacom_data, bool open)
{
	enum wacom_w9000_mode mode;
	int error;

	lockdep_assert_held(&wacom_data->input_dev->mutex);

	/* Brought up to date on resume */
	if (wacom_data->suspended)
		return 0;

	if (READ_ONCE(wacom_data->reset_pending)) {
		if (wacom_data->mode != WACOM_W9000_OFF) {
			wacom_w9000_power_off(wacom_data);
			msleep(RESET_OFF_MS);
		}
		wacom_data->reset_pending = false;
	}

	if (open && READ_ONCE(wacom_data->panel_on))
		mode = WACOM_W9000_SCAN;
	else
		mode = wacom_w9000_idle_mode(wacom_data);

	error = wacom_w9000_set_mode(wacom_data, mode);
	if (error)
		return error;

	error = wacom_w9000_update_cover(wacom_data);
	if (error)
		return error;

	wacom_w9000_update_charge(wacom_data);

	return 0;
}

static void wacom_w9000_update_work(struct work_struct *work)
{
	struct wacom_w9000_data *wacom_data =
		container_of(work, struct wacom_w9000_data, update_work);

	guard(mutex)(&wacom_data->input_dev->mutex);

	wacom_w9000_update(wacom_data, input_device_enabled(wacom_data->input_dev));
}

/*
 * The panel's power changes from within a display update: the controller
 * takes too long to start to hold that up, so leave it to a work item.
 */
static int wacom_w9000_panel_prepared(struct drm_panel_follower *follower)
{
	struct wacom_w9000_data *wacom_data =
		container_of(follower, struct wacom_w9000_data, panel_follower);

	WRITE_ONCE(wacom_data->panel_on, true);
	schedule_work(&wacom_data->update_work);

	return 0;
}

static int wacom_w9000_panel_unpreparing(struct drm_panel_follower *follower)
{
	struct wacom_w9000_data *wacom_data =
		container_of(follower, struct wacom_w9000_data, panel_follower);

	WRITE_ONCE(wacom_data->panel_on, false);
	schedule_work(&wacom_data->update_work);

	return 0;
}

static const struct drm_panel_follower_funcs wacom_w9000_panel_follower_funcs = {
	.panel_prepared = wacom_w9000_panel_prepared,
	.panel_unpreparing = wacom_w9000_panel_unpreparing,
};

static int wacom_w9000_cover_notifier(struct notifier_block *nb, unsigned long state,
				      void *data)
{
	struct wacom_w9000_data *wacom_data =
		container_of(nb, struct wacom_w9000_data, edev_nb);

	schedule_work(&wacom_data->update_work);

	return NOTIFY_OK;
}

/* The tilt, in degrees, turned the way the coordinates are */
static void wacom_w9000_report_tilt(struct wacom_w9000_data *wacom_data,
				    int tilt_x, int tilt_y)
{
	const struct touchscreen_properties *prop = &wacom_data->prop;

	if (prop->invert_x)
		tilt_x = -tilt_x;
	if (prop->invert_y)
		tilt_y = -tilt_y;
	if (prop->swap_x_y)
		swap(tilt_x, tilt_y);

	input_report_abs(wacom_data->input_dev, ABS_TILT_X, tilt_x);
	input_report_abs(wacom_data->input_dev, ABS_TILT_Y, tilt_y);
}

/*
 * A gesture on the dark screen: the pen's side button pressed over it, to
 * write a note, or a double tap, to turn it on
 */
static void wacom_w9000_gesture(struct wacom_w9000_data *wacom_data, const u8 *data)
{
	unsigned int key;

	/* A message from before the screen was turned on */
	if (wacom_data->mode != WACOM_W9000_SURVEY_GESTURES)
		return;

	switch (data[6] & MSG_GESTURE_ID_MASK) {
	case MSG_GESTURE_HOVER:
		if (!(data[0] & MSG_GESTURE_BUTTON))
			return;
		key = KEY_MEMO;
		break;
	case MSG_GESTURE_DOUBLE_TAP:
		key = KEY_WAKEUP;
		break;
	default:
		return;
	}

	pm_wakeup_event(&wacom_data->client->dev, 0);
	input_report_key(wacom_data->input_dev, key, 1);
	input_sync(wacom_data->input_dev);
	input_report_key(wacom_data->input_dev, key, 0);
	input_sync(wacom_data->input_dev);
}

static void wacom_w9000_notice(struct wacom_w9000_data *wacom_data, const u8 *data)
{
	if (!wacom_data->charger)
		return;

	switch (data[1]) {
	case MSG_NOTICE_ERROR:
		/* Turned on again with the next update, as by Samsung's driver */
		if (get_unaligned_be16(&data[4]) == MSG_ERROR_CHARGE_OFF)
			WRITE_ONCE(wacom_data->charge_off, true);
		break;
	case MSG_NOTICE_CHARGE:
		power_supply_changed(wacom_data->charger);
		break;
	}
}

static void wacom_w9000_message(struct wacom_w9000_data *wacom_data)
{
	struct i2c_client *client = wacom_data->client;
	struct device *dev = &wacom_data->client->dev;
	u8 data[MSG_COORD_NUM_MAX];
	bool touch, rubber, side_button;
	u16 x, y, pressure;
	u8 distance = 0;
	int error;

	error = wacom_w9000_recv(client, wacom_data->variant->msg_coord_num, data);
	if (error) {
		dev_err_ratelimited(dev, "%s: i2c receive failed (%d)\n", __func__, error);

		/* As Samsung's driver does for this generation */
		if (wacom_data->variant->has_survey) {
			WRITE_ONCE(wacom_data->reset_pending, true);
			schedule_work(&wacom_data->update_work);
		}
		return;
	}

	dev_dbg(dev, "data: %*ph\n", wacom_data->variant->msg_coord_num, data);

	if (wacom_data->variant->msg_typed) {
		switch (data[0] & MSG_TYPE_MASK) {
		case MSG_TYPE_COORD:
			break;
		case MSG_TYPE_GESTURE:
			wacom_w9000_gesture(wacom_data, data);
			return;
		case MSG_TYPE_NOTICE:
			wacom_w9000_notice(wacom_data, data);
			return;
		default:
			/* Replies to commands */
			return;
		}
	}

	/* A message from before the survey mode */
	if (wacom_data->mode != WACOM_W9000_SCAN)
		return;

	if (data[0] & BIT(7)) {
		wacom_data->pen_proximity = true;

		touch = !!(data[0] & BIT(4));
		side_button = !!(data[0] & BIT(5));
		rubber = !!(data[0] & BIT(6));

		x = get_unaligned_be16(&data[1]);
		y = get_unaligned_be16(&data[3]);
		pressure = get_unaligned_be16(&data[5]);
		if (wacom_data->variant->msg_typed)
			pressure &= MSG_TYPED_PRESSURE_MASK;

		if (wacom_data->variant->msg_coord_num > 7)
			distance = data[7];

		if (x > wacom_data->prop.max_x || y > wacom_data->prop.max_y) {
			dev_warn_ratelimited(dev, "Coordinates out of range x=%d, y=%d\n", x, y);
			return;
		}

		if (pressure > wacom_data->max_pressure) {
			dev_warn_ratelimited(dev, "Pressure out of range %d\n", pressure);
			return;
		}

		touchscreen_report_pos(wacom_data->input_dev, &wacom_data->prop, x, y, false);
		input_report_abs(wacom_data->input_dev, ABS_PRESSURE, pressure);

		if (wacom_data->variant->msg_coord_num > 7)
			input_report_abs(wacom_data->input_dev, ABS_DISTANCE, distance);

		if (wacom_data->variant->has_tilt)
			wacom_w9000_report_tilt(wacom_data, (s8)data[8], (s8)data[9]);

		input_report_key(wacom_data->input_dev, BTN_STYLUS, side_button);
		input_report_key(wacom_data->input_dev, BTN_TOUCH, touch);
		input_report_key(wacom_data->input_dev, BTN_TOOL_PEN, !rubber);
		input_report_key(wacom_data->input_dev, BTN_TOOL_RUBBER, rubber);
		input_sync(wacom_data->input_dev);
	} else {
		wacom_w9000_release_pen(wacom_data);
	}
}

static irqreturn_t wacom_w9000_interrupt(int irq, void *dev_id)
{
	struct wacom_w9000_data *wacom_data = dev_id;

	wacom_w9000_message(wacom_data);

	return IRQ_HANDLED;
}

static irqreturn_t wacom_w9000_pen_inserted_interrupt(int irq, void *dev_id)
{
	struct wacom_w9000_data *wacom_data = dev_id;

	wacom_w9000_report_pen_inserted(wacom_data);

	return IRQ_HANDLED;
}

/* Whether the charger says that it charges the pen in the slot, or -ENODATA */
static int wacom_w9000_query_charge(struct wacom_w9000_data *wacom_data)
{
	/* By the state: off, start, transit, reset, after start, after reset, ... */
	static const u16 charging = BIT(1) | BIT(2) | BIT(3) | BIT(4) | BIT(5) |
				    BIT(6) | BIT(8) | BIT(10);
	const u8 command = CMD_CHARGE_QUERY;
	u8 data[MSG_CHARGE_NUM];
	int ret = -ENODATA;

	guard(mutex)(&wacom_data->input_dev->mutex);

	if (wacom_data->suspended || wacom_data->mode == WACOM_W9000_OFF)
		return -ENODATA;

	/* Not to come between the commands that start it */
	if (wacom_data->charge_busy)
		return !wacom_data->charge_inhibit;

	wacom_w9000_wait_survey(wacom_data);

	/* The reply is read here */
	disable_irq(wacom_data->irq);

	for (int retry = 0; retry < CHARGE_QUERY_RETRIES; retry++) {
		if (retry)
			fsleep(5000);

		if (i2c_master_send(wacom_data->client, &command, sizeof(command)) !=
		    sizeof(command))
			continue;

		if (wacom_w9000_recv(wacom_data->client, sizeof(data), data))
			continue;

		dev_dbg(&wacom_data->client->dev, "charger: %*ph\n", (int)sizeof(data), data);

		if (!((data[0] & MSG_TYPE_MASK) == MSG_TYPE_NOTICE &&
		      data[1] == MSG_NOTICE_CHARGE) &&
		    !((data[0] & MSG_TYPE_MASK) == MSG_TYPE_REPLY &&
		      data[1] == MSG_REPLY_CHARGE))
			continue;

		if (data[4] & MSG_CHARGE_FAILED)
			continue;

		ret = !!(charging & BIT(data[2] & MSG_CHARGE_STATE_MASK));
		break;
	}

	/* What was read may have been the pen leaving */
	wacom_w9000_release_pen(wacom_data);
	enable_irq(wacom_data->irq);

	return ret;
}

static const enum power_supply_property wacom_w9000_charger_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_SCOPE,
	POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR,
};

static int wacom_w9000_charger_get_property(struct power_supply *psy,
					    enum power_supply_property psp,
					    union power_supply_propval *val)
{
	struct wacom_w9000_data *wacom_data = power_supply_get_drvdata(psy);
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		ret = gpiod_get_value_cansleep(wacom_data->pen_inserted_gpio);
		if (ret > 0)
			ret = wacom_w9000_query_charge(wacom_data);
		if (ret == -ENODATA)
			val->intval = POWER_SUPPLY_STATUS_UNKNOWN;
		else if (ret < 0)
			return ret;
		else
			val->intval = ret ? POWER_SUPPLY_STATUS_CHARGING :
					    POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	case POWER_SUPPLY_PROP_PRESENT:
		ret = gpiod_get_value_cansleep(wacom_data->pen_inserted_gpio);
		if (ret < 0)
			return ret;
		val->intval = ret;
		return 0;
	case POWER_SUPPLY_PROP_SCOPE:
		val->intval = POWER_SUPPLY_SCOPE_DEVICE;
		return 0;
	case POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR:
		val->intval = READ_ONCE(wacom_data->charge_inhibit) ?
			      POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE :
			      POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO;
		return 0;
	default:
		return -EINVAL;
	}
}

static int wacom_w9000_charger_set_property(struct power_supply *psy,
					    enum power_supply_property psp,
					    const union power_supply_propval *val)
{
	struct wacom_w9000_data *wacom_data = power_supply_get_drvdata(psy);
	bool inhibit;

	if (psp != POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR)
		return -EINVAL;

	switch (val->intval) {
	case POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO:
		inhibit = false;
		break;
	case POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE:
		inhibit = true;
		break;
	default:
		return -EINVAL;
	}

	guard(mutex)(&wacom_data->input_dev->mutex);

	/*
	 * Userspace has no other way to have a pen found that is paired with
	 * something else: allowed to charge again, the pen starts afresh. Told
	 * so once more, it was found, and is only charged from then on.
	 */
	if (wacom_data->charge_inhibit && !inhibit) {
		wacom_data->charge_step = CHARGE_STEP_RESET;
		wacom_data->charge_searches = CHARGE_SEARCHES;
	} else if (!inhibit && wacom_data->charge_step < CHARGE_STEP_START) {
		wacom_data->charge_step = CHARGE_STEP_FOUND;
	}

	WRITE_ONCE(wacom_data->charge_inhibit, inhibit);

	return wacom_w9000_update(wacom_data, input_device_enabled(wacom_data->input_dev));
}

static int wacom_w9000_charger_property_is_writeable(struct power_supply *psy,
						     enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR;
}

static const struct power_supply_desc wacom_w9000_charger_desc = {
	.name = "wacom-w9000-pen",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.charge_behaviours = BIT(POWER_SUPPLY_CHARGE_BEHAVIOUR_AUTO) |
			     BIT(POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE),
	.properties = wacom_w9000_charger_props,
	.num_properties = ARRAY_SIZE(wacom_w9000_charger_props),
	.get_property = wacom_w9000_charger_get_property,
	.set_property = wacom_w9000_charger_set_property,
	.property_is_writeable = wacom_w9000_charger_property_is_writeable,
};

/* The pen's battery: only the pen itself knows its level */
static int wacom_w9000_register_charger(struct wacom_w9000_data *wacom_data)
{
	struct device *dev = &wacom_data->client->dev;
	struct power_supply_config config = {
		.drv_data = wacom_data,
		.fwnode = dev_fwnode(dev),
	};

	wacom_data->charger = devm_power_supply_register(dev, &wacom_w9000_charger_desc,
							 &config);

	return PTR_ERR_OR_ZERO(wacom_data->charger);
}

static int wacom_w9000_open(struct input_dev *dev)
{
	struct wacom_w9000_data *wacom_data = input_get_drvdata(dev);

	return wacom_w9000_update(wacom_data, true);
}

static void wacom_w9000_close(struct input_dev *dev)
{
	struct wacom_w9000_data *wacom_data = input_get_drvdata(dev);

	wacom_w9000_update(wacom_data, false);
}

/* Off for good: before the driver goes, and at shutdown */
static void wacom_w9000_teardown(void *_wacom_data)
{
	struct wacom_w9000_data *wacom_data = _wacom_data;

	guard(mutex)(&wacom_data->input_dev->mutex);

	wacom_data->suspended = true;
	wacom_w9000_set_mode(wacom_data, WACOM_W9000_OFF);
}

static int wacom_w9000_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct wacom_w9000_data *wacom_data;
	struct input_dev *input_dev;
	int error;
	u32 val;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
		dev_err(dev, "i2c_check_functionality error\n");
		return -EIO;
	}

	wacom_data = devm_kzalloc(dev, sizeof(*wacom_data), GFP_KERNEL);
	if (!wacom_data)
		return -ENOMEM;

	wacom_data->variant = i2c_get_match_data(client);
	if (!wacom_data->variant) {
		dev_err(dev, "No i2c match_data available\n");
		return -EINVAL;
	}

	if (wacom_data->variant->cmd_query_pos > CMD_QUERY_POS_MAX ||
	    wacom_data->variant->cmd_query_num > CMD_QUERY_NUM_MAX ||
	    wacom_data->variant->msg_coord_num > MSG_COORD_NUM_MAX) {
		dev_err(dev, "Length of message for %s exceeds the maximum\n",
			wacom_data->variant->name);
		return -EINVAL;
	}

	if (wacom_data->variant->msg_coord_num < (wacom_data->variant->has_tilt ? 10 : 7) ||
	    (wacom_data->variant->has_tilt && wacom_data->variant->cmd_query_num < 13)) {
		dev_err(dev, "Length of message for %s too short\n",
			wacom_data->variant->name);
		return -EINVAL;
	}

	wacom_data->client = client;
	wacom_data->irq = client->irq;
	i2c_set_clientdata(client, wacom_data);

	wacom_data->regulator = devm_regulator_get(dev, "vdd");
	if (IS_ERR(wacom_data->regulator))
		return dev_err_probe(dev, PTR_ERR(wacom_data->regulator),
				     "Failed to get regulators\n");

	wacom_data->flash_mode_gpio = devm_gpiod_get_optional(dev, "flash-mode", GPIOD_OUT_LOW);
	if (IS_ERR(wacom_data->flash_mode_gpio))
		return dev_err_probe(dev, PTR_ERR(wacom_data->flash_mode_gpio),
				     "Failed to get flash-mode gpio\n");

	wacom_data->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(wacom_data->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(wacom_data->reset_gpio),
				     "Failed to get reset gpio\n");

	if (wacom_data->variant->has_survey) {
		wacom_data->pen_inserted_gpio =
			devm_gpiod_get_optional(dev, "pen-inserted", GPIOD_IN);
		if (IS_ERR(wacom_data->pen_inserted_gpio))
			return dev_err_probe(dev, PTR_ERR(wacom_data->pen_inserted_gpio),
					     "Failed to get pen-inserted gpio\n");
	}

	if (wacom_data->variant->has_cover && device_property_present(dev, "extcon")) {
		wacom_data->edev = extcon_get_edev_by_phandle(dev, 0);
		if (IS_ERR(wacom_data->edev))
			return dev_err_probe(dev, PTR_ERR(wacom_data->edev),
					     "Failed to get the extcon device\n");
	}

	error = regulator_enable(wacom_data->regulator);
	if (error)
		return dev_err_probe(dev, error, "Failed to enable regulators\n");

	msleep(200);

	gpiod_set_value_cansleep(wacom_data->reset_gpio, 0);

	error = wacom_w9000_query(wacom_data);

	gpiod_set_value_cansleep(wacom_data->reset_gpio, 1);
	regulator_disable(wacom_data->regulator);

	if (error)
		return dev_err_probe(dev, error, "Failed to query\n");

	input_dev = devm_input_allocate_device(dev);
	if (!input_dev)
		return -ENOMEM;

	wacom_data->input_dev = input_dev;
	input_set_drvdata(input_dev, wacom_data);

	error = devm_work_autocancel(dev, &wacom_data->update_work, wacom_w9000_update_work);
	if (error)
		return error;

	wacom_data->charge_step = CHARGE_STEPS_DONE;
	error = devm_delayed_work_autocancel(dev, &wacom_data->charge_work,
					     wacom_w9000_charge_work);
	if (error)
		return error;

	error = devm_request_threaded_irq(dev, wacom_data->irq, NULL, wacom_w9000_interrupt,
					  IRQF_ONESHOT | IRQF_NO_AUTOEN, client->name, wacom_data);
	if (error)
		return dev_err_probe(dev, error, "Failed to register interrupt\n");

	if (wacom_data->pen_inserted_gpio) {
		error = gpiod_to_irq(wacom_data->pen_inserted_gpio);
		if (error < 0)
			return dev_err_probe(dev, error, "Failed to get pen-inserted interrupt\n");

		wacom_data->pen_inserted_irq = error;
		error = devm_request_threaded_irq(dev, wacom_data->pen_inserted_irq, NULL,
						  wacom_w9000_pen_inserted_interrupt,
						  IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
						  IRQF_ONESHOT | IRQF_NO_AUTOEN,
						  "wacom_w9000_pen_inserted", wacom_data);
		if (error)
			return dev_err_probe(dev, error,
					     "Failed to register pen-inserted interrupt\n");

		input_set_capability(input_dev, EV_SW, SW_PEN_INSERTED);
	}

	if (wacom_data->variant->has_charger && wacom_data->pen_inserted_gpio) {
		error = wacom_w9000_register_charger(wacom_data);
		if (error)
			return dev_err_probe(dev, error, "Failed to register the pen's charger\n");
	}

	error = devm_add_action_or_reset(dev, wacom_w9000_teardown, wacom_data);
	if (error)
		return error;

	/* Off until the panel says it is on, if there is one to follow */
	wacom_data->panel_on = !drm_is_panel_follower(dev);

	input_dev->name = wacom_data->variant->name;
	input_dev->id.bustype = BUS_I2C;
	input_dev->id.vendor = 0x56a;
	input_dev->id.version = wacom_data->fw_version;
	input_dev->open = wacom_w9000_open;
	input_dev->close = wacom_w9000_close;

	__set_bit(INPUT_PROP_DIRECT, input_dev->propbit);

	input_set_capability(input_dev, EV_KEY, BTN_TOUCH);
	input_set_capability(input_dev, EV_KEY, BTN_TOOL_PEN);
	input_set_capability(input_dev, EV_KEY, BTN_TOOL_RUBBER);
	input_set_capability(input_dev, EV_KEY, BTN_STYLUS);

	/*
	 * Gestures on the dark screen, where the device tree makes the
	 * controller a wakeup source (the I2C core then arms its interrupt to
	 * wake the system while power/wakeup is enabled)
	 */
	if (wacom_data->variant->has_survey && device_can_wakeup(dev)) {
		input_set_capability(input_dev, EV_KEY, KEY_MEMO);
		input_set_capability(input_dev, EV_KEY, KEY_WAKEUP);
	}

	input_set_abs_params(input_dev, ABS_X, 0, wacom_data->prop.max_x, 4, 0);
	input_set_abs_params(input_dev, ABS_Y, 0, wacom_data->prop.max_y, 4, 0);
	input_set_abs_params(input_dev, ABS_PRESSURE, 0, wacom_data->max_pressure, 0, 0);

	if (wacom_data->variant->msg_coord_num > 7)
		input_set_abs_params(input_dev, ABS_DISTANCE, 0, 255, 0, 0);

	touchscreen_parse_properties(input_dev, false, &wacom_data->prop);

	if (wacom_data->variant->has_tilt) {
		if (wacom_data->prop.swap_x_y)
			swap(wacom_data->max_tilt_x, wacom_data->max_tilt_y);

		input_set_abs_params(input_dev, ABS_TILT_X, -wacom_data->max_tilt_x,
				     wacom_data->max_tilt_x, 0, 0);
		input_set_abs_params(input_dev, ABS_TILT_Y, -wacom_data->max_tilt_y,
				     wacom_data->max_tilt_y, 0, 0);
		/* Units per radian */
		input_abs_set_res(input_dev, ABS_TILT_X, 57);
		input_abs_set_res(input_dev, ABS_TILT_Y, 57);
	}

	dev_info(dev, "%s size X%uY%u\n", wacom_data->variant->name,
		 wacom_data->prop.max_x, wacom_data->prop.max_y);

	error = device_property_read_u32(dev, "touchscreen-x-mm", &val);
	if (!error && val)
		input_abs_set_res(input_dev, wacom_data->prop.swap_x_y ? ABS_Y : ABS_X,
				  wacom_data->prop.max_x / val);
	error = device_property_read_u32(dev, "touchscreen-y-mm", &val);
	if (!error && val)
		input_abs_set_res(input_dev, wacom_data->prop.swap_x_y ? ABS_X : ABS_Y,
				  wacom_data->prop.max_y / val);

	error = input_register_device(wacom_data->input_dev);
	if (error)
		return dev_err_probe(dev, error, "Failed to register input device\n");

	if (drm_is_panel_follower(dev)) {
		wacom_data->panel_follower.funcs = &wacom_w9000_panel_follower_funcs;
		error = devm_drm_panel_add_follower(dev, &wacom_data->panel_follower);
		if (error)
			return dev_err_probe(dev, error, "Failed to follow the panel\n");
	}

	if (wacom_data->edev) {
		wacom_data->edev_nb.notifier_call = wacom_w9000_cover_notifier;
		error = devm_extcon_register_notifier(dev, wacom_data->edev, EXTCON_DOCK,
						      &wacom_data->edev_nb);
		if (error)
			return dev_err_probe(dev, error, "Failed to follow the extcon device\n");
	}

	/* These are watched for whether the input device is open or not */
	if (wacom_data->pen_inserted_gpio || device_may_wakeup(dev))
		schedule_work(&wacom_data->update_work);

	return 0;
}

static void wacom_w9000_shutdown(struct i2c_client *client)
{
	wacom_w9000_teardown(i2c_get_clientdata(client));
}

/*
 * With a slot for the pen, the controller stays in the survey mode. If it may
 * wake the system, the pen's gestures do, and so does a pen put in or taken
 * out, after which the controller goes to the other survey mode. Else, that
 * shows on resume.
 *
 * What the controller has to say can only be read once the bus has resumed:
 * keep the interrupts disabled until then. They still wake the system.
 */
static int wacom_w9000_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct wacom_w9000_data *wacom_data = i2c_get_clientdata(client);

	guard(mutex)(&wacom_data->input_dev->mutex);

	/* Not a reason to stay awake: on failure, the controller is off */
	wacom_w9000_update(wacom_data, false);

	wacom_data->suspended = true;
	if (wacom_data->mode != WACOM_W9000_OFF) {
		wacom_w9000_disable_irqs(wacom_data);
		wacom_data->pen_inserted_wake =
			wacom_data->pen_inserted_gpio && device_may_wakeup(dev) &&
			!enable_irq_wake(wacom_data->pen_inserted_irq);
	}

	return 0;
}

static int wacom_w9000_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct wacom_w9000_data *wacom_data = i2c_get_clientdata(client);

	guard(mutex)(&wacom_data->input_dev->mutex);

	if (wacom_data->pen_inserted_wake) {
		disable_irq_wake(wacom_data->pen_inserted_irq);
		wacom_data->pen_inserted_wake = false;
	}

	wacom_data->suspended = false;
	if (wacom_data->mode != WACOM_W9000_OFF)
		wacom_w9000_enable_irqs(wacom_data);

	return wacom_w9000_update(wacom_data, input_device_enabled(wacom_data->input_dev));
}

static DEFINE_SIMPLE_DEV_PM_OPS(wacom_w9000_pm, wacom_w9000_suspend, wacom_w9000_resume);

static const struct wacom_w9000_variant w9002 = {
	.cmd_query_num  = 9,
	.msg_coord_num  = 7,
	.name = "Wacom W9002 Digitizer",
};

static const struct wacom_w9000_variant w9007a_lt03 = {
	.cmd_query_num	= 9,
	.msg_coord_num	= 8,
	.name = "Wacom W9007A LT03 Digitizer",
};

static const struct wacom_w9000_variant w9007a_v1 = {
	.cmd_query_num	= 9,
	.msg_coord_num	= 12,
	.name = "Wacom W9007A V1 Digitizer",
};

/*
 * Samsung's driver reads one byte more than the 16 of a message, on each
 * interrupt: do the same, as the controller takes its interrupt back once read
 */
static const struct wacom_w9000_variant w9021 = {
	.cmd_query_pos	= 16,
	.cmd_query_num	= 15,
	.msg_coord_num	= 17,
	.msg_typed	= true,
	.has_tilt	= true,
	.has_survey	= true,
	.has_charger	= true,
	.has_cover	= true,
	.name = "Wacom W9021 Digitizer",
};

static const struct of_device_id wacom_w9000_of_match[] = {
	{ .compatible = "wacom,w9002", .data = &w9002 },
	{ .compatible = "wacom,w9007a-lt03", .data = &w9007a_lt03, },
	{ .compatible = "wacom,w9007a-v1", .data = &w9007a_v1, },
	{ .compatible = "wacom,w9021", .data = &w9021, },
	{ }
};
MODULE_DEVICE_TABLE(of, wacom_w9000_of_match);

static const struct i2c_device_id wacom_w9000_id[] = {
	{ .name = "w9002", .driver_data = (kernel_ulong_t)&w9002 },
	{ .name = "w9007a-lt03", .driver_data = (kernel_ulong_t)&w9007a_lt03 },
	{ .name = "w9007a-v1", .driver_data = (kernel_ulong_t)&w9007a_v1 },
	{ .name = "w9021", .driver_data = (kernel_ulong_t)&w9021 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, wacom_w9000_id);

static struct i2c_driver wacom_w9000_driver = {
	.driver = {
		.name	= "wacom_w9000",
		.of_match_table = wacom_w9000_of_match,
		.pm	= pm_sleep_ptr(&wacom_w9000_pm),
		/* The controller takes 200 ms to start */
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe		= wacom_w9000_probe,
	.shutdown	= wacom_w9000_shutdown,
	.id_table	= wacom_w9000_id,
};
module_i2c_driver(wacom_w9000_driver);

MODULE_AUTHOR("Hendrik Noack <hendrik-noack@gmx.de>");
MODULE_DESCRIPTION("Wacom W9000-series penabled touchscreen driver");
MODULE_LICENSE("GPL");
