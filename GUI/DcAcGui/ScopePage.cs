using System.Globalization;
using System.Text;

namespace DcAcGui;

/// <summary>
/// The Scope page: asks the board for one ISCOPE capture (250 raw sets of
/// I, VA, VB and VIN, firmware 0.8.1 or later), plots it, lists min / avg /
/// max per signal and points out what looks wrong (a leg that never switches,
/// no current while the legs differ, too few samples per period). Captures can
/// repeat, and be saved to or opened from a CSV. MainForm hands it every line
/// from the board through <see cref="HandleLine"/>.
/// </summary>
public sealed class ScopePage : Panel
{
    static readonly Color CTeal = Color.FromArgb(0x1F, 0xA3, 0x7A);
    static readonly Color CBlue = Color.FromArgb(0x2F, 0x6F, 0xD6);
    static readonly Color CPurple = Color.FromArgb(0x8E, 0x5C, 0xD9);
    static readonly Color CAmber = Color.FromArgb(0xE8, 0xA3, 0x3D);
    static readonly Color CGrey = Color.FromArgb(0x8A, 0x96, 0xA3);
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);
    static readonly Color CRed = Color.FromArgb(0xE0, 0x58, 0x4F);

    /// <summary>The SCOPE:BEGIN line.</summary>
    public sealed record Header(int N, double Dt, double Span, string Mode, double F, bool Run, double I0, string? Trip, string Raw)
    {
        public static Header? Parse(string line)
        {
            var kv = new Dictionary<string, string>(StringComparer.Ordinal);
            foreach (var part in line.Split(' ', StringSplitOptions.RemoveEmptyEntries))
            {
                int c = part.IndexOf(':');
                if (c > 0) kv[part[..c]] = part[(c + 1)..];
            }
            if (!kv.TryGetValue("N", out var n) || !int.TryParse(n, NumberStyles.Integer, CultureInfo.InvariantCulture, out int count)) return null;
            double D(string k) => kv.TryGetValue(k, out var s) && double.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out double v) ? v : double.NaN;
            return new Header(count, D("DT"), D("SPAN"), kv.GetValueOrDefault("MODE", "?"), D("F"),
                              kv.GetValueOrDefault("RUN") == "1", D("I0"), kv.GetValueOrDefault("TRIP"), line.Trim());
        }
    }

    readonly record struct Sample(double TUs, double I, double Va, double Vb, double Vin);

    readonly Func<string, Task> _send;
    readonly Func<bool> _connected;
    readonly Action<string> _log;
    readonly GuiSettings _settings;

    readonly Label _summary, _status;
    readonly ProgressBar _progress;
    readonly ScopeChart _chartV, _chartI;
    readonly ScopeChart.Series _sVa, _sVb, _sVin, _sVab, _sI;
    readonly ListView _stats;
    readonly Label _notes;
    readonly System.Windows.Forms.Timer _watch = new() { Interval = 500 };

    // capture in progress
    bool _capturing, _gotBegin;
    Header? _pendingHeader;
    readonly List<Sample> _pending = new();
    DateTime _lastLine;
    int? _spacing;          // the spacing asked for, kept for Repeat

    // shown capture
    Header? _header;
    Sample[] _samples = [];
    DateTime _capturedAt;
    string? _loadedFrom;

    /// <summary>Busy state or data changed (the ribbon buttons follow it).</summary>
    public event EventHandler? StateChanged;

    public bool Capturing => _capturing;
    public bool HasData => _samples.Length > 0;
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public bool Repeat { get; set; }

    public string LocalFolder => _settings.ScopeFolder is { Length: > 0 } s ? s
        : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "DcAcGui", "Scope");

    public ScopePage(Func<string, Task> send, Func<bool> connected, Action<string> log, ToolTip tip, GuiSettings settings)
    {
        _send = send; _connected = connected; _log = log; _settings = settings;
        Dock = DockStyle.Fill;
        BackColor = Color.FromArgb(0xF3, 0xF5, 0xF8);
        Padding = new Padding(10);

        var grid = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 2, RowCount = 4 };
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 300));
        grid.RowStyles.Add(new RowStyle(SizeType.Absolute, 34));
        grid.RowStyles.Add(new RowStyle(SizeType.Absolute, 26));
        grid.RowStyles.Add(new RowStyle(SizeType.Percent, 55));
        grid.RowStyles.Add(new RowStyle(SizeType.Percent, 45));

        _summary = new Label
        {
            Dock = DockStyle.Fill, TextAlign = ContentAlignment.MiddleLeft, ForeColor = CInk, AutoEllipsis = true,
            Font = new Font("Segoe UI Semibold", 10f), Text = "Connect, then press Capture (firmware 0.8.1 or later).",
        };
        var statusRow = new Panel { Dock = DockStyle.Fill };
        _progress = new ProgressBar { Dock = DockStyle.Right, Width = 220, Height = 14, Maximum = 1000, Visible = false };
        _status = new Label { Dock = DockStyle.Fill, TextAlign = ContentAlignment.MiddleLeft, ForeColor = CGrey, AutoEllipsis = true };
        statusRow.Controls.Add(_status);
        statusRow.Controls.Add(_progress);

        _chartV = new ScopeChart { Dock = DockStyle.Fill, Title = "Voltage", Margin = new Padding(0, 0, 0, 6) };
        _sVa = _chartV.AddSeries(new ScopeChart.Series { Name = "VA", Color = CBlue, Unit = "V", Width = 2f });
        _sVb = _chartV.AddSeries(new ScopeChart.Series { Name = "VB", Color = CAmber, Unit = "V", Width = 2f });
        _sVin = _chartV.AddSeries(new ScopeChart.Series { Name = "VIN", Color = CGrey, Unit = "V", Width = 1.2f, Dashed = true });
        _sVab = _chartV.AddSeries(new ScopeChart.Series { Name = "VA−VB", Color = CPurple, Unit = "V", Width = 1.4f, Visible = false });
        _chartI = new ScopeChart { Dock = DockStyle.Fill, Title = "Current", Margin = new Padding(0, 0, 0, 0), MinRange = 0.2 };
        _sI = _chartI.AddSeries(new ScopeChart.Series { Name = "I", Color = CTeal, Unit = "A", Format = "0.000", Width = 2f });
        _chartV.ViewChanged += (_, v) => _chartI.SetView(v.From, v.To);
        _chartI.ViewChanged += (_, v) => _chartV.SetView(v.From, v.To);
        _chartV.HoverChanged += (_, t) => _chartI.SetHover(t);
        _chartI.HoverChanged += (_, t) => _chartV.SetHover(t);
        tip.SetToolTip(_chartV, "Leg voltages VA, VB (to GND) and VIN, raw samples of one capture.\n" +
            "Click a legend entry to hide or show it (VA−VB is hidden at first).\n" +
            "Mouse wheel: zoom time, drag: pan, double-click: whole capture.");
        tip.SetToolTip(_chartI, "Load current I through R13 (INA240), raw samples of the same capture.\n" +
            "Mouse wheel: zoom time, drag: pan, double-click: whole capture.");

        var side = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 4, Padding = new Padding(10, 0, 0, 0), Margin = new Padding(0) };
        side.RowStyles.Add(new RowStyle(SizeType.Absolute, 22));
        side.RowStyles.Add(new RowStyle(SizeType.Absolute, 150));
        side.RowStyles.Add(new RowStyle(SizeType.Absolute, 22));
        side.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        Label Caption(string t) => new()
        {
            Text = t, Dock = DockStyle.Fill, ForeColor = CGrey, TextAlign = ContentAlignment.BottomLeft,
            Font = new Font("Segoe UI Semibold", 8.5f),
        };
        _stats = new ListView
        {
            Dock = DockStyle.Fill, View = View.Details, FullRowSelect = true, HeaderStyle = ColumnHeaderStyle.Nonclickable,
            BorderStyle = BorderStyle.FixedSingle, Font = new Font("Segoe UI", 9f), Scrollable = false,
        };
        _stats.Columns.Add("", 62);
        foreach (var c in new[] { "Min", "Avg", "Max", "P-P" }) _stats.Columns.Add(c, 54, HorizontalAlignment.Right);
        tip.SetToolTip(_stats, "Min, average, max and peak-to-peak of each signal over the capture.");
        _notes = new Label
        {
            Dock = DockStyle.Fill, BackColor = Color.White, ForeColor = CInk, Padding = new Padding(8),
            BorderStyle = BorderStyle.FixedSingle, Font = new Font("Segoe UI", 9f),
        };
        tip.SetToolTip(_notes, "Quick checks on the capture. With the bridge running, a healthy SQ shows VA and VB\n" +
            "swapping between about 0 V and about VIN, and I following the sign of VA − VB.");
        side.Controls.Add(Caption("SIGNALS"), 0, 0);
        side.Controls.Add(_stats, 0, 1);
        side.Controls.Add(Caption("CHECKS"), 0, 2);
        side.Controls.Add(_notes, 0, 3);

        grid.Controls.Add(_summary, 0, 0);
        grid.SetColumnSpan(_summary, 2);
        grid.Controls.Add(statusRow, 0, 1);
        grid.SetColumnSpan(statusRow, 2);
        grid.Controls.Add(_chartV, 0, 2);
        grid.Controls.Add(_chartI, 0, 3);
        grid.Controls.Add(side, 1, 2);
        grid.SetRowSpan(side, 2);
        Controls.Add(grid);

        _watch.Tick += (_, _) => Watchdog();
        ShowStats();
    }

    // ------------------------------------------------------------ commands

    /// <summary>
    /// Reads the sample spacing box: "Auto" (two output periods), "Fastest" (0)
    /// or a number of µs, 0..1000. Returns false for anything else.
    /// </summary>
    public static bool TryParseSpacing(string text, out int? us)
    {
        us = null;
        string t = text.Trim();
        if (t.Length == 0 || t.StartsWith("auto", StringComparison.OrdinalIgnoreCase)) return true;
        if (t.StartsWith("fast", StringComparison.OrdinalIgnoreCase)) { us = 0; return true; }
        int end = 0;
        while (end < t.Length && char.IsDigit(t[end])) end++;
        if (end == 0 || !int.TryParse(t[..end], NumberStyles.Integer, CultureInfo.InvariantCulture, out int v) || v > 1000) return false;
        us = v;
        return true;
    }

    public async Task CaptureAsync(int? spacingUs)
    {
        if (!_connected() || _capturing) return;
        _spacing = spacingUs;
        BeginCapture(fromHere: true);
        await _send(spacingUs is int us ? $"ISCOPE {us}" : "ISCOPE");
    }

    void BeginCapture(bool fromHere)
    {
        _capturing = true;
        _gotBegin = false;
        _pendingHeader = null;
        _pending.Clear();
        _lastLine = DateTime.Now;
        _status.ForeColor = CGrey;
        _status.Text = fromHere ? "Capturing..." : "Receiving a capture asked from the console...";
        _progress.Value = 0;
        _progress.Visible = true;
        _watch.Start();
        StateChanged?.Invoke(this, EventArgs.Empty);
    }

    public void OnConnectionChanged(bool up)
    {
        if (!up)
        {
            Repeat = false;
            if (_capturing) EndCapture("Link lost; capture stopped.", error: true);
        }
        StateChanged?.Invoke(this, EventArgs.Empty);
    }

    public void ResetZoom() { _chartV.ResetView(); _chartI.ResetView(); }

    // ------------------------------------------------------- board lines

    /// <summary>Handles scope lines. Returns true when the line should not go to the console.</summary>
    public bool HandleLine(string line)
    {
        if (line.StartsWith("SC:", StringComparison.Ordinal))
        {
            if (_capturing && _gotBegin) OnSample(line);
            return true;
        }
        if (line.StartsWith("SCOPE:COLS", StringComparison.Ordinal) || line.StartsWith("SCOPE:STAT", StringComparison.Ordinal))
        {
            _lastLine = DateTime.Now;
            return true;   // the page works the stats out itself
        }
        if (line.StartsWith("SCOPE:BEGIN", StringComparison.Ordinal))
        {
            if (!_capturing) BeginCapture(fromHere: false);   // ISCOPE typed in the console
            _pendingHeader = Header.Parse(line);
            _gotBegin = _pendingHeader != null;
            _pending.Clear();
            _lastLine = DateTime.Now;
            if (_pendingHeader is { } h)
                _status.Text = $"Receiving {h.N} samples...";
            return false;
        }
        if (line.StartsWith("SCOPE:END", StringComparison.Ordinal))
        {
            if (_capturing) FinishCapture(abort: null);
            return false;
        }
        if (line.StartsWith("SCOPE:ABORT", StringComparison.Ordinal))
        {
            if (_capturing) FinishCapture(abort: line["SCOPE:ABORT".Length..].Trim());
            return false;
        }
        if (_capturing && !_gotBegin)
        {
            if (line.StartsWith("ERR ISCOPE", StringComparison.Ordinal))
                EndCapture("Board: " + line[4..], error: true);
            else if (line.StartsWith("ERR unknown command", StringComparison.Ordinal))
                EndCapture("This firmware has no ISCOPE: it needs firmware 0.8.1 or later.", error: true);
        }
        return false;
    }

    void OnSample(string line)
    {
        _lastLine = DateTime.Now;
        var p = line[3..].Split(',');
        if (p.Length < 5) return;
        var v = new double[5];
        for (int i = 0; i < 5; i++)
            if (!double.TryParse(p[i], NumberStyles.Float, CultureInfo.InvariantCulture, out v[i])) return;
        _pending.Add(new Sample(v[0], v[1], v[2], v[3], v[4]));
        int n = Math.Max(1, _pendingHeader?.N ?? 250);
        _progress.Value = Math.Clamp(_pending.Count * 1000 / n, 0, 1000);
        if (_pending.Count % 25 == 0) _status.Text = $"Receiving {_pending.Count} / {n} samples...";
    }

    void FinishCapture(string? abort)
    {
        var h = _pendingHeader;
        if (h == null || _pending.Count == 0)
        {
            EndCapture(abort != null ? $"Capture aborted by the board ({abort}), no samples." : "Capture ended without samples.", error: true);
            return;
        }
        _header = h;
        _samples = _pending.ToArray();
        _capturedAt = DateTime.Now;
        _loadedFrom = null;
        ShowCapture();
        bool partial = _samples.Length < h.N;
        if (abort != null)
            EndCapture($"Capture aborted by the board ({abort}); showing the {_samples.Length} of {h.N} samples that arrived.", error: true);
        else if (partial)
            EndCapture($"Only {_samples.Length} of {h.N} samples arrived (lines lost on the link).", error: true);
        else
        {
            EndCapture($"Captured {_samples.Length} samples at {_capturedAt:HH:mm:ss}." +
                       (Repeat ? " Repeating (press Repeat to stop)." : ""), error: false);
            if (Repeat) _ = RepeatSoonAsync();
        }
    }

    async Task RepeatSoonAsync()
    {
        // leave the board some time between captures: each one holds its loop for up to 250 ms
        await Task.Delay(500);
        if (Repeat && !_capturing && _connected() && !IsDisposed) await CaptureAsync(_spacing);
    }

    void EndCapture(string message, bool error)
    {
        _capturing = false;
        _gotBegin = false;
        _watch.Stop();
        _progress.Visible = false;
        _status.ForeColor = error ? CRed : CGrey;
        _status.Text = message;
        if (error && Repeat) { Repeat = false; _status.Text += " Repeat stopped."; }
        if (error) _log("[!] Scope: " + message);
        StateChanged?.Invoke(this, EventArgs.Empty);
    }

    void Watchdog()
    {
        if (!_capturing) { _watch.Stop(); return; }
        // the capture itself takes at most 250 ms; the board gives up a stalled transfer after 10 s
        double quiet = (DateTime.Now - _lastLine).TotalSeconds;
        if (!_gotBegin && quiet > 4) EndCapture("No answer from the board to ISCOPE (firmware older than 0.8.1?).", error: true);
        else if (_gotBegin && quiet > 12) FinishCapture(abort: "no data for 12 s");
    }

    // ------------------------------------------------------------- display

    void ShowCapture()
    {
        var s = _samples;
        double[] t = s.Select(x => x.TUs / 1000.0).ToArray();
        _sVa.Y = s.Select(x => x.Va).ToArray();
        _sVb.Y = s.Select(x => x.Vb).ToArray();
        _sVin.Y = s.Select(x => x.Vin).ToArray();
        _sVab.Y = s.Select(x => x.Va - x.Vb).ToArray();
        _sI.Y = s.Select(x => x.I).ToArray();
        _chartV.SetData(t);
        _chartI.SetData(t);
        ShowSummary();
        ShowStats();
        StateChanged?.Invoke(this, EventArgs.Empty);
    }

    void ShowSummary()
    {
        if (_header is not { } h) return;
        var sb = new StringBuilder();
        sb.Append(h.Mode);
        if (!double.IsNaN(h.F)) sb.Append($" {h.F.ToString("0.###", CultureInfo.InvariantCulture)} Hz");
        sb.Append(h.Run ? "  ·  output ON" : "  ·  output off");
        sb.Append($"  ·  {_samples.Length} samples");
        if (!double.IsNaN(h.Dt)) sb.Append($", {h.Dt.ToString("0.#", CultureInfo.InvariantCulture)} µs apart");
        if (!double.IsNaN(h.Span)) sb.Append($", {(h.Span / 1000).ToString("0.##", CultureInfo.InvariantCulture)} ms");
        if (!double.IsNaN(h.I0)) sb.Append($"  ·  I zero {h.I0.ToString("0.#", CultureInfo.InvariantCulture)} mV");
        if (h.Trip != null) sb.Append($"  ·  TRIP {h.Trip}");
        sb.Append(_loadedFrom != null ? $"  ·  {Path.GetFileName(_loadedFrom)}" : $"  ·  {_capturedAt:HH:mm:ss}");
        _summary.Text = sb.ToString();
        _summary.ForeColor = h.Trip != null ? CRed : CInk;
    }

    static (double Min, double Avg, double Max) Stat(IEnumerable<double> v)
    {
        double mn = double.MaxValue, mx = double.MinValue, sum = 0; int n = 0;
        foreach (double x in v) { mn = Math.Min(mn, x); mx = Math.Max(mx, x); sum += x; n++; }
        return n == 0 ? (double.NaN, double.NaN, double.NaN) : (mn, sum / n, mx);
    }

    void ShowStats()
    {
        _stats.BeginUpdate();
        _stats.Items.Clear();
        var s = _samples;
        void Row(string name, Func<Sample, double> f, string fmt)
        {
            var (mn, avg, mx) = Stat(s.Select(f));
            string F(double v) => double.IsNaN(v) ? "-" : v.ToString(fmt, CultureInfo.InvariantCulture);
            _stats.Items.Add(new ListViewItem(new[] { name, F(mn), F(avg), F(mx), F(mx - mn) }));
        }
        Row("I (A)", x => x.I, "0.000");
        Row("VA (V)", x => x.Va, "0.00");
        Row("VB (V)", x => x.Vb, "0.00");
        Row("VIN (V)", x => x.Vin, "0.00");
        Row("VA−VB", x => x.Va - x.Vb, "0.00");
        _stats.EndUpdate();
        _notes.Text = Checks();
    }

    /// <summary>Plain-language checks, after the firmware README's "Scope capture" notes.</summary>
    string Checks()
    {
        if (_header is not { } h || _samples.Length == 0) return "No capture yet.";
        var s = _samples;
        var notes = new List<string>();
        if (h.Trip != null)
            notes.Add($"The capture saw {h.Trip.ToLowerInvariant()} (two samples in a row over the limit) and tripped the fault: press CLEAR.");
        double vin = s.Average(x => x.Vin);
        bool stateKnown = h.Raw.Length > 0;   // a CSV without its SCOPE:BEGIN line doesn't say
        if (!h.Run && stateKnown)
            notes.Add("The output was off during the capture, so only offsets and noise are expected.");
        else if (vin < 1)
            notes.Add($"VIN is only {vin:0.00} V: the leg checks need VIN.");
        else
        {
            if (!double.IsNaN(h.F) && h.F > 0 && !double.IsNaN(h.Dt) && h.Dt > 0)
            {
                double perPeriod = 1e6 / (h.F * h.Dt);
                if (perPeriod < 8)
                    notes.Add($"Only {perPeriod:0.##} samples per output period ({h.F:0.###} Hz, {h.Dt:0} µs apart): the trace " +
                              "is aliased, so its shape means nothing. Min and max still show whether a leg ever goes high.");
            }
            string Leg(string name, Func<Sample, double> f)
            {
                double lo = s.Min(f), hi = s.Max(f);
                bool high = hi > 0.5 * vin, low = lo < 0.25 * vin;
                return high && low ? $"Leg {name} switches ({lo:0.0} to {hi:0.0} V)."
                     : high ? $"Leg {name} never goes low (min {lo:0.0} V): check its low-side FET."
                     : $"Leg {name} never goes high (max {hi:0.0} V of {vin:0.0} V VIN): check its high-side FET and gate drive.";
            }
            notes.Add(Leg("A", x => x.Va));
            notes.Add(Leg("B", x => x.Vb));
            double vab = s.Max(x => Math.Abs(x.Va - x.Vb));
            double ipp = s.Max(x => x.I) - s.Min(x => x.I);
            if (vab > 0.5 * vin && ipp < 0.05)
                notes.Add($"Almost no current (I p-p {ipp * 1000:0} mA) while VA−VB reaches {vab:0.0} V: no load current " +
                          "flows through R13 (load not between OUTA and OUTB, or a leg not switching).");
            else if (ipp >= 0.05)
            {
                // does I follow the sign of VA - VB?
                int agree = 0, count = 0;
                foreach (var x in s)
                {
                    double d = x.Va - x.Vb;
                    if (Math.Abs(d) < 0.3 * vin || Math.Abs(x.I) < 0.02) continue;
                    count++;
                    if (Math.Sign(d) == Math.Sign(x.I)) agree++;
                }
                if (count >= 10)
                    notes.Add(agree >= 0.7 * count ? $"I follows the sign of VA−VB ({agree} of {count} samples)."
                            : agree <= 0.3 * count ? $"I has the opposite sign to VA−VB in {count - agree} of {count} samples: the current sensor or load may be wired the other way round."
                            : $"I follows the sign of VA−VB in only {agree} of {count} samples (an inductive load lags, so some disagreement is normal).");
            }
        }
        return string.Join("\r\n\r\n", notes);
    }

    // ------------------------------------------------------------ CSV files

    public void SaveCsv(IWin32Window owner)
    {
        if (_header is not { } h || _samples.Length == 0) return;
        try { Directory.CreateDirectory(LocalFolder); } catch { /* the dialog still opens */ }
        using var dlg = new SaveFileDialog
        {
            Filter = "CSV (*.csv)|*.csv", InitialDirectory = Directory.Exists(LocalFolder) ? LocalFolder : null,
            FileName = $"scope_{_capturedAt:yyyyMMdd_HHmmss}.csv", Title = "Save the scope capture",
        };
        if (dlg.ShowDialog(owner) != DialogResult.OK) return;
        try
        {
            var sb = new StringBuilder();
            sb.Append("# DcAcGui scope capture ").Append(_capturedAt.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture)).Append("\r\n");
            sb.Append("# ").Append(h.Raw).Append("\r\n");
            sb.Append("t_us,i_a,va_v,vb_v,vin_v\r\n");
            foreach (var x in _samples)
                sb.Append(string.Create(CultureInfo.InvariantCulture, $"{x.TUs:0},{x.I:0.000},{x.Va:0.00},{x.Vb:0.00},{x.Vin:0.00}\r\n"));
            File.WriteAllText(dlg.FileName, sb.ToString());
            _settings.ScopeFolder = Path.GetDirectoryName(dlg.FileName);
            _settings.Save();
            _status.ForeColor = CGrey;
            _status.Text = "Saved " + dlg.FileName;
            _log("[*] Scope capture saved to " + dlg.FileName);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            _status.ForeColor = CRed;
            _status.Text = "Cannot save: " + ex.Message;
        }
    }

    public void OpenCsv(IWin32Window owner)
    {
        using var dlg = new OpenFileDialog
        {
            Filter = "Scope CSV (*.csv)|*.csv|All files (*.*)|*.*",
            InitialDirectory = Directory.Exists(LocalFolder) ? LocalFolder : Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments),
            Title = "Open a saved scope capture",
        };
        if (dlg.ShowDialog(owner) == DialogResult.OK) LoadCsv(dlg.FileName);
    }

    public void LoadCsv(string path)
    {
        try
        {
            Header? h = null;
            DateTime at = File.GetLastWriteTime(path);
            var list = new List<Sample>();
            foreach (var raw in File.ReadLines(path))
            {
                string line = raw.Trim();
                if (line.Length == 0) continue;
                if (line.StartsWith('#'))
                {
                    string body = line.TrimStart('#', ' ');
                    if (body.StartsWith("SCOPE:BEGIN", StringComparison.Ordinal)) h = Header.Parse(body);
                    else if (body.StartsWith("DcAcGui scope capture ", StringComparison.Ordinal) &&
                             DateTime.TryParse(body["DcAcGui scope capture ".Length..], CultureInfo.InvariantCulture, DateTimeStyles.None, out var d)) at = d;
                    continue;
                }
                var p = line.Split(',');
                if (p.Length < 5) continue;
                var v = new double[5];
                bool ok = true;
                for (int i = 0; i < 5 && ok; i++)
                    ok = double.TryParse(p[i], NumberStyles.Float, CultureInfo.InvariantCulture, out v[i]);
                if (ok) list.Add(new Sample(v[0], v[1], v[2], v[3], v[4]));   // the column header row fails here
            }
            if (list.Count == 0) throw new InvalidDataException("no t_us,i_a,va_v,vb_v,vin_v rows in the file");
            double dt = list.Count > 1 ? (list[^1].TUs - list[0].TUs) / (list.Count - 1) : double.NaN;
            _header = h ?? new Header(list.Count, dt, list[^1].TUs, "?", double.NaN, false, double.NaN, null, "");
            _samples = list.ToArray();
            _capturedAt = at;
            _loadedFrom = path;
            ShowCapture();
            _status.ForeColor = CGrey;
            _status.Text = $"Opened {path}" + (h == null ? " (no SCOPE:BEGIN line in it: mode, frequency and output state unknown)" : "");
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException)
        {
            _status.ForeColor = CRed;
            _status.Text = $"Cannot open {Path.GetFileName(path)}: {ex.Message}";
        }
    }

    public void OpenFolder()
    {
        Directory.CreateDirectory(LocalFolder);
        System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("explorer.exe", $"\"{LocalFolder}\"") { UseShellExecute = true });
    }
}
