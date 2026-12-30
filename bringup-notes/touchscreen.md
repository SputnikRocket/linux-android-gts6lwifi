# Touchscreen

The STM FTS1BA90A, with Samsung's firmware, has its own driver: 10 fingers,
calibration at each start, power following the panel, Samsung's double tap to
wake in low power mode, and Samsung's game mode for a higher report rate.
After most boots it sensed nothing until the screen had been off and on. The
first power cycle of the panel, when Android starts its display, left it so;
the next one, the same in every step and as long, revived it. Neither keeping
the panel off for a second nor keeping the controller on through the cycle
changed that. The controller answers all its commands meanwhile, queues no
events and raises no interrupt, and even a restart of it doesn't help while
the panel stays on: what it lacks comes from the panel. That is the panel's
setting for the touchscreen, which reads as 0 once the panel is on, though it
is among the commands that turn it on: the panel's driver now sends it a
second time, and the touchscreen has worked after each boot since.

From the review of the driver against stock's, all to be tested: the driver
starts the controller again when it reports an error or no longer answers,
puts it in its charger mode while the port has a charger, and reports palms as
such, for Android to cancel. The controller decides what a palm is; if it
takes a finger for one, that touch is lost. A palm can count as a touch for the
moment that the controller takes to tell.

On the tablet (build 181), palms are cancelled, but a finger didn't draw either
while one was on the screen. The driver lifted every contact that the
controller had no event for at an interrupt, which Samsung's doesn't. It no
longer does (to be tested). If a finger is still lost, `getevent -lt` tells
whether the controller takes it for a palm, too.

Attributes for what the controller can do besides
(Documentation/ABI/testing/sysfs-driver-input-fts1ba90a), all to be tested on
the tablet:

- `glove_mode`: touches through a glove. Samsung's driver has the command, but
  the tablet never offered it: its firmware may ignore it.
- `external_display`: against the noise of a monitor, as stock.
- `single_tap`: a tap with the panel off, as `MSC_GESTURE`. `double_tap` is the
  one that wakes, on by default. With both off, the controller is off.

Touches have the time of their interrupt, not of when they were read.

See also: the AOSP tree's bringup-notes/touchscreen.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `e34828cb6` **dt-bindings: input: touchscreen: Add STMicroelectronics FTS1BA90A**
  Document the STMicroelectronics FTS1BA90A touchscreen controller with
  Samsung's firmware, as used in the Samsung Galaxy Tab S6. Its protocol is
  not compatible with the controllers covered by st,stmfts.

- 2026-11-25 `6c0861043` **Input: add STMicroelectronics FTS1BA90A touchscreen driver**
  Add a driver for the FTS1BA90A touchscreen controller in the Samsung Galaxy
  Tab S6 (SM-T860), based on Samsung's downstream fts1ba90a driver.

- 2026-11-25 `1a27159e1` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Enable the panel and touchscreen**
  Describe the AMOLED panel and the touchscreen, and build their drivers:
  panel: Samsung AMSA05RB06 on bonded DSI0/DSI1 (DSI0 master, DSI1 on DSI0's
  PLL). Commands go over DSI0 only, as in the stock kernel, so qcom,sync-dual-
  dsi is not set. Reset on GPIO 59, TCON_RDY on GPIO 140, TE on GPIO 8
  (mdp_vsync), VDDIO from L14A, and panel power ("octa-vdd") from a GPIO 113
  switched supply, which the splash framebuffer now also holds so it stays lit
  until the MSM driver takes over.; touchscreen: STM FTS1BA90A at 0x49 on
  i2c17, IRQ on GPIO 87, AVDD from L17A and VDD from L14A, in the controller's
  portrait coordinates. gpi_dma2 is enabled for i2c17.

- 2026-11-26 `f0cfeb5cc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Rotate the touchscreen**
  The touchscreen reports in portrait (1600x2560), the panel scans in
  landscape (2560x1600). Taps on the corners of the screen gave raw (x, y) of
  (1573, 34) top left, (1570, 2543) top right and (62, 82) bottom left: the
  screen's x is the raw y, and its y is 1599 minus the raw x. Invert x, then
  swap the axes.

- 2026-12-02 `3a22a1e73` **Input: fts1ba90a: Power the controller only while open**
  At boot Android closes the touchscreen and opens it again when the display's
  viewport goes inactive and active, and the touchscreen then stayed silent
  until the screen was turned off and on again. Opening only started the
  controller scanning again; resuming reset and set it up too. Do as Samsung's
  driver does: power the controller on, reset and set it up each time the
  device is opened, and power it off when closed or suspended.

- 2026-12-06 `08105b632` **Input: fts1ba90a: Start the controller as Samsung's driver does**
  After a restart that kept the board powered, the touchscreen stayed silent
  until the display was turned off and on again, although the controller
  acknowledged each command when Android opened it. Its VDD rail is always on
  here, shared with the display's DSI interface, so the controller keeps
  running from one boot to the next.

- 2026-12-07 `4af0b5506` **Input: fts1ba90a: Power the controller off at shutdown**
  With the touchscreen open, a restart left the controller powered and
  scanning into the next boot. Power it off at shutdown, as Samsung's driver
  does (its shutdown removes the device, which powers it off).

- 2026-12-08 `e3beff645` **Input: fts1ba90a: Calibrate the controller each time it starts**
  Samsung's driver force-calibrates the controller at probe, once it has
  powered it on, and keeps it on (fts_init(): touch types, then
  FTS_CMD_FORCE_CALIBRATION, waiting up to 10 s for its echo, then the event
  queue cleared and scanning on). This driver dropped that, reading Samsung's
  as keeping the controller's own calibration.

- 2026-12-08 `ffa64dc30` **dt-bindings: input: touchscreen: st,fts1ba90a: Add wakeup-source**
  With the panel off, the controller can watch for a double tap in its low
  power mode, and wake the system with it, as Samsung's driver has it do. It
  needs the panel, from the common touchscreen properties, to know when the
  panel is off.

- 2026-12-08 `87ec10727` **Input: fts1ba90a: Follow the panel, and wake on a double tap**
  Samsung's driver takes the controller to its low power mode while the screen
  is off, when the double tap may wake the device, and reports the double tap
  as KEY_WAKEUP: the low power operating mode (0x31 0x01, with its echo), the
  wakeup gesture (0x39 0x02), and the double tap bit of the mode its gesture
  library ("sponge") reads (written at sponge offset 0 with 0xaa, then 0xc0 to
  notify it). A double tap then comes as a gesture event: EID 2, Samsung's
  feature, type 1, ID 1. Otherwise the controller is powered off with the
  screen.

- 2026-12-08 `6d5904a83` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Wake on a double tap**
  Link the touchscreen to its panel, so that it is powered off with it, or
  watches for a double tap, and make it a wakeup source, as on stock
  (stm,enable_settings_aot, Samsung's "double tap to wake").

- 2026-12-14 `cc2c7bdd7` **Input: fts1ba90a: Start again after a panel restart it missed**
  The panel's off and on each queue an update, and the work item may run once
  for both: it then sees the panel on, as before, and leaves the controller
  scanning, though the panel restarted under it. After that the controller
  senses nothing until the panel goes off and on again with an update in
  between, which matches touch dead after most boots and brought back by
  turning the screen off and on. Note when the panel went off, and when an
  update finds it on again with the controller still scanning in the normal
  mode, start the controller again.

- 2026-12-15 `77ff89ba6` **ANDROID: gts6lwifi: Input: fts1ba90a: Diagnostics for touch after boot**
  Touch is still dead after most boots (all but those after the charging
  screen), with no interrupt while touched. Screen off and on revives it: that
  takes the controller to its low power mode and back, and powers the panel
  off and on. Restarting the controller with the panel on doesn't. Log the
  driver's state changes, and add a write-only "diag" parameter that does one
  step to the running controller with the panel left as it is, to find which
  one revives it. Bring-up only, to be replaced by the fix.

- 2026-12-15 `fb4f8f1fa` **ANDROID: gts6lwifi: Input: fts1ba90a: Poll the event FIFO (temporary)**
  None of the diag steps revived touch after boot. So "poll", a new step,
  reads the controller's event FIFO for 3 s with the IRQ off, and logs up to
  20 of the events queued while the screen is touched. That tells a controller
  which reports nothing from an IRQ which never fires. Temporary: it goes with
  the other diag steps once touch after boot is fixed.

- 2026-12-15 `cf4880439` **Input: fts1ba90a: Name the supplies, and log state changes at debug level**
  Index the supplies by name rather than by number; log the controller's state
  changes at debug level, which dynamic debug can switch on; describe the
  calibration and the panel-restart check by what they guard against; note
  that the device ID check accepts either byte, as Samsung's driver does. With
  the logging change undone, the object code is identical to before.

- 2026-12-15 `48fe04bf6` **Input: fts1ba90a: Add Samsung's game mode**
  The controller has a game mode, in which it reports touches more quickly at
  the cost of more power: Samsung's driver sets it (function 0x11 of command
  0xc1) when its software asks, while a game is in front, and LineageOS's
  touch HAL uses the same command for its high touch polling rate.

- 2026-12-20 `aab151fca` **drm/panel: samsung-amsa05rb06: Stay off at least a second**
  After most boots the touchscreen senses nothing, interrupts or events, until
  the screen has been off and on. Android starts its display at about 12 s
  into the boot, and the panel is then off for 0.4 s or less, which doesn't
  help; a screen off and on of 0.75 s or more always does, even with the
  touchscreen controller left in its low power mode meanwhile. The controller
  senses through the panel, and the panel's power cycle is what it needs.

- 2026-12-22 `50a13d26f` **Input: fts1ba90a: Keep the controller on while following a panel**
  Android starts its display before it opens the input device, so the
  controller was off as the panel powered on. Keep it on whether the input
  device is open or not. It didn't revive touch after boot.

- 2026-12-22 `5db798727` **drm/panel: samsung-amsa05rb06: Repeat the touchscreen's sync setting**
  Touch after boot needs something from the panel, and one of the panel's
  settings is for the touchscreen: the first command after its reset. Send it
  again once the panel is on, and log what the panel had (temporary).

- 2026-12-22 `100be5967` **Input: fts1ba90a: Wait for the panel before starting the controller**
  The driver set everything up, found the panel missing, undid it, and did it
  again later.

- 2026-12-22 `6f24721ba` **drm/panel: samsung-amsa05rb06: Don't read the panel after later power-ons**
  The setting for the touchscreen is now only written, not read back and
  logged. See display.md.

- 2026-12-24 `0606b7404` **Input: fts1ba90a: Drop the diag parameter**
  The module parameter that ran single steps on the controller. It helped find
  why touch was dead after the boot, which is fixed.

- 2026-12-27 `2177e91db` **Input: fts1ba90a: Recover from lost events and controller errors**
  A contact could stay down until the panel was next switched off when its
  release was lost, to a failed read or a full event queue. The controller's
  error reports were ignored.

- 2026-12-27 `1bbb18c2e` **dt-bindings: input: touchscreen: st,fts1ba90a: Add power-supplies**
  The supply of the port that a charger's noise comes from.

- 2026-12-27 `034e2475c` **Input: fts1ba90a: Tell the controller about a charger**
  As Samsung's driver, on each change of the supply, and each time the
  controller starts to scan.

- 2026-12-27 `ece84cad6` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Tell the touchscreen of a charger**
  The MUIC's supply.

- 2026-12-27 `a5a860cf1` **Input: fts1ba90a: Report palms as such**
  A hand resting on the screen, as while writing with the S Pen, came through
  as touches.

- 2026-12-28 `d239c159a` **Input: fts1ba90a: Time events by their interrupt**
  Android predicts and smooths movements by these times.

- 2026-12-28 `9994a30b1` **Input: fts1ba90a: Clear the game mode after the low power mode, too**
  It stayed on when a game ended with the screen off.

- 2026-12-28 `e10927d7e` **Input: fts1ba90a: Tell the controller about an external display**
  As stock's software does, against the noise.

- 2026-12-28 `9a3650ffd` **Input: fts1ba90a: Add a glove mode**
  Off by default.

- 2026-12-28 `ba6c75938` **Input: fts1ba90a: Report single taps with the panel off, if asked to**
  For Android's "Tap to check tablet".

- 2026-12-30 `fb9f18483` **Input: fts1ba90a: Don't lift contacts that have no event**
  A palm's events ended the finger's touch next to it.
