/* SPDX-License-Identifier: ISC */
#ifndef _APF_H_
#define _APF_H_

#include <linux/completion.h>
#include <linux/types.h>
#include <net/cfg80211.h>

struct ath10k;
struct ath10k_vif;

struct ath10k_apf {
	/* 0 if the firmware has no packet filter */
	u32 version;
	u32 max_len;

	struct completion done;

	/* memory being read, protected by data_lock */
	struct {
		u8 *buf;
		u32 vdev_id;
		u32 offset;
		u32 len;
	} read;
};

/*
 * User space interface: a vendor command of cfg80211, for a station or P2P
 * client interface. The numbers and attributes are those that Qualcomm's own
 * driver takes, documented in wpa_supplicant's qca-vendor.h, of which this is
 * a subset.
 */
#define ATH10K_VENDOR_ID_QCA			0x001374
#define ATH10K_VENDOR_SUBCMD_PACKET_FILTER	83

enum ath10k_packet_filter_subcmd {
	/*
	 * Replace the filter by the one in PROGRAM and start it, or stop the
	 * filter if there is no PROGRAM. The program is loaded at the start
	 * of the memory, the rest of which is left as it is.
	 */
	ATH10K_PACKET_FILTER_SET = 1,
	/* Return the VERSION of the interpreter and the SIZE of its memory */
	ATH10K_PACKET_FILTER_GET = 2,
	/*
	 * Return SIZE bytes of the memory from CURRENT_OFFSET on in PROGRAM.
	 * Needs an interpreter newer than version 2.
	 */
	ATH10K_PACKET_FILTER_READ = 4,
};

enum ath10k_packet_filter_attr {
	ATH10K_PACKET_FILTER_ATTR_SUBCMD = 1,		/* u32 */
	ATH10K_PACKET_FILTER_ATTR_VERSION = 2,		/* u32 */
	ATH10K_PACKET_FILTER_ATTR_SIZE = 4,		/* u32 */
	ATH10K_PACKET_FILTER_ATTR_CURRENT_OFFSET = 5,	/* u32 */
	ATH10K_PACKET_FILTER_ATTR_PROGRAM = 6,		/* binary */

	__ATH10K_PACKET_FILTER_ATTR_LAST,
	ATH10K_PACKET_FILTER_ATTR_MAX = __ATH10K_PACKET_FILTER_ATTR_LAST - 1,
};

extern const struct wiphy_vendor_command ath10k_apf_vendor_cmd;

void ath10k_apf_start(struct ath10k *ar);
void ath10k_apf_vdev_init(struct ath10k_vif *arvif);
void ath10k_apf_event_capability(struct ath10k *ar, u32 version, u32 max_len);
void ath10k_apf_event_memory(struct ath10k *ar, u32 vdev_id, u32 offset,
			     const u8 *data, u32 len, bool more_data);

#endif /* _APF_H_ */
