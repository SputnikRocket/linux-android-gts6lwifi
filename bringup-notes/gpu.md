# GPU

The Adreno 640, on upstream's msm driver, with stock's clocks, speed bins and
DDR bandwidth votes, and Mesa in userspace. It works, with page faults and
hangchecks from the first drawing on, with either Mesa build, and with UBWC
off as well. Both have a cause now, with fixes to be tested:

- The faults: the CCU (colour cache) reads from the start of the 64 KiB block
  that a buffer's address is in, and nothing is mapped there when the buffer
  starts further on. Large buffers now start on such a block.
- The hangs: a fault while the SMMU stalls the GPU on faults has the driver
  save the GPU's state, which halted the command processor for good. The hang
  detection then reset the GPU. The stall is on again only once the saved
  state is gone, which devcoredump drops after 5 minutes: hence hangs 302 s
  or more apart on a long uptime. The CP is now left running.

Buffers whose address userspace picks, as Mesa's Vulkan driver does, keep
their alignment of a page, and may still fault.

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

- 2026-12-22 `1f8a4c12b` **drm/msm/a6xx: Don't halt the CP for a fault's state dump**
  Saving the GPU's state after a fault halted the SQE, which nothing started
  again: each such dump ended in a hangcheck. Leave it running, and its
  registers out of that dump.

- 2026-12-22 `59e22026e` **drm/msm: Align large buffers to 64 KiB in the GPU's address space**
  Buffers of 64 KiB and more start on a 64 KiB block, as the CCU reads from
  the start of one, and as Qualcomm's driver aligns them.
