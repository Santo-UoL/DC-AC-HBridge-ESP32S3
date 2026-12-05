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

## Protection and failsafes

| | |
|---|---|
| Overcurrent | 4 kHz current samples, two in a row over `ILIM` trip `FAULT:OVERCURRENT`. `ILIM` is limited to 0.1-3.5 A: the INA240 output saturates near +3.6 A, so a higher limit could never trip |
| Overvoltage | every 2 ms VIN sample, two in a row over `VMAX` trip `FAULT:OVERVOLTAGE` (was the 100 ms average); `ON` is refused while VIN > VMAX |
| BLE link lost | output turned on over BLE is stopped when that BLE link drops (`FAULT:BLE LINK LOST`): the GUI and its STOP button are gone. Output started from the screen or USB keeps running |
| Restart failed | `MODE`/`F`/`DT`/`FC` restart a running bridge; if that fails the output is off and `FAULT:START FAILED` is set |
| Watchdog | `loop()` (which runs the protection) must come round within 1 s, else the chip resets; the gates are parked low at boot and the bridge stays OFF. `VER` shows `RESET:<reason>` and the boot log warns after a watchdog or panic reset |
| Input checks | every setter refuses NaN (`M NAN` used to pass and was saved); command lines that are too long (serial 95, BLE 47 characters) are refused, never cut off and run; `CAL` keeps the old offset if the reading is more than 150 mV from 1650 mV (dead INA240 or current flowing) |
| Dead time | rounded up to whole timer ticks, never down (at 50 Hz SQ the tick is 500 ns); in SPWM `DT` must stay at or below 10 % of the carrier period (`DT` x `FC` <= 1e8), so the sine can't collapse |
| Touch | START needs two separate taps; a press that starts within 300 ms of a lift is the same press (the chip drops contact for a moment), a hold longer than 8 s is cut off without a tap and nothing is accepted until the finger lifts, and leaving the STATUS page disarms START. A held -/+ stops at the first step the bridge refuses |

All faults latch until `CLR` (or **CLEAR** on the screen).

Known limits, not fixed in firmware:
- Software protection takes at least 0.5 ms; it will not save the FETs from a hard short. The shunt only sees
  leg A, so shoot-through or an OUTB-to-GND short is invisible. A comparator into an MCPWM fault input
  (`mcpwm_new_gpio_fault` + brake) would be the hardware fix.
- A flash write stalls both cores for a few ms (up to tens of ms for an erase). Settings are saved while the
  square wave runs, so the protection checks pause for that moment; NimBLE also writes the bond to flash when
  a PC pairs or re-subscribes, which in SPWM freezes the sine interrupt for that moment.
- The square wave starts at full volt-seconds (no soft start) and DUTY other than 50 % puts DC on the load.
- BLE characteristics are not encrypted: anyone in range can connect and send commands. Output turned on
  that way still stops when that link drops.

## Serial commands (115200, USB CDC)

Output to USB never waits: with the cable plugged in but no program reading the port, it is dropped
(a 4 KB buffer keeps bursts like `HELP` whole for a reader). Before, each line waited up to 2 s for
a reader, which stalled `loop()` (telemetry and BLE arrived every ~2 s, sampling and protection paused).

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
| `ILIM <A>` | software overcurrent trip, 0.1-3.5 (default 3 A) |
| `VMAX <V>` | software VIN trip (default 16 V) |
| `CAL` | re-measure the 0 A offset (bridge off; refused if more than 150 mV from 1650 mV) |
| `CLR` | clear a fault |
| `TEL <ms>` / `TEL OFF` | telemetry period, 20-60000 ms (default 100 ms) |
| `REC ON [ms]` / `REC OFF` / `REC` | record to the SD card (default one row per 100 ms), stop, status; a repeated `REC ON` keeps the open file |
| `SD LS` / `SD GET <file> [offset]` / `SD STOP` / `SD DEL <file>` | list, download, cancel a download, delete the card's files (see "SD card files over the link") |
| `ROT <0..3>` | LCD orientation (same as swiping) |
| `BLE` | BLE link status: name, address, connected, subscribed, MTU, connection interval, TX counters (`CMDDROP`: commands lost to a full queue), PHY |
| `ISCOPE [us]` | scope capture of raw I, VA, VB, VIN (see "Scope capture"); USB or BLE only |
| `TDBG ON` / `TDBG OFF` | log every touch press/release (position, zone, hold time) |
| `STAT`, `VER`, `HELP` | `VER` also shows `RESET:<reason> UPTIME:<s>` |

Telemetry line:

```
RUN:1 MODE:SQ F:20000.000 D:80.0 TON:40.00 TOFF:10.00 FC:20000 M:0.000/0.800 DT:300 VIN:7.02 VA:3.51 VB:3.49 I:0.002 IRMS:1.234 IPK:2.100 FLT:NONE REC:0
```

`VA`/`VB`/`I` are 100 ms averages, `IRMS`/`IPK` are over the same window (current sampled at 4 kHz).
Changing `MODE`, `FC` or `DT` while running restarts the bridge.

`OFF` first turns both low sides on for 50 us (the load current freewheels), then turns all four gates off.

### Scope capture (`ISCOPE`)

The telemetry only has 100 ms averages, which can't show whether each leg really switches or whether the
current follows the output. `ISCOPE` reads I, VA, VB and VIN back to back, 250 times, and sends every
sample to the link that asked (USB or BLE, paced like `SD GET`):

```
SCOPE:BEGIN N:250 DT:225.2 SPAN:56074 MODE:SQ F:50.000 RUN:1 I0:1648.9   (DT, SPAN in us)
SCOPE:STAT I:-0.022/-0.002/0.010 VA:0.03/0.11/0.22 VB:0.01/0.10/0.19 VIN:0.07/0.12/0.19   (min/avg/max, A and V)
SCOPE:COLS t_us,i_a,va_v,vb_v,vin_v
SC:1,0.003,0.10,0.11,0.13                                              (250 lines)
SCOPE:END N:250                         (or SCOPE:ABORT link lost|timeout)
```

- `ISCOPE` alone spaces the samples to cover two output periods; `ISCOPE <us>` sets the spacing
  (0..1000 us, 0 = as fast as possible).
- One set of four `analogReadMilliVolts` takes about 225 us, so that is the shortest real spacing
  (`DT` reports what was achieved). Good for output frequencies up to about 200 Hz; at 20 kHz it only
  samples the waveform at random points (min/max still show whether a leg ever goes high).
- The capture blocks `loop()` for at most 250 ms, but checks every sample itself: two in a row over
  `ILIM` or `VMAX` stop it and trip the fault as usual (`TRIP:` in the BEGIN line).
- With the bridge running, a healthy SQ shows VA and VB swapping between ~0 V and ~VIN, and I
  following the sign of VA − VB. Current near 0 A while VA − VB is several volts means no load
  current flows through R13 (load not between OUTA and OUTB, or a leg not switching).

## Hardware notes

- **High side has no bootstrap.** The TC4427 runs from VLOG and drives the high-side N-FET gate to VLOG
  referenced to GND, so the output can only rise to about VLOG − Vgs(on). Keep VIN well below VLOG
  (the LTspice model uses VIN 7 V, VLOG 12 V).
- **Protection is software only.** Overcurrent is checked on 4 kHz samples and needs two in a row over
  `ILIM`; it will not save the FETs from a hard short. The INA240 output saturates at about +3.6 A / −4.1 A.
- J4.4 ties the Waveshare 3V3 to the PCB 3V3 rail. With USB plugged in as well, both regulators drive that rail.
## BLE link to a GUI

The board advertises as **DCAC-HBridge** with the Nordic UART Service (same UUIDs as the smart-dressing
firmware, NimBLE-Arduino 2.x), so any NUS client (a PC GUI, nRF Connect, Serial Bluetooth Terminal) can drive it.

| Characteristic | UUID | |
|---|---|---|
| service | `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` | |
| RX (write) | `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` | GUI -> board: the same text commands as the serial console (`F 1000`, `ON`, `REC ON`, ...), one per line or one per write |
| TX (notify) | `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` | board -> GUI: everything the serial console prints (replies, telemetry, events), lines ending in `\n`, split into MTU-sized notifies |

- Join the notifies and split on newlines; telemetry lines start with `RUN:` (every `TEL` ms, default 100 ms),
  replies with `OK` / `ERR`, and each command is echoed as `> F 1000 (ble)`.
- A command line is at most 47 characters (longer: `ERR line too long`). Up to 16 lines wait in a queue; more in
  one burst are lost and reported as `ERR BLE command queue full, N command(s) lost`.
- The MTU is raised to 247, so a telemetry line usually arrives in one notify.
- Just Works bonding (no PIN), like smart-dressing: Windows needs a bond for GATT discovery. The characteristics
  are not encrypted, so anyone in range can connect and send commands, including `ON`.
- Output is queued in a 4 KB ring and sent from `loop()`; when NimBLE is out of buffers the chunk waits and is
  sent again (a burst like `HELP` or `VER` arrives whole). If the ring is full, a whole line is dropped and counted.
- 3 s after the GUI subscribes the board asks for data length extension (251 bytes, so a telemetry line is one
  radio packet instead of seven), 2M PHY and a 15-20 ms connection interval. Without this, a PC whose Bluetooth
  radio also serves a mouse delivered a line every ~2 s (`BUSY` climbing, broken chart lines in the GUI). The PC
  may refuse some of it (a MediaTek adapter kept 1M PHY). Each change prints `BLE:PARAMS ITV:... LAT:... TO:... PHY:tx/rx`.
- `BLE` prints the link status in three lines: `CONN`, `SUB` (notifications on), `MTU`, `ITV` / `LAT` / `TO`
  (connection interval, latency, supervision timeout); `BLETX` with `SENT` notifies, `BUSY` (waits for
  buffers), `ERR`/`RC` (other NimBLE errors), `DROP` (lines dropped), `Q` (bytes queued); `BLELINK` with `PHY`
  (1 = 1M, 2 = 2M, 0 = not reported) and the results of the DLE / PHY requests (0 = accepted, 1 = not asked
  yet). `VER` shows the address. While a GUI is connected the LCD draws a blue
  ring round the ON/OFF pill (portrait: round the state lamp).

## SD card recording

The TF slot of the Waveshare board (SDMMC 4-bit: CLK 16, CMD 15, D0 17, D1 18, D2 13, D3 14; FAT32 card)
records CSV files `/LOG_0001.CSV`, `/LOG_0002.CSV`, ... Start and stop with the **REC** button on the
STATUS page or `REC ON [ms]` / `REC OFF` over serial. While recording, the button shows the elapsed time
and a red dot blinks in the header.

```
time_s,millis,run,mode,f_hz,duty_pct,ton_us,toff_us,m,dt_ns,vin_v,va_v,vb_v,i_avg_a,i_rms_a,i_pk_a,fault,event
0.000,51234,0,SQ,9700.000,50.0,51.55,51.55,0.000,300,0.030,0.440,0.000,0.0070,0.0080,0.0270,NONE,REC ON FW 0.5.0
```

- One row per 100 ms PowerSense window (or every `ms`, 100-60000), with the 100 ms averages, RMS and peak.
- Extra rows with the `event` column filled are added for ON/OFF, faults, CLR, every setting change
  (the command text, from touch or serial) and REC ON/OFF.
- The card is mounted at REC ON and unmounted at REC OFF, so take it out only when recording is off.
  Data is flushed to the card every second. A missing or full card shows as an error on the LCD.
- Card writes run in their own task on core 0, so a slow card never delays the protection checks in `loop()`.

### SD card files over the link

The GUI's **SD Card** tab uses these commands; they work over USB serial and BLE. Replies go only to
the link that asked. File names are 8.3 names in the card's root (`LOG_0005.CSV`); the card is mounted
for the job and unmounted again after 5 s idle (unless recording).

```
SD LS
SDLS:BEGIN N:6 TOTAL:6 CARD:29821MB FREE:29803MB REC:-      (REC: the file being recorded, or -)
SDFILE:LOG_0001.CSV SIZE:2999                                (up to 64 files)
SDLS:END

SD GET LOG_0005.CSV [offset]
SDGET:BEGIN LOG_0005.CSV SIZE:47360 OFFSET:0
SDD:0 dGltZV9zLG1pbGxpcy...                                  (byte offset, base64 of up to 168 bytes)
SDD:168 ...
SDGET:END LOG_0005.CSV SIZE:47360                            (or SDGET:ERR <why> / SDGET:ABORT <file> stopped|timeout|link lost)

SD DEL LOG_0007.CSV
OK SD DEL LOG_0007.CSV FREE:29803MB                          (ERR SD DEL ... for a missing file or the one being recorded)
```

- A read error mid-file is `SDGET:ERR <file> read failed`, never a short `END`. A download with no progress
  for 10 s (nobody reading the USB port) is aborted, and one over BLE is aborted at once when the link drops
  or reconnects, so the card is never left busy for other `SD` commands.
- `SD DEL` refuses the file being recorded (compared without case) and names ending in a dot.
- A download can be resumed from any byte offset (`SD GET <file> <offset>`), so a dropped link only
  costs the rest of the file. The GUI checks every `SDD` offset and resumes by itself.
- Lines are paced to the link's free buffer, so telemetry and commands keep flowing during a download,
  and recording can go on meanwhile. Measured: a 47 kB file in 0.4 s over USB; over BLE about 13-24 kB/s depending on the PC adapter and link settings (47 kB in 3.5 s from a test script, 62 kB in 2.6 s from the GUI).

## LCD and touch control

At power-up the screen shows the University of Leeds logo with **LIRMM** (Leeds Institute of Rheumatic
and Musculoskeletal Medicine) beside it (under it in portrait), the firmware name and version, for
1.8 s (`LCD_SPLASH_MS`); touches during that time are ignored. The logo is the white wordmark from the
leeds.ac.uk header, stored as anti-aliased masks in `lib/StatusDisplay/LeedsLogo.h`.

The on-board 1.47" LCD (JD9853, 172x320) is a touch control panel with three tabs at the top and the
output state on the right (**ON** green, **OFF** grey, **FAULT** red; tap it while running to stop;
in portrait it is a coloured lamp). The tabs are separated by thin `|` lines; a blue ring round the
pill (or lamp) means a BLE GUI is connected, and a blinking red dot means recording.

- **STATUS**: only what is needed at a glance: mode chip (SQ / SPWM) and output frequency, a live
  picture of the waveform (Ton/Toff to scale for SQ, the sine for SPWM) with +Ton / -Toff (SPWM: M and FC)
  below it, VIN and I RMS in two cards, the **REC** button (SD card recording), and the big button:
  **START** (tap twice within 3 s: the first tap arms it, START?), **STOP** (one tap), or **CLEAR** when a
  fault is active. VA/VB, I peak, I avg, DT and ILIM are on the GRAPH and SET pages, in the CSV and in the
  telemetry. Taps on START or REC closer than 300 ms count as one press, and so does a press that starts
  within 300 ms of a lift (the touch chip can drop the contact for a moment); REC ignores taps for 1.5 s
  after it sent a command.
- **GRAPH**: trend charts of VIN (top) and current (bottom: I RMS bright, I peak dim), one point per
  100 ms window, newest on the right. Each chart autoscales from 0 (1-2-5 full scale, label on the left);
  a green strip under the current chart marks when the output was on. Tap a chart to switch the span
  between 10, 30 and 60 s. The history (60 s) is kept while you are on other pages.
- **SET**: the settings list (SQ: mode, frequency, T on, T off, duty, dead time, I limit; SPWM: mode,
  frequency, modulation index, carrier, ramp, dead time, I limit). Tap a row, then **-** / **+**.
  Each tap is about 1 % (fixed steps for duty, DT, ILIM, M, FC, RAMP); hold to repeat, and after 2 s
  the step grows x10. A hold stops at the first value the bridge refuses (limits that depend on other
  settings, like Ton/Toff against the dead time). On the mode row the buttons read SQ / SPWM (mode changes
  only while OFF; holding them does not repeat). In portrait, long labels are shortened (Freq, DT, ...)
  when the value needs the room, and a long error message wraps onto two lines.

The touchscreen sends the same text commands as the serial port (each is echoed as `> F 1000 (touch)`),
so limits and errors are the same; an error shows as a red line at the top for a few seconds.

**Orientation:** swipe across the screen. Left/right gives landscape, up/down gives portrait: from the
other orientation the picture turns a quarter turn in the swipe direction, and swiping the same way
again flips it 180 degrees. `ROT 0..3` does the same from serial. Kept in NVS like the settings.

Pins (on the Waveshare board, not the PCB): LCD SCK 38, MOSI 39, CS 21, DC 45, RST 40, backlight 46;
touch AXS5106L on I2C 0x63, SDA 42, SCL 41, RST 47, INT 48.
The screen and touch run in their own task on core 0, so they never block `loop()`.
`VER` reports `LCD:OK ROT:n TOUCH:OK`; every swipe is logged as `SWIPE:LEFT|RIGHT|UP|DOWN ROT:n`.
