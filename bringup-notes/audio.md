# Audio

Four CS35L41 amplifiers on a TDM bus, running stock's speaker protection
firmware with each speaker's calibration, their brownout protection, and the
CS48L33 codec (upstream's CS48L32 driver) for the two microphones, through the
audio DSP (APR) with upstream's SM8250 machine driver: a fast, a deep buffer
and a multichannel stream for the speakers, and audio over DisplayPort, with
compressed playback for music the DSP decodes, at a volume of its own and
gapless (untested).

See also: the AOSP tree's bringup-notes/audio.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-12-01 `1c0074c05` **arm64: dts: qcom: sm8150: Add the ADSP's audio services**
  The ADSP serves audio over APR, as on SDM845: describe its core, AFE, ASM
  and ADM services, under the audio protection domain, with the SMMU stream of
  the audio buffers (0x1b21, which Qualcomm's downstream tree gives its audio
  ION device).

- 2026-12-01 `903f7f35a` **ASoC: dt-bindings: qcom,sm8250: Add the SM8150 sound card**
  SM8150's audio DSP takes the same machine driver as SM8250's.

- 2026-12-01 `4cb5213bf` **ASoC: qcom: sm8250: Support TDM ports, and SM8150**
  Set TDM back ends up the way SM8150 boards use them, with a codec per slot:
  8 slots of 32 bits, one for each codec of the link in the order it lists
  them, carrying 32-bit samples (a codec such as the CS35L41 takes its slot
  width from the sample width) at 48 kHz, with the frame sync one bit clock
  before the slot (DSP_A). The back end then has a channel for each codec, the
  DSP maps them to the first slots, and each codec gets the bit clock and its
  slot.

- 2026-12-01 `1cda801fc` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the speakers**
  The tablet has four speakers, two at each end, each with a CS35L41
  amplifier: 0x40 to 0x43 on QUP SE1 (GPIO 114/115) at 1 MHz, sharing an
  interrupt (GPIO 133) and a reset line (GPIO 148), named RR, RL, FR and FL as
  in Samsung's tree. They take audio over the secondary TDM interface (GPIO
  126 to 129, which Qualcomm's reference board reserves, but this one doesn't:
  stock muxes them to sec_mi2s), one slot each, in stock's order: FL, FR, RL,
  RR. The TDM port's settings are stock's: an internal frame sync, short, the
  data one bit after it.

- 2026-12-01 `659eddcc7` **ANDROID: gts6lwifi: Build the fuel gauge and the speakers' drivers**
  Build in the SM5705 fuel gauge's driver, and audio: APR and the Q6 drivers,
  the SM8250 machine driver (which depends on the SoundWire core, unused here)
  and the CS35L41 amplifiers' I2C driver. None of them loads firmware when it
  probes: the amplifiers' DSP firmware, which is optional, loads when a stream
  starts.

- 2026-12-01 `b569e4503` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Fix the amplifiers' reset polarity**
  The CS35L41 driver requests its reset line low, then sets it to take the
  amplifier out of reset: the line has to be described active high, as
  Samsung's tree does. Described active low, it held all four amplifiers in
  reset, and their probes failed on the first register read: cs35l41 0-0040:
  error -ENXIO: Failed waiting for OTP_BOOT_DONE

- 2026-12-01 `88e3e6222` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Name the amplifiers' DSP firmware**
  Give the speaker amplifiers a subsystem ID, so that wm_adsp looks for their
  DSP firmware and tuning under the tablet's name in cirrus/
  (cs35l41-dsp1-spk-prot-samsung-gts6lwifi.wmfw and .bin) rather than in the
  legacy location, whose names are any system's. Stock has one tuning for all
  four.

- 2026-12-01 `e6b545619` **ANDROID: gts6lwifi: README: The speaker protection**
  Android's audio HAL loads stock's speaker protection on the amplifiers'
  DSPs, routes the speakers through it and writes their calibration.

- 2026-12-06 `3a70f9e0a` **ASoC: cs35l41: Support TDM slots wider than the samples**
  The serial port's slot width followed the samples' width: 16-bit samples in
  32-bit TDM slots put every other slot of the amplifier between two of the
  host's. Take the slots' width from set_tdm_slot(), as Samsung's driver takes
  it from its fixed width, and keep the samples' width from hw_params as the
  word length.

- 2026-12-06 `39717b287` **ASoC: qcom: sm8250: Tell the TDM codecs their slots' width**
  The TDM ports send 16-bit samples, each at the start of a 32-bit slot:
  setting S32_LE in the hw_params fixup kept the front end's S16_LE as well,
  and the lower format is the one used. The codecs, set to the samples' width,
  took the slots as 16-bit ones: on the Galaxy Tab S6, the amplifiers on slots
  1 and 3 read the padding of slots 0 and 1, and the one on slot 2 the samples
  of slot 1, so two speakers stayed silent.

- 2026-12-07 `08fba5143` **ASoC: cs35l41: Add the VP brownout controls**
  The amp can turn its volume down, in steps, while its supply (VP) is below a
  threshold, so that the boost doesn't pull a weak battery down further and
  brown the system out. The driver leaves this off, with no way to turn it on.

- 2026-12-08 `dff29da8b` **ASoC: dt-bindings: cirrus,cs48l32: Add the CS48L33**
  The CS48L33 is a variant of the CS48L32 with the same programming interface,
  found in Samsung's Galaxy Tab S6 (SM-T860), whose vendor driver treats the
  two alike. Add its compatible.

- 2026-12-08 `185898ac9` **ASoC: cs48l32: Support the CS48L33**
  The CS48L33 has the CS48L32's programming interface, and its own silicon ID,
  0x48a33. Samsung's driver for the Galaxy Tab S6 (SM-T860) drives it as a
  CS48L32: the same register patch, the same functions. Accept its ID and
  compatible.

- 2026-12-08 `37b7978a7` **ASoC: dt-bindings: cirrus,cs48l32: Add the microphone supply voltages**
  The voltages of VOUT_MIC, which LDO2 regulates for the microphone bias
  generator, and of MICBIAS1 depend on the board's microphones: Samsung's
  Galaxy Tab S6 (SM-T860) runs them at 2.0 V and 1.8 V, where the hardware's
  defaults are 2.5 V and 2.2 V. Add optional properties for both.

- 2026-12-08 `990a3bf50` **ASoC: cs48l32: Set the microphone supply voltages from the properties**
  Program LDO2's output (VOUT_MIC) and MICBIAS1's level from the optional
  cirrus,micvdd-microvolt and cirrus,micbias1-microvolt properties, as
  Samsung's driver for the Galaxy Tab S6 (SM-T860) does from its own device
  tree, leaving the hardware's defaults when they're absent.

- 2026-12-08 `88a027c57` **ASoC: cs48l32: Make <sound/cs48l32.h> self-contained**
  The header gives machine drivers the codec's clock and FLL IDs, but struct
  cs48l32 in it embeds an array of struct regulator_bulk_data, whose
  definition it doesn't include: a machine driver including it alone fails to
  build. Include <linux/regulator/consumer.h>.

- 2026-12-08 `dc58e492e` **ASoC: qcom: sm8250: Support Quinary MI2S capture, and a CS48L32 on it**
  Quinary MI2S was set up for playback only, and its bit clock, once started,
  was never stopped. Set capture up as playback, and run the bit clock, which
  both directions share, from the first stream's start to the last one's end.

- 2026-12-08 `7b823fbdd` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the codec and microphones**
  The tablet's two microphones are on a CS48L33 codec, on QUP SE3's SPI bus,
  which sends them to the ADSP on Quinary MI2S. Describe it as stock does: its
  interrupt on GPIO 12, its reset on PM8150L's GPIO 2, its 1.2 V core supply
  switched by GPIO 60, its other supplies on the always-on 1.8 V rail,
  differential inputs, and the microphone supply and bias at 2.0 V and 1.8 V.
  The main microphone is on IN1L, biased by MICBIAS1A, the sub microphone on
  IN1R, by MICBIAS1B; the codec's ASP1 sends them on the interface's second
  data line.

- 2026-12-08 `e9378edde` **ANDROID: gts6lwifi: Build the CS48L33 codec driver**

- 2026-12-15 `a726bdaa3` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: List what is still undescribed**
  The header still named the S2MM005, the SM5705's charger and fuel gauge and
  the Cirrus Logic audio path as undescribed, though the board now has all
  three. It lists what is left: the Wacom digitizer, the pogo-pin keyboard's
  controller and the grip sensors, which have no mainline drivers, and the
  PMIC's flash LED; the fingerprint sensor's bus belongs to the secure world.

- 2026-12-20 `c6d9531cf` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Audio over DisplayPort**
  An external display on the USB-C port played no sound: the sound card had no
  link to the DisplayPort controller's audio.

- 2026-12-20 `1000ae404` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: A second stream for the speakers**
  Android plays low-latency tracks and media on separate outputs: the first
  with short periods, the second with long ones, which wake the processor
  less. Both play the speakers.

- 2026-12-21 `834370274` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Declare the third and fourth DSP streams**
  The sound card's DisplayPort and deep buffer speaker links use the DSP's
  MultiMedia3 and MultiMedia4 front ends, but the ASM DAIs only register the
  front ends the device tree declares: without them, the card would wait for
  those DAIs and never come up. Declare them.

- 2026-12-21 `d4a6ae8f4` **ASoC: qcom: q6asm: Add a compressed stream's volume and session time**
  Compressed playback can't be scaled before it reaches the DSP, but streams
  open with no post processing topology, which has no volume control; and
  nothing asks the DSP how much a session has played.

- 2026-12-21 `f47b239b7` **ASoC: qcom: q6asm-dai: Add a volume to compressed playback, and its position**
  A compressed playback stream had no volume, so a player's volume did
  nothing, and its timestamp had no frames played, so a player could not tell
  its position.

- 2026-12-21 `0f335f645` **ASoC: qcom: q6asm-dai: Pause and end a compressed stream as it drains**
  A drain waits for the DSP's end of the stream, which the driver sends once
  the write of the last data completes. With all of the data played already,
  no write is left to complete, and the drain waits forever: send the end of
  the stream when the drain starts.

- 2026-12-21 `9a2fb8a8b` **ASoC: qcom: q6asm-dai: Keep a gapless next track's stream in hand once open**
  Setting the encoder delay after the next track is signalled opens the DSP's
  stream for it, which then waits for the current one to end, and the driver
  forgets it: a volume set until then misses it, so that the next track plays
  at the volume before, and closing the compressed stream before then leaves
  it open on the DSP.

- 2026-12-21 `2387f1a69` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Compressed playback for DisplayPort**
  Add the DSP's MultiMedia5 front end as compressed playback (compr device 4),
  for Android's offloaded playback to an external display: the DSP decodes,
  and the routing takes it to DISPLAY_PORT_RX. The speakers stay on PCM: their
  tuning and the rotation's stereo run in the audio HAL.

- 2026-12-22 `346303f9d` **ASoC: cs48l32: Suspend with the system**
  After a system suspend, the codec counted as active with its core supply off,
  and the kernel warned of an unbalanced regulator.

- 2026-12-24 `7fa84df77` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: A multichannel stream for the speakers**
  For 5.1 and the like, which the audio HAL plays without Android's mixer, along
  with the other streams.

- 2026-12-24 `6c3d4aa39` **ASoC: qcom: q6asm-dai: Start a stream prepared again from its first period**
  After an underrun, ALSA prepares the stream again, and its positions start
  from 0. The driver's didn't: it queued periods to the DSP without end, and
  played others than those written. It came to light with the new base, whose
  driver reports the position exactly: an empty stream now reaches ALSA's stop
  threshold.

- 2026-12-25 `829ef173d` **drm/msm/dp: Enable audio when a stream is opened**
  A regression of Linux 6.16, reported for other Qualcomm devices, too. The
  maintainers want it fixed there or in the DSP's port driver, not in the
  shared HDMI code.

- 2026-12-26 `4db128340` **ASoC: qcom: q6afe-dai: Stop a display's port before its controller**
  The other half of the fix above: the port started, but didn't stop.

- 2026-12-26 `61649ab15` **drm/msm/dp: Wait for the end of audio before the stream stops**
  After pulling the plug, the sound took four and a half seconds to go on from
  the speakers, three of them this wait. Without a plug pulled, closing the
  stream stops the port, as above.

- 2026-12-27 `538cde680` **ASoC: qcom: common: Power a back end's codecs down before its port stops**
  The amplifiers powered down after their frame sync had stopped. Needed for
  the next one, which stops their bit clock as well.

- 2026-12-27 `23f65edeb` **ASoC: qcom: sm8250: Stop a TDM interface's bit clock with its last stream**
  It ran from the first sound on, for good. To be tested: no pop, and no
  "Enable(0) failed" from the amplifiers, as a stream ends.

- 2026-12-27 `070dd24b3` **ASoC: qcom: q6asm-dai: Don't miss a volume set as a compressed stream opens**
  Set in between, it was kept for the next stream only.

- 2026-12-27 `414143efe` **ASoC: dt-bindings: cirrus,cs35l41: Add the Class H DSP input**
  For the next one.

- 2026-12-27 `86a46af90` **ASoC: cs35l41: Support firmware that takes the Class H level**
  Mainline gives the amplifiers' DSPs the boost voltage on their sixth input,
  stock's driver the Class H level.

- 2026-12-27 `774cbf993` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Give the amplifiers' DSPs stock's input**
  Found by comparing with stock's driver, for clicks at volume steps 14 and 15.
  Whether it is their cause is to be tested.

- 2026-12-28 `aa5954448` **ASoC: wm_adsp: Give a card that is bound again its firmware controls**
  After the ADSP restarts, the sound card is a new one, and the amplifiers'
  speaker protection had no controls on it. The HAL's side is in the AOSP tree.
  To be tested: sound a few seconds after the ADSP is made to restart.

- 2026-12-28 `25f9c9e19` **ASoC: qcom: sm8250: Play 24 bits on TDM ports**
  Stock plays 16. To be tested: the speakers are as loud as before. Far too
  quiet would mean that the ADSP takes the samples from the upper 24 bits.

- 2026-12-28 `6ac8798cd` **ASoC: wm_adsp: Report a voice trigger of any buffer**
  The CS48L33's firmware has three; a trigger was lost unless the last one had it.

- 2026-12-28 `fe30e2948` **ASoC: dt-bindings: cirrus,cs48l32: Allow a wakeup source**
  For the board's device tree, below.

- 2026-12-28 `e7f3a6c2d` **ASoC: cs48l32: Add the second voice control stream**
  The one that stock's hotword detector writes what it heard to.

- 2026-12-28 `db97b6f45` **ASoC: cs48l32: Let a voice trigger wake the system**
  The codec stays on in suspend while its DSP listens.

- 2026-12-28 `7827af5a2` **ASoC: qcom: sm8250: Clock the CS48L32 while its DSP listens**
  From the 32 kHz sleep clock, as on stock, since the ADSP's clock stops in
  suspend.

- 2026-12-28 `e87defeb0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Let the codec listen for hotwords**
  With the AOSP tree's sound trigger HAL. To be tested: recordings as before,
  also while a hotword is listened for, and a hotword waking the tablet. Its
  stream is the sound card's device 9: a link added before it moves it.

- 2026-12-28 `08c09c609` **arm64: dts: qcom: sm8150: Let the ADSP play on USB headphones**
  The ADSP's USB port, and an event ring of the USB controller's for it.

- 2026-12-28 `4f3844a22` **ANDROID: gts6lwifi: config: Build the ADSP's USB playback**
  Mainline's drivers. They also sit between the USB audio driver and every USB
  sound card: to be tested that headphones play as before without the ADSP.

- 2026-12-28 `51b8a25c6` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add USB headphones to the sound card**
  The stream is device 11, after the hotword's and the USB port's own. The AOSP
  tree's audio HAL uses it if the user turns that on.

- 2026-12-28 `f7dbe70bd` **ASoC: qdsp6: q6dsp-lpass-ports: Add DisplayPort's other rates**
  The rates that stock has.

- 2026-12-28 `b56d22de6` **ASoC: qcom: sm8250: Play a stream's own format over DisplayPort**
  Up to 7.1, 24 bits and 192 kHz. To be tested that a display plays Android's
  sound and MP3 files as before.

- 2026-12-28 `d30756816` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add a direct stream for displays**
  The sound card's device 12. The AOSP tree's audio HAL plays an app's 5.1, 7.1
  or high-resolution sound on it.

- 2026-12-28 `f9bf7362a` **ASoC: qdsp6: q6asm-dai: Record at up to 96 kHz**
  With longer periods, for the wider samples.

- 2026-12-28 `4dc489714` **ASoC: qdsp6: q6dsp-lpass-ports: Record 24 bits and 96 kHz on Quinary MI2S**
  The microphones' interface.

- 2026-12-28 `3a09d93de` **ASoC: qcom: sm8250: Record 24 bits and 96 kHz from the CS48L32**
  Stock recorded at 48 kHz only. To be tested: usual recordings as before, and
  `tinycap /data/local/tmp/a.wav -D 0 -d 1 -c 2 -r 96000 -b 24` with the
  microphones' routes on.

- 2026-12-28 `369393139` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: List the new streams' DAIs**
  Without them, `51b8a25c6` would have left the tablet without a sound card.

- 2026-12-28 `42c3db59a` **ASoC: qdsp6: q6asm: Refuse a session that is in use**
  High-resolution recording and a display's direct sound share the ADSP's last
  free session: only one of them runs at a time.

- 2026-12-30 `f66ecaccb` **ASoC: qdsp6: q6asm-dai: Take 24-bit samples as S32_LE**
  Build 181's speakers were 45 dB too quiet: the ADSP takes the samples from the
  upper 24 bits. High-resolution recordings were as much too loud. Needs the
  AOSP tree's change of the same day: an audio HAL that asks for S24_LE gets no
  sound card stream at all now. The levels are to be tested.

- 2026-12-30 `45716e338` **ASoC: dt-bindings: cirrus,cs35l41: Add a property to leave out the fs errata**
  For the next commit.

- 2026-12-30 `fbc31c61d` **ASoC: cs35l41: Support firmware tuned without the fs errata**
  Mainline always applies it, stock's driver only on request.

- 2026-12-30 `fc5e42902` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Run the amplifiers without the fs errata**
  Found by comparing with stock's driver, as the speakers still click from
  volume step 14 on. Whether this is the cause isn't known: to be tested, with
  the temperatures in the audio HAL's log (`AHAL_SpeakerAmps`).
