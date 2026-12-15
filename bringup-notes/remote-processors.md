# Remote processors

The ADSP, CDSP, SLPI and modem start with the PAS loader, built as a module
that loads their firmware from the vendor partition, with the protection
domain mapper and QRTR fixes for SM8150.

See also: the AOSP tree's bringup-notes/remote-processors.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, with what its message says it does.

- 2026-11-25 `188747de6` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Use per-device firmware paths**
  The remote processor firmware and the GPU zap shader are signed for this
  device and come from its own firmware partition (apnhlos). Name them
  qcom/sm8150/samsung/gts6lwifi/<file>, like other SM8150 devices in mainline
  do, so they can sit next to the linux-firmware files under one
  firmware_class.path. The AOSP build links that directory to the mounted
  firmware partition.

- 2026-11-26 `6b3c04ea5` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Load the modem from its own directory**
  The modem's firmware isn't in the firmware partition (apnhlos) the other
  remote processors load from, but on its own partition (modem), so the modem
  never started. It also runs the WCN3998's WLAN firmware, which it asks
  tqftpserv for, and tqftpserv only looks next to the remote processors' own
  firmware; Samsung's wlanmdsp.mbn is on neither partition, but on the stock
  vendor one. Load the modem from qcom/sm8150/samsung/gts6lwifi-modem/, where
  the AOSP build puts both.

- 2026-11-30 `09ee7bcde` **ANDROID: gts6lwifi: Build the remote processor loader as a module**
  The PAS remote processor driver loads the ADSP, CDSP, SLPI and modem
  firmware (from /vendor/firmware) when it probes, and built in, it probed
  long before /vendor was mounted: their auto boot failed ("Direct firmware
  load ... failed with error -2"), and Android had to start them by hand.
  Build it as a module, for Android to load once /vendor is mounted, like the
  WCN3998's drivers, and state the rule for the whole fragment: built in by
  default, a module where a driver loads firmware from /vendor when it probes.

- 2026-12-01 `1c0074c05` **arm64: dts: qcom: sm8150: Add the ADSP's audio services**
  The ADSP serves audio over APR, as on SDM845: describe its core, AFE, ASM
  and ADM services, under the audio protection domain, with the SMMU stream of
  the audio buffers (0x1b21, which Qualcomm's downstream tree gives its audio
  ION device).

- 2026-12-01 `f45fb908c` **soc: qcom: pd-mapper: Add the SLPI's domains to SM8150**
  SM8150's SLPI runs the sensors in its sensor protection domain, as SDM845's
  and SM8250's do (Samsung's Galaxy Tab S6 attaches its sensor daemon to
  "sensorspd"), but the table for SM8150 lists none of the SLPI's domains. Add
  its root and sensor domains, as for those.

- 2026-12-01 `88e3e6222` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Name the amplifiers' DSP firmware**
  Give the speaker amplifiers a subsystem ID, so that wm_adsp looks for their
  DSP firmware and tuning under the tablet's name in cirrus/
  (cs35l41-dsp1-spk-prot-samsung-gts6lwifi.wmfw and .bin) rather than in the
  legacy location, whose names are any system's. Stock has one tuning for all
  four.

- 2026-10-29 `1a818a451` **UPSTREAM: net: qrtr: announce local services again once our HELLO is sent**
  Since commit 544d85de4dc2 ("net: qrtr: Send HELLO message on endpoint
  register"), qrtr_node_enqueue() drops every packet but HELLO with -EAGAIN
  until our HELLO has gone out to the node. When the remote's HELLO arrives
  first, the NEW_SERVER replies from the name service are dropped, and so are
  the broadcasts for services registered before our HELLO goes out. Nothing
  announces these services again, so the remote never learns about them.

- 2026-11-14 `3adae1afd` **UPSTREAM: net: qrtr: ns: keep notifying local servers after a failed send**
  ctrl_cmd_bye() and ctrl_cmd_del_client() forward the event to every local
  server, but stop at the first failed send. Each send goes to a different
  socket, so a single server with a full receive queue (-ENOSPC) hides the
  event from all servers after it.
