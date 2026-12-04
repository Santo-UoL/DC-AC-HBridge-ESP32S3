using System.Globalization;
using System.Text;

namespace DcAcGui;

/// <summary>
/// The SD card page: lists the board's log files (SD LS), downloads one
/// (SD GET, base64 SDD: lines, resumed from the last good offset if the link
/// hiccups), deletes one (SD DEL) and plots a downloaded or local CSV log.
/// MainForm hands it every line from the board through <see cref="HandleLine"/>.
/// </summary>
public sealed class SdCardPage : Panel
{
    static readonly Color CTeal = Color.FromArgb(0x1F, 0xA3, 0x7A);
    static readonly Color CBlue = Color.FromArgb(0x2F, 0x6F, 0xD6);
    static readonly Color CGrey = Color.FromArgb(0x8A, 0x96, 0xA3);
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);
    static readonly Color CRed = Color.FromArgb(0xE0, 0x58, 0x4F);
    static readonly Color CLine = Color.FromArgb(0xD9, 0xDF, 0xE6);

    sealed record CardFile(string Name, long Size);

    readonly Func<string, Task> _send;
    readonly Func<bool> _connected;
    readonly Action<string> _log;
    readonly GuiSettings _settings;

    readonly ListView _list;
    readonly Label _cardInfo, _summary, _progressText;
    readonly ProgressBar _progress;
    readonly LogChart _chartV, _chartI;
    readonly LogChart.Series _sVin, _sIrms, _sIpk;
    readonly ListBox _events;
    readonly System.Windows.Forms.Timer _watch = new() { Interval = 1000 };

    // listing
    List<CardFile>? _pendingList;
    string _recFile = "-";
    bool _listing;
    int _listRequest;      // so an old request's timeout can't end a newer one

    // download
    string? _dlName;
    long _dlSize, _dlStartOffset;
    MemoryStream? _dlData;
    DateTime _dlLastData, _dlStarted;
    int _dlRetries;
    bool _dlCancelling;
    bool _dlResuming;      // SD STOP sent for a resume: ignore the old transfer's tail until the new BEGIN
    bool _dlBegun;         // our SDGET:BEGIN arrived: SDD lines before it belong to an older transfer
    string? _loadedPath;

    /// <summary>Busy state or selection changed (the ribbon buttons follow it).</summary>
    public event EventHandler? StateChanged;

    public bool Transferring => _dlName != null;
    public bool Listing => _listing;
    public string? SelectedFile => _list.SelectedItems.Count > 0 ? ((CardFile)_list.SelectedItems[0].Tag!).Name : null;
    public bool SelectedIsRecording => SelectedFile != null && SelectedFile.Equals(_recFile, StringComparison.OrdinalIgnoreCase);
    public bool HasPlot => _chartV.HasData;

    public string LocalFolder
    {
        get
        {
            string f = _settings.SdFolder is { Length: > 0 } s ? s
                : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "DcAcGui", "SD");
            return f;
        }
    }

    public SdCardPage(Func<string, Task> send, Func<bool> connected, Action<string> log, ToolTip tip, GuiSettings settings)
    {
        _send = send; _connected = connected; _log = log; _settings = settings;
        Dock = DockStyle.Fill;
        BackColor = Color.FromArgb(0xF3, 0xF5, 0xF8);
        Padding = new Padding(10);

        // ---- left: files on the card
        var left = new Panel { Dock = DockStyle.Left, Width = 380, BackColor = Color.White, Padding = new Padding(10) };
        left.Paint += (_, e) => { using var pen = new Pen(CLine); e.Graphics.DrawRectangle(pen, 0, 0, left.Width - 1, left.Height - 1); };
        var caption = new Label
        {
            Text = "FILES ON THE SD CARD", Dock = DockStyle.Top, Height = 22, ForeColor = CGrey,
            Font = new Font("Segoe UI Semibold", 8.5f),
        };
        _cardInfo = new Label { Dock = DockStyle.Top, Height = 22, ForeColor = CInk, Text = "Connect, then Refresh." };
        _list = new ListView
        {
            Dock = DockStyle.Fill, View = View.Details, FullRowSelect = true, MultiSelect = false,
            HideSelection = false, BorderStyle = BorderStyle.FixedSingle, Font = new Font("Segoe UI", 9.5f),
        };
        _list.Columns.Add("File", 150);
        _list.Columns.Add("Size", 90, HorizontalAlignment.Right);
        _list.Columns.Add("On this PC", 100);
        _list.SelectedIndexChanged += (_, _) => StateChanged?.Invoke(this, EventArgs.Empty);
        _list.DoubleClick += async (_, _) => await OpenOrDownloadSelectedAsync();

        var progressPanel = new Panel { Dock = DockStyle.Bottom, Height = 52, Padding = new Padding(0, 8, 0, 0) };
        _progress = new ProgressBar { Dock = DockStyle.Top, Height = 18, Maximum = 1000 };
        _progressText = new Label { Dock = DockStyle.Top, Height = 22, ForeColor = CGrey, Text = "" };
        progressPanel.Controls.Add(_progressText);
        progressPanel.Controls.Add(_progress);

        left.Controls.Add(_list);
        left.Controls.Add(progressPanel);
        left.Controls.Add(_cardInfo);
        left.Controls.Add(caption);
        tip.SetToolTip(_list, "Log files on the board's SD card (newest first). Double-click: plot it\n" +
            "(downloads it first if this PC has no copy of that size).");
        tip.SetToolTip(_cardInfo, "Card size, free space and the file being recorded now.");
        tip.SetToolTip(_progress, "Download progress.");

        // ---- right: plot of the loaded file
        var right = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 4, Padding = new Padding(10, 0, 0, 0) };
        right.RowStyles.Add(new RowStyle(SizeType.Absolute, 34));
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 38));
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 38));
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 24));
        _summary = new Label
        {
            Dock = DockStyle.Fill, TextAlign = ContentAlignment.MiddleLeft, ForeColor = CInk,
            Font = new Font("Segoe UI Semibold", 10f), Text = "Download a file or open a CSV to see its graphs.",
        };
        _chartV = new LogChart { Dock = DockStyle.Fill, Title = "Voltage", Margin = new Padding(0, 0, 0, 6) };
        _sVin = _chartV.AddSeries(new LogChart.Series { Name = "VIN", Color = CBlue, Unit = "V", Format = "0.00", Width = 2f });
        _chartI = new LogChart { Dock = DockStyle.Fill, Title = "Current", Margin = new Padding(0, 0, 0, 6) };
        _sIrms = _chartI.AddSeries(new LogChart.Series { Name = "I RMS", Color = CTeal, Unit = "A", Format = "0.000", Width = 2f });
        _sIpk = _chartI.AddSeries(new LogChart.Series { Name = "I peak", Color = Color.FromArgb(0xF0, 0xB8, 0x6E), Unit = "A", Format = "0.000", Width = 1.2f });
        // the two charts zoom, pan and point together
        _chartV.ViewChanged += (_, v) => _chartI.SetView(v.From, v.To);
        _chartI.ViewChanged += (_, v) => _chartV.SetView(v.From, v.To);
        _chartV.HoverChanged += (_, t) => _chartI.SetHover(t);
        _chartI.HoverChanged += (_, t) => _chartV.SetHover(t);
        _events = new ListBox { Dock = DockStyle.Fill, IntegralHeight = false, Font = new Font("Consolas", 9f), BorderStyle = BorderStyle.FixedSingle };
        _events.SelectedIndexChanged += (_, _) => ZoomToEvent();
        foreach (var c in new Control[] { _chartV, _chartI })
            tip.SetToolTip(c, "Mouse wheel: zoom time, drag: pan, double-click: whole file.\n" +
                "Green strip: output on. Amber dashes: events (ON/OFF, setting changes, faults).");
        tip.SetToolTip(_events, "Events in the file (command echoes, ON/OFF, faults). Click one to zoom to it.");
        right.Controls.Add(_summary, 0, 0);
        right.Controls.Add(_chartV, 0, 1);
        right.Controls.Add(_chartI, 0, 2);
        right.Controls.Add(_events, 0, 3);

        Controls.Add(right);
        Controls.Add(left);

        _watch.Tick += (_, _) => Watchdog();
    }

    // ------------------------------------------------------------ commands

    public async Task RefreshListAsync()
    {
        if (!_connected() || _listing) return;
        _listing = true;
        int request = ++_listRequest;
        _cardInfo.Text = "Reading the card...";
        StateChanged?.Invoke(this, EventArgs.Empty);
        await _send("SD LS");
        // the answer comes as SDLS lines; give up if none in 5 s
        _ = Task.Delay(5000).ContinueWith(_ => BeginInvoke(() =>
        {
            if (_listing && request == _listRequest) { _listing = false; _cardInfo.Text = "No answer from the board (firmware without SD LS?)."; StateChanged?.Invoke(this, EventArgs.Empty); }
        }), TaskScheduler.Default);
    }

    public async Task DownloadSelectedAsync()
    {
        if (SelectedFile is not { } name || Transferring || !_connected()) return;
        try { Directory.CreateDirectory(LocalFolder); }
        catch (Exception ex)
        {
            _progressText.ForeColor = CRed;
            _progressText.Text = $"Cannot use the folder {LocalFolder}: {ex.Message} (Choose folder)";
            return;
        }
        _dlName = name;
        _dlSize = ((CardFile)_list.SelectedItems[0].Tag!).Size;
        _dlData = new MemoryStream();
        _dlStartOffset = 0;
        _dlRetries = 0;
        _dlCancelling = false;
        _dlResuming = false;
        _dlBegun = false;
        _dlStarted = _dlLastData = DateTime.Now;
        _progress.Value = 0;
        _progressText.ForeColor = CGrey;
        _progressText.Text = $"Downloading {name}...";
        _watch.Start();
        StateChanged?.Invoke(this, EventArgs.Empty);
        _log($"[*] SD: downloading {name}");
        await _send($"SD GET {name}");
    }

    public async Task CancelTransferAsync()
    {
        if (!Transferring) return;
        _dlCancelling = true;
        await _send("SD STOP");
        EndDownload("Download cancelled.", error: false);
    }

    public async Task DeleteSelectedAsync(IWin32Window owner)
    {
        if (SelectedFile is not { } name || !_connected()) return;
        if (SelectedIsRecording)
        {
            MessageBox.Show(owner, $"{name} is being recorded. Stop SD recording (REC OFF) first.", "Delete",
                MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }
        string local = Path.Combine(LocalFolder, name);
        var r = MessageBox.Show(owner,
            $"Delete {name} from the SD card?\n\nThis cannot be undone on the card." +
            (File.Exists(local) ? $"\nThe copy on this PC ({local}) is kept." : "\nThis PC has no copy of it."),
            "Delete from SD card", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2);
        if (r != DialogResult.Yes) return;
        await _send($"SD DEL {name}");
    }

    public void OpenLocalCsv(IWin32Window owner)
    {
        using var dlg = new OpenFileDialog
        {
            Filter = "CSV logs (*.csv)|*.csv|All files (*.*)|*.*",
            InitialDirectory = Directory.Exists(LocalFolder) ? LocalFolder : Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments),
            Title = "Open a log (SD card or PC CSV)",
        };
        if (dlg.ShowDialog(owner) == DialogResult.OK) LoadFile(dlg.FileName);
    }

    public void OpenFolder()
    {
        Directory.CreateDirectory(LocalFolder);
        System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo("explorer.exe", $"\"{LocalFolder}\"") { UseShellExecute = true });
    }

    public void ChooseFolder(IWin32Window owner)
    {
        using var dlg = new FolderBrowserDialog { Description = "Folder for files downloaded from the SD card", SelectedPath = LocalFolder };
        if (dlg.ShowDialog(owner) != DialogResult.OK) return;
        _settings.SdFolder = dlg.SelectedPath;
        _settings.Save();
        MarkLocalCopies();
    }

    public void ResetZoom() { _chartV.ResetView(); _chartI.ResetView(); }

    async Task OpenOrDownloadSelectedAsync()
    {
        if (SelectedFile is not { } name) return;
        var f = (CardFile)_list.SelectedItems[0].Tag!;
        string local = Path.Combine(LocalFolder, name);
        if (File.Exists(local) && new FileInfo(local).Length == f.Size) LoadFile(local);
        else await DownloadSelectedAsync();
    }

    public void OnConnectionChanged(bool up)
    {
        if (!up)
        {
            if (Transferring) EndDownload("Link lost; download stopped. Connect and download again.", error: true);
            _listing = false;
            _cardInfo.Text = "Not connected. Downloaded files can still be opened.";
        }
        else _cardInfo.Text = "Connected. Press Refresh to read the card.";
        StateChanged?.Invoke(this, EventArgs.Empty);
    }

    // ------------------------------------------------------- board lines

    /// <summary>Handles SD lines. Returns true when the line should not go to the console.</summary>
    public bool HandleLine(string line)
    {
        if (line.StartsWith("SDD:", StringComparison.Ordinal)) { OnData(line); return true; }
        if (line.StartsWith("SDFILE:", StringComparison.Ordinal))
        {
            // SDFILE:<name> SIZE:<bytes>
            var parts = line[7..].Split(' ');
            if (_pendingList != null && parts.Length >= 2 && parts[1].StartsWith("SIZE:") &&
                long.TryParse(parts[1][5..], NumberStyles.Integer, CultureInfo.InvariantCulture, out long size))
                _pendingList.Add(new CardFile(parts[0], size));
            return true;
        }
        if (line.StartsWith("SDLS:BEGIN", StringComparison.Ordinal))
        {
            _pendingList = new();
            string Field(string key) => line.Split(' ').FirstOrDefault(p => p.StartsWith(key))?[key.Length..] ?? "?";
            _recFile = Field("REC:");
            string total = Field("TOTAL:"), n = Field("N:");
            _cardInfo.Text = $"Card {Field("CARD:")}, free {Field("FREE:")}" +
                (_recFile != "-" ? $", recording {_recFile}" : "") + (total != n ? $"  (showing {n} of {total})" : "");
            return true;
        }
        if (line.StartsWith("SDLS:END", StringComparison.Ordinal))
        {
            ShowList(_pendingList ?? new());
            _log($"[*] SD: {_pendingList?.Count ?? 0} file(s) on the card");
            _pendingList = null;
            _listing = false;
            StateChanged?.Invoke(this, EventArgs.Empty);
            return true;
        }
        if (line.StartsWith("SDGET:BEGIN", StringComparison.Ordinal))
        {
            // SDGET:BEGIN <name> SIZE:<n> OFFSET:<o>
            var p = line.Split(' ');
            if (_dlName != null && p.Length >= 4 && p[1].Equals(_dlName, StringComparison.OrdinalIgnoreCase) &&
                p[2].StartsWith("SIZE:") && long.TryParse(p[2][5..], NumberStyles.Integer, CultureInfo.InvariantCulture, out long size))
            {
                _dlSize = size;
                _dlLastData = DateTime.Now;
                _dlResuming = false;
                _dlBegun = true;
            }
            return true;
        }
        if (line.StartsWith("SDGET:END", StringComparison.Ordinal))
        {
            if (!_dlResuming) OnEnd(line);   // an END from the transfer being replaced is not ours
            return false;
        }
        if (line.StartsWith("SDGET:ERR", StringComparison.Ordinal))
        {
            // SDGET:ERR <file> <why>, e.g. "read failed" or "busy"
            if (Transferring && !_dlResuming) EndDownload("Download failed: " + line[10..], error: true);
            return false;
        }
        if (line.StartsWith("SDGET:ABORT", StringComparison.Ordinal))
        {
            // SDGET:ABORT <file> stopped | timeout | link lost. "stopped" answers our own
            // SD STOP (cancel or resume); timeout and link lost are worth resuming.
            if (Transferring && !_dlCancelling && !_dlResuming)
            {
                if (line.EndsWith("timeout", StringComparison.Ordinal) || line.EndsWith("link lost", StringComparison.Ordinal))
                    _ = ResumeAsync("board " + line[(line.IndexOf(' ', 12) + 1)..]);
                else EndDownload("Download stopped by the board.", error: true);
            }
            return false;
        }
        if (line.StartsWith("OK SD DEL", StringComparison.Ordinal))
        {
            _ = RefreshListAsync();
            return false;
        }
        if (line.StartsWith("ERR SD", StringComparison.Ordinal))
        {
            if (_listing) { _listing = false; StateChanged?.Invoke(this, EventArgs.Empty); }
            _cardInfo.Text = line[4..];
            if (Transferring && line.Contains("GET")) EndDownload(line, error: true);
            return false;
        }
        return false;
    }

    void OnData(string line)
    {
        if (_dlName == null || _dlData == null || !_dlBegun) return;
        int sp = line.IndexOf(' ');
        if (sp < 5 || !long.TryParse(line.AsSpan(4, sp - 4), NumberStyles.Integer, CultureInfo.InvariantCulture, out long ofs)) return;
        long expected = _dlStartOffset + _dlData.Length;
        if (ofs < expected) return;            // already have it (after a resume)
        if (ofs > expected) { if (!_dlResuming) _ = ResumeAsync($"gap at {expected}"); return; }
        byte[] bytes;
        try { bytes = Convert.FromBase64String(line[(sp + 1)..]); }
        catch (FormatException) { if (!_dlResuming) _ = ResumeAsync($"bad data at {ofs}"); return; }
        _dlData.Write(bytes);
        _dlLastData = DateTime.Now;
        _dlRetries = 0;            // progress: only failures in a row count
        UpdateProgress();
    }

    void OnEnd(string line)
    {
        if (_dlName == null || _dlData == null || !_dlBegun) return;
        var p = line.Split(' ');
        if (p.Length < 2 || !p[1].Equals(_dlName, StringComparison.OrdinalIgnoreCase)) return;
        long have = _dlStartOffset + _dlData.Length;
        if (have < _dlSize) { _ = ResumeAsync($"ended at {have} of {_dlSize}"); return; }
        string path = Path.Combine(LocalFolder, _dlName);
        string part = path + ".part";
        try
        {
            File.WriteAllBytes(part, _dlData.ToArray());
            try { File.Move(part, path, overwrite: true); }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                // e.g. the old copy is open in Excel: keep the new one next to it
                path = Path.Combine(LocalFolder, Path.GetFileNameWithoutExtension(_dlName) +
                                    $"_{DateTime.Now:HHmmss}" + Path.GetExtension(_dlName));
                File.Move(part, path);
            }
            double s = Math.Max(0.1, (DateTime.Now - _dlStarted).TotalSeconds);
            string msg = $"Saved {path}  ({FormatSize(have)} in {s:0.0} s, {have / 1024.0 / s:0.0} kB/s)";
            EndDownload(msg, error: false);
            _log("[*] SD: " + msg);
            MarkLocalCopies();
            LoadFile(path);
        }
        catch (Exception ex) { EndDownload("Cannot save: " + ex.Message, error: true); }
    }

    async Task ResumeAsync(string why)
    {
        if (_dlName == null || _dlData == null || _dlResuming) return;
        if (++_dlRetries > 5) { EndDownload($"Download failed ({why}), too many retries.", error: true); return; }
        _dlResuming = true;
        long from = _dlStartOffset + _dlData.Length;
        _dlBegun = false;
        _log($"[*] SD: {why}, resuming {_dlName} from byte {from}");
        _dlLastData = DateTime.Now;
        string name = _dlName;
        await _send("SD STOP");
        await Task.Delay(300);
        if (_dlName == name) await _send($"SD GET {name} {from}");
    }

    void Watchdog()
    {
        if (!Transferring) { _watch.Stop(); return; }
        if ((DateTime.Now - _dlLastData).TotalSeconds > 6)
        {
            _dlResuming = false;   // a resume that got no BEGIN back: try again
            _ = ResumeAsync("no data for 6 s");
        }
    }

    void UpdateProgress()
    {
        if (_dlData == null || _dlSize <= 0) return;
        long have = _dlStartOffset + _dlData.Length;
        _progress.Value = (int)Math.Clamp(have * 1000 / _dlSize, 0, 1000);
        double s = Math.Max(0.1, (DateTime.Now - _dlStarted).TotalSeconds);
        double rate = have / 1024.0 / s;
        double left = rate > 0 ? (_dlSize - have) / 1024.0 / rate : 0;
        _progressText.Text = $"{_dlName}: {FormatSize(have)} of {FormatSize(_dlSize)}  {rate:0.0} kB/s  ~{left:0} s left";
    }

    void EndDownload(string message, bool error)
    {
        _dlName = null;
        _dlData?.Dispose();
        _dlData = null;
        _watch.Stop();
        _progress.Value = error ? 0 : _progress.Value;
        _progressText.ForeColor = error ? CRed : CGrey;
        _progressText.Text = message;
        if (error) _log("[!] SD: " + message);
        StateChanged?.Invoke(this, EventArgs.Empty);
    }

    // ------------------------------------------------------------ list

    void ShowList(List<CardFile> files)
    {
        string? keep = SelectedFile;
        _list.BeginUpdate();
        _list.Items.Clear();
        foreach (var f in files.OrderByDescending(f => f.Name, StringComparer.OrdinalIgnoreCase))
        {
            bool rec = f.Name.Equals(_recFile, StringComparison.OrdinalIgnoreCase);
            var it = new ListViewItem(new[] { f.Name, FormatSize(f.Size), rec ? "recording" : "" }) { Tag = f };
            if (rec) it.ForeColor = CRed;
            _list.Items.Add(it);
            if (f.Name == keep) it.Selected = true;
        }
        _list.EndUpdate();
        MarkLocalCopies();
    }

    void MarkLocalCopies()
    {
        foreach (ListViewItem it in _list.Items)
        {
            var f = (CardFile)it.Tag!;
            if (f.Name.Equals(_recFile, StringComparison.OrdinalIgnoreCase)) continue;
            string local = Path.Combine(LocalFolder, f.Name);
            it.SubItems[2].Text = !File.Exists(local) ? "" : new FileInfo(local).Length == f.Size ? "yes" : "older copy";
        }
    }

    static string FormatSize(long b) =>
        b >= 1024 * 1024 ? $"{b / 1024.0 / 1024.0:0.0} MB" : b >= 1024 ? $"{b / 1024.0:0.0} kB" : $"{b} B";

    // ------------------------------------------------------------ plot

    public async void LoadFile(string path)
    {
        try
        {
            _summary.Text = $"Reading {Path.GetFileName(path)}...";
            var log = await Task.Run(() => LogFile.Load(path));
            if (IsDisposed) return;
            _sVin.Y = log.Vin;
            _sIrms.Y = log.Irms;
            _sIpk.Y = log.Ipk;
            _chartV.SetData(log.T, log.Run, log.Events);
            _chartI.SetData(log.T, log.Run, log.Events);
            _events.BeginUpdate();
            _events.Items.Clear();
            foreach (var (t, text) in log.Events)
                _events.Items.Add(string.Create(CultureInfo.InvariantCulture, $"{t,9:0.0} s  {text}"));
            _events.EndUpdate();
            _loadedPath = path;
            double dur = log.T.Length > 1 ? log.T[^1] - log.T[0] : 0;
            static double Min(double[] a) => a.Where(x => !double.IsNaN(x)).DefaultIfEmpty(0).Min();
            static double Max(double[] a) => a.Where(x => !double.IsNaN(x)).DefaultIfEmpty(0).Max();
            _summary.Text = log.T.Length == 0
                ? $"{Path.GetFileName(path)}: no data rows"
                : $"{Path.GetFileName(path)}   {log.T.Length} rows, {TimeSpan.FromSeconds(Math.Round(dur)):g}   " +
                  $"VIN {Min(log.Vin):0.00}-{Max(log.Vin):0.00} V   I RMS max {Max(log.Irms):0.000} A   " +
                  $"I peak max {Max(log.Ipk):0.000} A   {log.Events.Length} events";
            StateChanged?.Invoke(this, EventArgs.Empty);
        }
        catch (Exception ex)
        {
            _summary.Text = "Download a file or open a CSV to see its graphs.";
            if (!IsDisposed)
                MessageBox.Show(this, "Cannot read " + path + ":\n" + ex.Message, "Open log", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    void ZoomToEvent()
    {
        if (_events.SelectedIndex < 0 || !_chartV.HasData) return;
        string s = (string)_events.SelectedItem!;
        if (!double.TryParse(s.AsSpan(0, 9).Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out double t)) return;
        double half = Math.Min(15, Math.Max(2, _chartV.Duration / 2));
        _chartV.SetView(t - half, t + half);
        _chartI.SetView(t - half, t + half);
        _chartV.SetHover(t);
        _chartI.SetHover(t);
    }
}

/// <summary>
/// A log CSV (the board's SD log or this app's PC log) read by column name:
/// time_s, run, vin_v, i_rms_a, i_pk_a and event are used.
/// </summary>
public sealed class LogFile
{
    public double[] T = [], Vin = [], Irms = [], Ipk = [];
    public bool[] Run = [];
    public (double T, string Text)[] Events = [];

    /// <summary>Splits one CSV row; a field in double quotes may hold commas and "" for a quote.</summary>
    static string[] SplitCsv(string line)
    {
        if (!line.Contains('"')) return line.Split(',');
        var fields = new List<string>();
        var cur = new StringBuilder();
        bool quoted = false;
        for (int i = 0; i < line.Length; i++)
        {
            char c = line[i];
            if (quoted)
            {
                if (c == '"' && i + 1 < line.Length && line[i + 1] == '"') { cur.Append('"'); i++; }
                else if (c == '"') quoted = false;
                else cur.Append(c);
            }
            else if (c == '"') quoted = true;
            else if (c == ',') { fields.Add(cur.ToString()); cur.Clear(); }
            else cur.Append(c);
        }
        fields.Add(cur.ToString());
        return fields.ToArray();
    }

    public static LogFile Load(string path)
    {
        using var reader = new StreamReader(path, Encoding.UTF8);
        string? header = reader.ReadLine() ?? throw new InvalidDataException("empty file");
        var cols = SplitCsv(header).Select(c => c.Trim().ToLowerInvariant()).ToList();
        int Col(string name) => cols.IndexOf(name);
        int cT = Col("time_s"), cRun = Col("run"), cV = Col("vin_v"), cI = Col("i_rms_a"), cP = Col("i_pk_a"), cE = Col("event");
        if (cT < 0 || cV < 0) throw new InvalidDataException("not a DC-AC log (no time_s / vin_v column)");

        var t = new List<double>(); var v = new List<double>(); var ir = new List<double>(); var ip = new List<double>();
        var run = new List<bool>(); var ev = new List<(double, string)>();
        static double Num(string[] f, int i) =>
            i >= 0 && i < f.Length && double.TryParse(f[i], NumberStyles.Float, CultureInfo.InvariantCulture, out double d) ? d : double.NaN;
        string? line;
        while ((line = reader.ReadLine()) != null)
        {
            if (line.Length == 0) continue;
            var f = SplitCsv(line);
            double tt = Num(f, cT);
            if (double.IsNaN(tt)) continue;
            string e = cE >= 0 && cE < f.Length ? f[cE].Trim() : "";
            if (e.Length > 0) ev.Add((tt, e));
            // rows must be in time order for the chart; skip one that goes back
            if (t.Count > 0 && tt < t[^1]) continue;
            t.Add(tt); v.Add(Num(f, cV)); ir.Add(Num(f, cI)); ip.Add(Num(f, cP));
            run.Add(cRun >= 0 && cRun < f.Length && f[cRun].Trim() == "1");
        }
        return new LogFile { T = t.ToArray(), Vin = v.ToArray(), Irms = ir.ToArray(), Ipk = ip.ToArray(), Run = run.ToArray(), Events = ev.ToArray() };
    }
}
