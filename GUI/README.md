# DC-AC H-Bridge GUI (Windows, BLE or USB serial)

WinForms desktop app that drives the DC-AC H-bridge firmware over BLE (Nordic UART Service,
device name `DCAC-HBridge`) or over the board's USB serial console (115200). Both links carry the
same text, so everything works the same on either. Every button sends the same text command as the serial console;
the 100 ms telemetry line drives the readouts, the setting fields and the trend charts.
BLE handling follows the smart-dressing GUI (`BleClient.cs`): Just Works bonding before GATT
discovery, all-services enumeration with retries.

## Build / run

Needs the .NET 10 SDK (Windows TFM `net10.0-windows10.0.19041.0`) and the `System.IO.Ports` NuGet
package for the serial link (restored by the build).

```powershell
dotnet build GUI\DcAcGui\DcAcGui.csproj -c Release
GUI\DcAcGui\bin\Release\net10.0-windows10.0.19041.0\DcAcGui.exe
```

### Installer (MSI)

```powershell
powershell -ExecutionPolicy Bypass -File GUI\Installer\build.ps1
```

This builds `GUI\Installer\out\DcAcGui-<version>-x64.msi` (about 42 MB). It needs only the .NET 10 SDK:
WiX Toolset v5 is restored from NuGet on the first build. The app is published self-contained, so the
PC it is installed on needs no .NET runtime. Windows 10 2004 or later (x64) is required for BLE.

- Installs for all users into `C:\Program Files\DC-AC GUI` (asks for admin rights once), with Start menu
  and desktop shortcuts, and offers to start the GUI at the end.
- Running a newer MSI, or the same version rebuilt, replaces the installed copy. Uninstall from
  Settings > Apps; settings (`%LOCALAPPDATA%\DcAcGui`) and logs are kept.
- `msiexec /i DcAcGui-0.2.0-x64.msi INSTALLDESKTOPSHORTCUT=0` skips the desktop shortcut;
  `/qb` installs with a progress bar only.
- The version comes from `<Version>` in `DcAcGui.csproj`: raise it there before building a release.
- **Updates:** at every start the GUI asks the GitHub releases of this repository for a newer GUI
  (releases tagged `gui-vX.Y.Z`, not draft or pre-release, with an `.msi` asset; firmware releases are
  ignored). If one is newer than its own `<Version>`, it offers to update: Update now downloads the MSI to
  `%TEMP%\DcAcGui-update`, checks it against the SHA-256 GitHub lists for it, closes the GUI (asking to
  stop the output first, as Close always does) and starts the installer. "Don't remind me about X" skips
  that version at start; **Updates** on the Home ribbon checks by hand. Offline it stays quiet.
  To publish an update: raise `<Version>`, run `build.ps1`, and create a release tagged `gui-v<version>`
  with the MSI attached. The repository must stay public for this to work without a sign-in.
- The MSI is not code-signed, so SmartScreen may warn "Windows protected your PC" on another PC
  (More info > Run anyway).

`DcAcGui.exe --connect` connects at start over the link used last (handy for a shortcut);
`--ble` / `--serial` pick the link and `--port COM9` the serial port, e.g.
`DcAcGui.exe --serial --port COM9 --connect`. The window always opens maximized.

## What it does

- **Ribbon** (top): tabs **Home**, **SD Card** and **Scope**, the link state at the right end.
- **Home > Connection**: link choice **BLE** / **USB serial** (only while disconnected, remembered), then:
  - BLE: Scan (5 s, lists every `DCAC*` board with address and RSSI), Connect / Disconnect.
    "auto" connects to the first board found; it also uses a bonded board that Windows still holds
    connected (it does not advertise then) and retries GATT for a few seconds.
  - USB serial: the COM ports with their Windows names, ESP32-S3 ports (Espressif VID 303A) first;
    Refresh lists them again; "auto" opens the first ESP32-S3 port. DTR/RTS stay low, so opening
    the port does not reset the board. The port is exclusive: close any serial monitor first, and
    disconnect here before uploading firmware. The firmware does not echo serial commands, so the
    GUI writes its own `> F 1000 (usb)` echo (console and CSV event).
- **Output card**: OFF / OUTPUT ON / FAULT / NO DATA (no telemetry for 2 s), then six tiles: VIN, I RMS,
  I peak, frequency, duty (SQ) or M (SPWM), mode. The other values are in the setting fields, the console
  (`STAT`) and the CSV log.
- **Control**: START (asks for confirmation, sends `ON`), STOP (`OFF`, also the **Esc** key anywhere
  in the window), CLEAR (`CLR`, only enabled on a fault).
- **Home > Record**: SD REC toggle (`REC ON` / `REC OFF`, red "Stop SD REC" while recording) and
  PC CSV log. **Home > Charts**: time span and Clear charts.
- **Settings**: MODE; SQ rows F / T on / T off / Duty; SPWM rows F / M / FC / RAMP; DT, ILIM, VMAX
  (`TEL` and the rest go through the console).
  Set or Enter sends one value. Fields follow the telemetry until you edit them (yellow = edited,
  not sent). ILIM and VMAX are not in the telemetry, so those fields show the last value sent from
  this PC (kept in `%LOCALAPPDATA%\DcAcGui\gui-settings.json`).
- **Charts**: VIN and I RMS / I peak, autoscaled from 0, span 10 s - 10 min, green strip
  while the output is on. When the link drops (or Disconnect) they stop scrolling, end at the last
  data ("stopped hh:mm:ss") and show "Disconnected - paused"; they run again on connect.
- **SD Card tab**: Refresh lists the card's files (`SD LS`; size, card size and free space, the file
  being recorded). Download (`SD GET`, progress bar, resumes by itself after a lost line or a board timeout, Cancel sends
  `SD STOP`) saves to `Documents\DcAcGui\SD` (Choose folder to change it) and plots the file;
  double-click a file to plot it (downloads it first if this PC has no copy of that size).
  Delete (`SD DEL`) asks first and refuses the file being recorded. Open CSV plots any SD or PC CSV log.
  The graphs: VIN and I RMS / I peak against time in the file, mouse wheel zooms, drag pans,
  double-click or Whole file shows all; the two graphs move together and show the values under the
  mouse; green strip = output on, amber dashes = events, listed below (click one to zoom to it).
- **Scope tab** (firmware 0.8.1 or later): Capture sends `ISCOPE` and plots the 250 raw samples it
  returns: VA, VB and VIN (dashed) in one graph, I in the other, against time in ms (signed axis, scaled
  over the whole capture; click a legend entry to hide or show it, VA−VB is hidden at first). Mouse wheel
  zooms, drag pans, double-click or Whole capture shows all; the two graphs move together, show the
  values of the nearest sample and draw the sample points once zoomed in. Sample spacing: Auto (two
  output periods), Fastest (about 225 µs per set) or a number of µs, 0..1000 (remembered).
  Repeat takes a new capture 0.5 s after each one, until clicked again, an error or a lost link.
  The side panel lists min / avg / max / p-p of I, VA, VB, VIN and VA−VB, and **Checks** says in words
  whether each leg switches (goes below 25 % and above 50 % of VIN), whether current flows while the legs
  differ, whether I follows the sign of VA−VB, whether the capture tripped the fault, and when there are
  too few samples per period for the trace to mean anything. Save CSV writes `t_us,i_a,va_v,vb_v,vin_v`
  with the `SCOPE:BEGIN` line as a `#` comment (default folder `Documents\DcAcGui\Scope`); Open CSV
  shows one again. An `ISCOPE` typed in the console is shown here too. The `SC:` lines stay out of the
  console; `SCOPE:BEGIN` / `END` / `ABORT` are logged there.
- **Console**: all board output (telemetry hidden unless "Show telemetry"), a command box with
  history, quick STAT / VER / HELP.
- **PC CSV log**: same columns as the SD card log plus `pc_time`, `fc_hz`, `m_target`, `sd_rec`;
  command echoes (`> ...`, from BLE, touch or serial), `ERR`, `FAULT:` and `OK ON` go in the `event`
  column.
- Closing or disconnecting while the output is on, or while its state is unknown (no telemetry for
  2 s, TEL OFF), asks whether to send `OFF` first, then waits up to 2 s for `OK OFF` or a `RUN:0` line
  and asks again if the board did not confirm. START is disabled while the telemetry is stale.
- ILIM / VMAX are remembered as "last accepted" only after the board answers `OK ILIM` / `OK VMAX`.
- **Auto reconnect** (Home > Connection, on by default, remembered): a link that drops by itself
  (USB cable pulled, board reset, BLE out of range) is reopened every 3 s on the same COM port or
  BLE address until it is back; the Connect button reads "Stop retry" meanwhile. A Disconnect
  clicked here is never retried. Firmware 0.8.0 stops the output by itself when the BLE link that
  started it drops (fault `BLE LINK LOST`, press CLEAR after reconnecting).
- ILIM is limited to below 3.5 A (the current sensor saturates near 3.6 A).
- Every control has an English tooltip (disabled buttons too).

## Files

| File | |
|---|---|
| `IBoardLink.cs` | the link interface: lines in, commands out, connection events |
| `BleClient.cs` | BLE link: scan, connect, bond, NUS subscribe, joins notifies into lines, writes commands |
| `SerialLink.cs` | USB serial link: COM port list with names, open at 115200, line reader thread |
| `Telemetry.cs` | parser for the `RUN:... REC:n` line (FLT may hold a space, e.g. `START FAILED`) |
| `MainForm.cs` | the UI |
| `TrendChart.cs` | the rolling chart control (freezes while disconnected) |
| `RibbonBar.cs` | the ribbon: tab row, groups of large buttons with Segoe MDL2 glyphs |
| `SdCardPage.cs` | SD Card tab: file list, download / delete, plot; `LogFile` reads a log CSV |
| `LogChart.cs` | static chart of a log file with zoom, pan, hover and event marks |
| `ScopePage.cs` | Scope tab: ISCOPE capture, stats, checks, CSV save / open |
| `ScopeChart.cs` | chart of one capture: signed Y, time in ms, zoom, pan, hover, legend toggles |
| `CsvLogger.cs` | PC-side CSV |
| `GuiSettings.cs` | settings kept between runs |
| `app.ico`, `make_icon.py` | app icon; regenerate with `python make_icon.py app.ico preview.png` (Pillow) |
