// SPDX-License-Identifier: ISC
/*
 * Android packet filter (APF)
 *
 * The firmware has an interpreter that runs a program of user space on each
 * received frame, and drops the frame if the program says so. This keeps
 * unwanted broadcast and multicast traffic from waking up the host.
 *
 * The program sees the frame in the format that the host has chosen for its
 * received frames. Programs are written for Ethernet frames, so the filter can
 * only be offered in that mode.
 */

#include <net/cfg80211.h>
#include <net/mac80211.h>
#include <net/netlink.h>

#include "core.h"
#include "debug.h"
#include "wmi.h"
#include "wmi-tlv.h"
#include "apf.h"

#define ATH10K_APF_TIMEOUT	HZ

/* A WMI command must fit in the 2048 bytes of a copy engine buffer */
#define ATH10K_APF_CHUNK_LEN	1024

/* Later versions have memory that outlasts a run of the program, and that the
 * host can read and write
 */
#define ATH10K_APF_VERSION_2	2

void ath10k_apf_event_capability(struct ath10k *ar, u32 version, u32 max_len)
{
	ath10k_dbg(ar, ATH10K_DBG_WMI,
		   "packet filter version %u max len %u\n", version, max_len);

	ar->apf.version = version;
	ar->apf.max_len = max_len;
	complete(&ar->apf.done);
}

void ath10k_apf_event_memory(struct ath10k *ar, u32 vdev_id, u32 offset,
			     const u8 *data, u32 len, bool more_data)
{
	struct ath10k_apf *apf = &ar->apf;

	spin_lock_bh(&ar->data_lock);

	/* the reader may have given up */
	if (!apf->read.buf || vdev_id != apf->read.vdev_id)
		goto unlock;

	if (offset < apf->read.offset ||
	    offset - apf->read.offset > apf->read.len ||
	    len > apf->read.len - (offset - apf->read.offset)) {
		ath10k_warn(ar, "unexpected packet filter memory at %u, len %u\n",
			    offset, len);
		goto unlock;
	}

	memcpy(apf->read.buf + (offset - apf->read.offset), data, len);

	if (!more_data)
		complete(&apf->done);

unlock:
	spin_unlock_bh(&ar->data_lock);
}

static int ath10k_apf_read(struct ath10k_vif *arvif, u8 *buf, u32 offset,
			   u32 len)
{
	struct ath10k *ar = arvif->ar;
	struct ath10k_apf *apf = &ar->apf;
	int ret, ret2;

	/* The interpreter mustn't run while its memory is accessed */
	ret = ath10k_wmi_tlv_bpf_set_enable(ar, arvif->vdev_id, false);
	if (ret)
		return ret;

	reinit_completion(&apf->done);

	spin_lock_bh(&ar->data_lock);
	apf->read.buf = buf;
	apf->read.vdev_id = arvif->vdev_id;
	apf->read.offset = offset;
	apf->read.len = len;
	spin_unlock_bh(&ar->data_lock);

	ret = ath10k_wmi_tlv_bpf_read_memory(ar, arvif->vdev_id, offset, len);
	if (!ret &&
	    !wait_for_completion_timeout(&apf->done, ATH10K_APF_TIMEOUT))
		ret = -ETIMEDOUT;

	spin_lock_bh(&ar->data_lock);
	apf->read.buf = NULL;
	spin_unlock_bh(&ar->data_lock);

	if (arvif->apf_enabled) {
		ret2 = ath10k_wmi_tlv_bpf_set_enable(ar, arvif->vdev_id, true);
		if (ret2) {
			arvif->apf_enabled = false;
			ret = ret ?: ret2;
		}
	}

	return ret;
}

static int ath10k_apf_write(struct ath10k_vif *arvif, const u8 *program,
			    u32 len)
{
	struct ath10k *ar = arvif->ar;
	u32 offset, chunk;
	int ret;

	ret = ath10k_wmi_tlv_bpf_set_enable(ar, arvif->vdev_id, false);
	if (ret)
		return ret;

	arvif->apf_enabled = false;

	if (!len)
		return 0;

	for (offset = 0; offset < len; offset += chunk) {
		chunk = min(len - offset, ATH10K_APF_CHUNK_LEN);

		ret = ath10k_wmi_tlv_bpf_write_memory(ar, arvif->vdev_id,
						      ar->apf.version, len,
						      offset, program + offset,
						      chunk);
		if (ret)
			return ret;
	}

	ret = ath10k_wmi_tlv_bpf_set_enable(ar, arvif->vdev_id, true);
	if (ret)
		return ret;

	arvif->apf_enabled = true;

	return 0;
}

static int ath10k_apf_set_instructions(struct ath10k_vif *arvif,
				       const u8 *program, u32 len)
{
	struct ath10k *ar = arvif->ar;
	u32 offset, chunk;
	int ret;

	if (!arvif->is_up)
		return -ENOTCONN;

	if (!len)
		return ath10k_wmi_tlv_bpf_set_instructions(ar, arvif->vdev_id,
							   0, 0, NULL, 0);

	for (offset = 0; offset < len; offset += chunk) {
		chunk = min(len - offset, ATH10K_APF_CHUNK_LEN);

		ret = ath10k_wmi_tlv_bpf_set_instructions(ar, arvif->vdev_id,
							  len, offset,
							  program + offset,
							  chunk);
		if (ret)
			return ret;
	}

	return 0;
}

static int ath10k_apf_cmd_get(struct ath10k *ar)
{
	struct sk_buff *skb;

	skb = cfg80211_vendor_cmd_alloc_reply_skb(ar->hw->wiphy,
						  2 * nla_total_size(sizeof(u32)));
	if (!skb)
		return -ENOMEM;

	if (nla_put_u32(skb, ATH10K_PACKET_FILTER_ATTR_VERSION,
			ar->apf.version) ||
	    nla_put_u32(skb, ATH10K_PACKET_FILTER_ATTR_SIZE,
			ar->apf.max_len)) {
		kfree_skb(skb);
		return -ENOBUFS;
	}

	return cfg80211_vendor_cmd_reply(skb);
}

static int ath10k_apf_cmd_set(struct ath10k_vif *arvif, struct nlattr **tb)
{
	struct nlattr *program = tb[ATH10K_PACKET_FILTER_ATTR_PROGRAM];
	struct ath10k *ar = arvif->ar;
	u32 len = program ? nla_len(program) : 0;

	if (len > ar->apf.max_len)
		return -E2BIG;

	if (ar->apf.version > ATH10K_APF_VERSION_2)
		return ath10k_apf_write(arvif, len ? nla_data(program) : NULL,
					len);

	return ath10k_apf_set_instructions(arvif,
					   len ? nla_data(program) : NULL, len);
}

static int ath10k_apf_cmd_read(struct ath10k_vif *arvif, struct nlattr **tb)
{
	struct ath10k *ar = arvif->ar;
	struct sk_buff *skb;
	u32 offset, len;
	int ret;
	u8 *buf;

	if (ar->apf.version <= ATH10K_APF_VERSION_2)
		return -EOPNOTSUPP;

	if (!tb[ATH10K_PACKET_FILTER_ATTR_CURRENT_OFFSET] ||
	    !tb[ATH10K_PACKET_FILTER_ATTR_SIZE])
		return -EINVAL;

	offset = nla_get_u32(tb[ATH10K_PACKET_FILTER_ATTR_CURRENT_OFFSET]);
	len = nla_get_u32(tb[ATH10K_PACKET_FILTER_ATTR_SIZE]);
	if (!len || offset > ar->apf.max_len || len > ar->apf.max_len - offset)
		return -EINVAL;

	buf = kzalloc(len, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	ret = ath10k_apf_read(arvif, buf, offset, len);
	if (ret)
		goto out;

	skb = cfg80211_vendor_cmd_alloc_reply_skb(ar->hw->wiphy,
						  nla_total_size(len));
	if (!skb) {
		ret = -ENOMEM;
		goto out;
	}

	if (nla_put(skb, ATH10K_PACKET_FILTER_ATTR_PROGRAM, len, buf)) {
		kfree_skb(skb);
		ret = -ENOBUFS;
		goto out;
	}

	ret = cfg80211_vendor_cmd_reply(skb);

out:
	kfree(buf);
	return ret;
}

static const struct nla_policy
ath10k_apf_policy[ATH10K_PACKET_FILTER_ATTR_MAX + 1] = {
	[ATH10K_PACKET_FILTER_ATTR_SUBCMD] = { .type = NLA_U32 },
	[ATH10K_PACKET_FILTER_ATTR_VERSION] = { .type = NLA_REJECT },
	[ATH10K_PACKET_FILTER_ATTR_SIZE] = { .type = NLA_U32 },
	[ATH10K_PACKET_FILTER_ATTR_CURRENT_OFFSET] = { .type = NLA_U32 },
	[ATH10K_PACKET_FILTER_ATTR_PROGRAM] = { .type = NLA_BINARY },
};

static int ath10k_apf_doit(struct wiphy *wiphy, struct wireless_dev *wdev,
			   const void *data, int data_len)
{
	struct ieee80211_hw *hw = wiphy_to_ieee80211_hw(wiphy);
	struct nlattr *tb[ATH10K_PACKET_FILTER_ATTR_MAX + 1];
	struct ath10k *ar = hw->priv;
	struct ath10k_vif *arvif;
	struct ieee80211_vif *vif;
	u32 subcmd;
	int ret;

	ret = nla_parse(tb, ATH10K_PACKET_FILTER_ATTR_MAX, data, data_len,
			ath10k_apf_policy, NULL);
	if (ret)
		return ret;

	if (!tb[ATH10K_PACKET_FILTER_ATTR_SUBCMD])
		return -EINVAL;

	subcmd = nla_get_u32(tb[ATH10K_PACKET_FILTER_ATTR_SUBCMD]);
	if (subcmd == ATH10K_PACKET_FILTER_GET)
		return ath10k_apf_cmd_get(ar);

	/* NULL if the interface is down */
	vif = wdev_to_ieee80211_vif(wdev);
	if (!vif)
		return -ENETDOWN;

	if (vif->type != NL80211_IFTYPE_STATION)
		return -EOPNOTSUPP;

	arvif = (void *)vif->drv_priv;

	mutex_lock(&ar->conf_mutex);

	if (ar->state != ATH10K_STATE_ON) {
		ret = -ENETDOWN;
		goto unlock;
	}

	switch (subcmd) {
	case ATH10K_PACKET_FILTER_SET:
		ret = ath10k_apf_cmd_set(arvif, tb);
		break;
	case ATH10K_PACKET_FILTER_READ:
		ret = ath10k_apf_cmd_read(arvif, tb);
		break;
	default:
		ret = -EOPNOTSUPP;
		break;
	}

unlock:
	mutex_unlock(&ar->conf_mutex);
	return ret;
}

const struct wiphy_vendor_command ath10k_apf_vendor_cmd = {
	.info = {
		.vendor_id = ATH10K_VENDOR_ID_QCA,
		.subcmd = ATH10K_VENDOR_SUBCMD_PACKET_FILTER,
	},
	.flags = WIPHY_VENDOR_CMD_NEED_WDEV |
		 WIPHY_VENDOR_CMD_NEED_NETDEV,
	.doit = ath10k_apf_doit,
	.policy = ath10k_apf_policy,
	.maxattr = ATH10K_PACKET_FILTER_ATTR_MAX,
};

/* As Qualcomm's own driver does: while the host is awake, the filter always
 * runs on broadcast and multicast frames, and on unicast frames unless the
 * throughput is high.
 */
void ath10k_apf_vdev_init(struct ath10k_vif *arvif)
{
	struct ath10k *ar = arvif->ar;
	int ret;

	if (!ar->apf.version)
		return;

	ret = ath10k_wmi_tlv_bpf_set_active_mode(ar, arvif->vdev_id,
						 WMI_TLV_BPF_ACTIVE_MODE_FORCE_ENABLE,
						 WMI_TLV_BPF_ACTIVE_MODE_ADAPTIVE);
	if (ret)
		ath10k_warn(ar, "failed to set packet filter mode on vdev %i: %d\n",
			    arvif->vdev_id, ret);
}

/* Ask the firmware for its capability, once */
void ath10k_apf_start(struct ath10k *ar)
{
	int ret;

	if (ar->running_fw->fw_file.wmi_op_version != ATH10K_FW_WMI_OP_VERSION_TLV ||
	    !test_bit(WMI_SERVICE_BPF_OFFLOAD, ar->wmi.svc_map) ||
	    ar->wmi.rx_decap_mode != ATH10K_HW_TXRX_ETHERNET ||
	    ar->apf.version)
		return;

	reinit_completion(&ar->apf.done);

	ret = ath10k_wmi_tlv_bpf_get_capability(ar);
	if (!ret &&
	    !wait_for_completion_timeout(&ar->apf.done, ATH10K_APF_TIMEOUT))
		ret = -ETIMEDOUT;
	if (ret)
		ath10k_warn(ar, "failed to get the packet filter capability: %d\n",
			    ret);
}
