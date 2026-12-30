# Battery and charging

The SM5705's fuel gauge and charger have their own drivers: level, voltage,
current and charge left, stock's input limits and charge currents by port
type, the battery's temperature limits as stock, and the charger's boost for
USB OTG. The port's supply reports what a charger offers, and the charger
takes up to 15 W and 3 A of it: Samsung's Adaptive Fast Charging and Quick
Charge 2.0 at 9 V, and a USB PD contract up to 9 V. The charger is a thermal
cooling device, and userspace can hold the charging off or lower the float
voltage and the current, for a charge limit, an ageing battery and heat. A
charging dock on the pogo pins is a supply of its own. The gauge is corrected
for temperature, current and low voltage as it runs, as stock does. None of
the changes of 2026-12-28 has run on the tablet yet; the dock needs one to
test with.

See also: the AOSP tree's bringup-notes/battery-and-charging.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `91c1e8b6c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the SM5705 MUIC**
  The USB D+/D- lines of the Galaxy Tab S6 run through the MUIC of the SM5705
  PMIC, at 0x25 on QUP0 SE4 (i2c4, GPIO 51/52), with its interrupt on GPIO
  122. Describe it, and enable the QUP0 wrapper and its GPI DMA engine the bus
  may need.

- 2026-11-25 `4ec882ba9` **ANDROID: gts6lwifi: Enable the SM5705 MUIC driver**
  Without it USB has no data lines: neither the USB serial console of the
  diagnostic builds nor adb can enumerate. Document it, and that the stock
  system also shows up as a USB serial port.

- 2026-11-30 `56f1f4bc1` **ANDROID: gts6lwifi: Don't list PM8150B among the PMICs in the config**
  The device tree leaves PM8150B out: the SM5705 does the charging, and SPMI
  SID 2 does not answer.

- 2026-12-01 `c35805e3d` **dt-bindings: power: supply: Add the Silicon Mitus SM5705 fuel gauge**
  The SM5705 PMIC's fuel gauge has an I2C address of its own, often on another
  bus than the rest of the PMIC. It measures the battery's voltage and
  current, and computes its state of charge from a model of the battery, which
  it keeps while the battery powers it.

- 2026-12-01 `03ed323b0` **power: supply: Add a driver for the Silicon Mitus SM5705 fuel gauge**
  Report the battery's state of charge, voltage, open-circuit voltage and
  current from the SM5705's fuel gauge, as in the Samsung Galaxy Tab S6, with
  the register formats of Samsung's driver for it.

- 2026-12-01 `cd19d8935` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the battery and its fuel gauge**
  The battery is 7040 mAh, lithium-ion. The SM5705's fuel gauge measures it,
  at 0x71 on QUP SE11 (GPIO 94/95), with its alert on GPIO 37, as in Samsung's
  device tree.

- 2026-12-01 `659eddcc7` **ANDROID: gts6lwifi: Build the fuel gauge and the speakers' drivers**
  Build in the SM5705 fuel gauge's driver, and audio: APR and the Q6 drivers,
  the SM8250 machine driver (which depends on the SoundWire core, unused here)
  and the CS35L41 amplifiers' I2C driver. None of them loads firmware when it
  probes: the amplifiers' DSP firmware, which is optional, loads when a stream
  starts.

- 2026-12-01 `21b4c2be6` **dt-bindings: power: supply: sm5705-fuel-gauge: Add a temperature channel**
  The SM5705's fuel gauge doesn't measure the battery's temperature. On the
  Galaxy Tab S6, a thermistor in the battery is read by an ADC of the board's
  PMIC. Describe it as an optional IIO channel named "temp", as for the
  MAX17040.

- 2026-12-01 `66b0ed245` **power: supply: sm5705-fuel-gauge: Report the battery's temperature**
  Read it from the battery's thermistor through the optional "temp" IIO
  channel, which reports millidegrees, as the MAX17040 driver does. With no
  temperature, Android shows the battery at 0 degrees, and the power supply
  core registers no thermal zone for it.

- 2026-12-01 `3556a3c89` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the board's thermistors**
  Samsung's thermal management reads four thermistors on the PMICs' ADCs: the
  battery's (PM8150L AMUX_THM1) and those near the AP (PM8150 AMUX_THM1), the
  charger (PM8150L AMUX_THM3) and the Wi-Fi power amplifier (PM8150L
  AMUX_THM2). From them, the stock firmware estimates the skin temperature
  that Android throttles by.

- 2026-12-01 `319134517` **ANDROID: gts6lwifi: Build the ADC thermistor driver**
  For the board's thermistors' thermal zones.

- 2026-12-01 `fa619b5cd` **dt-bindings: power: supply: sm5705-fuel-gauge: Document the battery's temperature limits**
  The driver now reports the battery's health from its temperature, against
  the limits of the monitored battery.

- 2026-12-01 `a63650964` **power: supply: sm5705-fuel-gauge: Report the battery's health**
  Compare the battery's temperature, from its thermistor, with the limits of
  the monitored battery: overheated above alert-celsius's maximum or
  operating-range-celsius's, cold below their minimums, good otherwise.
  Without a temperature or a battery, the health is unknown, as it was.

- 2026-12-01 `f51f44b35` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the battery's temperature limits**
  Stock (battery,temp_{low,high}_threshold_normal) stops charging below 0
  degrees and above 50, and reports the battery as cold or overheated there.

- 2026-12-02 `30b5c36e2` **power: supply: sm5705-fuel-gauge: Take the status from the supplies**
  The status came from the current through the battery alone. Plugged in and
  full, the current goes back and forth around 0 as the charger tops the
  battery off and the system draws from it, and the status went from full to
  discharging and back every few seconds.

- 2026-12-02 `30d182bfc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Supply the battery from the USB port**
  The fuel gauge takes the battery's status from whether the MUIC's USB port
  supply is online.

- 2026-12-02 `20b86d853` **power: supply: sm5705-fuel-gauge: Charging whenever supplied**
  On a PC's port the tablet can draw more than the port gives: the current
  through the battery then goes back and forth around 0, and the status
  flipped between charging and not charging every few seconds. Without a
  charger driver to ask, take the charger to charge whenever the USB port
  supplies power, as stock reports it: charging until full.

- 2026-12-07 `0f95fefb6` **power: supply: sm5705-fuel-gauge: Report the charge left**
  Android reads the charge left from charge_counter, which the driver didn't
  have: Android had 0, and an app showed the battery as 2.0 mAh. The gauge
  doesn't count charge itself. Report the state of charge times the design
  capacity, as Samsung's drivers for other fuel gauges do.

- 2026-12-07 `06663f0ce` **dt-bindings: power: supply: Add the Silicon Mitus SM5705 charger**
  The SM5705 PMIC's charger is in its main block, at the PMIC's own I2C
  address. The PMIC's MUIC, which tells the USB port's type, is its supply.

- 2026-12-07 `f7b19dc98` **power: supply: Add a driver for the Silicon Mitus SM5705 charger**
  Without a driver, the SM5705's charger keeps its default input current
  limit, which can be less than the system takes: on the Galaxy Tab S6, on a
  wall charger and on a PC, the battery lost charge with the screen on. Set
  the input limit for the port's type, which the MUIC reports: Samsung's
  values for the tablet, 475 mA on a standard port, 1000 mA on a charging port
  and 1800 mA on a wall charger, with the input voltage regulation (AICL, 4.5
  V) on, as Samsung's driver has it.

- 2026-12-07 `40c49b68c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the SM5705 charger**
  At the PMIC's address on the MUIC's bus, as on stock (sm5705@49), supplied
  by the USB port.

- 2026-12-07 `5f15a62ae` **ANDROID: gts6lwifi: Build the charger driver and the DMA-BUF system heap**
  The SM5705's charger driver, for the input limit by port type.

- 2026-12-07 `1d39bf282` **dt-bindings: power: supply: battery: Add the alert temperatures' charging**
  Batteries are often to be charged slower, or to a lower voltage, between
  their alert temperatures and the ends of their operating range (JEITA's cool
  and warm regions). The battery information has fields for this charging
  (alert_{low,high}_temp_charge_{current_ua,voltage_uv}), which only drivers'
  built-in battery data could set.

- 2026-12-07 `7d982242c` **power: supply: core: Read the alert temperatures' charging**
  Read the charging currents and voltages for below and above the battery's
  alert temperatures from its firmware node, as the other charging parameters,
  into the battery information's fields for them.

- 2026-12-07 `cb166b08c` **power: supply: sm5705-fuel-gauge: Tell the warm and cool regions apart**
  The battery's health was overheated above either its high alert temperature
  or its operating range, and cold below either low limit, so that one pair of
  limits gave stock's: overheated above 50 degrees, cold below 0. With the
  alert temperatures where charging slows (stock's 15 and 41 degrees), that
  would call the battery cold at 14 degrees.

- 2026-12-07 `5ac8d92fa` **dt-bindings: power: supply: sm5705-charger: Add the battery's thermistor**
  The charger has no input for the battery's thermistor, so it can only follow
  the battery's temperature from one read elsewhere, such as the board's ADC.
  Add the thermistor's IIO channel, the battery whose limits the charging
  follows (monitored-battery, required with the channel), and the charge
  enable input (nCHGEN), to stop charging with.

- 2026-12-07 `3c2d78bc6` **power: supply: sm5705-charger: Charge as the battery's temperature allows**
  The driver left the charging as the bootloader set it up: 500 mA, or 100 mA
  after some boots, whatever the port, so a wall charger charged no faster
  than a PC, and nothing slowed or stopped it by the battery's temperature, as
  Samsung's battery driver does. Set the fast charge current for the port's
  type (Samsung's values: 475 mA on a standard port, 1000 mA on a charging
  port, 2100 mA on a wall charger), and follow the battery's temperature as
  Samsung's driver does, checking every 30 seconds while plugged in, with an
  alarm that wakes the system from suspend for it.

- 2026-12-07 `39b5fd21c` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Charge as stock does**
  Describe the battery's charging as stock's device tree has it: 2100 mA up to
  4.35 V; none below 0 or above 50 degrees; 1200 mA below 15 degrees; and 1800
  mA up to 4.15 V above 41 degrees. Stock also lowers the voltage to 4.15 V
  below 5 degrees, for which there is no property: there, the current is 1200
  mA, at 4.35 V.

- 2026-12-14 `a15368864` **dt-bindings: power: supply: sm5705-charger: Add the USB OTG regulator**
  The charger also powers the USB port, as a boost converter from the battery,
  for USB OTG. Describe it as a regulator child node.

- 2026-12-14 `da4b95f72` **power: supply: sm5705-charger: Add the USB OTG VBUS regulator**
  Register the charger's boost as the USB port's VBUS regulator, with the
  settings of Samsung's driver: the boost at 5.1 V and up to 1.5 A, in the USB
  OTG mode. Off, as Samsung's driver does, suspend for a tenth of a second for
  the battery's regulation to settle, then go back to the mode before, and the
  boost's settings for charging.

- 2026-12-14 `8a4dca1f0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Number the I2C buses**
  The I2C buses took their numbers in probe order, which Android's SELinux
  labels of the battery's and the USB port's power supplies name. The USB-C
  buses would come between them: give the buses the numbers they had, and the
  USB-C buses the next ones.

- 2026-12-15 `681365705` **power: supply: sm5705: Log routine state at debug level, and tidy**
  Charger: Log the state on plug and unplug, and the registers the bootloader
  left, at debug level. The input current limit, charge current and float
  voltage stay readable from the power supply's properties. Temperature
  throttling is still logged; Name the fast-charge and top-off current steps;
  Use str_on_off(), and take the lock with guard() and scoped_guard().

- 2026-12-15 `a726bdaa3` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: List what is still undescribed**
  The header still named the S2MM005, the SM5705's charger and fuel gauge and
  the Cirrus Logic audio path as undescribed, though the board now has all
  three. It lists what is left: the Wacom digitizer, the pogo-pin keyboard's
  controller and the grip sensors, which have no mainline drivers, and the
  PMIC's flash LED; the fingerprint sensor's bus belongs to the secure world.

- 2026-12-15 `2d6924f55` **power: supply: sm5705-charger: Let userspace hold the charging off**
  Report and accept charge_behaviour, auto or inhibit-charge. Inhibited, the
  charge enable pin holds the charging off, as for the battery's temperature,
  while the port still powers the system, and the status reads not charging.
  Userspace keeps the battery below a charge limit with it. Without the pin,
  the charging can't be held off, and the write fails.

- 2026-12-15 `2739ac37b` **power: supply: sm5705-charger: Let userspace lower the float voltage**
  Accept constant_charge_voltage as a cap on the float voltage: the charger
  then charges to the lower of it and the battery's own for its temperature
  region. An ageing battery takes a lower float voltage, by its charge cycles,
  which the charger doesn't count: userspace does. Values outside the
  charger's range are refused; without the battery's temperature limits, which
  the float voltage follows, so is any.

- 2026-12-16 `b03fbcc35` **power: supply: sm5705-charger: Take what a fast charger offers**
  The charger took Samsung's input limit and fast charge current for the
  port's type, at most 1.8 A and 2.1 A, whatever the port offered.

- 2026-12-16 `4696676dc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Charge at up to 3 A**
  Stock charges at up to 3 A from a fast charger (max_charging_current); the
  charger takes its 2.1 A from a plain one.

- 2026-12-16 `ddf88f9d0` **power: supply: sm5705-charger: Charge less for heat, as a cooling device**
  Faster charging heats the tablet more, and stock limits it for heat: for the
  screen's or an app's (siop_*_limit_current), and for the charger's own
  temperature.

- 2026-12-21 `909aa2040` **usb: typec: s2mm005: Set the sink capabilities once**
  The probe defers until the USB role switch, the redriver and VBUS are there,
  two or three times a boot, and rewrote the sink capabilities each time. Each
  rewrite drops another data object, so a source was offered one or two fewer
  than Samsung's driver leaves. The chip also keeps them over a restart that
  skips shutdown, such as a panic's, after which the next boot dropped more.

- 2026-12-24 `c20849918` **extcon: sm5705: Tell the partner's power from the tablet's by the power role**
  As the USB host, charging from a phone went unnoticed: the battery's
  temperature wasn't checked, and the limits stayed those of the last port.

- 2026-12-24 `f30330436` **power: supply: sm5705_charger: Let the boost take 3.5 A**
  It cut out twice a second while the tablet powered a phone. Samsung's driver
  sets this limit, too.

- 2026-12-25 `eb19bd125` **power: supply: sm5705_charger: End the updates at shutdown**
  At shutdown, the USB drivers' last changes could have the charger's settings
  updated over a bus that was closed already: a failed transfer, and a
  warning.

- 2026-12-26 `e547bb72b` **extcon: sm5705: Fast charge with the keyboard cover attached too**
  While a dedicated charger doesn't answer AFC, the driver resets D+ for it to
  try again, as long as the MUIC's device type says that it is a charger. With
  the keyboard cover's resistor on the ID pin, the MUIC doesn't set the device
  type, so the driver gave up after the first try. Go by the charger type that
  BC1.2's detection found then, as Samsung's driver does.

- 2026-12-27 `c6e251e81` **power: supply: sm5705_charger: Keep the temperature region across changes**
  The driver charges a hot or cold battery again only once its temperature has
  come back past the limit by some degrees. It forgot which region the battery
  was in whenever something else changed the charging: a cooling level, the float
  voltage, the charge behaviour or the port's current. Cooling levels change
  just when the tablet is hot, so a battery stopped above 50 degrees could charge
  again at 49, not at 45 as on stock.
  Keep the region for as long as the charger is plugged in.

- 2026-12-27 `be84a5b2f` **power: supply: sm5705_charger: Set up the end of the charge**
  The current at which the charge ends, how long the charger goes on from there,
  and whether it then stops at all stayed as the bootloader left them. A charger
  that doesn't stop holds a full battery at its float voltage for as long as it
  is plugged in, which ages it.
  Take the battery's charge termination current, and stop the charge 45 minutes
  after the current has fallen to it, as Samsung's driver sets the charger up.

- 2026-12-27 `8fbdd6ce1` **dt-bindings: power: supply: sm5705-charger: Add the fuel gauge**
  Once the battery is charged, the charger stops, and Samsung's driver starts it
  again when the battery's voltage has fallen. The charger doesn't measure that
  voltage: the PMIC's fuel gauge does, at an I2C address of its own. Point to it.
  Also mention the battery's charge termination current, which the driver uses.

- 2026-12-27 `f7083df64` **power: supply: sm5705_charger: Charge a charged battery again**
  Now that the charger stops at the end of the charge, a tablet that stays
  plugged in runs down whatever it draws beyond what the port gives, with nothing
  to charge it again. As Samsung's driver does, toggle the charge enable pin once
  the battery's voltage has fallen 70 mV below the float voltage, or 150 mV past
  the battery's alert temperatures. The voltage is the fuel gauge's.
  Also tell userspace when the charge ends or starts again, rather than leaving
  it to find out.

- 2026-12-27 `21544f62f` **power: supply: sm5705_charger: Charge to a lower voltage near freezing**
  At 5 degrees or less, Samsung's driver charges the battery to 4.15 V only,
  until it is at 10 degrees again: charged to its full voltage in the cold,
  lithium can plate the battery's anode. The driver only had the lower current
  for below 15 degrees. The battery's device tree properties have one cool
  region, so take Samsung's limits for the second one.

- 2026-12-27 `edc3185bf` **power: supply: sm5705_charger: Switch slower while not charging**
  Samsung's driver has the charger's converter switch at 3 MHz while it charges
  the battery, and at 1.5 MHz while it only powers the system, where it loses
  less. Do the same, and go back to 3 MHz before the converter powers the USB
  port.

- 2026-12-27 `7c5b02f75` **power: supply: sm5705-fuel-gauge: Wake for a low battery voltage**
  The gauge can raise an interrupt when the battery's voltage falls too low,
  which the driver didn't use, so a suspended tablet whose battery ran out could
  lose power before it woke to shut down. Set the alarm to 3.0 V, as Samsung's
  driver does, and wake the system for it.
  In deep cold, the voltage collapses while the state of charge is still above 0,
  and Android shuts down only at 0. Report the battery as empty then, as
  Samsung's driver does: below -10 degrees, from the alarm until the voltage is
  above 3.4 V.

- 2026-12-27 `fdefdc440` **dt-bindings: power: supply: sm5705-fuel-gauge: Add the battery's model**
  The gauge computes the state of charge from a model of the battery, and loses
  the model with its power: when the battery is disconnected, or its protection
  cuts it off. Describe the model, to load it again.
  Also correct the example's interrupt: the line can stay low while the battery
  is low, so it is its falling edge that counts.

- 2026-12-27 `9431e87be` **power: supply: sm5705-fuel-gauge: Load a missing battery model**
  The driver relied on the model of the battery that the bootloader or stock's
  kernel had loaded into the gauge. Once the battery had been disconnected, or
  its protection had cut it off after a deep discharge, the state of charge
  would stay unknown until stock was booted again.
  Load the model from the device tree then, in the order of Samsung's driver. A
  gauge that has a model isn't touched. The state of charge starts from the
  voltage samples that the gauge took as it got power.

- 2026-12-27 `845bebed3` **power: supply: sm5705-fuel-gauge: Correct when a full battery isn't any more**
  Samsung's device tree has a state of charge to charge again at (98%), but
  selects the battery's voltage for it (recharge_condition_type), which the
  charger's driver does now. By the battery's model it is reached at about
  100%, so 98% is still a good point to stop reporting the battery as full.
  Say so.

- 2026-12-27 `c0aecf94f` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Describe the end of a charge**
  The charger is to end a charge at Samsung's 300 mA, and takes the battery's
  voltage from the fuel gauge to tell when to charge again.

- 2026-12-27 `e2a6165bf` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Take the fuel gauge's falling edge**
  The gauge can hold its alert low while the battery is low. As a level, which
  the driver has no way to clear, it would interrupt without end. Samsung's
  driver takes the falling edge.

- 2026-12-27 `7ea92041f` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the battery's model**
  For the fuel gauge to load after the battery was disconnected or cut off by
  its protection. The values are those of Samsung's device tree, with the last
  charge as Samsung's driver computes it (0.1% above the full one).

- 2026-12-27 `93edda1d2` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Drop the power amplifier's thermistor**
  Its thermal zone has read -20 degrees, the end of its table, in every boot,
  while the charger's thermistor on the same ADC reads as it should: nothing
  seems to be connected to the input. Samsung's skin temperature model for
  this tablet doesn't use it, either; the LTE model's does. The AOSP tree's
  thermal HAL must not list the zone (pa-thermal): it doesn't start without it.

- 2026-12-28 `5d986c23a` **power: supply: sm5705-fuel-gauge: Correct the gauge while it runs**
  The battery's model is for 25 degrees and no load. Samsung's driver corrects
  the gauge every half minute: its voltage and current calibration for the
  gauge's and the battery's temperature and for the charge current, and the
  battery's resistance near empty, or when the gauge's open-circuit voltage is
  off, for the state of charge to follow the voltage. Without that, the state
  of charge is off in the cold and in the heat, and the battery can be empty
  before it is at 0. Do the same, with the values of its device tree. Unlike
  Samsung's, start from the model's own current offset rather than from the
  register's at boot, which already has a correction in it.
  As Samsung's too, load the model again if the gauge was reset while the
  system runs. The state of charge would be unknown, which userspace takes for
  an empty battery.
  This runs only while the system is awake, and lets idle CPUs sleep. It also
  gives the average current, and tells userspace of a changed state of charge
  at once. Set up the gauge's own cycle count as Samsung's driver does, and
  report it.

- 2026-12-28 `64df7be7d` **power: supply: sm5705-fuel-gauge: Wake for a low state of charge**
  Userspace has to know of a low battery in suspend too, and wakes the system
  every ten minutes to look. The gauge has an alarm for its state of charge,
  which Samsung's driver doesn't use. Set it as the system suspends: to 15%,
  where Android warns, and below that to the next percent. The alarm is turned
  off as it comes, as it would hold the interrupt's line, which the voltage
  alarm shares.

- 2026-12-28 `21f64a06a` **dt-bindings: power: supply: sm5705-charger: Add the interrupt and a dock**
  The charger has an interrupt for changes of its inputs and its state. Its
  second input can take a charging dock's power, which is another supply for
  the battery than the USB port, and which its fuel gauge refers to.

- 2026-12-28 `41df48582` **power: supply: sm5705_charger: Charge from a dock**
  The tablet's pogo pins also take 5 V from a charging dock, to the charger's
  input for a wireless charger (WPCIN). Set that input up with Samsung's
  limits: 1.5 A in, and 1.5 A to the battery, less for heat or for the
  battery's temperature. Register it as a power supply of its own, for the
  fuel gauge and userspace to know of it.
  When the tablet also powers a device on its USB port, use the charger's mode
  for that, in which the dock powers the device and the battery charges. Until
  now, the battery would have powered it.
  Follow the charger's operating mode in one place for that, with a lock of
  its own: the port's side turns the regulator on and off while the charger's
  side asks it for its state.

- 2026-12-28 `afaf9eb24` **power: supply: sm5705_charger: Let userspace lower the charge current**
  Samsung's heat policy charges with 1 A while the tablet is warm and its
  screen is on, and faster with the screen off. The cooling device's levels
  don't know of the screen. Take a charge current from userspace too, as the
  float voltage already is: the charger charges with the lower one.

- 2026-12-28 `84bad98d0` **power: supply: sm5705_charger: Use the interrupt**
  The driver only looked at the charger every 30 seconds, and as the USB
  port's detection told of a change. With the interrupt, it sees the end of a
  charge, a dock and a fault at once. As Samsung's, turn the USB port's power
  off when what is plugged into it takes too much, rather than have the boost
  converter start over and over, and tell the regulator's consumers.
  Tell userspace too when the charger's health changes: too much voltage at
  the input, or the charger too hot.
  Once the battery is charged or held off from charging, only its voltage
  matters. Check that every five minutes, not every 30 seconds, as it wakes
  the system.

- 2026-12-28 `5c09a5dfc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the charger's interrupt and dock**
  The interrupt is on GPIO 41, set up as in Samsung's device tree. The dock on
  the pogo pins is the charger's second input, and so another supply for the
  battery.

- 2026-12-29 `a46364c9d` **power: supply: sm5705_charger: Don't hold back the dock's consumers**
  On build 179 the fuel gauge came only 44 s after the start, too late for
  Android's health and thermal HALs: it waited for the dock's device to bind
  to a driver, which it never does. Reproduced and fixed in a small kernel on
  a PC with stand-ins for both drivers; not run on the tablet yet.

- 2026-12-30 `5b068aae5` **power: supply: sm5705_fuel_gauge: Start the average over with a charger**
  On build 181, Android showed no charging time at first, then 11 hours. In a
  replay of the currents logged then, the time now appears after about 100
  seconds, at 5 to 10 hours, and settles at 5 to 6. Not run on the tablet yet.
  The rest is the charger's: its voltage fell to 4.5 V, where the SM5705 takes
  no more (AICL, bit 0 of the second status in the charger's debug message).
