// SPDX-License-Identifier: ISC
/*
 * Neighbor awareness networking (NAN), which Android calls Wi-Fi Aware
 *
 * The firmware runs all of the discovery: it keeps in step with a cluster of
 * devices, publishes and looks for services, and exchanges messages. Its own
 * messages for this have more than cfg80211's interface for NAN, so they are
 * passed on between it and user space, as Qualcomm's own driver does.
 */

#include <linux/netlink.h>
#include <net/cfg80211.h>
#include <net/mac80211.h>
#include <net/netlink.h>

#include "apf.h"
#include "core.h"
#include "debug.h"
#include "nan.h"
#include "wmi.h"
#include "wmi-tlv.h"

/* What Qualcomm's own driver sends at most */
#define ATH10K_NAN_MAX_LEN		1536

#define ATH10K_NAN_VERSION		1

/* The host has gone, or the firmware */
#define ATH10K_NAN_REASON_SHUTDOWN	8197

enum ath10k_nan_msg {
	ATH10K_NAN_MSG_ENABLE_RESP	= 23,
	ATH10K_NAN_MSG_DISABLE_REQ	= 24,
	ATH10K_NAN_MSG_DISABLE_RESP	= 25,
	ATH10K_NAN_MSG_DISABLED		= 26,
};

#define ATH10K_NAN_HDR_VERSION		GENMASK(3, 0)
#define ATH10K_NAN_HDR_MSG		GENMASK(15, 4)

struct ath10k_nan_hdr {
	__le16 info;		/* ATH10K_NAN_HDR_ */
	__le16 len;		/* of the message, with this header */
	__le16 handle;
	__le16 transaction_id;
} __packed;

struct ath10k_nan_resp {
	struct ath10k_nan_hdr hdr;
	__le16 status;
	__le16 value;
} __packed;

static void ath10k_nan_put_hdr(struct ath10k_nan_hdr *hdr,
			       enum ath10k_nan_msg msg, u16 len)
{
	hdr->info = le16_encode_bits(ATH10K_NAN_VERSION,
				     ATH10K_NAN_HDR_VERSION) |
		    le16_encode_bits(msg, ATH10K_NAN_HDR_MSG);
	hdr->len = cpu_to_le16(len);
}

static bool ath10k_nan_hdr_valid(const struct ath10k_nan_hdr *hdr, u32 len)
{
	return len >= sizeof(*hdr) && le16_to_cpu(hdr->len) == len;
}

/* Send a message to the socket that uses NAN, if there is one */
static void ath10k_nan_send_event(struct ath10k *ar, const void *data, u32 len)
{
	struct sk_buff *skb;
	u32 portid;

	spin_lock_bh(&ar->data_lock);
	portid = ar->nan.portid;
	spin_unlock_bh(&ar->data_lock);

	if (!portid)
		return;

	skb = cfg80211_vendor_event_alloc_ucast(ar->hw->wiphy, NULL, portid,
						nla_total_size(len), 0,
						GFP_ATOMIC);
	if (!skb)
		return;

	if (nla_put(skb, ATH10K_NAN_ATTR_CMD_DATA, len, data)) {
		kfree_skb(skb);
		return;
	}

	cfg80211_vendor_event(skb, GFP_ATOMIC);
}

void ath10k_nan_event(struct ath10k *ar, const void *data, u32 len)
{
	const struct ath10k_nan_resp *resp = data;
	u16 msg;

	if (!ath10k_nan_hdr_valid(data, len)) {
		ath10k_warn(ar, "invalid nan event, len %u\n", len);
		return;
	}

	msg = le16_get_bits(resp->hdr.info, ATH10K_NAN_HDR_MSG);
	ath10k_dbg(ar, ATH10K_DBG_WMI, "nan event %u handle %u len %u\n",
		   msg, le16_to_cpu(resp->hdr.handle), len);

	switch (msg) {
	case ATH10K_NAN_MSG_ENABLE_RESP:
		if (len < sizeof(*resp) || resp->status)
			break;

		spin_lock_bh(&ar->data_lock);
		ar->nan.enabled = true;
		spin_unlock_bh(&ar->data_lock);
		break;
	case ATH10K_NAN_MSG_DISABLE_RESP:
		if (len < sizeof(*resp) || resp->status)
			break;
		fallthrough;
	case ATH10K_NAN_MSG_DISABLED:
		spin_lock_bh(&ar->data_lock);
		ar->nan.enabled = false;
		spin_unlock_bh(&ar->data_lock);
		break;
	default:
		break;
	}

	ath10k_nan_send_event(ar, data, len);
}

/* The firmware stops, and with it NAN: tell user space, as it wouldn't know */
void ath10k_nan_stop(struct ath10k *ar)
{
	struct ath10k_nan_resp msg = {
		.status = cpu_to_le16(ATH10K_NAN_REASON_SHUTDOWN),
	};
	bool enabled;

	spin_lock_bh(&ar->data_lock);
	enabled = ar->nan.enabled;
	ar->nan.enabled = false;
	spin_unlock_bh(&ar->data_lock);

	if (!enabled)
		return;

	ath10k_nan_put_hdr(&msg.hdr, ATH10K_NAN_MSG_DISABLED, sizeof(msg));
	ath10k_nan_send_event(ar, &msg, sizeof(msg));
}

static void ath10k_nan_disable_work(struct wiphy *wiphy,
				    struct wiphy_work *work)
{
	struct ath10k *ar = container_of(work, struct ath10k, nan.disable_work);
	struct ath10k_nan_hdr req = {};
	int ret;

	ath10k_nan_put_hdr(&req, ATH10K_NAN_MSG_DISABLE_REQ, sizeof(req));

	mutex_lock(&ar->conf_mutex);
	if (ar->state == ATH10K_STATE_ON) {
		ret = ath10k_wmi_tlv_nan_req(ar, &req, sizeof(req));
		if (ret)
			ath10k_warn(ar, "failed to disable nan: %d\n", ret);
	}
	mutex_unlock(&ar->conf_mutex);
}

static int ath10k_nan_netlink_notify(struct notifier_block *nb,
				     unsigned long state, void *data)
{
	struct ath10k *ar = container_of(nb, struct ath10k, nan.netlink_nb);
	const struct netlink_notify *notify = data;

	if (state != NETLINK_URELEASE || notify->protocol != NETLINK_GENERIC)
		return NOTIFY_DONE;

	spin_lock_bh(&ar->data_lock);
	if (ar->nan.portid == notify->portid) {
		ar->nan.portid = 0;
		/* Also if it isn't enabled yet, but is about to be */
		wiphy_work_queue(ar->hw->wiphy, &ar->nan.disable_work);
	}
	spin_unlock_bh(&ar->data_lock);

	return NOTIFY_DONE;
}

static const struct nla_policy ath10k_nan_policy[ATH10K_NAN_ATTR_MAX + 1] = {
	[ATH10K_NAN_ATTR_CMD_DATA] = { .type = NLA_BINARY,
				       .len = ATH10K_NAN_MAX_LEN },
};

static int ath10k_nan_doit(struct wiphy *wiphy, struct wireless_dev *wdev,
			   const void *data, int data_len)
{
	struct ieee80211_hw *hw = wiphy_to_ieee80211_hw(wiphy);
	u32 portid = cfg80211_vendor_cmd_get_sender(wiphy);
	struct nlattr *tb[ATH10K_NAN_ATTR_MAX + 1];
	const struct ath10k_nan_hdr *hdr;
	struct ath10k *ar = hw->priv;
	int ret;
	u32 len;

	ret = nla_parse(tb, ATH10K_NAN_ATTR_MAX, data, data_len,
			ath10k_nan_policy, NULL);
	if (ret)
		return ret;

	if (!tb[ATH10K_NAN_ATTR_CMD_DATA])
		return -EINVAL;

	hdr = nla_data(tb[ATH10K_NAN_ATTR_CMD_DATA]);
	len = nla_len(tb[ATH10K_NAN_ATTR_CMD_DATA]);
	if (!ath10k_nan_hdr_valid(hdr, len))
		return -EINVAL;

	/* Finish with a former user first */
	wiphy_work_flush(wiphy, &ar->nan.disable_work);

	mutex_lock(&ar->conf_mutex);

	if (ar->state != ATH10K_STATE_ON) {
		ret = -ENETDOWN;
		goto unlock;
	}

	spin_lock_bh(&ar->data_lock);
	if (!ar->nan.portid)
		ar->nan.portid = portid;
	else if (ar->nan.portid != portid)
		ret = -EBUSY;
	spin_unlock_bh(&ar->data_lock);
	if (ret)
		goto unlock;

	ath10k_dbg(ar, ATH10K_DBG_WMI, "nan request %lu handle %u len %u\n",
		   (unsigned long)le16_get_bits(hdr->info, ATH10K_NAN_HDR_MSG),
		   le16_to_cpu(hdr->handle), len);

	ret = ath10k_wmi_tlv_nan_req(ar, hdr, len);

unlock:
	mutex_unlock(&ar->conf_mutex);
	return ret;
}

const struct wiphy_vendor_command ath10k_nan_vendor_cmd = {
	.info = {
		.vendor_id = ATH10K_VENDOR_ID_QCA,
		.subcmd = ATH10K_VENDOR_SUBCMD_NAN,
	},
	.doit = ath10k_nan_doit,
	.policy = ath10k_nan_policy,
	.maxattr = ATH10K_NAN_ATTR_MAX,
};

static const struct nl80211_vendor_cmd_info ath10k_nan_vendor_event = {
	.vendor_id = ATH10K_VENDOR_ID_QCA,
	.subcmd = ATH10K_VENDOR_SUBCMD_NAN,
};

bool ath10k_nan_supported(struct ath10k *ar)
{
	return ar->running_fw->fw_file.wmi_op_version == ATH10K_FW_WMI_OP_VERSION_TLV &&
	       test_bit(WMI_SERVICE_NAN, ar->wmi.svc_map);
}

int ath10k_nan_register(struct ath10k *ar)
{
	if (!ath10k_nan_supported(ar))
		return 0;

	ar->hw->wiphy->vendor_events = &ath10k_nan_vendor_event;
	ar->hw->wiphy->n_vendor_events = 1;

	wiphy_work_init(&ar->nan.disable_work, ath10k_nan_disable_work);
	ar->nan.netlink_nb.notifier_call = ath10k_nan_netlink_notify;

	return netlink_register_notifier(&ar->nan.netlink_nb);
}

/* Before the wiphy goes away, which cancels the work */
void ath10k_nan_unregister(struct ath10k *ar)
{
	if (ar->nan.netlink_nb.notifier_call)
		netlink_unregister_notifier(&ar->nan.netlink_nb);
	ar->nan.netlink_nb.notifier_call = NULL;
}
