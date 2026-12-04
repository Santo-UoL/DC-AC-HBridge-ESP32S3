using System.IO.Ports;
using System.Text;
using Microsoft.Win32;

namespace DcAcGui;

/// <summary>One COM port, with the USB device name Windows gave it when known.</summary>
public sealed record SerialPortInfo(string Port, string? Description, bool IsEsp32)
{
    public override string ToString() => Description is null ? Port : $"{Port}   {Description}";
}

/// <summary>
/// The board's USB console (native USB CDC of the ESP32-S3, 115200 8N1) as a
/// link: the same commands and lines as over BLE. DTR and RTS stay low, so
/// opening the port does not reset the board. Lines are read on a background
/// thread and raised on the UI thread.
/// </summary>
public sealed class SerialLink : IBoardLink
{
    /// <summary>USB vendor ID of Espressif (the ESP32-S3's own USB port).</summary>
    const string EspressifVid = "VID_303A";

    readonly SynchronizationContext? _ui = SynchronizationContext.Current;
    readonly object _writeLock = new();
    Task _tail = Task.CompletedTask;   // last queued write
    volatile SerialPort? _port;   // the reader thread stops once this is no longer its port

    public event EventHandler<string>? LineReceived;
    public event EventHandler<string>? Status;
    public event EventHandler<bool>? ConnectionChanged;

    public string Kind => "USB";
    public bool IsConnected => _port?.IsOpen == true;
    public string? DeviceName { get; private set; }

    /// <summary>
    /// COM ports present now, Espressif (ESP32-S3 native USB) ports first.
    /// Names come from the registry entries Windows keeps for USB serial devices.
    /// </summary>
    public static List<SerialPortInfo> ListPorts()
    {
        var present = new HashSet<string>(SerialPort.GetPortNames(), StringComparer.OrdinalIgnoreCase);
        var info = new Dictionary<string, SerialPortInfo>(StringComparer.OrdinalIgnoreCase);
        try
        {
            using var usb = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\USB");
            foreach (string id in usb?.GetSubKeyNames() ?? [])
            {
                using var dev = usb!.OpenSubKey(id);
                foreach (string inst in dev?.GetSubKeyNames() ?? [])
                {
                    using var k = dev!.OpenSubKey(inst);
                    using var p = k?.OpenSubKey("Device Parameters");
                    if (p?.GetValue("PortName") is not string port || !present.Contains(port)) continue;
                    string? name = k!.GetValue("FriendlyName") as string;
                    // The friendly name usually ends in " (COMn)"; the port is shown anyway.
                    if (name != null && name.EndsWith($"({port})", StringComparison.OrdinalIgnoreCase))
                        name = name[..^(port.Length + 2)].Trim();
                    bool esp = id.StartsWith(EspressifVid, StringComparison.OrdinalIgnoreCase);
                    if (esp) name = (name ?? "USB serial") + " - ESP32-S3";
                    info[port] = new SerialPortInfo(port, name, esp);
                }
            }
        }
        catch (Exception e) when (e is System.Security.SecurityException or UnauthorizedAccessException or IOException) { }

        return present
            .Select(p => info.TryGetValue(p, out var i) ? i : new SerialPortInfo(p, null, false))
            .OrderByDescending(p => p.IsEsp32)
            .ThenBy(p => p.Port.Length).ThenBy(p => p.Port, StringComparer.OrdinalIgnoreCase)
            .ToList();
    }

    /// <summary>Open <paramref name="port"/> and start reading lines.</summary>
    public async Task ConnectAsync(string port)
    {
        Disconnect(signal: false);
        Report($"Opening {port}...");
        var sp = new SerialPort(port, 115200, Parity.None, 8, StopBits.One)
        {
            DtrEnable = false, RtsEnable = false,   // DTR/RTS can reset an ESP32-S3
            Handshake = Handshake.None,
            ReadTimeout = 250, WriteTimeout = 1000,
            ReadBufferSize = 64 * 1024,
        };
        try
        {
            await Task.Run(sp.Open);
        }
        catch (Exception ex)
        {
            sp.Dispose();
            throw new InvalidOperationException(ex is UnauthorizedAccessException
                ? $"{port} is in use by another program (serial monitor, upload, another GUI)."
                : $"Cannot open {port}: {ex.Message}", ex);
        }
        try { sp.DiscardInBuffer(); } catch { }
        _port = sp;
        DeviceName = port;
        new Thread(() => ReadLoop(sp)) { IsBackground = true, Name = "serial rx " + port }.Start();
        Report($"{port} open.");
        Post(() => ConnectionChanged?.Invoke(this, true));
    }

    void ReadLoop(SerialPort sp)
    {
        var buf = new byte[4096];
        var decoder = Encoding.UTF8.GetDecoder();
        var chars = new char[Encoding.UTF8.GetMaxCharCount(buf.Length)];
        var partial = new StringBuilder();
        try
        {
            while (ReferenceEquals(_port, sp))
            {
                int n;
                try { n = sp.Read(buf, 0, buf.Length); }
                catch (TimeoutException) { continue; }
                if (n <= 0) continue;
                int c = decoder.GetChars(buf, 0, n, chars, 0);
                List<string>? lines = null;
                for (int i = 0; i < c; i++)
                {
                    char ch = chars[i];
                    if (ch == '\n')
                    {
                        (lines ??= new()).Add(partial.ToString().TrimEnd('\r'));
                        partial.Clear();
                    }
                    else if ((ch >= ' ' || ch == '\t') && partial.Length < 4096) partial.Append(ch);
                }
                if (lines != null)
                    Post(() => { foreach (var l in lines) LineReceived?.Invoke(this, l); });
            }
        }
        catch (Exception ex) when (ReferenceEquals(_port, sp))
        {
            // Cable pulled, board reset into the bootloader, port taken away.
            Report($"{DeviceName} lost: {ex.Message}");
            Post(() => { if (ReferenceEquals(_port, sp)) Disconnect(); });
        }
        catch { }
    }

    public Task SendAsync(string command)
    {
        var sp = _port ?? throw new InvalidOperationException("Not connected.");
        byte[] data = Encoding.UTF8.GetBytes(command.Trim() + "\n");
        // Writes run off the UI thread, one after another in the order sent.
        lock (_writeLock)
        {
            _tail = _tail.ContinueWith(_ => sp.Write(data, 0, data.Length), CancellationToken.None,
                                       TaskContinuationOptions.None, TaskScheduler.Default);
            return _tail;
        }
    }

    public void Disconnect(bool signal = true)
    {
        var sp = _port;
        bool wasUp = sp != null;
        _port = null;
        if (sp != null)
        {
            try { sp.Close(); } catch { }
            try { sp.Dispose(); } catch { }
        }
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
