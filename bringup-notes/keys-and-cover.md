# Keys and cover

The power and volume keys, and the book cover's hall sensor (SW_LID).

See also: the AOSP tree's bringup-notes/keys-and-cover.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, with what its message says it does.

- 2026-11-25 `0b46397d0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the PON restart reasons**
  Describe the restart reasons the bootloader reads from the PON spare
  register: 1 for recovery and 2 for the bootloader, as on other Qualcomm
  platforms, so that a restart into recovery boots TWRP.

- 2026-11-25 `7717ae7fc` **ANDROID: gts6lwifi: Keep the boot log for TWRP, add a reboot_to_recovery build**
  Build the boot diagnostics in: with sec_log= from the bootloader, the kernel
  log ends up in /proc/last_kmsg of the next Samsung kernel.

- 2026-11-25 `c532ae27d` **ANDROID: gts6lwifi: Read the reboot_to_recovery log from the debug partition**
  Give reboot_to_recovery builds log_buf_len=4M so the 2 MiB slot holds the
  whole boot, and document reading the slot with dd in TWRP. Note what the
  bootloader's part of /proc/last_kmsg tells.
