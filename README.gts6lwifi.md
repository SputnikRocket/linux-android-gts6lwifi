# Android Common Kernel (android18-7.3) for the Galaxy Tab S6 Wi-Fi

This is the Android Common Kernel's `android18-7.3-lts` branch (Linux 7.3.6)
ported to the Samsung Galaxy Tab S6 Wi-Fi, SM-T860 (`gts6lwifi`,
Snapdragon 855 / SM8150). Samsung's 4.14 kernel in
[linux-samsung-gts6lwifi](https://github.com/SputnikRocket/linux-samsung-gts6lwifi)
is the hardware reference.

Its userspace is AOSP (Android 17) with mainline graphics, from
[AOSP-android_device_samsung_gts6lwifi](https://github.com/SputnikRocket/AOSP-android_device_samsung_gts6lwifi):
that tree builds the boot image around this kernel and installs its
modules. Everything Android needs for this hardware is on the vendor
partition, so a generic system image (GSI) can run on it too.

## Status

The tablet boots Android 17 (AOSP). Each feature's history, commit by
commit, is in [bringup-notes](bringup-notes/README.md).

| Feature | State | Notes |
|---|---|---|
| CPU, RPMh, clocks, pinctrl, interconnects, SMMU, PMICs (PM8150, PM8150L) | Works | [platform](bringup-notes/platform.md), [power and thermal](bringup-notes/power-and-thermal.md) |
| Storage: UFS, microSD | Works, with the UFS controller's inline crypto engine (ICE) for Android's file encryption | [storage](bringup-notes/storage.md) |
| Display: AMSA05RB06 AMOLED, 2560x1600, dual DSI, command mode | Works: Samsung's 256 brightness levels with smart dimming, the high brightness mode to 500 nits (also at full brightness, with the panel's `sunlight_boost`), the stock calibration's sRGB colour or Samsung's other colour modes, switched at run time (`screen_mode`). White corrected for each panel, and the current of bright pictures limited, as stock. No white bars or SMMU faults at boot. To be tested: colours converted by the planes (`COLOR_PIPELINE`), and dithering | [display](bringup-notes/display.md) |
| Touchscreen: STM FTS1BA90A | Works, 10 fingers, double tap to wake, Samsung's game mode (`game_mode`). After most boots it sensed nothing until the screen had been off and on: fixed by sending the panel's setting for it again. To be tested: its charger mode, palms told from fingers, starting it again after an error, a glove mode, a mode for the noise of a monitor, and a single tap with the screen off | [touchscreen](bringup-notes/touchscreen.md) |
| GPU: Adreno 640 | Works (Mesa in userspace), without hangs or page faults. To be tested: switching its core off between frames, as stock does, which is off without `msm.enable_ifpc=1` | [GPU](bringup-notes/gpu.md) |
| Video encoder and decoder: Venus (IRIS1) | H.264, HEVC, VP8 and VP9 play, with seeking, and screen recording works. Recording with the Camera app hangs the encoder. To be tested: 10-bit HEVC and VP9, MPEG-2, encoding HEVC (with 10 bits as well), and the restart of firmware that hangs | [video codecs](bringup-notes/video-codecs.md) |
| Cameras: S5K3M5, S5K5E9, S5K4HA on CAMSS | All three sensors probe; the front and ultra wide cameras give pictures; the rear one didn't, and its new settings are not tested yet | [cameras](bringup-notes/cameras.md) |
| Speakers: four CS35L41 | Work, with stock's speaker protection and brownout protection, from three of the ADSP's streams (fast, deep buffer and multichannel). A display's speakers over DisplayPort, as a jack while the display has audio, with compressed playback for music the DSP decodes (untested) | [audio](bringup-notes/audio.md) |
| Microphones: two, on a CS48L33 | Work | [audio](bringup-notes/audio.md) |
| USB-C: S2MM005, SM5705 MUIC, PTN36502 | Device and host (OTG), USB 3 both ways, charging. DisplayPort out works with the plug both ways. Four DisplayPort lanes where the adapter carries no USB 3. USB with a PC works after a display was unplugged, and with the screen off. While the tablet powers another phone or tablet, its boost cut out twice a second (fixed, to be tested). A 5120x1440 display drops the connection after some seconds, likely because of its adapter. The PD contract, with the fixed PDO up to 9 V and 15 W asked for, and Samsung AFC and Quick Charge 2.0 at 9 V (untested). Moisture detection, a cable check before 9 V, turning USB data off or the power drawn from the port, power profiles, DisplayPort's state, and full 5 V current over a bad cable (untested) | [USB-C and DisplayPort](bringup-notes/usb-c-and-displayport.md) |
| Battery: SM5705 fuel gauge and charger | Works: level, voltage, current, charge left, stock's charge currents and temperature limits. Untested: fast charging to 15 W (3 A of charge), the charger as a cooling device, and userspace holding the charging off (`charge_behaviour`) or lowering the float voltage, for the AOSP tree's charge limit and ageing compensation | [battery and charging](bringup-notes/battery-and-charging.md) |
| Wi-Fi: WCN3998 (ath10k) | Station, hotspot (2.4 and 5 GHz), Wi-Fi Direct. The firmware crashed on leaving one particular access point (fixed, to be tested) | [Wi-Fi](bringup-notes/wifi.md) |
| Bluetooth: WCN3998 (hci_qca) | Works, A2DP included | [Bluetooth](bringup-notes/bluetooth.md) |
| ADSP, CDSP, SLPI, modem | Start | [remote processors](bringup-notes/remote-processors.md) |
| Sensors: accelerometer, gyroscope, magnetometer, light (on the SLPI) | Work, through the AOSP tree's sensors HAL | [sensors](bringup-notes/sensors.md) |
| Vibrator | Works (`regulator-haptic`) | [vibrator](bringup-notes/vibrator.md) |
| Power and volume keys, cover hall sensor | Work | [keys and cover](bringup-notes/keys-and-cover.md) |
| Suspend | Works | [power and thermal](bringup-notes/power-and-thermal.md) |
| Debug UART | `uart2` (GPIO 85/86) as `ttyMSM0`, 115200n8 | [boot and diagnostics](bringup-notes/boot-and-diagnostics.md) |
| Keyboard cover with touchpad (EF-DT860), on the pogo pins | Keys, touchpad, waking by a key, and fast charging with the cover attached (written from Samsung's driver, to be tested) | [Keys and cover](bringup-notes/keys-and-cover.md) |
| S Pen: Wacom W9021 | To be tested: position, pressure, tilt, height, the side button, whether the pen is on the tablet's back, gestures that wake the tablet, charging the pen, and the compensation for the keyboard cover | [S Pen](bringup-notes/s-pen.md) |
| Grip sensors: two A96T356 | To be tested: IIO proximity sensors with events, for the AOSP tree's sensors HAL | [sensors](bringup-notes/sensors.md) |
| Secure world (keys, fingerprint sensor, Widevine) | The kernel can load Samsung's trusted applications and talk to them; not tried on the tablet yet. HALs for the keys and the sensor are in the AOSP tree, off by default | [secure world](bringup-notes/secure-world.md) |

## What is in the tree

The first commit imports the Android Common Kernel without history: the
tree of `https://android.googlesource.com/kernel/common` `android18-7.3-lts`
at commit `bb4050205abc`: all of the stable release 7.3.6, and Google's own
`android18-7.3` up to 23 December 2026. The commits on top of it are the port.
Commits for upstream code use the subsystem's prefix; `FROMLIST:` commits
are fixes posted upstream, and `ANDROID: gts6lwifi:` commits are this
board's configuration, documentation and boot diagnostics.

| Where | What |
|---|---|
| `arch/arm64/boot/dts/qcom/sm8150-samsung-gts6lwifi.dts` | The board, from Samsung's device tree; `sm8150p-samsung-gts6lwifi.dts` for the board revisions with an SM8150P (SoC ID 361) |
| `arch/arm64/boot/dts/qcom/sm8150-samsung-gts6lwifi-dtbo.dtso` | The overlay for the dtbo partition, which the bootloader requires (see [Boot](#boot)) |
| `arch/arm64/boot/dts/qcom/sm8150.dtsi` | SM8150's camera subsystem and CCI, Venus, the audio DSP services (APR), the voltage and bandwidth that the UFS controller needs, and the CPUs' memory bandwidth (see [Performance and power](#performance-and-power)) |
| `arch/arm64/configs/gts6lwifi.config` | The config, on top of `gki_defconfig`. It leaves out what the tablet can never have or have plugged in: other SoCs' drivers, PCI, firmware interfaces SM8150's firmware lacks, and virtual machine guests' devices. Anything USB-C, Bluetooth or the microSD slot can bring stays |
| `drivers/gpu/drm/panel/panel-samsung-amsa05rb06-*` | The panel driver, and Samsung's smart dimming; its colour mode and sunlight boost attributes |
| `drivers/gpu/drm/msm/`, `drivers/phy/qualcomm/phy-qcom-qmp-combo.c`, `drivers/clk/qcom/dispcc-sm8250.c` | DisplayPort's lanes as the PHY has them, its power references, and training the link again; the PHY's way from DisplayPort back to USB; the DSI host's deferred continuous clock (`qcom,defer-continuous-clock`); the handover from the bootloader's display (autorefresh stopped and pipes unstaged before the IOMMU attaches, on every interface of a bonded panel; the display clock left running at registration); when a command mode panel shows a frame, by its TE; SM8150's colour conversion in the planes |
| `drivers/phy/qualcomm/phy-qcom-qmp-ufs.c` | SM8150's settings for storage at HS-G3, and the rest of those at HS-G4 |
| `drivers/ufs/host/ufs-qcom.c`, `drivers/ufs/core/ufshcd.c` | The adaptation time of the device's receivers, and the write booster of the tablet's UFS 3.0 device |
| `drivers/input/touchscreen/fts1ba90a.c` | The touchscreen driver, with Samsung's game mode, glove mode, and taps with the screen off |
| `drivers/input/keyboard/samsung-ef-dt860.c`, `drivers/fpga/ice40-spi.c` | The keyboard cover's driver; the supply of the FPGA between the pogo pins and the I2C bus, and its image in transfers that the SPI controller's DMA takes |
| `drivers/input/touchscreen/wacom_w9000.c` | The S Pen digitizer's driver: the W9021, its tilt, the pen on the tablet's back, its gestures on the dark screen, its charger, its power following the panel, and the compensation for the keyboard cover |
| `drivers/soc/qcom/smp2p_sleepstate.c` | Tells the SLPI when the system suspends, for it to hold back the sensor events that aren't to wake it |
| `drivers/extcon/extcon-sm5705.c` | The SM5705's MUIC: USB's data lines, the port's type, the USB role on its way to the controller, Samsung AFC and Quick Charge 2.0, the port's supply with the Type-C controller's Rp or PD contract, keeping the tablet awake on a computer's port, and whether the keyboard cover is attached |
| `drivers/usb/typec/s2mm005.c` | The S2MM005 USB Type-C and PD controller, with DisplayPort alternate mode and the PD contract |
| `drivers/iio/proximity/a96t356.c` | The grip sensors |
| `drivers/power/supply/sm5705_fuel_gauge.c`, `sm5705_charger.c`, `power_supply_core.c` | The SM5705's fuel gauge and charger (whose boost powers the USB port for OTG; fast charging; a cooling device; userspace's charge behaviour and float voltage), and the battery's charging past its alert temperatures |
| `drivers/media/platform/qcom/venus/` | SM8150's video encoder and decoder (IRIS1) |
| `drivers/media/platform/qcom/camss/`, `drivers/media/i2c/s5k4ha.c` | SM8150's camera subsystem (Titan 175), and the S5K4HA and S5K5E9 sensors |
| `sound/soc/qcom/sm8250.c`, `sound/soc/codecs/cs35l41*`, `cs48l32*` | TDM speakers and Quinary MI2S capture on the SM8250 machine driver (which now takes SM8150); the amplifiers' slot width and brownout controls; the CS48L33 and its microphone supply and bias, and its DSP, which can listen for hotwords and wake the tablet |
| `sound/soc/qcom/qdsp6/q6asm.c`, `q6asm-dai.c` | Compressed playback's volume and position, its pause and end while it drains, and the gapless next track's stream; a stream that starts again after an underrun |
| `drivers/net/wireless/ath/ath10k/` | WCN3990-family fixes, some of them posted upstream: protected management frames, disconnecting, and recovering from a firmware crash |
| `net/qrtr/`, `drivers/soc/qcom/qcom_pd_mapper.c`, `drivers/misc/fastrpc.c` | QRTR announcements, SM8150's sensor protection domain, and FastRPC buffers for SM8150's SLPI |
| `drivers/soc/qcom/rpmh*.c`, `drivers/regulator/qcom-rpmh-regulator.c` | No RPMh reads on SM8150, where they hang (see [PMICs and regulators](#pmics-and-regulators)) |
| `drivers/soc/qcom/socinfo.c`, `include/dt-bindings/arm/qcom,ids.h` | SoC ID 361, SM8150P |
| `arch/arm64/include/uapi/asm/setup.h` | `COMMAND_LINE_SIZE` 4096 (see [Boot](#boot)) |
| `drivers/misc/gts6lwifi-diag.c`, `drivers/usb/gadget/` | Boot diagnostics, and fixes for a USB serial console, for diagnostic builds only (see [Debugging](#debugging)) |
| `Documentation/devicetree/bindings/` | Bindings for the panel, touchscreen, keyboard cover, the iCE40 FPGA's supply, MUIC, fuel gauge, charger, S2MM005, SM8150's Venus, CAMSS and CCI, the S5K4HA and S5K5E9, the battery's alert-temperature charging, the board's compatible, the DSI property and the SM8150 sound card |
| `.github/` | The CI build, which also checks the device trees against their bindings |
| `bringup-notes/` | Each feature's state and history |

The new drivers, bindings and device trees pass `checkpatch.pl --strict`,
`dt_binding_check` and `dtbs_check`, and build without warnings with
`W=1`.

## Building

### GitHub Actions

Run **Actions > Build kernel > Run workflow**. It builds the kernel, the
device trees and the modules, and uploads two artifacts:

* `gts6lwifi-mainline-kernel-<run>`: `Image-dtb` (the kernel with the
  device trees appended, as the bootloader wants it), `dtbo.img`, and
  `Image`, the DTBs, the config, `System.map` and the build log.
* `gts6lwifi-mainline-modules-<run>`: the modules, as a tarball of
  `lib/modules/<release>/` (stripped and signed).

For the AOSP build, take `Image-dtb`, `dtbo.img` and the modules from the
**same run**: the modules' version magic holds the commit, and they are
signed with a key made for that build, so they load only into its kernel.
The AOSP tree's README says where to put them.

| Input | Default | |
|---|---|---|
| `defconfig` | `gki_defconfig` | The base config |
| `config_fragments` | `gts6lwifi.config` | Merged on top. The build fails if an option in a fragment does not stick |
| `extra_config` | empty | One-off overrides, e.g. `CONFIG_SM_DISPCC_8250=y` |
| `dtb_names` | both gts6lwifi DTBs | Appended to the kernel |
| `dtbo_name` | the gts6lwifi overlay | Packaged as `dtbo.img` |
| `diagnostics` | off | Builds in the boot diagnostics (see [Debugging](#debugging)); artifacts get a `-diag` suffix |

The build also fails if an RPMh regulator in a DTB asks for a voltage its
hardware cannot make (`.github/scripts/check-rpmh-voltages.py`): the
regulator core would fail all of that PMIC's regulators at boot, and
storage, USB and the display with them, without a visible error.

The toolchain is the AOSP clang this ACK branch pins (`CLANG_VERSION` in
`bazel/constants.scl`), from `prebuilts/clang/host/linux-x86` on the
`main-kernel` branch, cached between runs.

### Locally

```bash
export PATH=/path/to/clang-<CLANG_VERSION>/bin:$PATH
```

```bash
make O=out ARCH=arm64 LLVM=1 gki_defconfig gts6lwifi.config
```

```bash
make O=out ARCH=arm64 LLVM=1 -j$(nproc) Image modules \
    qcom/sm8150-samsung-gts6lwifi.dtb qcom/sm8150p-samsung-gts6lwifi.dtb \
    qcom/sm8150-samsung-gts6lwifi-dtbo.dtbo
```

The workflow's Python makes `Image-dtb` and `dtbo.img` from those. Host
packages: `bc bison flex libssl-dev libelf-dev libdw-dev cpio kmod`, and
pahole 1.26 or newer for BTF (Ubuntu 24.04's 1.25 stops at "Reached the
limit of per-CPU variables"; the workflow builds v1.30).

### The config

* **Built in, or a module.** The boot image's ramdisk holds only Android's
  first stage init, so whatever is needed to mount the partitions, and the
  on-board devices that need no firmware, is built in. A driver that loads
  firmware from `/vendor` when it probes is a module instead, which Android
  loads from `/vendor/lib/modules` once `/vendor` is mounted: built in, it
  probes long before that, and its firmware isn't there yet.

  | Modules | Why |
  |---|---|
  | `qcom_q6v5_pas` (with `qcom_q6v5`, `qcom_common`, `qcom_pil_info`) | ADSP, CDSP, SLPI and modem firmware |
  | `cfg80211`, `mac80211`, `ath10k_snoc`, `ath10k_core`, `ath`, `libarc4` | `regulatory.db`; ath10k's `firmware-5.bin` and `board.bin` |
  | `hci_uart` (with `btqca`) | The Bluetooth controller's firmware and NVM |
  | `venus-core`, `venus-dec`, `venus-enc` | The video codec's firmware |
  | `samsung-ef-dt860` | The image of the FPGA between the pogo pins and the I2C bus |
  | `qcom-camss` | No firmware: a module so that it registers its video nodes after Venus's, which Android's V4L2 codecs look for among `/dev/video0` to `9` |

  The GPU's driver is built in, for the boot display: it loads the GPU's
  firmware only when the GPU is first used.
* GKI builds binder and ashmem in Rust, which needs Kleaf's Rust toolchain;
  this config uses the C versions, so a plain `make` works anywhere.
* Off: module symbol versions, as this kernel only loads its own modules.
* On: `CONFIG_MODULE_SIG_FORCE`. The kernel refuses a module without a
  signature by the key made for its build, which `modules_install` adds. For a
  module of your own, build with `extra_config` set to
  `CONFIG_MODULE_SIG_FORCE=n`.
* On: dynamic debug, for the drivers' debug messages (see
  [Debugging](#debugging)).
* The kernel log is 2 MiB, so the early boot survives Android's first
  SELinux messages.
* The built-in command line, which comes before the bootloader's, has only
  `arm64.no32bit_el0` of GKI's: no 32-bit programs, as Android is built for
  64 bits alone.

## Boot

The SM-T860's bootloader is Qualcomm's ABL (LinuxLoader), as modified by
Samsung. What the port depends on, checked against CodeLinaro's ABL sources
(`QcomModulePkg/Library/BootLib`):

* **The boot image** is header version 1. The kernel is an uncompressed
  `Image` behind an `UNCOMPRESSED_IMG` header and its size, with the base
  DTBs appended (`Image-dtb`). The bootloader picks the DTB by SoC ID
  (SM8150, 339, or SM8150P, 361), accepting `qcom,board-id = <0 0>`.
* **The dtbo partition** must hold an overlay for the board, which the
  bootloader applies, or it refuses to boot. Samsung's overlays target
  labels the mainline DTB doesn't have, so this tree's `dtbo.img` holds one
  overlay that changes nothing and matches every board revision
  (`qcom,board-id = <8 0>`). Its libufdt only applies an overlay with
  `__fixups__` to a DTB with `__symbols__`, so the DTBs are built with `-@`.
* **vbmeta** must have verification disabled. With it on, the bootloader
  hands the kernel a legacy `dm=` verity table that only Android's 4.x
  kernels understand.
* **The command line**: the bootloader reads at most 511 bytes of the boot
  image header's `cmdline`, and ignores `extra_cmdline`, where `mkbootimg`
  puts the rest of a longer one. It then appends about 2000 characters of
  its own (serial number, boot device, verified boot state, ...), past the
  2047 an upstream arm64 kernel keeps, so `COMMAND_LINE_SIZE` is 4096 here.
* **Restart reasons** ("reboot recovery", "reboot bootloader") go in the
  PMIC's PON register (`mode-recovery`, `mode-bootloader` in the DT), but the
  bootloader acts on them only after a warm reset. Mainline restarts with
  PSCI `SYSTEM_RESET`, a cold one, unless `reboot=warm` is on the command
  line (the AOSP build passes it), which makes it use `SYSTEM_RESET2`.
* The kernel's runtime size must fit below where the bootloader loads the
  DTB (about 84 MiB on SM8150), and the boot image in the 64 MiB boot
  partition.

## Hardware notes

What the port found out about this tablet, beyond what Samsung's device
tree says. How each finding came about is in [bringup-notes](bringup-notes/README.md).

### Memory

Samsung's firmware uses another carve-out layout than the Qualcomm
reference board in `sm8150.dtsi`: a larger TZ region, the remote
processors' regions elsewhere, and Samsung's own regions (TIMA/RKP, modem
shared memory, its platform log, ramoops at `0xc1300000`, sec_debug). The
DT deletes the reference nodes that moved and adds the stock ones. rmtfs's
memory is at `0x9e400000`.

### PMICs and regulators

* **No PM8150B**: SPMI SID 2 doesn't answer, and the SM5705 charges.
* **RPMh doesn't answer reads** on SM8150 (as reported for SC8180X and
  SM7150): the RPMh regulator driver reads each regulator's state back at
  probe, and on this SoC the read never completes and keeps its TCS busy
  for good, after which every RPMh request waits forever. The RSC driver
  fails reads on these SoCs before sending them.
* **LDO17A** (touchscreen AVDD) steps 1.504 V + n * 8 mV, so it can't make
  the 3.3 V Samsung's DT asks for, and asking would fail the whole PM8150
  regulator device: the DT uses 3.304 V.
* **LDO11C** (the WCN3998's CH0) needs a fixed 3.312 V: with a range,
  neither Bluetooth nor Wi-Fi asks for a voltage, and RPMh gets no vote.
* PM8150 S4 (1.8 V) isn't exposed by RPMh; it is always on, a fixed
  regulator in the DT.
* **LDO14A** (1.8 V) is the panel's I/O supply and the touchscreen
  controller's VDD: on from the bootloader, and off only once both let it
  go, as on stock.
* GPIOs Linux doesn't own (`gpio-reserved-ranges`): PM8150 GPIOs 2, 5 and
  8, PM8150L GPIO 7, and the SoC's GPIOs 0-3 (the fingerprint sensor's
  secure SPI bus) and 126-129. The panel's error flag is PM8150 GPIO 1.

### Performance and power

* The CPUs vote for the memory's bandwidth with each frequency, but only
  while one of them is awake: the memory can go off once all of them sleep,
  in idle and in suspend.
* The two bandwidth monitors (BWMON), between the CPUs and the last level
  cache and between that cache and the memory, raise these votes when the
  traffic needs more. The bandwidths are stock's.
* Work queues that allow it run their work on a CPU that is awake, and RCU
  batches what can wait. To compare without:
  `workqueue.power_efficient=0 rcutree.enable_rcu_lazy=0` on the command line.
* `/sys/kernel/debug/qcom_stats` counts the SoC's sleeps: `aosd` and `cxsd`,
  and `ddr` for the memory. `trace-cmd`'s `qcom_bwmon_update` event shows
  the monitors at work.

### USB-C

The USB data lines go through the SM5705's MUIC (I2C 0x25 on `i2c4`,
interrupt on GPIO 122), which the stock kernel disconnects at shutdown:
without `extcon-sm5705`, USB never enumerates. As on stock, the driver
keeps the switch in manual mode, open while unplugged so that the MUIC can
detect the next port (BC1.2, with a rescan when it finds nothing), and
connects USB once it has, but not to a charger. Its power supply
(`sm5705-usb`) reports the port's type and the current BC1.2 lets it give.
On a computer's port, the driver keeps the tablet awake, as USB disconnects
for a suspend. `usb_1_hsphy` has Samsung's tuning, for the signal's way
through the switch.

The USB-C port's orientation, roles, power delivery and DisplayPort
alternate mode are the S2MM005's (I2C 0x33 on `i2c15`, interrupt on GPIO
123), which runs them in its own firmware; `s2mm005` follows it, with the
register interface of stock's driver (`drivers/ccic/s2mm005*.c`,
`ccic_alternate.c`):

* Roles as stock has them: attached as a source, the tablet is the USB
  host and turns VBUS on (the SM5705 charger's boost, 5.1 V, up to 1.5 A);
  as a sink, it is the device. After a role swap, the roles are the ones
  the chip reports. User space can swap roles with a USB PD partner
  (`/sys/class/typec/port0/data_role`, `power_role`) and fix one
  (`port_type`). The USB role goes through the MUIC's switch, a USB role
  switch here: as the host, it connects D+/D- at once. Whether VBUS is a
  charger's or the tablet's own comes from the power role, which a swap can
  change without the data role.
* The plug's orientation comes from the chip's CC line states, as stock
  reads it (the orientation GPIO reads the same both ways while the tablet
  is a source). It goes to the PTN36502 redriver (I2C 0x1a on `i2c10`, its
  1.8 V LDO on GPIO 97) and to the QMP USB 3 and DisplayPort PHY.
* DisplayPort: the chip discovers and enters the mode itself; the driver
  picks the pin assignment as stock does (D, B, F for a partner that
  prefers USB as well; else C, E, A, D, B, F), sets the redriver and the
  PHY once configured, and reports the hot plug to the display driver.
  The DisplayPort controller has four lanes; the QMP PHY tells it when the
  pin assignment routes two (D, alongside USB 3), so it trains only those.
  The sink's IRQ_HPD, in an Attention, reaches the display driver as
  another "connected", which it handles as an IRQ_HPD (the sink's
  requests, the link's status), as stock does. On a detach the redriver
  goes off at once, but the PHY keeps its mode until userspace has turned
  the display off, as the display engine drives it until then. The PHY's
  driver has the USB controller wait for that before it starts again, as
  stock does.
  The AUX switch (GPIO 66, enable, active low; GPIO 67, select) stays
  straight through and on: the redriver crosses AUX over itself.
* The display driver waits for the DisplayPort output's bridges, so the
  S2MM005 and PTN36502 drivers are built in.
* The PD contract as a sink: the driver reads the source's capabilities
  and the request the chip sent, and reports the contract's voltage and
  current in its power supply. Once for each capabilities message, it asks
  for the best fixed supply up to 9 V and 15 W, as stock's cable table
  allows, with 500 mA while the voltage changes; on a reject it keeps the
  contract it had.
* The sink capabilities, as stock rewrites them at boot: the chip's own,
  but for the last, with the third a variable supply of 5 to 9 V at 2 A.
* Moisture: the chip measures the connector while nothing is attached. Until
  it is dry, nothing is attached, as on stock, and `moisture_detected` in the
  driver's sysfs directory reads 1. A charger still charges, at 500 mA.
* Cables: the chip checks for a short from VBUS to CC or SBU. Only once it
  has, and found none, may a charger go to 9 V over D+/D-, as stock has it,
  and over a bad cable the driver asks a PD source for no more than 5 V. The
  `s2mm005-typec` supply's health tells. At 5 V, a charger on such a cable
  gives what BC1.2 found, as on stock.
* The power profiles of both ends are in the USB Power Delivery class
  (`/sys/class/typec/port0/usb_power_delivery`, `port0-partner/`), with the
  partner's PD revision and product type VDOs.
* DisplayPort's state is in `displayport/` in the driver's sysfs directory: the
  sink's status (`vdo`), the pin assignment and the hot plug signal, with a
  uevent for each change (`Documentation/ABI/testing/sysfs-driver-s2mm005`).
* An analog headphone adapter is an audio accessory partner. The tablet has no
  analog audio on the port, as stock.
* The power drawn from the port can be stopped, for the USB HAL: 0 in the
  `sm5705-usb` supply's `input_current_limit`, which any other limit from 100
  mA to 3 A lowers. It is back at shutdown.
* USB data can be turned off as charging goes on, for the USB HAL:
  `usb_data_enabled` in the sysfs directories of `s2mm005` (the SuperSpeed
  lines, DisplayPort too) and `sm5705-muic` (D+/D-).
* The redriver is reset at probe, with stock's tuning of the USB 3 lines
  (`nxp,usb-upstream-tuning`, `nxp,usb-downstream-tuning`).
* Not done: Samsung's own mode of its docks (SVID 0x04e8). It opens the way for
  messages of its DeX app to the dock's fan and firmware, which aren't known,
  and might disturb DisplayPort, which works without. Nor the tablet's source
  capabilities, which stock doesn't read from the chip. Stock also drives GPIO 135 high through a power role swap and while
  wet, to "keep the USB path"; what it switches isn't known.

### Display

* The panel is one Anapass ANA38401 DDI with two DSI inputs, each fed a
  1280x1600 half, in command mode with a tear effect (TE) signal on GPIO 8.
  DSI0 is the master; DSI1 runs from DSI0's PLL. Commands go over DSI0 only,
  so the links are bonded but not synced (no `qcom,sync-dual-dsi`).
* The DDI must come out of reset with the clock lane in LP-11, and needs
  the continuous HS clock once it signals TCON_RDY (GPIO 140); otherwise it
  raises its error flag after Display On, sends no TE and stays dark. The
  MSM DSI host starts the continuous clock at the first command where the
  DT sets `qcom,defer-continuous-clock`.
* The power sequence is the stock one: supplies, LP-11, reset for 70 ms,
  wait for TCON_RDY, init commands in HS, Display On once the first frame
  has gone out and at least 220 ms after reset. Global parameter writes
  are a short 0xb0 (offset) then a long 0xb2 (value), the packet types of
  Samsung's tables.
* **The handover from the bootloader.** The bootloader leaves the panel
  lit, refreshed from its splash framebuffer (0x9c400000) by the DPU's
  autorefresh, on both interfaces. simpledrm draws the console into that
  framebuffer until the MSM driver takes over. Then:
  * the display clock controller leaves the display engine's clock as the
    bootloader set it when it registers (parked on the crystal, the engine
    sends the panel garbage: white bars);
  * the DPU driver, before attaching its IOMMU address space, lets the
    framebuffer's last frame reach the panel, stops autorefresh on every
    interface (disconnecting the panel's TE first), and unstages the
    bootloader's pipes from every mixer;
  * the framebuffer is a direct region of the display's IOMMU
    (`iommu-addresses`), which the MSM driver maps one to one, as stock
    does, for a fetch that still comes later. It can only do so right after
    attaching its address space: an arm-smmu domain has no page tables
    before that;
  * the panel driver's first prepare goes from the bootloader's panel
    straight into the power sequence, supplies on, after Display Off: held
    in reset while lit, the panel shows white bars.
* **Brightness**: Samsung's 256 levels, as stock: the backlight device
  counts 0 (2 nits) to 255 (360 nits), and each level has the gamma and
  ELVSS of one of 65 smart dimming levels and an AOR of its own. Until
  Android sets a level, the panel takes 255.
* **Gamma**: Samsung's init commands carry a placeholder gamma. A second
  after the first power-on, the driver reads the panel's factory
  calibration (MTP) and computes each of the 65 levels' gamma with
  Samsung's smart dimming (`panel-samsung-amsa05rb06-dimming.c`, a rewrite
  with the same results, byte for byte).
* **High brightness mode** (HBM), as stock: levels 256 to 355, with 268 to
  355 in 8 steps from 378 to 500 nits (256 to 267 stay at 360). Each step
  has the lowest AOR, its own ELVSS, and a gamma interpolated between the
  360 nit gamma and the DDI's own for 500 nits (register D4, plus the
  calibration's offsets); the DDI's ELVSS setting for HBM (D8) replaces
  the normal one (D2) while in it. Android goes above 255 only in bright
  light (see the AOSP tree's `display/`).
* **Colour**: the DDI's colour engine (mDNIe) gets the stock calibration's
  sRGB mode at boot, or the one the `screen_mode` module parameter names.
  The panel device's `screen_mode` attribute switches it at run time
  (`srgb`, Samsung's `auto`, `natural`, `standard`, `dynamic`, `movie`,
  `natural_cool`, or `off`), for Android's colour modes. White is
  corrected for each panel, as stock: with one of nine corrections, from the
  white point measured in the factory, which is read with the calibration.
* **Current limit** (Samsung's ACL), as stock: with the last 32 frames'
  average above 60% of a white screen, the DDI dims the panel gradually, by
  up to 15%, or 8% in the high brightness mode.
* **Errors**: when the DDI raises its error flag while the panel is on, after
  a static discharge for one, the driver restarts the display, as stock does,
  at most three times a minute.
* **Sunlight boost**: with the panel device's `sunlight_boost` attribute
  at 1, the top of the normal range (where Android stays outside bright
  light) goes on to the high brightness mode's top, 500 nits, as a manual
  setting for the outdoors.
* simpledrm keeps DRM minor 0, so the MSM driver is `card1`.

### Touchscreen

The controller reports in portrait (1600x2560), the panel scans landscape
(2560x1600): `touchscreen-inverted-x` and `touchscreen-swapped-x-y` turn
one into the other. The controller follows the panel (`panel` in the DT,
the DRM panel follower), as Android keeps the input device open with the
screen off: with the panel on, it is started as stock starts it (a system
reset, tried three times with a power cycle between tries; the event queue
cleared; the touch types set; a forced calibration; the scan mode); with
the panel off, it is off, or, while it may wake the tablet
(`power/wakeup`), in its low power mode watching for Samsung's double tap,
and a single one if asked to (`double_tap`, `single_tap`)
(the low power operating mode, the wakeup gesture, and bit 5 of its gesture
library's mode). A double tap comes as a gesture event, reported as
`KEY_WAKEUP`. When the controller resets itself, reports an error or no longer
answers, the driver starts it again, as stock does; it powers it off at
shutdown. While the USB-C port has a charger (`power-supplies`), the
controller is in its charger mode, against the noise. Contacts that it takes
for a palm are reported as `MT_TOOL_PALM`, which Android cancels. When
the panel goes off and on while the controller scans, the driver starts the
controller again.

After most boots the controller sensed nothing, though it answered every
command, until the screen had been off and on. The panel's first power
cycle, as Android starts its display, doesn't bring it back, the next one
does, and nothing done to the controller alone. The panel driver now sends
the panel's setting for the touchscreen again once the panel is on, and keeps
the panel off at least 0.75 s. It must not read the setting back: a panel
that has been off for a while doesn't answer, and its left half then stays
frozen until the next power-on.

### Remote processors

* The ADSP, CDSP and SLPI firmware, and the GPU's zap shader, are signed
  for the device, on its firmware partition (`apnhlos`), in `image/`. The
  DT names them `qcom/sm8150/samsung/gts6lwifi/<file>`; the AOSP build
  mounts the partition and links `image/` there under `/vendor/firmware`.
* The modem's firmware is on its own partition (`modem`, also in
  `image/`), as `qcom/sm8150/samsung/gts6lwifi-modem/modem.mdt`. rmtfs
  serves the modem's file system (read-only, `-r`: the modem partitions
  are never written) and starts the modem; tqftpserv serves its
  configuration. The protection domain mapper and the QRTR name service
  are in the kernel, with QRTR's fix for announcements dropped while a
  node's HELLO is pending (without it, the modem restarted 40 s into some
  boots, never having learned of rmtfs).
* The ADSP, CDSP and SLPI start as soon as their loader, a module, is
  loaded, as their firmware is there by then.
* To look into a crash: set `/sys/class/remoteproc/remoteprocN/coredump` to
  `enabled` before it, and read the dump from `/sys/class/devcoredump`.

### Wi-Fi

* The WCN3998's WLAN firmware (`wlanmdsp.mbn`, `WLAN.HL.3.2.0.c3`) runs on
  the modem DSP, which gets it from tqftpserv. tqftpserv only looks next to
  the modem's own firmware, and Samsung's copy is on the stock vendor
  partition, so the AOSP build puts it in the modem's directory.
* ath10k needs `ath10k/WCN3990/hw1.0/firmware-5.bin` (linux-firmware) and
  the board's RF data: linux-firmware's `board-2.bin` has no entry for this
  board, so Samsung's `bdwlan.bin` is installed as `board.bin`.
* cfg80211 reads `regulatory.db` once, when it initializes: built in, it
  would do so before `/vendor` is mounted, with no 5 GHz channel open to an
  access point. So the Wi-Fi stack is modules.
* ath10k carries WCN3990-family fixes posted upstream (`FROMLIST:`): the PMF
  peer flag, no vdev down for a station vdev that isn't up, a vdev down
  after a failed connection attempt, no quiet mode, and the room for a
  protected management frame's MIC, with its CCMP header left to the
  firmware, as Qualcomm's driver has it. Also: a disconnect waits until the
  firmware has sent its deauthentication frame; the firmware may write to
  these frames; GCMP's longer MIC has its room; and a failed or unfinished
  recovery no longer keeps the next one, or the next start, from working.
* When the WLAN firmware asserts, it says where ("firmware asserted in
  `function`:`line`"), and then initializes itself again (Qualcomm calls it
  "rejuvenate"). ath10k then restarts, and Android connects again.
* **To be tested**: the WLAN firmware crashed (`PDM: service 'wlan_process'
  crash: ... cmnos_thread.c:4005`) when the station left one particular
  access point (Wi-Fi 6, a DFS channel, a hidden SSID, management frame
  protection required), but not a phone's hotspot (WPA2 or WPA3, 2.4 or 5
  GHz). ath10k restarted it; once, the restart didn't complete, and every
  WMI command failed until Wi-Fi was turned off and on. Leaving out the
  commands sent around a disconnect, one by one, didn't help. Waiting for
  the deauthentication frame before the key and the peer go should.
* While the tablet sleeps with Wi-Fi connected, the firmware answers ARP
  requests and IPv6 neighbour solicitations for its addresses, without
  waking it. **To be tested**: it also takes the access point's new group
  keys (not with management frame protection), if it says it can. With
  `ath10k_core`'s `debug_mask` at `0x2` (WMI), the log then has "wmi tlv
  gtk offload" lines at each suspend.
* **To be tested**: now and then, the firmware hands over the frame that
  woke the tablet without the end of its A-MSDU. ath10k restarted the
  firmware for that, and Android didn't learn that the connection was gone.
  Now only the frame is dropped ("dropping a partial amsdu"), and after a
  restart during a wakeup Wi-Fi connects again. Why the firmware does that
  isn't known.
* Also in sleep, and **to be tested**: the firmware sends a frame after 30
  idle seconds, so that the access point doesn't drop the tablet, and
  listens to every third DTIM beacon, at least once a second, as stock has
  it (unless it says that it chooses the interval itself).
* **To be tested**: the firmware looks for known networks by itself while
  nothing is connected (a scheduled scan, `WMI_SERVICE_NLO`), also while
  the tablet sleeps; it runs Android's packet filter
  (`WMI_SERVICE_BPF_OFFLOAD`), which reaches ath10k through Qualcomm's
  vendor command; and it counts the radio's time, which is in the survey
  (`iw dev wlan0 survey dump`). `wmi_services` in ath10k's debugfs
  directory says what the firmware has. An access point on another channel
  than the station's needs `WMI_SERVICE_ADAPTIVE_OCS`.
* **To be tested**: distances to access points with 802.11mc, through
  cfg80211's peer measurements (`WMI_SERVICE_RTT`). `iw phy` lists them
  under "PEER_MEASUREMENTS" if the firmware can.
* **To be tested**: Wi-Fi Aware's discovery and messages (NAN,
  `WMI_SERVICE_NAN`). The firmware does all of it; ath10k passes its messages
  on through Qualcomm's vendor command 171, which `iw phy` doesn't name.
* The factory's MAC address is in a file on stock's `efs` partition. The
  AOSP build gives it to ath10k (`ath10k_core`'s `mac_address` parameter)
  before it starts the modem. Without it, ath10k takes the firmware's, or a
  random one at each boot.
* ath10k's debug messages are built in, off until `ath10k_core`'s
  `debug_mask` is set (e.g. `0x300030` for boot, MAC, SNOC and QMI).

### Bluetooth

* The controller is on `uart13`. Its pins are set up as Samsung's: one
  state for the port open and closed, TX pulled up, RTS pulled down. The
  controller takes power-on and power-off commands as pulses on its RX
  line (our TX), so a pin state change around hci_qca's power-on pulse
  could read as another pulse.
* **To be tested**: Bluetooth wakes the tablet from suspend, through an
  interrupt on RX (GPIO 46), as on stock. Requesting it muxes the pin to GPIO
  behind pinctrl's back, after which the controller seemed not to answer:
  the serial driver now gives RX back to the UART. While the port is closed,
  only RX is on GPIO, pulled up.
* The controller answers a baudrate change with a vendor event, which
  hci_qca has to wait for and drop, as it does for WCN3990: otherwise it can
  be taken for the answer to the first piece of firmware ("QCA TLV response
  size mismatch").
* The firmware (`qca/crbtfw21.tlv`) and NVM (`qca/crnv21.bin`) are
  Samsung's, from the stock vendor partition, so hci_uart is a module.
* The controller has no address of its own: the AOSP build sets one at
  boot.

### Battery and charging

The SM5705 PMIC charges (at 0x49 on QUP SE4, with the MUIC at 0x25), with
its fuel gauge at an address of its own on another bus (0x71 on QUP SE11,
alert on GPIO 37). The battery is 7040 mAh, lithium-ion.

* The fuel gauge computes the state of charge from a model of the battery,
  which it keeps while the battery powers it. When it is missing (bit 4
  of register 0x10 clear), after the battery was disconnected or cut off by
  its protection, the driver loads Samsung's from the device tree. Voltage,
  open-circuit voltage and current come from registers 0x07, 0x06 and 0x08 (fixed point with 11 fractional
  bits), the state of charge from 0x05 (8.8 percent). The charge left is
  the state of charge of the design capacity. The charging state comes
  from the USB port's supply: charging while plugged in, as stock reports
  it, even on a PC's port that gives less than the tablet draws; full once
  charged full while plugged in, until unplugged or below 98%.
* The gauge's alert wakes the system when the battery falls to 3.0 V, as
  stock. Below -10 degrees, the battery then counts as empty, so that
  Android shuts down before the voltage collapses.
* The battery's temperature is a thermistor on the PMIC's ADC (stock's
  `temp_table_adc`). Against the battery's `operating-range-celsius`
  (stock's 0 and 50 degrees) and `alert-celsius` (15 and 41 degrees), it
  gives the battery's health.
* The gauge counts charge cycles in a way Samsung's driver configures and
  doesn't document, so the driver doesn't report a cycle count: the AOSP
  tree's health HAL counts them.
* The charger sets, for the port's type (from the MUIC), Samsung's input
  current limit (475 mA on a standard port, 1000 mA on a charging port,
  1800 mA on a wall charger) and fast charge current (475, 1000 and
  2100 mA), no more than the battery's
  `constant-charge-current-max-microamp`, with input voltage regulation
  (AICL at 4.5 V) on, as stock. It follows the battery's temperature as
  stock's battery driver does: no charging outside 0 to 50 degrees (the
  charge enable pin, GPIO 143, active low); 1200 mA below 15 degrees,
  to 4.15 V only below 5 degrees; 1800 mA to 4.15 V above 41 degrees;
  otherwise 2100 mA to 4.35 V, with stock's hysteresis. It checks every 30 seconds while plugged in, with an
  alarm that wakes the system from suspend for it.
* Once the current has fallen to stock's 300 mA, the charger goes on for
  stock's 45 minutes, then stops. It charges again once the battery is 70 mV below the float
  voltage (150 mV where the temperature limits it), as stock, which goes by
  the voltage and not by the 98% that its device tree also has.
* Fast charging: the MUIC runs Samsung's Adaptive Fast Charging and Quick
  Charge 2.0 handshakes with a wall charger that offers them (with the
  Type-C controller's default Rp, as stock), for 9 V at 1.65 A, and the
  S2MM005 asks a PD charger for up to 9 V and 15 W. The MUIC's power supply
  reports what the port offers: the AFC or QC contract, or the Type-C Rp
  current or PD contract when it is more. The charger takes, above 5.5 V,
  as much of an offer as Samsung's 15 W and 3 A allow, and from 12 W
  charges at 3 A (the battery's `constant-charge-current-max-microamp`);
  its VBUS overvoltage protection goes to its higher threshold, as stock.
* The charger is a thermal cooling device (`sm5705-charger`) with three
  levels: 9 W and 2.1 A of charge, 6 W and 1 A (Samsung's limits for the
  screen's or an app's heat), and 2.5 W and 500 mA.
* Userspace can hold the charging off while the port powers the system
  (`charge_behaviour` `inhibit-charge`), for a charge limit, and lower the
  float voltage (`constant_charge_voltage`), for an ageing battery.
* Not as stock: the driver doesn't do Samsung's running corrections of the
  gauge (for the temperature, a low voltage and the cell's age), or its
  charge timer (the charger's own runs), and doesn't handle a charging dock
  on the pogo pins (stock: 1500 mA).
* Still to do: an SM5705 MFD driver with its haptics.

### Speakers and microphones

Four speakers, two at each end, each with a Cirrus Logic CS35L41 amplifier
(0x40 to 0x43 on QUP SE1, at 1 MHz). Samsung names them FL, FR, RL and RR.

* They share one interrupt (GPIO 133) and one reset line (GPIO 148), and
  take audio over the secondary TDM interface (GPIO 126 to 129): 8 slots of
  32 bits at 48 kHz, a 12.288 MHz bit clock, the frame sync one bit before
  the slot (DSP_A). Each amplifier has one slot (FL 0, FR 1, RL 2, RR 3).
* The DSP sends 16-bit samples, a channel per amplifier, each at the start
  of a 32-bit slot. The SM8250 machine driver gives each codec its slot and
  the slots' width, which CS35L41 takes (it used to take the slot width
  from the sample width), and asks for 16-bit samples only. The bit clock
  runs while a stream is open. It takes any TDM port, and
  `qcom,sm8150-sndcard`.
* The audio DSP services (APR: q6core, q6afe, q6asm, q6adm) are the ADSP's,
  as on SDM845; their buffers use SMMU stream `0x1b21`.
* The sound card has six of the DSP's streams (front ends), in device
  order: MultiMedia1, the speakers' fast stream; MultiMedia2, the
  microphones; MultiMedia3, DisplayPort; MultiMedia4, the speakers' deep
  buffer stream; MultiMedia5, compressed playback to DisplayPort
  (`comprC0D4`); MultiMedia6, the speakers' multichannel stream. The DSP's
  router mixes the speakers' streams into the TDM port, as the audio HAL
  picks.
* Compressed playback: the DSP decodes MP3, FLAC, WMA, ALAC and APE, as
  mainline's q6asm-dai has it, for the audio HAL's offload of music to a
  display. Added here: a volume for each compressed stream
  (`MultiMediaN Playback Volume`, Q13, 0x2000 for none), which the DSP's
  default post-processing applies, as Android has no volume to apply to
  compressed data; the frames played (`pcm_io_frames`), from the DSP's
  session time; a pause while the stream drains, which lasts as long as
  the buffered music; the end of a drain with all of the data played
  already, which no write was left to send; and the gapless next track's
  stream, open before it plays, which now takes the volume and is closed
  with the stream.
* DisplayPort audio: the DSP's DISPLAY_PORT_RX port into the DisplayPort
  controller, as on other Qualcomm boards. The display driver reports a
  line out jack while the display it drives takes audio.
* The amplifiers run Cirrus's speaker protection on their DSPs, as on
  stock, with stock's firmware and tuning, which wm_adsp looks for under
  the amplifiers' subsystem ID:
  `cirrus/cs35l41-dsp1-spk-prot-samsung-gts6lwifi.*`. The AOSP tree's
  audio HAL writes each speaker's calibration (stock's, from the EFS
  partition) when a stream starts. Without the firmware, the amplifiers
  play the TDM slot directly, unprotected: keep the volume moderate.
* The amplifiers' brownout protection (VPBR: the volume goes down while
  their supply is below 2.687 V) has controls, which the audio HAL sets to
  stock's values.
* The two microphones are on a Cirrus Logic CS48L33 codec (SPI on QUP SE3),
  a CS48L32 with its own ID, which mainline's CS48L32 driver takes: its
  interrupt on GPIO 12, its reset on PM8150L's GPIO 2, its 1.2 V core supply
  switched by GPIO 60, its microphone supply and bias at stock's 2.0 V and
  1.8 V, the main microphone on IN1L and the sub microphone on IN1R, both
  differential. Its ASP1 sends them to the ADSP on Quinary MI2S's second
  data line (GPIOs 149 to 152), the SoC being the I2S master at 48 kHz; its
  SYSCLK (98.304 MHz) runs from its FLL, locked to the bit clock, which the
  SM8250 machine driver sets up.
* The CS48L33's DSP can listen for a hotword on its own, which the AOSP tree's
  sound trigger HAL sets up: its FLL then runs from the 32 kHz sleep clock,
  so that it goes on in suspend, and its interrupt wakes the tablet.

### Sensors

The accelerometer and gyroscope (ST LSM6DSO, on I3C), the magnetometer
(AKM AK0991x, on I2C) and the light sensor (Vishay VEML3328) are on the
SLPI's own buses, which its firmware drives: Qualcomm's sensor core,
configured by `/vendor/etc/sensors`. Linux reaches them through the SLPI's
sensor service, over QRTR. hexagonrpcd serves the SLPI its configuration
files over FastRPC (the `sdsp` channel), in the SLPI's sensor protection
domain, which the PD mapper lists for SM8150.

FastRPC tells a DSP where a buffer is as its IOVA with the session's SID in
bits 32 and up, which on other DSPs the path to the SMMU takes off again.
On SM8150 the SLPI's path doesn't, so the SLPI's buffers are mapped at the
address with the SID in it, as stock does; otherwise the sensor domain
crashes as soon as hexagonrpcd attaches.

Known issue: the sensor domain sometimes crashes on resume from suspend, in
the DSP's FastRPC code; remoteproc restarts the SLPI, init restarts
hexagonrpcd, and the AOSP tree's HAL streams again.

The two grip (SAR) sensors, ABOV A96T356, aren't on the SLPI but on I2C
buses of the main processor's, made of GPIOs. Each is an IIO device, by its
label `proximity-grip` or `proximity-wifi` (stock's `a96t3x6` and
`a96t3x6_wifi`), with two proximity channels. **To be tested**: at boot the
kernel's log should have, for one, "firmware model 0xcb, version 0x02" and
for the other "firmware model 0xcc, version 0x02", or a later version. Those
are the models of the firmware in stock's kernel for this tablet, and its
versions; stock updates older ones, which this driver doesn't. Then, in the
device's directory in `/sys/bus/iio/devices`, a channel's
`in_proximityN_raw` should rise past its
`events/in_proximityN_thresh_falling_value` with a hand on one of the
tablet's edges.

### Video codecs

SM8150's video encoder and decoder is a Venus with an IRIS1 wrapper. Its
firmware speaks HFI 4XX, and its registers are laid out as SDM845's, so it
takes the Venus driver's SDM845 (AR50) paths, with what stock's driver does
differently for IRIS1: the AHB to AXI bridge reset at each power on and off,
the watchdog and CPU interrupts unmasked, the CPU's clock gating and clock
configuration set back to their defaults once the clocks are on, and the
decoder and encoder on both pipes (the encoder on one for VP8, slices of a
set size in bytes, and constant bitrate up to 720p30). It has one video
codec core: stock's second codec power domain and clock (MVS1) are its
computer vision processor's.

Stock's resources, from its `sm8150-vidc.dtsi`: the core clock's rates
(240 to 533 MHz on MMCX), the SMMU stream (0x2300, mask 0x60), the content
protected regions, the maximum load (1920x1088 at 480 frames per second).
The firmware (PAS ID 9) is Samsung-signed, `venus.mdt` from the firmware
partition, loaded into stock's region; it names itself
`VIDEO.IR.1.2-00065`, which the driver now reads. The decoder returns the
format set for its CAPTURE queue before the stream's header is parsed, as
the V4L2 decoder interface allows (Android's V4L2 Codec2 decoder asks then).

The firmware answered every decoding session with "insufficient resources"
right after it started. Stock's driver declares to it, for each buffer
type, the firmware's own minimum as the buffers the host keeps, and the
decoded picture buffers at that minimum; the Venus driver declared 32 of
each. On IRIS1 it now declares them as stock does, which the firmware takes.

Venus doesn't see the CPU's caches. The bitstream's buffers come from the
client, as dma-bufs, whose caches vb2 leaves to whoever made them, at their
first use only; the driver syncs them each time they are queued and dequeued.

Android's players send a stream's parameter sets in a buffer of their own,
which the firmware takes for a picture. A flag tells it better for H.264. For
HEVC, the driver keeps the parameter sets, and sends them in front of the
next picture.

The encoder takes NV12, or P010 for HEVC Main 10, with rows of a multiple of
256 bytes. At a constant bitrate it works as stock's does then, with the
firmware's low latency mode and both of its stages on one core. A constant
quality is only for HEVC with nothing but key frames, which is all that the
firmware takes it for.

As stock's, the driver restarts the firmware when it doesn't answer a command,
when its watchdog bites, and when it is still busy at the time to suspend.
Whoever plays or records then gets an error, and can start again.

While devices still wait for a driver, the clock and power domain
controllers keep the bootloader's state (`sync_state() pending`), and the
interconnect providers keep every path at full bandwidth. The video and
camera clock controllers are built in, so that these settle once the
modules have loaded. The GPU's management unit never gets a driver of its own,
so the wait ends with a timeout (`CONFIG_FW_DEVLINK_SYNC_STATE_TIMEOUT`).

### Vibrator

A coin motor (an eccentric rotating mass), which PM8150L's LDO7 powers: on
or off, at 3.304 V, the regulator's nearest step to stock's 3.3 V.
`regulator-haptic` makes it a force feedback input device, which the AOSP
tree's vibrator HAL drives. Stock's device tree also describes a linear
motor on GCC's GP1 clock (`samsung,vibrator`), which this board doesn't
have.

### Cameras

| Camera | Sensor | CSI port | Control bus | MCLK | Reset | Analogue supply |
|---|---|---|---|---|---|---|
| Rear wide, 13 MP | S5K3M5 | CSIPHY0, 4 lanes, 691.2 MHz (binned: 393.6 MHz) | CCI0 bus 0, 0x2d | MCLK0, 19.2 MHz | GPIO 92 | GPIO 22, also the autofocus actuator's |
| Front, 8 MP | S5K4HA | CSIPHY1, 4 lanes, 396 MHz | CCI0 bus 1, 0x2d | MCLK2, 19.2 MHz | GPIO 82 | GPIO 29 |
| Rear ultra wide, 5 MP | S5K5E9 | CSIPHY2, 2 lanes, 448.8 MHz | CCI1 bus 0, 0x10 | MCLK1, 19.2 MHz | GPIO 21 | GPIO 16 |

The wiring is stock's. GPIO 54 turns on the I/O supply of all three
sensors, and the table's GPIOs each sensor's analogue supply. The CSI PHYs
take L3C (1.2 V) and L5A (0.88 V). All three sensors run from a
19.2 MHz MCLK, as in stock.

Relative to the panel, which is mounted in landscape, all three sensors are
upright. Stock's angles (90 degrees for the rear cameras, 270 for the front
one) are from portrait.

The camera subsystem (CAMSS) is Titan 175: SDM845's Titan 170 blocks (CSID
gen2, VFE 170), with a second lite CSID and IFE, and a CSIPHY v1.1, whose
lane settings differ from SDM845's in one value, and whose settle count is
stock's for all link rates. Its clocks run at the
camera clock controller's low SVS levels (from stock's device tree). That
is enough for raw capture (the IFEs' RDI paths), which is all libcamera's
software ISP needs: the AOSP tree has stock's tuning for it (`camera/`).
The IFEs' own image pipeline, and the offline ISP (IPE and BPS), have no
mainline driver.

The S5K3M5 has mainline's driver, whose PLL settings were for 24 MHz: they
are now stock's, and so is the order of its power-up. With these the sensor
runs on the tablet, but CAMSS gets no frame from it. Since then the settle
count, the sensor's D-PHY timing and the binned mode's link rate have
changed, which is not tested yet. To see what arrives, log CAMSS's debug
messages (`echo 'module qcom_camss +p' > /proc/dynamic_debug/control`): when
a camera stops, they have the number of packets received, their errors, and
the last packet with an unexpected virtual channel or data type. The S5K4HA
and S5K5E9 share a register map, and `s5k4ha.c`: the S5K4HA's initial
settings are Samsung's setfile from the GPL MediaTek camera sources
(revision 37); its PLL and MIPI settings, and all of the S5K5E9's, are the
ones this tablet's camera modules use at 19.2 MHz.

The rear wide camera's autofocus actuator is a Dongwoon DW9808 (CCI1 bus 1,
0x0c), which mainline's DW9768 driver runs, with stock's settings. Stock's
kernel configuration names the chip, and its device tree gives the address as
0x18, in 8 bits like the sensors'. It is a subdevice of its own (`dw9768`),
linked to the sensor's: its `focus_absolute` control sets the lens position,
from 0 (at rest) to 1023, and it powers down 1 s after its last user closes
it. The AOSP tree's libcamera focuses with it.

Each camera module has an EEPROM with its factory calibration, which the AT24
driver exposes read-only, to root, in `/sys/bus/nvmem/devices/`: `cam-rear`
(0x58 on CCI1 bus 1; it needs GPIOs 22 and 54 for its supplies), `cam-uw`
(0x50 on the same bus) and `cam-front` (0x51 on the I2C bus of QUPv3 SE9).
Nothing uses them yet. Stock's camera data (`com.samsung.sensormodule.*.bin`)
describes what is in them, in little endian. One tablet's EEPROMs have the
lens positions and the shading where it says, but not the white balance,
whose place here is a guess from the contents. Shading is 4095 at its brightest:

| Calibration | Rear wide | Rear ultra wide | Front |
|---|---|---|---|
| Size read by stock | 0x1e00 | 0xb00 | 0xa00 |
| Lens positions, far and near (171 and 259 on that tablet) | 0x104, 0x110 | - | - |
| White balance, probably: two sets of three 16-bit values | 0x220 | 0x110 | 0x110 |
| Lens shading, 17x13 (R, Gr, Gb, B) | 0x30c, 0x4c6, 0x680, 0x83a | 0x20c, 0x3c6, 0x580, 0x73a | 0x20c, 0x3c6, 0x580, 0x73a |
| Phase detection | 0xb00 | - | - |

There is no flash LED: the tablet has none. The PM8150L and the SM5705 can
both drive one, but nothing in stock's device tree uses either for a camera
(there is no `qcom,camera-flash` node), and reviews of the tablet note the
missing flash. The PM8150L's `pm8150l_flash` node stays disabled, so that
userspace isn't offered a torch that can't light.

## Debugging

* **Debug messages**: dynamic debug is built in, e.g. for the USB-C
  controller and the touchscreen:

  ```bash
  echo 'file s2mm005.c +p; file fts1ba90a.c +p' > /proc/dynamic_debug/control
  ```

* **Boot diagnostics**: build with the workflow's `diagnostics` option. The
  kernel then copies its log into Samsung's RAM log buffer (`sec_log=` on
  the command line), and writes it to the `debug` partition at every
  orderly restart or power-off, in the slot for off-mode charging logs,
  6 MiB in (the bootloader overwrites the main slot at every boot). It
  also leaves a status word in the PMIC's RTC alarm (which devices have a
  driver, whether a probe was stuck; `STATUS_*` in
  `drivers/misc/gts6lwifi-diag.c`), which the bootloader prints at the next
  boot (`[SAPA] ALARM=` in TWRP's `/proc/last_kmsg`). For a boot that
  never restarts, add these to the command line (the AOSP build's
  `BOARD_KERNEL_CMDLINE`), to save the log every 15 s and restart into
  recovery 60 s into the boot:

  ```
  gts6lwifi_diag.save_every=15 gts6lwifi_diag.reboot_after=60
  ```

  Then, in TWRP:

  ```bash
  dd if=/dev/block/by-name/debug of=/sdcard/mainline-klog.bin bs=1048576 skip=6 count=2
  ```

  The log is plain text after a 16-byte header.
* **Kernel log over USB**: with `extra_config` set to
  `CONFIG_USB_G_SERIAL=y CONFIG_U_SERIAL_CONSOLE=y` and
  `console=ttyGS0,115200` on the command line, the tablet is a USB serial
  port ("Gadget Serial", 0525:a4a7) with the kernel console, buffered from
  the start of the boot until the host opens it (`/dev/ttyACM0` on Linux).
  adb doesn't work in such a build.
* **Kernel log on the screen**: `console=tty0` shows the log on the splash
  from early in the boot (simpledrm's first probe, before the I2C devices
  probe), then on the MSM driver's framebuffer once it takes over, until
  Android's display starts. With `extra_config` set to
  `CONFIG_DRM_MSM=n CONFIG_SM_DISPCC_8250=n`, nothing replaces the splash.
* **Panics**: until the MSM driver takes over, a panic (an oops included)
  draws the last kernel messages on the screen, which fbcon can't then,
  and the tablet restarts 10 s later. pstore doesn't keep its log over
  the restart: film the screen while booting a kernel that might crash.
* **GPU hangs**: the GPU state at a hang is in
  `/sys/class/devcoredump/devcd*/data`.
* **Serial**: `ttyMSM0` on GPIO 85/86, 115200n8.
* If the bootloader rejects the image, its screen says which step failed:
  no matching DTB, no DTBO applied, or the verified boot check.

## Updating to a newer stable release

The base is a history-less import of a commit of the Android Common Kernel
that has a whole stable release: the branch's head may be in the middle of
merging the next one, so take a commit after "Merge 7.3.x into
android18-7.3-lts" and before the first merge of 7.3.(x+1). Make a new import
commit from its tree, and move the port onto it.

```bash
git fetch --depth=1 https://android.googlesource.com/kernel/common <the commit's full ID>
```

```bash
old=$(git rev-list --max-parents=0 HEAD)
new=$(git commit-tree 'FETCH_HEAD^{tree}' -m "Import Android Common Kernel android18-7.3-lts ($(git rev-parse --short FETCH_HEAD))")
git rebase --onto "$new" "$old"
```

A patch that the new base has already is left out. Compare the configuration
before and after, as GKI's own changes too, and note that the rebase gives
every commit a new ID, which [bringup-notes](bringup-notes/README.md) quotes.

The workflow picks up the new `CLANG_VERSION` by itself.
