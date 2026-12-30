// SPDX-License-Identifier: GPL-2.0-only
/*
 * STMicroelectronics FTS1BA90A touchscreen controller with Samsung's
 * firmware, as found in the Samsung Galaxy Tab S6 (SM-T860).
 *
 * The firmware speaks the same 8-byte event format as Samsung's own
 * controllers (see s6sy761.c), with 0-based touch IDs and STM's own
 * commands for reset and scanning. Protocol taken from Samsung's SM-T860
 * kernel (drivers/input/touchscreen/stm/fts1ba90a).
 *
 * As Samsung's driver does, the controller is powered only while the input
 * device is open, and reset and set up again each time it is opened, or
 * when it resets itself. Each time, it is calibrated before it scans, as
 * Samsung's driver does once its probe has powered it on.
 *
 * When the device tree links it to its panel, the driver follows the
 * panel's power: while the panel is off, the controller is off too, or, if
 * it may wake the system (power/wakeup), in its low power mode, where
 * Samsung's gesture library ("sponge") watches for a double tap, reported
 * as KEY_WAKEUP, as Samsung's driver does with the screen off, and for a
 * single tap, reported as MSC_GESTURE, if asked to.
 */

#include <drm/drm_panel.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/string_choices.h>
#include <linux/sysfs.h>

/* Commands */
#define FTS_CMD_READ_DEVICE_ID		0x22
#define FTS_CMD_READ_FW_VERSION		0x24
#define FTS_CMD_FORCE_CALIBRATION	0x13
#define FTS_CMD_SET_TOUCH_TYPE		0x30
#define FTS_CMD_SET_OPMODE		0x31
#define FTS_CMD_SET_CHARGER_MODE	0x32
#define FTS_CMD_SET_WAKEUP_GESTURE	0x39
#define FTS_CMD_READ_ONE_EVENT		0x60
#define FTS_CMD_READ_ALL_EVENT		0x61
#define FTS_CMD_CLEAR_ALL_EVENT		0x62
#define FTS_CMD_SET_SCAN_MODE		0xa0
#define FTS_CMD_SPONGE_WRITE		0xaa
#define FTS_CMD_SPONGE_NOTIFY		0xc0
#define FTS_CMD_SET_FUNCTION		0xc1
#define FTS_CMD_HW_REG			0xfa

#define FTS_SCAN_MODE_MS_SS		0x01

#define FTS_OPMODE_NORMAL		0x00
#define FTS_OPMODE_LOWPOWER		0x01

/* Samsung's game mode, a function of FTS_CMD_SET_FUNCTION */
#define FTS_FUNCTION_GAME_MODE		0x11
/* And its mode for the noise of an external display */
#define FTS_FUNCTION_DISPLAY_NOISE	0x01

/* The wakeup gesture Samsung's driver sets with the double tap */
#define FTS_WAKEUP_GESTURE_DOUBLETAP	0x02

/* The sponge's gestures to watch for in the low power mode */
#define FTS_SPONGE_MODE			0x0000
#define FTS_SPONGE_MODE_SINGLETAP	BIT(3)
#define FTS_SPONGE_MODE_DOUBLETAP	BIT(5)

/* Touch types to report: finger, palm and wet finger, and gloved finger */
#define FTS_TOUCH_TYPES			(BIT(0) | BIT(5) | BIT(6))
#define FTS_TOUCH_TYPE_GLOVE		BIT(3)

#define FTS_DEVICE_ID0			0x39
#define FTS_DEVICE_ID1			0x36

/* Tries at reading the events, and the wait in between, as Samsung's driver */
#define FTS_READ_TRIES			3
#define FTS_READ_RETRY_US		10000

#define FTS_EVENT_SIZE			8
#define FTS_EVENT_FIFO_MAX		32
#define FTS_MAX_FINGERS			10

/* Event byte 0 */
#define FTS_EVENT_EID			GENMASK(1, 0)
#define FTS_EVENT_TID			GENMASK(5, 2)
#define FTS_EVENT_STYPE			GENMASK(5, 2)
#define FTS_EVENT_TCHSTA		GENMASK(7, 6)
#define FTS_EVENT_SF			GENMASK(7, 6)	/* gesture events */

#define FTS_EID_COORDINATE		0
#define FTS_EID_STATUS			1
#define FTS_EID_GESTURE			2
#define FTS_EID_VENDOR			3

/* Gesture event: Samsung's feature (SF), its type (STYPE) and byte 1, its ID */
#define FTS_SF_SAMSUNG			1
#define FTS_GESTURE_DOUBLETAP		1
#define FTS_GESTURE_SINGLETAP		4
#define FTS_GESTURE_ID_WAKEUP		1

/* The value of MSC_GESTURE for a single tap */
#define FTS_MSC_SINGLETAP		1

#define FTS_TCHSTA_RELEASE		3

#define FTS_STYPE_ERROR			1
#define FTS_STYPE_INFORMATION		2

#define FTS_INFO_READY			0x00
#define FTS_ERR_QUEUE_FULL		0x01
#define FTS_ERR_ESD			0x02

/* Whole first bytes of the reports that are not coordinate/status events */
#define FTS_EVENT_STATUS_REPORT		0x43	/* byte 1 0x01: command echo */
#define FTS_EVENT_ERROR_REPORT		0xf3

/* Coordinate event */
#define FTS_EVENT_X_LSB			GENMASK(7, 4)	/* byte 3 */
#define FTS_EVENT_Y_LSB			GENMASK(3, 0)	/* byte 3 */
#define FTS_EVENT_Z			GENMASK(5, 0)	/* byte 6 */
#define FTS_EVENT_TTYPE_MSB		GENMASK(7, 6)	/* byte 6 */
#define FTS_EVENT_LEFT			GENMASK(5, 0)	/* byte 7 */
#define FTS_EVENT_TTYPE_LSB		GENMASK(7, 6)	/* byte 7 */

/* Touch type of a coordinate event */
#define FTS_TTYPE_PALM			5

enum fts1ba90a_supply {
	FTS_SUPPLY_VDD,
	FTS_SUPPLY_AVDD,
	FTS_SUPPLY_COUNT,
};

struct fts1ba90a {
	struct i2c_client *client;
	struct input_dev *input;
	struct regulator_bulk_data supplies[FTS_SUPPLY_COUNT];
	struct touchscreen_properties prop;
	struct work_struct reset_work;
	struct work_struct update_work;
	struct work_struct charger_work;
	struct notifier_block psy_nb;
	struct drm_panel_follower panel_follower;
	/* Powered, scanning or watching for the wakeup gesture */
	bool running;
	/* Watching for the wakeup gesture only, in the low power mode */
	bool lowpower;
	/* Started, so calibrated, with the panel off */
	bool started_panel_off;
	/* The panel is on, or not followed */
	bool panel_on;
	/* The panel went off since the last update */
	bool panel_was_off;
	/* Suspended or shut down: left as it is until resumed */
	bool suspended;
	/* Its interrupt disabled across a suspend, watching for the gesture */
	bool irq_held;
	/* The port powers the tablet, set whenever the controller scans */
	bool charging;
	/* Game mode asked for, set whenever the controller scans */
	bool game_mode;
	/* An external display is connected, set whenever the controller scans */
	bool external_display;
	/* Report touches through a glove too, set whenever it scans */
	bool glove_mode;
	/* The gestures to watch for in the low power mode */
	bool double_tap;
	bool single_tap;
	/* When the interrupt came: the time of the events it is for */
	ktime_t irq_time;
	u8 events[FTS_EVENT_FIFO_MAX * FTS_EVENT_SIZE];
};

static int fts1ba90a_write(struct fts1ba90a *ts, const u8 *buf, int len)
{
	int ret = i2c_master_send(ts->client, buf, len);

	if (ret < 0)
		return ret;
	return ret == len ? 0 : -EIO;
}

static int fts1ba90a_read(struct fts1ba90a *ts, const u8 *cmd, int cmd_len,
			  u8 *buf, int len)
{
	struct i2c_msg msgs[] = {
		{
			.addr = ts->client->addr,
			.len = cmd_len,
			.buf = (u8 *)cmd,
		}, {
			.addr = ts->client->addr,
			.flags = I2C_M_RD,
			.len = len,
			.buf = buf,
		},
	};
	int ret = i2c_transfer(ts->client->adapter, msgs, ARRAY_SIZE(msgs));

	if (ret < 0)
		return ret;
	return ret == ARRAY_SIZE(msgs) ? 0 : -EIO;
}

/* Read events for the interrupt handler, which has no caller to try again */
static int fts1ba90a_read_events(struct fts1ba90a *ts, u8 cmd, u8 *events,
				 unsigned int count)
{
	int i, ret;

	for (i = 0; i < FTS_READ_TRIES; i++) {
		if (i)
			usleep_range(FTS_READ_RETRY_US, FTS_READ_RETRY_US + 1000);

		ret = fts1ba90a_read(ts, &cmd, 1, events, count * FTS_EVENT_SIZE);
		if (!ret)
			return 0;
	}

	return ret;
}

static int fts1ba90a_read_one_event(struct fts1ba90a *ts, u8 *event)
{
	static const u8 cmd = FTS_CMD_READ_ONE_EVENT;

	return fts1ba90a_read(ts, &cmd, 1, event, FTS_EVENT_SIZE);
}

/* Wait for the "controller ready" event that follows a reset. */
static int fts1ba90a_wait_ready(struct fts1ba90a *ts)
{
	struct device *dev = &ts->client->dev;
	u8 event[FTS_EVENT_SIZE];
	int i, ret;

	for (i = 0; i < 25; i++) {
		ret = fts1ba90a_read_one_event(ts, event);
		if (ret)
			return ret;

		if (FIELD_GET(FTS_EVENT_EID, event[0]) == FTS_EID_STATUS &&
		    FIELD_GET(FTS_EVENT_STYPE, event[0]) == FTS_STYPE_INFORMATION &&
		    event[1] == FTS_INFO_READY)
			return 0;

		if (event[0] == FTS_EVENT_ERROR_REPORT)
			dev_warn(dev, "error report %8ph\n", event);

		msleep(20);
	}

	return -ETIMEDOUT;
}

/*
 * Send a command and wait for the controller to echo it back, polling
 * every 20 ms, up to tries times.
 */
static int fts1ba90a_command_wait(struct fts1ba90a *ts, const u8 *cmd, int len,
				  int tries)
{
	u8 event[FTS_EVENT_SIZE];
	int i, ret;

	ret = fts1ba90a_write(ts, cmd, len);
	if (ret)
		return ret;

	for (i = 0; i < tries; i++) {
		ret = fts1ba90a_read_one_event(ts, event);
		if (ret)
			return ret;

		if (event[0] == FTS_EVENT_STATUS_REPORT && event[1] == 0x01 &&
		    !memcmp(&event[2], cmd, min(len, FTS_EVENT_SIZE - 2)))
			return 0;

		if (event[0] == FTS_EVENT_ERROR_REPORT)
			return -EIO;

		msleep(20);
	}

	return -ETIMEDOUT;
}

static int fts1ba90a_command(struct fts1ba90a *ts, const u8 *cmd, int len)
{
	return fts1ba90a_command_wait(ts, cmd, len, 100);
}

/*
 * Calibrate the controller to the panel as it is now, as Samsung's driver
 * does at probe, waiting up to its 10 s for the echo. Uncalibrated, the
 * controller often senses nothing after a boot until the panel has been
 * powered off and on while it scans.
 */
static int fts1ba90a_calibrate(struct fts1ba90a *ts)
{
	static const u8 cmd[] = { FTS_CMD_FORCE_CALIBRATION };

	return fts1ba90a_command_wait(ts, cmd, sizeof(cmd), 500);
}

static int fts1ba90a_set_scan_mode(struct fts1ba90a *ts, u8 mode)
{
	const u8 cmd[] = { FTS_CMD_SET_SCAN_MODE, 0x00, mode };

	return fts1ba90a_command(ts, cmd, sizeof(cmd));
}

static int fts1ba90a_set_function(struct fts1ba90a *ts, u8 function, bool on)
{
	const u8 cmd[] = { FTS_CMD_SET_FUNCTION, function, on };

	return fts1ba90a_write(ts, cmd, sizeof(cmd));
}

/*
 * Samsung's game mode: quicker touch reports, at more power, which its
 * software turns on while a game is in front
 */
static int fts1ba90a_set_game_mode(struct fts1ba90a *ts)
{
	return fts1ba90a_set_function(ts, FTS_FUNCTION_GAME_MODE, ts->game_mode);
}

/* The kinds of touch to report */
static int fts1ba90a_set_touch_types(struct fts1ba90a *ts)
{
	u16 types = FTS_TOUCH_TYPES | (ts->glove_mode ? FTS_TOUCH_TYPE_GLOVE : 0);
	const u8 cmd[] = { FTS_CMD_SET_TOUCH_TYPE, types & 0xff, types >> 8 };

	return fts1ba90a_write(ts, cmd, sizeof(cmd));
}

/*
 * Tell the controller whether an external display is connected, for it to
 * cope with the noise that brings
 */
static int fts1ba90a_set_external_display(struct fts1ba90a *ts)
{
	return fts1ba90a_set_function(ts, FTS_FUNCTION_DISPLAY_NOISE,
				      ts->external_display);
}

/*
 * Tell the controller whether a charger is connected, for it to cope with
 * the noise that brings
 */
static int fts1ba90a_set_charger_mode(struct fts1ba90a *ts)
{
	const u8 cmd[] = { FTS_CMD_SET_CHARGER_MODE, ts->charging };

	return fts1ba90a_write(ts, cmd, sizeof(cmd));
}

/*
 * The modes that a reset clears, or that may have changed in the low power
 * mode; the controller also scans without them
 */
static void fts1ba90a_restore_modes(struct fts1ba90a *ts)
{
	int ret;

	ret = fts1ba90a_set_touch_types(ts);
	if (ret)
		dev_warn(&ts->client->dev, "failed to set touch types: %d\n", ret);

	ret = fts1ba90a_set_charger_mode(ts);
	if (ret)
		dev_warn(&ts->client->dev, "failed to set charger mode: %d\n", ret);

	ret = fts1ba90a_set_game_mode(ts);
	if (ret)
		dev_warn(&ts->client->dev, "failed to set game mode: %d\n", ret);

	ret = fts1ba90a_set_external_display(ts);
	if (ret)
		dev_warn(&ts->client->dev,
			 "failed to set external display mode: %d\n", ret);
}

static int fts1ba90a_system_reset(struct fts1ba90a *ts)
{
	static const u8 cmd[] = { FTS_CMD_HW_REG, 0x20, 0x00, 0x00, 0x24, 0x81 };
	int ret;

	ret = fts1ba90a_write(ts, cmd, sizeof(cmd));
	if (ret)
		return ret;

	usleep_range(10000, 11000);

	return fts1ba90a_wait_ready(ts);
}

static int fts1ba90a_power_on(struct fts1ba90a *ts)
{
	int ret;

	/* AVDD first, then VDD, as the controller wants */
	ret = regulator_enable(ts->supplies[FTS_SUPPLY_AVDD].consumer);
	if (ret)
		return ret;

	usleep_range(1000, 1500);

	ret = regulator_enable(ts->supplies[FTS_SUPPLY_VDD].consumer);
	if (ret) {
		regulator_disable(ts->supplies[FTS_SUPPLY_AVDD].consumer);
		return ret;
	}

	/* Boot time before the controller reports ready */
	msleep(20);

	return 0;
}

static void fts1ba90a_power_off(struct fts1ba90a *ts)
{
	regulator_disable(ts->supplies[FTS_SUPPLY_VDD].consumer);
	regulator_disable(ts->supplies[FTS_SUPPLY_AVDD].consumer);
}

/*
 * Reset the controller, as Samsung's driver does: if it doesn't come out of
 * a reset, power it off and on again, and retry.
 */
static int fts1ba90a_reset(struct fts1ba90a *ts)
{
	int i, ret;

	for (i = 0; i < 3; i++) {
		ret = fts1ba90a_system_reset(ts);
		if (!ret)
			return 0;

		fts1ba90a_power_off(ts);
		msleep(20);
		ret = fts1ba90a_power_on(ts);
		if (ret)
			return ret;
	}

	return fts1ba90a_system_reset(ts);
}

/* Bring the controller from power-on to scanning-ready, in stock's order */
static int fts1ba90a_init(struct fts1ba90a *ts)
{
	static const u8 clear[] = { FTS_CMD_CLEAR_ALL_EVENT };
	struct device *dev = &ts->client->dev;
	int ret;

	ret = fts1ba90a_reset(ts);
	if (ret) {
		dev_err(dev, "controller did not come out of reset: %d\n", ret);
		return ret;
	}

	ret = fts1ba90a_command(ts, clear, sizeof(clear));
	if (ret)
		return ret;

	ret = fts1ba90a_set_touch_types(ts);
	if (ret)
		return ret;

	/* Samsung's driver lets it settle before scanning */
	msleep(50);

	return 0;
}

static void fts1ba90a_report_coordinate(struct fts1ba90a *ts, const u8 *event)
{
	unsigned int tid = FIELD_GET(FTS_EVENT_TID, event[0]);
	unsigned int x, y, type;

	if (tid >= FTS_MAX_FINGERS)
		return;

	input_mt_slot(ts->input, tid);

	if (FIELD_GET(FTS_EVENT_TCHSTA, event[0]) == FTS_TCHSTA_RELEASE) {
		input_mt_report_slot_inactive(ts->input);
		return;
	}

	x = (event[1] << 4) | FIELD_GET(FTS_EVENT_X_LSB, event[3]);
	y = (event[2] << 4) | FIELD_GET(FTS_EVENT_Y_LSB, event[3]);

	type = FIELD_GET(FTS_EVENT_TTYPE_MSB, event[6]) << 2 |
	       FIELD_GET(FTS_EVENT_TTYPE_LSB, event[7]);

	input_mt_report_slot_state(ts->input, type == FTS_TTYPE_PALM ?
				   MT_TOOL_PALM : MT_TOOL_FINGER, true);
	touchscreen_report_pos(ts->input, &ts->prop, x, y, true);
	input_report_abs(ts->input, ABS_MT_TOUCH_MAJOR, event[4]);
	input_report_abs(ts->input, ABS_MT_TOUCH_MINOR, event[5]);
	input_report_abs(ts->input, ABS_MT_PRESSURE,
			 max(FIELD_GET(FTS_EVENT_Z, event[6]), 1UL));
}

static void fts1ba90a_release_contacts(struct fts1ba90a *ts)
{
	unsigned int i;

	for (i = 0; i < FTS_MAX_FINGERS; i++) {
		input_mt_slot(ts->input, i);
		input_mt_report_slot_inactive(ts->input);
	}
	input_mt_sync_frame(ts->input);
	input_sync(ts->input);
}

static void fts1ba90a_handle_status(struct fts1ba90a *ts, const u8 *event)
{
	struct device *dev = &ts->client->dev;

	switch (FIELD_GET(FTS_EVENT_STYPE, event[0])) {
	case FTS_STYPE_INFORMATION:
		/* Back to its defaults, not scanning */
		if (event[1] == FTS_INFO_READY) {
			dev_warn_ratelimited(dev, "controller reset itself\n");
			schedule_work(&ts->reset_work);
		}
		break;
	case FTS_STYPE_ERROR:
		if (event[1] == FTS_ERR_QUEUE_FULL) {
			/* Releases may be among the events lost */
			dev_warn_ratelimited(dev, "event queue full\n");
			fts1ba90a_release_contacts(ts);
		} else if (event[1] == FTS_ERR_ESD) {
			dev_warn_ratelimited(dev, "ESD event\n");
			schedule_work(&ts->reset_work);
		}
		break;
	}
}

/*
 * The errors after which Samsung's driver sets the controller up again; it
 * only logs the others
 */
static void fts1ba90a_handle_vendor(struct fts1ba90a *ts, const u8 *event)
{
	if (event[0] != FTS_EVENT_ERROR_REPORT)
		return;

	dev_warn_ratelimited(&ts->client->dev, "error report %8ph\n", event);

	switch (event[1]) {
	case 0x00 ... 0x05:
	case 0x12 ... 0x17:
		schedule_work(&ts->reset_work);
		break;
	}
}

/*
 * A gesture in the low power mode: a double tap wakes the system, as with
 * Samsung's driver; what a single tap does is up to userspace
 */
static void fts1ba90a_handle_gesture(struct fts1ba90a *ts, const u8 *event)
{
	if (FIELD_GET(FTS_EVENT_SF, event[0]) != FTS_SF_SAMSUNG)
		return;

	switch (FIELD_GET(FTS_EVENT_STYPE, event[0])) {
	case FTS_GESTURE_DOUBLETAP:
		if (event[1] != FTS_GESTURE_ID_WAKEUP)
			break;
		pm_wakeup_event(&ts->client->dev, 0);
		input_report_key(ts->input, KEY_WAKEUP, 1);
		input_sync(ts->input);
		input_report_key(ts->input, KEY_WAKEUP, 0);
		input_sync(ts->input);
		break;
	case FTS_GESTURE_SINGLETAP:
		pm_wakeup_event(&ts->client->dev, 0);
		input_event(ts->input, EV_MSC, MSC_GESTURE, FTS_MSC_SINGLETAP);
		input_sync(ts->input);
		break;
	}
}

static irqreturn_t fts1ba90a_hard_irq(int irq, void *data)
{
	struct fts1ba90a *ts = data;

	ts->irq_time = ktime_get();

	return IRQ_WAKE_THREAD;
}

static irqreturn_t fts1ba90a_irq(int irq, void *data)
{
	struct fts1ba90a *ts = data;
	unsigned int left, i;
	int ret;

	ret = fts1ba90a_read_events(ts, FTS_CMD_READ_ONE_EVENT, ts->events, 1);
	if (ret)
		goto reset;

	left = FIELD_GET(FTS_EVENT_LEFT, ts->events[7]);
	left = min(left, FTS_EVENT_FIFO_MAX - 1);
	if (left) {
		ret = fts1ba90a_read_events(ts, FTS_CMD_READ_ALL_EVENT,
					    &ts->events[FTS_EVENT_SIZE], left);
		if (ret)
			goto reset;
	}

	/* Not when the bus got round to them */
	input_set_timestamp(ts->input, ts->irq_time);

	for (i = 0; i <= left; i++) {
		const u8 *event = &ts->events[i * FTS_EVENT_SIZE];

		switch (FIELD_GET(FTS_EVENT_EID, event[0])) {
		case FTS_EID_COORDINATE:
			fts1ba90a_report_coordinate(ts, event);
			break;
		case FTS_EID_STATUS:
			fts1ba90a_handle_status(ts, event);
			break;
		case FTS_EID_GESTURE:
			fts1ba90a_handle_gesture(ts, event);
			break;
		case FTS_EID_VENDOR:
			fts1ba90a_handle_vendor(ts, event);
			break;
		}
	}

	input_mt_sync_frame(ts->input);
	input_sync(ts->input);

	return IRQ_HANDLED;

reset:
	/* The events are lost, releases perhaps among them: start afresh */
	dev_err_ratelimited(&ts->client->dev, "failed to read events: %d\n", ret);
	schedule_work(&ts->reset_work);

	return IRQ_HANDLED;
}

/* Power on, reset, set up, calibrate and start scanning */
static int fts1ba90a_start(struct fts1ba90a *ts)
{
	static const u8 clear[] = { FTS_CMD_CLEAR_ALL_EVENT };
	int ret;

	ret = fts1ba90a_power_on(ts);
	if (ret)
		return ret;

	ret = fts1ba90a_init(ts);
	if (!ret) {
		ret = fts1ba90a_calibrate(ts);
		if (ret)
			dev_warn(&ts->client->dev, "calibration failed: %d\n", ret);
		/* Samsung's driver clears what the calibration queued */
		ret = fts1ba90a_command(ts, clear, sizeof(clear));
	}
	if (!ret)
		ret = fts1ba90a_set_scan_mode(ts, FTS_SCAN_MODE_MS_SS);
	if (ret) {
		dev_err(&ts->client->dev, "failed to start scanning: %d\n", ret);
		fts1ba90a_power_off(ts);
		return ret;
	}

	fts1ba90a_restore_modes(ts);

	ts->running = true;
	ts->started_panel_off = !ts->panel_on;
	enable_irq(ts->client->irq);
	dev_dbg(&ts->client->dev, "started, panel %s\n",
		str_on_off(ts->panel_on));

	return 0;
}

/* Lift the contacts still down and power off, as Samsung's driver does */
static void fts1ba90a_stop(struct fts1ba90a *ts)
{
	dev_dbg(&ts->client->dev, "stopped, panel %s\n",
		str_on_off(ts->panel_on));
	disable_irq(ts->client->irq);
	ts->running = false;
	ts->lowpower = false;

	fts1ba90a_release_contacts(ts);
	fts1ba90a_power_off(ts);
}

/* Write a byte of the sponge's settings, and tell it to read them */
static int fts1ba90a_sponge_write(struct fts1ba90a *ts, u16 offset, u8 value)
{
	const u8 write[] = { FTS_CMD_SPONGE_WRITE, offset >> 8, offset & 0xff, value };
	const u8 notify[] = { FTS_CMD_SPONGE_NOTIFY, offset >> 8, offset & 0xff };
	int ret;

	ret = fts1ba90a_write(ts, write, sizeof(write));
	if (ret)
		return ret;

	return fts1ba90a_write(ts, notify, sizeof(notify));
}

/* The gestures that the sponge watches for in the low power mode */
static int fts1ba90a_set_gestures(struct fts1ba90a *ts)
{
	return fts1ba90a_sponge_write(ts, FTS_SPONGE_MODE,
				      (ts->double_tap ? FTS_SPONGE_MODE_DOUBLETAP : 0) |
				      (ts->single_tap ? FTS_SPONGE_MODE_SINGLETAP : 0));
}

/*
 * With the screen off, watch for the gestures only, in the low power mode,
 * as Samsung's driver does when the double tap may wake the device: the
 * low power mode, the wakeup gesture, and the sponge's gestures.
 */
static int fts1ba90a_enter_lowpower(struct fts1ba90a *ts)
{
	static const u8 opmode[] = { FTS_CMD_SET_OPMODE, FTS_OPMODE_LOWPOWER };
	static const u8 gesture[] = { FTS_CMD_SET_WAKEUP_GESTURE,
				      FTS_WAKEUP_GESTURE_DOUBLETAP };
	int ret;

	disable_irq(ts->client->irq);
	fts1ba90a_release_contacts(ts);

	ret = fts1ba90a_command(ts, opmode, sizeof(opmode));
	if (!ret)
		ret = fts1ba90a_write(ts, gesture, sizeof(gesture));
	if (!ret)
		ret = fts1ba90a_set_gestures(ts);

	enable_irq(ts->client->irq);
	if (ret) {
		dev_err(&ts->client->dev, "failed to enter low power mode: %d\n", ret);
		return ret;
	}

	ts->lowpower = true;
	dev_dbg(&ts->client->dev, "low power mode\n");
	return 0;
}

static int fts1ba90a_exit_lowpower(struct fts1ba90a *ts)
{
	static const u8 opmode[] = { FTS_CMD_SET_OPMODE, FTS_OPMODE_NORMAL };
	int ret;

	disable_irq(ts->client->irq);
	ret = fts1ba90a_command(ts, opmode, sizeof(opmode));
	enable_irq(ts->client->irq);
	if (ret) {
		dev_err(&ts->client->dev, "failed to leave low power mode: %d\n", ret);
		return ret;
	}

	ts->lowpower = false;
	dev_dbg(&ts->client->dev, "normal mode\n");
	fts1ba90a_restore_modes(ts);

	return 0;
}

/* Whether to watch for a gesture with the panel off */
static bool fts1ba90a_wants_gestures(struct fts1ba90a *ts)
{
	return device_may_wakeup(&ts->client->dev) &&
	       (ts->double_tap || ts->single_tap);
}

/*
 * Bring the controller to the state it should be in: scanning while the
 * panel is on; with the panel off, watching for the gestures asked for if it
 * may wake the system, and off otherwise. Without a panel to follow, scanning
 * while the input device is open. Called with the input device's mutex held.
 *
 * When it follows a panel, the controller doesn't wait for the input device
 * to be opened: as Samsung's driver does, keep it on from the start.
 */
static int fts1ba90a_update(struct fts1ba90a *ts, bool open)
{
	bool on = drm_is_panel_follower(&ts->client->dev) ?
		  ts->panel_on || fts1ba90a_wants_gestures(ts) : open;
	bool lowpower = on && !ts->panel_on;
	bool panel_restarted;
	int ret;

	/* Brought up to date on resume */
	if (ts->suspended)
		return 0;

	panel_restarted = ts->panel_was_off && ts->panel_on;
	ts->panel_was_off = false;

	if (!on) {
		if (ts->running)
			fts1ba90a_stop(ts);
		return 0;
	}

	/*
	 * Back from the low power mode, the controller scans with the
	 * calibration it was started with: start it again if that was made
	 * with the panel off.
	 */
	if (ts->running && ts->lowpower != lowpower) {
		if (lowpower)
			ret = fts1ba90a_enter_lowpower(ts);
		else if (!ts->started_panel_off)
			ret = fts1ba90a_exit_lowpower(ts);
		else
			ret = -EAGAIN;
		if (!ret)
			return 0;
		fts1ba90a_stop(ts);
	}

	/*
	 * The panel went off and on again while the controller scanned, both
	 * before this update, as the display does once after boot: the
	 * controller then senses nothing. Start it again, as when the update
	 * sees the panel off.
	 */
	if (ts->running && !ts->lowpower && panel_restarted) {
		dev_info(&ts->client->dev, "panel restarted: starting again\n");
		fts1ba90a_stop(ts);
	}

	if (!ts->running) {
		ret = fts1ba90a_start(ts);
		if (ret)
			return ret;
		if (lowpower) {
			ret = fts1ba90a_enter_lowpower(ts);
			if (ret) {
				fts1ba90a_stop(ts);
				return ret;
			}
		}
	}

	return 0;
}

/*
 * The controller reset itself, reported ESD or another error, or no longer
 * answers: power it off, let it discharge, and start it again, as Samsung's
 * driver does
 */
static void fts1ba90a_reset_work(struct work_struct *work)
{
	struct fts1ba90a *ts = container_of(work, struct fts1ba90a, reset_work);

	guard(mutex)(&ts->input->mutex);

	if (!ts->running || ts->suspended)
		return;

	fts1ba90a_stop(ts);
	msleep(100);
	if (!fts1ba90a_update(ts, input_device_enabled(ts->input)))
		dev_info(&ts->client->dev, "controller set up again\n");
}

static void fts1ba90a_update_work(struct work_struct *work)
{
	struct fts1ba90a *ts = container_of(work, struct fts1ba90a, update_work);

	guard(mutex)(&ts->input->mutex);

	fts1ba90a_update(ts, input_device_enabled(ts->input));
}

static void fts1ba90a_charger_work(struct work_struct *work)
{
	struct fts1ba90a *ts = container_of(work, struct fts1ba90a, charger_work);
	union power_supply_propval online = {};
	struct power_supply *psy;
	int ret;

	/* The supply's driver may bind later than this one, or not at all */
	psy = power_supply_get_by_reference(dev_fwnode(&ts->client->dev),
					    "power-supplies");
	if (IS_ERR_OR_NULL(psy))
		return;

	ret = power_supply_get_property(psy, POWER_SUPPLY_PROP_ONLINE, &online);
	power_supply_put(psy);
	if (ret)
		return;

	guard(mutex)(&ts->input->mutex);

	if (ts->charging == !!online.intval)
		return;
	ts->charging = online.intval;

	/* Otherwise set when the controller next scans */
	if (ts->running && !ts->lowpower && !ts->suspended) {
		ret = fts1ba90a_set_charger_mode(ts);
		if (ret)
			dev_warn(&ts->client->dev,
				 "failed to set charger mode: %d\n", ret);
	}
	dev_dbg(&ts->client->dev, "charger %s\n", str_on_off(ts->charging));
}

static int fts1ba90a_psy_notify(struct notifier_block *nb, unsigned long event,
				void *data)
{
	struct fts1ba90a *ts = container_of(nb, struct fts1ba90a, psy_nb);
	struct power_supply *psy = data;

	/* The battery's supplies also report every change of its charge */
	if (event == PSY_EVENT_PROP_CHANGED &&
	    psy->desc->type != POWER_SUPPLY_TYPE_BATTERY)
		schedule_work(&ts->charger_work);

	return NOTIFY_OK;
}

static void fts1ba90a_unreg_psy_notifier(void *data)
{
	power_supply_unreg_notifier(data);
}

/*
 * The panel's power changes from within a display update: start or stop
 * the controller from a work item rather than hold the display up.
 */
static int fts1ba90a_panel_prepared(struct drm_panel_follower *follower)
{
	struct fts1ba90a *ts = container_of(follower, struct fts1ba90a,
					    panel_follower);

	scoped_guard(mutex, &ts->input->mutex)
		ts->panel_on = true;
	dev_dbg(&ts->client->dev, "panel prepared\n");
	schedule_work(&ts->update_work);

	return 0;
}

static int fts1ba90a_panel_unpreparing(struct drm_panel_follower *follower)
{
	struct fts1ba90a *ts = container_of(follower, struct fts1ba90a,
					    panel_follower);

	scoped_guard(mutex, &ts->input->mutex) {
		ts->panel_on = false;
		ts->panel_was_off = true;
	}
	dev_dbg(&ts->client->dev, "panel unpreparing\n");
	schedule_work(&ts->update_work);

	return 0;
}

static const struct drm_panel_follower_funcs fts1ba90a_panel_follower_funcs = {
	.panel_prepared = fts1ba90a_panel_prepared,
	.panel_unpreparing = fts1ba90a_panel_unpreparing,
};

static int fts1ba90a_input_open(struct input_dev *dev)
{
	struct fts1ba90a *ts = input_get_drvdata(dev);

	dev_dbg(&ts->client->dev, "opened\n");
	return fts1ba90a_update(ts, true);
}

static void fts1ba90a_input_close(struct input_dev *dev)
{
	struct fts1ba90a *ts = input_get_drvdata(dev);

	dev_dbg(&ts->client->dev, "closed\n");
	fts1ba90a_update(ts, false);
}

static ssize_t game_mode_show(struct device *dev,
			      struct device_attribute *attr, char *buf)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	guard(mutex)(&ts->input->mutex);

	return sysfs_emit(buf, "%d\n", ts->game_mode);
}

static ssize_t game_mode_store(struct device *dev,
			       struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);
	bool enable;
	int ret;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;

	guard(mutex)(&ts->input->mutex);

	if (enable == ts->game_mode)
		return count;
	ts->game_mode = enable;

	/* Otherwise set when the controller next scans */
	if (ts->running && !ts->lowpower) {
		ret = fts1ba90a_set_game_mode(ts);
		if (ret)
			return ret;
	}
	dev_dbg(dev, "game mode %s\n", str_on_off(enable));

	return count;
}
static DEVICE_ATTR_RW(game_mode);

static ssize_t external_display_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	guard(mutex)(&ts->input->mutex);

	return sysfs_emit(buf, "%d\n", ts->external_display);
}

static ssize_t external_display_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);
	bool connected;
	int ret;

	ret = kstrtobool(buf, &connected);
	if (ret)
		return ret;

	guard(mutex)(&ts->input->mutex);

	if (connected == ts->external_display)
		return count;
	ts->external_display = connected;

	/* Otherwise set when the controller next scans */
	if (ts->running && !ts->lowpower) {
		ret = fts1ba90a_set_external_display(ts);
		if (ret)
			return ret;
	}

	return count;
}
static DEVICE_ATTR_RW(external_display);

static ssize_t glove_mode_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	guard(mutex)(&ts->input->mutex);

	return sysfs_emit(buf, "%d\n", ts->glove_mode);
}

static ssize_t glove_mode_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);
	bool enable;
	int ret;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;

	guard(mutex)(&ts->input->mutex);

	if (enable == ts->glove_mode)
		return count;
	ts->glove_mode = enable;

	/* Otherwise set when the controller next scans */
	if (ts->running && !ts->lowpower) {
		ret = fts1ba90a_set_touch_types(ts);
		if (ret)
			return ret;
	}

	return count;
}
static DEVICE_ATTR_RW(glove_mode);

static ssize_t fts1ba90a_show_gesture(struct fts1ba90a *ts, const bool *gesture,
				      char *buf)
{
	guard(mutex)(&ts->input->mutex);

	return sysfs_emit(buf, "%d\n", *gesture);
}

static ssize_t fts1ba90a_store_gesture(struct fts1ba90a *ts, bool *gesture,
				       const char *buf, size_t count)
{
	bool enable;
	int ret;

	ret = kstrtobool(buf, &enable);
	if (ret)
		return ret;

	guard(mutex)(&ts->input->mutex);

	if (enable == *gesture)
		return count;
	*gesture = enable;

	/*
	 * With no gesture left, the controller stays in the low power mode
	 * until the panel is next on: one may be wanted again soon, and
	 * starting it takes long. With the panel on, there is nothing to do.
	 */
	if (ts->running && ts->lowpower)
		ret = fts1ba90a_set_gestures(ts);
	else if (!ts->running && drm_is_panel_follower(&ts->client->dev))
		ret = fts1ba90a_update(ts, false);

	return ret ?: count;
}

static ssize_t double_tap_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	return fts1ba90a_show_gesture(ts, &ts->double_tap, buf);
}

static ssize_t double_tap_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	return fts1ba90a_store_gesture(ts, &ts->double_tap, buf, count);
}
static DEVICE_ATTR_RW(double_tap);

static ssize_t single_tap_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	return fts1ba90a_show_gesture(ts, &ts->single_tap, buf);
}

static ssize_t single_tap_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct fts1ba90a *ts = dev_get_drvdata(dev);

	return fts1ba90a_store_gesture(ts, &ts->single_tap, buf, count);
}
static DEVICE_ATTR_RW(single_tap);

static struct attribute *fts1ba90a_attrs[] = {
	&dev_attr_double_tap.attr,
	&dev_attr_external_display.attr,
	&dev_attr_game_mode.attr,
	&dev_attr_glove_mode.attr,
	&dev_attr_single_tap.attr,
	NULL
};
ATTRIBUTE_GROUPS(fts1ba90a);

/* Following a panel, closing the input device doesn't stop the controller */
static void fts1ba90a_teardown(void *data)
{
	struct fts1ba90a *ts = data;

	guard(mutex)(&ts->input->mutex);

	if (ts->running) {
		disable_irq(ts->client->irq);
		ts->running = false;
		fts1ba90a_power_off(ts);
	}
	/* and keep it off, should the reset work still run */
	ts->suspended = true;
}

static int fts1ba90a_probe(struct i2c_client *client)
{
	static const u8 dev_id_cmd = FTS_CMD_READ_DEVICE_ID;
	static const u8 fw_cmd = FTS_CMD_READ_FW_VERSION;
	struct device *dev = &client->dev;
	struct fts1ba90a *ts;
	u8 id[5], fw[9];
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -ENODEV;

	/*
	 * Wait for the panel to follow before touching the controller:
	 * otherwise, following it fails once all else is set up, and the
	 * controller is started, and powered off again, for nothing.
	 */
	if (drm_is_panel_follower(dev)) {
		struct device_node *np __free(device_node) =
			of_parse_phandle(dev->of_node, "panel", 0);
		struct drm_panel *panel = of_drm_find_panel(np);

		if (IS_ERR(panel))
			return dev_err_probe(dev, PTR_ERR(panel),
					     "the panel isn't there\n");
		drm_panel_put(panel);
	}

	ts = devm_kzalloc(dev, sizeof(*ts), GFP_KERNEL);
	if (!ts)
		return -ENOMEM;

	ts->client = client;
	ts->panel_on = true;
	ts->double_tap = true;
	i2c_set_clientdata(client, ts);

	ts->supplies[FTS_SUPPLY_VDD].supply = "vdd";
	ts->supplies[FTS_SUPPLY_AVDD].supply = "avdd";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(ts->supplies),
				      ts->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	/* Identify the controller, then leave it off until it is wanted */
	ret = fts1ba90a_power_on(ts);
	if (ret)
		return dev_err_probe(dev, ret, "failed to power on\n");

	ret = fts1ba90a_init(ts);
	if (ret) {
		dev_err_probe(dev, ret, "failed to initialize\n");
		goto power_off;
	}

	ret = fts1ba90a_read(ts, &dev_id_cmd, 1, id, sizeof(id));
	if (ret) {
		dev_err_probe(dev, ret, "failed to read device ID\n");
		goto power_off;
	}

	/* Either byte will do, as for Samsung's driver */
	if (id[2] != FTS_DEVICE_ID0 && id[3] != FTS_DEVICE_ID1) {
		ret = dev_err_probe(dev, -ENODEV, "unknown device ID %5ph\n", id);
		goto power_off;
	}

	if (!fts1ba90a_read(ts, &fw_cmd, 1, fw, sizeof(fw)))
		dev_info(dev, "firmware 0x%04x, config 0x%04x\n",
			 (fw[0] << 8) | fw[1], (fw[2] << 8) | fw[3]);

	fts1ba90a_power_off(ts);

	ts->input = devm_input_allocate_device(dev);
	if (!ts->input)
		return -ENOMEM;

	ts->input->name = "STM FTS1BA90A touchscreen";
	ts->input->id.bustype = BUS_I2C;
	ts->input->open = fts1ba90a_input_open;
	ts->input->close = fts1ba90a_input_close;

	input_set_abs_params(ts->input, ABS_MT_POSITION_X, 0, 4095, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_POSITION_Y, 0, 4095, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MAJOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOUCH_MINOR, 0, 255, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_PRESSURE, 0, 63, 0, 0);
	input_set_abs_params(ts->input, ABS_MT_TOOL_TYPE, 0, MT_TOOL_PALM, 0, 0);

	touchscreen_parse_properties(ts->input, true, &ts->prop);
	if (!ts->prop.max_x || !ts->prop.max_y)
		return dev_err_probe(dev, -EINVAL,
				     "touchscreen-size-x/y are required\n");

	/* The controller reports each release, and not each contact each time */
	ret = input_mt_init_slots(ts->input, FTS_MAX_FINGERS, INPUT_MT_DIRECT);
	if (ret)
		return ret;

	/*
	 * Following the panel, off until it says it is on, which it does
	 * once followed if it already is. A double tap with the panel off
	 * wakes the system, where the device tree makes the controller a
	 * wakeup source (the I2C core then arms its interrupt to wake the
	 * system while power/wakeup is enabled).
	 */
	if (drm_is_panel_follower(dev)) {
		ts->panel_on = false;
		input_set_capability(ts->input, EV_KEY, KEY_WAKEUP);
		input_set_capability(ts->input, EV_MSC, MSC_GESTURE);
	}

	input_set_drvdata(ts->input, ts);

	ret = devm_work_autocancel(dev, &ts->reset_work, fts1ba90a_reset_work);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(dev, client->irq, fts1ba90a_hard_irq,
					fts1ba90a_irq,
					IRQF_ONESHOT | IRQF_NO_AUTOEN,
					"fts1ba90a", ts);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request IRQ\n");

	/* Once nothing starts it any more, before the IRQ is freed */
	ret = devm_add_action_or_reset(dev, fts1ba90a_teardown, ts);
	if (ret)
		return ret;

	/* Cancelled once the device is unregistered, before the above */
	ret = devm_work_autocancel(dev, &ts->update_work, fts1ba90a_update_work);
	if (ret)
		return ret;

	ret = input_register_device(ts->input);
	if (ret)
		return ret;

	if (device_property_present(dev, "power-supplies")) {
		ret = devm_work_autocancel(dev, &ts->charger_work,
					   fts1ba90a_charger_work);
		if (ret)
			return ret;

		ts->psy_nb.notifier_call = fts1ba90a_psy_notify;
		ret = power_supply_reg_notifier(&ts->psy_nb);
		if (ret)
			return dev_err_probe(dev, ret,
					     "failed to register for the charger\n");
		ret = devm_add_action_or_reset(dev, fts1ba90a_unreg_psy_notifier,
					       &ts->psy_nb);
		if (ret)
			return ret;

		/* It may be connected already */
		schedule_work(&ts->charger_work);
	}

	if (drm_is_panel_follower(dev)) {
		ts->panel_follower.funcs = &fts1ba90a_panel_follower_funcs;
		ret = devm_drm_panel_add_follower(dev, &ts->panel_follower);
		if (ret)
			return dev_err_probe(dev, ret, "failed to follow the panel\n");
	}

	return 0;

power_off:
	fts1ba90a_power_off(ts);
	return ret;
}

/*
 * Powered off for a restart, as Samsung's driver does, rather than left
 * scanning into the next boot
 */
static void fts1ba90a_shutdown(struct i2c_client *client)
{
	struct fts1ba90a *ts = i2c_get_clientdata(client);

	cancel_work_sync(&ts->reset_work);
	cancel_work_sync(&ts->update_work);

	guard(mutex)(&ts->input->mutex);

	if (ts->running)
		fts1ba90a_stop(ts);
	/* and keep it off, whatever the panel does next */
	ts->suspended = true;
}

/*
 * Off across a suspend, as when closed, unless watching for a gesture,
 * whose interrupt then wakes the system: its events are read once resumed,
 * with the bus.
 */
static int fts1ba90a_suspend(struct device *dev)
{
	struct fts1ba90a *ts = i2c_get_clientdata(to_i2c_client(dev));

	guard(mutex)(&ts->input->mutex);

	if (ts->lowpower && fts1ba90a_wants_gestures(ts)) {
		disable_irq(ts->client->irq);
		ts->irq_held = true;
	} else if (ts->running) {
		fts1ba90a_stop(ts);
	}
	ts->suspended = true;

	return 0;
}

static int fts1ba90a_resume(struct device *dev)
{
	struct fts1ba90a *ts = i2c_get_clientdata(to_i2c_client(dev));

	guard(mutex)(&ts->input->mutex);

	ts->suspended = false;
	if (ts->irq_held) {
		ts->irq_held = false;
		enable_irq(ts->client->irq);
	}

	return fts1ba90a_update(ts, input_device_enabled(ts->input));
}

static DEFINE_SIMPLE_DEV_PM_OPS(fts1ba90a_pm_ops,
				fts1ba90a_suspend, fts1ba90a_resume);

static const struct of_device_id fts1ba90a_of_match[] = {
	{ .compatible = "st,fts1ba90a" },
	{ }
};
MODULE_DEVICE_TABLE(of, fts1ba90a_of_match);

static const struct i2c_device_id fts1ba90a_id[] = {
	{ "fts1ba90a" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, fts1ba90a_id);

static struct i2c_driver fts1ba90a_driver = {
	.driver = {
		.name = "fts1ba90a",
		.of_match_table = fts1ba90a_of_match,
		.pm = pm_sleep_ptr(&fts1ba90a_pm_ops),
		.dev_groups = fts1ba90a_groups,
	},
	.probe = fts1ba90a_probe,
	.shutdown = fts1ba90a_shutdown,
	.id_table = fts1ba90a_id,
};
module_i2c_driver(fts1ba90a_driver);

MODULE_DESCRIPTION("STMicroelectronics FTS1BA90A touchscreen driver");
MODULE_LICENSE("GPL");
