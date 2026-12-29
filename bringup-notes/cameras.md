# Cameras

SM8150's camera subsystem (Titan 175: CSIPHY, CSID and IFE, with the lite
pair) is added to upstream's CAMSS driver, with its CCI controllers, the
camera clock controller, and the three sensors: the rear S5K3M5 (upstream's
driver) and ultra wide S5K5E9, and the front S5K4HA (a new driver for both).
All three probe. The AOSP tree's camera HAL, on libcamera, uses them.

See also: the AOSP tree's bringup-notes/cameras.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-12-14 `0061fed05` **dt-bindings: i2c: qcom-cci: Document the SM8150 CCI**
  SM8150 has two CCI controllers, CCI v2 like the other Titan SoCs. Its camera
  clock controller has no SOC AHB clock, so it takes the same five clocks as
  SC7280 and SM8250.

- 2026-12-14 `75b13b58b` **dt-bindings: media: Add the Qualcomm SM8150 CAMSS**
  SM8150's camera subsystem (Titan 175) has four CSIPHYs, two full CSID/IFE
  pairs and two lite pairs, at the SDM845 addresses plus a second lite pair.
  Unlike SDM845 each lite pair has its own clocks, and there is no SOC AHB
  clock.

- 2026-12-14 `db69912b5` **media: qcom: camss: Add SM8150 support**
  SM8150 (Titan 175) is SDM845's camera subsystem with a second lite CSID/IFE
  pair: the same CSID gen2 and VFE 170 blocks, and a CSIPHY v1.1 whose lane
  settings are SDM845's v1.0 settings, with 0x90 in each lane's first control
  register instead of 0x91, as in Qualcomm's downstream SM8150 table.

- 2026-12-14 `95d2b086b` **dt-bindings: media: i2c: Add Samsung S5K4HA and S5K5E9**
  The S5K4HA (8 MP, 4 lanes) and S5K5E9 (5 MP, 2 lanes) share a register map
  and a binding. Both run from a 19.2 MHz MCLK.

- 2026-12-14 `936af9c7f` **media: i2c: Add a driver for the Samsung S5K4HA and S5K5E9**
  A V4L2 sensor driver for two Samsung ISOCELL sensors with the same register
  map: the S5K4HA (8 MP, four lanes) and the S5K5E9 (5 MP, two lanes), both
  RAW10, from a 19.2 MHz MCLK.

- 2026-12-14 `36f7ebdf9` **arm64: dts: qcom: sm8150: Add the camera subsystem and CCI**
  Add the camera subsystem (CAMSS), with its four CSI ports, and the two CCI
  controllers with their pin states. CCI0 drives the GPIO 17-20 buses and CCI1
  the GPIO 31-34 buses. Each CCI clock runs at 37.5 MHz, which the CCI v2
  timings are for.

- 2026-12-14 `21a95467a` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Wire up the cameras**
  The Tab S6 has three cameras, wired as on stock: rear wide       S5K3M5
  CSIPHY0, CCI0 bus 0, MCLK0, reset GPIO 92 front           S5K4HA  CSIPHY1,
  CCI0 bus 1, MCLK2, reset GPIO 82 rear ultra wide S5K5E9  CSIPHY2, CCI1 bus
  0, MCLK1, reset GPIO 21

- 2026-12-14 `333eebffd` **ANDROID: gts6lwifi: config: Enable the cameras**
  Build in the camera clock controller, CAMSS, CCI and the S5K3M5 and
  S5K4HA/S5K5E9 sensor drivers. None of them loads firmware.

- 2026-12-14 `502327697` **media: i2c: s5k4ha: Name each sensor's subdevice after its model**
  The subdevice took the driver's name, so the S5K5E9's was "s5k4ha" too.
  Userspace reads the sensor model from the subdevice's name: libcamera picks
  its sensor helper and tuning file by it. Name each subdevice after its own
  model.

- 2026-12-15 `eb46e4513` **ANDROID: gts6lwifi: config: Build CAMSS as a module**
  Built in, the camera subsystem registered /dev/video0 to 15 before the video
  codec's driver, a module, loaded, which then got /dev/video16 and 17.
  Android's V4L2 Codec2 components (v4l2_codec2) only look for their devices
  among /dev/video0 to 9, so every video played on the software decoders.
  Build CAMSS as a module, which the AOSP tree loads after the video codec's.
  The sensors and CCI stay built in.

- 2026-12-15 `2cfb6be5e` **media: i2c: s5k4ha: Modernise the PM ops and the match data lookup**
  - Define the runtime PM ops with DEFINE_RUNTIME_DEV_PM_OPS() and pm_ptr(),
  in place of the deprecated SET_RUNTIME_PM_OPS(). A sensor left powered
  across a system suspend is now powered off for it, through
  pm_runtime_force_suspend(); Take the model from device_get_match_data();
  Give subdevice finalisation an error message of its own. It repeated the
  media pads' message; Log the sensor's detection at debug level.

- 2026-12-21 `2ac857e54` **media: i2c: s5k3m5: Report the pixel array and each mode's crop**
  The crop rectangle reported the mode's width as its height, and the pixel
  array's size, default crop and crop bounds were not reported at all, which
  userspace needs to place a mode's field of view in the array (libcamera
  warns that the sensor driver needs to be fixed).

- 2026-12-21 `1aa00d4ee` **media: i2c: s5k3m5: Set the analogue gain in steps of 1/32**
  The analogue gain control took whole steps from 1x to 16x, and the driver
  shifted them into the gain register, whose code is the gain times 32. An
  exposure algorithm can only move the gain in steps of up to 2x that way,
  which shows as jumps in brightness.

- 2026-12-26 `816329126` **media: i2c: dw9768: Always program the prescaler and the AAC timing**
  The driver relied on the DW9768's reset values for both, which other chips
  with its registers need not have.

- 2026-12-26 `ca44c560e` **dt-bindings: media: i2c: dw9768: Add the DW9808**

- 2026-12-26 `453404b41` **media: i2c: dw9768: Add support for the DW9808**
  The rear camera's focus chip has the DW9768's registers, but needs longer
  after power-up and reset (10 ms and 5 ms), and a reset through power down
  mode, as stock's kernel does it.

- 2026-12-26 `a2fccce18` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the rear camera's autofocus**
  The lens is on CCI1's second bus, at 0x0c, with the sensor's supplies and
  stock's settings. Not tested on the tablet yet.

- 2026-12-26 `3598d7544` **ANDROID: gts6lwifi: config: Enable the DW9768 lens driver**

- 2026-12-26 `53e1ea129` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Correct the cameras' rotation**
  The rotations were stock's, relative to portrait. Relative to the panel's
  own landscape orientation, which is Android's natural one here, all three
  sensors are upright. Not tested on the tablet yet.

- 2026-12-27 `e4af16114` **media: i2c: s5k4ha: Wait out long frames when stopping**
  A frame can take most of a second in the dark, but the driver only waited
  200 ms for the sensor to finish it. Builds; not run on the tablet yet.

- 2026-12-27 `47a52e88c` **media: i2c: s5k4ha: Refuse to change the format while streaming**

- 2026-12-27 `fc218058f` **media: i2c: s5k4ha: Use stock's exposure margin for the S5K4HA**

- 2026-12-27 `0e770cded` **media: i2c: s5k3m5: Keep the exposure 28 lines below the frame length**

- 2026-12-27 `64d51fb72` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the cameras' EEPROMs**
  With each module's factory calibration. The README has what stock's camera
  data says is in them. Builds; not read on the tablet yet.

- 2026-12-27 `4e38c950b` **ANDROID: gts6lwifi: config: Enable the AT24 EEPROM driver**

- 2026-12-27 `e8811e073` **media: i2c: s5k3m5: Run the sensor from stock's 19.2 MHz clock**
  With mainline's settings, for 24 MHz, the camera gave no picture at all on
  the tablet. Builds; not run on the tablet yet, as the four below.

- 2026-12-27 `5b979a868` **media: i2c: s5k3m5: Power the sensor up in stock's order**

- 2026-12-27 `dd42cba1c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Use stock's clocks for the cameras**

- 2026-12-27 `e25f3b997` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Wait for the cameras' I/O supply**
  Each EEPROM's first read timed out.

- 2026-12-27 `fb759c871` **media: i2c: s5k3m5: Log the sensor's frame count when stopping**
  To see it: `echo 'module s5k3m5 +p' > /proc/dynamic_debug/control`.

- 2026-12-27 `20b75c2be` **media: qcom: camss: csiphy: Use the vendor's settle count on SM8150**
  14, as stock's lane settings, instead of 20 or 21. Together with the three
  below, this is meant to get the rear camera's first picture: its sensor runs,
  but nothing arrives. Builds; not run on the tablet yet, as the four below.

- 2026-12-27 `b359ce3ef` **media: qcom: camss: Log what the CSI2 receiver got when streaming stops**
  To see it: `echo 'module qcom_camss +p' > /proc/dynamic_debug/control`.

- 2026-12-27 `0afbda369` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the rear camera's second link rate**

- 2026-12-27 `3b56eb8ff` **media: i2c: s5k3m5: Leave the D-PHY timing to the sensor**
  Stock doesn't set it either.

- 2026-12-27 `0ac1fb3e8` **media: i2c: s5k3m5: Give the binned mode a lower link rate again**
  787.2 Mbit/s per lane, against the full mode's 1382.4.

- 2026-12-29 `ac9ee4640` **Revert "media: i2c: s5k3m5: Give the binned mode a lower link rate again"**

- 2026-12-29 `f358a1d4c` **Revert "arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the rear camera's second link rate"**

- 2026-12-29 `908ea5aa9` **media: i2c: s5k3m5: Use the vendor's settings of the sensor**
  On build 167 the rear camera's packets arrive at the right rate, but the
  header of every one is damaged. The receiver is set up as stock's; the
  settings of the sensor's MIPI output were not. Builds; not run on the tablet
  yet. The binned mode has one value of our own (0x0e4a): stock has no such mode.
