# Vibrator

The coin motor, on a regulator, driven by upstream's regulator-haptic driver.

See also: the AOSP tree's bringup-notes/vibrator.md, for the other tree's side, where it has one.

## Changelog

Every commit in this tree that adds or fixes it, oldest first, with what its message says it does.

- 2026-12-01 `282c20be0` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Add the vibrator**
  The vibrator is a linear resonant actuator, behind a driver chip that
  PM8150's GPIO 10 enables, and that takes a PWM: GCC's GP1 clock, out on GPIO
  136. The chip drives the motor at the PWM's rate divided by 128, and as
  strongly as its duty cycle departs from 50%; stock runs GP1 from the XO at
  26277 Hz (the motor at 205 Hz), and its duty cycle from 50% down to 26.5%.

- 2026-12-01 `8c69b371d` **ANDROID: gts6lwifi: Build the vibrator's drivers**
  The vibrator's PWM is a clock (pwm-clk), and pwm-vibrator drives it as a
  force feedback input device.

- 2026-12-02 `0be61e740` **arm64: dts: qcom: sm8150-samsung-gts6lwifi: Fix the vibrator**
  The vibrator is a coin motor that PM8150L's LDO7 powers: stock builds
  msm_vibrator (CONFIG_MSM_VIBRATOR), which turns the regulator on at 3.3 V
  (motor-vdd_type 1). The linear motor on GCC's GP1 clock that stock's
  samsung,vibrator node describes is for other boards: its driver
  (CONFIG_SS_VIBRATOR) isn't built, and driving it, the motor didn't move.

- 2026-12-02 `9f0fa5382` **ANDROID: gts6lwifi: Build the regulator haptic driver for the vibrator**
  In place of the PWM vibrator and the clock PWM: the vibrator is a coin motor
  on a regulator.
