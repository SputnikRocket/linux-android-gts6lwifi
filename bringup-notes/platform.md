# Platform

The board's device tree, from Samsung's, on upstream's SM8150 one: memory map,
SoC ID (SM8150P), clocks and pin control.

See also: the AOSP tree's bringup-notes/platform.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `a772e0468` **dt-bindings: arm: qcom,ids: Add SoC ID for SM8150P**
  SM8150P is the SoC ID 361 variant of SM8150. Some Samsung Galaxy Tab S6 Wi-
  Fi (SM-T860) board revisions ship with it, and Samsung's bootloader matches
  the appended device tree on this ID.

- 2026-11-25 `172d7885b` **soc: qcom: socinfo: Add SM8150P SoC ID**
  Add the SM8150P (ID 361) entry so socinfo reports the machine name instead
  of the raw ID on boards built with this variant.

- 2026-11-25 `01eb0efc5` **dt-bindings: arm: qcom: Add Samsung Galaxy Tab S6 Wi-Fi**
  Document the samsung,gts6lwifi compatible for the Samsung Galaxy Tab S6 Wi-
  Fi (SM-T860), an SM8150 based tablet.

- 2026-11-26 `9f1864939` **ANDROID: gts6lwifi: Turn off module symbol versions**
  Symbol versions let a kernel refuse modules built against another kernel's
  ABI, as GKI does for vendor modules. This kernel only ever loads the modules
  from its own build. Computing the versions runs nm on every object, and
  gendwarfksyms on every object that exports symbols, outside ccache: about a
  sixth of a cached CI build.

- 2026-12-01 `67bcc71f4` **clk: qcom: gcc-sm8150: Use the GP clock ops for the GP clocks**
  The GP clocks go out on pins, for whatever a board needs: vibrators, through
  clk-pwm, need a few tens of kHz, which no entry of the frequency table
  gives. As on SDM845, use clk_rcg2_gp_ops, which compute the M/N and pre-
  divider for any rate from the current parent, and leave the table empty.

- 2026-12-15 `b11608b29` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Merge L14A's two comments**
  The supply's two stacked comments become one. It says what the supply feeds,
  and that it stays on until both users let it go. Comments only: the DTBs
  decompile to the same source as before.

- 2026-12-21 `f2f5ded3b` **ANDROID: gts6lwifi: Leave out drivers for hardware the tablet can't have**
  gki_defconfig builds in drivers for every SoC and board GKI covers. Leave
  out those for hardware this tablet never has and can't have plugged in:
  other SoC families (Allwinner, HiSilicon, Tegra), and the timers, reset
  controllers and pin controllers they or GKI's hidden options for out-of-tree
  vendor modules pull in; PCI, as the board leaves both PCIe controllers
  unconnected and Wi-Fi is the SoC's own, and with it USB4 and PCIe modems;
  firmware interfaces SM8150's firmware lacks (SCMI, SCPI, SDEI, a Realm
  guest's RSI) and newer CPUs' trace and branch record buffers; other SoCs'
  UARTs, PL0xx parts, RNG, PMIC, reboot, GPIO, EHCI, DWC3 and UFS glue, I3C,
  and other Type-C port controllers; a JTAG console, PS/2, an I2C infrared
  receiver and persistent memory; and the devices only a virtual machine's
  guest sees.

- 2026-12-24 `b632237f7` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Sort the pin configurations**
  By name, as the device tree's coding style asks for. The device tree is the
  same but for their order.

- 2026-12-24 `96cb5f293` **ANDROID: gts6lwifi: Leave out the IOMMU driver for pKVM's guests**
  New in this base's gki_defconfig, for a virtual machine's guest, which this
  kernel never is.

- 2026-12-26 `b606243f4` **dt-bindings: clock: qcom,gcc-sm8150: Add the CX power domain**
  For the next two.

- 2026-12-26 `e9a55b6e6` **arm64: dts: qcom: sm8150: Put the clock controller in the CX domain**
  So far no device behind the global clock controller asked for a voltage, so
  nothing changes for the others. The clock controller keeps the rail on at
  its lowest level while the tablet is awake; in suspend it goes with the
  rest, once the wait below ends.

- 2026-12-26 `452c4ab2b` **ANDROID: gts6lwifi: Let CX go off in suspend, and count the sleeps**
  Not seen on the tablet yet. The statistics are in
  `/sys/kernel/debug/qcom_stats`: `aosd` and `cxsd` should count up with each
  longer suspend.

- 2026-12-27 `b03a46037` **ANDROID: gts6lwifi: Run no 32-bit programs**
  GKI's kernels have arm64.no32bit_el0 in their built-in command line, which
  this one ignored. Android is built for 64 bits alone here: the 32-bit system
  calls only gave an app more of the kernel to attack.

- 2026-12-27 `21ecdbe28` **ANDROID: gts6lwifi: Only load signed modules**
  A module without a signature by the key of the kernel's own build was noted,
  and loaded anyway. Not seen on the tablet yet.

- 2026-12-27 `62df5baea` **arm64: dts: qcom: sm8150: Drop properties the SPI controllers don't have**
  dtbs_check complained about the two controllers in use. No driver reads them.
