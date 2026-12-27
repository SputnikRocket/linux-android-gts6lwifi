# Bluetooth

The WCN3998's Bluetooth, through hci_qca over the UART, with A2DP working.

See also: the AOSP tree's bringup-notes/bluetooth.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-26 `44ab7ee70` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Keep the Bluetooth UART pins on the UART**
  The WCN3998 never answers hci_qca's first command (0xfc00, tx timeout, on
  every retry). It takes its power-on and power-off commands as pulses on its
  UART RX line, our TX, and hci_qca closes and reopens the port right after
  the power-on pulse. With a sleep state, that hands TX to the GPIO block and
  back in between, and the switch can read as another pulse.

- 2026-11-29 `d3e4dabc7` **ANDROID: gts6lwifi: Build the Qualcomm WCN power sequencer**
  The WCN3998's PMU is now described in the device tree, and hci_qca and
  ath10k power the chip through its power sequencer.

- 2026-11-30 `223704635` **Bluetooth: hci_qca: Optionally keep the port open after the power-on pulse**
  After the WCN399x power-on pulse, hci_qca closes and reopens the port "to
  sync host with device". On the Samsung Galaxy Tab S6 (WCN3998), the circuit
  that decodes the pulses on the controller's RX line (the host's TX) also
  turns the controller off while that line is held low, as it is while the
  port is closed: the reopen undoes the power-on pulse, and the controller
  never answers the first command (0xfc00, tx timeout). The stock Bluetooth
  HAL there never closes the port during bring-up.

- 2026-11-30 `a9aabe870` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Power Bluetooth through the WCN3998 PMU**
  Bluetooth didn't answer hci_qca. With the UART pins handed to the GPIO block
  and pulled up while the port is closed (before 44ab7ee70), a rebind with the
  modem up worked, but the modem's WLAN firmware mostly failed to start, the
  modem restarting every 40 s; with Samsung's pin setup the modem is fine, but
  the reopen after the power-on pulse holds TX low and turns Bluetooth off
  again. Ask hci_qca to keep the port open (qcom,keep-uart-open).

- 2026-11-30 `f94df2770` **ANDROID: gts6lwifi: Build the Qualcomm WCN power sequencer**
  Bluetooth powers the WCN3998 through its PMU.

- 2026-11-30 `27342309a` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Put Bluetooth's RX back on the UART on open**
  Since 44ab7ee70 the Bluetooth UART has only a default pin state, and the
  controller never answered (rx 0 on every attempt). RX (GPIO 46) is also the
  UART's wakeup interrupt, and requesting that interrupt muxes the pin to GPIO
  behind pinctrl's back; with no other state, pinctrl never applies the
  default state again, so RX stayed on GPIO.

- 2026-11-30 `44dfcfeed` **Bluetooth: hci_qca: Describe qcom,keep-uart-open by what it avoids**
  The controller not answering on the Galaxy Tab S6 turned out to be its RX
  pin left on GPIO, not the reopen. Describe the option by what it avoids, the
  line changes of closing the port being taken as a power-off pulse, rather
  than as an established fact about that board.

- 2026-11-30 `95a8a3849` **Revert the hci_qca qcom,keep-uart-open option**
  This reverts commits 44dfcfeed ("Bluetooth: hci_qca: Describe qcom,keep-
  uart-open by what it avoids") and 223704635 ("Bluetooth: hci_qca: Optionally
  keep the port open after the power-on pulse").

- 2026-11-30 `f9e9e9283` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Drop the Bluetooth UART's wakeup interrupt**
  Bluetooth never answers at boot, but does after a later rebind. RX (GPIO 46)
  is the UART's wakeup interrupt too, and requesting that interrupt at probe
  muxes the pin to GPIO behind pinctrl's back; the UART gets RX back only when
  its default pin state is applied again, on a runtime resume that changes the
  pin state. hci_qca opens the port while the UART is still runtime active
  from its probe, and closes and reopens it faster than it suspends, so at
  boot RX can stay on GPIO for every attempt (rx 0, no byte from the
  controller).

- 2026-11-30 `a01167f2f` **ANDROID: gts6lwifi: Build Bluetooth's UART driver as a module**
  hci_qca's first setup ran at 0.6 s, before /vendor, which holds the
  WCN3998's Bluetooth firmware (qca/crbtfw21.tlv, crnv21.bin), was mounted,
  and on a UART still runtime active from its own probe. Build hci_uart (with
  btqca) as a module, as GKI does, for Android to load with the Wi-Fi stack
  from /vendor/lib/modules; without the Broadcom protocol, which would pull in
  btbcm.

- 2026-12-27 `aa628f28f` **serial: qcom-geni: give RX back to the UART after requesting its wakeup interrupt**
  Requesting the interrupt muxes the RX pin to GPIO behind pinctrl's back, and
  hci_qca opened the port before the UART had been suspended once, which gave
  the pin back. Without this, the wakeup interrupt cost Bluetooth its answers
  (`f9e9e9283`).

- 2026-12-27 `2f1d5b5aa` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Let Bluetooth wake the system**
  The wakeup interrupt again, on RX (GPIO 46), as on stock, with a sleep state
  for RX alone: the modem's WLAN firmware mostly failed to start with the
  other three pins on GPIO. To be tested; if Bluetooth stops answering, revert
  this one first.

- 2026-12-27 `8634afb92` **Bluetooth: hci_qca: drop the baudrate change event of WCN3998, too**
  Up to 7 of 10 times, turning Bluetooth on needed a second try ("QCA TLV
  response size mismatch"): the answer to the baudrate change was taken for
  the one to the first piece of firmware. To be tested. If Bluetooth now fails
  with "Failed to change controller baudrate", revert this one.

- 2026-12-27 `abb4f4686` **Bluetooth: hci_qca: leave nothing to send when powering off**
  That second try could take a minute, in which Android gave up: closing the
  port waited 30 s for a power pulse that couldn't be sent. To be tested.

- 2026-12-27 `40807be84` **serial: qcom-geni: don't wait for the rest of a cancelled DMA transfer**
  The other half of that minute: the port, opened again and closed, waited for
  what a cancelled transfer had left in the FIFO. To be tested.
