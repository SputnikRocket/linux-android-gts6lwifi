# Keys and cover

The power and volume keys, the book cover's hall sensor (SW_LID), and the
keyboard cover.

The keyboard cover, the EF-DT860, has a microcontroller (an STM32L0) that
scans the keys and reads the touchpad. It is on I2C at 0x2a on QUP SE8, behind
an FPGA in the tablet (a Lattice iCE5LP1K, on QUP SE18's SPI bus) that passes
the bus and the interrupt on over the pogo pins. The SM5705's MUIC senses the
cover, by a 49.9 kOhm resistor. The input devices come and go with the cover.

The power key, the lid and a key of the attached keyboard cover wake the
tablet. The volume keys don't, as on stock.

Written from Samsung's kernel source, and not yet tested on the tablet. What
differs from stock, or isn't certain:

- Samsung's driver sends the FPGA three short commands over SPI after it is
  configured, and resets the design right after. They are left out.
- The touchpad's resolution in units per millimetre, which sets the pointer's
  speed and the gestures' thresholds, assumes that it is 80 mm wide.
- Samsung's driver makes a click a right one by where the finger is. Here a
  click of the pad is the left button, and Android makes it a right click with
  two fingers.
- The key for the touchpad turns it off and on in the driver, as Android has
  no use for its codes. It is on again when the cover is attached. The AOSP
  tree's key layout maps those for DeX (KEY_PROG1) and the on-screen keyboard.
- The microcontroller's firmware isn't updated, as Samsung's driver can.

See also: the AOSP tree's bringup-notes/keys-and-cover.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `0b46397d0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the PON restart reasons**
  Describe the restart reasons the bootloader reads from the PON spare
  register: 1 for recovery and 2 for the bootloader, as on other Qualcomm
  platforms, so that a restart into recovery boots TWRP.

- 2026-11-25 `7717ae7fc` **ANDROID: gts6lwifi: Keep the boot log for TWRP, add a reboot_to_recovery build**
  Build the boot diagnostics in: with sec_log= from the bootloader, the kernel
  log ends up in /proc/last_kmsg of the next Samsung kernel.

- 2026-11-25 `c532ae27d` **ANDROID: gts6lwifi: Read the reboot_to_recovery log from the debug partition**
  Give reboot_to_recovery builds log_buf_len=4M so the 2 MiB slot holds the
  whole boot, and document reading the slot with dd in TWRP. Note what the
  bootloader's part of /proc/last_kmsg tells.

- 2026-12-26 `dbf823f60` **dt-bindings: extcon: siliconmitus,sm5705-muic: Mention the keyboard cover**
  The MUIC also senses the accessory whose resistor is on its ID pin: on the
  Galaxy Tab S6, the keyboard cover. Say so.

- 2026-12-26 `02b61ac52` **extcon: sm5705: Report the keyboard cover**
  The MUIC measures the resistor on its ID pin, which on the Galaxy Tab S6 is
  wired to the connector for the keyboard cover. The cover has a 49.9 kOhm
  resistor there. Register an extcon device, and report the cover as
  EXTCON_DOCK, for the cover's driver to know when to power it.

  As Samsung's driver does, set the ID pin's measurement up to take 200 ms and
  to run while there is VBUS too, run it again once after boot, and up to five
  times if it fails.

- 2026-12-26 `e547bb72b` **extcon: sm5705: Fast charge with the keyboard cover attached too**
  While a dedicated charger doesn't answer AFC, the driver resets D+ for it to
  try again, as long as the MUIC's device type says that it is a charger. With
  the keyboard cover's resistor on the ID pin, the MUIC doesn't set the device
  type, so the driver gave up after the first try. Go by the charger type that
  BC1.2's detection found then, as Samsung's driver does.

- 2026-12-26 `6b9fbf843` **fpga: ice40-spi: Write the image a page at a time**
  The firmware loader hands out images in vmalloc memory, which the SPI core
  maps for DMA in one piece per page. Some controllers' DMA takes a transfer
  in one piece only: Qualcomm's GENI refuses the image with -EIO in its GPI
  DMA mode, and falls back to its FIFO, with an interrupt for each fill, in
  its own DMA mode. Write the image as one message, with a transfer for each
  page. The chip select stays asserted between them.

- 2026-12-26 `a014610be` **dt-bindings: fpga: lattice,ice40-fpga-mgr: Add the FPGA's supply**
  The FPGA may sit behind a regulator of its own, as on the Samsung Galaxy Tab
  S6. Describe it.

- 2026-12-26 `dec7a2853` **fpga: ice40-spi: Enable the FPGA's supply**
  Enable the regulator that supplies the FPGA, if the device tree has one. The
  driver holds CRESET_B low by then, so that the FPGA comes up waiting for its
  configuration over SPI, rather than reading it from a flash as SPI master.

- 2026-12-26 `19568f975` **dt-bindings: input: Add Samsung EF-DT860 keyboard cover**
  The Galaxy Tab S6's keyboard cover attaches to pogo pins. Its
  microcontroller is an I2C device behind an FPGA in the tablet, which passes
  the bus and the interrupt on once it is configured.

  Describe the cover with what the tablet provides for it: the supply, the
  FPGA's manager, image and reset, and the extcon device that senses it.

- 2026-12-26 `ae316567c` **Input: Add Samsung EF-DT860 keyboard cover driver**
  The keyboard cover of the Samsung Galaxy Tab S6 has a microcontroller that
  scans its keys, reads its touchpad and senses whether the cover is closed or
  folded behind the tablet.

  When the extcon device reports the cover, configure the FPGA between it and
  the I2C bus, power it and register a keyboard, and once it says how large
  its touchpad is, that too. Both go away with the cover, so that user space
  can tell whether there is a keyboard. Release all keys and touches when the
  cover is closed or folded away.

  The protocol, the timing and the key matrix are those of Samsung's SM-T860
  kernel, which has no documentation of them. Samsung's driver tells left and
  right clicks apart by the finger's position; the touchpad is reported as the
  single button it is, and leaves that to user space.

- 2026-12-26 `90e9e5a9e` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the keyboard cover**
  The keyboard cover's microcontroller is on QUP SE8's I2C bus, behind an
  iCE40 Ultra FPGA on QUP SE18's SPI bus, which has to be configured first.
  Describe the two, their supplies, and the MUIC as what senses the cover.

  The pins are set up as in Samsung's device tree. That lets go of both buses
  while they are idle: the FPGA drives its SPI pins itself once it runs.

  Number the I2C bus after the others, whose numbers Android's SELinux labels
  name.

- 2026-12-26 `690ae1ec0` **ANDROID: gts6lwifi: Enable the keyboard cover's driver**
  The FPGA manager is built in. The cover's driver, which has the FPGA
  configured from an image in /vendor/firmware, is a module, as the others
  that load firmware from there.

- 2026-12-27 `7c04e56c7` **Input: samsung-ef-dt860 - Only wake the system with the cover attached**
  The I2C core arms the interrupt of a wakeup-source client on every
  suspend, also while the driver has it disabled: the pin controller enables
  wakeup interrupts for the suspend by itself
  (IRQCHIP_ENABLE_WAKEUP_ON_SUSPEND). Without a cover, the FPGA that drives
  the line isn't configured or is held in reset, and the pin has no pull
  resistor: a line that floats low wakes the tablet, over and over.

  Make the interrupt a wakeup one only while the cover is attached, as
  Samsung's driver does.

  Fixes: ae316567c ("Input: Add Samsung EF-DT860 keyboard cover driver")

- 2026-12-27 `7c81b6a1d` **Input: samsung-ef-dt860 - Read a waking key's event once I2C is back**
  A key that wakes the tablet has its interrupt handled as soon as the
  interrupts are enabled again, before the I2C controller has resumed. The
  transfers fail then, the driver resets the FPGA between its tries, and
  after the third takes the microcontroller for hung and switches it off and
  on: the key press that woke the tablet can be lost, and the keyboard with
  it for more than a second. Samsung's driver waits for the resume in its
  handler.

  Disable the interrupt over the suspend instead. As a wakeup interrupt it
  is armed all the same, and as a level one it is handled on resume.

  Fixes: ae316567c ("Input: Add Samsung EF-DT860 keyboard cover driver")

- 2026-12-27 `dcc9cd648` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Don't wake on volume up**
  The volume up key woke the suspended tablet, only for Android to ignore it
  with the screen off and suspend again. In Samsung's device tree it
  doesn't, and neither does volume down here: only the power key and the
  cover's hall sensor do.

- 2026-12-28 `d55799eaa` **Input: samsung-ef-dt860 - Turn the touchpad off with its key**
  The cover has a key that turns the touchpad off and on again, which its
  MCU reports as one key or the other, but leaves to the tablet. Nothing in
  Android acts on these keys, so do it here: with the touchpad off, don't
  report its fingers and its button.
