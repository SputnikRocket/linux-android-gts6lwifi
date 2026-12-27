# Build and CI

The configuration fragment on top of gki_defconfig, and the GitHub Actions
workflow that builds the kernel, the dtbo and the modules.

See also: the AOSP tree's bringup-notes/build-and-ci.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `c05875a05` **ANDROID: gts6lwifi: Add kernel + boot.img GitHub Actions workflow**
  Build the gts6lwifi kernel with GitHub Actions, along the lines of the stock
  kernel repository's workflow: toolchain: the AOSP clang this ACK branch pins
  (CLANG_VERSION in bazel/constants.scl), from prebuilts/clang/host/linux-x86
  on the main-kernel branch as in ACK's manifest; cached, plus ccache; config:
  gki_defconfig + gts6lwifi.config (+ optional overrides).

- 2026-11-25 `82a83bf6a` **ANDROID: gts6lwifi: Build pahole for BTF in the workflow**
  gki_defconfig enables CONFIG_DEBUG_INFO_BTF. Ubuntu 24.04's pahole 1.25
  fails on this kernel ("Reached the limit of per-CPU variables: 4096"), so
  the vmlinux link fails. Build pahole v1.30 from git.kernel.org instead
  (statically linked against its own libraries, cached), and note the
  requirement for local builds in the README.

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

- 2026-11-25 `264d74b68` **ANDROID: gts6lwifi: Let different workflow variants build side by side**
  Starting a splash and a display build one after the other cancelled the
  first: the concurrency group was per branch. Make it per branch and variant.

- 2026-11-25 `7717ae7fc` **ANDROID: gts6lwifi: Keep the boot log for TWRP, add a reboot_to_recovery build**
  Build the boot diagnostics in: with sec_log= from the bootloader, the kernel
  log ends up in /proc/last_kmsg of the next Samsung kernel.

- 2026-11-25 `c532ae27d` **ANDROID: gts6lwifi: Read the reboot_to_recovery log from the debug partition**
  Give reboot_to_recovery builds log_buf_len=4M so the 2 MiB slot holds the
  whole boot, and document reading the slot with dd in TWRP. Note what the
  bootloader's part of /proc/last_kmsg tells.

- 2026-11-25 `02229998c` **ANDROID: gts6lwifi: Pass sec_log= early, read the log from the 6 MiB slot**
  The bootloader appends sec_log= to the command line, but its additions run
  past the 2047 characters a mainline kernel keeps, so whether the kernel sees
  it depends on what else it appends. Give the same value in the boot.img
  command line too. Document the new slot.

- 2026-11-25 `9defa1125` **ANDROID: gts6lwifi: Check RPMh regulator voltages at build time**
  A single RPMh regulator voltage that its hardware cannot make fails all of
  that PMIC's regulators at boot, and with them whatever they supply, with
  nothing on screen to show for it. Add a check that reads the voltage steps
  from qcom-rpmh-regulator.c and fails the build when a regulator in a DTB has
  none in its range, naming the nearest ones. Document it, and the diagnostic
  workflow inputs.

- 2026-11-25 `7e55412b9` **ANDROID: misc: gts6lwifi-diag: Save the log with bios, and periodically**
  With Android getting past its first stage, the log was no longer saved at
  the restart: the boot status reported the debug partition found but the
  write failed. The task restarting the tablet is then Android's init, and
  writing through the block device file goes through the LSM, which does not
  let init write to a block device. Submit bios for the slot instead, then
  flush the write cache.

- 2026-11-25 `fb85d5d4e` **ANDROID: arm64: dts: qcom: sm8150: Name the SoC bus "soc"**
  Android now gets to its second stage on the Galaxy Tab S6, where Samsung's
  vendor init.target.rc waits for
  /dev/block/platform/soc/${ro.boot.bootdevice} and links it as
  /dev/block/bootdevice, through which every vendor fstab entry (persist,
  cache, modem, firmware...) is mounted. With the bus called soc@0 the wait
  timed out after 5 s, and each of those mounts after 20 s more.

- 2026-11-25 `375ecbd5c` **ANDROID: gts6lwifi: Add a drm_debug workflow option**
  Add drm.debug=0x02 to the command line on request, for the MSM display
  driver's debug messages while the command mode panel does not show complete
  frames. Artifacts get a -drmdebug suffix.

- 2026-11-25 `bbd01981a` **ANDROID: gts6lwifi: Turn drm_debug into a display_test workflow option**
  Make the display bring-up option a choice: drm_debug as before, or one of
  the panel driver's bring-up switches on the command line, so each can be
  built side by side (the artifacts get the option as a suffix). It replaces
  the drm_debug boolean rather than adding an input: the workflow is at the
  ten inputs workflow_dispatch has long allowed.

- 2026-11-25 `efb78db2f` **ANDROID: misc: gts6lwifi-diag: Probe for the panel's TE signal**
  The display engine finishes every command mode frame at about 30 per second,
  which is what the tear check gives when the panel's TE pulses never arrive:
  the read pointer then runs to twice the frame height before it wraps. With
  gts6lwifi_diag.te_probe=1, sample the read pointer of both pingpong blocks
  for 100 ms a few times during the boot, while the display engine is powered,
  and log the frame count and the range of its line counter: with TE it stays
  within one frame.

- 2026-11-25 `aca79f04d` **ANDROID: drm/panel: samsung-amsa05rb06: Keep status reads out of the first modeset**
  With the status reads, the display never finished probing (the DSI hosts
  stayed unbound, and storage and USB, waiting behind it in deferred probe,
  never came up). The first read went out 20 ms after Display On, from a work
  item, while the first modeset was still going, and the MSM DSI host does not
  keep a read's bus turnaround clear of command mode frames. Read once,
  synchronously, right after Display On, before the first frame is sent, and
  the rest from 5 s on, well after probe. Make it opt in (status_log), and
  have the workflow's log-saving builds turn it on.

- 2026-11-26 `59a8d6f79` **ANDROID: gts6lwifi: workflow: Keep the command line within 511 bytes**
  Samsung's bootloader ignores the boot image's extra_cmdline, where the
  workflow put whatever did not fit in the first 511 bytes: diagnostic builds
  lost their last options that way. Refuse a longer command line instead, and
  leave log_buf_len= out of the diagnostic options, now that the config sets
  the log size.

- 2026-11-26 `9e23ff5a5` **ANDROID: gts6lwifi: workflow: Drop the Odin tar, speed up the build**
  The boot-img artifact keeps boot.img and dtbo.img, without the Odin tar of
  the two.

- 2026-11-30 `874c6d82b` **Revert "ANDROID: arm64: dts: qcom: sm8150: Name the SoC bus "soc""**
  The bus was renamed for Samsung's stock vendor partition, whose init scripts
  reach storage and devices through .../platform/soc/. AOSP's device
  configuration uses the mainline name, soc@0, so go back to it.

- 2026-11-30 `6e174a4f3` **ANDROID: misc: gts6lwifi-diag: Keep only the boot diagnostics**
  Drop what no longer belongs here now that the display works and the device
  boots Android: The tear effect probe and the display register dump served
  the display's bring-up.; Making restarts with a command warm resets is not a
  diagnostic: the bootloader acts on the restart reason only after a warm
  reset, which "reboot=warm" on the command line gets from mainline's PSCI
  code, as the AOSP device configuration now passes it.

- 2026-11-30 `dd99cb2b4` **ANDROID: gts6lwifi: CI: Build the kernel, dtbo.img and modules only**
  The boot.img the workflow assembled had an empty ramdisk and a command line
  for Samsung's stock Android, as did the TWRP zip around it. The AOSP device
  configuration builds its own boot.img around Image-dtb, and takes dtbo.img
  and the modules from the same run, so build those: dtbo.img now goes into
  the kernel artifact.

- 2026-12-15 `4d9d233d6` **ANDROID: gts6lwifi: config: Comments give reasons, not their history**
  The comments keep their reasons, without the history of how they were found.
  The configuration itself is unchanged.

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

- 2026-12-21 `1549fd694` **ANDROID: gts6lwifi: Build the MSM display driver as a module**
  The early display setup shows the kernel's console until Android loads it.
  Taken back below.

- 2026-12-22 `ad7d218af` **ANDROID: gts6lwifi: Build the MSM display driver in again**
  As a module it took over later in the boot, with the console's text garbled
  for a moment all the same, and the charging screen, which looks for a
  display once as it starts, came before it.

- 2026-12-24 `03801288b` **ANDROID: gts6lwifi: Keep three options as they were on android18-7.3**
  The boot image's boot arguments alone, the incremental file system built in,
  and no Gunyah drivers.

- 2026-12-24 `96cb5f293` **ANDROID: gts6lwifi: Leave out the IOMMU driver for pKVM's guests**
  New in this base's gki_defconfig, for a virtual machine's guest, which this
  kernel never is.

- 2026-12-24 `8ae0069f3` **ANDROID: gts6lwifi: Drop the options that turn lockdep off**
  This base's gki_defconfig doesn't turn it on: the configuration is the same
  without them.

- 2026-12-27 `454cbe5f3` **ANDROID: gts6lwifi: CI: Check the device trees, and pin the actions**
  The build warns if a device tree doesn't follow its bindings. The actions are
  up to date, and each is pinned to a commit.
