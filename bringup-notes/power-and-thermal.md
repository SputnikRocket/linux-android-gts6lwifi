# Power and thermal

RPMh regulators as stock sets them (with a build-time check of their
voltages), RPMh reads skipped on SM8150 where they hang, and the board's
thermistors as thermal zones. The tablet suspends and resumes. The CPUs' memory
votes, and stock's bandwidth monitors, which raise them with the traffic.

See also: the AOSP tree's bringup-notes/power-and-thermal.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `d6ded74eb` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Fix the LDO17A voltage**
  LDO17A is a PMIC5 PLDO, which makes 1.504 V + n * 8 mV, so it cannot make
  the 3.3 V the stock device tree asks for (Samsung's downstream regulator
  driver passes the value on as it is). The regulator core rejects such a
  fixed voltage with "unsupportable voltage constraints", and as qcom-rpmh-
  regulator registers a PMIC's regulators together, the whole PM8150 regulator
  device failed to probe.

- 2026-11-25 `9defa1125` **ANDROID: gts6lwifi: Check RPMh regulator voltages at build time**
  A single RPMh regulator voltage that its hardware cannot make fails all of
  that PMIC's regulators at boot, and with them whatever they supply, with
  nothing on screen to show for it. Add a check that reads the voltage steps
  from qcom-rpmh-regulator.c and fails the build when a regulator in a DTB has
  none in its range, naming the nearest ones. Document it, and the diagnostic
  workflow inputs.

- 2026-11-25 `5b4c7af30` **ANDROID: soc: qcom: rpmh: Skip reads on SoCs that hang on them**
  Since 7.3 the RPMh regulator driver reads each regulator's voltage, enable
  state and mode back from RPMh while probing ("regulator: qcom-rpmh: Support
  RPMH address reads and use it for rpmh-regulators"). On SM8150, SC8180X and
  SM7150 some of those reads, VRM voltage and mode, never complete:
  rpmh_read() times out, but its TCS stays busy for good, and once both active
  TCSes are gone every later RPMh request waits for one forever. This was
  reported on the series for SC8180X Primus and SM8150 HDK, and for SM7150,
  while SDM845 is fine.

- 2026-11-30 `f9e9e9283` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Drop the Bluetooth UART's wakeup interrupt**
  Bluetooth never answers at boot, but does after a later rebind. RX (GPIO 46)
  is the UART's wakeup interrupt too, and requesting that interrupt at probe
  muxes the pin to GPIO behind pinctrl's back; the UART gets RX back only when
  its default pin state is applied again, on a runtime resume that changes the
  pin state. hci_qca opens the port while the UART is still runtime active
  from its probe, and closes and reopens it faster than it suspends, so at
  boot RX can stay on GPIO for every attempt (rx 0, no byte from the
  controller).

- 2026-12-01 `f51f44b35` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the battery's temperature limits**
  Stock (battery,temp_{low,high}_threshold_normal) stops charging below 0
  degrees and above 50, and reports the battery as cold or overheated there.

- 2026-12-02 `9f0fa5382` **ANDROID: gts6lwifi: Build the regulator haptic driver for the vibrator**
  In place of the PWM vibrator and the clock PWM: the vibrator is a coin motor
  on a regulator.

- 2026-12-26 `452c4ab2b` **ANDROID: gts6lwifi: Let CX go off in suspend, and count the sleeps**
  Not seen on the tablet yet. The statistics are in
  `/sys/kernel/debug/qcom_stats`: `aosd` and `cxsd` should count up with each
  longer suspend.

- 2026-12-27 `74724d012` **arm64: dts: qcom: sm8150: Let the CPUs' memory votes go in sleep**
  Not seen on the tablet yet: in `/sys/kernel/debug/qcom_stats`, `ddr` should
  count up with each longer suspend, and in idle with the screen off. The
  votes were for every state, 800 MB/s at the least, where stock's are for
  while the CPUs are active.

- 2026-12-27 `9231e7605` **arm64: dts: qcom: sm8150: Add the bandwidth monitors** (its binding: `50418966e`)
  Not run on the tablet yet. Registers, interrupts and bandwidths are stock's
  (`qcom,cpu-cpu-llcc-bwmon`, `qcom,cpu-llcc-ddr-bwmon`, and the tables of
  `sm8150-v2.dtsi`). Stock also has monitors for cache misses (memlat), which
  mainline has no driver for: the CPUs' frequency tables stand in for them.

- 2026-12-27 `2804cfc90` **ANDROID: gts6lwifi: Build the bandwidth monitors' driver**

- 2026-12-27 `0bcc55bd9` **ANDROID: gts6lwifi: Save power on background work**
  Power-efficient work queues, and RCU's lazy callbacks.

- 2026-12-27 `e7e46a36a` **arm64: dts: qcom: sm8150: Give the bandwidth monitors stock's steps**
  From stock's `/vendor/bin/init.qcom.post_boot.sh` (`mbps_zones` and
  `max_freq`). Not run on the tablet yet. The rest of what the script sets
  for the CPUs is for Qualcomm's scheduler (core_ctl, WALT, hispeed_freq),
  which mainline doesn't have.

- 2026-12-27 `92767e41a` **arm64: dts: qcom: sm8150: Add the serial engines' interconnects**

- 2026-12-27 `60326d047` **interconnect: qcom: sm8150: Drop the boot votes once the users are there**
  Build 161 on the tablet: `ddr`, `cxsd` and `aosd` stayed at 0. Every path's
  vote was at its highest since boot, so the votes and the bandwidth monitors
  above changed nothing. With this they count for the first time: a device
  without a vote, or with too low a one, shows only now. Not run on the tablet
  yet. The votes drop up to a minute after boot, when the wait for drivers that
  never come ends (the crypto engine's isn't built). To see what still holds
  the SoC awake: `interconnect/interconnect_summary`, `clk/clk_summary` and
  `pm_genpd/pm_genpd_summary` in debugfs.

- 2026-12-27 `190e0dad5` **Revert "interconnect: qcom: sm8150: Drop the boot votes once the users are there"**
  Build 163 died 45 seconds after every start, as the last boot votes went.
  Which vote was missing isn't known yet. Until it is, the memory and the
  buses run at their highest speed again, and the SoC doesn't enter its sleep
  states.

- 2026-12-28 `7862b6730` **soc: qcom: stats: Add the sleep statistics to sysfs**
  They were in debugfs only, which Android unmounts after boot and vendor
  services may not use. For the power statistics HAL. Not run on the tablet
  yet.

- 2026-12-28 `76570f8a9` **arm64: dts: qcom: sm8150: Tell cpufreq when the CPUs limit themselves**
  The scheduler then knows of the hardware's own limit for heat and current,
  and gives a slowed cluster less to do. Not run on the tablet yet.

- 2026-12-28 `74f696c56` **arm64: dts: qcom: sm8150: Vote for the crypto engine while firmware loads**
  As stock. It matters once the boot votes are gone. The secure world's
  driver, and with it the SMMU's users, now waits for the interconnect's: if
  the start gets slower or hangs, look here first. Not run on the tablet yet.
