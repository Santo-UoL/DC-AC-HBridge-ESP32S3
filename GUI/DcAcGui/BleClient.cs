using System.Text;
using Windows.Devices.Bluetooth;
using Windows.Devices.Bluetooth.Advertisement;
using Windows.Devices.Bluetooth.GenericAttributeProfile;
using Windows.Devices.Enumeration;
using Windows.Foundation;
using Windows.Storage.Streams;

namespace DcAcGui;

/// <summary>One advertiser seen during a scan.</summary>
public sealed record BleDeviceInfo(ulong Address, string Name, short Rssi)
{
    public string AddressText => string.Join(":", BitConverter.GetBytes(Address).Take(6).Reverse().Select(b => b.ToString("X2")));
    public override string ToString() => $"{Name}   {AddressText}   {Rssi} dBm";
}

/// <summary>
/// BLE central for the DC-AC H-bridge Nordic UART Service (NUS) peripheral,
/// after the smart-dressing GUI's BleClient. The firmware prints lines ending
/// in '\n' split across notifies, so notifies are joined here and
/// <see cref="LineReceived"/> fires once per complete line. Events are
/// marshaled to the thread that constructed this object (the UI thread).
/// </summary>
public sealed class BleClient : IBoardLink
{
    public string Kind => "BLE";

    // Nordic UART Service UUIDs (must match the firmware's BleLink).
    static readonly Guid NUS_SERVICE = new("6E400001-B5A3-F393-E0A9-E50E24DCCA9E");
    static readonly Guid NUS_RX      = new("6E400002-B5A3-F393-E0A9-E50E24DCCA9E"); // we write
    static readonly Guid NUS_TX      = new("6E400003-B5A3-F393-E0A9-E50E24DCCA9E"); // we get notified

    readonly SynchronizationContext? _ui = SynchronizationContext.Current;
    readonly StringBuilder _partial = new();
    readonly object _partialLock = new();
    readonly SemaphoreSlim _writeLock = new(1, 1);
    BluetoothLEDevice? _device;
    GattDeviceService? _service;
    GattCharacteristic? _rx, _tx;

    /// <summary>One complete text line from the board, without the newline (UI thread).</summary>
    public event EventHandler<string>? LineReceived;
    /// <summary>Human-readable status updates (UI thread).</summary>
    public event EventHandler<string>? Status;
    /// <summary>Connection state changes (UI thread).</summary>
    public event EventHandler<bool>? ConnectionChanged;

    public bool IsConnected => _device?.ConnectionStatus == BluetoothConnectionStatus.Connected && _rx != null;
    public string? DeviceName => _device?.Name;
    /// <summary>Address of the board connected now (kept by the GUI for reconnecting).</summary>
    public ulong? Address => _device?.BluetoothAddress;

    /// <summary>
    /// Scan for <paramref name="duration"/> and return every advertiser whose name
    /// contains <paramref name="nameFilter"/>, strongest first. Matching on the
    /// name, not the NUS UUID, keeps the smart-dressing board (same UUIDs) out.
    /// </summary>
    public async Task<List<BleDeviceInfo>> ScanAsync(string nameFilter, TimeSpan duration, CancellationToken ct = default)
    {
        var found = new Dictionary<ulong, BleDeviceInfo>();
        var watcher = new BluetoothLEAdvertisementWatcher { ScanningMode = BluetoothLEScanningMode.Active };
        watcher.Received += (_, a) =>
        {
            string n = a.Advertisement.LocalName;
            if (string.IsNullOrEmpty(n) || !n.Contains(nameFilter, StringComparison.OrdinalIgnoreCase)) return;
            lock (found) found[a.BluetoothAddress] = new BleDeviceInfo(a.BluetoothAddress, n, a.RawSignalStrengthInDBm);
        };
        watcher.Start();
        Report($"Scanning for \"{nameFilter}\"...");
        try { await Task.Delay(duration, ct); }
        catch (TaskCanceledException) { }
        finally { watcher.Stop(); }
        lock (found) return found.Values.OrderByDescending(d => d.Rssi).ToList();
    }

    /// <summary>
    /// Scan until the first matching advertiser, then connect to it. A board
    /// that is bonded and still held connected by Windows (e.g. right after
    /// another app closed) does not advertise, so between scan rounds the
    /// paired devices with that name are tried as well.
    /// </summary>
    public async Task ConnectByNameAsync(string name, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        Report($"Scanning for \"{name}\"...");
        while (true)
        {
            var left = deadline - DateTime.UtcNow;
            if (left <= TimeSpan.Zero) throw new TimeoutException($"No \"{name}\" found within {timeout.TotalSeconds:0} s.");
            var round = left < TimeSpan.FromSeconds(5) ? left : TimeSpan.FromSeconds(5);
            ulong? addr = await ScanFirstAsync(name, round).ConfigureAwait(false);
            addr ??= await FindPairedAsync(name).ConfigureAwait(false);
            if (addr is not ulong a) continue;
            try { await ConnectAsync(a).ConfigureAwait(false); return; }
            catch (InvalidOperationException ex) when (deadline - DateTime.UtcNow > TimeSpan.FromSeconds(4))
            {
                // A stale link can refuse GATT for a few seconds; try again until the deadline.
                Report($"{ex.Message} Retrying...");
                await Task.Delay(2000).ConfigureAwait(false);
            }
        }
    }

    static async Task<ulong?> ScanFirstAsync(string name, TimeSpan duration)
    {
        var tcs = new TaskCompletionSource<ulong?>(TaskCreationOptions.RunContinuationsAsynchronously);
        var watcher = new BluetoothLEAdvertisementWatcher { ScanningMode = BluetoothLEScanningMode.Active };
        watcher.Received += (_, a) =>
        {
            string n = a.Advertisement.LocalName;
            if (!string.IsNullOrEmpty(n) && n.Contains(name, StringComparison.OrdinalIgnoreCase))
                tcs.TrySetResult(a.BluetoothAddress);
        };
        watcher.Start();
        try { return await tcs.Task.WaitAsync(duration).ConfigureAwait(false); }
        catch (TimeoutException) { return null; }
        finally { watcher.Stop(); }
    }

    /// <summary>A bonded device with this name that Windows reports connected, if any.</summary>
    async Task<ulong?> FindPairedAsync(string name)
    {
        try
        {
            var list = await DeviceInformation.FindAllAsync(BluetoothLEDevice.GetDeviceSelectorFromPairingState(true));
            foreach (var di in list)
            {
                if (!di.Name.Contains(name, StringComparison.OrdinalIgnoreCase)) continue;
                using var dev = await BluetoothLEDevice.FromIdAsync(di.Id);
                if (dev?.ConnectionStatus == BluetoothConnectionStatus.Connected)
                {
                    Report($"Using paired {di.Name} (already linked to Windows).");
                    return dev.BluetoothAddress;
                }
            }
        }
        catch (Exception ex) { Report($"Paired lookup failed: 0x{ex.HResult:X8}"); }
        return null;
    }

    /// <summary>Connect to a scanned address, bond (Just Works), find NUS and subscribe to TX.</summary>
    public async Task ConnectAsync(ulong addr)
    {
        Disconnect(signal: false);
        Report("Connecting...");

        // Returns null for an unpaired device that isn't cached; a scan caches it.
        _device = await BluetoothLEDevice.FromBluetoothAddressAsync(addr);
        if (_device is null) throw new InvalidOperationException("Device not reachable (scan first).");
        _device.ConnectionStatusChanged += OnConnectionStatusChanged;

        // Windows often refuses GATT discovery (0x80070016) on an LE device until
        // it is bonded. Pair first (Just Works, auto-accept); the firmware allows it.
        await TryPairAsync();
        await Task.Delay(600); // let the link/bond settle before GATT discovery

        // Enumerate ALL services (the UUID-filtered overload is unreliable on some
        // Windows builds), retrying through transient throws; then the cached read.
        GattDeviceService? svc = null;
        for (int i = 0; i < 8 && svc is null; i++)
        {
            try
            {
                var mode = i < 4 ? BluetoothCacheMode.Uncached : BluetoothCacheMode.Cached;
                var sr = await _device.GetGattServicesAsync(mode);
                if (sr.Status == GattCommunicationStatus.Success)
                {
                    foreach (var s in sr.Services)
                    {
                        if (s.Uuid == NUS_SERVICE && svc is null) svc = s;
                        else s.Dispose();
                    }
                    if (svc is null) Report($"NUS not in {sr.Services.Count} services [{i + 1}/8]");
                }
                else Report($"Discovering services... ({sr.Status}) [{i + 1}/8]");
            }
            catch (Exception ex) { Report($"Discover retry {i + 1}/8: 0x{ex.HResult:X8}"); }
            if (svc is null) await Task.Delay(900);
        }
        if (svc is null)
        {
            Disconnect(signal: false);
            throw new InvalidOperationException(
                "NUS service not found. Remove \"DCAC-HBridge\" in Windows Bluetooth settings, then reconnect.");
        }
        _service = svc;
        // Open the service session explicitly: without it Windows can answer the
        // characteristic lookup with AccessDenied (seen when an earlier session
        // to the board, e.g. from a killed process, is still around).
        try
        {
            var open = await svc.OpenAsync(GattSharingMode.SharedReadAndWrite);
            if (open != GattOpenStatus.Success && open != GattOpenStatus.AlreadyOpened)
                Report($"Open service: {open}");
        }
        catch (Exception ex) { Report($"Open service threw 0x{ex.HResult:X8}"); }

        _tx = await GetCharacteristicAsync(NUS_TX, "TX (notify)");
        _rx = await GetCharacteristicAsync(NUS_RX, "RX (write)");
        lock (_partialLock) _partial.Clear();
        _tx!.ValueChanged += OnNotify; // register before enabling notifications

        GattCommunicationStatus cccd = GattCommunicationStatus.Unreachable;
        for (int i = 0; i < 4; i++)
        {
            try
            {
                cccd = await _tx.WriteClientCharacteristicConfigurationDescriptorAsync(
                           GattClientCharacteristicConfigurationDescriptorValue.Notify);
            }
            catch (Exception ex) { Report($"Enable notify try {i + 1}: {ex.Message}"); }
            if (cccd == GattCommunicationStatus.Success) break;
            await Task.Delay(700);
        }
        if (cccd != GattCommunicationStatus.Success)
        {
            Disconnect(signal: false);
            throw new InvalidOperationException(
                $"Enable notify failed: {cccd}. (Remove the device in Windows Settings > Bluetooth, then reconnect.)");
        }

        Report($"Connected to {_device.Name}.");
        Post(() => ConnectionChanged?.Invoke(this, true));
    }

    void OnConnectionStatusChanged(BluetoothLEDevice d, object _)
    {
        Report($"Link: {d.ConnectionStatus}");
        // "Connected" is signaled once the subscribe in ConnectAsync succeeds.
        // Drop the whole GATT session, not just the flag: Windows would otherwise bring a
        // bonded link back by itself, with IsConnected true again but no Connected event
        // (header, charts and the reconnect logic in the GUI would not know).
        if (d.ConnectionStatus == BluetoothConnectionStatus.Disconnected && _rx != null)
            Post(() => { if (ReferenceEquals(_device, d)) Disconnect(signal: true); });
    }

    async Task TryPairAsync()
    {
        if (_device is null) return;
        var pairing = _device.DeviceInformation.Pairing;
        if (pairing.IsPaired) { Report("Already paired."); return; }
        if (!pairing.CanPair) { Report("Device reports not pairable; trying discovery anyway."); return; }

        Report("Pairing (Just Works)...");
        var custom = pairing.Custom;
        TypedEventHandler<DeviceInformationCustomPairing, DevicePairingRequestedEventArgs> handler = (s, a) => a.Accept();
        custom.PairingRequested += handler;
        try
        {
            var result = await custom.PairAsync(DevicePairingKinds.ConfirmOnly, DevicePairingProtectionLevel.None);
            Report($"Pair: {result.Status}");
        }
        catch (Exception ex) { Report($"Pair threw 0x{ex.HResult:X8}; continuing."); }
        finally { custom.PairingRequested -= handler; }
    }

    async Task<GattCharacteristic> GetCharacteristicAsync(Guid uuid, string label)
    {
        for (int i = 0; i < 5; i++)
        {
            try
            {
                var r = await _service!.GetCharacteristicsForUuidAsync(uuid, BluetoothCacheMode.Uncached);
                if (r.Status == GattCommunicationStatus.Success && r.Characteristics.Count > 0)
                    return r.Characteristics[0];
                Report($"Finding {label} characteristic... ({r.Status})");
            }
            catch (Exception ex) { Report($"Find {label} retry {i + 1}: 0x{ex.HResult:X8}"); }
            await Task.Delay(600);
        }
        Disconnect(signal: false);
        throw new InvalidOperationException($"{label} characteristic not found on device.");
    }

    void OnNotify(GattCharacteristic sender, GattValueChangedEventArgs args)
    {
        // Thread-pool thread: join the chunks and post each complete line.
        var reader = DataReader.FromBuffer(args.CharacteristicValue);
        var bytes = new byte[reader.UnconsumedBufferLength];
        reader.ReadBytes(bytes);
        string chunk = Encoding.UTF8.GetString(bytes);

        List<string>? lines = null;
        lock (_partialLock)
        {
            foreach (char c in chunk)
            {
                if (c == '\n')
                {
                    (lines ??= new()).Add(_partial.ToString().TrimEnd('\r'));
                    _partial.Clear();
                }
                // Drop other control bytes (a lost or mangled notify can carry NULs).
                else if ((c >= ' ' || c == '\t') && _partial.Length < 4096) _partial.Append(c);
            }
        }
        if (lines != null)
            Post(() => { foreach (var l in lines) LineReceived?.Invoke(this, l); });
    }

    /// <summary>Write one command (a '\n' is added) to the NUS RX characteristic.</summary>
    public async Task SendAsync(string command)
    {
        var rx = _rx ?? throw new InvalidOperationException("Not connected.");
        var w = new DataWriter();
        w.WriteBytes(Encoding.UTF8.GetBytes(command.Trim() + "\n"));
        await _writeLock.WaitAsync();
        try
        {
            var st = await rx.WriteValueAsync(w.DetachBuffer(), GattWriteOption.WriteWithoutResponse);
            if (st != GattCommunicationStatus.Success)
                throw new InvalidOperationException($"Write failed: {st}");
        }
        finally { _writeLock.Release(); }
    }

    /// <summary>Drop the GATT session and the device reference (the link follows).</summary>
    public void Disconnect(bool signal = true)
    {
        bool wasUp = _rx != null;
        try { if (_tx != null) _tx.ValueChanged -= OnNotify; } catch { }
        try { if (_device != null) _device.ConnectionStatusChanged -= OnConnectionStatusChanged; } catch { }
        try { _service?.Dispose(); } catch { }
        try { _device?.Dispose(); } catch { }
        _service = null; _device = null; _rx = _tx = null;
        if (signal && wasUp) Post(() => ConnectionChanged?.Invoke(this, false));
    }

    void Report(string m) => Post(() => Status?.Invoke(this, m));

    void Post(Action a)
    {
        if (_ui != null) _ui.Post(_ => a(), null);
        else a();
    }

    public void Dispose() => Disconnect(signal: false);
}
