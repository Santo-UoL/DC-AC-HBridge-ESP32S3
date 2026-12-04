namespace DcAcGui;

/// <summary>
/// A text pipe to the board: the GUI sends command lines and gets every line
/// the firmware prints (replies, telemetry, events). BLE (<see cref="BleClient"/>)
/// and USB serial (<see cref="SerialLink"/>) carry exactly the same text.
/// Events are raised on the UI thread.
/// </summary>
public interface IBoardLink : IDisposable
{
    /// <summary>One complete line from the board, without the newline.</summary>
    event EventHandler<string>? LineReceived;
    /// <summary>Human-readable progress and errors of the link itself.</summary>
    event EventHandler<string>? Status;
    /// <summary>Raised when the link comes up (true) or goes down (false).</summary>
    event EventHandler<bool>? ConnectionChanged;

    /// <summary>"BLE" or "USB".</summary>
    string Kind { get; }
    bool IsConnected { get; }
    /// <summary>What the link is connected to, for the header (device name or COM port).</summary>
    string? DeviceName { get; }

    /// <summary>Send one command line (a '\n' is added).</summary>
    Task SendAsync(string command);
    void Disconnect(bool signal = true);
}
