# Storage

UFS (system, vendor, data), with its inline crypto engine (ICE) for file
encryption, and the microSD slot.

See also: the AOSP tree's bringup-notes/storage.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `d1b259f30` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the Android fstab, drop PM8150B**
  With storage working, the kernel mounts system and starts Android's init,
  whose first stage then gives up: "ReadFstabFromDt(): failed to read fstab
  from dt". With system as root there is no ramdisk to hold an fstab, so stock
  describes vendor and product in the device tree, in its dtbo. Do the same,
  with the /dev/block/by-name paths that first stage init creates from
  androidboot.boot_devices, and without AVB, as this kernel needs a vbmeta
  with verification disabled anyway.

- 2026-11-25 `77df6ec57` **ANDROID: gts6lwifi: Build zram in**
  gki_defconfig has zram as a module, and nothing on this device loads
  modules: the boot image's ramdisk is AOSP's first stage init alone.
  Android's fstab sets up zram0 as swap, so build zram in.

- 2026-11-30 `a624b7f87` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Drop the Android fstab**
  The fstab under /firmware/android was for Samsung's stock Android, which
  mounted vendor and product from the device tree. AOSP's first stage init no
  longer reads one (it reads the fstab in its ramdisk), and there is no
  binding for it, so dtbs_check flagged every node.

- 2026-12-25 `13a027949` **phy: qcom: qmp-ufs: Add SM8150's settings for HS-G3**
  The settings for a device at HS-G3, which the driver lacked. The tablet's
  own storage runs at HS-G4, so they don't concern the damaged frames there:
  see the commits below.

- 2026-12-26 `b606243f4` **dt-bindings: clock: qcom,gcc-sm8150: Add the CX power domain**
  For the next two.

- 2026-12-26 `e9a55b6e6` **arm64: dts: qcom: sm8150: Put the clock controller in the CX domain**
  So far no device behind the global clock controller asked for a voltage, so
  nothing changes for the others. The clock controller keeps the rail on at
  its lowest level while the tablet is awake; in suspend it goes with the
  rest, once the wait below ends.

- 2026-12-26 `096e19337` **arm64: dts: qcom: sm8150: Vote for the UFS controller's voltage and bandwidth**
  Qualcomm's clock driver raised the rail with each clock; mainline leaves
  that to the devices, and SM8150's UFS node didn't do it. It fits when the
  kernel logged damaged frames: in light use, and never in long reads. The
  counters in debugfs (`ufshcd/1d84000.ufshc/stats`) had far more than the
  log: some 90 a minute. With this and the four commits after it there were
  none in four starts, one of them an hour long with ten suspends, with long
  reads and writes in each, and reading is as fast as before (1.1 to 1.3
  GB/s). Which of them it takes wasn't tried one by one. UFSHCD scales between
  the two levels by the load, as before.

- 2026-12-26 `54e10e563` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Run the UFS link at rate A**
  Mainline runs HS-G4 at rate B, with receiver settings for it that aren't in
  Qualcomm's SM8150 driver.

- 2026-12-26 `75d9ad689` **phy: qcom: qmp-ufs: Complete SM8150's settings for HS-G4**
  With them, all registers have the values of Samsung's kernel at HS-G4 rate
  A, but for the four of the receiver that only rate B uses.

- 2026-12-26 `d06b75589` **scsi: ufs: qcom: Set the device's adaptation time on v4 controllers**
  One read from the device and one write for each change to HS-G4.

- 2026-12-26 `9b72f4702` **scsi: ufs: qcom: Use the write booster of KLUEG8UHDB-C2D1**
  Writes land in a part of the flash that takes them faster, and move on while
  the link sleeps. Samsung's kernel turned it on for large writes only; UFSHCD
  does while the clocks are at their highest, so the short ones at an idle
  link don't use it. It stays off if the device says that it can't, or that
  the buffer is worn. Writing 1 GB with a sync runs at some 400 MB/s, and the
  buffer is empty again within a minute.

- 2026-12-26 `53b6651be` **scsi: ufs: core: Don't ask older devices for the write booster's current size**
  Three tries at each suspend of the device, some seven lines in the log every
  few seconds. Once the buffer is used up, the device now stays awake until it
  has moved the data on.

- 2026-12-26 `452c4ab2b` **ANDROID: gts6lwifi: Let CX go off in suspend, and count the sleeps**
  Not seen on the tablet yet. The statistics are in
  `/sys/kernel/debug/qcom_stats`: `aosd` and `cxsd` should count up with each
  longer suspend.

- 2026-12-27 `c4f882aac` **arm64: dts: qcom: sm8150: Vote for the microSD controller's bandwidth**
  With the figures of Samsung's kernel. Without a vote, the card only had what
  other devices ask for. Not seen on the tablet yet.
