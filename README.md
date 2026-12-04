# DC-AC H-bridge firmware

PlatformIO / Arduino (core 3.x, ESP-IDF 5.5) firmware for the **Waveshare ESP32-S3-Touch-LCD-1.47**
plugged into the **DC-AC HBridge ESP32S3** PCB (EasyEDA project, LTspice model in `../HBridge_DCAC_LTspice`).

It drives the full bridge (two TC4427 + two AO4882 half-bridges) from one MCPWM timer with
hardware dead time, and reads VIN, the load current (INA240A1) and both output nodes.

## Build / flash

```powershell
$env:PYTHONUTF8="1"; $env:PYTHONIOENCODING="utf-8"
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" run -t upload
& "$env:USERPROFILE\.platformio\penv\Scripts\platformio.exe" device monitor
```

Set `upload_port` / `monitor_port` in `platformio.ini` if the wrong COM port is picked.
If upload does not start, hold BOOT while plugging in USB.

## Pin map (from the PCB netlist)

| GPIO | Header pin | Net | Function |
|---|---|---|---|
| 3 | J3.8 | HA | U1 INA, leg A high side (Q1) |
| 4 | J3.9 | LA | U1 INB, leg A low side (Q1) |
| 1 | J3.6 | HB | U2 INA, leg B high side (Q2) |
| 2 | J3.7 | LB | U2 INB, leg B low side (Q2) |
| 5 | J3.10 | VSENSE | VIN / 5.545 (R15 100k, R16 22k) |
| 6 | J3.11 | ISENSE | INA240A1 out, 1.65 V at 0 A, 0.4 V/A (R13 20 mΩ × 20) |
| 9 | J4.9 | VA_SENSE | OUTA / 5.545 (R21/R22) |
| 8 | J4.10 | VB_SENSE | OUTB / 5.545 (R23/R24) |
| 7 | J4.11 | LED_STAT | D2 via R17, active high |
| – | J4.4 | 3V3 | board powered from the PCB 3V3 rail (after SW2) |
| 41, 42 | J4.5, J4.6 | - | touch I2C on the Waveshare board, not connected |

Current sign: positive = PHA → OUTA (leg A sourcing into the load).
All sense inputs are ADC1, so they still work with WiFi on.

## Modes

- **SQ** (default): AC square wave. Leg A is high for **Ton** (+VIN across the load), then leg B for
  **Toff** (-VIN), with no zero step between them. `F = 1 / (Ton + Toff)` (5 Hz - 100 kHz) and
  duty = Ton / (Ton + Toff) (1-99 %). Ton and Toff must each stay above 1 us and 2 x dead time.
  F, Ton, Toff and duty change on the fly while running (a period too long for the running timer restarts it).
- **SPWM**: unipolar centre-aligned sine PWM. Carrier `FC` (default 20 kHz), fundamental `F`
  (default 50 Hz), modulation index `M` (default 0.8, max 0.95) ramped from 0 at `RAMP` per second.
  Leg A duty = 1/2 + M/2 sin, leg B = 1/2 - M/2 sin, so the load sees +-M*VIN at 2*FC ripple.

Dead time (`DT`, default 300 ns) is inserted by MCPWM on both edges of each leg.

Settings (mode, both frequencies, duty, FC, M, RAMP, DT, ILIM, VMAX) and the screen orientation are
saved to NVS about 1.5 s after the last change, so the board comes back with the last values. In SQ mode
this also happens while the output runs (the square wave is pure MCPWM hardware); in SPWM the write waits
until the bridge is OFF, because a flash write would freeze the sine interrupt for a moment.
The bridge always boots OFF.

## Serial commands (115200, USB CDC)

| Command | |
|---|---|
| `ON` / `OFF` | start / stop |
| `MODE SQ` / `MODE SPWM` | |
| `F <Hz>` | SQ output frequency (keeps duty), or SPWM fundamental (<= FC/10) |
| `TON <us>` | SQ +V time, keeps Toff (F follows) |
| `TOFF <us>` | SQ -V time, keeps Ton (F follows) |
| `DUTY <%>` | SQ Ton share of the period, keeps F |
| `FC <Hz>` | SPWM carrier, 2000-50000 |
| `M <0..0.95>` | SPWM modulation index |
| `RAMP <1/s>` | how fast M follows its target |
| `DT <ns>` | dead time, 50-5000 |
| `ILIM <A>` | software overcurrent trip (default 3 A) |
| `VMAX <V>` | software VIN trip (default 16 V) |
| `CAL` | re-measure the 0 A offset (bridge off) |
| `CLR` | clear a fault |
| `TEL <ms>` / `TEL OFF` | telemetry period (default 200 ms) |
| `REC ON [ms]` / `REC OFF` / `REC` | record to the SD card (default one row per 200 ms), stop, status |
| `ROT <0..3>` | LCD orientation (same as swiping) |
| `TDBG ON` / `TDBG OFF` | log every touch press/release (position, zone, hold time) |
| `STAT`, `VER`, `HELP` | |

Telemetry line:

```
RUN:1 MODE:SQ F:20000.000 D:80.0 TON:40.00 TOFF:10.00 FC:20000 M:0.000/0.800 DT:300 VIN:7.02 VA:3.51 VB:3.49 I:0.002 IRMS:1.234 IPK:2.100 FLT:NONE REC:0
```

`VA`/`VB`/`I` are 200 ms averages, `IRMS`/`IPK` are over the same window (current sampled at 4 kHz).
Changing `MODE`, `FC` or `DT` while running restarts the bridge.

`OFF` first turns both low sides on for 50 us (the load current freewheels), then turns all four gates off.

## Hardware notes

- **High side has no bootstrap.** The TC4427 runs from VLOG and drives the high-side N-FET gate to VLOG
  referenced to GND, so the output can only rise to about VLOG − Vgs(on). Keep VIN well below VLOG
  (the LTspice model uses VIN 7 V, VLOG 12 V).
- **Protection is software only.** Overcurrent is checked on 4 kHz samples and needs two in a row over
  `ILIM`; it will not save the FETs from a hard short. The INA240 output saturates at about +3.6 A / −4.1 A.
- J4.4 ties the Waveshare 3V3 to the PCB 3V3 rail. With USB plugged in as well, both regulators drive that rail.
## SD card recording

The TF slot of the Waveshare board (SDMMC 4-bit: CLK 16, CMD 15, D0 17, D1 18, D2 13, D3 14; FAT32 card)
records CSV files `/LOG_0001.CSV`, `/LOG_0002.CSV`, ... Start and stop with the **REC** button on the
STATUS page or `REC ON [ms]` / `REC OFF` over serial. While recording, the button shows the elapsed time
and a red dot blinks in the header.

```
time_s,millis,run,mode,f_hz,duty_pct,ton_us,toff_us,m,dt_ns,vin_v,va_v,vb_v,i_avg_a,i_rms_a,i_pk_a,fault,event
0.000,51234,0,SQ,9700.000,50.0,51.55,51.55,0.000,300,0.030,0.440,0.000,0.0070,0.0080,0.0270,NONE,REC ON FW 0.5.0
```

- One row per 200 ms PowerSense window (or every `ms`, 200-60000), with the 200 ms averages, RMS and peak.
- Extra rows with the `event` column filled are added for ON/OFF, faults, CLR, every setting change
  (the command text, from touch or serial) and REC ON/OFF.
- The card is mounted at REC ON and unmounted at REC OFF, so take it out only when recording is off.
  Data is flushed to the card every second. A missing or full card shows as an error on the LCD.
- Card writes run in their own task on core 0, so a slow card never delays the protection checks in `loop()`.

## LCD and touch control

The on-board 1.47" LCD (JD9853, 172x320) is a touch control panel with three tabs at the top and the
output state on the right (**OUTPUT ON** green, **OFF** grey, **FAULT** red; tap it while running to stop;
in portrait it is a coloured lamp).

- **STATUS**: mode and output frequency, a live picture of the waveform (Ton/Toff to scale for SQ,
  the sine for SPWM) with Ton, Toff and duty below it, VIN and I RMS, VA/VB/I peak, DT, ILIM, VMAX,
  the **REC** button (SD card recording), and the big button: **START** (tap twice within 3 s: the first tap arms it, START?), **STOP**
  (one tap), or **CLEAR** when a fault is active.
- **GRAPH**: trend charts of VIN (top) and current (bottom: I RMS bright, I peak dim), one point per
  200 ms window, newest on the right. Each chart autoscales from 0 (1-2-5 full scale, label on the left);
  a green strip under the current chart marks when the output was on. Tap a chart to switch the span
  between 10, 30 and 60 s. The history (60 s) is kept while you are on other pages.
- **SET**: the settings list (SQ: mode, frequency, T on, T off, duty, dead time, I limit; SPWM: mode,
  frequency, modulation index, carrier, ramp, dead time, I limit). Tap a row, then **-** / **+**.
  Each tap is about 1 % (fixed steps for duty, DT, ILIM, M, FC, RAMP); hold to repeat, and after 2 s
  the step grows x10. On the mode row the buttons read SQ / SPWM (mode changes only while OFF).

The touchscreen sends the same text commands as the serial port (each is echoed as `> F 1000 (touch)`),
so limits and errors are the same; an error shows as a red line at the top for a few seconds.

**Orientation:** swipe across the screen. Left/right gives landscape, up/down gives portrait: from the
other orientation the picture turns a quarter turn in the swipe direction, and swiping the same way
again flips it 180 degrees. `ROT 0..3` does the same from serial. Kept in NVS like the settings.

Pins (on the Waveshare board, not the PCB): LCD SCK 38, MOSI 39, CS 21, DC 45, RST 40, backlight 46;
touch AXS5106L on I2C 0x63, SDA 42, SCL 41, RST 47, INT 48.
The screen and touch run in their own task on core 0, so they never block `loop()`.
`VER` reports `LCD:OK ROT:n TOUCH:OK`; every swipe is logged as `SWIPE:LEFT|RIGHT|UP|DOWN ROT:n`.
