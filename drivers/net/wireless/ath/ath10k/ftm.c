// SPDX-License-Identifier: ISC
/*
 * Fine timing measurement (802.11mc), as the initiator
 *
 * The firmware exchanges the frames with a peer, on the peer's channel, and
 * reports the time stamps of each. Its messages for this aren't part of WMI,
 * which only carries them, and have TLVs of their own.
 */

#include <linux/math64.h>
#include <net/cfg80211.h>
#include <net/mac80211.h>

#include "core.h"
#include "debug.h"
#include "mac.h"
#include "wmi.h"
#include "wmi-tlv.h"
#include "ftm.h"

#define ATH10K_FTM_CAPABILITY_TIMEOUT	HZ

/* Peers are measured one after another, so this only limits the time that a
 * request can take
 */
#define ATH10K_FTM_MAX_PEERS		10
#define ATH10K_FTM_MAX_FRAMES		31
#define ATH10K_FTM_DEFAULT_FRAMES	8

/* For a peer's frames once the firmware is on its channel, as Qualcomm's own
 * software has it, and for the whole of a peer, with the firmware's other work
 */
#define ATH10K_FTM_PEER_TIME_MS		50
#define ATH10K_FTM_PEER_TIMEOUT_MS	450

#define ATH10K_FTM_VERSION		0x01000000

enum ath10k_ftm_msg {
	ATH10K_FTM_MSG_CAPABILITY_REQ		= 1,
	ATH10K_FTM_MSG_CAPABILITY_RESP		= 2,
	ATH10K_FTM_MSG_MEASUREMENT_REQ		= 3,
	ATH10K_FTM_MSG_MEASUREMENT_RESP		= 4,
	ATH10K_FTM_MSG_ERROR_REPORT		= 5,
};

enum ath10k_ftm_tag {
	ATH10K_FTM_TAG_LIST_START		= 0x10,
	ATH10K_FTM_TAG_LIST_END			= 0x11,
	ATH10K_FTM_TAG_ARRAY_U8			= 0x12,
	ATH10K_FTM_TAG_REQ_HEAD			= 0x20,
	ATH10K_FTM_TAG_RESP_HEAD		= 0x21,
	ATH10K_FTM_TAG_CAPABILITY_REQ_HEAD	= 0x22,
	ATH10K_FTM_TAG_CAPABILITY		= 0x24,
	ATH10K_FTM_TAG_MEAS_REQ_HEAD		= 0x25,
	ATH10K_FTM_TAG_CHANNEL			= 0x26,
	ATH10K_FTM_TAG_CHANNEL_REQ		= 0x27,
	ATH10K_FTM_TAG_PEER_REQ			= 0x28,
	ATH10K_FTM_TAG_MEAS_RESP_HEAD		= 0x29,
	ATH10K_FTM_TAG_PEER_RESP		= 0x2a,
	ATH10K_FTM_TAG_FRAME			= 0x2b,
};

enum ath10k_ftm_status {
	ATH10K_FTM_STATUS_BUSY			= 2,
	ATH10K_FTM_STATUS_TX_ERROR		= 6,
	ATH10K_FTM_STATUS_FRAME_TIMEOUT		= 7,
	ATH10K_FTM_STATUS_TIMEOUT		= 9,
	ATH10K_FTM_STATUS_REQUEST_TX_ERROR	= 11,
	ATH10K_FTM_STATUS_SUCCESS		= 19,
	ATH10K_FTM_STATUS_VOIP			= 28,
};

/* Like struct wmi_tlv, but with a length that includes this header */
struct ath10k_ftm_tlv {
	__le16 len;
	__le16 tag;
} __packed;

struct ath10k_ftm_req_head {
	struct ath10k_ftm_tlv tlv;
	__le32 msg;
	__le32 req_id;
} __packed;

struct ath10k_ftm_capability_req {
	struct ath10k_ftm_req_head head;
	struct ath10k_ftm_tlv tlv;
	__le32 version;
	__le32 services;
} __packed;

struct ath10k_ftm_capability {
	struct ath10k_ftm_tlv tlv;
#define ATH10K_FTM_RANGING_11MC		BIT(1)
	u8 ranging_types;
	u8 frame_types;
	u8 max_peers;
	u8 max_frames;
	u8 max_channels;
	/* enum ath10k_ftm_bw */
	u8 max_bw;
	/* BIT(enum ath10k_ftm_preamble) */
	u8 preambles;
	u8 report_types;
	__le32 info;
} __packed;

enum ath10k_ftm_bw {
	ATH10K_FTM_BW_20,
	ATH10K_FTM_BW_40,
	ATH10K_FTM_BW_80,
};

enum ath10k_ftm_preamble {
	ATH10K_FTM_PREAMBLE_LEGACY	= 0,
	ATH10K_FTM_PREAMBLE_HT		= 2,
	ATH10K_FTM_PREAMBLE_VHT		= 3,
};

#define ATH10K_FTM_CONTROL_FRAME_TYPE		GENMASK(2, 0)
#define ATH10K_FTM_CONTROL_TX_CHAINS		GENMASK(6, 3)
#define ATH10K_FTM_CONTROL_RX_CHAINS		GENMASK(10, 7)
#define ATH10K_FTM_CONTROL_BW			GENMASK(14, 12)
#define ATH10K_FTM_CONTROL_PREAMBLE		GENMASK(16, 15)
#define ATH10K_FTM_CONTROL_RETRIES		GENMASK(20, 17)
#define ATH10K_FTM_CONTROL_RATE			GENMASK(28, 21)

/* 802.11mc's, rather than a null frame that any peer acknowledges */
#define ATH10K_FTM_FRAME_TYPE_TMR		2
/* The lowest OFDM rate */
#define ATH10K_FTM_LEGACY_RATE			3

#define ATH10K_FTM_MEAS_VDEV_TYPE		GENMASK(3, 0)
#define ATH10K_FTM_MEAS_NUM_FRAMES		GENMASK(11, 4)
#define ATH10K_FTM_MEAS_TIMEOUT			GENMASK(19, 12)
#define ATH10K_FTM_MEAS_REPORT_TYPE		GENMASK(23, 20)

/* One event for the peer, with all of its frames */
#define ATH10K_FTM_REPORT_TYPE_AGGREGATE	2

#define ATH10K_FTM_PARAM_ASAP			BIT(0)
#define ATH10K_FTM_PARAM_LCI			BIT(1)
#define ATH10K_FTM_PARAM_CIVICLOC		BIT(2)
#define ATH10K_FTM_PARAM_NUM_BURSTS_EXP		GENMASK(7, 4)
#define ATH10K_FTM_PARAM_BURST_DURATION		GENMASK(11, 8)
#define ATH10K_FTM_PARAM_BURST_PERIOD		GENMASK(27, 12)

struct ath10k_ftm_peer_req {
	struct ath10k_ftm_tlv tlv;
	__le32 control;
	__le32 meas;
	struct wmi_mac_addr addr;
	/* address to look for in the answers */
	struct wmi_mac_addr bssid;
	__le32 params;
	__le32 params2;
} __packed;

/* The firmware takes lists of channels and of their peers, of which this has
 * one each
 */
struct ath10k_ftm_meas_req {
	struct ath10k_ftm_req_head head;
	struct ath10k_ftm_tlv meas_tlv;
	u8 num_channels;
	u8 rsvd0[3];
	struct ath10k_ftm_tlv channels_start;
	struct ath10k_ftm_tlv channel_tlv;
	struct wmi_channel channel;
	struct ath10k_ftm_tlv channel_req_tlv;
	u8 num_peers;
	u8 rsvd1[3];
	struct ath10k_ftm_tlv peers_start;
	struct ath10k_ftm_peer_req peer;
	struct ath10k_ftm_tlv peers_end;
	struct ath10k_ftm_tlv channels_end;
} __packed;

#define ATH10K_FTM_RESP_REQ_ID			GENMASK(15, 0)
#define ATH10K_FTM_RESP_STATUS			GENMASK(23, 16)

#define ATH10K_FTM_RESP_MORE_FRAGS		BIT(0)
#define ATH10K_FTM_RESP_FRAG_IDX		GENMASK(5, 1)
#define ATH10K_FTM_RESP_FRAG_LEN		GENMASK(17, 6)

struct ath10k_ftm_resp_head {
	struct ath10k_ftm_tlv tlv;
	__le32 msg;
	__le32 info;
	__le32 frag;
} __packed;

#define ATH10K_FTM_PEER_MEAS_TYPE		GENMASK(10, 8)
#define ATH10K_FTM_MEAS_TYPE_11MC		2

#define ATH10K_FTM_PEER_NUM_ATTEMPTS		GENMASK(15, 0)

#define ATH10K_FTM_PEER_NUM_FRAMES		GENMASK(7, 0)
#define ATH10K_FTM_PEER_RETRY_AFTER		GENMASK(15, 8)
#define ATH10K_FTM_PEER_NUM_IES			GENMASK(31, 24)

struct ath10k_ftm_peer_resp {
	struct ath10k_ftm_tlv tlv;
	struct wmi_mac_addr addr;
	__le32 control;
	__le32 result1;
	__le32 result2;
	__le32 burst_idx;
	/* followed by the TSF of its start in some versions */
} __packed;

/* When the peer sent a frame (T1), when it got here (T2), and how long after
 * each the acknowledgment was sent (T3) and got to the peer (T4), the last two
 * in picoseconds
 */
struct ath10k_ftm_frame {
	struct ath10k_ftm_tlv tlv;
	__le32 rssi;
	__le32 t1[2];
	__le32 t2[2];
	__le32 t3_del;
	__le32 t4_del;
	__le32 tx_rate;
	/* in units of 100 kbit/s, as the next one */
	__le32 tx_bitrate;
	__le32 rx_rate;
	__le32 rx_bitrate;
	__le32 max_error;
} __packed;

/* The firmware's signal strengths are relative to this one, in dBm */
#define ATH10K_FTM_RSSI_BASE			(-100)

struct ath10k_ftm_parse {
	const struct ath10k_ftm_peer_resp *peer;
	const u8 *ies;
	u32 ies_len;

	u32 num_frames;
	s32 rtt[ATH10K_FTM_MAX_FRAMES];
	s32 rssi_sum;
	s32 rssi_min;
	s32 rssi_max;
	u32 tx_bitrate;
	u32 rx_bitrate;
};

static void ath10k_ftm_put_tlv(struct ath10k_ftm_tlv *tlv,
			       enum ath10k_ftm_tag tag, u16 len)
{
	tlv->tag = cpu_to_le16(tag);
	tlv->len = cpu_to_le16(len);
}

static void ath10k_ftm_put_head(struct ath10k_ftm_req_head *head,
				enum ath10k_ftm_msg msg, u16 req_id)
{
	ath10k_ftm_put_tlv(&head->tlv, ATH10K_FTM_TAG_REQ_HEAD, sizeof(*head));
	head->msg = cpu_to_le32(msg);
	head->req_id = cpu_to_le32(req_id);
}

/* Returns the TLV at @pos if it is whole, and moves @pos behind it */
static const struct ath10k_ftm_tlv *ath10k_ftm_next_tlv(const u8 **pos,
							const u8 *end)
{
	const struct ath10k_ftm_tlv *tlv = (const void *)*pos;
	u16 len;

	if (end - *pos < sizeof(*tlv))
		return NULL;

	len = le16_to_cpu(tlv->len);
	if (len < sizeof(*tlv) || len > end - *pos)
		return NULL;

	*pos += len;

	return tlv;
}

static void ath10k_ftm_set_capability(struct ath10k *ar, const u8 *pos,
				      const u8 *end)
{
	struct cfg80211_pmsr_capabilities *capa = &ar->ftm.capa;
	const struct ath10k_ftm_capability *fw = NULL;
	const struct ath10k_ftm_tlv *tlv;

	while ((tlv = ath10k_ftm_next_tlv(&pos, end))) {
		if (le16_to_cpu(tlv->tag) == ATH10K_FTM_TAG_CAPABILITY &&
		    le16_to_cpu(tlv->len) >= sizeof(*fw)) {
			fw = (const void *)tlv;
			break;
		}
	}

	if (!fw)
		return;

	ath10k_dbg(ar, ATH10K_DBG_WMI,
		   "ftm capability ranging 0x%x frames 0x%x peers %u frames %u channels %u bw %u preambles 0x%x reports 0x%x info 0x%x\n",
		   fw->ranging_types, fw->frame_types, fw->max_peers,
		   fw->max_frames, fw->max_channels, fw->max_bw, fw->preambles,
		   fw->report_types, le32_to_cpu(fw->info));

	if (!(fw->ranging_types & ATH10K_FTM_RANGING_11MC))
		return;

	if (fw->preambles & BIT(ATH10K_FTM_PREAMBLE_LEGACY))
		capa->ftm.preambles |= BIT(NL80211_PREAMBLE_LEGACY);
	if (fw->preambles & BIT(ATH10K_FTM_PREAMBLE_HT))
		capa->ftm.preambles |= BIT(NL80211_PREAMBLE_HT);
	if (fw->preambles & BIT(ATH10K_FTM_PREAMBLE_VHT))
		capa->ftm.preambles |= BIT(NL80211_PREAMBLE_VHT);
	if (!capa->ftm.preambles)
		return;

	capa->ftm.bandwidths = BIT(NL80211_CHAN_WIDTH_20_NOHT) |
			       BIT(NL80211_CHAN_WIDTH_20);
	if (fw->max_bw >= ATH10K_FTM_BW_40)
		capa->ftm.bandwidths |= BIT(NL80211_CHAN_WIDTH_40);
	if (fw->max_bw >= ATH10K_FTM_BW_80)
		capa->ftm.bandwidths |= BIT(NL80211_CHAN_WIDTH_80);

	capa->max_peers = ATH10K_FTM_MAX_PEERS;
	capa->ftm.max_ftms_per_burst = ATH10K_FTM_MAX_FRAMES;
	if (fw->max_frames)
		capa->ftm.max_ftms_per_burst = min(fw->max_frames,
						   ATH10K_FTM_MAX_FRAMES);
	/* The aggregated report doesn't tell the bursts apart */
	capa->ftm.max_bursts_exponent = 0;
	capa->ftm.asap = 1;
	capa->ftm.non_asap = 1;
	capa->ftm.request_lci = 1;
	capa->ftm.request_civicloc = 1;
	capa->ftm.supported = 1;
}

/* An event of the firmware, from its interrupt handler */
void ath10k_ftm_event(struct ath10k *ar, const void *data, u32 len)
{
	const struct ath10k_ftm_resp_head *head = data;
	struct sk_buff *skb;
	u32 head_len, msg;

	/* The head may have more fields than the known ones */
	if (len < sizeof(*head) ||
	    le16_to_cpu(head->tlv.tag) != ATH10K_FTM_TAG_RESP_HEAD ||
	    le16_to_cpu(head->tlv.len) < sizeof(*head) ||
	    le16_to_cpu(head->tlv.len) > len) {
		ath10k_warn(ar, "invalid ftm event, len %u: %*ph\n", len,
			    min_t(int, len, 64), data);
		return;
	}

	head_len = le16_to_cpu(head->tlv.len);
	msg = le32_to_cpu(head->msg);
	ath10k_dbg(ar, ATH10K_DBG_WMI, "ftm event %u info 0x%x frag 0x%x len %u\n",
		   msg, le32_to_cpu(head->info), le32_to_cpu(head->frag), len);

	switch (msg) {
	case ATH10K_FTM_MSG_CAPABILITY_RESP:
		/* Only asked for before the device is registered, and nobody
		 * may change it after that
		 */
		if (!test_bit(ATH10K_FLAG_CORE_REGISTERED, &ar->dev_flags) &&
		    !ar->ftm.capa.ftm.supported)
			ath10k_ftm_set_capability(ar, data + head_len,
						  data + len);
		complete(&ar->ftm.done);
		break;
	case ATH10K_FTM_MSG_MEASUREMENT_RESP:
	case ATH10K_FTM_MSG_ERROR_REPORT:
		if (!ar->ftm.capa.ftm.supported)
			break;

		skb = dev_alloc_skb(len);
		if (!skb)
			break;

		skb_put_data(skb, head, sizeof(*head));
		skb_put_data(skb, data + head_len, len - head_len);
		skb_queue_tail(&ar->ftm.events, skb);
		wiphy_work_queue(ar->hw->wiphy, &ar->ftm.event_work);
		break;
	default:
		break;
	}
}

static int ath10k_ftm_send_req(struct ath10k *ar,
			       const struct cfg80211_pmsr_request_peer *peer)
{
	const struct cfg80211_chan_def *def = &peer->chandef;
	struct wmi_channel_arg arg = {
		.freq = def->chan->center_freq,
		.band_center_freq1 = def->center_freq1,
		.band_center_freq2 = def->center_freq2,
		.passive = def->chan->flags & IEEE80211_CHAN_NO_IR,
		.chan_radar = def->chan->flags & IEEE80211_CHAN_RADAR,
		/* in units of 0.5 dBm */
		.max_power = def->chan->max_power * 2,
		.max_reg_power = def->chan->max_reg_power * 2,
		.max_antenna_gain = def->chan->max_antenna_gain,
		.mode = ath10k_mac_chandef_to_phymode(def),
	};
	u32 control, meas, params, preamble, bw, num_frames;
	struct ath10k_ftm_meas_req *req;
	int ret;

	switch (def->width) {
	case NL80211_CHAN_WIDTH_20_NOHT:
	case NL80211_CHAN_WIDTH_20:
		bw = ATH10K_FTM_BW_20;
		break;
	case NL80211_CHAN_WIDTH_40:
		bw = ATH10K_FTM_BW_40;
		break;
	case NL80211_CHAN_WIDTH_80:
		bw = ATH10K_FTM_BW_80;
		break;
	default:
		return -EINVAL;
	}

	switch (peer->ftm.preamble) {
	case NL80211_PREAMBLE_LEGACY:
		preamble = ATH10K_FTM_PREAMBLE_LEGACY;
		break;
	case NL80211_PREAMBLE_HT:
		preamble = ATH10K_FTM_PREAMBLE_HT;
		break;
	case NL80211_PREAMBLE_VHT:
		preamble = ATH10K_FTM_PREAMBLE_VHT;
		break;
	default:
		return -EINVAL;
	}

	control = u32_encode_bits(ATH10K_FTM_FRAME_TYPE_TMR,
				  ATH10K_FTM_CONTROL_FRAME_TYPE) |
		  u32_encode_bits(BIT(0), ATH10K_FTM_CONTROL_TX_CHAINS) |
		  u32_encode_bits(BIT(0), ATH10K_FTM_CONTROL_RX_CHAINS) |
		  u32_encode_bits(bw, ATH10K_FTM_CONTROL_BW) |
		  u32_encode_bits(preamble, ATH10K_FTM_CONTROL_PREAMBLE) |
		  u32_encode_bits(min(peer->ftm.ftmr_retries, 15),
				  ATH10K_FTM_CONTROL_RETRIES);
	if (preamble == ATH10K_FTM_PREAMBLE_LEGACY)
		control |= u32_encode_bits(ATH10K_FTM_LEGACY_RATE,
					   ATH10K_FTM_CONTROL_RATE);

	num_frames = peer->ftm.ftms_per_burst ?:
		     min(ATH10K_FTM_DEFAULT_FRAMES,
			 ar->ftm.capa.ftm.max_ftms_per_burst);
	meas = u32_encode_bits(WMI_VDEV_TYPE_STA, ATH10K_FTM_MEAS_VDEV_TYPE) |
	       u32_encode_bits(num_frames, ATH10K_FTM_MEAS_NUM_FRAMES) |
	       u32_encode_bits(ATH10K_FTM_PEER_TIME_MS,
			       ATH10K_FTM_MEAS_TIMEOUT) |
	       u32_encode_bits(ATH10K_FTM_REPORT_TYPE_AGGREGATE,
			       ATH10K_FTM_MEAS_REPORT_TYPE);

	params = u32_encode_bits(peer->ftm.num_bursts_exp,
				 ATH10K_FTM_PARAM_NUM_BURSTS_EXP) |
		 u32_encode_bits(peer->ftm.burst_duration,
				 ATH10K_FTM_PARAM_BURST_DURATION) |
		 u32_encode_bits(peer->ftm.burst_period,
				 ATH10K_FTM_PARAM_BURST_PERIOD);
	if (peer->ftm.asap)
		params |= ATH10K_FTM_PARAM_ASAP;
	if (peer->ftm.request_lci)
		params |= ATH10K_FTM_PARAM_LCI;
	if (peer->ftm.request_civicloc)
		params |= ATH10K_FTM_PARAM_CIVICLOC;

	req = kzalloc_obj(*req);
	if (!req)
		return -ENOMEM;

	ath10k_ftm_put_head(&req->head, ATH10K_FTM_MSG_MEASUREMENT_REQ,
			    ar->ftm.req_id);

	ath10k_ftm_put_tlv(&req->meas_tlv, ATH10K_FTM_TAG_MEAS_REQ_HEAD,
			   offsetof(struct ath10k_ftm_meas_req, channels_start) -
			   offsetof(struct ath10k_ftm_meas_req, meas_tlv));
	req->num_channels = 1;

	ath10k_ftm_put_tlv(&req->channels_start, ATH10K_FTM_TAG_LIST_START,
			   sizeof(req->channels_start));
	ath10k_ftm_put_tlv(&req->channel_tlv, ATH10K_FTM_TAG_CHANNEL,
			   sizeof(req->channel_tlv) + sizeof(req->channel));
	ath10k_wmi_put_wmi_channel(ar, &req->channel, &arg);

	ath10k_ftm_put_tlv(&req->channel_req_tlv, ATH10K_FTM_TAG_CHANNEL_REQ,
			   offsetof(struct ath10k_ftm_meas_req, peers_start) -
			   offsetof(struct ath10k_ftm_meas_req, channel_req_tlv));
	req->num_peers = 1;

	ath10k_ftm_put_tlv(&req->peers_start, ATH10K_FTM_TAG_LIST_START,
			   sizeof(req->peers_start));
	ath10k_ftm_put_tlv(&req->peer.tlv, ATH10K_FTM_TAG_PEER_REQ,
			   sizeof(req->peer));
	req->peer.control = cpu_to_le32(control);
	req->peer.meas = cpu_to_le32(meas);
	ether_addr_copy(req->peer.addr.addr, peer->addr);
	ether_addr_copy(req->peer.bssid.addr, peer->addr);
	req->peer.params = cpu_to_le32(params);
	ath10k_ftm_put_tlv(&req->peers_end, ATH10K_FTM_TAG_LIST_END,
			   sizeof(req->peers_end));
	ath10k_ftm_put_tlv(&req->channels_end, ATH10K_FTM_TAG_LIST_END,
			   sizeof(req->channels_end));

	ath10k_dbg(ar, ATH10K_DBG_WMI,
		   "ftm request %u peer %pM freq %u control 0x%x meas 0x%x params 0x%x\n",
		   ar->ftm.req_id, peer->addr, arg.freq, control, meas, params);

	ret = ath10k_wmi_tlv_oem_req(ar, req, sizeof(*req));
	kfree(req);

	return ret;
}

static void ath10k_ftm_reset(struct ath10k *ar)
{
	struct ath10k_ftm *ftm = &ar->ftm;

	lockdep_assert_wiphy(ar->hw->wiphy);

	wiphy_work_cancel(ar->hw->wiphy, &ftm->measure_work);
	wiphy_delayed_work_cancel(ar->hw->wiphy, &ftm->timeout_work);
	kfree_skb(ftm->frag);
	ftm->frag = NULL;
	ftm->req = NULL;
	ftm->wdev = NULL;
}

/* Report @result, or a failure, for the current peer */
static void ath10k_ftm_report(struct ath10k *ar,
			      struct cfg80211_pmsr_result *result)
{
	struct ath10k_ftm *ftm = &ar->ftm;

	lockdep_assert_wiphy(ar->hw->wiphy);

	ether_addr_copy(result->addr, ftm->req->peers[ftm->peer_idx].addr);
	result->type = NL80211_PMSR_TYPE_FTM;
	result->host_time = ktime_get_boottime_ns();
	result->final = 1;

	cfg80211_pmsr_report(ftm->wdev, ftm->req, result, GFP_KERNEL);
}

static void ath10k_ftm_report_failure(struct ath10k *ar,
				      enum nl80211_peer_measurement_status status)
{
	struct cfg80211_pmsr_result result = {
		.status = status,
		.ftm.burst_index = -1,
	};

	ath10k_ftm_report(ar, &result);
}

/* Measure the current peer, or else the first one after it that can be, or
 * complete the request
 */
static void ath10k_ftm_measure(struct ath10k *ar)
{
	struct ath10k_ftm *ftm = &ar->ftm;
	struct cfg80211_pmsr_request *req = ftm->req;
	struct wireless_dev *wdev = ftm->wdev;
	int ret;

	lockdep_assert_wiphy(ar->hw->wiphy);

	kfree_skb(ftm->frag);
	ftm->frag = NULL;

	for (; ftm->peer_idx < req->n_peers; ftm->peer_idx++) {
		/* so that late answers for other peers are told apart */
		ftm->req_id++;

		ret = ath10k_ftm_send_req(ar, &req->peers[ftm->peer_idx]);
		if (!ret) {
			wiphy_delayed_work_queue(ar->hw->wiphy,
						 &ftm->timeout_work,
						 msecs_to_jiffies(ATH10K_FTM_PEER_TIMEOUT_MS));
			return;
		}

		ath10k_warn(ar, "failed to send ftm request: %d\n", ret);
		ath10k_ftm_report_failure(ar, NL80211_PMSR_STATUS_FAILURE);
	}

	ath10k_ftm_reset(ar);
	cfg80211_pmsr_complete(wdev, req, GFP_KERNEL);
}

static void ath10k_ftm_measure_next(struct ath10k *ar)
{
	wiphy_delayed_work_cancel(ar->hw->wiphy, &ar->ftm.timeout_work);
	ar->ftm.peer_idx++;
	ath10k_ftm_measure(ar);
}

static void ath10k_ftm_measure_work(struct wiphy *wiphy,
				    struct wiphy_work *work)
{
	struct ath10k *ar = container_of(work, struct ath10k, ftm.measure_work);

	if (ar->ftm.req)
		ath10k_ftm_measure(ar);
}

static void ath10k_ftm_timeout_work(struct wiphy *wiphy,
				    struct wiphy_work *work)
{
	struct ath10k *ar = container_of(work, struct ath10k,
					 ftm.timeout_work.work);

	if (!ar->ftm.req)
		return;

	ath10k_dbg(ar, ATH10K_DBG_WMI, "ftm request %u timed out\n",
		   ar->ftm.req_id);
	ath10k_ftm_report_failure(ar, NL80211_PMSR_STATUS_TIMEOUT);
	ath10k_ftm_measure_next(ar);
}

static void ath10k_ftm_parse_frame(struct ath10k_ftm_parse *parse,
				   const struct ath10k_ftm_frame *frame)
{
	u32 t3_del = le32_to_cpu(frame->t3_del);
	u32 t4_del = le32_to_cpu(frame->t4_del);
	s32 rssi;

	/* A frame of a measurement that failed */
	if (!t3_del && !t4_del)
		return;

	if (parse->num_frames == ARRAY_SIZE(parse->rtt))
		return;

	rssi = (s8)le32_to_cpu(frame->rssi) + ATH10K_FTM_RSSI_BASE;
	if (!parse->num_frames) {
		parse->rssi_min = rssi;
		parse->rssi_max = rssi;
	}
	parse->rssi_min = min(parse->rssi_min, rssi);
	parse->rssi_max = max(parse->rssi_max, rssi);
	parse->rssi_sum += rssi;
	parse->tx_bitrate = le32_to_cpu(frame->tx_bitrate);
	parse->rx_bitrate = le32_to_cpu(frame->rx_bitrate);
	parse->rtt[parse->num_frames++] = (s32)(t4_del - t3_del);
}

static void ath10k_ftm_parse(struct ath10k_ftm_parse *parse, const u8 *pos,
			     const u8 *end)
{
	const struct ath10k_ftm_tlv *tlv;
	u16 len;

	while ((tlv = ath10k_ftm_next_tlv(&pos, end))) {
		len = le16_to_cpu(tlv->len);

		switch (le16_to_cpu(tlv->tag)) {
		case ATH10K_FTM_TAG_PEER_RESP:
			if (len >= sizeof(*parse->peer) && !parse->peer)
				parse->peer = (const void *)tlv;
			break;
		case ATH10K_FTM_TAG_ARRAY_U8:
			parse->ies = (const u8 *)(tlv + 1);
			parse->ies_len = len - sizeof(*tlv);
			break;
		case ATH10K_FTM_TAG_FRAME:
			if (len >= sizeof(struct ath10k_ftm_frame))
				ath10k_ftm_parse_frame(parse,
						       (const void *)tlv);
			break;
		default:
			break;
		}
	}
}

/* The location that the peer was configured with, in measurement reports */
static void ath10k_ftm_fill_location(struct cfg80211_pmsr_ftm_result *ftm,
				     const struct ath10k_ftm_parse *parse)
{
	u32 num_ies = le32_get_bits(parse->peer->result2,
				    ATH10K_FTM_PEER_NUM_IES);
	const struct element *elem;

	if (!parse->ies)
		return;

	for_each_element(elem, parse->ies, parse->ies_len) {
		if (!num_ies--)
			break;

		/* the third byte is the report's type */
		if (elem->id != WLAN_EID_MEASURE_REPORT || elem->datalen < 3)
			continue;

		switch (elem->data[2]) {
		case IEEE80211_SPCT_MSR_RPRT_TYPE_LCI:
			ftm->lci = elem->data;
			ftm->lci_len = elem->datalen;
			break;
		case IEEE80211_SPCT_MSR_RPRT_TYPE_CIVIC:
			ftm->civicloc = elem->data;
			ftm->civicloc_len = elem->datalen;
			break;
		default:
			break;
		}
	}
}

static void ath10k_ftm_fill_rtt(struct cfg80211_pmsr_ftm_result *ftm,
				const struct ath10k_ftm_parse *parse)
{
	s32 rtt_min = parse->rtt[0], rtt_max = parse->rtt[0];
	u64 variance = 0;
	s64 sum = 0, avg, diff;
	u32 i;

	for (i = 0; i < parse->num_frames; i++) {
		sum += parse->rtt[i];
		rtt_min = min(rtt_min, parse->rtt[i]);
		rtt_max = max(rtt_max, parse->rtt[i]);
	}

	avg = div_s64(sum, parse->num_frames);
	for (i = 0; i < parse->num_frames; i++) {
		/* far more than any real one, but the squares still fit */
		diff = clamp_t(s64, parse->rtt[i] - avg, S32_MIN / 8, S32_MAX / 8);
		variance += diff * diff;
	}

	ftm->rtt_avg = avg;
	ftm->rtt_avg_valid = 1;
	ftm->rtt_variance = div_u64(variance, parse->num_frames);
	ftm->rtt_variance_valid = 1;
	ftm->rtt_spread = (s64)rtt_max - rtt_min;
	ftm->rtt_spread_valid = 1;
	ftm->rssi_avg = parse->rssi_sum / (s32)parse->num_frames;
	ftm->rssi_avg_valid = 1;
	ftm->rssi_spread = parse->rssi_max - parse->rssi_min;
	ftm->rssi_spread_valid = 1;
}

static enum nl80211_peer_measurement_ftm_failure_reasons
ath10k_ftm_failure_reason(u32 status)
{
	switch (status) {
	case ATH10K_FTM_STATUS_TX_ERROR:
	case ATH10K_FTM_STATUS_FRAME_TIMEOUT:
	case ATH10K_FTM_STATUS_TIMEOUT:
	case ATH10K_FTM_STATUS_REQUEST_TX_ERROR:
		return NL80211_PMSR_FTM_FAILURE_NO_RESPONSE;
	default:
		return NL80211_PMSR_FTM_FAILURE_UNSPECIFIED;
	}
}

/* Handle a whole event. Returns whether the peer is done. */
static bool ath10k_ftm_handle_event(struct ath10k *ar,
				    const struct sk_buff *skb)
{
	const struct ath10k_ftm_resp_head *head = (const void *)skb->data;
	u32 status = le32_get_bits(head->info, ATH10K_FTM_RESP_STATUS);
	struct ath10k_ftm_parse *parse;
	struct cfg80211_pmsr_result result = {
		.status = NL80211_PMSR_STATUS_FAILURE,
		.ftm.burst_index = -1,
	};
	u32 retry_after;

	parse = kzalloc_obj(*parse);
	if (!parse)
		return false;

	if (le32_to_cpu(head->msg) == ATH10K_FTM_MSG_MEASUREMENT_RESP)
		ath10k_ftm_parse(parse, (const u8 *)(head + 1),
				 skb_tail_pointer(skb));

	ath10k_dbg(ar, ATH10K_DBG_WMI, "ftm request %u status %u frames %u\n",
		   ar->ftm.req_id, status, parse->num_frames);

	if (!parse->peer) {
		/* Only says that the request was taken */
		if (le32_to_cpu(head->msg) == ATH10K_FTM_MSG_MEASUREMENT_RESP &&
		    status == ATH10K_FTM_STATUS_SUCCESS) {
			kfree(parse);
			return false;
		}

		if (status == ATH10K_FTM_STATUS_BUSY ||
		    status == ATH10K_FTM_STATUS_VOIP)
			result.status = NL80211_PMSR_STATUS_REFUSED;
		result.ftm.failure_reason = ath10k_ftm_failure_reason(status);
		goto report;
	}

	/* The firmware counts the frames that it measures with */
	result.ftm.num_ftmr_attempts =
		le32_get_bits(parse->peer->result1,
			      ATH10K_FTM_PEER_NUM_ATTEMPTS);
	result.ftm.num_ftmr_attempts_valid = 1;
	result.ftm.num_ftmr_successes = parse->num_frames;
	result.ftm.num_ftmr_successes_valid = 1;
	result.ftm.ftms_per_burst =
		le32_get_bits(parse->peer->result2,
			      ATH10K_FTM_PEER_NUM_FRAMES);
	ath10k_ftm_fill_location(&result.ftm, parse);

	if (parse->num_frames &&
	    le32_get_bits(parse->peer->control, ATH10K_FTM_PEER_MEAS_TYPE) ==
	    ATH10K_FTM_MEAS_TYPE_11MC) {
		result.status = NL80211_PMSR_STATUS_SUCCESS;
		ath10k_ftm_fill_rtt(&result.ftm, parse);
		result.ftm.tx_rate.legacy = parse->tx_bitrate;
		result.ftm.tx_rate_valid = 1;
		result.ftm.rx_rate.legacy = parse->rx_bitrate;
		result.ftm.rx_rate_valid = 1;
		goto report;
	}

	retry_after = le32_get_bits(parse->peer->result2,
				    ATH10K_FTM_PEER_RETRY_AFTER);
	if (retry_after) {
		result.ftm.failure_reason = NL80211_PMSR_FTM_FAILURE_PEER_BUSY;
		result.ftm.busy_retry_time = retry_after;
	} else if (parse->num_frames) {
		/* measured in some other way: the peer doesn't do 802.11mc */
		result.ftm.failure_reason =
			NL80211_PMSR_FTM_FAILURE_PEER_NOT_CAPABLE;
	} else {
		result.ftm.failure_reason =
			NL80211_PMSR_FTM_FAILURE_NO_RESPONSE;
	}

report:
	ath10k_ftm_report(ar, &result);
	kfree(parse);

	return true;
}

/* Returns the event once it is whole, or NULL */
static struct sk_buff *ath10k_ftm_defrag(struct ath10k *ar, struct sk_buff *skb)
{
	const struct ath10k_ftm_resp_head *head = (const void *)skb->data;
	bool more = le32_get_bits(head->frag, ATH10K_FTM_RESP_MORE_FRAGS);
	u32 idx = le32_get_bits(head->frag, ATH10K_FTM_RESP_FRAG_IDX);
	u32 len = le32_get_bits(head->frag, ATH10K_FTM_RESP_FRAG_LEN);
	struct ath10k_ftm *ftm = &ar->ftm;
	struct sk_buff *whole;

	if (!more && !idx)
		return skb;

	if (len > skb->len - sizeof(*head))
		goto drop;

	if (!idx) {
		skb_trim(skb, sizeof(*head) + len);
		kfree_skb(ftm->frag);
		ftm->frag = skb;
		ftm->frag_idx = 0;
		return NULL;
	}

	if (!ftm->frag || idx != ftm->frag_idx + 1)
		goto drop;

	if (skb_tailroom(ftm->frag) < len &&
	    pskb_expand_head(ftm->frag, 0, len, GFP_KERNEL))
		goto drop;

	skb_put_data(ftm->frag, skb->data + sizeof(*head), len);
	ftm->frag_idx = idx;
	kfree_skb(skb);

	if (more)
		return NULL;

	whole = ftm->frag;
	ftm->frag = NULL;

	return whole;

drop:
	ath10k_warn(ar, "dropping ftm event, fragment %u len %u\n", idx, len);
	kfree_skb(skb);
	kfree_skb(ftm->frag);
	ftm->frag = NULL;

	return NULL;
}

static void ath10k_ftm_event_work(struct wiphy *wiphy, struct wiphy_work *work)
{
	struct ath10k *ar = container_of(work, struct ath10k, ftm.event_work);
	const struct ath10k_ftm_resp_head *head;
	struct ath10k_ftm *ftm = &ar->ftm;
	struct sk_buff *skb;

	while ((skb = skb_dequeue(&ftm->events))) {
		head = (const void *)skb->data;

		if (!ftm->req ||
		    le32_get_bits(head->info, ATH10K_FTM_RESP_REQ_ID) !=
		    ftm->req_id) {
			kfree_skb(skb);
			continue;
		}

		skb = ath10k_ftm_defrag(ar, skb);
		if (!skb)
			continue;

		if (ath10k_ftm_handle_event(ar, skb))
			ath10k_ftm_measure_next(ar);
		kfree_skb(skb);
	}
}

int ath10k_ftm_op_start_pmsr(struct ieee80211_hw *hw,
			     struct ieee80211_vif *vif,
			     struct cfg80211_pmsr_request *request)
{
	struct ath10k *ar = hw->priv;
	struct ath10k_ftm *ftm = &ar->ftm;
	u32 i;

	lockdep_assert_wiphy(hw->wiphy);

	if (vif->type != NL80211_IFTYPE_STATION || vif->p2p)
		return -EOPNOTSUPP;

	if (ftm->req)
		return -EBUSY;

	for (i = 0; i < request->n_peers; i++)
		if (!request->peers[i].ftm.requested)
			return -EINVAL;

	ftm->req = request;
	ftm->wdev = ieee80211_vif_to_wdev(vif);
	ftm->peer_idx = 0;

	/* The request may only be completed after this has returned */
	wiphy_work_queue(hw->wiphy, &ftm->measure_work);

	return 0;
}

/* The firmware ends the current measurement by itself, and its answer finds
 * no request to go with
 */
void ath10k_ftm_op_abort_pmsr(struct ieee80211_hw *hw,
			      struct ieee80211_vif *vif,
			      struct cfg80211_pmsr_request *request)
{
	struct ath10k *ar = hw->priv;

	lockdep_assert_wiphy(hw->wiphy);

	if (ar->ftm.req == request)
		ath10k_ftm_reset(ar);
}

/* Ask the firmware for its capability, once */
void ath10k_ftm_start(struct ath10k *ar)
{
	struct ath10k_ftm_capability_req req = {
		.version = cpu_to_le32(ATH10K_FTM_VERSION),
		.services = cpu_to_le32(1),
	};
	int ret;

	if (ar->running_fw->fw_file.wmi_op_version != ATH10K_FW_WMI_OP_VERSION_TLV ||
	    !ar->hw_params.ftm_support ||
	    !test_bit(WMI_SERVICE_RTT, ar->wmi.svc_map) ||
	    test_bit(ATH10K_FLAG_CORE_REGISTERED, &ar->dev_flags) ||
	    ar->ftm.capa.ftm.supported)
		return;

	ath10k_ftm_put_head(&req.head, ATH10K_FTM_MSG_CAPABILITY_REQ, 0);
	ath10k_ftm_put_tlv(&req.tlv, ATH10K_FTM_TAG_CAPABILITY_REQ_HEAD,
			   sizeof(req) - sizeof(req.head));

	reinit_completion(&ar->ftm.done);

	ret = ath10k_wmi_tlv_oem_req(ar, &req, sizeof(req));
	if (!ret &&
	    !wait_for_completion_timeout(&ar->ftm.done,
					 ATH10K_FTM_CAPABILITY_TIMEOUT))
		ret = -ETIMEDOUT;
	if (ret)
		ath10k_warn(ar, "failed to get the ftm capability: %d\n", ret);
}

/* The interfaces are gone, and their requests with them */
void ath10k_ftm_stop(struct ath10k *ar)
{
	wiphy_work_cancel(ar->hw->wiphy, &ar->ftm.event_work);
	skb_queue_purge(&ar->ftm.events);
}

void ath10k_ftm_init(struct ath10k *ar)
{
	init_completion(&ar->ftm.done);
	skb_queue_head_init(&ar->ftm.events);
	wiphy_work_init(&ar->ftm.event_work, ath10k_ftm_event_work);
	wiphy_work_init(&ar->ftm.measure_work, ath10k_ftm_measure_work);
	wiphy_delayed_work_init(&ar->ftm.timeout_work, ath10k_ftm_timeout_work);
}
