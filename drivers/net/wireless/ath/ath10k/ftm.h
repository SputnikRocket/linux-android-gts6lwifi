/* SPDX-License-Identifier: ISC */
#ifndef _FTM_H_
#define _FTM_H_

#include <linux/completion.h>
#include <linux/skbuff.h>
#include <net/cfg80211.h>

struct ath10k;

struct ath10k_ftm {
	struct cfg80211_pmsr_capabilities capa;

	/* the firmware's answer to the capability request */
	struct completion done;

	/* measurement events, taken from interrupt context to the wiphy work */
	struct sk_buff_head events;
	struct wiphy_work event_work;
	struct wiphy_work measure_work;
	struct wiphy_delayed_work timeout_work;

	/* The rest is protected by the wiphy's mutex */

	/* request being worked on, and its peer being measured */
	struct cfg80211_pmsr_request *req;
	struct wireless_dev *wdev;
	u32 peer_idx;
	u16 req_id;

	/* event put together from its fragments */
	struct sk_buff *frag;
	u32 frag_idx;
};

int ath10k_ftm_op_start_pmsr(struct ieee80211_hw *hw,
			     struct ieee80211_vif *vif,
			     struct cfg80211_pmsr_request *request);
void ath10k_ftm_op_abort_pmsr(struct ieee80211_hw *hw,
			      struct ieee80211_vif *vif,
			      struct cfg80211_pmsr_request *request);
void ath10k_ftm_event(struct ath10k *ar, const void *data, u32 len);
void ath10k_ftm_start(struct ath10k *ar);
void ath10k_ftm_stop(struct ath10k *ar);
void ath10k_ftm_init(struct ath10k *ar);

#endif /* _FTM_H_ */
