# Video codecs

Venus (IRIS1) gets SM8150 support in upstream's driver, with stock's clock
rates and limits, built as modules that load their firmware from the vendor
partition. The driver declares its buffer counts as stock does, which the
firmware now takes. Decoding still failed at the start of every video: the
firmware got a buffer of the size Android first sets, long before it knew the
stream's. The driver now holds such buffers back, and the firmware's error is
gone, and the two agree on the size of the bitstream's buffers. H.264, HEVC, VP8
and VP9 play, with seeking. Screen recordings had a damaged frame or two, and
the ones made since the driver syncs the CPU's caches for the bitstream have
none. Stopping a recording of a picture that had been still for two seconds
found the encoder powered off, and its commands unread, and the firmware
crashed after most of them: it is resumed first now, and doesn't. The HEVC
decoder took the parameter sets, which Android sends in a buffer of their own,
for a picture, and waited for a buffer to put it in, for good: they now go out
with the next picture.
The clock rate is worked out as Qualcomm's driver does for IRIS1's two pipes,
which leaves it at 240 MHz for a screen recording, instead of 338, and has room
for encoding 3840x2160 at 60 frames per second (to be tested).
HEVC Main 10 and VP9 profile 2 are decoded to P010, 10 bits per sample, or to
NV12 if the client asks (to be tested; needs the AOSP tree's patches).
The encoder makes HEVC as well, with 10 bits per sample from P010 and HDR10's
metadata, writes the colours of the pictures into the stream, and has a constant
quality for still pictures (to be tested; Android's part needs the AOSP tree's
patches).
A client that asks for the decoder's compressed format (UBWC) gets the pictures
it predicts from, without a second copy (to be tested).
A recording with the Camera app hung the encoder with its first frame, because
of its variable bitrate: the same settings at a constant one encode. Setting the
encoder up more as Qualcomm's driver does (bitrate savings, low delay, the layer
of the bitrate) didn't help, and hung it at a constant one too, in kernel build
181. The encoder is back to what worked in build 167, and gives a constant
bitrate to a client that asks for a variable one (to be tested). What the
firmware hangs on isn't known. One thing left that differs from Qualcomm's
driver is the second core (CVP), which it powers with the first and this one
leaves off.
MPEG-2 hangs the firmware after about two seconds. It is the only format that
runs on one of the two pipes, as with Qualcomm's driver. The AOSP tree doesn't
offer it.
After a hang, the driver restarts the firmware when it doesn't answer or keeps
busy, as Qualcomm's does. With a video playing that failed over and over, and
the tablet could restart: the core stayed powered, and buffers were freed while
it still used them. It is now switched off first, whatever is open, no buffer is
freed before that, and the driver gives up after three tries until the next
start of the tablet (to be tested).
Android's V4L2 codecs look for Venus among /dev/video0 to 9, so the camera
subsystem is a module loaded after Venus.

See also: the AOSP tree's bringup-notes/video-codecs.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-12-08 `bfc2cb02b` **media: venus: hfi_cmds: Pack the work route for HFI 4XX too**
  The work route property (the number of video pipes a session uses) was only
  packed for HFI 6XX, though HFI 4XX firmware takes it too: Qualcomm's
  downstream driver sets it on SM8150, whose firmware speaks HFI 4XX.

- 2026-12-08 `c2d15843a` **dt-bindings: media: Add Qualcomm SM8150 Venus**
  SM8150's video encoder and decoder is a Venus with an IRIS1 wrapper and one
  video codec core. It is clocked and powered like SDM845's, with one core's
  clocks and power domain instead of two (SM8150's second codec power domain
  and clock are its computer vision processor's), and its performance levels
  on MMCX.

- 2026-12-08 `6490db609` **media: venus: Add SM8150 support**
  SM8150's Venus has an IRIS1 wrapper, which the driver knows of but no
  platform uses. Its firmware speaks HFI 4XX and its registers are laid out as
  SDM845's (AR50), so it takes the HFI 4XX paths, with what Qualcomm's
  downstream driver for SM8150 does differently for IRIS1: unmask the watchdog
  and CPU interrupts, as IRIS2 does, rather than set the codec's alone; set
  the CPU's clock gating and clock configuration back to their defaults
  (WRAPPER_CPU_CGC_DIS, WRAPPER_CPU_CLOCK_CONFIG) once the clocks are on;
  decode on both of its video pipes (the work route), as IRIS2 does.

- 2026-12-08 `6bde4f5c3` **arm64: dts: qcom: sm8150: Add the video codec**
  Add the Venus video encoder and decoder, with the clocks, power domains,
  interconnect paths and SMMU stream Qualcomm's downstream device tree gives
  it on SM8150 v2, and the operating points of its core clock (240 to 533 MHz,
  at low SVS to turbo on MMCX), as downstream's clock driver allows them. Its
  firmware goes in the reserved venus_mem.

- 2026-12-08 `16771de8b` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Enable the video codec**
  Enable Venus with its Samsung-signed firmware, from the tablet's firmware
  partition, as the GPU's zap shader.

- 2026-12-08 `98d961ce6` **ANDROID: gts6lwifi: Build the video codec driver**
  Build Venus as a module, which Android loads once /vendor, with the firmware
  partition linked into /vendor/firmware, is mounted: it loads its firmware
  when it probes.

- 2026-12-08 `6428ed170` **dt-bindings: media: qcom,sm8150-venus: Add the bridge resets**
  Qualcomm's downstream driver resets SM8150's AHB to AXI bridge at each power
  on: the controller's bus and core clocks, and the codec core's bus. Describe
  the three resets.

- 2026-12-08 `8907097de` **media: venus: Reset SM8150's AHB to AXI bridge**
  Qualcomm's downstream driver resets IRIS1's AHB to AXI bridge each time it
  powers the core on (its VPU5 "prepare_ahb2axi_bridge"): the controller's bus
  and core clocks and the codec core's bus, asserted and deasserted before the
  clocks are enabled. The HFI 4XX power path does that for a platform's
  resets, at power on and off; SM8150 had none.

- 2026-12-08 `1b4897f7e` **arm64: dts: qcom: sm8150: Give the video codec its bridge resets**
  The AXIC and core clocks' resets, and AXI0's, as Qualcomm's downstream
  device tree gives them (it also resets AXI1, the computer vision
  processor's).

- 2026-12-08 `a3ea295ef` **ANDROID: gts6lwifi: Build the video clock controller**
  The video codec never probed: of its suppliers, the video clock controller
  (clock-controller@ab00000, qcom,sm8150-videocc) had no driver, as the config
  fragment had it off, and the codec waited for it for good. Both, unprobed,
  also held the GCC's and the RPMh power domains' sync_state back. Build it
  in, as the GPU's and display's are.

- 2026-12-08 `816d64acd` **media: venus: venc: Run IRIS1's encoder on both pipes**
  The decoder sets IRIS1's work route to its two pipes; the encoder set none,
  and ran with the firmware's default. Samsung's SM8150 driver
  (msm_vidc_decide_work_route()) runs the encoder on both pipes too, except on
  one for VP8, for slices of a set size in bytes, and for constant bitrate up
  to 720p at 30 frames per second, unless at constant quality. Do the same,
  before setting the work mode, as it does.

- 2026-12-14 `e33c90ec2` **media: venus: vdec: allow G_FMT on CAPTURE before the source change event**
  The stateful decoder interface says that, until the decoder signals
  V4L2_EVENT_SOURCE_CHANGE, VIDIOC_G_FMT, VIDIOC_S_FMT, VIDIOC_TRY_FMT and
  VIDIOC_REQBUFS on the CAPTURE queue "will not return the real values for the
  stream": they still succeed. Venus fails VIDIOC_G_FMT on CAPTURE with
  -EINVAL in that state, for a client subscribed to the event.

- 2026-12-15 `87e3c52c9` **ANDROID: gts6lwifi: config: Build in dynamic debug**
  gki_defconfig has the dynamic debug core only, for modules built with it, so
  drivers' debug messages can't be switched on at run time. The video codec
  driver prints its firmware's messages, which say why it refuses a session,
  as debug messages: the decoders failed with "session error 1009" and nothing
  else.

- 2026-12-20 `b47cbaccf` **media: venus: Read the version of IRIS firmware**
  The firmware for SM8150's IRIS1 names itself "14:VIDEO.IR.1.2-00065-PROD-4",
  which none of the known patterns matches: the driver logs "error reading F/W
  version" and checks every feature against version 0.0.0. Read it as the
  others.

- 2026-12-20 `3b06a69e9` **media: venus: Declare buffer counts on IRIS1 as Qualcomm's driver does**
  On SM8150 (IRIS1, HFI 4XX), the firmware answers every decoding session with
  a session error, HFI_ERR_SESSION_INSUFFICIENT_RESOURCES, right after the
  session starts and before any bitstream is queued.

- 2026-12-22 `a80d68315` **media: venus: Hold capture buffers back until the source change event**
  Android's decoder gives the coded size as -1 x -1, taken for 4096x4096, then
  queues a 96x96 buffer, which the firmware refused as too small.

- 2026-12-22 `bec223857` **media: venus: vdec: Take the client's bitstream buffer size**
  Android asks for 2 MB and allocates that, but the driver raised it to 12 MB
  for the 4096x4096 it had taken -1 x -1 for: the first buffer was refused.

- 2026-12-22 `617c2486f` **media: venus: venc: Return the bitstream buffer size that was set**
  Android allocates what VIDIOC_G_FMT says, which was less than what
  VIDIOC_S_FMT had agreed on: the encoder's first output buffer was refused.

- 2026-12-22 `6c19a13f8` **media: venus: vdec: Accept the current capture format while there are buffers**
  Once the stream's size is known, Android sets the format it was just told
  before it frees the old buffers. The driver refused that, which ended VP8
  and VP9 playback.

- 2026-12-22 `3727db525` **media: venus: Tell the firmware of buffers with parameter sets only**
  Android sends the parameter sets of H.264 and HEVC streams in buffers of
  their own, which the firmware took for pictures, and waited: say what they
  are.

- 2026-12-22 `ffdaf2be1` **media: venus: Sync the bitstream dma-bufs for the CPU**
  The caches of the bitstream's buffers, which are the client's, were only
  synced at their first use. Venus doesn't see the CPU's caches, and Android
  doesn't sync them either: most likely what damaged frames in recordings.

- 2026-12-22 `2abe4f1a4` **media: venus: Send HEVC parameter sets along with the next picture**
  The firmware made a picture of a buffer with nothing but HEVC's parameter
  sets, in spite of the flag, and never announced the stream's size. The driver
  keeps them, and sends them in front of the next picture.

- 2026-12-22 `27cf1b2f0` **media: venus: venc: Have the power on to stop**
  Two seconds without a frame power the encoder off. Stopped then, it got its
  commands only at the next power-on, with its buffers gone. The commands that
  drain the decoder and the encoder needed the power as well.

- 2026-12-25 `d78f950ec` **drm/msm: Map several pages of a buffer for each fault**
  For the CPU's reads of a screen recording's frames, and all other mappings
  of graphics buffers.

- 2026-12-25 `66776f36c` **drm/msm: Map large pages of a buffer as such**
  8 faults for such a frame, where the pages and the address allow it.

- 2026-12-27 `501cc70cb` **media: venus: Take IRIS1's two pipes into account for the clock**
  Every session was taken for twice the work it is, and 3840x2160 at 60 frames
  per second refused to encode. The formula is Qualcomm's now, for IRIS1 alone.
  To be tested on the tablet, as the three below.

- 2026-12-27 `bd2f867c4` **media: venus: vdec: Decode MPEG-2 and interlaced H.264 on one pipe**
  As Samsung's driver has it.

- 2026-12-27 `7222c876f` **media: venus: venc: Limit IRIS1's best quality as Qualcomm's driver does**
  Above 1920x1088 at 30 frames per second, the encoder is always in the mode
  that saves power, as on stock.

- 2026-12-27 `6d3d80f67` **media: venus: Allow for 480 frames per second**
  For 1920x1080, which is what the hardware does at most.

- 2026-12-27 `1d3cb448a` **media: venus: vdec: Use a stride of 256 bytes for P010**
  To be tested on the tablet, as the three below. The picture's size only
  matters for widths such as 1088 or 1344: 1920, 2560 and 3840 were right.

- 2026-12-27 `8230f60e8` **media: venus: Take streams with 9 bits, or mixed depths, for 10 bit ones**
  Rare streams: nearly all 10-bit video has 10 bits in both luma and chroma.

- 2026-12-27 `6047587a4` **media: venus: vdec: Don't offer VP9 profiles 1 and 3**
  The hardware never had them.

- 2026-12-27 `db03fa88b` **media: venus: vdec: Add the HEVC profile, level and tier controls**
  Android's codec service only passes on streams that these list, and took
  the decoder for one of 8-bit video.

- 2026-12-27 `6ba0cfdf2` **media: venus: Power the core off to recover, and recover once at a time**
  Before a restart of the firmware, the core mostly stayed powered. To be tested
  on the tablet, as the three below.

- 2026-12-27 `183279222` **media: venus: Turn a video core off even if it hangs**
  Its clocks and power domain stayed on for good.

- 2026-12-27 `633305d8a` **media: venus: Restart firmware that doesn't answer**
  A session's timeouts passed without consequence, and the next session ran
  into the same firmware. Qualcomm's driver restarts it as well.

- 2026-12-27 `bd3c44b6a` **media: venus: Restart firmware that keeps busy or whose watchdog bites**
  A recording with the Camera app hung the encoder with its first frame, and
  no video played or recorded until a restart of the tablet: runtime PM had
  given up on Venus. What hangs the encoder isn't known yet.

- 2026-12-28 `f42350083` **media: venus: Allow H.264 level 5.2**
  What 3840x2160 at 60 frames per second needs. To be tested on the tablet, as
  the seven below.

- 2026-12-28 `134c38cb2` **media: venus: venc: Set the tier of HEVC streams**
  The firmware got none of the tiers that it knows.

- 2026-12-28 `f1440b897` **media: venus: venc: Say in the stream what colours the pictures have**
  Players had to guess: Android takes 4K videos for BT.2020.

- 2026-12-28 `c7702dcac` **media: venus: venc: Accept streams without periodic I-frames**
  Android's codec service asks for the I-frames itself. The encoder made one
  after every 29 P-frames all the same.

- 2026-12-28 `f05a7ed9b` **media: venus: venc: Support constant quality on HFI 4XX**
  Only for HEVC streams of nothing but I-frames, as on stock: HEIC photos.

- 2026-12-28 `5cfa2e554` **media: venus: venc: Limit the quantizer of 8-bit HEVC streams**
  To 51; 63 is for 10 bits per sample.

- 2026-12-28 `ee4845479` **media: venus: venc: Take 10-bit pictures on IRIS1**
  For recording HDR video, which stock's Android doesn't offer.

- 2026-12-28 `3f76bd511` **media: venus: venc: Keep the delay low at a constant bitrate**
  For video calls and screen casting, as Qualcomm's driver does.

- 2026-12-28 `f3bbeee59` **media: venus: vdec: Send MPEG-2's headers with the next picture**
  Not seen, but expected from what HEVC did. To be tested on the tablet.

- 2026-12-28 `7e3ae12f7` **media: venus: vdec: Add the MPEG-2 profile and level controls**
  For Android's codec service, which now offers MPEG-2.

- 2026-12-28 `53f76a586` **media: venus: vdec: Keep the list of referenced buffers over a flush**
  A seek could put a buffer on it twice, or give the firmware one that it still reads.

- 2026-12-28 `a994bcaf4` **media: venus: vdec: Give IRIS1's clients the decoder's compressed pictures**
  Each picture is written once then, not twice, and the driver's own buffers go.

- 2026-12-28 `82531e8ca` **media: venus: vdec: Keep the crop as the client picks another format**
  For compressed pictures, and for 10-bit videos that an app takes with 8 bits.

- 2026-12-29 `f8b8139f4` **media: venus: venc: Turn on bitrate savings on IRIS1**
  The likely cause of the hang at a variable bitrate: stock never encodes without it.

- 2026-12-29 `e35855cb0` **media: venus: venc: Set IRIS1's bitrate and LTR as Qualcomm's driver does**
  What was left that differs from stock in how the bitrate is set up.

- 2026-12-30 `df78c6de7` **Revert "media: venus: venc: Set IRIS1's bitrate and LTR as Qualcomm's driver does"**
  The encoder gave no frame at all in build 181. One of this and the next two is why.

- 2026-12-30 `a3eef54f8` **Revert "media: venus: venc: Turn on bitrate savings on IRIS1"**
  The variable bitrate still hung with it.

- 2026-12-30 `27c2ecb40` **Revert "media: venus: venc: Keep the delay low at a constant bitrate"**
  Its shorter delay is gone again. It was never seen to work.

- 2026-12-30 `f6f994b9a` **media: venus: venc: Give IRIS1 a constant bitrate for a variable one**
  With a constant bitrate, the Camera app records as other apps do.

- 2026-12-30 `454641883` **media: venus: core: Stop a hung core for certain, and don't retry for good**
  For a video that plays while the encoder or another video hangs the firmware.
