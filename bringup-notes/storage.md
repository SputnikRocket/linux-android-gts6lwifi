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
  The link repeats a damaged frame by itself, so no data was lost. That these
  settings end it is likely, not proven: it also depends on the gear that the
  storage runs at.
