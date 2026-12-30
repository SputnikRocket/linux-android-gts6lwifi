# GPU

The Adreno 640, on upstream's msm driver, with stock's clocks, speed bins and
DDR bandwidth votes, and Mesa in userspace. It works. The hangs, one per boot
and more on a long uptime, are gone: a fault while the SMMU stalls the GPU has
the driver save the GPU's state, which halted the command processor for good.

The page faults are gone too: the CCU (colour cache) reads from the start of
the 64 KiB block that a buffer's address is in, and nothing was mapped there
when the buffer started further on. All buffers now start on such blocks,
except those whose address userspace picks, as Mesa's Vulkan driver does: the
AOSP tree has a patch that aligns those too.

Stock's driver switches the GPU's core off between frames (IFPC, inter-frame
power collapse). This one can too since 2026-12-28, but it hasn't run on the
tablet, so it is off: `msm.enable_ifpc=1` in the kernel's command line turns it
on. If the GPU then hangs, or "fenced register write" or "irq fence poll
timeout" shows up in the log, it is the first suspect.

At some starts, the log has "Unable to load ... a640_zap.mdt", "gpu hw init
failed" and "Timeout waiting for GMU OOB set GPU_SET" after about 2.5 seconds.
Something opened the GPU before the partition with its zap shader was mounted.
The driver switches the GPU off, without the GMU's answer, and starts it anew
the next time it is opened. Nothing is wrong afterwards.

Left out, compared with stock:

* Adaptive clock distribution (ACD), which rides out dips of the supply at
  high clocks: stock only turns it on for the parts of speed bin 1 (675 MHz),
  and its table has two values for each level, where msm sends one.
* Limits management (LM), which throttles for the current drawn: msm has none,
  and the thermal zones and cooling maps stay in place of it.
* Preemption between priorities: msm has it for the A7xx and later only.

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

- 2026-12-22 `d83bc8d25` **drm/msm: Give small buffers 64 KiB blocks of the GPU's address space too**
  The faults that were left came from small surfaces, in blocks with an
  unmapped first page.

- 2026-12-22 `9405fc947` **drm/msm: Put buffers in large pages**
  The GPU's and the display's buffers were made of 4 KiB pages. Take blocks of
  up to 2 MiB where the memory has them, as stock does, for fewer IOMMU table
  walks.

- 2026-12-25 `d78f950ec` **drm/msm: Map several pages of a buffer for each fault**
  For the CPU's reads of a screen recording's frames, and all other mappings
  of graphics buffers.

- 2026-12-25 `66776f36c` **drm/msm: Map large pages of a buffer as such**
  8 faults for such a frame, where the pages and the address allow it.

- 2026-12-28 `b9b5ec3d5` **drm/msm/a6xx: Choose IFPC with a module parameter**
  `msm.enable_ifpc`: 0 is off, 1 is on, and -1, the default, is each GPU's own
  setting, which is off for the A640 until it has run on the tablet.

- 2026-12-28 `c92fba375` **drm/msm/a6xx: Support IFPC on the A640**
  With stock's lists of the registers that the command processor restores, and
  stock's markers around each submit.
