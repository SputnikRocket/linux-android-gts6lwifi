# Secure world

Samsung's signed trusted applications: keys, Gatekeeper, Widevine and the
fingerprint sensor's. The kernel can load them and talk to them (QSEECOM),
compiled but not yet tried on the tablet. Nothing in Android uses it yet.

See also: the AOSP tree's bringup-notes/secure-world.md, for the other tree's side, where it has one.

## What the tablet allows

* An unlocked bootloader doesn't keep the applications from loading, as far as
  LineageOS shows: its trees for this tablet run stock's qseecomd, keymaster,
  Gatekeeper and fingerprint library, and its Gatekeeper rules describe
  credential checks going through the secure world. They say most functions
  were checked on the LTE model (SM-T865), not on this one.
* SM8150's firmware has both interfaces, QSEECOM and smcinvoke, but stock's
  smcinvoke uses the older call (0x32000600). Mainline's QTEE driver uses a
  newer one, and stock's libraries for these applications use QSEECOM.
* Stock marks both common libraries (cmnlib, cmnlib64) as loaded by the
  bootloader, so Linux doesn't load them.

## What each feature still needs

* **All of them**: a supplicant in Android that serves the applications' file
  requests, and a first test that an application loads.
* **Keys**: KeyMint and Gatekeeper HALs for Samsung's application, `skeymast`,
  which does both. Its messages and Gatekeeper's commands are known (the AOSP
  tree's bringup-notes/trusted-app-protocols.md). Keymaster's commands are in
  stock's libkeymaster_helper, still to be read. KeyMint runs before /data is
  mounted, so what the application stores can't be only there. Moving to it
  means erasing /data, whose keys the software KeyMint holds. StrongBox is
  probably out: it is the SoC's secure processor, whose partition (spu)
  LineageOS found missing on the LTE model.
* **Fingerprint** (Egis ET713, optical, under the display): the sensor's power
  and reset (GPIOs 6 and 7), the panel's high brightness while it captures,
  and a fingerprint HAL. The application's protocol is in the same file. The
  sensor has no interrupt, and its SPI bus is the secure world's alone. The
  HAL also needs this driver to copy a command back, not only the response:
  `skeymast` answers over the command when asked for the token key.
* **Widevine L1**: Google's own Widevine library, which is closed and licensed
  to manufacturers. There is no open one to write a HAL around, so without
  stock's library it can't be done. L1 would also need video that stays in the
  secure world from the decoder to the panel, which mainline's Venus and
  display drivers don't do.

## Not known

* Stock tells the secure world which fields of a command are addresses
  ("whitelist" calls) when the firmware supports it. The driver uses the plain
  calls. If an application refuses commands with a buffer, look here first.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-12-26 `424499d75` **firmware: qcom: scm: add QSEECOM app loading and listener services**
  Loading trusted applications and the common libraries from a signed image,
  unloading them, and the listener services through which they ask Linux for
  files. From Dawid Wróbel and Sam Day's series
  (https://github.com/samcday/linux/pull/14).

- 2026-12-26 `cd5571bb9` **soc: qcom: mdt_loader: assemble an image as one contiguous blob**
  The secure world takes an application as one buffer, not placed segment by
  segment as a remote processor's firmware. From the same series.

- 2026-12-26 `3f74fcd24` **tee: add Qualcomm QSEECOM TEE driver**
  The secure world's applications through the TEE subsystem: `/dev/tee*` for
  commands, `/dev/teepriv*` to load applications and serve their requests.
  From the same series, whose authors ran it on SM8250.

- 2026-12-26 `87d1c2dc8` **tee: qseecom: load applications from a directory of the firmware path**
  So that Samsung's applications load from the firmware partition, as
  `qcom/sm8150/samsung/gts6lwifi/<name>`.

- 2026-12-26 `7e87b1cf5` **dt-bindings: firmware: qcom,scm: Allow a memory region on SM8150**
  For the next one.

- 2026-12-26 `0425f9c76` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Use the QSEECOM region**
  All memory shared with the secure world comes from the region stock's
  qseecom driver uses. This changes every such call, the loading of the
  remote processors' firmware included.

- 2026-12-26 `52dbb6056` **ANDROID: gts6lwifi: Enable the QSEECOM TEE driver**
  Modules, `tee.ko` and `qseecomtee.ko`, which nothing loads yet.
