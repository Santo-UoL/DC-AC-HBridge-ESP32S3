# CLAUDE.md

PlatformIO/Arduino firmware for a **Waveshare ESP32-S3-Touch-LCD-1.47** (ESP32-S3R8, 16MB flash, 8MB octal PSRAM; env `ws_s3_touch_lcd_147`, board `esp32-s3-devkitc-1` with overrides) mounted on the **DC-AC HBridge ESP32S3** PCB. See `README.md` for the pin map, modes and serial commands.

## Commands

On Windows the `pio` on PATH may be an Anaconda build that crashes on esptool output; use the penv binary:

```powershell
$env:PYTHONUTF8="1"; $env:PYTHONIOENCODING="utf-8"
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run            # build
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run -t upload  # flash over USB
```

No unit tests; verification is on-device via the serial console (`HELP`, `VER`, `STAT`).

## Architecture

- `src/main.cpp`: serial command parser, protection (ILIM / VMAX trips), telemetry, non-blocking `loop()`.
- `lib/HBridge`: full bridge on one MCPWM timer (ESP-IDF 5 `mcpwm_prelude.h` API, not the legacy `driver/mcpwm.h`). Two operators (one per leg), each with an active-high complementary dead-time pair. SQ uses an up-counting timer; SPWM uses up-down with compare values updated in the timer `on_empty` ISR from a Q15 sine table (integer only: no FPU in ISRs on Xtensa). `start()` builds everything, `stop()` tears it all down and parks the pins low, so parameter changes that need a new timer restart the bridge.
- `lib/PowerSense`: VIN / ISENSE / VA / VB on ADC1 with `analogReadMilliVolts`, sampled non-blocking and published every 200 ms.
- `lib/StatusLed`: LED_STAT (GPIO7) patterns.
- `lib/StatusDisplay`: on-board JD9853 LCD via Arduino_GFX 1.6.9 (`Arduino_ST7789` object plus Waveshare's JD9853 register sequence), drawn into an `Arduino_Canvas` frame buffer and flushed by a FreeRTOS task pinned to core 0. The panel stays at rotation 0; the canvas (native 172x320) does the rotation in software, so orientation changes need no new buffer. The same task polls the AXS5106L touch (Wire on GPIO42/41, INT flag on 48) and turns a horizontal swipe into a quarter turn; `_onSwipe()` maps the panel-frame swipe vector to the viewer's frame with the same per-rotation mapping as `Arduino_Canvas`. The rotation goes to NVS only while the bridge is off (flash writes stall the non-IRAM MCPWM ISR). `main.cpp` only calls `publish()` with a `StatusSnapshot` (copied under a spinlock); never draw from `loop()`, which shares core 1 with the MCPWM ISR and the ADC sampling.

Pin maps and constants live in each `lib/<Name>/<Name>.h` and come from the EasyEDA netlist (backup zip in `Documents\EasyEDA-Pro\online-projects-backup\DC-AC-HBridge-ESP32S3`). Those headers are the source of truth.

Gotcha: forcing an H generator low drives its L output high (the force acts before the dead-time stage), which turns the low side on. `stop()` uses that on purpose to freewheel the load, then deletes the generators and drives all four pins low.
