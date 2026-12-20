# Sensors

The sensors run on the SLPI. FastRPC fixes let hexagonrpcd serve the SLPI's
sensor domain without crashing it.

See also: the AOSP tree's bringup-notes/sensors.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-12-06 `56bb5f48c` **misc: fastrpc: Map SM8150's SDSP buffers at the address with the SID**
  FastRPC gives a DSP the IOVA of a buffer with the session's SID in bits 32
  and up, and the path from the DSP to the SMMU takes those bits off again. On
  SM8150 the SLPI's path doesn't: the SMMU looks up the whole address, and
  since the buffer is mapped at the IOVA without the SID, the DSP's first
  access faults. When a client attaches to the SLPI's sensor PD, the PD faults
  reading the attach request and crashes: arm-smmu 15000000.iommu: Unhandled
  context fault: fsr=0x402, iova=0x1fffff000, fsynr=0x7f0001, cbfrsynra=0x5a1,
  cb=12 qcom_q6v5_pas 2400000.remoteproc: fatal error received:
  err_qdi.c:964:EX:sensor_process:0x1:frpck_0_0:0x5b:PC=0xb21a06f4

- 2026-12-08 `0758acd9e` **misc: fastrpc: Don't let a suspend interrupt a remote call**
  A user's remote call waits for the DSP's answer interruptibly. Freezing for
  a suspend wakes such a wait with a fake signal, so the call returns
  -ERESTARTSYS, keeping its context, and is restarted after the resume as a
  new call, which the DSP gets while it still has the first one. On SM8150 the
  SLPI's sensor process, whose reverse calls hexagonrpcd serves, then crashed
  on nearly every resume ("EX:sensor_process:0x1: frpc_dsp:0x6e" or "0x70",
  right as tasks were thawed), and the SLPI restarted.

- 2026-12-15 `a726bdaa3` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: List what is still undescribed**
  The header still named the S2MM005, the SM5705's charger and fuel gauge and
  the Cirrus Logic audio path as undescribed, though the board now has all
  three. It lists what is left: the Wacom digitizer, the pogo-pin keyboard's
  controller and the grip sensors, which have no mainline drivers, and the
  PMIC's flash LED; the fingerprint sensor's bus belongs to the secure world.
