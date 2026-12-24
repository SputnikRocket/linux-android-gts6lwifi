# Wi-Fi

The WCN3998, through ath10k over SNOC, with fixes for its firmware's crashes.
Station, hotspot (2.4 and 5 GHz) and Wi-Fi Direct work. The firmware still
crashes when leaving one particular access point (a DFS channel, a hidden
SSID, Wi-Fi 6), and once it did not recover. Leaving out the commands around
the disconnect, one by one, didn't help.

See also: the AOSP tree's bringup-notes/wifi.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `69e8667c2` **arm64: dts: qcom: Add Samsung Galaxy Tab S6 Wi-Fi (gts6lwifi)**
  Add an initial device tree for the Samsung Galaxy Tab S6 Wi-Fi (SM-T860),
  based on the device tree the stock 4.14 kernel runs with: Qualcomm's SM8150
  base DTBs plus Samsung's gts6lwifi board overlays.

- 2026-11-25 `87d711ba0` **ANDROID: arm64: configs: Add gts6lwifi fragment for gki_defconfig**
  Config fragment for the Samsung Galaxy Tab S6 Wi-Fi (SM-T860), applied on
  top of gki_defconfig: make gki_defconfig gts6lwifi.config

- 2026-11-26 `ce6c6bc2b` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Run the WCN3998's CH0 at 3.312 V**
  The WCN3998's Bluetooth never answers: hci_qca's first command after the
  power-on pulse times out, on every retry. Its CH0 rail, vreg_l11c_3p3, is
  described as a 3.0 to 3.312 V range, and neither hci_qca nor ath10k asks for
  a voltage, so the regulator core sets none and RPMh gets no voltage vote for
  the LDO at all: it is enabled at whatever level it was left at. Stock votes
  3.312 V for Bluetooth (and 3.104 to 3.312 V for WLAN), so run it at that,
  fixed, which the core then applies.

- 2026-11-26 `345da0766` **ANDROID: gts6lwifi: Build ath10k's debug messages**
  The modem restarts 40 s after each start except when ath10k has finished its
  QMI handshake with the WLAN firmware. Build ath10k's debug messages, off
  until ath10k_core's debug_mask is set at run time, to see how far the
  handshake gets.

- 2026-11-29 `bf0088768` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Describe the WCN3998 PMU**
  Bluetooth never answers hci_qca at boot, but a later unbind and bind of
  hci_uart_qca, once the modem's WLAN firmware is up, brings it up at once
  (the version, then crbtfw21.tlv and crnv21.bin, "QCA setup on UART is
  completed"), with the same supplies and UART pins. What changes in between
  is the WCN3998's reference clock, PM8150's RF_CLK2, which only ath10k asks
  for (and, presumably, the WLAN firmware).

- 2026-11-29 `d3e4dabc7` **ANDROID: gts6lwifi: Build the Qualcomm WCN power sequencer**
  The WCN3998's PMU is now described in the device tree, and hci_qca and
  ath10k power the chip through its power sequencer.

- 2026-11-29 `2f9be06db` **Revert the WCN3998 PMU (power sequencer) description**
  This reverts commits bf0088768 ("arm64: dts: qcom: sm8150-samsung-gts6lwifi:
  Describe the WCN3998 PMU") and d3e4dabc7 ("ANDROID: gts6lwifi: Build the
  Qualcomm WCN power sequencer").

- 2026-11-30 `a9aabe870` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Power Bluetooth through the WCN3998 PMU**
  Bluetooth didn't answer hci_qca. With the UART pins handed to the GPIO block
  and pulled up while the port is closed (before 44ab7ee70), a rebind with the
  modem up worked, but the modem's WLAN firmware mostly failed to start, the
  modem restarting every 40 s; with Samsung's pin setup the modem is fine, but
  the reopen after the power-on pulse holds TX low and turns Bluetooth off
  again. Ask hci_qca to keep the port open (qcom,keep-uart-open).

- 2026-11-30 `f94df2770` **ANDROID: gts6lwifi: Build the Qualcomm WCN power sequencer**
  Bluetooth powers the WCN3998 through its PMU.

- 2026-11-30 `79b848139` **Revert "ANDROID: gts6lwifi: Build the Qualcomm WCN power sequencer"**
  This reverts commit f94df2770: nothing uses the WCN3998 PMU any more.

- 2026-11-30 `54b7ff087` **ANDROID: gts6lwifi: Build the regulatory database into the kernel**
  cfg80211 asks for regulatory.db at 0.4 s, long before /vendor (where the
  AOSP build puts it) is mounted, and doesn't ask again: no country's rules
  ever apply, and Wi-Fi stays in the world domain, with no 5 GHz channel an
  access point may use. Build wireless-regdb's database (ISC, its licence next
  to it; the same file as the AOSP build's) into the kernel.

- 2026-11-30 `a192b1e9f` **Revert "ANDROID: gts6lwifi: Build the regulatory database into the kernel"**
  This reverts commit 54b7ff0871b1a9382d1b2d7231bbde4250991155.

- 2026-11-30 `5e0db6128` **ANDROID: gts6lwifi: Build the Wi-Fi stack as modules**
  cfg80211 reads its regulatory database (regulatory.db) when it initializes,
  and built in, it did so at 0.4 s, long before /vendor (where the AOSP build
  puts the database) was mounted: no country's rules applied, and no 5 GHz
  channel was open to an access point. Build cfg80211, mac80211 and ath10k
  (with ath and libarc4) as modules, for Android to load from
  /vendor/lib/modules once /vendor is mounted.

- 2026-11-30 `66bbd5acb` **ANDROID: gts6lwifi: ath10k: Add switches to skip commands around a disconnect**
  The WCN3998's WLAN firmware (WLAN.HL.3.2.0.c3) crashes every time the
  station leaves a 5 GHz access point ("PDM: service 'wlan_process' crash:
  'EF:wlan_process:0x1:WLAN TAC0:...:cmnos_thread.c:4005'"), about 9 ms after
  the deauthentication goes out, and never on 2.4 GHz. Before it, ath10k sends
  power save off, a peer TID flush and the frame. Add module parameters to
  skip, one by one, the peer flush and HTT flush of a dropping flush, the TxBF
  reset on disassociation, and the station power save settings, to find the
  one the firmware trips on.

- 2026-12-01 `6b30bdaab` **wifi: ath10k: Don't leave a failed recovery pending**
  When a firmware crash's recovery fails in ath10k_start() (on WCN3990, the
  restarted firmware rejecting the WLAN configuration), the device goes back
  to OFF, but the recovery stays pending: only ath10k_reconfig_complete()
  clears pending_recovery and fail_cont_count, and it runs only after a
  restart that worked. A later start from scratch (user space bringing the
  interface back up) doesn't clear them either.

- 2026-12-08 `df730d232` **FROMLIST: ath10k: skip quiet mode for WCN3990 to prevent firmware crash**
  WCN3990 firmware WLAN.HL.3.2 crashes deterministically when the quiet mode
  WMI command is sent (PC=0xb0008e20 in wlanmdsp.mbn, about 17 ms after the
  following vdev_create command), which cascades into a full modem crash.
  Commit 53884577fbce ("ath10k: skip sending quiet mode cmd for WCN3990")
  fixed this for HL2.0 by gating quiet mode on WMI_SERVICE_THERM_THROT, which
  HL2.0 did not advertise; HL3.2 advertises it in its TLV service map, but
  still cannot handle quiet mode.

- 2026-12-08 `6bf29a55b` **FROMLIST: wifi: ath10k: set the PMF peer flag on WCN3990**
  The peer assoc code sets the PMF peer flag only when the firmware file
  advertises ATH10K_FW_FEATURE_MFP_SUPPORT. The WCN3990 firmware files don't,
  so a peer that negotiated PMF is never flagged on WCN3990. The firmware then
  sends its ADDBA frames unprotected, Block Ack never comes up and WPA3
  throughput collapses.

- 2026-12-08 `8968b090d` **FROMLIST: wifi: ath10k: skip disassociation down for a station vdev that is not up**
  ath10k_bss_disassoc() sends WMI_VDEV_DOWN whether or not the vdev is up.
  During hw restart reconfiguration mac80211 can call it for a station whose
  connection attempt is still pending: the vdev is started but not up and the
  AP peer exists. A down in that state makes WCN3990 firmware assert.

- 2026-12-08 `cd50f9b54` **FROMLIST: wifi: ath10k: bring down a station vdev that never came up**
  When a connection attempt fails before the station vdev is up (auth timeout,
  SAE failure, association rejection), mac80211 removes the AP station and
  unassigns the channel context. ath10k deletes the peer and stops the vdev,
  but never sends WMI_VDEV_DOWN: the only down is in ath10k_bss_disassoc(),
  which such an attempt never reaches. WCN3990 firmware then holds the Auth
  frames of the next attempt on that vdev for about 20 seconds.

- 2026-12-13 `aa241cf2d` **wifi: ath10k: map the MIC room of protected management frames**
  Firmware that takes management frames by reference (WCN3990) encrypts
  protected robust management frames itself, and needs room after the frame
  for the MIC. ath10k_wmi_tlv_op_gen_mgmt_tx_send() adds that room, but only
  after ath10k_mgmt_over_wmi_tx_work() has mapped the frame for DMA: the
  firmware is then told a frame length eight bytes longer than the mapping,
  and the frame is unmapped later with that longer length.

- 2026-12-13 `73e1eb0c3` **wifi: ath10k: leave the CCMP header of protected management frames to WCN3990**
  WCN3990 firmware crashes about 10 ms after it is given a protected
  deauthentication frame by reference, when the station leaves an access point
  with PMF (WPA3) or a WPA3 access point deauthenticates a station: PDM:
  service 'wlan_process' crash: 'EF:wlan_process:0x1:WLAN
  TAC0:0x2070:cmnos_thread.c:4005'

- 2026-12-13 `817cf1ad0` **ANDROID: gts6lwifi: ath10k: Add switches for protected management frames**
  The WLAN firmware crashes on a disconnect when the protected
  deauthentication frame is involved (9 of 10 disconnects from a WPA3 access
  point, and on stopping a WPA3 hotspot), and none of the earlier switches
  helped. Add two more, to compare with the fix for it: mgmt_host_iv sends
  mac80211's CCMP header again, and no_peer_pmf stops telling the firmware
  that a peer has PMF. Bring-up only, to be dropped with the others.

- 2026-12-15 `9a58d0a5f` **ANDROID: gts6lwifi: ath10k: Describe the disconnect switches as temporary**
  The comments now say what the switches are for, and that they go once the
  firmware crash is understood. They no longer call them bring-up switches.

- 2026-12-24 `436685c0c` **ANDROID: gts6lwifi: ath10k: Drop the switches for the disconnect crash**
  The six temporary module parameters that changed what is sent around a
  disconnect. None of them kept the firmware from crashing.
