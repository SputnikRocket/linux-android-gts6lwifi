# Sensors

The sensors run on the SLPI. FastRPC fixes let hexagonrpcd serve the SLPI's
sensor domain without crashing it. The two grip sensors are on the main
processor's I2C, with a driver of their own, to be tested.

An SMP2P entry tells the SLPI when the system suspends, and it then holds
back the events of sensors that aren't to wake it, for a HAL that asks for
that, as the AOSP tree's does. **To be tested**: `slpi-sleepstate` is in
`/sys/bus/platform/drivers/qcom_smp2p_sleepstate`, and in
`/sys/kernel/debug/wakeup_sources` only counts events of wake-up sensors.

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

- 2026-12-26 `1bdded560` **dt-bindings: iio: proximity: Add the ABOV A96T356**
  A touch microcontroller with two channels of capacitive proximity sensing,
  which Samsung's phones and tablets have as their grip sensors.

- 2026-12-26 `4b06bb0a8` **iio: proximity: a96t356: Add a driver for ABOV's A96T356**
  Each sensor tells, for two electrodes, that a hand or a body is close: an
  IIO proximity channel for each, with threshold events. The registers and
  the sequences are those of Samsung's driver (a96t3x6). Left out are the
  update of the sensor's firmware and waking the system for an event.

- 2026-12-26 `7b8f1c1a3` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the grip sensors**
  Two A96T356, each on an I2C bus of two GPIOs that no serial engine has, with
  one supply for both, as in Samsung's device tree.

- 2026-12-26 `9981ec54a` **ANDROID: gts6lwifi: Build the grip sensors' driver**
  And that of their I2C buses, which are GPIOs.

- 2026-12-27 `06dc62cf5` **dt-bindings: soc: qcom: Add the SMP2P sleep state**
  The sensor DSP of Qualcomm's SoCs holds back the events of sensors that
  aren't meant to wake the system while a bit of an SMP2P entry says that
  the application processor sleeps. Describe the node that drives that bit,
  and allow the entries in the SMP2P binding.

- 2026-12-27 `5e5819ab6` **soc: qcom: Add an SMP2P sleep state driver**
  The SLPI delivers an event at once unless it knows that the application
  processor sleeps, so each stream that runs across suspend, such as the one
  of a step counter, wakes the system with every event. Clear the sleep
  state's bit before suspend and set it again after resume, as Qualcomm's
  downstream driver does, to let the DSP hold back the events of streams
  that asked for that.

- 2026-12-27 `e425c5797` **arm64: dts: qcom: sm8150: Add the SLPI's sleep state**
  Add the SMP2P entries and the device that tell the SLPI when the system
  suspends. They are the ones of Qualcomm's downstream device tree.

- 2026-12-27 `c4461205f` **arm64: configs: gts6lwifi: Enable the SMP2P sleep state**
  The tablet's sensors run on the SLPI. Let it hold back the events that
  aren't meant to wake the tablet.

- 2026-12-27 `8d9b0ca5a` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Rename the second grip sensor's bus**
  `i2c-gripwifi`, as the binding takes one word after "i2c-". Its path in sysfs
  changes with it.
