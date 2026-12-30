# Wi-Fi

The WCN3998, through ath10k over SNOC, with fixes for its firmware's crashes.
Station, hotspot (2.4 and 5 GHz) and Wi-Fi Direct work. The firmware crashed
when leaving one particular access point (a DFS channel, a hidden SSID, Wi-Fi
6), and once it did not recover. The likely causes are fixed, to be tested: the
driver removed the key and the peer while the firmware could still be sending
the protected deauthentication frame. If the firmware still asserts, the
kernel's log now says where.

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

- 2026-12-26 `804327248` **wifi: ath10k: wait for management frames sent over WMI when flushing**
  mac80211 sends the deauthentication frame, has the driver flush it, and
  removes the key and the peer. The driver only waited for data frames, so the
  firmware could still be sending the frame, or not have it yet. The firmware
  resets its packet numbers with a key or a peer's queues, and asserts if a
  frame still counts. Wait for these frames too, for at most 500 ms, as
  Qualcomm's driver does.

- 2026-12-26 `3e8d19263` **wifi: ath10k: let the firmware write to management frames sent by reference**
  The firmware may fill in the CCMP header and the MIC of a protected frame in
  memory, but the IOMMU only let it read there. Qualcomm's driver maps these
  frames for both directions; and on the stock kernel, the WLAN core isn't
  behind the IOMMU's translation at all.

- 2026-12-26 `793811eb9` **wifi: ath10k: size the MIC of GCMP protected management frames**
  GCMP's MIC is 16 bytes long, CCMP's 8: with a GCMP access point, the
  firmware used 8 bytes past the end of the frame.

- 2026-12-26 `84db65aef` **wifi: ath10k: don't lose another frame's ID when sending by reference fails**
  With all IDs taken, a new management frame removed the entry of the one that
  had ID 0, which was then never freed.

- 2026-12-26 `fb94cd388` **wifi: ath10k: enable the interrupts after a crash of an idle WCN3990**
  When the firmware's crash became known only after Wi-Fi was off, the next
  start left the interrupts disabled, and failed.

- 2026-12-26 `c72d761db` **wifi: ath10k: don't leave a recovery pending when the device is stopped**
  A crash with Wi-Fi off, or Wi-Fi turned off during a recovery, left that
  recovery pending for good. The next crash then waited for it, and didn't
  recover: every WMI command failed until Wi-Fi was turned off and on.

- 2026-12-26 `b8cdc2112` **wifi: ath10k: let WCN3990 firmware report its asserts and restart itself**
  All asserts end in one function, which is all that the kernel's log had. As
  on the stock kernel, the firmware now says which function and line it was
  ("firmware asserted in ..."), and initializes itself again, instead of
  having its protection domain restarted.

- 2026-12-27 `458e125fa` **wifi: ath10k: restart the device when it doesn't wake up from WoWLAN**
  A firmware that didn't answer the wakeup was only noticed if the cleanup of
  the scheduled scans failed too. Now the driver restarts it.

- 2026-12-27 `a4eb928b4` **wifi: ath10k: offload ARP and NS to the firmware in WoWLAN**
  The firmware answers other devices' requests for the tablet's IPv4 and IPv6
  addresses while the tablet sleeps, as on stock, if it says that it can
  (`WMI_SERVICE_ARPNS_OFFLOAD`). To be tested.

- 2026-12-27 `f32073223` **wifi: ath10k: offload GTK rekeying to the firmware in WoWLAN**
  The firmware takes the access point's new group keys while the tablet
  sleeps, rather than waking it for each. Not with management frame
  protection: mac80211 needs the key for these frames, which comes with the
  group key. To be tested.

- 2026-12-27 `cbf12ea13` **wifi: ath10k: have the firmware keep the connection alive in WoWLAN**
  A null frame after 30 idle seconds while the tablet sleeps, when mac80211
  can't send its own: an access point that drops idle stations would drop the
  tablet. Stock's driver sets the same interval. To be tested.

- 2026-12-27 `7e50659d3` **wifi: ath10k: listen to every third DTIM beacon in WoWLAN**
  As stock's settings have it (`gEnableModulatedDTIM=3`), at least once a
  second, unless the firmware says that it chooses the interval itself. To be
  tested.

- 2026-12-27 `f4b6b21a8` **ANDROID: gts6lwifi: ath10k: Take the MAC address from user space**
  `ath10k_core`'s `mac_address` parameter, for the factory's address, which is
  in a file. Read as the WLAN firmware first starts, so the AOSP build sets it
  before it starts the modem.

- 2026-12-27 `c13311254` **wifi: ath10k: stop the device before restarting it on resume**
  In one of three sleep tests, Wi-Fi was gone until a reboot ("config request
  rejected: 90"). A received frame that ath10k couldn't make sense of asked
  for a restart during the resume, which restarted the firmware without
  stopping it first. To be tested.

- 2026-12-27 `517b0b74a` **wifi: ath10k: say which frames an A-MSDU couldn't be extracted from**
  What that frame was isn't known yet: the message ("failed to extract amsdu")
  now tells more. Until then, Wi-Fi reconnects when it happens.

- 2026-12-27 `6c5cfcc63` **wifi: ath10k: disconnect after a restart on resume**
  Build 163, with `c13311254`: the restart during the resume works, but nobody
  told Android that the connection was gone, and Wi-Fi had to be turned off
  and on. Now it should connect again by itself. To be tested.

- 2026-12-27 `95b5a7e32` **wifi: ath10k: don't restart the device for a partial A-MSDU**
  What asked for that restart: now and then, the frame that wakes the tablet
  comes without the end of its A-MSDU. Only that frame is dropped now. To be
  tested; the log then has "dropping a partial amsdu", and Wi-Fi stays
  connected.

- 2026-12-28 `5ef609797` **wifi: ath10k: give the delay of net detect in milliseconds**
  The firmware reads the delay before the first scan in milliseconds, and got
  seconds.

- 2026-12-28 `6d6a2b00f` **wifi: mac80211: let devices keep a scheduled scan in WoWLAN**
  mac80211 stopped a scheduled scan before each suspend. A driver can now say
  that its firmware keeps it.

- 2026-12-28 `a5965072b` **wifi: ath10k: let the firmware run scheduled scans**
  The firmware looks for the networks that Android names, by itself, also
  while the tablet sleeps, and wakes it when it finds one (Qualcomm's network
  list offload, which stock uses). Needs `WMI_SERVICE_NLO`. To be tested.

- 2026-12-28 `94ab8deba` **wifi: ath10k: support the Android packet filter of the firmware**
  Android's network stack writes a program for the firmware that drops the
  packets nobody needs, before they wake the tablet. It comes in as Qualcomm's
  vendor command, as AOSP has no standard one. Needs
  `WMI_SERVICE_BPF_OFFLOAD`. To be tested.

- 2026-12-28 `77a92234b` **wifi: ath10k: report the radio's statistics of WCN3990 in the survey**
  How long the radio was on, sent, received and scanned, and how busy the
  channel in use is. To be tested.

- 2026-12-28 `0718c8f4a` **wifi: ath10k: measure the distance to access points with WCN3990**
  802.11mc's fine timing measurement, as cfg80211's peer measurements. The
  format of the firmware's messages was read out of stock's location daemon
  (lowi-server), as no kernel source has it. Needs `WMI_SERVICE_RTT`. To be
  tested; `debug_mask` 0x2 (WMI) logs what the firmware can do ("ftm
  capability") and each request.

- 2026-12-28 `9acbd0985` **wifi: ath10k: pass on the messages of WCN3990's NAN**
  Wi-Fi Aware: finding devices nearby and exchanging messages with them,
  without a network. The device tree's Wi-Fi HAL writes the messages. Data
  connections between the devices aren't there yet. Needs `WMI_SERVICE_NAN`.
  To be tested; `debug_mask` 0x2 (WMI) logs each message ("nan request", "nan
  event").

- 2026-12-29 `422153284` **wifi: ath10k: don't index the survey past the channels**
  The kernel crashed about 45 s after each start of build 179 with Wi-Fi on,
  at wpa_supplicant's first survey, since `77a92234b`.

- 2026-12-29 `487de73c0` **wifi: ath10k: take the radio's statistics as whole after their event**
  "radio statistics timed out, not asking again" in the log of build 179: it
  waited for a second event that never comes. To be tested: the message is
  gone, and `iw dev wlan0 survey dump` ends with a record without a frequency.

- 2026-12-29 `094dca37a` **wifi: ath10k: accept a longer head of the firmware's FTM events**
  Build 179 dropped the firmware's answer, so Wi-Fi RTT was missing. To be
  tested: if "invalid ftm event" is still in the log, the bytes behind it show
  the format.

- 2026-12-30 `08d7ae2c3` **wifi: ath10k: undecap offloaded and A-MSDU frames from Ethernet format**
  For the next commit.

- 2026-12-30 `faebe964b` **wifi: ath10k: receive Ethernet frames on WCN3990**
  Build 181 joined networks, but got no address: the firmware's packet filter
  (`94ab8deba`) runs on the frames in the format that they are received in,
  802.11's so far, and dropped them all. This changes how every received frame
  arrives, so check Wi-Fi first in the next test: address, speed, Wi-Fi after
  sleep. Stock always uses this format.

- 2026-12-30 `381062f62` **wifi: ath10k: only offer the packet filter for Ethernet frames**
  So that no other mode can bring the fault back.
