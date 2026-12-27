// SPDX-License-Identifier: GPL-2.0-only
/*
 * Tells the sensor DSP (the SLPI) whether the application processor sleeps
 *
 * The SLPI keeps on measuring while the system is suspended. Its clients
 * choose for each sensor whether its events wake the system, or wait until it
 * is awake. For the latter the SLPI has to know, by a bit of shared state.
 * In turn, it signals that it is about to send an event that wakes the system.
 *
 * Based on Qualcomm's smp2p_sleepstate driver:
 * Copyright (c) 2014-2018, The Linux Foundation. All rights reserved.
 */

#include <linux/bits.h>
#include <linux/container_of.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/interrupt.h>
#include <linux/limits.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/soc/qcom/smem_state.h>
#include <linux/suspend.h>
#include <linux/types.h>

/* How long the SLPI may take to see the change */
#define SLEEPSTATE_SETTLE_US		20000

/* How long the event that the SLPI announced may take to arrive */
#define SLEEPSTATE_EVENT_MS		200

struct smp2p_sleepstate {
	struct qcom_smem_state *state;
	/* Set in the state while the system is awake */
	u32 awake;
	struct notifier_block pm_nb;
};

static int smp2p_sleepstate_pm_notifier(struct notifier_block *nb,
					unsigned long event, void *unused)
{
	struct smp2p_sleepstate *sleepstate =
		container_of(nb, struct smp2p_sleepstate, pm_nb);

	switch (event) {
	case PM_SUSPEND_PREPARE:
		qcom_smem_state_update_bits(sleepstate->state,
					    sleepstate->awake, 0);
		/* What it sent before would end the suspend */
		fsleep(SLEEPSTATE_SETTLE_US);
		break;
	case PM_POST_SUSPEND:
		qcom_smem_state_update_bits(sleepstate->state,
					    sleepstate->awake,
					    sleepstate->awake);
		break;
	}

	return NOTIFY_DONE;
}

static irqreturn_t smp2p_sleepstate_irq(int irq, void *data)
{
	pm_wakeup_event(data, SLEEPSTATE_EVENT_MS);

	return IRQ_HANDLED;
}

static void smp2p_sleepstate_unregister(void *nb)
{
	unregister_pm_notifier(nb);
}

static int smp2p_sleepstate_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct smp2p_sleepstate *sleepstate;
	unsigned int bit;
	int irq, ret;

	sleepstate = devm_kzalloc(dev, sizeof(*sleepstate), GFP_KERNEL);
	if (!sleepstate)
		return -ENOMEM;

	sleepstate->state = devm_qcom_smem_state_get(dev, NULL, &bit);
	if (IS_ERR(sleepstate->state))
		return dev_err_probe(dev, PTR_ERR(sleepstate->state),
				     "failed to get the state\n");
	sleepstate->awake = BIT(bit);

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	ret = devm_device_init_wakeup(dev);
	if (ret)
		return dev_err_probe(dev, ret, "failed to init wakeup\n");

	ret = devm_request_threaded_irq(dev, irq, NULL, smp2p_sleepstate_irq,
					IRQF_ONESHOT, dev_name(dev), dev);
	if (ret)
		return ret;

	/* It stays set if the driver goes: the SLPI then holds nothing back */
	ret = qcom_smem_state_update_bits(sleepstate->state, sleepstate->awake,
					  sleepstate->awake);
	if (ret)
		return dev_err_probe(dev, ret, "failed to set the state\n");

	/* Before other notifiers, and before user space is frozen */
	sleepstate->pm_nb.notifier_call = smp2p_sleepstate_pm_notifier;
	sleepstate->pm_nb.priority = INT_MAX;
	ret = register_pm_notifier(&sleepstate->pm_nb);
	if (ret)
		return dev_err_probe(dev, ret, "failed to follow suspends\n");

	return devm_add_action_or_reset(dev, smp2p_sleepstate_unregister,
					&sleepstate->pm_nb);
}

static const struct of_device_id smp2p_sleepstate_of_match[] = {
	{ .compatible = "qcom,smp2p-sleepstate" },
	{ }
};
MODULE_DEVICE_TABLE(of, smp2p_sleepstate_of_match);

static struct platform_driver smp2p_sleepstate_driver = {
	.driver = {
		.name = "qcom_smp2p_sleepstate",
		.of_match_table = smp2p_sleepstate_of_match,
	},
	.probe = smp2p_sleepstate_probe,
};
module_platform_driver(smp2p_sleepstate_driver);

MODULE_DESCRIPTION("Qualcomm SMP2P sleep state driver");
MODULE_LICENSE("GPL");
