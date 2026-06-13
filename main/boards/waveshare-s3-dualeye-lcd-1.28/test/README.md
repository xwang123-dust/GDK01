# Dualeye Board Test Modes

This folder contains click-driven test features for `waveshare-s3-dualeye-lcd-1.28`.

## How To Use

- `BOOT single click`: run action of current mode.
- `BOOT long press`: switch to next enabled mode.
- `PWR long press`: power off the board (not a test mode action).

Mode switch order follows `test_mode_manager.h`.

## Modes

1. `NORMAL`
- Single click toggles chat state.
- If device is starting and Wi-Fi is not connected, it resets Wi-Fi configuration.

2. `TEST_JPG_SHARED`
- Single click switches to next JPG shared animation.

3. `TEST_JPG_DUAL`
- Single click switches to next JPG dual animation.

4. `TEST_SERVO`
- Single click toggles servo sweep on/off.

5. `TEST_DISPLAY`
- If backlight mode is `GPIO`: single click toggles display ON/OFF.
- If backlight mode is `PWM`: single click decreases brightness by 10%.
- In `PWM` mode, when brightness reaches `0%`, display is turned OFF.
- Next click from `0%` restores display ON and restores brightness.

6. `TEST_MC34X9_DUMP`
- Single click toggles acceleration dump output.
- Print `raw xyz`, converted `g`, and interrupt bits.

7. `TEST_BMM350_DUMP`
- Single click toggles magnetic dump output.
- Print `raw xyz/temp`, compensated `uT`, `temp`, and `drdy/irq` state.

8. `TEST_AW9320X_DUMP`
- Single click toggles touch dump output.
- If touch driver is `AW93208`: print `diff/raw`.
- If touch driver is `AW933XX`: print `diff/base`.

9. `TEST_AUDIO_HTTP_DUMP`
- Single click toggles audio HTTP debug dump.

10. `TEST_BATTERY_INFO`
- Single click logs battery and NTC temperature snapshot.

11. `TEST_DEEP_SLEEP`
- Entering this mode selects `MODEM_SLEEP` first.
- Single click when idle enters the selected sleep mode.
- Single click after `MODEM_SLEEP` exit advances to `LIGHT_SLEEP`.
- Wake from `LIGHT_SLEEP` by `BOOT` key, then the next selected mode becomes `DEEP_SLEEP`.
- Wake from `DEEP_SLEEP` returns to the `TEST_DEEP_SLEEP` start state and reselects `MODEM_SLEEP`.

## Build-Time Enable Switches

Main switches are defined in:
- `../config.h`

Key macros:
- `BOARD_TEST_MODE_ENABLE`
- `BOARD_TEST_MODE_JPG_SHARED_ENABLE`
- `BOARD_TEST_MODE_JPG_DUAL_ENABLE`
- `BOARD_TEST_MODE_SERVO_ENABLE`
- `BOARD_TEST_MODE_DISPLAY_ENABLE`
- `BOARD_TEST_MODE_MC34X9_DUMP_ENABLE`
- `BOARD_TEST_MODE_BMM350_DUMP_ENABLE`
- `BOARD_TEST_MODE_SENSOR_DUMP_HZ`
- `BOARD_TEST_MODE_TOUCH_DUMP_ENABLE`
- `BOARD_TEST_MODE_AUDIO_HTTP_DUMP_ENABLE`
- `BOARD_TEST_MODE_BATTERY_ENABLE`
- `BOARD_TEST_MODE_DEEP_SLEEP_ENABLE`
