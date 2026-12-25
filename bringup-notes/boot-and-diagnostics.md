# Boot and diagnostics

The boot image layout the bootloader wants (the DTBs appended, a dtbo that
applies), a longer command line, Samsung's restart reasons, and, for
diagnostic builds only, a driver that keeps the kernel log where TWRP can read
it after a failed boot.

See also: the AOSP tree's bringup-notes/boot-and-diagnostics.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `76edc86a4` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add a dtbo placeholder**
  Samsung's bootloader (Qualcomm ABL) boots through its DTBO path whenever the
  dtbo partition holds a valid DTBO image: it picks the appended base DTB by
  SoC ID, then must find and apply a board overlay from the dtbo partition, or
  it refuses to boot. The stock overlays target downstream labels the mainline
  DTB does not have, so they cannot be applied.

- 2026-11-25 `91010a78a` **ANDROID: gts6lwifi: Build a TWRP flashable zip in the workflow**
  Add a TWRP installer (.github/twrp/update-binary, POSIX sh) and a workflow
  step that assembles boot.img, dtbo.img, SHA256SUMS and the installer into
  the layout of a flashable zip. The artifact is uploaded unpacked: GitHub
  zips artifacts for download, so the downloaded "gts6lwifi-mainline-
  twrp-<run>.zip" is itself the flashable zip, with META-INF/ at its root and
  nothing to unpack first.

- 2026-11-25 `1e22b944c` **ANDROID: gts6lwifi: Add a splash-only diagnostic build and a readable console font**
  The first boot on hardware shows the bootloader screen, then briefly white
  bars, then goes black. The bars are most likely the kernel log on the splash
  framebuffer in an 8x16 font, which at 2560x1600 is too small to read. The
  blackout then fits the display takeover: dispcc reprograms both display PLLs
  at probe, and the DSI hosts and panel driver reinitialize the panel, which
  then does not come back. A crash would look the same.

- 2026-11-25 `80c0ae789` **ANDROID: gts6lwifi: Add a USB serial console diagnostic build**
  The gts6lwifi panel is a command mode panel, and the bootloader does not
  leave the display engine refreshing it, so nothing the kernel draws on the
  splash framebuffer shows. Without a working display driver, nothing about
  the boot is visible.

- 2026-11-25 `b6a853cb6` **ANDROID: misc: Add gts6lwifi boot diagnostics**
  The Galaxy Tab S6 has no serial port within reach, and while the mainline
  port is brought up neither its display nor its USB works, so a boot that
  goes wrong leaves no trace at all.

- 2026-11-25 `0b46397d0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the PON restart reasons**
  Describe the restart reasons the bootloader reads from the PON spare
  register: 1 for recovery and 2 for the bootloader, as on other Qualcomm
  platforms, so that a restart into recovery boots TWRP.

- 2026-11-25 `7717ae7fc` **ANDROID: gts6lwifi: Keep the boot log for TWRP, add a reboot_to_recovery build**
  Build the boot diagnostics in: with sec_log= from the bootloader, the kernel
  log ends up in /proc/last_kmsg of the next Samsung kernel.

- 2026-11-25 `4436ce02a` **ANDROID: misc: gts6lwifi-diag: Save the log to the debug partition**
  The timed restart works: the bootloader then boots recovery with BootReason
  1, so the kernel was still running 60 s into the boot. But its log was not
  in /proc/last_kmsg: restarts on this tablet are hard resets ("HARD_RESET by
  PS_HOLD", even when asked for a warm one), which apparently lose memory.
  Samsung's kernels save their log to the debug partition at every restart
  instead, 1 MiB in and 2 MiB long, in sec_log_buf format.

- 2026-11-25 `c532ae27d` **ANDROID: gts6lwifi: Read the reboot_to_recovery log from the debug partition**
  Give reboot_to_recovery builds log_buf_len=4M so the 2 MiB slot holds the
  whole boot, and document reading the slot with dd in TWRP. Note what the
  bootloader's part of /proc/last_kmsg tells.

- 2026-11-25 `3974c0722` **ANDROID: misc: gts6lwifi-diag: Save the log where the bootloader leaves it**
  The bootloader copies its RAM log buffer over the debug partition's kernel
  log slot at every boot ("LogFlush:SecDebugLog Flushing"), so by the time
  TWRP runs, what the mainline kernel saved there is gone: the slot read back
  from TWRP held Samsung's own header and log.

- 2026-11-25 `02229998c` **ANDROID: gts6lwifi: Pass sec_log= early, read the log from the 6 MiB slot**
  The bootloader appends sec_log= to the command line, but its additions run
  past the 2047 characters a mainline kernel keeps, so whether the kernel sees
  it depends on what else it appends. Give the same value in the boot.img
  command line too. Document the new slot.

- 2026-11-25 `91d8007df` **ANDROID: misc: gts6lwifi-diag: Save the log at every orderly restart**
  With storage working, the kernel gets as far as Android's init, which may
  well restart the tablet before reboot_after does. Save the log from a reboot
  notifier instead, as Samsung's sec_log_store() does, so every orderly
  restart and power-off leaves it in the debug partition; the timed restart
  now saves it through the same path.

- 2026-11-25 `b20735e5b` **ANDROID: misc: gts6lwifi-diag: Report a boot status word via the RTC alarm**
  Even with LDO17A fixed, the kernel still finds no debug partition, so there
  is no log to read. The PMIC still works (the restart reason gets through),
  and the bootloader and TWRP's kernel both print the PMIC RTC alarm value at
  boot ("[SAPA] ALARM=", "sapa_load_alarm: ... pmic=").

- 2026-11-25 `364e1346f` **ANDROID: misc: gts6lwifi-diag: Report a probe stuck at restart**
  Deferred probes run one after another from a single work item, so one probe
  that hangs (on a register whose clock is off, say) keeps every later device
  from probing, while the rest of the kernel carries on: the picture the
  tablet shows. really_probe() holds the device lock for the whole probe, so
  report a platform device whose lock is held at restart, in the log by name
  and in the status word as bit 28. The marker shrinks to the top three bits,
  101, which still keeps the alarm decades away.

- 2026-11-25 `80892a572` **ANDROID: arm64: Raise COMMAND_LINE_SIZE to 4096**
  Samsung's bootloader on the Galaxy Tab S6 appends about 2000 characters to
  the boot image's command line. With the 2048 byte limit the kernel cut it
  mid-parameter, dropping the rest of androidboot.* and passing the leftover
  fragment ("an") to init as an argument.

- 2026-11-25 `7e55412b9` **ANDROID: misc: gts6lwifi-diag: Save the log with bios, and periodically**
  With Android getting past its first stage, the log was no longer saved at
  the restart: the boot status reported the debug partition found but the
  write failed. The task restarting the tablet is then Android's init, and
  writing through the block device file goes through the LSM, which does not
  let init write to a block device. Submit bios for the slot instead, then
  flush the write cache.

- 2026-11-25 `0866fb316` **ANDROID: gts6lwifi: Turn off lockdep**
  android-mainline's gki_defconfig enables PROVE_LOCKING, and with it
  DEBUG_LOCK_ALLOC, DEBUG_SPINLOCK, DEBUG_MUTEXES and friends: debugging that
  slows every lock in the kernel down, and that filled the boot log with
  reports about locking orders in the core. Turn it off; the selected options
  have to be turned off by name, as gki_defconfig has already written them to
  the config.

- 2026-11-25 `77df6ec57` **ANDROID: gts6lwifi: Build zram in**
  gki_defconfig has zram as a module, and nothing on this device loads
  modules: the boot image's ramdisk is AOSP's first stage init alone.
  Android's fstab sets up zram0 as swap, so build zram in.

- 2026-11-25 `efb78db2f` **ANDROID: misc: gts6lwifi-diag: Probe for the panel's TE signal**
  The display engine finishes every command mode frame at about 30 per second,
  which is what the tear check gives when the panel's TE pulses never arrive:
  the read pointer then runs to twice the frame height before it wraps. With
  gts6lwifi_diag.te_probe=1, sample the read pointer of both pingpong blocks
  for 100 ms a few times during the boot, while the display engine is powered,
  and log the frame count and the range of its line counter: with TE it stays
  within one frame.

- 2026-11-25 `ac02695ff` **ANDROID: misc: gts6lwifi-diag: Probe the tear check where SM8150 has it**
  The TE probe found the tear check off on both pingpong blocks all through a
  boot in which every command mode frame completes. From DPU 5.0 (SM8150) on,
  mainline does the tear check in the interface blocks (has_intf_te): the
  pingpong ones are not used. Sample INTF_1 and INTF_2, the two DSI
  interfaces, instead, and log their vsync source selection too.

- 2026-11-25 `43350e5f3` **ANDROID: misc: gts6lwifi-diag: Log the interfaces' autorefresh state**
  Show whether autorefresh is still on for each DSI interface at every TE
  probe, to tell whether the bootloader's is gone.

- 2026-11-26 `854136d52` **ANDROID: misc: gts6lwifi-diag: Dump the display registers, bootloader's and Linux's**
  The panel takes frames from the bootloader and shows them, but under Linux
  it goes dark after Display On, with no TE and its error flag asserted,
  although the PHY timings, stream setup and trigger settings all match the
  stock kernel's. To find what Linux sets differently from the bootloader,
  gts6lwifi_diag.dsi_dump=1 logs the registers of both DSI controllers, PHYs
  and PLLs and of the display engine's top, control, interface and pingpong
  blocks: once at this driver's initcall, before the display driver probes, as
  the bootloader left them; and once more a few seconds into the boot, while
  all of them are powered, as Linux set them.

- 2026-11-26 `a4e52dd04` **ANDROID: gts6lwifi: Keep a 2 MiB kernel log**
  With GKI's 128 KiB, Android's first SELinux messages push the early boot out
  of the log before adb is up. The bootloader drops whatever follows the first
  511 bytes of the command line, which a log_buf_len= on top of the diagnostic
  options did not fit in: set the size in the config.

- 2026-11-26 `88156f937` **ANDROID: misc: gts6lwifi-diag: Make restarts with a command warm resets**
  "adb reboot recovery" restarted into Android, while the timed restart into
  recovery, a warm reset, reached TWRP. Both set the same restart reason in
  the PMIC (qcom-pon.c's mode-recovery), but the bootloader acts on it only
  after a warm reset, and the kernel's default is a cold one. Do what
  Qualcomm's and Samsung's kernels do: a restart with a command (recovery,
  bootloader) is a warm reset.

- 2026-11-30 `6e174a4f3` **ANDROID: misc: gts6lwifi-diag: Keep only the boot diagnostics**
  Drop what no longer belongs here now that the display works and the device
  boots Android: The tear effect probe and the display register dump served
  the display's bring-up.; Making restarts with a command warm resets is not a
  diagnostic: the bootloader acts on the restart reason only after a warm
  reset, which "reboot=warm" on the command line gets from mainline's PSCI
  code, as the AOSP device configuration now passes it.

- 2026-12-21 `9b53787fe` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Show the console from early in the boot**
  The splash framebuffer lists the panel's I/O supply, an LDO of the PM8150,
  whose regulators register only after the I2C peripherals have probed:
  simpledrm, and the kernel's console with it, waited until then, 1.3 s into
  the boot. A boot that fails before then leaves only the bootloader's splash,
  with nothing to read.

- 2026-12-21 `e51fc8ef7` **ANDROID: gts6lwifi: Show a panic's kernel messages on the screen**
  An oops restarts the tablet at once (panic on oops, with no panic timeout),
  and fbcon can't draw while the kernel panics. A crash early in the boot
  shows as the screen going black and the bootloader's splash coming back, and
  pstore doesn't keep the log over the restart.

- 2026-12-25 `fdfa757e8` **interconnect: debugfs: Leave out the test client, as mainline does**
  Two warnings at each boot, and a tainted kernel.
