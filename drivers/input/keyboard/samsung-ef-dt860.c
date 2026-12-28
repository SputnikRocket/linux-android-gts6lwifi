// SPDX-License-Identifier: GPL-2.0-only
/*
 * Samsung EF-DT860, the Galaxy Tab S6's keyboard cover with a touchpad
 *
 * The cover attaches to the tablet's pogo pins. Its microcontroller, an
 * STM32L0, scans the keys, reads the touchpad and has a sensor of its own for
 * whether the cover is closed or folded behind the tablet. It is an I2C
 * device, but not directly on the tablet's bus: a small FPGA in the tablet
 * passes the bus and the interrupt on over the pogo pins. The FPGA is
 * configured from an image, through its FPGA manager, and has a reset of its
 * own for the design in it.
 *
 * The tablet senses the cover by a resistor, which its extcon device reports
 * as a dock. Only then is the cover powered and are its input devices there,
 * so that user space can tell whether there is a keyboard.
 *
 * Messages, both ways, are a header (the length of the whole message, 16
 * bits, and whom it is for or from) and a payload, each in an I2C transfer of
 * its own. Protocol and timing taken from Samsung's SM-T860 kernel
 * (drivers/input/keyboard/stm/stm32l0 and drivers/fpga/pogo_fpga_dev.c).
 */

#include <linux/array_size.h>
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/err.h>
#include <linux/extcon.h>
#include <linux/fpga/fpga-mgr.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/input/matrix_keypad.h>
#include <linux/input/mt.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/pm_wakeirq.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#define DT860_VENDOR_ID			0x04e8
#define DT860_PRODUCT_ID		0xa035

/* Whom a message is for, or from */
#define DT860_ID_MCU			1
#define DT860_ID_TOUCHPAD		2
#define DT860_ID_KEYPAD			3
#define DT860_ID_HALL			4

/* Commands */
#define DT860_CMD_GET_MODE		0x01	/* the MCU's */
#define DT860_CMD_GET_VERSION		0x02
#define DT860_CMD_ABORT			0x17
#define DT860_CMD_GET_TC_VERSION	0x18	/* the touchpad's */
#define DT860_CMD_GET_TC_RESOLUTION	0x1a

/* The mode it reports events in; else it waits for a firmware update */
#define DT860_MODE_APP			1

/* The first firmware that answers the touchpad's commands: 1.8 */
#define DT860_FW_TC_CMDS		0x0108

#define DT860_MAX_EVENT_SIZE		100
#define DT860_XFER_TRIES		3
#define DT860_CHECK_TRIES		3

/* Stock's timing */
#define DT860_POWER_ON_MS		50	/* to the first interrupt */
#define DT860_FIRST_EVENT_MS		200	/* and from it to a transfer */
#define DT860_POWER_OFF_MS		100
#define DT860_START_MS			1000	/* to the first command */
#define DT860_TC_START_MS		200	/* and to the touchpad's */

/* A key event: a byte per key */
#define DT860_KEY_PRESSED		BIT(0)
#define DT860_KEY_COL			GENMASK(4, 1)
#define DT860_KEY_ROW			GENMASK(7, 5)

#define DT860_ROWS			8
#define DT860_COLS			13
#define DT860_ROW_SHIFT			4

/* A hall sensor event: a byte, this while the cover is in use as a keyboard */
#define DT860_HALL_OPEN			2

/* A touchpad event */
#define DT860_MAX_FINGERS		2
#define DT860_TOUCH_FINGERS		BIT(11)	/* status: there are fingers */
#define DT860_TOUCH_BUTTON		BIT(15)	/* status: buttons is valid */
#define DT860_BUTTON_PRESSED		BIT(0)	/* buttons */
#define DT860_FINGER_PRESENT		BIT(0)	/* a finger's status */

/*
 * The touchpad's size, for firmware that doesn't tell it: the width that
 * Samsung's driver goes by, and the largest height it accepts
 */
#define DT860_TOUCH_WIDTH		1776
#define DT860_TOUCH_HEIGHT		1600
/* About how wide that is: not from Samsung's kernel, which doesn't say */
#define DT860_TOUCH_WIDTH_MM		80

struct dt860_header {
	__le16 len;
	u8 id;
} __packed;

struct dt860_finger {
	__le16 x;
	__le16 y;
	u8 width;
	u8 status;
} __packed;

struct dt860_touch_event {
	__le16 status;
	u8 fingers;
	u8 buttons;
	struct dt860_finger finger[DT860_MAX_FINGERS];
} __packed;

struct dt860 {
	struct i2c_client *client;
	struct regulator *vdd;
	struct gpio_desc *fpga_reset;
	struct fpga_manager *fpga;
	struct fpga_image_info *fpga_image;
	struct extcon_dev *edev;
	struct notifier_block edev_nb;
	struct work_struct dock_work;
	struct delayed_work check_work;

	/* Serialises the interrupt and the works, and protects what follows */
	struct mutex lock;
	struct input_dev *keyboard;
	struct input_dev *touchpad;
	unsigned short keymap[DT860_ROWS << DT860_ROW_SHIFT];
	bool fpga_loaded;
	bool attached;
	bool powered;
	bool irq_enabled;
	bool removing;
	/* Since the cover was powered: no interrupt yet */
	bool starting;
	/* The touchpad was turned off, with a key */
	bool touchpad_off;
	/* Closed, or folded behind the tablet: the MCU may not answer */
	bool closed;
	unsigned int check_tries;
};

/*
 * The matrix as it is wired. The MCU handles Fn for the keys that share
 * another one's cap, but reports it as well.
 */
static const u32 dt860_keymap[] = {
	KEY(0,  2, KEY_Z),
	KEY(0,  3, KEY_102ND),
	KEY(0,  4, KEY_V),
	KEY(0,  5, KEY_M),
	KEY(0,  6, KEY_DOWN),
	KEY(0,  8, KEY_SPACE),
	KEY(0,  9, KEY_UP),
	KEY(0, 10, KEY_ESC),
	KEY(0, 11, KEY_F8),
	KEY(0, 12, KEY_ONSCREEN_KEYBOARD),

	KEY(1,  0, KEY_LEFTMETA),
	KEY(1,  1, KEY_FN),
	KEY(1,  2, KEY_A),
	KEY(1,  3, KEY_X),
	KEY(1,  4, KEY_B),
	KEY(1,  5, KEY_N),
	KEY(1,  6, KEY_COMMA),
	KEY(1,  7, KEY_DOT),
	KEY(1,  8, KEY_SLASH),
	KEY(1,  9, KEY_RIGHTBRACE),
	KEY(1, 10, KEY_F1),
	KEY(1, 11, KEY_F9),
	KEY(1, 12, KEY_HOME),

	KEY(2,  1, KEY_HANGEUL),
	KEY(2,  2, KEY_Q),
	KEY(2,  3, KEY_S),
	KEY(2,  4, KEY_F),
	KEY(2,  5, KEY_J),
	KEY(2,  6, KEY_K),
	KEY(2,  7, KEY_L),
	KEY(2,  8, KEY_SEMICOLON),
	KEY(2,  9, KEY_ENTER),
	KEY(2, 10, KEY_F2),
	KEY(2, 11, KEY_F10),
	KEY(2, 12, KEY_PAGEUP),

	KEY(3,  1, KEY_LEFTALT),
	KEY(3,  2, KEY_TAB),
	KEY(3,  3, KEY_W),
	KEY(3,  4, KEY_G),
	KEY(3,  5, KEY_H),
	KEY(3,  6, KEY_I),
	KEY(3,  7, KEY_APOSTROPHE),
	KEY(3,  8, KEY_P),
	KEY(3,  9, KEY_BACKSLASH),
	KEY(3, 10, KEY_F3),
	KEY(3, 11, KEY_F11),
	KEY(3, 12, KEY_PAGEDOWN),

	KEY(4,  0, KEY_CAPSLOCK),
	KEY(4,  1, KEY_RIGHTALT),
	KEY(4,  2, KEY_1),
	KEY(4,  3, KEY_2),
	KEY(4,  4, KEY_R),
	KEY(4,  5, KEY_U),
	KEY(4,  6, KEY_8),
	KEY(4,  7, KEY_O),
	KEY(4,  8, KEY_0),
	KEY(4,  9, KEY_BACKSLASH),
	KEY(4, 10, KEY_F4),
	KEY(4, 11, KEY_F12),
	KEY(4, 12, KEY_END),

	KEY(5,  1, KEY_LEFTCTRL),
	KEY(5,  2, KEY_GRAVE),
	KEY(5,  3, KEY_RIGHT),
	KEY(5,  4, KEY_T),
	KEY(5,  5, KEY_Y),
	KEY(5,  7, KEY_LEFTBRACE),
	KEY(5,  8, KEY_BACKSPACE),
	KEY(5,  9, KEY_MINUS),
	KEY(5, 10, KEY_F5),
	KEY(5, 11, KEY_PROG1),		/* DeX, Samsung's desktop mode */

	KEY(6,  0, KEY_RIGHTSHIFT),
	KEY(6,  1, KEY_LEFT),
	KEY(6,  2, KEY_D),
	KEY(6,  3, KEY_C),
	KEY(6,  4, KEY_4),
	KEY(6,  5, KEY_7),
	KEY(6,  7, KEY_9),
	KEY(6,  8, KEY_3),
	KEY(6,  9, KEY_E),
	KEY(6, 10, KEY_F6),
	KEY(6, 11, KEY_DELETE),

	KEY(7,  0, KEY_LEFTSHIFT),
	KEY(7,  4, KEY_5),
	KEY(7,  6, KEY_6),
	KEY(7,  7, KEY_EQUAL),
	KEY(7, 10, KEY_F7),
	KEY(7, 11, KEY_TOUCHPAD_OFF),
	KEY(7, 12, KEY_TOUCHPAD_ON),
};

static const struct matrix_keymap_data dt860_keymap_data = {
	.keymap		= dt860_keymap,
	.keymap_size	= ARRAY_SIZE(dt860_keymap),
};

static bool dt860_is_docked(struct dt860 *kbd)
{
	return extcon_get_state(kbd->edev, EXTCON_DOCK) > 0;
}

static void dt860_enable_irq(struct dt860 *kbd)
{
	if (!kbd->irq_enabled)
		enable_irq(kbd->client->irq);
	kbd->irq_enabled = true;
}

/* Not synchronised: the handler takes the lock, and finds the cover gone */
static void dt860_disable_irq(struct dt860 *kbd)
{
	if (kbd->irq_enabled)
		disable_irq_nosync(kbd->client->irq);
	kbd->irq_enabled = false;
}

static int dt860_power_on(struct dt860 *kbd)
{
	int error;

	error = regulator_enable(kbd->vdd);
	if (error) {
		dev_err(&kbd->client->dev, "failed to enable VDD: %d\n", error);
		return error;
	}

	kbd->powered = true;
	kbd->starting = true;
	/* As the MCU has it when it starts */
	kbd->touchpad_off = false;
	return 0;
}

static void dt860_power_off(struct dt860 *kbd)
{
	if (kbd->powered)
		regulator_disable(kbd->vdd);
	kbd->powered = false;
}

/* Restart the design in the FPGA */
static void dt860_reset_fpga(struct dt860 *kbd)
{
	gpiod_set_value_cansleep(kbd->fpga_reset, 1);
	fsleep(1000);
	gpiod_set_value_cansleep(kbd->fpga_reset, 0);
}

/*
 * Configure the FPGA. Samsung's driver then also writes to three registers
 * over SPI, but resets the design right after, so they are left out here.
 */
static int dt860_load_fpga(struct dt860 *kbd)
{
	int error;

	kbd->fpga_loaded = false;

	error = fpga_mgr_lock(kbd->fpga);
	if (error)
		return error;

	error = fpga_mgr_load(kbd->fpga, kbd->fpga_image);
	fpga_mgr_unlock(kbd->fpga);
	if (error) {
		dev_err(&kbd->client->dev, "failed to configure the FPGA: %d\n",
			error);
		return error;
	}

	dt860_reset_fpga(kbd);
	fsleep(10000);
	kbd->fpga_loaded = true;
	return 0;
}

static void dt860_release_touch(struct dt860 *kbd)
{
	if (!kbd->touchpad)
		return;

	input_report_key(kbd->touchpad, BTN_LEFT, 0);
	input_mt_sync_frame(kbd->touchpad);
	input_sync(kbd->touchpad);
}

static void dt860_release_all(struct dt860 *kbd)
{
	int i;

	if (kbd->keyboard) {
		for (i = 0; i < ARRAY_SIZE(kbd->keymap); i++)
			if (kbd->keymap[i])
				input_report_key(kbd->keyboard, kbd->keymap[i],
						 0);
		input_sync(kbd->keyboard);
	}

	dt860_release_touch(kbd);
}

/* The MCU doesn't answer: switch it off and on, unless the cover is gone */
static void dt860_restart(struct dt860 *kbd)
{
	dt860_disable_irq(kbd);
	dt860_power_off(kbd);
	msleep(DT860_POWER_OFF_MS);
	if (!dt860_is_docked(kbd))
		return;

	dev_warn_ratelimited(&kbd->client->dev, "no answer, restarting\n");
	if (dt860_power_on(kbd))
		return;

	msleep(DT860_START_MS);
	dt860_enable_irq(kbd);
}

static int dt860_xfer(struct dt860 *kbd, void *buf, int len, bool read)
{
	int i, ret;

	if (!kbd->powered)
		return -ENODEV;

	for (i = 0; i < DT860_XFER_TRIES; i++) {
		if (read)
			ret = i2c_master_recv(kbd->client, buf, len);
		else
			ret = i2c_master_send(kbd->client, buf, len);
		if (ret == len)
			return 0;

		dt860_release_all(kbd);
		dt860_reset_fpga(kbd);
		fsleep(10000);
	}

	dt860_restart(kbd);
	return ret < 0 ? ret : -EIO;
}

static int dt860_send_header(struct dt860 *kbd, u8 id, u16 len)
{
	struct dt860_header header = {
		.len = cpu_to_le16(sizeof(header) + len),
		.id = id,
	};

	return dt860_xfer(kbd, &header, sizeof(header), false);
}

/*
 * Returns the length of the payload that follows, 0 for one that is empty or
 * longer than size: then there is nothing sensible to read
 */
static int dt860_recv_header(struct dt860 *kbd, u8 *id, size_t size)
{
	struct dt860_header header;
	int len, error;

	error = dt860_xfer(kbd, &header, sizeof(header), true);
	if (error)
		return error;

	*id = header.id;
	len = le16_to_cpu(header.len) - (int)sizeof(header);
	return len < 0 || len > size ? 0 : len;
}

static int dt860_write_cmd(struct dt860 *kbd, u8 id, u8 cmd)
{
	int error;

	error = dt860_send_header(kbd, id, sizeof(cmd));
	if (error)
		return error;

	return dt860_xfer(kbd, &cmd, sizeof(cmd), false);
}

static int dt860_read_cmd(struct dt860 *kbd, u8 id, u8 cmd, void *buf,
			  size_t size)
{
	int len, error;

	error = dt860_write_cmd(kbd, id, cmd);
	if (error)
		return error;

	len = dt860_recv_header(kbd, &id, size);
	if (len < 0)
		return len;
	if (len != size)
		return -EPROTO;

	return dt860_xfer(kbd, buf, len, true);
}

/*
 * A key turns the touchpad off and on. The MCU knows which of the two it is
 * to do, and reports a key for each, but goes on reporting the fingers.
 */
static void dt860_set_touchpad_off(struct dt860 *kbd, bool off)
{
	if (off)
		dt860_release_touch(kbd);
	kbd->touchpad_off = off;
}

static void dt860_report_keys(struct dt860 *kbd, const u8 *keys, int count)
{
	unsigned int row, col, code;
	int i;

	if (!kbd->keyboard)
		return;

	for (i = 0; i < count; i++) {
		row = FIELD_GET(DT860_KEY_ROW, keys[i]);
		col = FIELD_GET(DT860_KEY_COL, keys[i]);
		if (col >= DT860_COLS)
			continue;

		code = MATRIX_SCAN_CODE(row, col, DT860_ROW_SHIFT);
		input_event(kbd->keyboard, EV_MSC, MSC_SCAN, code);
		input_report_key(kbd->keyboard, kbd->keymap[code],
				 keys[i] & DT860_KEY_PRESSED);
		input_sync(kbd->keyboard);

		if (!(keys[i] & DT860_KEY_PRESSED))
			continue;
		if (kbd->keymap[code] == KEY_TOUCHPAD_OFF)
			dt860_set_touchpad_off(kbd, true);
		else if (kbd->keymap[code] == KEY_TOUCHPAD_ON)
			dt860_set_touchpad_off(kbd, false);
	}
}

static void dt860_report_touch(struct dt860 *kbd,
			       const struct dt860_touch_event *event)
{
	const struct dt860_finger *finger;
	u16 status = le16_to_cpu(event->status);
	unsigned int x, y;
	int i;

	if (!kbd->touchpad || kbd->touchpad_off)
		return;

	if (status & DT860_TOUCH_BUTTON)
		input_report_key(kbd->touchpad, BTN_LEFT,
				 event->buttons & DT860_BUTTON_PRESSED);

	for (i = 0; i < DT860_MAX_FINGERS && (status & DT860_TOUCH_FINGERS); i++) {
		finger = &event->finger[i];
		if (!(finger->status & DT860_FINGER_PRESENT))
			continue;

		input_mt_slot(kbd->touchpad, i);
		input_mt_report_slot_state(kbd->touchpad, MT_TOOL_FINGER, true);

		x = le16_to_cpu(finger->x);
		y = le16_to_cpu(finger->y);
		if (x > input_abs_get_max(kbd->touchpad, ABS_MT_POSITION_X) ||
		    y > input_abs_get_max(kbd->touchpad, ABS_MT_POSITION_Y))
			continue;

		input_report_abs(kbd->touchpad, ABS_MT_POSITION_X, x);
		input_report_abs(kbd->touchpad, ABS_MT_POSITION_Y, y);
		input_report_abs(kbd->touchpad, ABS_MT_TOUCH_MAJOR,
				 max(finger->width, 1));
	}

	/* The fingers that weren't reported are gone */
	input_mt_sync_frame(kbd->touchpad);
	input_sync(kbd->touchpad);
}

static void dt860_report_hall(struct dt860 *kbd, u8 state)
{
	/* No key or finger stays down when the cover is closed or folded away */
	dt860_release_all(kbd);
	kbd->closed = state != DT860_HALL_OPEN;

	/* It was closed when it came: it hasn't been checked yet */
	if (!kbd->closed && !kbd->touchpad) {
		kbd->check_tries = 0;
		mod_delayed_work(system_freezable_wq, &kbd->check_work, 0);
	}
}

static void dt860_read_event(struct dt860 *kbd)
{
	u8 event[DT860_MAX_EVENT_SIZE];
	u8 version[4];
	int len;
	u8 id;

	if (dt860_send_header(kbd, DT860_ID_MCU, 0))
		return;

	len = dt860_recv_header(kbd, &id, sizeof(event));
	if (len < 0)
		return;
	if (!len) {
		/* Out of step: any command gets the MCU back */
		dt860_read_cmd(kbd, DT860_ID_MCU, DT860_CMD_GET_VERSION,
			       version, sizeof(version));
		return;
	}

	if (dt860_xfer(kbd, event, len, true))
		return;

	switch (id) {
	case DT860_ID_KEYPAD:
		dt860_report_keys(kbd, event, len);
		break;
	case DT860_ID_TOUCHPAD:
		if (len == sizeof(struct dt860_touch_event))
			dt860_report_touch(kbd, (void *)event);
		break;
	case DT860_ID_HALL:
		dt860_report_hall(kbd, event[0]);
		break;
	default:
		dev_dbg(&kbd->client->dev, "event from %u: %*ph\n", id, len,
			event);
		break;
	}
}

static irqreturn_t dt860_irq(int irq, void *data)
{
	struct dt860 *kbd = data;

	guard(mutex)(&kbd->lock);

	if (!kbd->attached || !kbd->powered)
		return IRQ_HANDLED;

	if (kbd->starting)
		msleep(DT860_FIRST_EVENT_MS);
	kbd->starting = false;

	dt860_read_event(kbd);

	return IRQ_HANDLED;
}

static struct input_dev *dt860_alloc_input(struct dt860 *kbd, const char *name,
					   const char *phys)
{
	struct input_dev *input;

	input = input_allocate_device();
	if (!input)
		return NULL;

	input->name = name;
	input->phys = phys;
	input->id.bustype = BUS_I2C;
	input->id.vendor = DT860_VENDOR_ID;
	input->id.product = DT860_PRODUCT_ID;
	input->dev.parent = &kbd->client->dev;
	return input;
}

static int dt860_register_keyboard(struct dt860 *kbd)
{
	struct input_dev *input;
	int error;

	input = dt860_alloc_input(kbd, "Samsung Book Cover Keyboard",
				  "samsung-ef-dt860/input0");
	if (!input)
		return -ENOMEM;

	input_set_capability(input, EV_MSC, MSC_SCAN);
	__set_bit(EV_REP, input->evbit);

	error = matrix_keypad_build_keymap(&dt860_keymap_data, NULL, DT860_ROWS,
					   DT860_COLS, kbd->keymap, input);
	if (!error)
		error = input_register_device(input);
	if (error) {
		input_free_device(input);
		return error;
	}

	kbd->keyboard = input;
	return 0;
}

static int dt860_register_touchpad(struct dt860 *kbd, unsigned int width,
				   unsigned int height)
{
	unsigned int res = DIV_ROUND_CLOSEST(width, DT860_TOUCH_WIDTH_MM);
	struct input_dev *input;
	int error;

	input = dt860_alloc_input(kbd, "Samsung Book Cover Touchpad",
				  "samsung-ef-dt860/input1");
	if (!input)
		return -ENOMEM;

	/* One button, under the whole pad */
	__set_bit(INPUT_PROP_BUTTONPAD, input->propbit);
	input_set_capability(input, EV_KEY, BTN_LEFT);

	input_set_abs_params(input, ABS_MT_POSITION_X, 0, width - 1, 0, 0);
	input_set_abs_params(input, ABS_MT_POSITION_Y, 0, height - 1, 0, 0);
	input_set_abs_params(input, ABS_MT_TOUCH_MAJOR, 0, U8_MAX, 0, 0);
	input_abs_set_res(input, ABS_MT_POSITION_X, res);
	input_abs_set_res(input, ABS_MT_POSITION_Y, res);

	error = input_mt_init_slots(input, DT860_MAX_FINGERS,
				    INPUT_MT_POINTER | INPUT_MT_DROP_UNUSED);
	if (!error)
		error = input_register_device(input);
	if (error) {
		input_free_device(input);
		return error;
	}

	kbd->touchpad = input;
	return 0;
}

/* Find out what the touchpad is like, and register it */
static int dt860_init_touchpad(struct dt860 *kbd, unsigned int fw_version)
{
	unsigned int width = DT860_TOUCH_WIDTH, height = DT860_TOUCH_HEIGHT;
	struct device *dev = &kbd->client->dev;
	__le16 version[3], size[2];
	int error;

	if (fw_version >= DT860_FW_TC_CMDS) {
		msleep(DT860_TC_START_MS);

		error = dt860_read_cmd(kbd, DT860_ID_TOUCHPAD,
				       DT860_CMD_GET_TC_VERSION, version,
				       sizeof(version));
		if (error)
			return error;

		error = dt860_read_cmd(kbd, DT860_ID_TOUCHPAD,
				       DT860_CMD_GET_TC_RESOLUTION, size,
				       sizeof(size));
		if (error)
			return error;

		dev_info(dev, "touchpad firmware %#x.%#x, data %#x, size %ux%u\n",
			 le16_to_cpu(version[1]), le16_to_cpu(version[2]),
			 le16_to_cpu(version[0]), le16_to_cpu(size[1]),
			 le16_to_cpu(size[0]));

		if (size[0] && size[1]) {
			width = le16_to_cpu(size[1]);
			height = le16_to_cpu(size[0]);
		}
	}

	return dt860_register_touchpad(kbd, width, height);
}

/* Whether the MCU answers, and once it does, what it is */
static int dt860_check(struct dt860 *kbd)
{
	u8 version[4], mode;
	int error;

	error = dt860_read_cmd(kbd, DT860_ID_MCU, DT860_CMD_GET_VERSION,
			       version, sizeof(version));
	if (error || kbd->touchpad)
		return error;

	dev_info(&kbd->client->dev, "firmware %u.%u, model %u, revision %u\n",
		 version[3], version[2], version[1], version[0]);

	error = dt860_read_cmd(kbd, DT860_ID_MCU, DT860_CMD_GET_MODE, &mode,
			       sizeof(mode));
	if (!error && mode != DT860_MODE_APP)
		error = dt860_write_cmd(kbd, DT860_ID_MCU, DT860_CMD_ABORT);
	if (error)
		return error;

	return dt860_init_touchpad(kbd, version[3] << 8 | version[2]);
}

/*
 * Some time after the cover came, and after a resume. If the MCU doesn't
 * answer, the FPGA may have lost its configuration: configure it again.
 */
static void dt860_check_work(struct work_struct *work)
{
	struct dt860 *kbd = container_of(to_delayed_work(work), struct dt860,
					 check_work);
	int error;

	guard(mutex)(&kbd->lock);

	if (!kbd->attached || kbd->closed)
		return;

	error = dt860_check(kbd);
	if (!error) {
		kbd->check_tries = 0;
		return;
	}

	if (!dt860_is_docked(kbd))
		return;
	if (kbd->check_tries++ >= DT860_CHECK_TRIES) {
		dev_err(&kbd->client->dev, "failed to set up: %d\n", error);
		return;
	}

	dt860_disable_irq(kbd);
	error = dt860_load_fpga(kbd);
	if (!error && !kbd->powered)
		error = dt860_power_on(kbd);
	if (error)
		return;

	dt860_enable_irq(kbd);
	queue_delayed_work(system_freezable_wq, &kbd->check_work,
			   msecs_to_jiffies(DT860_START_MS));
}

static void dt860_detach(struct dt860 *kbd)
{
	kbd->attached = false;
	dev_pm_clear_wake_irq(&kbd->client->dev);
	cancel_delayed_work(&kbd->check_work);
	dt860_disable_irq(kbd);
	dt860_power_off(kbd);
	gpiod_set_value_cansleep(kbd->fpga_reset, 1);

	if (kbd->touchpad)
		input_unregister_device(kbd->touchpad);
	kbd->touchpad = NULL;
	if (kbd->keyboard)
		input_unregister_device(kbd->keyboard);
	kbd->keyboard = NULL;
}

static int dt860_attach(struct dt860 *kbd)
{
	int error;

	kbd->closed = false;
	kbd->check_tries = 0;

	if (!kbd->fpga_loaded) {
		error = dt860_load_fpga(kbd);
		if (error)
			return error;
	}
	dt860_reset_fpga(kbd);

	error = dt860_register_keyboard(kbd);
	if (error)
		return error;

	kbd->attached = true;

	error = dt860_power_on(kbd);
	if (error)
		return error;

	msleep(DT860_POWER_ON_MS);

	/* Not fatal: the cover then only doesn't wake the system */
	error = dev_pm_set_wake_irq(&kbd->client->dev, kbd->client->irq);
	if (error)
		dev_warn(&kbd->client->dev, "no wakeup by a key: %d\n", error);

	dt860_enable_irq(kbd);
	queue_delayed_work(system_freezable_wq, &kbd->check_work,
			   msecs_to_jiffies(DT860_START_MS));
	return 0;
}

static void dt860_dock_work(struct work_struct *work)
{
	struct dt860 *kbd = container_of(work, struct dt860, dock_work);
	bool docked;
	int error;

	guard(mutex)(&kbd->lock);

	docked = dt860_is_docked(kbd);
	if (kbd->removing || docked == kbd->attached)
		return;

	if (!docked) {
		dt860_detach(kbd);
		return;
	}

	error = dt860_attach(kbd);
	if (error) {
		dev_err(&kbd->client->dev, "failed to start: %d\n", error);
		dt860_detach(kbd);
	}
}

static int dt860_dock_notifier(struct notifier_block *nb, unsigned long state,
			       void *data)
{
	struct dt860 *kbd = container_of(nb, struct dt860, edev_nb);

	queue_work(system_freezable_wq, &kbd->dock_work);

	return NOTIFY_OK;
}

static void dt860_put_fpga(void *data)
{
	fpga_mgr_put(data);
}

static void dt860_free_image(void *data)
{
	fpga_image_info_free(data);
}

static int dt860_get_fpga(struct dt860 *kbd)
{
	struct device *dev = &kbd->client->dev;
	const char *name;
	int error;

	error = device_property_read_string(dev, "firmware-name", &name);
	if (error)
		return dev_err_probe(dev, error, "no FPGA image\n");

	kbd->fpga_reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(kbd->fpga_reset))
		return dev_err_probe(dev, PTR_ERR(kbd->fpga_reset),
				     "failed to get the FPGA's reset\n");

	struct device_node *np __free(device_node) =
		of_parse_phandle(dev->of_node, "fpga-mgr", 0);
	if (!np)
		return dev_err_probe(dev, -EINVAL, "no FPGA manager\n");

	kbd->fpga = of_fpga_mgr_get(np);
	if (IS_ERR(kbd->fpga)) {
		error = PTR_ERR(kbd->fpga);
		/* Not there yet */
		if (error == -ENODEV)
			error = -EPROBE_DEFER;
		return dev_err_probe(dev, error,
				     "failed to get the FPGA manager\n");
	}

	error = devm_add_action_or_reset(dev, dt860_put_fpga, kbd->fpga);
	if (error)
		return error;

	kbd->fpga_image = fpga_image_info_alloc(dev);
	if (!kbd->fpga_image)
		return -ENOMEM;

	error = devm_add_action_or_reset(dev, dt860_free_image, kbd->fpga_image);
	if (error)
		return error;

	kbd->fpga_image->firmware_name = devm_kstrdup(dev, name, GFP_KERNEL);
	return kbd->fpga_image->firmware_name ? 0 : -ENOMEM;
}

static int dt860_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct dt860 *kbd;
	int error;

	kbd = devm_kzalloc(dev, sizeof(*kbd), GFP_KERNEL);
	if (!kbd)
		return -ENOMEM;

	kbd->client = client;
	i2c_set_clientdata(client, kbd);

	error = devm_mutex_init(dev, &kbd->lock);
	if (error)
		return error;

	kbd->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(kbd->vdd))
		return dev_err_probe(dev, PTR_ERR(kbd->vdd),
				     "failed to get VDD\n");

	kbd->edev = extcon_get_edev_by_phandle(dev, 0);
	if (IS_ERR(kbd->edev))
		return dev_err_probe(dev, PTR_ERR(kbd->edev),
				     "failed to get the extcon device\n");

	error = dt860_get_fpga(kbd);
	if (error)
		return error;

	error = devm_delayed_work_autocancel(dev, &kbd->check_work,
					     dt860_check_work) ?:
		devm_work_autocancel(dev, &kbd->dock_work, dt860_dock_work);
	if (error)
		return error;

	error = devm_request_threaded_irq(dev, client->irq, NULL, dt860_irq,
					  IRQF_ONESHOT | IRQF_NO_AUTOEN,
					  client->name, kbd);
	if (error)
		return dev_err_probe(dev, error,
				     "failed to request the interrupt\n");

	/*
	 * The I2C core has made the interrupt a wakeup one. Without a cover,
	 * nothing drives its line, which would wake the system at random: only
	 * have it wake the system while there is one.
	 */
	dev_pm_clear_wake_irq(dev);

	kbd->edev_nb.notifier_call = dt860_dock_notifier;
	error = devm_extcon_register_notifier(dev, kbd->edev, EXTCON_DOCK,
					      &kbd->edev_nb);
	if (error)
		return dev_err_probe(dev, error,
				     "failed to follow the extcon device\n");

	/* A cover that came before the driver */
	queue_work(system_freezable_wq, &kbd->dock_work);

	return 0;
}

static void dt860_remove(struct i2c_client *client)
{
	struct dt860 *kbd = i2c_get_clientdata(client);

	/* Whatever runs until all is released finds the cover gone */
	guard(mutex)(&kbd->lock);
	kbd->removing = true;
	if (kbd->attached)
		dt860_detach(kbd);
}

/*
 * The handler needs the I2C controller, which resumes after the interrupts
 * are back: keep the interrupt disabled until then. A key still wakes the
 * system, and holds the line low until its event is read.
 */
static int dt860_suspend(struct device *dev)
{
	struct dt860 *kbd = dev_get_drvdata(dev);

	disable_irq(kbd->client->irq);

	return 0;
}

/*
 * As Samsung's driver does, keep the design in the FPGA in reset while the
 * system is suspended.
 */
static int dt860_suspend_noirq(struct device *dev)
{
	struct dt860 *kbd = dev_get_drvdata(dev);

	gpiod_set_value(kbd->fpga_reset, 1);

	return 0;
}

static int dt860_resume_noirq(struct device *dev)
{
	struct dt860 *kbd = dev_get_drvdata(dev);

	if (kbd->attached)
		gpiod_set_value(kbd->fpga_reset, 0);

	return 0;
}

static int dt860_resume(struct device *dev)
{
	struct dt860 *kbd = dev_get_drvdata(dev);

	enable_irq(kbd->client->irq);

	/* Runs once user space is thawed. Does nothing if there is no cover. */
	mod_delayed_work(system_freezable_wq, &kbd->check_work, 0);

	return 0;
}

static const struct dev_pm_ops dt860_pm_ops = {
	SYSTEM_SLEEP_PM_OPS(dt860_suspend, dt860_resume)
	NOIRQ_SYSTEM_SLEEP_PM_OPS(dt860_suspend_noirq, dt860_resume_noirq)
};

static const struct of_device_id dt860_of_match[] = {
	{ .compatible = "samsung,ef-dt860" },
	{ }
};
MODULE_DEVICE_TABLE(of, dt860_of_match);

static struct i2c_driver dt860_driver = {
	.driver = {
		.name = "samsung-ef-dt860",
		.of_match_table = dt860_of_match,
		.pm = pm_sleep_ptr(&dt860_pm_ops),
	},
	.probe = dt860_probe,
	.remove = dt860_remove,
};
module_i2c_driver(dt860_driver);

MODULE_DESCRIPTION("Samsung EF-DT860 keyboard cover driver");
MODULE_LICENSE("GPL");
