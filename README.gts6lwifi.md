# Android Common Kernel (android-mainline) for the Galaxy Tab S6 Wi-Fi

This is the Android Common Kernel's `android-mainline` branch (Linux 7.3)
ported to the Samsung Galaxy Tab S6 Wi-Fi, SM-T860 (`gts6lwifi`,
Snapdragon 855 / SM8150). Samsung's 4.14 kernel in
[linux-samsung-gts6lwifi](https://github.com/SputnikRocket/linux-samsung-gts6lwifi)
served as the hardware reference.

Its userspace is AOSP (Android 17) with mainline graphics, from
[AOSP-android_device_samsung_gts6lwifi](https://github.com/SputnikRocket/AOSP-android_device_samsung_gts6lwifi):
that tree builds the boot image around this kernel and installs its
modules. Everything Android needs for this hardware is on the vendor
partition, so a generic system image (GSI) can run on it too.

## Status

The tablet boots Android 17 (AOSP).

| Block | State |
|---|---|
| CPU, RPMh, clocks, pinctrl, interconnects, SMMU, PMICs (PM8150, PM8150L) | Works |
| UFS (system, vendor, data), microSD | Works |
| USB | USB 2.0 device mode works (adb, MTP). New from CI run 100, to be tested: USB-C with the S2MM005 Type-C and PD controller, USB 3, host mode (OTG, with VBUS from the charger) and DisplayPort out; see [USB](#usb). X12: USB-C works as a sink in both orientations, with USB 3 both ways, on a PC, a wall charger and a PD charger (no PD contract yet). DisplayPort out shows a picture with the plug one way only: the controller's state for the other way was misread, so the redriver and the PHY were set for the wrong one; from CI run 107 the orientation comes from the CC lines' states, as stock reads it. Also from CI run 107, the MUIC reports the current the port may supply (USB Battery Charging 1.2), so Android no longer calls a wall charger slow. DisplayPort uses two lanes (USB 3 on the other two); a display whose native mode needs four still gets one of its smaller modes |
| Display: AMSA05RB06 AMOLED, 2560x1600, dual DSI, command mode | Works, with brightness on Samsung's 256 levels (X7: smooth over the whole range) and Samsung's smart dimming. The high brightness mode (to 500 nits in bright light), new, still has to be tested on the tablet. White bars at every boot and on the off-mode charger (X5 to X9), between the bootloader's image and the first console text (X6's video): the panel driver's first power-on held the bootloader's panel in reset, still lit, for over a second. From CI run 86 it goes from the bootloader's panel straight into the power sequence, without powering it off. The off-mode charger's screen worked on some boots, and froze on the bars on others (X9); see [Display](#display). The console's text after them was slightly blue (X8, X9): the panel's nominal gamma, until Android sets the brightness. X10 traced the bars to the DPU's IOMMU taking over the bootloader's still running refresh: from CI run 94 the refresh is stopped first, with simpledrm's last frame on the panel, to be tested. X11: the off-mode charger's screen froze in 2 of 3 tries, now also with the diagnostics kernel, as a hard hang (it doesn't power off when unplugged) that saves no log: CI run 106 (diagnostics) has a USB serial console to capture it. The bars' cause, found after X11: the display clock controller's driver, as it registered, parked the display engine's clock on the 19.2 MHz crystal while the bootloader's display still refreshed the panel, which then filled with what the starved engine sent. From CI run 105 that clock is left as the bootloader set it, to be tested. X12: the bars are gone on every boot, and the charging screen no longer freezes (0 of 4). But about 70 ms after the bootloader's refresh stops, the display engine fetched its whole last frame once more through the new IOMMU domain: SMMU faults, and rainbow stripes on some boots. From CI run 107 the bootloader's planes are unstaged from every mixer, and the panel's tearing signal disconnected, before the IOMMU attaches |
| GPU: Adreno 640 | Works (upstream Mesa's freedreno and turnip in userspace), with read faults (source CCU) and hangs in some apps (X5 to X8, also with UBWC off and with the UI on Vulkan). The UBWC settings for the GPU and the display (highest bank bit 15, UBWC 3.0) and the memory interconnect's bus widths match stock's. The GPU voted for no DDR bandwidth (the A640's GMU has no bandwidth table): from CI run 84 each operating point votes the DDR rate stock's does at that clock (X9's samples, 5 s apart, all found the vote at 0, as the GPU drops it whenever it idles; meanwhile the interconnects run at full bandwidth, see [Video codecs](#video-codecs)). X9: fewer faults (about one every 8 s), one glitchy app. Its clocks and speed bins are stock's (585 MHz at most on this tablet). Media codecs need the DMA-BUF system heap (CI run 83) |
| Video encoder and decoder: Venus (IRIS1) | SM8150 support in the Venus driver from CI run 84, with stock's clock rates, pipes and limits. It never probed in X9, as the video clock controller wasn't built: built in from CI run 86. In X10 it probed, but the decoders couldn't start (Venus refused an early format query the V4L2 decoder interface allows): answered from CI run 92, to be tested; see [Video codecs](#video-codecs). X11: every decoder session failed with Venus "session error 1009" (insufficient resources) as it was set up. The firmware says why in debug messages, which can be switched on at run time from CI run 105. X12: the camera subsystem's nodes took /dev/video0 and 1, which Android's V4L2 codec service expects to be Venus's, so the hardware codecs went unused. From CI run 107 CAMSS is a module, which Android loads after Venus's |
| Touchscreen: STM FTS1BA90A | Works, 10 fingers. Right after boot it often sensed nothing (X4 to X10; in X9 after every boot, in X10 four boots of five) until the screen had gone off and on; from CI run 92 the driver starts the controller again when the panel restarted under it unnoticed, to be tested. From CI run 86 the controller is calibrated each time it starts, as stock's driver does at probe. From CI run 88 it follows the panel, off with it, and wakes the tablet on a double tap, as stock's does; see [Touchscreen](#touchscreen). X11: still dead after every boot but those after the charging screen; a restart of the controller with the panel on (the input device inhibited and back) didn't revive it, screen off and on did. CI run 105 logs the driver's state, with a temporary `diag` parameter to find which step revives it. X12: none of the `diag` steps (normal mode command, low power mode and back, scanning off and on, calibration, restart) revived it, and the driver's log is the same on good and dead boots. CI run 107 adds a `poll` step, which reads the event FIFO with the IRQ off, to tell a silent controller from a lost IRQ |
| Power and volume keys, cover hall sensor | Work |
| ADSP, CDSP, SLPI, modem | Start; see [Remote processors](#remote-processors). The modem's restart 40 s after some boots is fixed from CI run 77 (see [Modem restarts](#modem-restarts)) |
| Wi-Fi: WCN3998 (ath10k) | Station, hotspot on 2.4 and 5 GHz, Wi-Fi Direct work. The WLAN firmware crashed on some disconnects from a WPA3 5 GHz access point; the fixes (see [Wi-Fi](#wi-fi)) still have to be tested on the tablet. X11: the hotspot's stop no longer crashes it, but leaving a WPA3 access point (5 GHz, a DFS channel) as a station still does, 9 ms after the protected deauthentication is queued. X12: no crash on a phone's hotspot (WPA2 and WPA3, 2.4 GHz and 5 GHz). Every crash was on one access point (Wi-Fi 6, a DFS channel, a hidden SSID, management frame protection required), and once the restart after it didn't complete, with every WMI command failing until Wi-Fi was switched off and on |
| Bluetooth: WCN3998 (hci_qca) | Works (A2DP tested). The fix for Bluetooth at boot (from CI run 67) still has to be tested on the tablet |
| Debug UART | `uart2` (GPIO 85/86) as `ttyMSM0`, 115200n8 |
| Battery: SM5705 fuel gauge and charger | The gauge works: level, voltage, current, charging state (X5), the port's type (X6), and the charge left (X7). The charger driver (CI run 83) sets stock's input limits by port type, and the battery charged on a PC and on a wall charger (X8), at the bootloader's 500 mA. From CI run 84 it also sets stock's charge current by port type (2.1 A on a wall charger) and follows the battery's temperature as stock does; see [Battery and charging](#battery-and-charging) |
| Speakers: four CS35L41 amplifiers | All four play, with stock's speaker protection (X6, from CI run 79's 32-bit slots), and stock's brownout protection from run 82; see [Speakers](#speakers). X12: still strained from volume step 13 with bass-heavy music (no rattle), with the -3 dB limiter at the top steps; the audio HAL now caps the bass lower at steps 13 to 15 |
| Sensors: accelerometer, gyroscope, magnetometer, light | On the SLPI, which hexagonrpcd attaches to without a crash (X6). X7: the light sensor and the magnetometer reached Android; the accelerometer and gyroscope didn't, as the SLPI couldn't read the platform type from hexagonrpcd's tree (an AOSP tree fix); see [Sensors](#sensors) |
| Cameras: S5K3M5, S5K5E9, S5K4HA | New from CI run 102, to be tested: SM8150's camera subsystem (CAMSS), its I2C controllers (CCI) and the three sensors, for raw capture. Android's camera HAL (libcamera's, with its software ISP and stock's tuning) is still to come in the AOSP tree. No autofocus or flash yet; see [Cameras](#cameras). X12: all three sensors probe (the front S5K4HA and the ultra wide S5K5E9 read their IDs), with the camera subsystem's 27 subdevices, and their supplies off while idle. No camera HAL yet |
| Vibrator | Works (`regulator-haptic`); see [Vibrator](#vibrator) |
| Microphones: two, on a CS48L33 codec | New, still to be tested on the tablet: mainline's CS48L32 driver, which now takes the CS48L33, on Quinary MI2S; see [Speakers](#speakers) |
| S Pen (Wacom W90xx), grip sensors, pogo keyboard | Not yet: no mainline drivers |

## What is in the tree

The first commit imports the Android Common Kernel without history: the
tree of `https://android.googlesource.com/kernel/common` `android-mainline`
at commit `1836b19cdc0a` (7.3.0). The commits on top of it are the port:

| Where | What |
|---|---|
| `arch/arm64/boot/dts/qcom/sm8150-samsung-gts6lwifi.dts` | The board, from Samsung's device tree; `sm8150p-samsung-gts6lwifi.dts` for the board revisions with an SM8150P (SoC ID 361) |
| `arch/arm64/boot/dts/qcom/sm8150-samsung-gts6lwifi-dtbo.dtso` | The overlay for the dtbo partition, which the bootloader requires (see [Boot](#boot)) |
| `arch/arm64/configs/gts6lwifi.config` | The config, on top of `gki_defconfig` |
| `drivers/gpu/drm/panel/panel-samsung-amsa05rb06-*` | The panel driver, and Samsung's smart dimming |
| `drivers/input/touchscreen/fts1ba90a.c` | The touchscreen driver |
| `drivers/extcon/extcon-sm5705.c` | The SM5705's MUIC, which connects USB's data lines, and passes the USB role on |
| `drivers/usb/typec/s2mm005.c` | The S2MM005 USB Type-C and PD controller |
| `drivers/power/supply/sm5705_fuel_gauge.c`, `sm5705_charger.c` | The SM5705's fuel gauge and charger, whose boost powers the USB port for OTG |
| `drivers/power/supply/power_supply_core.c` | The battery's charging past its alert temperatures, from the device tree |
| `drivers/media/platform/qcom/venus/` | SM8150's video encoder and decoder (IRIS1) |
| `drivers/media/platform/qcom/camss/` | SM8150's camera subsystem (Titan 175) |
| `drivers/media/i2c/s5k4ha.c` | The front camera's S5K4HA and the ultra wide camera's S5K5E9 |
| `arch/arm64/boot/dts/qcom/sm8150.dtsi`, `sound/soc/qcom/sm8250.c` | SM8150's audio DSP services (APR); TDM speakers on the SM8250 machine driver, which now also takes SM8150, and Quinary MI2S capture with a CS48L32-family codec's clocks |
| `sound/soc/codecs/cs48l32.c`, `include/sound/cs48l32.h` | The CS48L33, and the microphone supply and bias voltages |
| `drivers/gpu/drm/msm/` | The DSI host defers its continuous clock where the DT asks (`qcom,defer-continuous-clock`); the DPU turns off autorefresh on every interface of a bonded command mode panel, not only the master's |
| `drivers/soc/qcom/rpmh*.c`, `drivers/regulator/qcom-rpmh-regulator.c` | No RPMh reads on SM8150, where they hang (see [PMICs](#pmics-and-regulators)) |
| `drivers/soc/qcom/socinfo.c`, `include/dt-bindings/arm/qcom,ids.h` | SoC ID 361, SM8150P |
| `arch/arm64/include/uapi/asm/setup.h` | `COMMAND_LINE_SIZE` 4096 (see [Boot](#boot)) |
| `drivers/misc/gts6lwifi-diag.c` | Boot diagnostics, for diagnostic builds only (see [Debugging](#debugging)) |
| `drivers/net/wireless/ath/ath10k/` | WCN3990-family fixes posted to linux-wireless (`FROMLIST:`), and temporary switches to find what crashes the WLAN firmware on a disconnect |
| `drivers/usb/gadget/` | For the USB serial console of diagnostic builds |
| `Documentation/devicetree/bindings/` | Bindings for the panel, touchscreen, MUIC, fuel gauge, charger, S2MM005, SM8150's Venus, CAMSS and CCI, the S5K4HA and S5K5E9, the battery's alert-temperature charging, the board's compatible, the DSI property and the SM8150 sound card |
| `.github/` | The CI build |

The new drivers, bindings and device trees pass `checkpatch.pl --strict`,
`dt_binding_check` and `dtbs_check`.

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
  probes long before that, and its firmware isn't there yet. The modules
  for this hardware:

  | Modules | Firmware they load |
  |---|---|
  | `qcom_q6v5_pas` (with `qcom_q6v5`, `qcom_common`, `qcom_pil_info`) | ADSP, CDSP, SLPI and modem |
  | `cfg80211`, `mac80211`, `ath10k_snoc`, `ath10k_core`, `ath`, `libarc4` | `regulatory.db`; ath10k's `firmware-5.bin` and `board.bin` |
  | `hci_uart` (with `btqca`) | The Bluetooth controller's firmware and NVM |

  The GPU's driver is built in, for the boot display: it loads the GPU's
  firmware only when the GPU is first used.
* GKI builds binder and ashmem in Rust, which needs Kleaf's Rust toolchain;
  this config uses the C versions, so a plain `make` works anywhere.
* Off: lockdep (which `gki_defconfig` turns on, and which slows every lock
  down) and module symbol versions (this kernel only loads its own modules).
* The kernel log is 2 MiB, so the early boot survives Android's first
  SELinux messages.
* `CONFIG_CMDLINE_FROM_BOOTLOADER`: GKI's built-in command line (with
  `arm64.no32bit_el0`) is ignored, as the bootloader always passes one.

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
  2047 an upstream arm64 kernel keeps: cut there, the rest of
  `androidboot.*` was lost and a fragment went to init as an argument. So
  `COMMAND_LINE_SIZE` is 4096 here.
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
tree says.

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
  SM7150): since 7.3 the RPMh regulator driver reads each regulator's state
  back at probe, and on this SoC the read never completes and keeps its
  TCS busy for good, after which every RPMh request waits forever. It hung
  the regulators, and with them storage, USB and the display. The RSC
  driver now fails reads on these SoCs before sending them.
* **LDO17A** (touchscreen AVDD) can't make the 3.3 V Samsung's DT asks for
  (it steps 1.504 V + n * 8 mV): 3.3 V failed the whole PM8150 regulator
  device. The DT uses 3.304 V.
* **LDO11C** (the WCN3998's CH0) needs a fixed 3.312 V: with a range,
  neither Bluetooth nor Wi-Fi asks for a voltage, and RPMh got no vote.
* PM8150 S4 (1.8 V) isn't exposed by RPMh; it is always on, a fixed
  regulator in the DT.
* **LDO14A** (1.8 V) is the panel's I/O supply and the touchscreen
  controller's digital supply. It was always on, so that the splash stayed
  up without the display drivers; from CI run 84 it is on from the
  bootloader only, as on stock, and goes off when both are off. The splash
  framebuffer holds it while used, and the panel driver from its probe.
  Android keeps the touchscreen open with the screen off, so in practice
  it stays on until shutdown.
* GPIOs Linux doesn't own (`gpio-reserved-ranges`): PM8150 GPIOs 2, 5 and
  8, PM8150L GPIO 7, and the SoC's GPIOs 0-3 (the fingerprint sensor's
  secure SPI bus) and 126-129. The panel's error flag is PM8150 GPIO 1.

### USB

The USB data lines go through the SM5705's MUIC (I2C 0x25 on `i2c4`,
interrupt on GPIO 122), which the stock kernel disconnects at shutdown:
without `extcon-sm5705`, which connects them, USB never enumerates. As on
stock, the driver keeps the switch in manual mode, open while unplugged so
that the MUIC can detect the next port (BC1.2), and connects USB once it
has (see [Battery and charging](#battery-and-charging)).

The USB-C port's orientation, roles, power delivery and DisplayPort
alternate mode are the S2MM005's (I2C 0x33 on `i2c15`, interrupt on GPIO
123), which runs them in its own firmware; `s2mm005` follows it, with the
register interface of stock's driver (`drivers/ccic/s2mm005*.c`,
`ccic_alternate.c`). New from CI run 100, to be tested:

* Roles as stock has them: attached as a source, the tablet is the USB
  host and turns VBUS on (the SM5705 charger's boost, 5.1 V, up to 1.5 A,
  stock's settings); as a sink, it is the device. After a role swap, the
  roles are the ones the chip reports. User space can swap roles
  (`/sys/class/typec/port0/data_role`, `power_role`) and fix one
  (`port_type`), as stock's driver can. The USB role goes through the
  MUIC's switch, a USB role switch here: as the host, it connects D+/D-
  at once, and doesn't report the tablet's own VBUS as a charger. A hub
  that powers the tablet and makes it the host shows as a charger only
  through the S2MM005's power supply (`s2mm005-typec`).
* The plug's orientation comes from GPIO 38, high for CC1 (stock reads it
  the same way, `secdp,cc-dir-inv`). It goes to the PTN36502 redriver
  (I2C 0x1a on `i2c10`, its 1.8 V LDO on GPIO 97), which passes it, and
  the lines' mode, on to the QMP USB 3 and DisplayPort PHY. USB 3 is on
  again (the port was USB 2.0 only before). Mainline's PTN36502 driver
  leaves bits 7:6 of the mode register clear, where stock sets 0x40 as
  the host and 0x80 as the device (and flips the orientation bit for USB
  3 as the device); to be checked on the tablet.
* DisplayPort: the chip discovers and enters the mode itself; the driver
  picks the pin assignment as stock does (D, B, F for a partner that
  prefers USB as well; else C, E, A, D, B, F), sets the redriver and the
  PHY once configured, and reports the hot plug to the display driver.
  The DisplayPort controller drives two lanes, as on the SM8150
  reference boards. The AUX switch (GPIO 66, enable, active low; GPIO 67,
  select) stays straight through and on, as stock's with the redriver,
  which crosses AUX over for a reversed plug itself.
* The display driver waits for the DisplayPort output's bridges, so the
  S2MM005 and PTN36502 drivers are built in. If either fails to probe,
  the display driver doesn't bind either: then the console stays on
  simpledrm, and adb (a device, the USB controller's default role) still
  works.
* Not done: the chip's moisture detection, Samsung's accessories (VR,
  DeX), the analog audio accessory mode, and the sink capabilities stock
  rewrites at boot (5 to 9 V at 2 A; the chip's own are used).

### Display

* The panel is one Anapass ANA38401 DDI with two DSI inputs, each fed a
  1280x1600 half, in command mode with a tear effect (TE) signal on GPIO 8.
  DSI0 is the master; DSI1 runs from DSI0's PLL. Commands go over DSI0 only,
  so the links are bonded but not synced (no `qcom,sync-dual-dsi`).
* The DDI must come out of reset with the clock lane in LP-11, and needs
  the continuous HS clock once it signals TCON_RDY (GPIO 140); otherwise it
  raises its error flag after Display On, sends no TE and stays dark. The
  MSM DSI host switched the clock lane to HS at power on, so it now waits
  for the first command where the DT sets `qcom,defer-continuous-clock`.
* The bootloader leaves autorefresh on for both interfaces, and the DPU
  driver turned it off for the master only: the slave kept sending frames
  of its own, and the panel went dark for good.
* The power sequence is the stock one: supplies, LP-11, reset for 70 ms,
  wait for TCON_RDY, init commands in HS, Display On once the first frame
  has gone out, and at least 220 ms after reset. Display On at enable,
  before any frame, showed what the panel's memory held, as white bars
  (X6's boots and charging screen). Global parameter writes are a short
  0xb0 (offset) then a long 0xb2 (value), the packet types of Samsung's
  tables.
* The white bars at boot: held in reset while still lit, the panel shows
  white bars, and powered off without having taken Display Off, it stays
  lit. The driver held the bootloader's panel in reset from its probe (X7),
  and from CI run 83 sent it Display Off and Sleep In at its first
  prepare, then held it in reset and powered it off for a second: the bars
  stayed up for that second (X8, X9), so the panel hadn't taken the
  commands. From CI run 86 the first prepare goes from the bootloader's
  panel straight into the power sequence, with its supplies on: Display
  Off and 100 ms (a screen off's, and stock's off command), then the
  sequence's 70 ms reset, after which the panel is dark until Display On.
  If the bootloader's panel isn't running (TCON_RDY low) or flags an error
  (ERR_FG, PM8150 GPIO 1), the driver logs "Bootloader's panel: TCON_RDY
  ..., ERR_FG ...". The bars stayed (X10, every boot), and the charging
  screen's log showed why: the bootloader's autorefresh keeps the DPU
  fetching the splash framebuffer (0x9c400000), which simpledrm draws the
  console into, and when the DPU driver attaches its IOMMU address space
  (1.37 s) those fetches fault ("Unhandled context fault ...
  iova=0x9c43c000 ... cbfrsynra=0x800"): the panel is sent garbage until
  the first commit, half a second later. From CI run 94 the DPU driver,
  before attaching its address space, lets the framebuffer's last frame
  (simpledrm's, the console on black) reach the panel, stops the
  autorefresh, and lets the transfer end ("stopped the bootloader's
  autorefresh"): the panel, in command mode, holds that frame until the
  driver drives it.
* The boot's brightness: from CI run 94 the panel takes level 255 (360
  nits, the brightest gamma short of the high brightness mode) at its first
  power-on, until Android sets the user's; before, stock's default, 125.
* The off-mode charger's screen showed bars, then the kernel's text and
  black (X7, X8: no images for the charger), and from X9, with them, AOSP's
  battery, full at about 90 %, on some boots; on others, in X8 and X9, it
  froze on the bars. That boot's log is lost at the restart into Android;
  a diagnostics build (see [Debugging](#debugging)) saves it at the
  restart.
* Gamma: Samsung's init commands carry a placeholder gamma, which leaves
  the dark greys black. One second after the first power-on, the driver
  reads the panel's factory calibration (MTP) and computes each of
  Samsung's 65 brightness levels' gamma with Samsung's smart dimming
  (`panel-samsung-amsa05rb06-dimming.c`: rewritten, with the same results
  byte for byte).
* Brightness: Samsung's 256 levels, as stock: the backlight device counts
  0 (2 nits) to 255 (360 nits), and each level has the gamma and ELVSS of
  one of the 65 and an AOR of its own, the values Samsung's interpolation
  computes for this panel (checked against its code and the stock device
  tree's level table). Up to kernel run 81 it counted tenths of a nit, with
  steps stock doesn't have.
* High brightness mode (HBM), as stock: levels 256 to 355, with 268 to 355
  in 8 steps from 378 to 500 nits (256 to 267 stay at 360, as on stock).
  Each step has the lowest AOR, its own ELVSS, and a gamma interpolated
  between the 360 nit gamma and the DDI's own for 500 nits (register D4,
  plus the calibration's offsets), and the DDI's ELVSS setting for HBM
  (D8) replaces the normal one (D2) while in it. Android goes above 255
  only in bright light (see the AOSP tree's `display/`). Samsung's driver
  reads the lower 8 bits of D4's V255 as a signed number; this one reads all
  9 bits, which gives the same gamma as long as bit 7 is clear (checked
  against a transcription of Samsung's code).
* Colour: the DDI's colour engine (mDNIe) gets the stock calibration's sRGB
  mode; the `screen_mode` parameter picks another of Samsung's. ACL (off, as
  Samsung's driver has it until its framework turns it on) and Samsung's
  per-panel white point correction aren't implemented.
* The bootloader's splash is a `simple-framebuffer` (simpledrm) until the
  MSM driver takes over. simpledrm keeps DRM minor 0, so the MSM driver is
  `card1`.

### Touchscreen

The controller reports in portrait (1600x2560), the panel scans landscape
(2560x1600): `touchscreen-inverted-x` and `touchscreen-swapped-x-y` turn
one into the other. The controller is powered only while the input device
is open (Android keeps it open with the screen off), and started each time
it is opened as stock starts it: a system reset (tried three times, with a
power cycle between tries), the event queue cleared, the touch types set,
then, from CI run 86, a forced calibration, and the scan mode. When the
controller resets itself or reports an error, the driver powers it off
and starts it again, as stock does; it also powers it off at shutdown.

From X4 to X9, right after boot, the controller often raised no interrupt
at all, though it acknowledged every command, until the screen had gone
off and on: the panel powered off and on while the controller scanned.
Restarting the controller alone (`inhibited` 1 then 0) didn't help. Which
boots failed changed with how the panel driver handled the bootloader's
panel (X7, X8: cold boots fine, most restarts not), and in X9, where its
first power-on cut LDO14A, the controller's digital supply, for a second,
every boot failed. Stock's driver force-calibrates the controller at probe
(`fts_init()`), with the bootloader's panel on, which stock's display
driver keeps as it is. This driver did too until X6's round, and then
dropped it, reading stock's wrongly; here, though, the panel driver
initializes the panel again after the touchscreen's probe, which may make
a probe-time calibration stale, and the panel's power cycle seems to make
the controller calibrate itself. From CI run 86 the driver calibrates each
time the controller starts, waiting for it up to stock's 10 s, and the
panel driver no longer powers the panel off at its first power-on. That
didn't end it either (X10: four boots of five). X10 showed the controller
working in its low power mode on those boots (a double tap woke the
tablet) and sensing again once the screen had gone off and on, as before.
The panel's off and on each queue an update of the controller, and one
run of the work may handle both: it then sees the panel on, as it was,
and leaves the controller scanning, though the panel restarted under it.
From CI run 92 the driver notes when the panel goes off, and starts the
controller again when an update finds the panel on again with the
controller still scanning (logged as "panel restarted: starting again").

Double tap to wake (from CI run 88): the touchscreen follows the panel
(`panel` in the DT, the DRM panel follower), as Android keeps the input
device open with the screen off. With the panel off, the controller is
off too, or, while it may wake the tablet (`power/wakeup`, there from
`wakeup-source`), in its low power mode watching for a double tap, as
stock's driver has it with Samsung's "double tap to wake" on: the low
power operating mode (`0x31 0x01`), the wakeup gesture (`0x39 0x02`), and
bit 5 of the mode its gesture library ("sponge") reads, at its offset 0.
A double tap comes as a gesture event (EID 2, Samsung's feature, type 1,
ID 1), which the driver reports as `KEY_WAKEUP`; the I2C core arms its
interrupt to wake a suspended tablet. With the panel on, the controller
goes back to its normal mode, or starts, after the panel's power-on. The
AOSP tree's power HAL sets `power/wakeup` from Android's "Tap to wake".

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
  are in the kernel.
* The ADSP, CDSP and SLPI start as soon as their loader, a module, is
  loaded, as their firmware is there by then.

### Wi-Fi

* The WCN3998's WLAN firmware (`wlanmdsp.mbn`, `WLAN.HL.3.2.0.c3`) runs on
  the modem DSP, which gets it from tqftpserv. tqftpserv only looks next to
  the modem's own firmware, and Samsung's copy is on the stock vendor
  partition, so the AOSP build puts it in the modem's directory.
* ath10k needs `ath10k/WCN3990/hw1.0/firmware-5.bin` (linux-firmware) and
  the board's RF data: linux-firmware's `board-2.bin` has no entry for this
  board, so Samsung's `bdwlan.bin` is installed as `board.bin`.
* cfg80211 reads `regulatory.db` when it initializes, once: built in, it
  did so at 0.4 s, before `/vendor` was mounted, and Wi-Fi stayed in the
  world domain, with no 5 GHz channel open to an access point. That is why
  the Wi-Fi stack is modules.
* **Known issue**: the WLAN firmware crashed on 2 of 5 disconnects from
  the same 5 GHz access point in X8, and again in X9, 20 to 40 ms after the
  deauthentication went out, as a firmware scan ended (`chan info: invalid
  frequency 0`, which also ends scans that cause no trouble), with
  `PDM: service 'wlan_process' crash: ... cmnos_thread.c:4005`. ath10k
  restarts it. That network is WPA3 (SAE), so management frame protection
  (PMF) is in use and the deauthentication is a protected frame, which
  ath10k has the firmware encrypt. But ath10k never told the firmware that
  the peer uses PMF: it sets the PMF peer flag only when the firmware file
  advertises `mfp`, and the WCN3990 files don't. Samsung's driver (qcacld)
  sets the flag for every PMF peer. Four WCN3990 fixes posted to
  linux-wireless are applied as `FROMLIST:` commits: the PMF peer flag, no
  vdev down for a station vdev that isn't up, a vdev down after a failed
  connection attempt, and no quiet mode (a known firmware crash, sent when
  thermal throttling changes). They didn't end it: in X10 the firmware
  crashed on 9 of 10 disconnects from that access point, each time about
  10 ms after ath10k gave it the protected deauthentication, and three
  times on stopping a WPA3 hotspot, which deauthenticates its stations with
  protected frames too; none of the `skip_*` switches below helped. So the
  trigger is the protected frame. Qualcomm's driver (qcacld-3.0, its
  `wma_tx_packet()`) sends such a frame to a PMF peer with its CCMP header
  and MIC zeroed, "firmware shall fill this"; mac80211 writes the header
  itself (`IEEE80211_KEY_FLAG_GENERATE_IV_MGMT`), and ath10k added the MIC's
  room only after mapping the frame for the firmware, eight bytes short.
  From CI run 92 the room is added, zeroed, before the mapping, and on
  WCN3990 the header mac80211 wrote is zeroed for the firmware, as
  Qualcomm's driver has it. Whether that ends the crash is to be tested.
  `ath10k_core`'s parameters (in `/sys/module/ath10k_core/parameters/`),
  all temporary: `skip_flush_peer`, `skip_flush_htt`, `skip_disassoc_txbf`
  and `skip_ps_setup` each skip one of the commands sent around a
  disconnect; `mgmt_host_iv` sends mac80211's CCMP header again, and
  `no_peer_pmf` stops setting the PMF peer flag, to compare.
* A 5 GHz hotspot needs Android to set the access point's country, through
  a vendor Wi-Fi HAL this device doesn't have; 2.4 GHz works.

### Bluetooth

* The controller is on `uart13`. Its pins are set up as Samsung's: one
  state for the port open and closed, TX pulled up, RTS pulled down. The
  controller takes power-on and power-off commands as pulses on its RX
  line (our TX), so a pin state change around hci_qca's power-on pulse
  could read as another pulse. With TX, RTS and CTS handed to the GPIO
  block while the port was closed, the modem's WLAN firmware also mostly
  failed to start.
* No wakeup interrupt on RX (GPIO 46): requesting it muxes the pin to GPIO
  behind pinctrl's back, and the UART only gets RX back when its pin state
  is applied again, which at boot it wasn't before hci_qca's first commands
  (no byte received, the controller apparently dead until a later rebind).
  So Bluetooth can't wake the tablet from suspend.
* The firmware (`qca/crbtfw21.tlv`) and NVM (`qca/crnv21.bin`) are
  Samsung's, from the stock vendor partition, so hci_uart is a module.
* The controller has no address of its own: the AOSP build sets one at
  boot.

### Battery and charging

The SM5705 PMIC charges (at 0x49 on QUP SE4, with the MUIC at 0x25), with
its fuel gauge at an address of its own on another bus (0x71 on QUP SE11,
alert on GPIO 37). The battery is 7040 mAh, lithium-ion.

* The fuel gauge computes the state of charge from a model of the battery,
  which it keeps while the battery powers it: stock loads it, from the
  `battery_params` of its device tree. `sm5705_fuel_gauge` only reads,
  so the state of charge it reports is the model's that stock loaded; with
  none (bit 4 of register 0x10 clear), it is unknown. Voltage, open-circuit
  voltage and current come from registers 0x07, 0x06 and 0x08 (fixed point
  with 11 fractional bits), the state of charge from 0x05 (8.8 percent).
  The charge left (`charge_counter`, which Android's BatteryManager
  reports) is the state of charge of the design capacity: the gauge
  doesn't measure the capacity itself.
  The charging state comes from the USB
  port's supply (the MUIC's, `power-supplies`): charging while plugged in,
  as stock reports it, even on a PC's port that gives less than the tablet
  draws; full once charged full while plugged in, until unplugged or below
  stock's 98% recharge level.
* The MUIC reports the port's type from its charger type register (0x17),
  as stock does: a PC's port, whose data contact detection times out, is a
  standard port too. Unplugged, the driver opens the switch, so that the
  MUIC detects the next port; plugged in, it connects the USB lines once
  the port is detected, but not to a charger, as on stock. When nothing is
  detected within a second, it has the MUIC detect the port again (BCD
  rescan, bit 4 of register 0x16), as stock does, and connects USB a second
  later all the same. Stock sets register 0x16 to 0x26 on boards with a
  Type-C port (reset value 0x24), and so does the driver. In X4 (switch
  always connected) and X5 (automatic mode while unplugged), the port's
  type was found at boot but stayed unknown after every replug; each
  attach's result is now logged (`sm5705-muic ... attached: type ...`).
* The battery's temperature is a thermistor on the PMIC's ADC (stock's
  `temp_table_adc`), not the fuel gauge's. Against the battery's
  `operating-range-celsius` (stock's 0 and 50 degrees, outside which it
  stops charging) and `alert-celsius` (15 and 41 degrees, past which it
  charges slower), it gives the battery's health: cold, cool, good, warm
  or overheated (Android takes cool and warm for good). Plugged in outside
  the operating range, the battery is not charging.
* The gauge counts charge cycles in register 0x0a, in a way Samsung's driver
  configures and doesn't document, so the driver doesn't report a cycle
  count: Android's health HAL for the tablet counts them (see the AOSP
  device tree).
* The charger (`sm5705_charger`, from CI run 83) sets the input current
  limit (register 0x0d, 100 mA plus 25 mA steps) for the port's type, which
  it takes from the MUIC, its supply: Samsung's 475 mA on a standard port,
  1000 mA on a charging port and 1800 mA on a wall charger. Without it, the
  limit stayed at its default, and with the screen on the battery lost
  charge on a wall charger and on a PC (X7). It turns on the input voltage
  regulation (AICL at 4.5 V, register 0x15), as stock does. In X8 the
  battery charged on both, at the bootloader's fast charge current, 500 mA
  (100 mA after one boot), whatever the port. In X9 it charged at 0.9 to
  1.27 A on a wall charger; the PC's port, a charging port (0x02) in X8,
  read as a standard one (0x04) in X9, with no driver change, so at 475 mA
  the battery lost charge with the screen on, as with stock's limit.
* From CI run 84 the charger sets Samsung's fast charge current for the
  port's type too (register 0x10, 100 mA plus 50 mA steps): 475 mA on a
  standard port, 1000 mA on a charging port and 2100 mA on a wall charger,
  no more than the battery's `constant-charge-current-max-microamp`. With
  the battery's thermistor (the same ADC channel as the fuel gauge's) and
  its limits, it follows the battery's temperature as stock's battery
  driver does, with stock's values in the battery node: no charging
  outside 0 to 50 degrees (the charge enable pin, GPIO 143, active low);
  1200 mA below 15 degrees; 1800 mA to 4.15 V above 41 degrees; otherwise
  2100 mA to 4.35 V (register 0x12). It changes back once the temperature
  is back past the limit by stock's margins: 5 degrees, 2 for the 41
  degree limit (so off above 50, back at 45; warm above 41, back at 39;
  cool below 15, back at 20; off below 0, back at 5). Stock also lowers
  the voltage to 4.15 V below 5 degrees, for which the battery binding
  has no property. It checks every 30 seconds while plugged in (stock's
  interval while charging), with an alarm that wakes the system from
  suspend for it, as charger-manager does, and logs each change
  (`sm5705-charger ... battery warm (41.5 C): charging slower`). The
  battery binding takes the alert temperatures' charge currents and
  voltages, which the power supply core had fields for (from drivers'
  battery data only).
* Still to do: an SM5705 MFD driver with its flash LEDs (the camera's
  flash) and haptics; loading the battery model when it is missing.

### Speakers

Four speakers, two at each end, each with a Cirrus Logic CS35L41 amplifier
(0x40 to 0x43 on QUP SE1, at 1 MHz). Samsung names them FL, FR, RL and RR.

* They share one interrupt (GPIO 133) and one reset line (GPIO 148), and
  take audio over the secondary TDM interface (GPIO 126 to 129, reserved on
  Qualcomm's reference board but not here): 8 slots of 32 bits at 48 kHz,
  a 12.288 MHz bit clock, the frame sync one bit before the slot (DSP_A).
  Stock gives each amplifier one slot (FL 0, FR 1, RL 2, RR 3) and the
  stream four channels.
* The DSP sends 16-bit samples, a channel per amplifier in the order the
  link lists them, each at the start of a 32-bit slot (q6routing only mixes
  16 and 24-bit samples). Stock tells its amplifiers the slots are 32 bits
  wide (`cirrus,fixed-width`). Mainline's CS35L41 driver took the slot width
  from the sample width, so each amplifier read 16-bit slots: FL its own
  sample, RL FR's, and FR and RR the padding, silence. That was X4's and
  X5's two silent speakers. The SM8250 machine driver now gives each codec
  its slot and the slots' width (`snd_soc_dai_set_tdm_slot()`), which
  CS35L41 now takes, and asks for 16-bit samples only (the format mask was
  only added to, so the link stayed at its lowest format by chance). It
  takes any TDM port, and now also `qcom,sm8150-sndcard`.
* The audio DSP services (APR: q6core, q6afe, q6asm, q6adm) are the
  ADSP's, as on SDM845; their buffers use SMMU stream `0x1b21`.
* Stock leaves the amplifiers' boost converter at its defaults, which are
  mainline's values for a 1.0 uH inductor and less than 20 uF.
* Stock runs Cirrus's speaker protection on the amplifiers' DSPs ("DSP1
  Firmware: Protection", `PCM Source: DSP`), and so does Android here: its
  audio HAL preloads the DSPs ("DSP1 Preload Switch"), routes the speakers
  through them, and writes each speaker's calibration (stock's, from the EFS
  partition) to the firmware's `CAL_*` coefficients each time a stream
  starts. Those are volatile: they can only be written while the DSP runs.
  The firmware and tuning are stock's (`cs35l41-dsp1-spk-prot.wmfw` and
  `.bin`, one tuning for all four), which wm_adsp looks for under the
  amplifiers' subsystem ID: `cirrus/cs35l41-dsp1-spk-prot-samsung-gts6lwifi.*`.
  Without them, the amplifiers play the TDM slot directly (`PCM Source:
  ASP`), unprotected: keep the volume moderate.
* Stock also turns on the amplifiers' brownout protection (VPBR: the volume
  goes down while their supply is below 2.687 V), from its mixer paths.
  Mainline's driver had no controls for it; it now has stock's ("VPBR
  Enable", "VPBR Threshold 1", ...), from CI run 82, and the audio HAL sets
  stock's values.
* Stereo follows the screen's rotation, as on stock: the audio HAL maps
  left and right onto the four channels from the rotation Android gives it.
* The two microphones are on a Cirrus Logic CS48L33 codec (SPI on QUP SE3,
  with a DSP of its own), a CS48L32 with its own ID, which Samsung's driver
  drives as a CS48L32: mainline's CS48L32 driver now takes it. As on stock:
  its interrupt on GPIO 12, its reset on PM8150L's GPIO 2, its 1.2 V core
  supply switched by GPIO 60, its microphone supply and bias at 2.0 V and
  1.8 V (new optional properties; the chip's defaults are 2.5 V and
  2.2 V), the main microphone on IN1L (MICBIAS1A) and the sub microphone
  on IN1R (MICBIAS1B), both differential. Its ASP1 sends them to the ADSP
  on Quinary MI2S's second data line (GPIOs 149 to 152), the SoC being the
  I2S master at 48 kHz. Its SYSCLK (98.304 MHz) runs from its FLL, locked to
  the I2S bit clock: the SM8250 machine driver now sets that up, and runs
  the bit clock from the first stream on the interface to the last one's
  end. The ADSP's MultiMedia2 stream records it. Its DSP's firmware (stock's
  voice control) isn't needed for recording.

### Sensors

The accelerometer and gyroscope (ST LSM6DSO, on I3C), the magnetometer
(AKM AK0991x, on I2C) and the light sensor (Vishay VEML3328) are on the
SLPI's own buses, which its firmware drives: Qualcomm's sensor core,
configured by `/vendor/etc/sensors`. Linux can only reach them through
the SLPI's sensor service, over QRTR, as libssc and hexagonrpcd do for
postmarketOS: hexagonrpcd serves the SLPI its configuration files over
FastRPC (the `sdsp` channel, already in `sm8150.dtsi`), and a sensors HAL
would subscribe to the sensors through the service. The sensors run in the
SLPI's sensor protection domain (stock's `sscrpcd sensorspd`), which the PD
mapper now lists for SM8150, as for SDM845 and SM8250; the AOSP tree runs
hexagonrpcd, and its sensors HAL is a QMI client of the sensor service
(400). The grip (SAR) sensors, ABOV A96T3x6, are on bit-banged I2C buses
of the main processor.

Up to X5, the sensor PD crashed (`EX:sensor_process:0x1:frpck_0_0`) as
soon as hexagonrpcd attached, and the SLPI restarted. Each crash came
right after an SMMU fault for the SLPI's first context bank:
`Unhandled context fault: fsr=0x402, iova=0x1fffff000, cbfrsynra=0x5a1`.
FastRPC tells a DSP where a buffer is as its IOVA with the session's SID
in bits 32 and up, which on other DSPs the path to the SMMU takes off the
address again. On SM8150 the SLPI's path doesn't (a hardware bug, stock's
`adsprpc` says), so the SMMU looked up 0x1fffff000 where the buffer was
mapped at 0xfffff000, and the DSP's first read of the attach request
failed. Stock maps the SLPI's buffers at the address with the SID in it
(at 0x180000000 and up for SID 1). `misc: fastrpc:` does the same on
SM8150's SDSP: those sessions get their IOVAs from the window that starts
at the SID, and the SID isn't added to them again. On X6 (CI run 80)
hexagonrpcd attached and served the SLPI its files, with no fault.

From X8, the sensor PD crashes on some resumes from suspend
(`EX:sensor_process:0x1:frpc_dsp:0x6e` or `0x70`, three times in X9's
boot 5), in the DSP's FastRPC code; remoteproc restarts the SLPI, init
restarts hexagonrpcd, and the AOSP tree's HAL streams again once the
sensors are back. The crash itself is still to be looked into.

### Video codecs

SM8150's video encoder and decoder is a Venus with an IRIS1 wrapper,
which mainline's Venus driver knew of but had no platform for. Its
firmware speaks HFI 4XX, and its registers are laid out as SDM845's, so
it takes the driver's SDM845 (AR50) paths, with what stock's driver does
differently for IRIS1: the AHB to AXI bridge reset at each power on and
off (the controller's bus and core clocks and the codec core's bus, from
CI run 85), the watchdog and CPU interrupts unmasked, the CPU's clock
gating and clock configuration set back to their defaults once the
clocks are on, and the decoder on both of its pipes (the work route,
which the driver now also packs for HFI 4XX). It has one video codec
core: stock's second codec power domain and clock (MVS1) are its
computer vision processor's. The encoder also runs on both pipes, as
stock's does, except for VP8, slices of a set size in bytes and constant
bitrate up to 720p30 (from CI run 88).

Stock's resources, from its `sm8150-vidc.dtsi` and SM8150 v2 overrides:
the core clock's rates (240, 338, 365, 444 and 533 MHz, at low SVS, SVS,
SVS L1, nominal and turbo on MMCX, as its clock driver allows them), the
SMMU stream (0x2300, mask 0x60), the content protected regions, the
maximum load (1920x1088 at 480 frames per second). Stock computes the
memory bandwidth at run time, up to 6.5 GB/s: the driver takes SDM845's
tables, which stay within it. The firmware (PAS ID 9) is Samsung-signed,
`venus.mdt` from the firmware partition, loaded into stock's region
(`venus_mem`); the driver is a module, which the AOSP tree loads once
`/vendor` is mounted. In X9 it never probed: the video clock controller,
one of its suppliers, had no driver (`CONFIG_SM_VIDEOCC_8150` was off in
the config fragment). It is built in from CI run 86.

In X10 it probed, but no decoder started: Android's V4L2 Codec2 decoder
sets up the decoded frames' queue (CAPTURE) before the stream's header,
with one buffer at the smallest size, and reads its format back, which
Venus refused (`-EINVAL`) until the header was parsed, for a client
waiting for the source change event. The V4L2 decoder interface says
those calls succeed then, with values that aren't the stream's yet: from
CI run 92 Venus returns the format set. ("error reading F/W version" at
probe is the driver not parsing this firmware's version string, which
only matters for features newer firmware versions gate.)

While devices still wait for a driver, the clock and power domain
controllers keep the bootloader's state (`sync_state() pending`), and the
interconnect providers keep every path at full bandwidth: DDR runs at its
highest rate throughout, whatever the GPU and the other users vote. Up
to CI run 101 the camera clock controller had no driver, so this lasted
until shutdown. It is built in from CI run 102: once the video codec's
module has loaded, if nothing else waits, the paths follow their users'
votes. To be tested: the display and GPU at those votes.

### Vibrator

A coin motor (an eccentric rotating mass), which PM8150L's LDO7 powers:
on or off, at 3.3 V on stock (`msm_vibrator`, its regulator's
`motor-vdd_type`), 3.304 V here, the regulator's nearest step.
`regulator-haptic` makes it a force feedback input device, which the AOSP
tree's vibrator HAL drives (amplitude, which the motor can't do, as
length). Stock's device tree also describes a linear
motor on GCC's GP1 clock (`samsung,vibrator`), which this board doesn't
have: its driver (`CONFIG_SS_VIBRATOR`) isn't built.

### Cameras

| Camera | Sensor | CSI port | Control bus | MCLK | Reset | Analogue supply |
|---|---|---|---|---|---|---|
| Rear wide, 13 MP | S5K3M5 | CSIPHY0, 4 lanes, 602.5 MHz | CCI0 bus 0, 0x2d | MCLK0, 24 MHz | GPIO 92 | GPIO 22, also the autofocus actuator's |
| Front, 8 MP | S5K4HA | CSIPHY1, 4 lanes, 396 MHz | CCI0 bus 1, 0x2d | MCLK2, 19.2 MHz | GPIO 82 | GPIO 29 |
| Rear ultra wide, 5 MP | S5K5E9 | CSIPHY2, 2 lanes, 448.8 MHz | CCI1 bus 0, 0x10 | MCLK1, 19.2 MHz | GPIO 21 | GPIO 16 |

The wiring is stock's. GPIO 54 turns on the I/O supply of all three
sensors, and the table's GPIOs each sensor's analogue supply (LDOs). The
CSI PHYs take L3C (1.2 V, stock's `mipi-csi-vdd`) and L5A (0.88 V, which
stock leaves to the display's PHYs). Stock runs all three sensors from a
19.2 MHz MCLK: its camera modules' settings override the 24 MHz its
device tree lists for the rear two. Mainline's S5K3M5 driver only has
settings for 24 MHz, so the rear wide camera's MCLK runs at 24 MHz.

The camera subsystem (CAMSS) is Titan 175: SDM845's Titan 170 blocks (CSID
gen2, VFE 170), with a second lite CSID and IFE, and a CSIPHY v1.1, whose
lane settings differ from SDM845's in one value. CAMSS on SM8150 is new
in this tree. Its clocks run at the camera clock controller's low SVS
levels (from stock's device tree): the clock controller holds the MMCX
rail at low SVS, and CAMSS votes nothing higher. That is enough for raw
capture (the IFEs' RDI paths), which is all libcamera's software ISP
needs: the AOSP tree has stock's tuning for it (`camera/`), and is still
to get libcamera's camera HAL. The IFEs' own image pipeline, and the
offline ISP (IPE and BPS), have no mainline driver.

The S5K3M5 has mainline's driver. The S5K4HA and S5K5E9 share a register
map, and `s5k4ha.c`: the S5K4HA's initial settings are Samsung's setfile
from the GPL MediaTek camera sources (`s5k4hayx_mipi_raw`, revision 37),
which run it from 26 MHz; its PLL and MIPI settings, and all the S5K5E9's,
are the ones this tablet's camera modules use at 19.2 MHz.

Not yet:

* The rear autofocus actuator (CCI1 bus 1, 0x18): its chip is unknown, so
  the rear wide camera stays at the lens's rest position.
* The camera modules' EEPROMs, with each module's calibration.
* The flash LED, on the SM5705 (see [Battery and charging](#battery-and-charging)).

### Modem restarts

At some boots the modem restarted 40 s after it started, before it asked
the Android side for any file: `fatal error without message`, its
watchdog. Its first start then registered only two QRTR services, and the
kernel logged `failed to announce new service` as it came up. The cause
was QRTR's: since the core sends our HELLO to a node itself, it drops every
other packet to the node until that HELLO is out, and when the modem's
HELLO came first, the name service's announcements of the local services
(rmtfs among them) were dropped, so the modem never learned of rmtfs.
Upstream fixed it (`net: qrtr: announce local services again once our
HELLO is sent`, and the name service carrying on after a failed send),
backported here from CI run 77: on X4's three boots, one of them a restart
with the cable in as before, the modem came up once each time and Wi-Fi
with it. `failed to announce new service` can still show, now harmlessly.
The SLPI's restarts showed the same message.

To look further, if the modem still restarts:

* the modem's memory at the crash: set
  `/sys/class/remoteproc/remoteprocN/coredump` (the modem's) to `enabled`
  before it, and read the dump from `/sys/class/devcoredump`;
* ath10k's debug messages, built in, off until `ath10k_core`'s
  `debug_mask` is set (e.g. `0x300020` for QMI, SNOC and boot).

## Debugging

* **Boot diagnostics**: build with the workflow's `diagnostics` option. The
  kernel then copies its log into Samsung's RAM log buffer (`sec_log=` on
  the command line), and writes it to the `debug` partition at every
  orderly restart or power-off: memory didn't survive restarts in testing,
  and the bootloader overwrites the main log slot at every boot, so it goes
  to the slot for off-mode charging logs, 6 MiB in. It also leaves a
  status word in the PMIC's RTC alarm (which devices have a driver, whether
  a probe was stuck; `STATUS_*` in `drivers/misc/gts6lwifi-diag.c`), which
  the bootloader prints at the next boot (`[SAPA] ALARM=` in TWRP's
  `/proc/last_kmsg`). For a boot that never restarts, add these to the
  command line (the AOSP build's `BOARD_KERNEL_CMDLINE`), to save the log
  every 15 s and restart into recovery 60 s into the boot:

  ```
  gts6lwifi_diag.save_every=15 gts6lwifi_diag.reboot_after=60
  ```

  Then, in TWRP:

  ```bash
  dd if=/dev/block/by-name/debug of=/sdcard/mainline-klog.bin bs=1048576 skip=6 count=2
  ```

  The log is plain text after a 16-byte header.
* **Kernel log on the screen**: `console=tty0` (in the AOSP command line)
  shows the log on the splash until the MSM driver takes over; the splash
  depends on no PMIC regulator, so a boot that stalls before storage or the
  display shows its log there. With `extra_config` set to
  `CONFIG_DRM_MSM=n CONFIG_SM_DISPCC_8250=n`, nothing replaces the splash.
* **Kernel log over USB**: with `extra_config` set to
  `CONFIG_USB_G_SERIAL=y CONFIG_U_SERIAL_CONSOLE=y` and
  `console=ttyGS0,115200` on the command line, the tablet is a USB serial
  port ("Gadget Serial", 0525:a4a7) with the kernel console from the start
  of the boot, buffered until the host opens it (`/dev/ttyACM0` on Linux).
  adb doesn't work in such a build.
* **Serial**: `ttyMSM0` on GPIO 85/86, 115200n8.
* If the bootloader rejects the image, its screen says which step failed:
  no matching DTB, no DTBO applied, or the verified boot check.

## Updating to a newer android-mainline

The base is a history-less import: make a new import commit from the newer
tree, and move the port onto it.

```bash
git fetch --depth=1 https://android.googlesource.com/kernel/common android-mainline
```

```bash
old=$(git rev-list --max-parents=0 HEAD)
new=$(git commit-tree 'FETCH_HEAD^{tree}' -m "Import Android Common Kernel android-mainline ($(git rev-parse --short FETCH_HEAD))")
git rebase --onto "$new" "$old"
```

The workflow picks up the new `CLANG_VERSION` by itself.
