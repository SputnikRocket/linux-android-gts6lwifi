# S Pen

The S Pen's digitizer is a Wacom W9021, behind the panel, on I2C 14 at 0x56.
Mainline's `wacom_w9000` drives it: position, pressure (12 bits), height,
tilt, the side button, and whether the pen is on the magnets on the tablet's
back (`SW_PEN_INSERTED`).

**Untested on the tablet** so far. The driver was tested against a simulated
controller only, whose messages follow Samsung's driver.

* **Orientation**: it reports in the panel's landscape scan, so its
  coordinates and tilt aren't turned. Stock's device tree inverts y and swaps
  the axes, for a portrait that is a quarter turn from that scan, and in which
  the touchscreen reports too: undone as for the touchscreen, nothing is left.
* **Power**: it scans while the panel is on. With the panel off, and in
  suspend, it stays powered in its survey mode, as on stock, where it only
  senses the pen on the tablet's back. Unlike stock, that doesn't wake the
  tablet: the switch is read again on resume.
* **Firmware**: the driver uses what is in the controller, which stock's last
  update left there. Stock's kernel also updates it, with
  `epen/w9021_gts5l.fw`. This one can't.
* **Keyboard cover**: its magnets and metal bend the digitizer's field, so the
  controller has a compensation for it, which the driver turns on while the
  MUIC senses the cover, as stock does.
* **Not there**: writing on the dark screen (stock's "screen off memo"), and
  stock's commands for charging the pen's battery, which only its Bluetooth
  button needs. Whether the controller charges the pen without them
  is to be seen.

To check: `getevent -lp` lists "Wacom W9021 Digitizer", and `getevent -lt`
shows its events. The hall sensor on GPIO 81 ("hall_wacom") isn't described:
stock only shows its state in sysfs.

See also: the AOSP tree's bringup-notes/s-pen.md, for the other tree's side.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-12-26 `1990d7b58` **Input: wacom_w9000 - Set INPUT_PROP_DIRECT**
  The digitizer is part of the display. Without the property, userspace has to
  guess: Android takes the pen for an indirect pointer, and moves a cursor with
  it.

- 2026-12-26 `bbc5eba41` **dt-bindings: input: touchscreen: wacom,w9007a-lt03: Add the W9021**
  The W9021 is the S Pen digitizer of the Samsung Galaxy Tab S6. It has a
  message format of its own, so it needs its own compatible, and an output that
  says whether the pen is in its place on the tablet's back.

- 2026-12-26 `f02bea5f0` **Input: wacom_w9000 - Add support for the W9021**
  The Samsung Galaxy Tab S6 (gts6lwifi) has a W9021 for its S Pen. As
  Samsung's driver has it:

  - the answer to the query follows the 16 bytes of a coordinates message in
    what the controller sends when read, without a command, and is longer;
  - the first byte of a message says what it is in its lower half, as the
    controller also sends notices and replies;
  - the pressure has 12 bits, and the bits above them mean something else.

- 2026-12-26 `72a74918d` **Input: wacom_w9000 - Report the W9021's tilt**
  The W9021 measures how far the pen leans along each axis, in degrees, and has
  the range in its answer to the query. Report it as ABS_TILT_X and ABS_TILT_Y,
  inverted and swapped along with the coordinates when the device tree turns
  those.

- 2026-12-26 `45503bcca` **Input: wacom_w9000 - Follow the panel's power**
  Android keeps its input devices open while the screen is off, so the
  controller went on scanning for the pen until the tablet suspended, and a pen
  near the dark screen sent events. When the device tree links the digitizer to
  its panel, scan only while the panel is on, as touchscreens do.

  Release a pen that is near the screen when the controller is switched off:
  its events end there, and userspace would otherwise keep it hovering.

- 2026-12-26 `06afd58a7` **Input: wacom_w9000 - Detect the pen in its slot**
  The W9021 senses a pen that is put away, on the tablet's back in the case of
  the Galaxy Tab S6, and says so on a pin. Report it as SW_PEN_INSERTED, as
  Samsung's driver does.

  It only does while it has power, so where the device tree has that pin, don't
  switch the controller off with the panel or the input device, but send it to
  its survey mode, in which it senses the pen there and nothing else. It stays
  in it while the system sleeps, without waking it: the switch is read again on
  resume.

  As in Samsung's driver, reset the controller, by its power, when it doesn't
  take a command or a read fails: it is no longer switched off regularly, which
  would do the same.

- 2026-12-26 `711bf85a6` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the S Pen digitizer**
  The Wacom W9021 on I2C 14, with its 3.3 V supply, its flash mode pin, held
  low, and the pin that says whether the S Pen is on the tablet's back, all from
  Samsung's device tree. Its coordinates need no turning for the panel's
  landscape scan.

  Give the bus a number after the others, to keep theirs, which Android's
  SELinux labels and power hints name.

- 2026-12-26 `5e68f27ba` **ANDROID: gts6lwifi: Build the S Pen digitizer's driver**

- 2026-12-27 `bd47af541` **Input: wacom_w9000 - Probe asynchronously**
  The controller takes 200 ms to start before it can be queried, which the
  probe waits for. With the driver built in, that is 200 ms more to boot.

- 2026-12-27 `c8d126803` **dt-bindings: input: touchscreen: wacom,w9007a-lt03: Add the keyboard cover**
  A keyboard cover's metal and magnets shift the position that the W9021
  measures. The controller can compensate for that, when it is told that
  there is a cover: add the device that knows.

- 2026-12-27 `a234fe104` **Input: wacom_w9000 - Compensate for a keyboard cover**
  The W9021 of the Galaxy Tab S6 has a second set of compensation values,
  for when the keyboard cover is attached. Follow the extcon device that
  senses the cover, and switch between the two with the commands and the
  timing of Samsung's driver, which stops the scan around the change.

  The controller only takes the change while it scans. A cover that comes or
  goes with the display off is dealt with once it is back on.

- 2026-12-27 `c337aebde` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Tell the digitizer of the cover**
  The SM5705's MUIC senses the keyboard cover, which the S Pen's digitizer
  compensates for, as on stock.
