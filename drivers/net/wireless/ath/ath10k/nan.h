/* SPDX-License-Identifier: ISC */
#ifndef _NAN_H_
#define _NAN_H_

#include <linux/notifier.h>
#include <linux/types.h>
#include <net/cfg80211.h>

struct ath10k;

struct ath10k_nan {
	struct notifier_block netlink_nb;
	struct wiphy_work disable_work;

	/* The rest is protected by data_lock */

	/* netlink port of the socket that uses NAN, 0 if there is none */
	u32 portid;
	bool enabled;
};

/*
 * User space interface: a vendor command and event of cfg80211 for the wiphy,
 * which carry a message of the firmware in ATH10K_NAN_ATTR_CMD_DATA. The
 * numbers and the attribute are those that Qualcomm's own driver takes,
 * documented in wpa_supplicant's qca-vendor.h.
 *
 * The first socket that sends a message gets all the events, and has NAN for
 * itself until it is closed, which also disables NAN.
 */
#define ATH10K_VENDOR_SUBCMD_NAN	171

enum ath10k_nan_attr {
	ATH10K_NAN_ATTR_CMD_DATA = 1,		/* binary */

	__ATH10K_NAN_ATTR_LAST,
	ATH10K_NAN_ATTR_MAX = __ATH10K_NAN_ATTR_LAST - 1,
};

extern const struct wiphy_vendor_command ath10k_nan_vendor_cmd;

bool ath10k_nan_supported(struct ath10k *ar);
int ath10k_nan_register(struct ath10k *ar);
void ath10k_nan_unregister(struct ath10k *ar);
void ath10k_nan_stop(struct ath10k *ar);
void ath10k_nan_event(struct ath10k *ar, const void *data, u32 len);

#endif /* _NAN_H_ */
