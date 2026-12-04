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
| 41, 42 | J4.5, J4.6 | – | touch I2C on the Waveshare board, not connected |

Current sign: positive = PHA → OUTA (leg A sourcing into the load).
All sense inputs are ADC1, so they still work with WiFi on.

## Modes

- **SQ**: bipolar 50 % square at `F` Hz (5 Hz – 100 kHz). Leg A high for the first half period, leg B
  for the second. Full VIN appears across the load as soon as it starts.
- **SPWM** (default): unipolar centre-aligned sine PWM. Carrier `FC` (default 20 kHz), fundamental `F`
  (default 50 Hz), modulation index `M` (default 0.8, max 0.95) ramped from 0 at `RAMP` per second.
  Leg A duty = ½ + M/2·sin, leg B = ½ − M/2·sin, so the load sees ±M·VIN at 2·FC ripple.

Dead time (`DT`, default 300 ns) is inserted by MCPWM on both edges of each leg.

## Serial commands (115200, USB CDC)

| Command | |
|---|---|
| `ON` / `OFF` | start / stop. The bridge always boots OFF |
| `MODE SQ` / `MODE SPWM` | |
| `F <Hz>` | SQ output freq, or SPWM fundamental (≤ FC/10) |
| `FC <Hz>` | SPWM carrier, 2000–50000 |
| `M <0..0.95>` | SPWM modulation index |
| `RAMP <1/s>` | how fast M follows its target |
| `DT <ns>` | dead time, 50–5000 |
| `ILIM <A>` | software overcurrent trip (default 3 A) |
| `VMAX <V>` | software VIN trip (default 16 V) |
| `CAL` | re-measure the 0 A offset (bridge off) |
| `CLR` | clear a fault |
| `TEL <ms>` / `TEL OFF` | telemetry period (default 200 ms) |
| `ROT <0..3>` | LCD orientation (same as swiping) |
| `STAT`, `VER`, `HELP` | |

Telemetry line:

```
RUN:1 MODE:SPWM F:50.00 FC:20000 M:0.800/0.800 DT:300 VIN:7.02 VA:3.51 VB:3.49 I:0.002 IRMS:1.234 IPK:2.100 FLT:NONE
```

`VA`/`VB`/`I` are 200 ms averages, `IRMS`/`IPK` are over the same window (current sampled at 4 kHz).
Changing `MODE`, `FC`, `DT`, or `F` in SQ mode while running restarts the bridge; `F` and `M` in SPWM change on the fly.

`OFF` first turns both low sides on for 50 µs (the load current freewheels), then turns all four gates off.

## Hardware notes

- **High side has no bootstrap.** The TC4427 runs from VLOG and drives the high-side N-FET gate to VLOG
  referenced to GND, so the output can only rise to about VLOG − Vgs(on). Keep VIN well below VLOG
  (the LTspice model uses VIN 7 V, VLOG 12 V).
- **Protection is software only.** Overcurrent is checked on 4 kHz samples and needs two in a row over
  `ILIM`; it will not save the FETs from a hard short. The INA240 output saturates at about +3.6 A / −4.1 A.
- J4.4 ties the Waveshare 3V3 to the PCB 3V3 rail. With USB plugged in as well, both regulators drive that rail.
## LCD status screen

The on-board 1.47" LCD (JD9853, 172×320) shows, refreshed every 200 ms:

- header: **RUN** (green) / **OFF** (grey) / **FAULT** (red), mode and frequency
- large: VIN and I RMS
- VA, VB, I peak, I average, modulation index and carrier (SPWM), dead time, ILIM
- footer: the fault reason (clear with `CLR`) or VMAX

**Orientation:** swipe right on the screen to turn the picture a quarter turn, swipe left to turn it back
(landscape and portrait layouts), or send `ROT 0..3`. The choice is kept in NVS across reboots; it is
written only while the bridge is OFF, because a flash write would delay the SPWM interrupt.

Pins (on the Waveshare board, not the PCB): LCD SCK 38, MOSI 39, CS 21, DC 45, RST 40, backlight 46;
touch AXS5106L on I2C 0x63, SDA 42, SCL 41, RST 47, INT 48.
The screen and touch run in their own task on core 0, so they never block `loop()`.
`VER` reports `LCD:OK ROT:n TOUCH:OK`; every swipe is logged as `SWIPE:LEFT|RIGHT ROT:n`.

Not yet tested on hardware.
