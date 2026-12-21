# GPU

The Adreno 640, on upstream's msm driver, with stock's clocks, speed bins and
DDR bandwidth votes, and Mesa in userspace. It works, with occasional
hangchecks (a few per boot) and many more page faults: the CCU (colour cache)
reads 64 KiB aligned addresses that aren't mapped, from the first drawing on,
with either Mesa build, and with UBWC off as well.

A hang follows a fault only while the SMMU stalls the GPU on faults, for the
driver to save its state. That takes 90 to 180 ms, more than the hang
detection allowed (50 ms at 675 MHz, 130 ms at 257 MHz), so the GPU counted as
hung and was reset. The stall is on again only once the saved state is gone,
which devcoredump drops after 5 minutes: hangs on a long uptime are 302 s or
more apart, and closer when the state was read and cleared. The hang detection
threshold is now stock's, 0.32 s at 675 MHz, which should stop the hangs (to be
tested), but not the faults. Their cause is open: it takes a whole GPU state
dump, with its list of buffers, to see what lies next to the addresses.

See also: the AOSP tree's bringup-notes/gpu.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `188747de6` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Use per-device firmware paths**
  The remote processor firmware and the GPU zap shader are signed for this
  device and come from its own firmware partition (apnhlos). Name them
  qcom/sm8150/samsung/gts6lwifi/<file>, like other SM8150 devices in mainline
  do, so they can sit next to the linux-firmware files under one
  firmware_class.path. The AOSP build links that directory to the mounted
  firmware partition.

- 2026-12-08 `6c3e5fa6e` **arm64: dts: qcom: sm8150: Vote for the GPU's memory bandwidth**
  The A640's GMU sends no bandwidth votes of its own (its table has only an
  "off" level), so with no interconnect path the GPU ran at whatever DDR rate
  the rest of the system asked for, whatever its own load.

- 2026-12-21 `1a883bf21` **drm/msm/a6xx: Give the A640 family its hang detection threshold**
  The hang interrupt came after 50 ms without progress at 675 MHz, where
  Qualcomm's driver waits for 0.32 s: a slow but healthy draw could count as a
  hang.

- 2026-12-21 `3dff286da` **drm/msm/a6xx: Take Qualcomm's texture cache clock hysteresis for the A640**
  The clock of the texture units' FCHE block was gated at once after use,
  where Qualcomm's table keeps it on for a while.
