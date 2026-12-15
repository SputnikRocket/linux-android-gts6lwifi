# Battery and charging

The SM5705's fuel gauge and charger have their own drivers: level, voltage,
current and charge left, stock's input limits and charge currents by port
type, the battery's temperature limits as stock, and the charger's boost for
USB OTG. The port's supply reports the current a charger may give.

See also: the AOSP tree's bringup-notes/battery-and-charging.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `442cc7b6d` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the SM5705 MUIC**
  The USB D+/D- lines of the Galaxy Tab S6 run through the MUIC of the SM5705
  PMIC, at 0x25 on QUP0 SE4 (i2c4, GPIO 51/52), with its interrupt on GPIO
  122. Describe it, and enable the QUP0 wrapper and its GPI DMA engine the bus
  may need.

- 2026-11-25 `37da60657` **ANDROID: gts6lwifi: Enable the SM5705 MUIC driver**
  Without it USB has no data lines: neither the USB serial console of the
  diagnostic builds nor adb can enumerate. Document it, and that the stock
  system also shows up as a USB serial port.

- 2026-11-30 `99004fbc0` **ANDROID: gts6lwifi: Don't list PM8150B among the PMICs in the config**
  The device tree leaves PM8150B out: the SM5705 does the charging, and SPMI
  SID 2 does not answer.

- 2026-12-01 `6d827aa52` **dt-bindings: power: supply: Add the Silicon Mitus SM5705 fuel gauge**
  The SM5705 PMIC's fuel gauge has an I2C address of its own, often on another
  bus than the rest of the PMIC. It measures the battery's voltage and
  current, and computes its state of charge from a model of the battery, which
  it keeps while the battery powers it.

- 2026-12-01 `0fad9bebd` **power: supply: Add a driver for the Silicon Mitus SM5705 fuel gauge**
  Report the battery's state of charge, voltage, open-circuit voltage and
  current from the SM5705's fuel gauge, as in the Samsung Galaxy Tab S6, with
  the register formats of Samsung's driver for it.

- 2026-12-01 `9af43ad7f` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the battery and its fuel gauge**
  The battery is 7040 mAh, lithium-ion. The SM5705's fuel gauge measures it,
  at 0x71 on QUP SE11 (GPIO 94/95), with its alert on GPIO 37, as in Samsung's
  device tree.

- 2026-12-01 `5ce125db7` **ANDROID: gts6lwifi: Build the fuel gauge and the speakers' drivers**
  Build in the SM5705 fuel gauge's driver, and audio: APR and the Q6 drivers,
  the SM8250 machine driver (which depends on the SoundWire core, unused here)
  and the CS35L41 amplifiers' I2C driver. None of them loads firmware when it
  probes: the amplifiers' DSP firmware, which is optional, loads when a stream
  starts.

- 2026-12-01 `1213b4f1c` **dt-bindings: power: supply: sm5705-fuel-gauge: Add a temperature channel**
  The SM5705's fuel gauge doesn't measure the battery's temperature. On the
  Galaxy Tab S6, a thermistor in the battery is read by an ADC of the board's
  PMIC. Describe it as an optional IIO channel named "temp", as for the
  MAX17040.

- 2026-12-01 `48d2422bb` **power: supply: sm5705-fuel-gauge: Report the battery's temperature**
  Read it from the battery's thermistor through the optional "temp" IIO
  channel, which reports millidegrees, as the MAX17040 driver does. With no
  temperature, Android shows the battery at 0 degrees, and the power supply
  core registers no thermal zone for it.

- 2026-12-01 `6c1694754` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the board's thermistors**
  Samsung's thermal management reads four thermistors on the PMICs' ADCs: the
  battery's (PM8150L AMUX_THM1) and those near the AP (PM8150 AMUX_THM1), the
  charger (PM8150L AMUX_THM3) and the Wi-Fi power amplifier (PM8150L
  AMUX_THM2). From them, the stock firmware estimates the skin temperature
  that Android throttles by.

- 2026-12-01 `509e99e25` **ANDROID: gts6lwifi: Build the ADC thermistor driver**
  For the board's thermistors' thermal zones.

- 2026-12-01 `3da2f92e0` **dt-bindings: power: supply: sm5705-fuel-gauge: Document the battery's temperature limits**
  The driver now reports the battery's health from its temperature, against
  the limits of the monitored battery.

- 2026-12-01 `abba59146` **power: supply: sm5705-fuel-gauge: Report the battery's health**
  Compare the battery's temperature, from its thermistor, with the limits of
  the monitored battery: overheated above alert-celsius's maximum or
  operating-range-celsius's, cold below their minimums, good otherwise.
  Without a temperature or a battery, the health is unknown, as it was.

- 2026-12-01 `28923f695` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the battery's temperature limits**
  Stock (battery,temp_{low,high}_threshold_normal) stops charging below 0
  degrees and above 50, and reports the battery as cold or overheated there.

- 2026-12-02 `2a62efc65` **power: supply: sm5705-fuel-gauge: Take the status from the supplies**
  The status came from the current through the battery alone. Plugged in and
  full, the current goes back and forth around 0 as the charger tops the
  battery off and the system draws from it, and the status went from full to
  discharging and back every few seconds.

- 2026-12-02 `d4ab572f2` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Supply the battery from the USB port**
  The fuel gauge takes the battery's status from whether the MUIC's USB port
  supply is online.

- 2026-12-02 `0b2a138cd` **power: supply: sm5705-fuel-gauge: Charging whenever supplied**
  On a PC's port the tablet can draw more than the port gives: the current
  through the battery then goes back and forth around 0, and the status
  flipped between charging and not charging every few seconds. Without a
  charger driver to ask, take the charger to charge whenever the USB port
  supplies power, as stock reports it: charging until full.

- 2026-12-07 `f5e2cc7e6` **power: supply: sm5705-fuel-gauge: Report the charge left**
  Android reads the charge left from charge_counter, which the driver didn't
  have: Android had 0, and an app showed the battery as 2.0 mAh. The gauge
  doesn't count charge itself. Report the state of charge times the design
  capacity, as Samsung's drivers for other fuel gauges do.

- 2026-12-07 `fc21f80ce` **dt-bindings: power: supply: Add the Silicon Mitus SM5705 charger**
  The SM5705 PMIC's charger is in its main block, at the PMIC's own I2C
  address. The PMIC's MUIC, which tells the USB port's type, is its supply.

- 2026-12-07 `2aaa84513` **power: supply: Add a driver for the Silicon Mitus SM5705 charger**
  Without a driver, the SM5705's charger keeps its default input current
  limit, which can be less than the system takes: on the Galaxy Tab S6, on a
  wall charger and on a PC, the battery lost charge with the screen on. Set
  the input limit for the port's type, which the MUIC reports: Samsung's
  values for the tablet, 475 mA on a standard port, 1000 mA on a charging port
  and 1800 mA on a wall charger, with the input voltage regulation (AICL, 4.5
  V) on, as Samsung's driver has it.

- 2026-12-07 `7e8908d15` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the SM5705 charger**
  At the PMIC's address on the MUIC's bus, as on stock (sm5705@49), supplied
  by the USB port.

- 2026-12-07 `b9fa6e1ed` **ANDROID: gts6lwifi: Build the charger driver and the DMA-BUF system heap**
  The SM5705's charger driver, for the input limit by port type.

- 2026-12-07 `3ae34cf42` **dt-bindings: power: supply: battery: Add the alert temperatures' charging**
  Batteries are often to be charged slower, or to a lower voltage, between
  their alert temperatures and the ends of their operating range (JEITA's cool
  and warm regions). The battery information has fields for this charging
  (alert_{low,high}_temp_charge_{current_ua,voltage_uv}), which only drivers'
  built-in battery data could set.

- 2026-12-07 `efbfecc2e` **power: supply: core: Read the alert temperatures' charging**
  Read the charging currents and voltages for below and above the battery's
  alert temperatures from its firmware node, as the other charging parameters,
  into the battery information's fields for them.

- 2026-12-07 `803fbc1c2` **power: supply: sm5705-fuel-gauge: Tell the warm and cool regions apart**
  The battery's health was overheated above either its high alert temperature
  or its operating range, and cold below either low limit, so that one pair of
  limits gave stock's: overheated above 50 degrees, cold below 0. With the
  alert temperatures where charging slows (stock's 15 and 41 degrees), that
  would call the battery cold at 14 degrees.

- 2026-12-07 `b32b7565d` **dt-bindings: power: supply: sm5705-charger: Add the battery's thermistor**
  The charger has no input for the battery's thermistor, so it can only follow
  the battery's temperature from one read elsewhere, such as the board's ADC.
  Add the thermistor's IIO channel, the battery whose limits the charging
  follows (monitored-battery, required with the channel), and the charge
  enable input (nCHGEN), to stop charging with.

- 2026-12-07 `03cab142e` **power: supply: sm5705-charger: Charge as the battery's temperature allows**
  The driver left the charging as the bootloader set it up: 500 mA, or 100 mA
  after some boots, whatever the port, so a wall charger charged no faster
  than a PC, and nothing slowed or stopped it by the battery's temperature, as
  Samsung's battery driver does. Set the fast charge current for the port's
  type (Samsung's values: 475 mA on a standard port, 1000 mA on a charging
  port, 2100 mA on a wall charger), and follow the battery's temperature as
  Samsung's driver does, checking every 30 seconds while plugged in, with an
  alarm that wakes the system from suspend for it.

- 2026-12-07 `176694a87` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Charge as stock does**
  Describe the battery's charging as stock's device tree has it: 2100 mA up to
  4.35 V; none below 0 or above 50 degrees; 1200 mA below 15 degrees; and 1800
  mA up to 4.15 V above 41 degrees. Stock also lowers the voltage to 4.15 V
  below 5 degrees, for which there is no property: there, the current is 1200
  mA, at 4.35 V.

- 2026-12-14 `e68c8c490` **dt-bindings: power: supply: sm5705-charger: Add the USB OTG regulator**
  The charger also powers the USB port, as a boost converter from the battery,
  for USB OTG. Describe it as a regulator child node.

- 2026-12-14 `b0016f043` **power: supply: sm5705-charger: Add the USB OTG VBUS regulator**
  Register the charger's boost as the USB port's VBUS regulator, with the
  settings of Samsung's driver: the boost at 5.1 V and up to 1.5 A, in the USB
  OTG mode. Off, as Samsung's driver does, suspend for a tenth of a second for
  the battery's regulation to settle, then go back to the mode before, and the
  boost's settings for charging.

- 2026-12-14 `e1f5c0748` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Number the I2C buses**
  The I2C buses took their numbers in probe order, which Android's SELinux
  labels of the battery's and the USB port's power supplies name. The USB-C
  buses would come between them: give the buses the numbers they had, and the
  USB-C buses the next ones.

- 2026-12-15 `04f83e391` **power: supply: sm5705: Log routine state at debug level, and tidy**
  Charger: Log the state on plug and unplug, and the registers the bootloader
  left, at debug level. The input current limit, charge current and float
  voltage stay readable from the power supply's properties. Temperature
  throttling is still logged; Name the fast-charge and top-off current steps;
  Use str_on_off(), and take the lock with guard() and scoped_guard().
