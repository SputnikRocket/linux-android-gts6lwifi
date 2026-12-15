# GPU

The Adreno 640, on upstream's msm driver, with stock's clocks, speed bins and
DDR bandwidth votes, and Mesa in userspace. It works, with occasional
hangchecks (a few per boot) that are not solved yet.

See also: the AOSP tree's bringup-notes/gpu.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, with what its message says it does.

- 2026-11-25 `4c75eb21c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Use per-device firmware paths**
  The remote processor firmware and the GPU zap shader are signed for this
  device and come from its own firmware partition (apnhlos). Name them
  qcom/sm8150/samsung/gts6lwifi/<file>, like other SM8150 devices in mainline
  do, so they can sit next to the linux-firmware files under one
  firmware_class.path. The AOSP build links that directory to the mounted
  firmware partition.

- 2026-12-08 `a8c768bb5` **arm64: dts: qcom: sm8150: Vote for the GPU's memory bandwidth**
  The A640's GMU sends no bandwidth votes of its own (its table has only an
  "off" level), so with no interconnect path the GPU ran at whatever DDR rate
  the rest of the system asked for, whatever its own load.
