# USB-C and DisplayPort

The SM5705's MUIC connects USB's data lines and detects the port type; the
S2MM005 runs Type-C and PD, and its driver sets the roles, the orientation,
the PTN36502 redriver and the QMP PHY, turns VBUS on as a source, and handles
DisplayPort alternate mode, on four lanes where the pin assignment has no USB
3. Tested: sink, host and USB 3 both ways, DisplayPort with the plug both
ways and on four lanes. An external display flashed dark blue at times while
the picture on it changed: the display engine ran out of data, at any clock.
It took a layer wider than 2560 pixels and something being drawn. Such layers
are now fetched by two of the display engine's pipes, from memory in large
pages, as on stock, and the flashes are gone. USB died in the first suspend
during or after the use of a display, until the next boot: fixed as well.

After a display was unplugged with the screen on, a PC didn't see the tablet
until adb was turned off and on: USB restarted while the PHY was still
DisplayPort's. The PHY's driver now goes back to USB as soon as the display is
off, and the USB controller waits for that, as on stock, and a PC sees the
tablet each time. An earlier try had the Type-C driver wait, and is reverted:
a PC then saw the tablet for some seconds at a time only. The likely reason is
another: nothing kept the tablet awake with the screen off, and USB
disconnects for a suspend. The MUIC's driver now does, on a computer's port
but not on a charger, and a PC keeps the tablet.

With another phone or tablet as the partner, either side can be the host, and
either can power the port. Powering the partner, the tablet went back and forth
between charging and not: its boost converter cut out about twice a second. Its
limit for its own current was never raised, as Samsung's driver does, and is now
(to be tested). With the tablet as the device, each time took D+ and D- off the
connector as well, which it no longer does. After a power role swap that didn't
end in a contract, the tablet's power no longer stays on against the partner's,
and whether the tablet charges is told from the power role.

The USB 2 PHY has Samsung's signal tuning for this board, and USB 3 stops at 5
Gbps, which is all that the redriver does.

A 5120x1440 display behind a USB-C to HDMI adapter drops the connection some ten
seconds after the switch to that mode, at 10 bits per component and at 8. The
adapter is the likely reason. The mode's pixel clock got too low a voltage
before, which is fixed; whether that helps isn't known.

The S2MM005's driver sets the sink capabilities as stock does, reports the PD
contract, and asks a PD charger for up to 9 V and 15 W. As stock, the sink's
IRQ_HPD reaches the display driver, and on a detach the PHY stays with
DisplayPort until the display is off.

The DisplayPort controller powers down once the display is unplugged, and a
display that drops its hot plug signal for a moment gets its link trained
again.

The review of December 2026 compared the drivers with stock's again, and brought
what was missing: moisture detection, the check of the cable before 9 V, the
redriver's setup and tuning, and a fix for a PD contract that was forgotten
while it was negotiated again. New is that USB data can be turned off as
charging goes on. None of it has run on the tablet yet. If nothing attaches any
more, look for "moisture in the connector" in the kernel log.

The second round, on 2026-12-28, brought what stock knows and this kernel didn't
tell: power profiles, DisplayPort's state and analog headphone adapters. New is
that the power drawn from the port can be limited, or stopped. Not tested on the
tablet yet. If the tablet doesn't charge, look at the sm5705-usb supply's
input_current_limit: 0 is off.

With nothing plugged in, the USB controller and its PHYs can sleep while the
tablet is awake: the AOSP tree allows it, through power/control of
a600000.usb and 88e8000.phy. If USB misbehaves, write "on" there. If that
doesn't help, suspect the flattened node of the controller, whose path in sysfs
has lost a6f8800.usb. The sleep worked on the tablet with build 181, with two
faults: after any unplug, no display worked until a restart, as the DisplayPort
part of the PHY had no power while the controller slept, and an aborted suspend
left a clock stuck. Both are fixed, and not tested yet.

With build 181, an adapter to a full-size DisplayPort connector gave a picture
for the first time, but only one way up: without VCONN, the plug's orientation
was taken from the GPIO, which can't tell. Fixed, and not tested yet.

Open: with the cable in at the start, the S2MM005 often reports that the cable
shorts VBUS to SBU (function state 0xc9ff421d, with its check done), and charging
stays at 5 V. As the chip says so itself, the driver believes it, as stock's does.
Whether it goes away once the cable is plugged in again isn't known.

See also: the AOSP tree's bringup-notes/usb-c-and-displayport.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `75fe38cb9` **ANDROID: usb: gadget: u_serial: Hold the boot log until the host reads it**
  The serial gadget console buffers its output until the host reads it, in an
  8 KiB FIFO. Everything printed while the host has not yet enumerated the
  gadget and opened the port beyond that is dropped, which is most of the boot
  log when the console is the only way to see it, as on the gts6lwifi. Hold
  256 KiB instead.

- 2026-11-25 `80c0ae789` **ANDROID: gts6lwifi: Add a USB serial console diagnostic build**
  The gts6lwifi panel is a command mode panel, and the bootloader does not
  leave the display engine refreshing it, so nothing the kernel draws on the
  splash framebuffer shows. Without a working display driver, nothing about
  the boot is visible.

- 2026-11-25 `cbccfd3aa` **dt-bindings: extcon: Add Silicon Mitus SM5705 MUIC**
  The MUIC block of the Silicon Mitus SM5705 power management IC detects
  accessories on the USB connector and switches its D+/D- lines to the USB
  PHY, a UART or an audio path. It sits at its own I2C address, separate from
  the charger and fuel gauge blocks, and its registers differ from the
  SM5502/SM5504/SM5703 ones, so give it its own binding.

- 2026-11-25 `475117df9` **extcon: Add Silicon Mitus SM5705 MUIC USB path driver**
  In Type-C designs the automatic switching of the SM5705 MUIC does not
  connect the USB path, so Samsung's driver keeps it in manual mode and
  connects D+/D- to USB itself. At shutdown it opens them and returns to
  automatic mode, so the IC can still tell chargers apart while the device is
  off. The next kernel therefore finds the data lines disconnected, and USB
  cannot enumerate until something connects them again.

- 2026-11-25 `91c1e8b6c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the SM5705 MUIC**
  The USB D+/D- lines of the Galaxy Tab S6 run through the MUIC of the SM5705
  PMIC, at 0x25 on QUP0 SE4 (i2c4, GPIO 51/52), with its interrupt on GPIO
  122. Describe it, and enable the QUP0 wrapper and its GPI DMA engine the bus
  may need.

- 2026-11-25 `4ec882ba9` **ANDROID: gts6lwifi: Enable the SM5705 MUIC driver**
  Without it USB has no data lines: neither the USB serial console of the
  diagnostic builds nor adb can enumerate. Document it, and that the stock
  system also shows up as a USB serial port.

- 2026-11-25 `9221f9d82` **ANDROID: usb: gadget: Skip the uevent hook for legacy gadgets**
  composite_setup() and friends call android_set_connected() and
  android_set_configured() for every composite gadget, but only configfs
  gadgets set up the uevent work they schedule (android_device_create()). With
  a legacy gadget such as g_serial, the first SETUP request queued a work item
  that was never initialised: a WARNING in __queue_work(), and a lockdep splat
  as the console printed it from the dwc3 IRQ thread. Return early when the
  work was never initialised.

- 2026-11-26 `a4e52dd04` **ANDROID: gts6lwifi: Keep a 2 MiB kernel log**
  With GKI's 128 KiB, Android's first SELinux messages push the early boot out
  of the log before adb is up. The bootloader drops whatever follows the first
  511 bytes of the command line, which a log_buf_len= on top of the diagnostic
  options did not fit in: set the size in the config.

- 2026-12-01 `c229875da` **ANDROID: extcon: sm5705: Report the USB port as a power supply**
  Nothing reported whether the tablet was plugged in: the SM5705's charger has
  no driver, and the battery's fuel gauge can only tell charging from
  discharging by the current. The MUIC knows: whether VBUS is up, and what
  kind of port the cable leads to (its BC1.2 detection: standard, charging or
  dedicated charging port).

- 2026-12-02 `908e36904` **ANDROID: extcon: sm5705: Read the port type, and reconnect USB on events**
  Report the port type from the charger type register, as stock does: it also
  gives a USB port whose data contact detection timed out, such as a PC's,
  which the device type register doesn't, so the type stayed unknown.

- 2026-12-02 `30d182bfc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Supply the battery from the USB port**
  The fuel gauge takes the battery's status from whether the MUIC's USB port
  supply is online.

- 2026-12-02 `26fb88143` **ANDROID: extcon: sm5705: Let the MUIC detect the port on each attach**
  The port's kind was detected at boot (CDP on a PC), but after a replug it
  stayed unknown: the MUIC detects it only in automatic mode, with the switch
  open, as stock's own re-detection sets it, and the driver kept it in manual
  mode connected to USB. Unplugged, hand the switch back to the MUIC; plugged
  in, connect USB once the port is detected, or after the detection's time.

- 2026-12-06 `b7688ca02` **ANDROID: extcon: sm5705: Detect the port as stock does on Type-C boards**
  After a replug the port stayed unknown in automatic mode too, with a PC and
  with a wall charger. Follow stock's flow for this board (a Type-C port,
  keyboard dock support): set Reserved_ID2 as stock does at probe (0x26, where
  the reset value is 0x24), keep the switch in manual mode, open while
  unplugged, and when the detection finds nothing, have the IC run it again
  (BCD rescan: bit 4 of Reserved_ID2 set, then cleared), once, before
  connecting USB all the same. As on stock, a charger gets no data lines. Log
  each attach's result with the device type registers.

- 2026-12-14 `d71281c82` **dt-bindings: usb: Add the Samsung S2MM005 Type-C controller**
  The S2MM005 is a USB Type-C and Power Delivery controller that runs the
  Type-C state machine, PD and the DisplayPort alternate mode's discovery in
  its own firmware, as in the Galaxy Tab S6 (SM-T860). The host follows it
  over I2C and an interrupt, and switches the USB role, the SuperSpeed lines
  and VBUS for it. Describe it, with its connector, the board's plug
  orientation signal and its VBUS supply.

- 2026-12-14 `997f99e97` **usb: typec: Add a driver for the Samsung S2MM005**
  The S2MM005 reports its PD policy engine's state and roles in a function
  state register, and the messages it exchanged in status words, which an
  interrupt announces. Follow them, with the register interface of Samsung's
  SM-T860 driver: register the port and its partner, with the partner's
  identity; on an attach, set the orientation and USB mode of the SuperSpeed
  lines, then the roles as Samsung's driver does: a source is the host, a sink
  the device.

- 2026-12-14 `409f8feb5` **dt-bindings: extcon: sm5705-muic: Describe the USB role switch**
  The MUIC's D+/D- switch sits between the USB connector and the USB
  controller. With a Type-C port controller, it is a USB role switch on the
  way: it takes the role, and passes it on to the controller. Describe the
  role switch and the two graph ports for it.

- 2026-12-14 `38c62ae21` **ANDROID: extcon: sm5705: Pass the USB role on, as a role switch**
  With a Type-C port controller, the switch takes the USB role and passes it
  on to the USB controller. As the host, the tablet powers the port, as stock
  has it for USB OTG: connect D+/D- to USB at once, with no port to detect,
  and don't report the port as a supply until VBUS goes or the device role
  comes.

- 2026-12-14 `023027b44` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Wire up USB-C**
  Describe the USB-C port as stock has it: the S2MM005 Type-C and PD
  controller on QUP SE15 (interrupt on GPIO 123), with the plug orientation on
  GPIO 38, high for CC1, as stock reads it, and the SM5705 charger's boost as
  VBUS; the PTN36502 redriver on QUP SE10, whose 1.8 V LDO GPIO 97 turns on,
  between the connector and the QMP USB 3 and DisplayPort PHY, which takes the
  orientation and mode it forwards; the SM5705 MUIC's D+/D- switch between the
  connector and the USB controller, as a USB role switch; the USB controller
  in OTG mode with the role switch, a device until the S2MM005 gives a role,
  and USB 3 again; the DisplayPort controller, with two lanes as the SM8150
  reference boards, and its AUX switch straight through and on; and the PHY's
  L18A core supply, at stock's voltage.

- 2026-12-14 `739aa22ae` **ANDROID: gts6lwifi: Build the USB-C controller and redriver drivers**
  Build the S2MM005 Type-C and PD controller driver and the PTN36502 redriver
  driver in: the display waits for them, through its DisplayPort output's
  bridges.

- 2026-12-14 `8a4dca1f0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Number the I2C buses**
  The I2C buses took their numbers in probe order, which Android's SELinux
  labels of the battery's and the USB port's power supplies name. The USB-C
  buses would come between them: give the buses the numbers they had, and the
  USB-C buses the next ones.

- 2026-12-15 `866679fd6` **usb: typec: s2mm005: Take the orientation from the CC lines' states**
  The orientation GPIO reads the normal orientation whichever way the plug is
  in while the port is a source: a DisplayPort display worked in one
  orientation only, the other getting its SuperSpeed lines switched the wrong
  way. The function state has each CC line's plug state, which Samsung's
  driver takes the orientation from, and which agrees with the GPIO while the
  port is a sink. Use it, and the GPIO only when neither matches.

- 2026-12-15 `d30a7aff4` **ANDROID: extcon: sm5705: Report the current the port may supply**
  Android takes the charger's power from the highest current_max (times
  voltage_max, 5 V if unset) among the chargers online, and calls anything
  under 5 W "charging slowly". The MUIC's supply had no current_max, and the
  Type-C port's said 500 mA, so Settings showed "charging slowly" on a wall
  charger, though the charger draws 1.8 A from it. Report USB Battery Charging
  1.2's current for the port's type: 1.5 A for a dedicated charger or a
  charging downstream port; 500 mA for a standard port; nothing while
  unplugged, or while the tablet is the host.

- 2026-12-15 `33d5fd77d` **usb: typec: s2mm005: Log routine events at debug level, and use scoped locks**
  - Log attach, detach, role swaps, partner discovery and the DisplayPort
  exchange at debug level. Dynamic debug can switch them on. The probe still
  reports the chip's versions; Name the CC lines' plug states the orientation
  is read from; Take the lock with guard() and scoped_guard(); Build the
  commands in local arrays rather than compound literals; Include what the
  driver uses in place of kernel.h; Sleep rather than busy-wait for the 110 ms
  at shutdown.

- 2026-12-15 `1c037ca99` **ANDROID: extcon: sm5705: Log the attach at debug level, and use a scoped lock**
  - Log the port's detection result at debug level. Dynamic debug can switch
  it on; Take the lock with scoped_guard() when the role is set; Drop a stray
  blank line among the declarations.

- 2026-12-15 `a726bdaa3` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: List what is still undescribed**
  The header still named the S2MM005, the SM5705's charger and fuel gauge and
  the Cirrus Logic audio path as undescribed, though the board now has all
  three. It lists what is left: the Wacom digitizer, the pogo-pin keyboard's
  controller and the grip sensors, which have no mainline drivers, and the
  PMIC's flash LED; the fingerprint sensor's bus belongs to the secure world.

- 2026-12-15 `17732ab00` **phy: qcom: qmp-combo: Tell DisplayPort how many lanes it has**
  Over USB-C, DisplayPort has the whole connector, all four lanes, only in the
  pin assignments for a display alone (C and E); alongside USB 3 (D), it has
  two. The PHY knows which from the USB-C mux, but the DisplayPort controller
  doesn't: configured for four lanes, it trains them all on a connector with
  two, and only falls back to two lanes after it has lowered the link rate as
  far as it goes.

- 2026-12-15 `fa47f6585` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Four DisplayPort lanes**
  The S2MM005 driver picks pin assignment C, all four lanes for the display,
  when the display doesn't prefer USB alongside, as stock does, and the
  redriver and the PHY follow it, but the controller had two lanes only: a
  display whose native mode needs four got a smaller one. Give it four; the
  PHY now tells it when there are two.

- 2026-12-16 `1a0ccbc69` **usb: typec: s2mm005: Report the Power Delivery contract**
  As a sink, the port's power supply reported 500 mA for a Power Delivery
  contract, whatever it was, and no voltage.

- 2026-12-16 `21aa95528` **dt-bindings: extcon: siliconmitus,sm5705-muic: Mention fast charging**
  The MUIC also asks Samsung Adaptive Fast Charging and Quick Charge 2.0
  chargers for 9 V. No property changes.

- 2026-12-16 `b8cc9927e` **extcon: sm5705: Add Samsung's Adaptive Fast Charging and Quick Charge 2.0**
  On a dedicated charger, stock asks for 9 V over D+/D-: Samsung's Adaptive
  Fast Charging (AFC), or Quick Charge 2.0 for its chargers. The driver left
  those chargers at 5 V.

- 2026-12-20 `c6d9531cf` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Audio over DisplayPort**
  An external display on the USB-C port played no sound: the sound card had no
  link to the DisplayPort controller's audio.

- 2026-12-20 `76086f543` **usb: typec: s2mm005: Set the sink capabilities as Samsung's driver does**
  With a USB PD charger, the chip waits for the source's capabilities (PD
  state 17) and then falls into error recovery (29): no contract, 5 V at the
  Type-C current. Samsung's driver rewrites the sink capabilities the chip
  gives a source at each boot for this tablet: one data object fewer, with the
  third a variable supply of 5 to 9 V at up to 2 A. Do the same at probe, and
  log the result.

- 2026-12-21 `6135daff0` **usb: typec: s2mm005: Leave the PHY to DisplayPort until the next attach**
  On a detach with DisplayPort in use, the driver signalled the hot plug low
  and at once switched the mux, and so the QMP PHY, to its safe state, while
  the display engine still drove DisplayPort through it: userspace turns the
  external display off only once it has seen the hot plug go low. After such
  an unplug the tablet's own panel showed a jumbled picture, and its next wake
  took 15 s.

- 2026-12-21 `b69b99530` **drm/msm/dp: Handle a USB-C IRQ_HPD as one**
  Over USB-C, the sink's IRQ_HPD comes in an Attention message, which the
  Type-C controller's driver passes on as another "connected" hot plug
  notification. The controller's own HPD input may see no pulse: then
  hpd_notify() runs the whole plug handling again, rereading the EDID and
  signalling a hot plug, rather than checking the sink's requests and the
  link, as an IRQ_HPD asks, and as Qualcomm's driver does with the Attention.

- 2026-12-21 `909aa2040` **usb: typec: s2mm005: Set the sink capabilities once**
  The probe defers until the USB role switch, the redriver and VBUS are there,
  two or three times a boot, and rewrote the sink capabilities each time. Each
  rewrite drops another data object, so a source was offered one or two fewer
  than Samsung's driver leaves. The chip also keeps them over a restart that
  skips shutdown, such as a panic's, after which the next boot dropped more.

- 2026-12-21 `b82454239` **extcon: sm5705: Wait for the USB controller before touching the chip**
  The probe defers until the USB controller's role switch is there, two or
  three times a boot, after taking the switch, enabling the interrupt and
  queueing the port's detection. Its teardown then cancelled AFC's works
  before the attach work, which can start AFC: with a dedicated charger
  attached, AFC's start could run after the driver's data was freed.

- 2026-12-22 `1569e5866` **drm/msm/dp: Leave the link alone while it is off**
  Handling an IRQ_HPD as one reset the tablet as a display was plugged in: the
  first look at the connector counted as an IRQ_HPD, and the link maintenance
  touched registers whose clock is off before the link is trained.

- 2026-12-22 `a58d6ddf7` **drm/msm/dpu: Wait for a pipe's last user before taking it over**
  See display.md: the external display could lose its pipes as well.

- 2026-12-22 `a4cc18d6f` **iommu/arm-smmu-qcom: Keep the clients' ACTLR settings across a reset**
  The first suspend turned off the prefetching of the display's address
  translations, which stock keeps on.

- 2026-12-22 `3c5fe74ed` **interconnect: qcom: sm8150: Forward the display's urgency**
  The display asks for priority as its buffers run low; the multimedia NoC
  didn't pass that on to the memory, as stock sets it to.

- 2026-12-22 `e770a2930` **drm/msm/dpu: Use SM8150's own QoS LUT for pipes with a scaler**
  Stock has these pipes ask for priority sooner than the others.

- 2026-12-22 `4a4bb055a` **phy: qcom: qmp-combo: Restart USB while DisplayPort has the PHY**
  A suspend while DisplayPort held the PHY, or after unplugging a display with
  the screen off, left USB dead until the next boot: the USB 3 PHY was started
  while held in reset or powered down, and the USB controller gave up.

- 2026-12-22 `850687f6f` **drm/msm/dp: Let go of the PHY when unplugged with the display off**
  DisplayPort kept the PHY up after the display was gone.

- 2026-12-22 `275150b33` **drm/msm/dpu: Fetch wide sources with two SSPPs on SM8150**
  One of the display engine's pipes holds few lines of 3840 pixels, too few to
  bridge the memory's latency while the GPU draws: use two for a layer whose
  source is wider than 2560, half each. Layers beyond what the pipes allow
  are left to Android, which has the GPU compose them.

- 2026-12-22 `a29d6f91e` **phy: qcom: qmp-combo: Wait for the display to let go of the PHY**
  The PHY can't go back to USB while a display that was unplugged is still
  being turned off. The driver skipped the switch then, and said it had worked:
  it now waits for the display, for up to three seconds.

- 2026-12-22 `15bcd2389` **usb: typec: s2mm005: Restart USB only once the display has left the PHY**
  The USB controller restarted as a device while DisplayPort had its PHY,
  failed ("failed to enable ep0out"), and wasn't started again.

- 2026-12-22 `cb2a96a8f` **drm/msm/dp: Add a parameter to limit the bits per component**
  To find out whether a 5120x1440 display that drops the connection does so at
  8 bits per component as well.

- 2026-12-23 `170a2842b` **Revert "usb: typec: s2mm005: Restart USB only once the display has left the PHY"**
  Back to what is known, until USB and displays are worked on again.

- 2026-12-23 `baba41dac` **Revert "phy: qcom: qmp-combo: Wait for the display to let go of the PHY"**
  With the change that relied on it.

- 2026-12-24 `9d32af360` **phy: qcom: qmp-combo: Do a switch that DisplayPort delayed**
  While an unplugged display is still being turned off, the PHY can't change its
  mode: the driver said it would do so later, and never did. A plug that came
  back the other way up reset the PHY under the display. Both now happen once
  the display is off.

- 2026-12-24 `ba4645ee0` **phy: qcom: qmp-combo: Let USB wait for a delayed switch**
  The USB controller restarted as a device before that, without a clock from the
  PHY, failed ("failed to enable ep0out"), and wasn't started again. It now
  waits for the PHY, for up to five seconds, as Qualcomm's does.

- 2026-12-24 `f643a9030` **usb: typec: s2mm005: Put the lines in the safe state before USB restarts**
  The role went first, so that the USB controller didn't know that its PHY was
  about to change.

- 2026-12-24 `33437afa8` **extcon: sm5705: Keep the system awake on a computer's port**
  USB disconnects for a system suspend, and with the screen off, nothing kept
  the tablet awake: a PC lost it a second or two after it had come. A charger
  doesn't keep it awake.

- 2026-12-24 `1aff4ef5f` **drm/msm/dp: Take one power reference while a sink is plugged in**
  Each look at the connector took another reference, and the unplug dropped one:
  after a display was used, the DisplayPort controller and the display's
  voltage stayed on until the next boot. When reading from a display failed,
  its unplug was only half done.

- 2026-12-24 `ad6485d3b` **drm/msm/dp: Train the link again when a sink comes straight back**
  A display that dropped its hot plug signal for a moment, before Android had
  turned it off, stayed black and silent.

- 2026-12-24 `700ca636e` **phy: qcom: snps-femto-v2: Take the tuning parameters on SM8150**
  The driver ignored the USB 2 PHY's tuning properties on this SoC.

- 2026-12-24 `e32664834` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Tune the USB 2 PHY**
  Samsung's values for this board: a stronger signal and a more sensitive
  receiver, to make up for the D+/D- switch.

- 2026-12-24 `10bed1831` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Limit USB to 5 Gbps**
  The controller offered 10 Gbps, which the redriver can't do. Stock has the
  same limit.

- 2026-12-24 `2fc309773` **arm64: dts: qcom: sm8150: Raise the DisplayPort OPP for HBR2**
  A pixel clock above 337.5 MHz, such as 1920x1080 at 144 Hz, needs a higher
  voltage than the link clock, which is all that the driver asks for.

- 2026-12-24 `e64d089ae` **usb: typec: s2mm005: Follow the chip's power role after a failed swap**
  When the negotiation after a power role swap failed, the tablet kept powering
  the port, against the partner's power, until the cable was pulled.

- 2026-12-24 `c20849918` **extcon: sm5705: Tell the partner's power from the tablet's by the power role**
  As the host, the tablet charged from a phone without showing it or checking
  the battery's temperature; as the device, it took the power it gave a phone
  for a charger's.

- 2026-12-24 `41cc4612f` **Revert "drm/msm/dp: Add a parameter to limit the bits per component"**
  The 5120x1440 display drops the connection at 8 bits per component as well.

- 2026-12-24 `dfb5d4dc4` **arm64: dts: qcom: sm8150: Describe all of the USB controllers' registers**
  The limit to 5 Gbps is a register past what the nodes described: the kernel
  crashed at boot, on the bootloader's splash.

- 2026-12-24 `7ffeca47b` **extcon: sm5705: Keep USB connected when the tablet's VBUS drops out**
  With the tablet as the device but the source of power, a phone as the host
  lost it each time.

- 2026-12-24 `2e5565812` **usb: gadget: u_ether: Don't use the gadget's device after unbind**
  A crash as tethering is turned off, only with dynamic debug on for the file.

- 2026-12-24 `bc27bee43` **usb: typec: s2mm005: Look for DisplayPort among all of the partner's SVIDs**
  The driver looked at the first alternate mode only: a dock or adapter with
  another one before DisplayPort got no picture. It also tells from the start
  when the partner speaks USB PD.

- 2026-12-24 `78cce6b9e` **extcon: sm5705: Put a comment back to its function**
  The comment on what the switch does stood above another function.

- 2026-12-25 `829ef173d` **drm/msm/dp: Enable audio when a stream is opened**
  A regression of Linux 6.16, reported for other Qualcomm devices, too. The
  maintainers want it fixed there or in the DSP's port driver, not in the
  shared HDMI code.

- 2026-12-25 `fa3dab4a8` **drm/msm/dp: Don't enable the link for a sink that is gone**
  At each unplugging, after which the tablet and the next connection worked
  all the same.

- 2026-12-26 `4db128340` **ASoC: qcom: q6afe-dai: Stop a display's port before its controller**
  The other half of the fix above: the port started, but didn't stop.

- 2026-12-26 `61649ab15` **drm/msm/dp: Wait for the end of audio before the stream stops**
  After pulling the plug, the sound took four and a half seconds to go on from
  the speakers, three of them this wait. Without a plug pulled, closing the
  stream stops the port, as above.

- 2026-12-27 `e1f824f52` **usb: typec: s2mm005: Keep the PD contract while it is renegotiated**
  An interrupt while the 9 V were negotiated made the supply fall back to up to
  3 A at 5 V, and a refused role swap later on made a 9 V contract read as 5 V.

- 2026-12-27 `b5e31c6c2` **usb: typec: s2mm005: Only swap roles with a USB PD partner**
  Swapping the data role with a PC took five seconds to fail.

- 2026-12-27 `caf89e7a9` **usb: typec: s2mm005: Follow the chip's moisture detection**
  As stock: nothing attaches until the connector is dry. The chip also sleeps
  with a cable that has nothing at its other end.

- 2026-12-27 `1aadd9a51` **usb: typec: s2mm005: Report whether the cable takes more than 5 V**
  The chip's check for shorts to CC and SBU, as the supply's health.

- 2026-12-27 `23589c1fa` **extcon: sm5705: Check the cable before fast charging to 9 V**
  As stock: 9 V over D+/D- only after that check, and never over a bad cable or
  one without its Rp, which the driver took for a good one.

- 2026-12-27 `051a37953` **extcon: sm5705: Let userspace turn USB data off**
  For the USB HAL: D+/D- stay open, and the port still charges.

- 2026-12-27 `60ba8380b` **usb: typec: s2mm005: Let userspace turn the SuperSpeed lines off**
  The same for the SuperSpeed lines, with DisplayPort.

- 2026-12-27 `fb7db7802` **usb: typec: ptn36502: Set the driver data that remove uses**
  Unbinding the redriver's driver crashed.

- 2026-12-27 `b92a00d5d` **dt-bindings: usb: nxp,ptn36502: Add the USB lines' tuning**
  Properties for the USB 3 lines' equalizer, swing and de-emphasis.

- 2026-12-27 `069730420` **usb: typec: ptn36502: Set the chip up at probe**
  As stock: a reset, the tuning, and its power saving state, rather than what
  the bootloader left.

- 2026-12-27 `03faef82a` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Tune the USB redriver**
  Stock's values for this tablet.

- 2026-12-28 `15eefd7e8` **usb: typec: s2mm005: Show the power profiles in the PD class**
  The tablet's sink capabilities and the charger's, in the USB Power Delivery
  class, for the USB HAL.

- 2026-12-28 `c54f03c6b` **usb: typec: s2mm005: Report the partner's product type VDOs**
  What a dock or adapter says it is, beside its id header.

- 2026-12-28 `577fce426` **usb: typec: s2mm005: Show the DisplayPort alternate mode's state**
  Pins, hot plug and the sink's status in sysfs, with uevents: the mode is the
  chip's own, so the alternate mode class can't have it.

- 2026-12-28 `47063a312` **usb: typec: s2mm005: Report analog audio adapters**
  As stock's driver detects them. They only charge or are told of.

- 2026-12-28 `9bc8528ef` **power: supply: sm5705: Let userspace limit the port's input current**
  For Android's limitPowerTransfer: the charger is suspended, or takes less.

- 2026-12-28 `e9960b938` **extcon: sm5705: Take a bad cable's charger for what it is**
  Stock only lowers the current for moisture. Ours gave 500 mA over a cable with
  a short, as the test PC's has, with any charger.

- 2026-12-28 `e11e75907` **usb: dwc3: qcom: Keep the controller active in the device role**
  A suspended controller misses a PC that wakes up long after the cable was
  plugged in.

- 2026-12-28 `e11044c09` **arm64: dts: qcom: sm8150: Flatten the first USB controller's node**
  The old binding's driver isn't told of an unplugged cable, so it couldn't let
  the controller sleep. All boards with the SM8150 change with it.

- 2026-12-28 `54f623654` **usb: typec: s2mm005: Take more DisplayPort adapters**
  Such as ones whose status never says that a display is connected, though
  their Attention has the hot plug, as Samsung's driver takes them.

- 2026-12-28 `e7f22c105` **phy: qcom: qmp-combo: Try other AUX settings on SM8150**
  Samsung's three for this tablet, after the default, when a display doesn't
  answer over AUX.

- 2026-12-29 `4fa48721e` **usb: typec: s2mm005: Only believe an SBU short after the chip's check**
  Build 179 warned of a bad cable on each recorded start, which limits charging
  to 5 V.

- 2026-12-30 `b2e3911ee` **usb: typec: s2mm005: Tell the orientation without VCONN**
  Adapters that take no VCONN gave a picture only one way up.

- 2026-12-30 `602664b45` **drm/msm/dp: Don't take a PHY that failed to initialize as ready**
  One failure left every display dark until a restart.

- 2026-12-30 `860bbe373` **dt-bindings: phy: qcom,sc8280xp-qmp-usb43dp: Require power-domains on SM8150**
  For the two changes after it.

- 2026-12-30 `13fa7baa2` **phy: qcom: qmp-combo: Keep the power domain on for DisplayPort**
  Its clocks didn't start while the USB controller slept, so no display worked
  after an unplug.

- 2026-12-30 `546afacc3` **arm64: dts: qcom: sm8150: Add the power domain of the USB and DP PHY**
  The USB controller's, which the PHY's clocks are behind.

- 2026-12-30 `4a51051cb` **usb: dwc3: qcom: Leave a sleeping controller alone in system sleep**
  An aborted suspend left the controller's clock stuck.
