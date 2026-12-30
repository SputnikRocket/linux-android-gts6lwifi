# Display

The AMSA05RB06 AMOLED (an Anapass ANA38401 DDI), 2560x1600 over two DSI links
in command mode, with its own panel driver: Samsung's power sequence and
register writes, Samsung's 256 brightness levels with its smart dimming
computed from the panel's calibration, the high brightness mode up to 500
nits, the DDI's colour engine (an sRGB mode by default, Samsung's other modes
at run time), and a manual sunlight boost. The DPU takes over from the
bootloader's splash: the display clock is left running at registration, and
the bootloader's refresh is stopped and its pipes unstaged before the IOMMU
attaches. The white bars at boot are gone, and so are the SMMU faults of that
handover (none with build 161), which the rainbow stripes came with: the
splash buffer is mapped one to one in the display's IOMMU, as stock maps it. A
first attempt mapped it before the IOMMU's domain was attached, which fails,
and stopped the display from starting; now it is mapped right after, and a
failure only logs a warning. DisplayPort out is under USB-C.

From the review of the driver against stock's, all to be tested: white
corrected for each panel, stock's limit on the current of bright pictures
(ACL), and a restart of the panel when it reports an error.

The planes of the display controller convert colours, each for its own window:
YUV by the encoding and range that it has (BT.601, BT.709 or BT.2020, all of
which were shown as limited range BT.601 before), and anything else through DRM's
colour pipelines (`COLOR_PIPELINE`). The planes for video have a matrix, a
table of 256 entries and a 17x17x17 cube, enough to tone-map HDR; the others
have a table, a matrix and a table. The AOSP tree's composer uses them. The
hardware isn't documented: how the tables are read is from Qualcomm's driver.
Pictures of 10 bits are dithered to the panel's 8. The colours are right on the
tablet (build 181).

Open: the circles that show touches (Developer options) had a white square
around them on build 181 when a plane showed them, not when the GPU drew them.
Reading the code found no wrong setting, so the AOSP tree has the GPU draw them
for now. To look into it, with `vendor.hwc.drm.compose_cursor_with_gpu` at 0 and
a finger on the screen, read `state` and `kms` (the registers, with those of the
colour blocks) in `/sys/kernel/debug/dri/1`.

Left out: reading the screen back while it is shown (concurrent writeback),
as Android's screenshots and recordings are drawn by the GPU whatever the
display controller can do. HDR10+'s metadata, as Android's tone mapping makes
no use of it. Other refresh rates: the panel has 60 Hz only.

With an external display on, the panel's frames were cut off now and then, as
the display engine's pipes moved between the two displays. The DSI hosts then
stayed stuck: brightness changes stalled the display, the picture could be
shifted, and the first switch on after a screen off stayed dark. A pipe now
waits for its last user, the DSI hosts are reset after a cut frame, and a
panel that doesn't take the command to switch off counts as off (all to be
tested).

The panel must only be read early after a boot. Once it has been off for a
while, it takes commands but answers no reads, and the picture on its left
half, which has the DSI link that was read from, stays frozen until the next
power-on. Why isn't known. The driver reads the calibration at the first
power-on, or the second, and nothing later. The freeze is gone.

Android was told that a frame was on the panel before it was, and at a time
that followed the driver rather than the panel. The driver now goes by the
panel's TE signal for both, and fewer frames are late. It matters for how
SurfaceFlinger times frames.

The panel's mode is stock's 60 Hz, though it refreshes by its own oscillator,
at 60.39 Hz. Android measures that from the vblanks. With 60.39 Hz in the
mode, it would draw at 30 frames per second: its limit is 60, as a whole
number.

See also: the AOSP tree's bringup-notes/display.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `91f8f8fe9` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Clarify DTB selection and splash comments**
  Say how the bootloader actually matches the base DTB (by SoC ID, with board-
  id <0 0> accepted as a default, the board being matched on the dtbo
  partition), and that splash updates only show if the bootloader leaves the
  command-mode panel in auto-refresh. Comments only; the DTB is unchanged.

- 2026-11-25 `29ecf5fb7` **dt-bindings: display: panel: Add Samsung AMSA05RB06**
  Document the Samsung AMSA05RB06, a 2560x1600 command mode AMOLED panel with
  an Anapass ANA38401 driver IC that is driven over two DSI links, as used in
  the Samsung Galaxy Tab S6.

- 2026-11-25 `88e1a411b` **drm/panel: Add Samsung AMSA05RB06 (Anapass ANA38401) panel driver**
  Add a driver for the 2560x1600 AMOLED panel of the Samsung Galaxy Tab S6
  (SM-T860), based on Samsung's downstream driver and panel dtsi: command mode
  over two bonded DSI links, 4 lanes each, 60 Hz; per link the mode is the
  stock 1280x1600 timing at 898 Mbps/lane. Commands go over the first link
  only (Samsung's "cmds-unicast").; Anapass power sequence: supplies on,
  LP-11, reset (70 ms), wait for TCON_RDY, init sequence in HS, then Display
  On no earlier than 220 ms after reset.; brightness via the AMOLED off ratio,
  with the gamma fixed at the panel's 360-nit calibration. The AOR range is
  limited to the values Samsung's own tables use (0x00e at 360 nits, 0x18d at
  2 nits).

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

- 2026-11-25 `1e22b944c` **ANDROID: gts6lwifi: Add a splash-only diagnostic build and a readable console font**
  The first boot on hardware shows the bootloader screen, then briefly white
  bars, then goes black. The bars are most likely the kernel log on the splash
  framebuffer in an 8x16 font, which at 2560x1600 is too small to read. The
  blackout then fits the display takeover: dispcc reprograms both display PLLs
  at probe, and the DSI hosts and panel driver reinitialize the panel, which
  then does not come back. A crash would look the same.

- 2026-11-25 `0e32f20fe` **drm/panel: samsung-amsa05rb06: Report the power-on milestones**
  The display driver binds and the panel driver logs no error, yet the screen
  only shows partial frames. Log when the panel is initialised and switched
  on, and, at debug level, how long TCON_RDY took after reset, to tell a panel
  that never got there from frames that never complete.

- 2026-11-25 `6b7c9b172` **drm/panel: samsung-amsa05rb06: Send global parameters as DCS long writes**
  With drm.debug on, the DPU and both DSI links report every command mode
  frame as done, with no DSI errors, yet the panel shows black after display
  on. Our init sends each global parameter write (0xb0 <offset>, 0xb2 <value>)
  as two DCS short writes, because mipi_dsi_dcs_write_buffer() picks a short
  packet for two bytes.

- 2026-11-25 `77ccc82eb` **ANDROID: drm/panel: samsung-amsa05rb06: Add bring-up switches**
  Sending the global parameters as long writes changed what the panel shows,
  so the DDI takes our commands now, but there is still no correct picture
  while the display engine reports every frame done. Add three module
  parameters, each testing one remaining difference from the stock driver, to
  try them from the kernel command line without a rebuild each: handover: on
  the first power-on, keep the panel as the bootloader left it, with no reset
  and no commands, and just send it frames. This tells a problem in our power-
  on and init from one in the pixel data path.; clock_noncontinuous: let the
  clock lane rest in LP-11 between transfers.

- 2026-11-25 `bbd01981a` **ANDROID: gts6lwifi: Turn drm_debug into a display_test workflow option**
  Make the display bring-up option a choice: drm_debug as before, or one of
  the panel driver's bring-up switches on the command line, so each can be
  built side by side (the artifacts get the option as a suffix). It replaces
  the drm_debug boolean rather than adding an input: the workflow is at the
  ten inputs workflow_dispatch has long allowed.

- 2026-11-25 `63c8dd8a4` **ANDROID: drm/panel: samsung-amsa05rb06: Log the panel's own status**
  The panel goes black even when it is left as the bootloader set it up and
  only sent frames, while the display engine reports every frame done. Ask the
  panel what it thinks: for 30 s after Display On, read its power mode, signal
  mode, count of DSI packets received with errors and diagnostic result, its
  IDs once, and the levels of TCON_RDY and of its error flag (ERR_FG, its ESD
  detect output, now an optional GPIO), and log them. On by default during
  bring-up (status_log).

- 2026-11-25 `f54a82bfe` **dt-bindings: display: panel: samsung,amsa05rb06: Add the error flag GPIO**
  The Anapass ANA38401 display driver IC has an ERR_FG output that signals
  errors it detects, such as an electrostatic discharge upsetting it. Describe
  it, optionally.

- 2026-11-25 `86e17f13e` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the panel's error flag**
  The panel's ERR_FG output goes to PM8150 GPIO 1, falling on an error, as in
  the stock device tree (samsung,esd-irq-gpio1). Add it, and mark the PM8150
  GPIOs the application processor does not own (2, 5 and 8, qcom,gpios-
  disallowed in the stock tree) as reserved.

- 2026-11-25 `efb78db2f` **ANDROID: misc: gts6lwifi-diag: Probe for the panel's TE signal**
  The display engine finishes every command mode frame at about 30 per second,
  which is what the tear check gives when the panel's TE pulses never arrive:
  the read pointer then runs to twice the frame height before it wraps. With
  gts6lwifi_diag.te_probe=1, sample the read pointer of both pingpong blocks
  for 100 ms a few times during the boot, while the display engine is powered,
  and log the frame count and the range of its line counter: with TE it stays
  within one frame.

- 2026-11-25 `aca79f04d` **ANDROID: drm/panel: samsung-amsa05rb06: Keep status reads out of the first modeset**
  With the status reads, the display never finished probing (the DSI hosts
  stayed unbound, and storage and USB, waiting behind it in deferred probe,
  never came up). The first read went out 20 ms after Display On, from a work
  item, while the first modeset was still going, and the MSM DSI host does not
  keep a read's bus turnaround clear of command mode frames. Read once,
  synchronously, right after Display On, before the first frame is sent, and
  the rest from 5 s on, well after probe. Make it opt in (status_log), and
  have the workflow's log-saving builds turn it on.

- 2026-11-25 `066424677` **drm/msm/dpu: Disable autorefresh on every command mode interface**
  dpu_encoder_phys_cmd_enable_te() turns off autorefresh, which a bootloader
  leaves on to keep its splash screen refreshed, before the first kickoff. It
  does so for the master physical encoder only. With a bonded (dual DSI)
  command mode panel, as on the Galaxy Tab S6, the bootloader drives both
  interfaces with autorefresh, so the slave's stays on: it keeps sending
  frames of its own, out of step with the driver's.

- 2026-11-26 `62ace6572` **drm/msm/dsi: Optionally start the continuous HS clock at the first command**
  With a continuous clock, the host forces the clock lane into HS when it is
  powered on, before the panel is prepared. The Anapass DDI of the gts6lwifi
  panel wants the clock lane in LP-11 while it comes out of reset, and the HS
  clock only once it signals TCON_RDY; Samsung's driver starts the continuous
  clock after that. Add a bring-up switch, msm.dsi_defer_hs_clock, that keeps
  the clock lane out of HS at power on and forces it into HS just before the
  first transfer (on both links of a bonded pair), or at the bridge's enable
  for a panel that is sent no commands.

- 2026-11-26 `717500543` **dt-bindings: display: msm: dsi-controller-main: Add qcom,defer-continuous-clock**
  Some panels must come out of reset with the clock lane in LP-11 and need the
  continuous HS clock only afterwards, which the DSI controller cannot know:
  describe that with a property.

- 2026-11-26 `b03368e79` **drm/msm/dsi: Defer the continuous clock where the DT asks for it**
  Start the continuous clock at the first command on DSI hosts with
  qcom,defer-continuous-clock, as msm.dsi_defer_hs_clock does for all of them.
  On the gts6lwifi's Anapass DDI that is what makes the panel work: with it,
  the panel sends TE and shows the picture, where it otherwise raised its
  error flag right after Display On and stayed dark.

- 2026-11-26 `1d1703954` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Defer the DSI continuous clock**
  The panel's Anapass DDI must come out of reset with the clock lane in LP-11
  and needs the continuous HS clock only once it signals TCON_RDY, as in
  Samsung's power sequence for it. Set qcom,defer-continuous-clock on both DSI
  hosts.

- 2026-11-26 `78dad04b9` **drm/panel: samsung-amsa05rb06: Set a colour mode**
  Without its colour engine (Samsung's mDNIe) set up, the DDI shows sRGB
  content in the panel's native wide gamut, too saturated and too contrasty.
  Send Samsung's tables for the UI at every power-on, as its driver does after
  Display On. The screen_mode parameter picks one: natural (sRGB) by default;
  auto, the stock default ("Vivid" in Samsung's settings); standard, dynamic
  or movie; or off, which leaves the DDI as it comes out of reset. It is read
  at each power-on, so a new value takes effect when the screen next comes on.

- 2026-11-26 `050ed8458` **drm/panel: samsung-amsa05rb06: Default to Samsung's default colour mode**
  On the tablet, natural, standard and dynamic all came out with a warm tint,
  and auto, movie and off looked the same as each other. The tint is the sRGB
  modes' white point, which Samsung's driver corrects for each panel from its
  measured colour coordinates; this driver does not read those. Default to
  auto, Samsung's own default ("Vivid").

- 2026-11-26 `18e1ef14a` **drm/panel: samsung-amsa05rb06: Add an sRGB mode with the panel's white point**
  On the tablet, auto (Samsung's default) shows colours too saturated, with
  whites that look right; natural, Samsung's sRGB mode, fixes the colours but
  tints the screen warm: its white point is a base for the correction
  Samsung's driver makes for each panel from its measured colour coordinates.
  auto's gamut mapping is the identity, so it is the panel's native wide
  gamut. Add natural_cool, natural's sRGB gamut with auto's white point, and
  make it the default.

- 2026-11-26 `c3aa73c9a` **drm/panel: samsung-amsa05rb06: Read the panel only from the status work**
  With status_log=1, the boot hung at the bootloader's splash, while the same
  kernel booted without it: the IDs, status and calibration were read from
  .enable, and the first .enable runs inside this driver's probe
  (mipi_dsi_attach() makes the MSM driver bind and do the first modeset).
  Reads there have kept the probe from finishing before. Do all the reads from
  the status work instead, starting 5 s after Display On.

- 2026-11-26 `8f6ce5bc5` **drm/panel: samsung-amsa05rb06: Add the stock calibration's sRGB mode**
  The stock vendor partition has Qualcomm's display calibration for this panel
  (QDCM), whose default mode is sRGB: an sRGB decode, a 3D LUT in linear
  light, and an sRGB encode, in the display engine. Its grey axis is the
  identity, so it does not change the tone curve; it only maps sRGB's
  primaries onto the panel's wide gamut, keeping them brighter than Samsung's
  own natural mode does (red to 239/57/40 against natural's 194/28/36).

- 2026-11-26 `9c0080466` **drm/panel: samsung-amsa05rb06: Use the gamma from the panel's calibration**
  The panel's dark greys looked crushed at every brightness. Samsung's init
  commands carry a placeholder gamma (0x80 for every grey point), which its
  driver replaces right after with one computed from the panel's factory
  calibration (MTP, 0xd8 at offset 0x5a): with the gamma offset index at 4,
  the DDI does not add the calibration itself. This driver kept the
  placeholder, so the panel ran uncalibrated. This one's offsets for its
  darkest grey points are large (+62, +87 and +93 for red's V11, V23 and V35),
  which is the shadows it was missing.

- 2026-11-26 `bc7b71d21` **drm/panel: samsung-amsa05rb06: Add Samsung's smart dimming**
  With the panel's calibrated gamma, the picture is right at 360 nits, but
  dimmed with the AOR alone it turns the greys red at mid brightness and black
  at the bottom. Samsung's driver gives each of its 65 brightness levels a
  gamma computed from the panel's calibration (MTP) for gamma 2.15 below 360
  nits, with corrections for each level, and its own AOR and ELVSS: down to
  about 250 nits it dims with the gamma alone.

- 2026-11-26 `3b35d24e1` **drm/panel: samsung-amsa05rb06: Dim between Samsung's brightness levels**
  With each brightness set as Samsung's level at or below it, the slider moved
  in 65 visible steps. Samsung's driver interpolates between them: where it
  dims with the gamma alone ("S dimming"), with the brighter level's gamma and
  ELVSS and an AOR that brings that level down to the brightness asked for. Do
  that between every two levels. Light is emitted for the part of the frame
  the AOR leaves, so the AOR follows from the brighter level's: from 0 to 360
  nits, it stays within the levels' range (14 to 397), and the brightness
  comes within 0.35% of the one asked for, rising with it.

- 2026-11-26 `4c027b168` **drm/panel: samsung-amsa05rb06: Count brightness in tenths of a nit from 2 nits**
  The backlight device counted whole nits from 0, and values below the panel's
  2 nit minimum were clamped to it. Android's brightness 0.0 is the dimmest
  the screen goes while on, and its slider maps its position to linear
  brightness on an HLG curve, so the first eighth of the slider gave 0 to 2
  and did not change the brightness at all. In whole nits a step is also 7% at
  15 nits and 3% at 30, which shows while dragging the slider, where the AOR
  can do about three times finer.

- 2026-11-26 `3d2307ecc` **drm/panel: samsung-amsa05rb06: Step the AOR linearly where Samsung does**
  Between two of Samsung's levels, the driver scaled the brighter level's AOR
  to the brightness asked for, as if the light were in proportion to the units
  of the frame left lit. Samsung's tables say it is not: from 2 to 68 nits
  every level's gamma is for 112 nits, and level 2 lights 3 of the 400 units,
  3/400 of 112 nits being 0.84, not 2. Scaled that way, the brightness jumps
  at each level below about 20 nits (by up to a quarter at 2 to 3 nits) and
  then rises slowly to the next.

- 2026-11-26 `369c26478` **Revert "drm/panel: samsung-amsa05rb06: Step the AOR linearly where Samsung does"**
  This reverts commit 3d2307ecc0fd40a1d2b3161b21901e33df9d6828.

- 2026-11-26 `867e13111` **drm/panel: samsung-amsa05rb06: Count the AOR's frame as 404 units**
  Between two levels, the AOR is scaled from the brighter level's by the light
  emitted, which goes with the part of the frame left lit. The driver took the
  frame as 400 units of 4 lines, the panel's 1600 lines. Samsung's
  interpolation for this panel counts 2 more units each for the front and back
  porches, 404 in all, and it fits Samsung's tables: from 2 to 68 nits every
  level's gamma is for 112 nits, and level 2 lights 7 units of 404 (1.94
  nits), where 3 of 400 would be 0.84.

- 2026-11-26 `c5247097d` **drm/panel: samsung-amsa05rb06: Add a switch for the AOR's middle byte**
  Below about 20 nits, one unit of the AOR is a visible step in brightness
  (14% at 2 nits, 3% at 10), and the driver cannot step finer. The AOR command
  carries a middle byte that Samsung's driver always sends as 0, and the AOR
  read back from 0x89 is 3 bytes as well. Add aor_mid, to send other values
  and see on the panel whether the byte holds finer bits of the AOR.

- 2026-11-26 `e927e3cbc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Don't make the splash wait for PM8150**
  The splash framebuffer listed the panel's VDDIO, vreg_l14a_1p8, as a supply,
  so simpledrm, and the kernel log on the splash with it, waited for the
  PM8150 regulators. One kernel build hangs early with those regulators never
  bound, which also keeps the storage, USB and the display from probing: the
  splash then stays as the bootloader left it, and its log is lost with
  nowhere to go. The LDO is always on, so the framebuffer doesn't need to hold
  it; drop it from the node, so that the log shows on the splash whatever the
  PMIC regulators do.

- 2026-11-26 `2a9a6a923` **Revert "drm/panel: samsung-amsa05rb06: Add a switch for the AOR's middle byte"**
  This reverts commit c5247097db868fde075539ccfd3f32dc9b64ab90.

- 2026-11-30 `f411e9370` **drm/panel: samsung-amsa05rb06: Drop the bring-up switches**
  The panel works with its calibrated gamma and Samsung's smart dimming, so
  drop the module parameters that only served the bring-up (mtp_gamma,
  smart_dimming, handover, clock_noncontinuous, stock_init, status_log), the
  code behind them (the hand-over from the bootloader's display, the stock
  init sequence, the periodic status log, the err-fg GPIO) and the register
  dump at calibration. The messages that only served the bring-up become debug
  ones.

- 2026-11-30 `9043570a0` **drm/panel: samsung-amsa05rb06: Rewrite the smart dimming**
  The smart dimming was Samsung's code as it was: about 2200 lines with the
  same computation written out for each colour and each point, dead code (the
  360-nit gamma it computed and then replaced, its gamma 2.2 coefficients),
  state in static variables, packed structures read through misaligned int
  pointers, and 12 errors from checkpatch.

- 2026-11-30 `a19b08778` **drm/msm/dsi: Drop the parameter that deferred the HS clock everywhere**
  The panel that needs its continuous HS clock deferred asks for it in the DT
  (qcom,defer-continuous-clock), so the module parameter that did the same for
  every DSI host, to try it out, is no longer needed. Move the explanation to
  where the property is read, and make the message when the clock starts a
  debug one.

- 2026-12-07 `30912bfa0` **drm/panel: samsung-amsa05rb06: Switch the display on after the first frame**
  Display On went out from the enable callback, before the host had sent a
  frame, so until the first one arrived, the panel showed whatever its memory
  held after the power-on. That is likely the white bars seen at boot and on
  the off-mode charger's screen.

- 2026-12-07 `ac1a42ecd` **drm/panel: samsung-amsa05rb06: Power the panel off before its first power-on**
  The touchscreen sensed nothing after a boot (it raised no interrupt at all)
  until the screen had gone off and on once; after a forced restart, which
  powers everything off, it worked right away. The screen going off and on
  powers the panel off and on, while the touchscreen keeps running. At boot,
  the panel is still on from the bootloader, and the driver only resets it.
  Power it off once first, so that the first power-on is like every later one.

- 2026-12-07 `0fc7c9773` **drm/panel: samsung-amsa05rb06: Use Samsung's 256 brightness levels**
  The backlight device counted tenths of a nit from 2 to 360 nits, 3581 steps,
  and dimmed between two of Samsung's 65 levels with an AOR of its own,
  rounded so that the brightness never went down. That gave steps stock
  doesn't have, most of them at the bottom, where they didn't work well.

- 2026-12-07 `dddbd1230` **drm/panel: samsung-amsa05rb06: Switch the bootloader's panel off first**
  The driver held the panel in reset from the probe, while it still showed the
  bootloader's splash, until its first prepare powered it off: the panel
  showed white bars in between, at every boot. Leave it out of reset at the
  probe, and at the first prepare switch it off as a screen off does (Display
  Off, Sleep In) before the reset and power off. Keep it off for 1 s rather
  than 100 ms: with 100 ms the touchscreen, which only senses once the panel
  has been off, worked after cold boots and the charging screen but not after
  restarts.

- 2026-12-07 `7d86ea903` **drm/panel: samsung-amsa05rb06: Keep the bootloader's panel powered until switched off**
  The first power-on switches the bootloader's panel off and powers it off
  before starting it, so that it starts from off. Until then, the panel's
  supplies were left as the bootloader set them, without a user, and the power
  off only held when no one else had them: the I/O supply was always on, and
  the touchscreen's controller shares it.

- 2026-12-07 `44628848c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Switch the panel's I/O supply off with it**
  L14A, the panel's I/O supply and the touchscreen controller's, was always
  on, so that the bootloader's splash stayed up even without the display
  drivers. Neither chip then started from off after a restart: after restarts,
  the touchscreen sensed nothing until the screen had gone off and on, while
  cold boots were fine. Have it on from the bootloader only, as stock does
  (regulator-boot-on, with the panel's and touchscreen's drivers as its
  users), so that it goes off when both are off.

- 2026-12-08 `56ec99b84` **drm/panel: samsung-amsa05rb06: Note the white bars' cause**
  The splash framebuffer held the panel's power supply until the display
  driver took over, and released it before the panel's first power-on: with no
  other user, that cut the lit panel's power, which is when the white bars
  showed, at every boot and on the off-mode charger, between the bootloader's
  image and the first console text. Taking the supplies at probe, for the
  touchscreen's sake, also keeps them on then. Say so where they are taken.

- 2026-12-08 `b693c3afa` **drm/panel: samsung-amsa05rb06: Take the bootloader's panel over without powering it off**
  At its first prepare, the driver sent the bootloader's panel Display Off and
  Sleep In, then held it in reset and cut its supplies for a second before the
  power sequence. The white bars stayed up for all of that second, at every
  boot: the panel never went dark, so it didn't take the commands, and held in
  reset while lit, it shows white bars. Where the probe held the supplies, the
  cut switched off the I/O supply too (LDO14A), which the touchscreen's
  controller shares, and touch was dead after every boot. Keep the supplies
  the probe took through the first prepare, and go from the bootloader's panel
  straight into the power sequence.

- 2026-12-08 `bbff936d0` **drm/panel: samsung-amsa05rb06: Add the high brightness mode**
  Stock goes on above 360 nits into the panel's high brightness mode, to 500
  nits in 8 steps, for its platform levels 268 to 355. Do the same: read the
  DDI's gamma for 500 nits (register D4, at offset 0x5b) and its ELVSS
  settings for HBM on (D8, at 0x81) and off (D2, at 0x70) with the
  calibration, interpolate each step's gamma between the 360 nit gamma and the
  HBM one (plus the calibration's offsets) as Samsung's driver does, and send
  each step with the lowest AOR and its own ELVSS. The backlight device now
  counts to 355; 256 to 267 stay at 360 nits, as on stock.

- 2026-12-14 `81ac2ff6e` **drm/msm/dpu: stop a bootloader's autorefresh before attaching the IOMMU**
  A bootloader can leave a command mode panel refreshed from its splash
  framebuffer: autorefresh keeps the DPU fetching that memory and sending the
  panel a frame at every TE, and simpledrm, bound to the same memory, draws
  into it. When the DPU driver attaches its IOMMU address space, those fetches
  start to fault, and the panel is sent garbage until the first commit sets
  the pipes up again. On the Galaxy Tab S6 (SM8150, dual DSI command mode
  panel): arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402,
  iova=0x9c43c000, fsynr=0x7f0021, cbfrsynra=0x800, cb=12

- 2026-12-14 `80977635f` **drm/panel: samsung-amsa05rb06: Start at the top of the normal range**
  Until the system sets a brightness, have the panel take level 255, the top
  of its normal range: 360 nits, the brightest gamma short of the high
  brightness mode, rather than stock's framework default of level 125 (162
  nits), for what the boot shows after the panel's first power-on in the
  kernel.

- 2026-12-14 `becee67e6` **ANDROID: gts6lwifi: drm/msm/dpu: Log the bootloader's pipes**
  After a frozen boot, one half of the panel sometimes shows the console
  heavily slanted before the DPU driver takes over: the bootloader's pipe for
  that half then fetches the splash framebuffer with another stride, size or
  format than simpledrm was given (2560x1600, 10240 bytes a line, 32 bits a
  pixel). Our panel mode isn't in use yet at that point. Log each pipe the
  bootloader left fetching (address, source and output rectangles, stride,
  format) at the handover, to compare a normal boot with such a boot.

- 2026-12-15 `0fdc4b232` **clk: qcom: dispcc-sm8250: Leave the MDP clock running at registration**
  The shared RCG ops park the RCG on XO when the clock registers. The MDP
  clock's RCG drives the bootloader's display, which keeps refreshing a
  command mode panel until the display driver takes over: parked at 19.2 MHz,
  the display engine can't feed the DSI link, and the panel fills with what it
  gets. On the Galaxy Tab S6 (SM8150) that showed as white bars on most boots,
  from early in the boot until the display driver took the panel over.

- 2026-12-15 `3d49b7f8d` **drm/msm/dpu: unstage a bootloader's pipes before attaching the IOMMU**
  Stopping a bootloader's autorefresh before the IOMMU address space is
  attached wasn't enough on the Galaxy Tab S6 (SM8150): once its display clock
  was no longer parked at registration, a frame still started about 70 ms
  after the stop. Its pipes then fetched the bootloader's framebuffer through
  the new address space, which faulted ("Unhandled context fault" on the
  display's stream IDs, at the framebuffer's addresses), and the panel showed
  coloured stripes until the first commit.

- 2026-12-15 `c70d981d0` **drm/panel: samsung-amsa05rb06: Use scoped cleanup, and tidy comments**
  The calibration work takes its lock with guard(), and the dimming
  computation frees its scratch buffer with __free(kfree), in place of goto-
  based cleanup; amsa05rb06_wait_tcon_ready() returned 0 whatever happened, so
  it now returns nothing; the take-over comment explains the white bars and
  the shared I/O supply by what happens. The core object's code is unchanged,
  and the dimming code computes identical gamma tables for 3000 random
  calibrations.

- 2026-12-15 `c602cdc89` **drm/msm/dpu: Tidy the bootloader handover helpers**
  - dpu_hw_ctl_boot_unstage() takes each mixer's flush bit from
  dpu_hw_ctl_update_pending_flush_mixer(). It no longer keeps a copy of the
  table, which also covers LM_6 and LM_7 now. It moves below that helper;
  dpu_hw_pingpong_boot_autorefresh() moves above the kernel-doc of
  dpu_hw_pingpong_init(), which it had split from its function. That fixes the
  W=1 kernel-doc warnings; The dump of the pipes a bootloader left fetching is
  logged at KMS debug level, and its comment says what it is for.

- 2026-12-15 `12c23152a` **drm/msm/dp: Take no more lanes than the PHY has**
  A USB-C PHY gives DisplayPort fewer lanes than the controller has while it
  shares the connector with USB 3. Ask the PHY, through phy_validate(), when
  the sink's capabilities are read, so that the modes are checked and the link
  trained for the lanes there are. A PHY without a validate operation is taken
  to have them all, as before.

- 2026-12-16 `b441b7a1d` **drm/panel: samsung-amsa05rb06: Switch the colour mode at run time**
  The colour mode of the display driver IC (Samsung's mDNIe) was a module
  parameter, applied each time the panel was switched on, so userspace
  couldn't offer a choice of colour modes.

- 2026-12-16 `c02567df3` **drm/panel: samsung-amsa05rb06: Add a manual sunlight boost**
  The panel's high brightness mode, up to 500 nits, is reached only from the
  levels above 255, which Android's display manager uses in bright light with
  automatic brightness on. With it off, outdoors, the panel stayed at 360
  nits.

- 2026-12-20 `aab151fca` **drm/panel: samsung-amsa05rb06: Stay off at least a second**
  After most boots the touchscreen senses nothing, interrupts or events, until
  the screen has been off and on. Android starts its display at about 12 s
  into the boot, and the panel is then off for 0.4 s or less, which doesn't
  help; a screen off and on of 0.75 s or more always does, even with the
  touchscreen controller left in its low power mode meanwhile. The controller
  senses through the panel, and the panel's power cycle is what it needs.

- 2026-12-21 `4854e744f` **drm/msm: Map the IOMMU's direct regions into the display's address space**
  A bootloader may leave the display fetching from its splash framebuffer when
  the DPU's IOMMU domain is attached. The domain doesn't map that memory: the
  fetches still in flight fault ("Unhandled context fault"), and the panel
  shows garbage, as on the Galaxy Tab S6 (SM8150), where ten context faults
  and a screen of coloured stripes follow every boot about 40 ms after the
  driver stops the bootloader's refresh. Qualcomm's driver maps the splash
  memory one to one before the domain takes effect.

- 2026-12-21 `68ee19b19` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Map the splash buffer for the display**
  The display may still fetch from the bootloader's splash buffer as its IOMMU
  domain is attached, which then faults and shows coloured stripes. Describe
  the buffer as the display subsystem's memory region, mapped one to one in
  its IOMMU, as stock maps it.

- 2026-12-21 `640535959` **Revert "arm64: dts: qcom: sm8150-samsung-gts6lwifi: Map the splash buffer for the display"**
  With the splash buffer a direct region of the MDSS, the display's IOMMU
  domain could no longer be set up, and the boot hung about 1.2 s in.

- 2026-12-21 `133020fd4` **Revert "drm/msm: Map the IOMMU's direct regions into the display's address space"**
  msm_iommu_new() mapped the direct regions before attaching its domain, but
  an arm-smmu domain has no page tables until attached: the map failed with
  -ENODEV, and the display's initialisation with it.

- 2026-12-21 `b69b99530` **drm/msm/dp: Handle a USB-C IRQ_HPD as one**
  Over USB-C, the sink's IRQ_HPD comes in an Attention message, which the
  Type-C controller's driver passes on as another "connected" hot plug
  notification. The controller's own HPD input may see no pulse: then
  hpd_notify() runs the whole plug handling again, rereading the EDID and
  signalling a hot plug, rather than checking the sink's requests and the
  link, as an IRQ_HPD asks, and as Qualcomm's driver does with the Attention.

- 2026-12-21 `9b53787fe` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Show the console from early in the boot**
  The splash framebuffer lists the panel's I/O supply, an LDO of the PM8150,
  whose regulators register only after the I2C peripherals have probed:
  simpledrm, and the kernel's console with it, waited until then, 1.3 s into
  the boot. A boot that fails before then leaves only the bootloader's splash,
  with nothing to read.

- 2026-12-21 `e51fc8ef7` **ANDROID: gts6lwifi: Show a panic's kernel messages on the screen**
  An oops restarts the tablet at once (panic on oops, with no panic timeout),
  and fbcon can't draw while the kernel panics. A crash early in the boot
  shows as the screen going black and the bootloader's splash coming back, and
  pstore doesn't keep the log over the restart.

- 2026-12-21 `7a02b12a0` **ANDROID: gts6lwifi: Set the display up again early in the boot**
  A small built-in driver that stopped the bootloader's refresh, and set the
  DSI, the display engine and the panel up from the start, for simpledrm,
  until the MSM driver took over a display that is off. Taken back below.

- 2026-12-21 `b3889b31e` **drm/msm/dpu: Drop the handover from a bootloader**
  With that, the MSM driver has no bootloader's display to take over. Taken
  back below.

- 2026-12-21 `c0c9f2151` **drm/panel: samsung-amsa05rb06: Start from a panel that is off**
  Nor has the panel's driver a lit panel. Taken back below.

- 2026-12-21 `3eb2388dc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Describe the early display setup**
  A node for that driver, in place of the framebuffer on the bootloader's
  splash. Taken back below.

- 2026-12-21 `1549fd694` **ANDROID: gts6lwifi: Build the MSM display driver as a module**
  The early display setup shows the kernel's console until Android loads it.
  Taken back below.

- 2026-12-21 `d68011781` **Revert "arm64: dts: qcom: sm8150-samsung-gts6lwifi: Describe the early display setup"**
  The early display setup goes, to keep the boot simple.

- 2026-12-21 `805cfb01b` **Revert "drm/panel: samsung-amsa05rb06: Start from a panel that is off"**
  The panel's driver finds the bootloader's panel lit again: it switches it
  off before the reset, or it shows white bars.

- 2026-12-21 `d2ecc12bf` **Revert "drm/msm/dpu: Drop the handover from a bootloader"**
  The display engine still refreshes the panel from the bootloader's
  framebuffer again as the MSM driver binds.

- 2026-12-21 `9d8f5ac48` **Revert "ANDROID: gts6lwifi: Set the display up again early in the boot"**
  It worked, but was a second display driver to keep, for the few seconds
  before the MSM driver.

- 2026-12-22 `b1b75d756` **drm/msm/dpu: Keep the sign of the colour matrix's coefficients**
  Negative coefficients counted as positive: Android's Boosted colours came
  out too bright and pinkish whenever the display engine composed the picture.

- 2026-12-22 `a58d6ddf7` **drm/msm/dpu: Wait for a pipe's last user before taking it over**
  A commit to one display could set up a pipe that the other one's commit had
  let go of on paper only, under the frame being sent from it.

- 2026-12-22 `e419f94a8` **drm/msm/dpu: Reset the DSI hosts after a frame that never completed**
  They waited for the rest of the frame for good, and took no commands.

- 2026-12-22 `6fc12804a` **drm/panel: samsung-amsa05rb06: Don't fail to switch off**
  An error there had DRM skip the next switch on.

- 2026-12-22 `a4cc18d6f` **iommu/arm-smmu-qcom: Keep the clients' ACTLR settings across a reset**
  The first suspend turned off the prefetching of the display's address
  translations, which stock keeps on.

- 2026-12-22 `3c5fe74ed` **interconnect: qcom: sm8150: Forward the display's urgency**
  The display asks for priority as its buffers run low; the multimedia NoC
  didn't pass that on to the memory, as stock sets it to.

- 2026-12-22 `e770a2930` **drm/msm/dpu: Use SM8150's own QoS LUT for pipes with a scaler**
  Stock has these pipes ask for priority sooner than the others.

- 2026-12-22 `5db798727` **drm/panel: samsung-amsa05rb06: Repeat the touchscreen's sync setting**
  See touchscreen.md.

- 2026-12-22 `99d7e1745` **drm/msm/dsi: Don't reset the controller during a transfer**
  The reset after an underflow could cross with a command to the panel, which
  left one of the two DSI controllers disabled: every frame then timed out,
  until the screen was off and on.

- 2026-12-22 `ad7d218af` **ANDROID: gts6lwifi: Build the MSM display driver in again**
  As a module it took over later in the boot, with the console's text garbled
  for a moment all the same, and the charging screen, which looks for a
  display once as it starts, came before it.

- 2026-12-22 `6f24721ba` **drm/panel: samsung-amsa05rb06: Don't read the panel after later power-ons**
  Reading the touchscreen's setting back, for the log, froze the left half of
  the picture whenever the screen came on after having been off for a while.

- 2026-12-24 `7317ae7ee` **drm/msm/dpu: Drop the logging of the bootloader's pipes**
  It was for finding out what the bootloader leaves on.

- 2026-12-24 `7bde77f78` **drm/panel: samsung-amsa05rb06: Don't cut a command sequence short**
  The command to switch the panel off could come between the two halves of a
  brightness or colour setting.

- 2026-12-24 `6fc621641` **drm/msm/dpu: Read the tear check's line counter for command mode**
  The time of a vblank, and of a commit's fence, was mostly the time the
  commit got to that point: the line counter that it came from only runs in
  video mode.

- 2026-12-24 `2e46fec58` **drm/msm/dpu: Complete a command mode commit when its transfer starts**
  Not at the kickoff, up to a refresh before the panel starts to show it.

- 2026-12-24 `a5669cd5d` **drm/msm/dpu: Offer each cursor plane to its own CRTC only**
  drm_hwcomposer logged a warning about a second cursor plane several times
  for each frame.

- 2026-12-24 `b9fad9d0f` **drm/panel: samsung-amsa05rb06: Give the mode the panel's refresh rate**
  60.39 Hz, as its TE has it, rather than 60. The DSI link's rate stays.

- 2026-12-24 `db1492cff` **drm/msm/dpu: Register planes with the CRTCs they are for**
  Without it, the cursor planes were still offered to every CRTC, and the
  warnings went on.

- 2026-12-24 `6e0a4a3c7` **drm/msm/dpu: Finish turning the vblank interrupt off with the CRTC**
  Stopping Android with a vsync wanted left the panel's TE interrupt off for
  good, and Android sluggish from then on: no vblanks, and one time for all
  frames.

- 2026-12-24 `3f1ca7772` **Revert "drm/panel: samsung-amsa05rb06: Give the mode the panel's refresh rate"**
  60 Hz again, within Android's own limits. The frames' times still follow the
  panel's TE.

- 2026-12-27 `d05f48f40` **drm/panel: samsung-amsa05rb06: Correct white for the panel**
  One of nine corrections, from the white point that Samsung measured in the
  factory. The same as Samsung's driver's for all coordinates.

- 2026-12-27 `ad505c615` **drm/panel: samsung-amsa05rb06: Limit the current of bright pictures**
  By up to 15%, once the average of 32 frames is above 60% of a white screen.
  It was off, as stock has it only in its gallery.

- 2026-12-27 `6e07207b0` **drm/panel: samsung-amsa05rb06: Restart the panel after an error**
  After a static discharge, the panel stayed dark or garbled until the screen
  was next switched off and on.

- 2026-12-27 `23d148550` **drm/msm: Map the IOMMU's direct regions into the display's address space**
  Right after the domain is attached, where the first attempt had it before.
  Not being able to map them is no longer an error.

- 2026-12-27 `afcd90b4d` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Map the splash buffer for the display**
  The device tree part of the first attempt again.

- 2026-12-28 `c7f1444c0` **drm/msm/dpu: Convert YUV with the encoding and range of the plane**
  All YUV was taken for limited range BT.601: HD video had slightly wrong
  colours when a plane showed it.

- 2026-12-28 `7feaa232d` **drm/msm/dpu: Add color pipelines to the planes of SM8150**
  For HDR and wide colour without the GPU.

- 2026-12-28 `5937929f0` **drm/msm/dpu: Dither for displays with 8 bits per color**
  Gradients of 10-bit pictures had steps.

- 2026-12-28 `b2b7945d9` **drm/panel: samsung-amsa05rb06: Tell how many bits the link has per color**
  8, by which the display controller chooses the dithering.

- 2026-12-28 `a4ea305e1` **drm/panel: samsung-amsa05rb06: Wait less before switching back on**
  0.75 s off, the shortest that was found to work, instead of 1 s.

- 2026-12-30 `5bf60d98b` **drm/msm/dpu: Add the color blocks to the snapshot**
  To find out why touch circles have a white square around them.
