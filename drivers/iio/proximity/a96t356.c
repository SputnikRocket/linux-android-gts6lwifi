// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ABOV A96T356 two channel capacitive proximity (grip) sensor
 *
 * A touch microcontroller, which runs firmware of the device maker's from its
 * own flash: the thresholds, the filters and the tracking of the baseline are
 * in it. No datasheet is public. The registers and the sequences are from
 * Samsung's driver for the Galaxy Tab S6 (SM-T860):
 * Copyright (C) 2017 Samsung Electronics Co.Ltd
 */

#include <linux/array_size.h>
#include <linux/bitfield.h>
#include <linux/bitops.h>
#include <linux/bits.h>
#include <linux/cleanup.h>
#include <linux/delay.h>
#include <linux/dev_printk.h>
#include <linux/device.h>
#include <linux/devm-helpers.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kstrtox.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/regulator/consumer.h>
#include <linux/sysfs.h>
#include <linux/time64.h>
#include <linux/types.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#include <linux/iio/events.h>
#include <linux/iio/iio.h>

#define A96T356_REG_FW_VERSION		0x01
#define A96T356_REG_STATUS		0x07
#define   A96T356_STATUS_CH1		GENMASK(1, 0)
#define   A96T356_STATUS_CH0		GENMASK(5, 4)
#define A96T356_REG_CHARGER		0x13
#define A96T356_REG_MODEL		0x14
#define A96T356_REG_SUSPEND		0x17
#define A96T356_REG_CALIBRATE		0x1a
#define   A96T356_CALIBRATE		0x10
#define A96T356_REG_STAY_AWAKE		0x20
#define   A96T356_AWAKE			0x21
#define A96T356_REG_IRQ_ENABLE		0x24
/* 16 bits for each channel, the high byte first */
#define A96T356_REG_NEAR_THRESHOLD(ch)	(0x2a + 2 * (ch))
#define A96T356_REG_FAR_THRESHOLD(ch)	(0x2e + 2 * (ch))
#define A96T356_REG_DIFF(ch)		(0x3a + 2 * (ch))
#define A96T356_REG_RESET		0xf0
#define   A96T356_RESET			0xaa

/* What the registers that turn something on and off take */
#define A96T356_ON			0x20
#define A96T356_OFF			0x10

#define A96T356_NUM_CHANNELS		2
#define A96T356_NUM_TRIES		3
#define A96T356_BOOT_TIME_MS		200

struct a96t356_data {
	struct i2c_client *client;
	/* Keeps a register's address and the read of its value together */
	struct mutex io_lock;
	/* Protects the changes of events_enabled, and of the interrupt with it */
	struct mutex event_lock;
	unsigned long events_enabled;
	struct notifier_block psy_nb;
	struct work_struct charger_work;
	/* The last state the chip was told, or negative */
	int charger_online;
};

/*
 * The chip sleeps between its measurements, and may not answer then. Its
 * registers are read as Samsung's driver does, with a stop after the address:
 * whether the firmware takes a repeated start isn't known.
 */
static int a96t356_send(struct a96t356_data *data, const u8 *buf, int len)
{
	int ret;

	for (unsigned int i = 0; i < A96T356_NUM_TRIES; i++) {
		if (i)
			fsleep(10 * USEC_PER_MSEC);

		ret = i2c_master_send(data->client, buf, len);
		if (ret == len)
			return 0;
	}

	return ret < 0 ? ret : -EIO;
}

static int a96t356_recv(struct a96t356_data *data, u8 *buf, int len)
{
	int ret;

	for (unsigned int i = 0; i < A96T356_NUM_TRIES; i++) {
		if (i)
			fsleep(10 * USEC_PER_MSEC);

		ret = i2c_master_recv(data->client, buf, len);
		if (ret == len)
			return 0;
	}

	return ret < 0 ? ret : -EIO;
}

static int a96t356_write(struct a96t356_data *data, u8 reg, u8 val)
{
	const u8 buf[] = { reg, val };

	guard(mutex)(&data->io_lock);

	return a96t356_send(data, buf, sizeof(buf));
}

static int a96t356_read(struct a96t356_data *data, u8 reg, u8 *buf, int len)
{
	int ret;

	guard(mutex)(&data->io_lock);

	ret = a96t356_send(data, &reg, sizeof(reg));
	if (ret)
		return ret;

	return a96t356_recv(data, buf, len);
}

static int a96t356_read_u16(struct a96t356_data *data, u8 reg, int *val)
{
	u8 buf[2];
	int ret;

	ret = a96t356_read(data, reg, buf, sizeof(buf));
	if (ret)
		return ret;

	*val = get_unaligned_be16(buf);

	return 0;
}

static int a96t356_read_raw(struct iio_dev *indio_dev,
			    const struct iio_chan_spec *chan,
			    int *val, int *val2, long mask)
{
	struct a96t356_data *data = iio_priv(indio_dev);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		ret = a96t356_read_u16(data, A96T356_REG_DIFF(chan->channel),
				       val);
		if (ret)
			return ret;

		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static int a96t356_read_event_value(struct iio_dev *indio_dev,
				    const struct iio_chan_spec *chan,
				    enum iio_event_type type,
				    enum iio_event_direction dir,
				    enum iio_event_info info,
				    int *val, int *val2)
{
	struct a96t356_data *data = iio_priv(indio_dev);
	u8 reg;
	int ret;

	if (info != IIO_EV_INFO_VALUE)
		return -EINVAL;

	switch (dir) {
	case IIO_EV_DIR_FALLING:
		reg = A96T356_REG_NEAR_THRESHOLD(chan->channel);
		break;
	case IIO_EV_DIR_RISING:
		reg = A96T356_REG_FAR_THRESHOLD(chan->channel);
		break;
	default:
		return -EINVAL;
	}

	ret = a96t356_read_u16(data, reg, val);
	if (ret)
		return ret;

	return IIO_VAL_INT;
}

static int a96t356_read_event_config(struct iio_dev *indio_dev,
				     const struct iio_chan_spec *chan,
				     enum iio_event_type type,
				     enum iio_event_direction dir)
{
	struct a96t356_data *data = iio_priv(indio_dev);

	return test_bit(chan->channel, &data->events_enabled);
}

static int a96t356_write_event_config(struct iio_dev *indio_dev,
				      const struct iio_chan_spec *chan,
				      enum iio_event_type type,
				      enum iio_event_direction dir,
				      bool state)
{
	struct a96t356_data *data = iio_priv(indio_dev);
	unsigned long enabled;
	int ret;

	guard(mutex)(&data->event_lock);

	enabled = data->events_enabled;
	__assign_bit(chan->channel, &enabled, state);

	/* The chip has one interrupt enable, for both channels */
	if (enabled && !data->events_enabled) {
		ret = a96t356_write(data, A96T356_REG_IRQ_ENABLE, A96T356_ON);
		if (ret)
			return ret;

		WRITE_ONCE(data->events_enabled, enabled);
		enable_irq(data->client->irq);
	} else if (!enabled && data->events_enabled) {
		disable_irq(data->client->irq);
		WRITE_ONCE(data->events_enabled, enabled);

		return a96t356_write(data, A96T356_REG_IRQ_ENABLE,
				     A96T356_OFF);
	} else {
		WRITE_ONCE(data->events_enabled, enabled);
	}

	return 0;
}

static int a96t356_reg_access(struct iio_dev *indio_dev, unsigned int reg,
			      unsigned int writeval, unsigned int *readval)
{
	struct a96t356_data *data = iio_priv(indio_dev);
	u8 val;
	int ret;

	if (reg > U8_MAX || writeval > U8_MAX)
		return -EINVAL;

	if (!readval)
		return a96t356_write(data, reg, writeval);

	ret = a96t356_read(data, reg, &val, sizeof(val));
	if (ret)
		return ret;

	*readval = val;

	return 0;
}

static ssize_t in_proximity_calibrate_store(struct device *dev,
					    struct device_attribute *attr,
					    const char *buf, size_t len)
{
	struct a96t356_data *data = iio_priv(dev_to_iio_dev(dev));
	bool calibrate;
	int ret;

	ret = kstrtobool(buf, &calibrate);
	if (ret)
		return ret;
	if (!calibrate)
		return -EINVAL;

	ret = a96t356_write(data, A96T356_REG_CALIBRATE, A96T356_CALIBRATE);
	if (ret)
		return ret;

	fsleep(35 * USEC_PER_MSEC);

	return len;
}
static DEVICE_ATTR_WO(in_proximity_calibrate);

static struct attribute *a96t356_attrs[] = {
	&dev_attr_in_proximity_calibrate.attr,
	NULL
};

static const struct attribute_group a96t356_attr_group = {
	.attrs = a96t356_attrs,
};

static const struct iio_info a96t356_info = {
	.attrs = &a96t356_attr_group,
	.read_raw = a96t356_read_raw,
	.read_event_value = a96t356_read_event_value,
	.read_event_config = a96t356_read_event_config,
	.write_event_config = a96t356_write_event_config,
	.debugfs_reg_access = a96t356_reg_access,
};

static const struct iio_event_spec a96t356_events[] = {
	{
		.type = IIO_EV_TYPE_THRESH,
		.dir = IIO_EV_DIR_FALLING,
		.mask_separate = BIT(IIO_EV_INFO_VALUE),
	},
	{
		.type = IIO_EV_TYPE_THRESH,
		.dir = IIO_EV_DIR_RISING,
		.mask_separate = BIT(IIO_EV_INFO_VALUE),
	},
	{
		.type = IIO_EV_TYPE_THRESH,
		.dir = IIO_EV_DIR_EITHER,
		.mask_separate = BIT(IIO_EV_INFO_ENABLE),
	},
};

#define A96T356_CHANNEL(ch) {					\
	.type = IIO_PROXIMITY,					\
	.indexed = 1,						\
	.channel = (ch),					\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),		\
	.event_spec = a96t356_events,				\
	.num_event_specs = ARRAY_SIZE(a96t356_events),		\
}

static const struct iio_chan_spec a96t356_channels[] = {
	A96T356_CHANNEL(0),
	A96T356_CHANNEL(1),
};

/* A channel's bits of the status: 0 for no change, 2 for near, odd for far */
static void a96t356_push_event(struct iio_dev *indio_dev, unsigned int ch,
			       unsigned int status, s64 timestamp)
{
	struct a96t356_data *data = iio_priv(indio_dev);
	enum iio_event_direction dir;

	if (!status || !(READ_ONCE(data->events_enabled) & BIT(ch)))
		return;

	dir = status & BIT(0) ? IIO_EV_DIR_RISING : IIO_EV_DIR_FALLING;
	iio_push_event(indio_dev,
		       IIO_UNMOD_EVENT_CODE(IIO_PROXIMITY, ch,
					    IIO_EV_TYPE_THRESH, dir),
		       timestamp);
}

static irqreturn_t a96t356_irq_thread(int irq, void *private)
{
	struct iio_dev *indio_dev = private;
	struct a96t356_data *data = iio_priv(indio_dev);
	s64 timestamp = iio_get_time_ns(indio_dev);
	u8 status;
	int ret;

	/* The read releases the interrupt line */
	ret = a96t356_read(data, A96T356_REG_STATUS, &status, sizeof(status));
	if (ret) {
		dev_err_ratelimited(&data->client->dev,
				    "failed to read the status: %d, resetting\n",
				    ret);
		a96t356_write(data, A96T356_REG_RESET, A96T356_RESET);
		msleep(A96T356_BOOT_TIME_MS);
		a96t356_write(data, A96T356_REG_IRQ_ENABLE, A96T356_ON);
		WRITE_ONCE(data->charger_online, -1);
		queue_work(system_freezable_wq, &data->charger_work);
		return IRQ_HANDLED;
	}

	a96t356_push_event(indio_dev, 0, FIELD_GET(A96T356_STATUS_CH0, status),
			   timestamp);
	a96t356_push_event(indio_dev, 1, FIELD_GET(A96T356_STATUS_CH1, status),
			   timestamp);

	return IRQ_HANDLED;
}

/*
 * The firmware measures differently while a charger, whose noise the
 * electrodes pick up, is connected: the register is off then.
 */
static void a96t356_charger_work(struct work_struct *work)
{
	struct a96t356_data *data =
		container_of(work, struct a96t356_data, charger_work);
	int online = power_supply_is_system_supplied();
	int ret;

	if (online < 0 || online == READ_ONCE(data->charger_online))
		return;

	ret = a96t356_write(data, A96T356_REG_CHARGER,
			    online ? A96T356_OFF : A96T356_ON);
	if (ret) {
		dev_warn(&data->client->dev,
			 "failed to set the charger's state: %d\n", ret);
		return;
	}

	WRITE_ONCE(data->charger_online, online);
}

static int a96t356_psy_notifier(struct notifier_block *nb,
				unsigned long event, void *psy)
{
	struct a96t356_data *data =
		container_of(nb, struct a96t356_data, psy_nb);

	if (event == PSY_EVENT_PROP_CHANGED)
		queue_work(system_freezable_wq, &data->charger_work);

	return NOTIFY_OK;
}

static void a96t356_unreg_notifier(void *nb)
{
	power_supply_unreg_notifier(nb);
}

static int a96t356_register_charger(struct a96t356_data *data)
{
	struct device *dev = &data->client->dev;
	int ret;

	data->charger_online = -1;
	ret = devm_work_autocancel(dev, &data->charger_work,
				   a96t356_charger_work);
	if (ret)
		return ret;

	data->psy_nb.notifier_call = a96t356_psy_notifier;
	ret = power_supply_reg_notifier(&data->psy_nb);
	if (ret)
		return ret;

	ret = devm_add_action_or_reset(dev, a96t356_unreg_notifier,
				       &data->psy_nb);
	if (ret)
		return ret;

	queue_work(system_freezable_wq, &data->charger_work);

	return 0;
}

/* The firmware's identity is only there while the chip stays awake */
static int a96t356_check_firmware(struct a96t356_data *data)
{
	struct device *dev = &data->client->dev;
	u8 model, version, awake;
	int ret, ret2;

	ret = a96t356_write(data, A96T356_REG_STAY_AWAKE, A96T356_ON);
	if (ret)
		return dev_err_probe(dev, ret, "the chip doesn't answer\n");

	for (unsigned int i = 0; i < A96T356_NUM_TRIES; i++) {
		fsleep(20 * USEC_PER_MSEC);
		ret = a96t356_read(data, A96T356_REG_STAY_AWAKE, &awake,
				   sizeof(awake));
		if (!ret && awake == A96T356_AWAKE)
			break;
	}

	ret = a96t356_read(data, A96T356_REG_MODEL, &model, sizeof(model));
	if (!ret)
		ret = a96t356_read(data, A96T356_REG_FW_VERSION, &version,
				   sizeof(version));

	ret2 = a96t356_write(data, A96T356_REG_STAY_AWAKE, A96T356_OFF);
	if (ret || ret2)
		return dev_err_probe(dev, ret ?: ret2,
				     "failed to read the firmware's version\n");

	/* Without firmware, all registers read as 0 */
	if (!model)
		return dev_err_probe(dev, -ENODEV, "the chip has no firmware\n");

	dev_info(dev, "firmware model %#04x, version %#04x\n", model, version);

	return 0;
}

static int a96t356_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct a96t356_data *data;
	struct iio_dev *indio_dev;
	int ret;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C))
		return -EOPNOTSUPP;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	i2c_set_clientdata(client, indio_dev);
	data = iio_priv(indio_dev);
	data->client = client;

	ret = devm_mutex_init(dev, &data->io_lock);
	if (ret)
		return ret;

	ret = devm_mutex_init(dev, &data->event_lock);
	if (ret)
		return ret;

	ret = devm_regulator_get_enable(dev, "vdd");
	if (ret)
		return dev_err_probe(dev, ret, "failed to enable vdd\n");

	msleep(A96T356_BOOT_TIME_MS);

	ret = a96t356_check_firmware(data);
	if (ret)
		return ret;

	indio_dev->name = "a96t356";
	indio_dev->info = &a96t356_info;
	indio_dev->channels = a96t356_channels;
	indio_dev->num_channels = ARRAY_SIZE(a96t356_channels);
	indio_dev->modes = INDIO_DIRECT_MODE;

	/* Off until an event is enabled */
	ret = devm_request_threaded_irq(dev, client->irq, NULL,
					a96t356_irq_thread,
					IRQF_ONESHOT | IRQF_NO_AUTOEN,
					dev_name(dev), indio_dev);
	if (ret)
		return ret;

	ret = a96t356_register_charger(data);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to follow the power supplies\n");

	return devm_iio_device_register(dev, indio_dev);
}

static int a96t356_suspend(struct device *dev)
{
	struct a96t356_data *data = iio_priv(dev_get_drvdata(dev));
	int ret;

	/* No reason not to suspend: the sensor then only takes more power */
	ret = a96t356_write(data, A96T356_REG_SUSPEND, A96T356_ON);
	if (ret)
		dev_warn(dev, "failed to suspend: %d\n", ret);

	return 0;
}

static int a96t356_resume(struct device *dev)
{
	struct a96t356_data *data = iio_priv(dev_get_drvdata(dev));

	return a96t356_write(data, A96T356_REG_SUSPEND, A96T356_OFF);
}

static DEFINE_SIMPLE_DEV_PM_OPS(a96t356_pm_ops, a96t356_suspend,
				a96t356_resume);

static const struct of_device_id a96t356_of_match[] = {
	{ .compatible = "abov,a96t356" },
	{ }
};
MODULE_DEVICE_TABLE(of, a96t356_of_match);

static const struct i2c_device_id a96t356_id[] = {
	{ .name = "a96t356" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, a96t356_id);

static struct i2c_driver a96t356_driver = {
	.driver = {
		.name = "a96t356",
		.of_match_table = a96t356_of_match,
		.pm = pm_sleep_ptr(&a96t356_pm_ops),
		/* The chip takes 200 ms to start */
		.probe_type = PROBE_PREFER_ASYNCHRONOUS,
	},
	.probe = a96t356_probe,
	.id_table = a96t356_id,
};
module_i2c_driver(a96t356_driver);

MODULE_DESCRIPTION("ABOV A96T356 capacitive proximity sensor driver");
MODULE_LICENSE("GPL");
