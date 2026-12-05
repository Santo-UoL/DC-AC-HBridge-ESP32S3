# CLAUDE.md

PlatformIO/Arduino firmware for a **Waveshare ESP32-S3-Touch-LCD-1.47** (ESP32-S3R8, 16MB flash, 8MB octal PSRAM; env `ws_s3_touch_lcd_147`, board `esp32-s3-devkitc-1` with overrides) mounted on the **DC-AC HBridge ESP32S3** PCB. See `README.md` for the pin map, modes and serial commands.

## Commands

On Windows the `pio` on PATH may be an Anaconda build that crashes on esptool output; use the penv binary:

```powershell
$env:PYTHONUTF8="1"; $env:PYTHONIOENCODING="utf-8"
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run            # build
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run -t upload  # flash over USB
```

Don't pipe the upload into `Select-Object -First N`: PowerShell stops the pipeline once N lines match and kills esptool mid-write.

No unit tests; verification is on-device via the serial console (`HELP`, `VER`, `STAT`).

## Architecture

- `src/main.cpp`: text command parser shared by serial, touch and BLE (`handleCommand`), protection (ILIM on every 4 kHz current sample, VMAX on every 2 ms VIN sample, BLE link-loss stop for output started over BLE, START FAILED when a setter's restart fails), telemetry, settings in NVS namespace `cfg` (saved ~1.5 s after a change; while running only in SQ, since SQ needs no ISR; the LCD orientation is written from here too, never from the display task), non-blocking `loop()` fed to a 1 s task watchdog (`esp_task_wdt`, idle tasks not watched). Keep `loop()` free of anything that can block for close to a second.
- `lib/HBridge`: full bridge on one MCPWM timer (ESP-IDF 5 `mcpwm_prelude.h` API, not the legacy `driver/mcpwm.h`). Two operators (one per leg), each with an active-high complementary dead-time pair. SQ (AC square, +V for Ton then -V for Toff, no zero step) uses an up-counting timer with `update_period_on_empty` so F/Ton/Toff/duty change live (period and both compares); SPWM uses up-down with compare values updated in the timer `on_empty` ISR from a Q15 sine table (integer only: no FPU in ISRs on Xtensa). `start()` builds everything, `stop()` tears it all down and parks the pins low, so parameter changes that need a new timer restart the bridge.
- `lib/PowerSense`: VIN / ISENSE / VA / VB on ADC1 with `analogReadMilliVolts`, sampled non-blocking (I every 250 us, V every 2 ms) and published every 100 ms. `calibrateZero` refuses an offset more than 150 mV from 1650 mV. `captureScope` (the `ISCOPE` command) is the one blocking read: up to 250 sets of I/VA/VB/VIN, at most 250 ms, with its own ILIM/VMAX check per sample; one set takes ~225 us because each `analogReadMilliVolts` is ~56 us.
- `lib/StatusLed`: LED_STAT (GPIO7) patterns.
- `lib/StatusDisplay`: boot screen (`_drawSplash`, drawn in `begin()` and held `LCD_SPLASH_MS` by the task: University of Leeds logo from `LeedsLogo.h`, 8-bit coverage masks blended onto `C_BG`, plus "LIRMM" and the version passed to `begin()`). On-board JD9853 LCD via Arduino_GFX 1.6.9 (`Arduino_ST7789` object plus Waveshare's JD9853 register sequence), drawn into an `Arduino_Canvas` frame buffer and flushed by a FreeRTOS task pinned to core 0. The panel stays at rotation 0; the canvas (native 172x320) does the rotation in software. The same task reads the AXS5106L touch (Wire on GPIO42/41, INT on 48, and every tick while a finger is down), maps panel points to screen points per rotation (`_toScreen`), hit-tests the zones registered while drawing, and handles tabs (STATUS / SET / GRAPH), -/+ with hold-repeat, double-tap START, and swipe rotation (horizontal swipe = landscape, vertical = portrait; same orientation again = 180 flip). It never touches the bridge: it posts text commands to a queue that `loop()` pops (`popCommand`) and runs through `handleCommand`, so touch and serial share validation. `main.cpp` only calls `publish()` with a `StatusSnapshot` (copied under a spinlock); never draw from `loop()`, which shares core 1 with the MCPWM ISR and the ADC sampling.
- `lib/SdLogger`: CSV recording to the Waveshare TF slot (SD_MMC 4-bit, falls back to 1-bit). `loop()` only queues `LogRow`s; mounting, file creation (`/LOG_nnnn.CSV`), writes and the 1 s flush+fsync happen in a task on core 0, and results come back as text through `takeMessage()`. The card is mounted only while recording. SD writes do not touch the internal flash, so unlike NVS they are fine while the bridge runs.
  GRAPH keeps a 600-sample ring buffer (60 s at 10 per second) of VIN, I RMS, I peak and on/off, filled in the display task whenever `StatusSnapshot::seq` (the PowerSense window counter set by `main.cpp`) changes.
- `lib/BleLink`: NimBLE-Arduino 2.x Nordic UART Service ("DCAC-HBridge"). RX writes are split into lines and queued; `loop()` pops them (`pollBle`) into `handleCommand`, like serial and touch. All output in `main.cpp` goes through `out` (a `Print` that writes to `Serial` and forwards each finished line to `BleLink::send`, which splits it into MTU-3 notifies), so use `out.printf`, never `Serial.printf`, for anything the GUI should see.
- `lib/Fonts`: FreeSans GFX fonts copied from Adafruit GFX; include them only after `Arduino_GFX_Library.h`.

Pin maps and constants live in each `lib/<Name>/<Name>.h` and come from the EasyEDA netlist (backup zip in `Documents\EasyEDA-Pro\online-projects-backup\DC-AC-HBridge-ESP32S3`). Those headers are the source of truth.

Gotcha: the AXS5106L reports a lift as one point with event bits `d[2] >> 6 == 1` and keeps returning that report while the panel is polled, so `_readTouch()` must treat event 1 (and 3) as no touch; ignoring it made -/+ "stick" and auto-repeat. `TDBG ON` logs every press/release.

Gotcha: range checks on floats must be written `if (!(x >= lo && x <= hi)) return false;`. The form `x < lo || x > hi` is false for NaN, and `atof("NAN")` parses (`M NAN` used to be accepted and saved to NVS).

Gotcha: any flash write (NVS, NimBLE bond store) stalls both cores and masks the SPWM `on_empty` ISR, which is not IRAM-safe in the prebuilt Arduino core. Nothing that writes flash may run from the display or recorder tasks while SPWM runs; route it through `loop()`'s save rule.

Gotcha: forcing an H generator low drives its L output high (the force acts before the dead-time stage), which turns the low side on. `stop()` uses that on purpose to freewheel the load, then deletes the generators and drives all four pins low.
