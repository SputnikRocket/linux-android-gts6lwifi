# Secure world

Samsung's signed trusted applications: keys, Gatekeeper, Widevine and the
fingerprint sensor's. The kernel can load them and talk to them (QSEECOM),
compiled but not yet tried on the tablet. The AOSP tree has HALs for keys,
Gatekeeper and the fingerprint sensor on it, off by default until then.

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

* **All of them**: a first test that an application loads.
* **Keys**: the HALs are written, for Samsung's application `skeymast`. Moving
  to them means erasing /data, whose keys the software KeyMint holds.
  StrongBox is out: it is the SoC's secure processor, for which mainline has
  no driver, and whose partition (spu) LineageOS found missing on the LTE
  model.
* **Fingerprint** (Egis ET713, optical, under the display): the HAL is
  written, for the application `dualfp`. The kernel gives it the sensor's power
  and reset (GPIOs 6 and 7) as a GPIO chip, through the GPIO aggregator. The
  sensor has no interrupt, and its SPI bus is the secure world's alone.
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

- 2026-12-28 `f4754bc28` **tee: qseecom: Return a request that the application answers over**
  `skeymast` does that when asked for the key that signs tokens.

- 2026-12-28 `7c66015a1` **dt-bindings: gpio: Add the Egis ET713 fingerprint sensor**
  For the next ones.

- 2026-12-28 `f0d7b0d84` **gpio: aggregator: Add the Egis ET713 fingerprint sensor**
  So that its two lines are one GPIO chip for the HAL, without a driver of
  its own.

- 2026-12-28 `16ba13196` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the fingerprint sensor**
  Its power and reset lines.

- 2026-12-28 `30e1d31b5` **ANDROID: gts6lwifi: Enable the fingerprint sensor's GPIO chip**
  Built in.

- 2026-12-28 `16f414f21` **tee: qseecom: Hand over a response buffer that has something in it**
  The fingerprint application looks for the size of the buffer there.
