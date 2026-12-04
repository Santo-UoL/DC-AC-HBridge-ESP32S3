using System.Globalization;
using System.Text;

namespace DcAcGui;

/// <summary>
/// PC-side CSV log of the telemetry, one row per telemetry line, with the same
/// columns as the firmware's SD card CSV (README "SD card recording") so both
/// can be read the same way. Event rows (ON/OFF, errors, settings sent) fill
/// the event column.
/// </summary>
public sealed class CsvLogger : IDisposable
{
    public const string Header =
        "time_s,pc_time,run,mode,f_hz,duty_pct,ton_us,toff_us,fc_hz,m,m_target,dt_ns," +
        "vin_v,va_v,vb_v,i_avg_a,i_rms_a,i_pk_a,fault,sd_rec,event";

    readonly StreamWriter _w;
    readonly DateTime _start = DateTime.Now;
    DateTime _lastFlush = DateTime.Now;
    Telemetry? _last;

    public string FilePath { get; }
    /// <summary>Set when a write failed (disk full, drive gone); no more rows are written.</summary>
    public string? Error { get; private set; }
    public long Rows { get; private set; }

    public CsvLogger(string path)
    {
        FilePath = path;
        _w = new StreamWriter(path, append: false, new UTF8Encoding(false));
        _w.WriteLine(Header);
    }

    public void Write(Telemetry t)
    {
        _last = t;
        Row(t.Time, t, "");
    }

    /// <summary>An event row carries the last telemetry values.</summary>
    public void Event(string text) => Row(DateTime.Now, _last, text);

    void Row(DateTime time, Telemetry? t, string ev)
    {
        if (Error != null) return;
        try { WriteRow(time, t, ev); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or ObjectDisposedException)
        {
            Error = e.Message;
        }
    }

    void WriteRow(DateTime time, Telemetry? t, string ev)
    {
        var c = CultureInfo.InvariantCulture;
        var sb = new StringBuilder();
        sb.Append(((time - _start).TotalSeconds).ToString("0.000", c)).Append(',');
        sb.Append(time.ToString("yyyy-MM-dd HH:mm:ss.fff", c)).Append(',');
        if (t != null)
        {
            sb.Append(t.Run ? '1' : '0').Append(',').Append(t.Mode).Append(',');
            foreach (var v in new[] { t.F, t.Duty, t.Ton, t.Toff, t.Fc, t.MActual, t.MTarget, t.Dt,
                                      t.Vin, t.Va, t.Vb, t.I, t.Irms, t.Ipk })
                sb.Append(v.ToString("0.####", c)).Append(',');
            sb.Append(Quote(t.Fault)).Append(',').Append(t.Rec ? '1' : '0').Append(',');
        }
        else sb.Append(',', 18);
        sb.Append(Quote(ev));
        _w.WriteLine(sb.ToString());
        Rows++;
        if ((DateTime.Now - _lastFlush).TotalSeconds >= 1) { _w.Flush(); _lastFlush = DateTime.Now; }
    }

    static string Quote(string s) =>
        s.IndexOfAny(new[] { ',', '"', '\n' }) >= 0 ? "\"" + s.Replace("\"", "\"\"") + "\"" : s;

    public void Dispose()
    {
        try { _w.Flush(); } catch { }
        try { _w.Dispose(); } catch { }
    }
}
