# USB-C and DisplayPort

The SM5705's MUIC connects USB's data lines and detects the port type; the
S2MM005 runs Type-C and PD, and its driver sets the roles, the orientation,
the PTN36502 redriver and the QMP PHY, turns VBUS on as a source, and handles
DisplayPort alternate mode on two lanes. Tested: sink, host and USB 3 both
ways, DisplayPort with the plug one way; the other way has a fix waiting to be
tested. No PD contract yet.

See also: the AOSP tree's bringup-notes/usb-c-and-displayport.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `dd417aaa9` **ANDROID: usb: gadget: u_serial: Hold the boot log until the host reads it**
  The serial gadget console buffers its output until the host reads it, in an
  8 KiB FIFO. Everything printed while the host has not yet enumerated the
  gadget and opened the port beyond that is dropped, which is most of the boot
  log when the console is the only way to see it, as on the gts6lwifi. Hold
  256 KiB instead.

- 2026-11-25 `754041bae` **ANDROID: gts6lwifi: Add a USB serial console diagnostic build**
  The gts6lwifi panel is a command mode panel, and the bootloader does not
  leave the display engine refreshing it, so nothing the kernel draws on the
  splash framebuffer shows. Without a working display driver, nothing about
  the boot is visible.

- 2026-11-25 `ff5225f78` **dt-bindings: extcon: Add Silicon Mitus SM5705 MUIC**
  The MUIC block of the Silicon Mitus SM5705 power management IC detects
  accessories on the USB connector and switches its D+/D- lines to the USB
  PHY, a UART or an audio path. It sits at its own I2C address, separate from
  the charger and fuel gauge blocks, and its registers differ from the
  SM5502/SM5504/SM5703 ones, so give it its own binding.

- 2026-11-25 `0d083ffe1` **extcon: Add Silicon Mitus SM5705 MUIC USB path driver**
  In Type-C designs the automatic switching of the SM5705 MUIC does not
  connect the USB path, so Samsung's driver keeps it in manual mode and
  connects D+/D- to USB itself. At shutdown it opens them and returns to
  automatic mode, so the IC can still tell chargers apart while the device is
  off. The next kernel therefore finds the data lines disconnected, and USB
  cannot enumerate until something connects them again.

- 2026-11-25 `442cc7b6d` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the SM5705 MUIC**
  The USB D+/D- lines of the Galaxy Tab S6 run through the MUIC of the SM5705
  PMIC, at 0x25 on QUP0 SE4 (i2c4, GPIO 51/52), with its interrupt on GPIO
  122. Describe it, and enable the QUP0 wrapper and its GPI DMA engine the bus
  may need.

- 2026-11-25 `37da60657` **ANDROID: gts6lwifi: Enable the SM5705 MUIC driver**
  Without it USB has no data lines: neither the USB serial console of the
  diagnostic builds nor adb can enumerate. Document it, and that the stock
  system also shows up as a USB serial port.

- 2026-11-25 `a2cc01f61` **ANDROID: usb: gadget: Skip the uevent hook for legacy gadgets**
  composite_setup() and friends call android_set_connected() and
  android_set_configured() for every composite gadget, but only configfs
  gadgets set up the uevent work they schedule (android_device_create()). With
  a legacy gadget such as g_serial, the first SETUP request queued a work item
  that was never initialised: a WARNING in __queue_work(), and a lockdep splat
  as the console printed it from the dwc3 IRQ thread. Return early when the
  work was never initialised.

- 2026-11-26 `70f4c3af0` **ANDROID: gts6lwifi: Keep a 2 MiB kernel log**
  With GKI's 128 KiB, Android's first SELinux messages push the early boot out
  of the log before adb is up. The bootloader drops whatever follows the first
  511 bytes of the command line, which a log_buf_len= on top of the diagnostic
  options did not fit in: set the size in the config.

- 2026-12-01 `6ae777070` **ANDROID: extcon: sm5705: Report the USB port as a power supply**
  Nothing reported whether the tablet was plugged in: the SM5705's charger has
  no driver, and the battery's fuel gauge can only tell charging from
  discharging by the current. The MUIC knows: whether VBUS is up, and what
  kind of port the cable leads to (its BC1.2 detection: standard, charging or
  dedicated charging port).

- 2026-12-02 `5c30eb732` **ANDROID: extcon: sm5705: Read the port type, and reconnect USB on events**
  Report the port type from the charger type register, as stock does: it also
  gives a USB port whose data contact detection timed out, such as a PC's,
  which the device type register doesn't, so the type stayed unknown.

- 2026-12-02 `d4ab572f2` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Supply the battery from the USB port**
  The fuel gauge takes the battery's status from whether the MUIC's USB port
  supply is online.

- 2026-12-02 `75230adc8` **ANDROID: extcon: sm5705: Let the MUIC detect the port on each attach**
  The port's kind was detected at boot (CDP on a PC), but after a replug it
  stayed unknown: the MUIC detects it only in automatic mode, with the switch
  open, as stock's own re-detection sets it, and the driver kept it in manual
  mode connected to USB. Unplugged, hand the switch back to the MUIC; plugged
  in, connect USB once the port is detected, or after the detection's time.

- 2026-12-06 `8c078b366` **ANDROID: extcon: sm5705: Detect the port as stock does on Type-C boards**
  After a replug the port stayed unknown in automatic mode too, with a PC and
  with a wall charger. Follow stock's flow for this board (a Type-C port,
  keyboard dock support): set Reserved_ID2 as stock does at probe (0x26, where
  the reset value is 0x24), keep the switch in manual mode, open while
  unplugged, and when the detection finds nothing, have the IC run it again
  (BCD rescan: bit 4 of Reserved_ID2 set, then cleared), once, before
  connecting USB all the same. As on stock, a charger gets no data lines. Log
  each attach's result with the device type registers.

- 2026-12-14 `b16d8df94` **dt-bindings: usb: Add the Samsung S2MM005 Type-C controller**
  The S2MM005 is a USB Type-C and Power Delivery controller that runs the
  Type-C state machine, PD and the DisplayPort alternate mode's discovery in
  its own firmware, as in the Galaxy Tab S6 (SM-T860). The host follows it
  over I2C and an interrupt, and switches the USB role, the SuperSpeed lines
  and VBUS for it. Describe it, with its connector, the board's plug
  orientation signal and its VBUS supply.

- 2026-12-14 `657bcdb1e` **usb: typec: Add a driver for the Samsung S2MM005**
  The S2MM005 reports its PD policy engine's state and roles in a function
  state register, and the messages it exchanged in status words, which an
  interrupt announces. Follow them, with the register interface of Samsung's
  SM-T860 driver: register the port and its partner, with the partner's
  identity;; on an attach, set the orientation and USB mode of the SuperSpeed
  lines, then the roles as Samsung's driver does: a source is the host, a sink
  the device.

- 2026-12-14 `6f7bd42ba` **dt-bindings: extcon: sm5705-muic: Describe the USB role switch**
  The MUIC's D+/D- switch sits between the USB connector and the USB
  controller. With a Type-C port controller, it is a USB role switch on the
  way: it takes the role, and passes it on to the controller. Describe the
  role switch and the two graph ports for it.

- 2026-12-14 `2435cd7c6` **ANDROID: extcon: sm5705: Pass the USB role on, as a role switch**
  With a Type-C port controller, the switch takes the USB role and passes it
  on to the USB controller. As the host, the tablet powers the port, as stock
  has it for USB OTG: connect D+/D- to USB at once, with no port to detect,
  and don't report the port as a supply until VBUS goes or the device role
  comes.

- 2026-12-14 `3b6f659d5` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Wire up USB-C**
  Describe the USB-C port as stock has it: the S2MM005 Type-C and PD
  controller on QUP SE15 (interrupt on GPIO 123), with the plug orientation on
  GPIO 38, high for CC1, as stock reads it, and the SM5705 charger's boost as
  VBUS;; the PTN36502 redriver on QUP SE10, whose 1.8 V LDO GPIO 97 turns on,
  between the connector and the QMP USB 3 and DisplayPort PHY, which takes the
  orientation and mode it forwards;; the SM5705 MUIC's D+/D- switch between
  the connector and the USB controller, as a USB role switch;; the USB
  controller in OTG mode with the role switch, a device until the S2MM005
  gives a role, and USB 3 again;; the DisplayPort controller, with two lanes
  as the SM8150 reference boards, and ...

- 2026-12-14 `e556f6e44` **ANDROID: gts6lwifi: Build the USB-C controller and redriver drivers**
  Build the S2MM005 Type-C and PD controller driver and the PTN36502 redriver
  driver in: the display waits for them, through its DisplayPort output's
  bridges.

- 2026-12-14 `e1f5c0748` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Number the I2C buses**
  The I2C buses took their numbers in probe order, which Android's SELinux
  labels of the battery's and the USB port's power supplies name. The USB-C
  buses would come between them: give the buses the numbers they had, and the
  USB-C buses the next ones.

- 2026-12-15 `b6545ee3b` **usb: typec: s2mm005: Take the orientation from the CC lines' states**
  The orientation GPIO reads the normal orientation whichever way the plug is
  in while the port is a source: a DisplayPort display worked in one
  orientation only, the other getting its SuperSpeed lines switched the wrong
  way. The function state has each CC line's plug state, which Samsung's
  driver takes the orientation from, and which agrees with the GPIO while the
  port is a sink. Use it, and the GPIO only when neither matches.

- 2026-12-15 `4ef51c802` **ANDROID: extcon: sm5705: Report the current the port may supply**
  Android takes the charger's power from the highest current_max (times
  voltage_max, 5 V if unset) among the chargers online, and calls anything
  under 5 W "charging slowly". The MUIC's supply had no current_max, and the
  Type-C port's said 500 mA, so Settings showed "charging slowly" on a wall
  charger, though the charger draws 1.8 A from it. Report USB Battery Charging
  1.2's current for the port's type: 1.5 A for a dedicated charger or a
  charging downstream port; 500 mA for a standard port; nothing while
  unplugged, or while the tablet is the host.

- 2026-12-15 `9127c1e68` **usb: typec: s2mm005: Log routine events at debug level, and use scoped locks**
  - Log attach, detach, role swaps, partner discovery and the DisplayPort
  exchange at debug level. Dynamic debug can switch them on. The probe still
  reports the chip's versions; Name the CC lines' plug states the orientation
  is read from; Take the lock with guard() and scoped_guard(); Build the
  commands in local arrays rather than compound literals; Include what the
  driver uses in place of kernel.h; Sleep rather than busy-wait for the 110 ms
  at shutdown.

- 2026-12-15 `8abaf745a` **ANDROID: extcon: sm5705: Log the attach at debug level, and use a scoped lock**
  - Log the port's detection result at debug level. Dynamic debug can switch
  it on; Take the lock with scoped_guard() when the role is set; Drop a stray
  blank line among the declarations.
