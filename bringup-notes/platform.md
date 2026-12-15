# Platform

The board's device tree, from Samsung's, on upstream's SM8150 one: memory map,
SoC ID (SM8150P), clocks and pin control.

See also: the AOSP tree's bringup-notes/platform.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, and what it adds or fixes.

- 2026-11-25 `4bc5793ae` **dt-bindings: arm: qcom,ids: Add SoC ID for SM8150P**
  SM8150P is the SoC ID 361 variant of SM8150. Some Samsung Galaxy Tab S6 Wi-
  Fi (SM-T860) board revisions ship with it, and Samsung's bootloader matches
  the appended device tree on this ID.

- 2026-11-25 `9f3c0713d` **soc: qcom: socinfo: Add SM8150P SoC ID**
  Add the SM8150P (ID 361) entry so socinfo reports the machine name instead
  of the raw ID on boards built with this variant.

- 2026-11-25 `6ba1c70d1` **dt-bindings: arm: qcom: Add Samsung Galaxy Tab S6 Wi-Fi**
  Document the samsung,gts6lwifi compatible for the Samsung Galaxy Tab S6 Wi-
  Fi (SM-T860), an SM8150 based tablet.

- 2026-11-26 `7e02068ca` **ANDROID: gts6lwifi: Turn off module symbol versions**
  Symbol versions let a kernel refuse modules built against another kernel's
  ABI, as GKI does for vendor modules. This kernel only ever loads the modules
  from its own build. Computing the versions runs nm on every object, and
  gendwarfksyms on every object that exports symbols, outside ccache: about a
  sixth of a cached CI build.

- 2026-12-01 `2463e8198` **clk: qcom: gcc-sm8150: Use the GP clock ops for the GP clocks**
  The GP clocks go out on pins, for whatever a board needs: vibrators, through
  clk-pwm, need a few tens of kHz, which no entry of the frequency table
  gives. As on SDM845, use clk_rcg2_gp_ops, which compute the M/N and pre-
  divider for any rate from the current parent, and leave the table empty.

- 2026-12-15 `9e9694b7b` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Merge L14A's two comments**
  The supply's two stacked comments become one. It says what the supply feeds,
  and that it stays on until both users let it go. Comments only: the DTBs
  decompile to the same source as before.
