using System.Diagnostics;
using System.Globalization;
using System.Text.Json;

namespace DcAcGui;

/// <summary>
/// Control panel for the DC-AC H-bridge over BLE (Nordic UART) or the board's
/// USB serial console; both carry the same text. Every button
/// sends the same text command as the serial console; the 100 ms telemetry
/// line drives the readouts, the input fields and the trend charts.
/// </summary>
public sealed class MainForm : Form
{
    const string DeviceName = "DCAC-HBridge";   // firmware BLE_DEVICE_NAME
    static readonly TimeSpan StaleAfter = TimeSpan.FromSeconds(2);

    // Palette shared with the smart-dressing GUI.
    static readonly Color CTeal = Color.FromArgb(0x1F, 0xA3, 0x7A);
    static readonly Color CAmber = Color.FromArgb(0xE8, 0xA3, 0x3D);
    static readonly Color CRed = Color.FromArgb(0xE0, 0x58, 0x4F);
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);
    static readonly Color CGrey = Color.FromArgb(0x8A, 0x96, 0xA3);
    static readonly Color CBack = Color.FromArgb(0xF3, 0xF5, 0xF8);
    static readonly Color CLine = Color.FromArgb(0xD9, 0xDF, 0xE6);
    static readonly Color CBlue = Color.FromArgb(0x2F, 0x6F, 0xD6);

    readonly BleClient _ble;
    readonly SerialLink _serial;
    IBoardLink _link;                  // the one chosen in the header (only changed while disconnected)
    readonly GuiSettings _settings = GuiSettings.Load();
    readonly System.Windows.Forms.Timer _tick = new() { Interval = 250 };
    readonly List<BleDeviceInfo> _scanned = new();
    bool _busy, _closing;
    bool _linkUp;                      // the last ConnectionChanged said up
    TaskCompletionSource<bool>? _offWait;   // completed by "OK OFF" or a RUN:0 line
    decimal? _pendingIlim, _pendingVmax;    // sent, kept as "last sent" once the board answers OK
    bool _userDropped;                 // Disconnect was clicked: don't reconnect
    CancellationTokenSource? _retry;   // set while reconnecting after a lost link
    ulong? _bleAddr;                   // board connected last over BLE
    string? _serialPortUsed;           // COM port connected last
    Telemetry? _last;
    DateTime _lastTel = DateTime.MinValue;
    CsvLogger? _csv;
    string? _fwVersion;
    readonly List<string> _history = new();
    int _historyPos;

    // ribbon
    RibbonBar _ribbon = null!;
    ComboBox cmbLink = null!, cmbDevice = null!;
    Button btnScan = null!, btnConnect = null!, btnClearCharts = null!, btnAuto = null!;
    Label lblLink = null!;
    bool? _recShown;

    // pages under the ribbon
    Panel _homeBody = null!;
    SdCardPage _sd = null!;
    Button btnSdRefresh = null!, btnSdDownload = null!, btnSdDelete = null!, btnSdCancel = null!;
    Button btnSdOpen = null!, btnSdFolder = null!, btnSdChoose = null!, btnSdReset = null!;
    ScopePage _scope = null!;
    ComboBox cmbScopeDt = null!;
    Button btnScopeCapture = null!, btnScopeRepeat = null!, btnScopeSave = null!, btnScopeOpen = null!;
    Button btnScopeFolder = null!, btnScopeReset = null!;

    // state + readouts
    Label lblState = null!, lblStateSub = null!;
    readonly Dictionary<string, Label> _read = new();
    Button btnStart = null!, btnStop = null!, btnClear = null!, btnSdRec = null!, btnCsv = null!;

    // settings
    ComboBox cmbMode = null!;
    Panel pnlSq = null!, pnlSpwm = null!;
    readonly List<SettingRow> _rows = new();
    SettingRow rowSqF = null!, rowTon = null!, rowToff = null!, rowDuty = null!;
    SettingRow rowSpF = null!, rowM = null!, rowFc = null!, rowRamp = null!;
    SettingRow rowDt = null!, rowIlim = null!, rowVmax = null!;

    // charts + console
    TrendChart chartV = null!, chartI = null!;
    TrendChart.Series sVin = null!, sIrms = null!, sIpk = null!;
    Label lblModeTile = null!;
    ComboBox cmbSpan = null!;
    TextBox txtConsole = null!, txtCmd = null!;
    CheckBox chkShowTel = null!;

    // status bar
    ToolStripStatusLabel stStatus = null!, stCsv = null!;

    readonly ToolTip _tip = new() { AutoPopDelay = 20000, InitialDelay = 400, ReshowDelay = 100, ShowAlways = true };

    public MainForm()
    {
        Text = "DC-AC H-Bridge — control";
        Font = new Font("Segoe UI", 9f);
        BackColor = CBack;
        MinimumSize = new Size(1100, 720);
        Size = new Size(1320, 860);
        StartPosition = FormStartPosition.CenterScreen;
        WindowState = FormWindowState.Maximized;   // always open maximized
        KeyPreview = true;
        Icon = new Icon(typeof(MainForm).Assembly.GetManifestResourceStream("app.ico")!);

        BuildUi();

        _ble = new BleClient();
        _serial = new SerialLink();
        foreach (IBoardLink l in new IBoardLink[] { _ble, _serial })
        {
            // Only the link chosen in the header talks to the UI.
            l.LineReceived += (s, line) => { if (ReferenceEquals(s, _link)) OnLine(line); };
            l.Status += (s, msg) =>
            {
                if (_closing || !ReferenceEquals(s, _link)) return;
                stStatus.Text = msg; stStatus.ForeColor = CInk; Log("[*] " + msg);
            };
            l.ConnectionChanged += (s, up) => { if (!_closing && ReferenceEquals(s, _link)) OnConnectionChanged(up); };
        }

        // "--connect" connects at start (for a shortcut) over the link used last;
        // "--ble" / "--serial" pick the link, "--port COMn" the serial port.
        var args = Environment.GetCommandLineArgs().Skip(1).ToList();
        bool Arg(string a) => args.Any(x => x.Equals(a, StringComparison.OrdinalIgnoreCase));
        int pi = args.FindIndex(x => x.Equals("--port", StringComparison.OrdinalIgnoreCase));
        if (pi >= 0 && pi + 1 < args.Count) _settings.SerialPort = args[pi + 1].ToUpperInvariant();
        bool serial = Arg("--serial") || (!Arg("--ble") && _settings.Link == "USB");
        _link = serial ? _serial : _ble;
        cmbLink.SelectedIndex = serial ? 1 : 0;
        cmbLink.SelectedIndexChanged += (_, _) => OnLinkChoiceChanged();
        FillDeviceList();

        _tick.Tick += (_, _) => OnTick();
        _tick.Start();
        if (Arg("--connect"))
            Shown += async (_, _) => await ConnectToggleAsync();
        // Look for a newer GUI on GitHub once the window is up (quiet if offline).
        Shown += async (_, _) => { await Task.Delay(1500); await CheckForUpdateAsync(manual: false); };
        UpdateEnabled();
        ShowState();
    }

    // ------------------------------------------------------------------ UI

    void BuildUi()
    {
        BuildRibbon();

        // Status bar
        var status = new StatusStrip { SizingGrip = true, BackColor = Color.White };
        stStatus = new ToolStripStatusLabel("Ready") { Spring = true, TextAlign = ContentAlignment.MiddleLeft };
        stCsv = new ToolStripStatusLabel("PC CSV: off");
        status.Items.AddRange(new ToolStripItem[] { stStatus, stCsv });
        status.ShowItemToolTips = true;
        stStatus.ToolTipText = "Last link status or reply from the board (errors in red).";
        stCsv.ToolTipText = "PC CSV log: file name and rows written.";

        // Left column: state, controls, settings
        var left = new Panel { Dock = DockStyle.Left, Width = 372, AutoScroll = true, Padding = new Padding(10, 10, 6, 10) };
        var leftStack = new FlowLayoutPanel
        {
            FlowDirection = FlowDirection.TopDown, WrapContents = false, AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink, Location = new Point(10, 10),
        };
        leftStack.Controls.Add(BuildStateCard());
        leftStack.Controls.Add(BuildControlCard());
        leftStack.Controls.Add(BuildSettingsCard());
        left.Controls.Add(leftStack);

        // Right: charts and console
        var right = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 3, Padding = new Padding(4, 10, 10, 6) };
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 34));
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 34));
        right.RowStyles.Add(new RowStyle(SizeType.Percent, 32));

        chartV = new TrendChart { Dock = DockStyle.Fill, Title = "Voltage", Margin = new Padding(0, 0, 0, 6) };
        sVin = chartV.AddSeries(new TrendChart.Series { Name = "VIN", Color = CBlue, Unit = "V", Format = "0.00", Width = 2.2f });
        chartI = new TrendChart { Dock = DockStyle.Fill, Title = "Current", Margin = new Padding(0, 0, 0, 6) };
        sIrms = chartI.AddSeries(new TrendChart.Series { Name = "I RMS", Color = CTeal, Unit = "A", Format = "0.000", Width = 2.2f });
        sIpk = chartI.AddSeries(new TrendChart.Series { Name = "I peak", Color = Color.FromArgb(0xF0, 0xB8, 0x6E), Unit = "A", Format = "0.000", Width = 1.4f });
        chartV.SpanSeconds = chartI.SpanSeconds = _settings.ChartSpanS;
        _tip.SetToolTip(chartV, "Input voltage VIN, one point per telemetry line (100 ms average).\n" +
            "Autoscaled from 0. Green strip under the plot: output on.");
        _tip.SetToolTip(chartI, "I RMS (bold) and I peak over each 100 ms window (current sampled at 4 kHz).\n" +
            "Autoscaled from 0. Green strip under the plot: output on.");

        right.Controls.Add(chartV, 0, 0);
        right.Controls.Add(chartI, 0, 1);
        right.Controls.Add(BuildConsole(), 0, 2);

        // Home page body: the controls and live charts. The SD Card page swaps in for it.
        _homeBody = new Panel { Dock = DockStyle.Fill };
        _homeBody.Controls.Add(right);
        _homeBody.Controls.Add(left);
        _sd = new SdCardPage(cmd => SendAsync(cmd, quiet: true), () => _link.IsConnected, Log, _tip, _settings)
        {
            Visible = false,
        };
        _sd.StateChanged += (_, _) => UpdateEnabled();
        _scope = new ScopePage(cmd => SendAsync(cmd, quiet: true), () => _link.IsConnected, Log, _tip, _settings)
        {
            Visible = false,
        };
        _scope.StateChanged += (_, _) => { ShowRepeat(); UpdateEnabled(); };
        _ribbon.PageChanged += (_, page) =>
        {
            _homeBody.Visible = page == "Home";
            _sd.Visible = page == "SD Card";
            _scope.Visible = page == "Scope";
        };

        Controls.Add(_sd);
        Controls.Add(_scope);
        Controls.Add(_homeBody);
        Controls.Add(status);
        Controls.Add(_ribbon);
    }

    static Button RibbonButton(string text, char glyph, Color? color = null) =>
        RibbonBar.Style(new Button(), text, glyph, color);

    void BuildRibbon()
    {
        _ribbon = new RibbonBar("DC-AC H-Bridge");
        lblLink = _ribbon.StatusLabel;
        lblLink.Text = "Disconnected";
        _tip.SetToolTip(lblLink, "Link state.");

        // ---- Home: connection, recording, charts
        var home = _ribbon.AddPage("Home");
        var sdPage = _ribbon.AddPage("SD Card");
        var scopePage = _ribbon.AddPage("Scope");

        cmbLink = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        cmbLink.Items.AddRange(new object[] { "BLE", "USB serial" });
        cmbDevice = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, DropDownWidth = 380 };
        btnScan = RibbonButton("Scan", '\uE721');
        btnConnect = RibbonButton("Connect", '\uE703');
        _tip.SetToolTip(cmbLink, "How this PC talks to the board:\n" +
            "BLE: wireless (Nordic UART service, device " + DeviceName + ").\n" +
            "USB serial: the board's USB port (its serial console, 115200). Close any serial monitor first,\n" +
            "and disconnect here before uploading firmware.\n" +
            "Same commands, replies and telemetry either way. Can be changed while disconnected.");
        btnScan.Click += async (_, _) => await ScanAsync();
        btnConnect.Click += async (_, _) => await ConnectToggleAsync();
        btnAuto = RibbonButton("Auto reconnect", '\uE8EE');
        btnAuto.Click += (_, _) =>
        {
            _settings.AutoReconnect = !_settings.AutoReconnect;
            _settings.Save();
            if (!_settings.AutoReconnect) _retry?.Cancel();
            ShowAuto();
        };
        _tip.SetToolTip(btnAuto, "When on (green), a link that drops by itself (USB cable pulled, board reset,\n" +
            "BLE out of range) is reconnected every 3 s until it comes back, so STOP works again quickly.\n" +
            "Disconnect clicked here never reconnects. Click to turn it on or off (remembered).");
        AttachDisabledTips(RibbonBar.AddGroup(home, "Connection", RibbonBar.Stack(280, cmbLink, cmbDevice), btnScan, btnConnect, btnAuto));
        ShowAuto();

        btnSdRec = RibbonButton("SD REC", '\uE7C8', CRed);
        btnSdRec.Click += async (_, _) => await SendAsync(_last?.Rec == true ? "REC OFF" : "REC ON");
        _tip.SetToolTip(btnSdRec, "Start or stop recording on the board's SD card (REC ON / REC OFF):\n" +
            "one row per 100 ms to /LOG_nnnn.CSV on the card. The SD Card tab lists, downloads and plots the files.");
        btnCsv = RibbonButton("PC CSV", '\uE74E');
        btnCsv.Click += (_, _) => ToggleCsv();
        _tip.SetToolTip(btnCsv, "Log every telemetry line and event to a CSV file on this PC\n" +
            "(same columns as the SD card log). Click again to stop.");
        AttachDisabledTips(RibbonBar.AddGroup(home, "Record", btnSdRec, btnCsv));

        cmbSpan = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        foreach (var s in new[] { 10, 30, 60, 120, 300, 600 }) cmbSpan.Items.Add($"{s} s");
        cmbSpan.SelectedItem = $"{_settings.ChartSpanS} s";
        if (cmbSpan.SelectedIndex < 0) cmbSpan.SelectedIndex = 2;
        cmbSpan.SelectedIndexChanged += (_, _) =>
        {
            int s = int.Parse(cmbSpan.Text.Split(' ')[0], CultureInfo.InvariantCulture);
            chartV.SpanSeconds = chartI.SpanSeconds = s;
            _settings.ChartSpanS = s;
            _settings.Save();
            chartV.Invalidate(); chartI.Invalidate();
        };
        var spanLabel = new Label { Text = "Time span", ForeColor = CGrey, Height = 18, TextAlign = ContentAlignment.BottomLeft };
        btnClearCharts = RibbonButton("Clear charts", '\uE894');
        btnClearCharts.Click += (_, _) => { chartV.Clear(); chartI.Clear(); };
        _tip.SetToolTip(cmbSpan, "Visible time window of both charts (10 min of history is kept).");
        _tip.SetToolTip(btnClearCharts, "Clear the chart history.");
        RibbonBar.AddGroup(home, "Charts", RibbonBar.Stack(90, spanLabel, cmbSpan), btnClearCharts);

        var btnUpdate = RibbonButton("Updates", '');
        btnUpdate.Click += async (_, _) => await CheckForUpdateAsync(manual: true);
        _tip.SetToolTip(btnUpdate, $"This is DC-AC GUI {UpdateChecker.Show(UpdateChecker.Current)}.\n" +
            "Checks the GitHub releases for a newer GUI and offers to install it.\n" +
            "The check also runs by itself at every start (quiet when offline).");
        RibbonBar.AddGroup(home, "App", btnUpdate);

        // ---- SD Card: the board's log files
        btnSdRefresh = RibbonButton("Refresh", '\uE72C');
        btnSdRefresh.Click += async (_, _) => await _sd.RefreshListAsync();
        _tip.SetToolTip(btnSdRefresh, "Read the list of log files on the board's SD card (SD LS).");
        AttachDisabledTips(RibbonBar.AddGroup(sdPage, "Card", btnSdRefresh));

        btnSdDownload = RibbonButton("Download", '\uE896');
        btnSdDownload.Click += async (_, _) => await _sd.DownloadSelectedAsync();
        _tip.SetToolTip(btnSdDownload, "Copy the selected file to this PC and plot it (SD GET).\n" +
            "Roughly 15-25 kB/s over BLE (62 kB took 2.6 s), faster over USB. Recording can go on meanwhile.");
        btnSdDelete = RibbonButton("Delete", '\uE74D', CRed);
        btnSdDelete.Click += async (_, _) => await _sd.DeleteSelectedAsync(this);
        _tip.SetToolTip(btnSdDelete, "Delete the selected file from the SD card (SD DEL), after asking.\n" +
            "The file being recorded can't be deleted. A copy on this PC is kept.");
        AttachDisabledTips(RibbonBar.AddGroup(sdPage, "File", btnSdDownload, btnSdDelete));

        btnSdCancel = RibbonButton("Cancel", '\uE711', CRed);
        btnSdCancel.Click += async (_, _) => await _sd.CancelTransferAsync();
        _tip.SetToolTip(btnSdCancel, "Stop the download in progress (SD STOP). The part received is not kept.");
        AttachDisabledTips(RibbonBar.AddGroup(sdPage, "Transfer", btnSdCancel));

        btnSdOpen = RibbonButton("Open CSV", '\uE8E5');
        btnSdOpen.Click += (_, _) => _sd.OpenLocalCsv(this);
        _tip.SetToolTip(btnSdOpen, "Plot a CSV already on this PC: a downloaded SD file or a PC CSV log.");
        btnSdFolder = RibbonButton("Open folder", '\uE838');
        btnSdFolder.Click += (_, _) => _sd.OpenFolder();
        _tip.SetToolTip(btnSdFolder, "Open the download folder in Explorer.");
        btnSdChoose = RibbonButton("Choose folder", '\uE8B7');
        btnSdChoose.Click += (_, _) => _sd.ChooseFolder(this);
        _tip.SetToolTip(btnSdChoose, "Choose where SD files are saved.");
        RibbonBar.AddGroup(sdPage, "On this PC", btnSdOpen, btnSdFolder, btnSdChoose);

        btnSdReset = RibbonButton("Whole file", '\uE740');
        btnSdReset.Click += (_, _) => _sd.ResetZoom();
        _tip.SetToolTip(btnSdReset, "Zoom the graphs out to the whole file (same as double-clicking a graph).");
        AttachDisabledTips(RibbonBar.AddGroup(sdPage, "Graph", btnSdReset));

        // ---- Scope: one raw capture of I, VA, VB, VIN (ISCOPE, firmware 0.8.1)
        cmbScopeDt = new ComboBox { DropDownStyle = ComboBoxStyle.DropDown };
        cmbScopeDt.Items.AddRange(new object[] { "Auto", "Fastest", "250 µs", "500 µs", "1000 µs" });
        cmbScopeDt.Text = _settings.ScopeSpacing;
        cmbScopeDt.TextChanged += (_, _) =>
        {
            if (!ScopePage.TryParseSpacing(cmbScopeDt.Text, out _)) return;
            _settings.ScopeSpacing = cmbScopeDt.Text.Trim();
            _settings.Save();
        };
        var dtLabel = new Label { Text = "Sample spacing", ForeColor = CGrey, Height = 18, TextAlign = ContentAlignment.BottomLeft };
        _tip.SetToolTip(cmbScopeDt, "Time between samples (ISCOPE [us]):\n" +
            "Auto: 250 samples over two output periods (50 Hz: 160 µs).\n" +
            "Fastest: back to back, about 225 µs per set (DT in the header shows what was achieved).\n" +
            "Or type a number of µs, 0..1000. A capture lasts at most 250 ms.\n" +
            "Above roughly 200 Hz output the samples land at random points of the waveform.");
        btnScopeCapture = RibbonButton("Capture", '\uE722');
        btnScopeCapture.Click += async (_, _) => await ScopeCaptureAsync();
        _tip.SetToolTip(btnScopeCapture, "Take one capture: the board reads I, VA, VB and VIN 250 times and sends them (ISCOPE).\n" +
            "The board's loop pauses for up to 250 ms meanwhile; it still checks ILIM and VMAX on every sample.");
        btnScopeRepeat = RibbonButton("Repeat", '\uE8EE');
        btnScopeRepeat.Click += async (_, _) =>
        {
            _scope.Repeat = !_scope.Repeat;
            ShowRepeat();
            if (_scope.Repeat && !_scope.Capturing) await ScopeCaptureAsync();
        };
        _tip.SetToolTip(btnScopeRepeat, "When on (green), a new capture starts 0.5 s after each one ends, like a scope's\n" +
            "run mode. Stops on an error or when the link drops. Click again to stop.");
        AttachDisabledTips(RibbonBar.AddGroup(scopePage, "Capture", RibbonBar.Stack(110, dtLabel, cmbScopeDt), btnScopeCapture, btnScopeRepeat));
        ShowRepeat();

        btnScopeSave = RibbonButton("Save CSV", '\uE74E');
        btnScopeSave.Click += (_, _) => _scope.SaveCsv(this);
        _tip.SetToolTip(btnScopeSave, "Save the capture shown to a CSV on this PC (t_us,i_a,va_v,vb_v,vin_v,\n" +
            "with the SCOPE:BEGIN line as a # comment at the top).");
        btnScopeOpen = RibbonButton("Open CSV", '\uE8E5');
        btnScopeOpen.Click += (_, _) => _scope.OpenCsv(this);
        _tip.SetToolTip(btnScopeOpen, "Show a scope capture saved earlier.");
        btnScopeFolder = RibbonButton("Open folder", '\uE838');
        btnScopeFolder.Click += (_, _) => _scope.OpenFolder();
        _tip.SetToolTip(btnScopeFolder, "Open the folder of saved scope captures in Explorer.");
        AttachDisabledTips(RibbonBar.AddGroup(scopePage, "On this PC", btnScopeSave, btnScopeOpen, btnScopeFolder));

        btnScopeReset = RibbonButton("Whole capture", '\uE740');
        btnScopeReset.Click += (_, _) => _scope.ResetZoom();
        _tip.SetToolTip(btnScopeReset, "Zoom the graphs out to the whole capture (same as double-clicking a graph).");
        AttachDisabledTips(RibbonBar.AddGroup(scopePage, "Graph", btnScopeReset));
    }

    void ShowRepeat()
    {
        bool on = _scope?.Repeat == true;
        RibbonBar.Style(btnScopeRepeat, "Repeat", '\uE8EE', on ? null : CGrey);
        btnScopeRepeat.BackColor = on ? Color.FromArgb(232, 245, 240) : Color.White;
    }

    async Task ScopeCaptureAsync()
    {
        if (!ScopePage.TryParseSpacing(cmbScopeDt.Text, out int? us))
        {
            _scope.Repeat = false;
            ShowRepeat();
            stStatus.Text = "Sample spacing: Auto, Fastest or a number of µs from 0 to 1000.";
            stStatus.ForeColor = CRed;
            return;
        }
        await _scope.CaptureAsync(us);
    }

    static Panel Card(string caption, int height)
    {
        var p = new Panel { Width = 342, Height = height, BackColor = Color.White, Margin = new Padding(0, 0, 0, 10) };
        p.Paint += (s, e) => { using var pen = new Pen(CLine); e.Graphics.DrawRectangle(pen, 0, 0, p.Width - 1, p.Height - 1); };
        p.Controls.Add(new Label
        {
            Text = caption.ToUpperInvariant(), ForeColor = CGrey, AutoSize = true,
            Font = new Font("Segoe UI Semibold", 8.5f), Location = new Point(10, 8),
        });
        return p;
    }

    Control BuildStateCard()
    {
        var p = Card("Output", 296);
        lblState = new Label
        {
            Location = new Point(12, 32), Size = new Size(318, 54), TextAlign = ContentAlignment.MiddleCenter,
            Font = new Font("Segoe UI", 20f, FontStyle.Bold), ForeColor = Color.White, BackColor = CGrey,
        };
        lblStateSub = new Label
        {
            Location = new Point(12, 90), Size = new Size(318, 20), TextAlign = ContentAlignment.MiddleCenter, ForeColor = CGrey,
        };
        p.Controls.Add(lblState);
        p.Controls.Add(lblStateSub);
        _tip.SetToolTip(lblState, "Output state from the board's telemetry: OFF, OUTPUT ON, FAULT,\n" +
            "NO DATA (no telemetry for 2 s) or NOT CONNECTED.");
        _tip.SetToolTip(lblStateSub, "Mode, frequency and input voltage, or the fault / waiting reason.");

        // Only what is needed at a glance; the settings fields show the rest.
        string[,] tiles =
        {
            { "VIN", "VIN", "DC input voltage, 100 ms average." },
            { "IRMS", "I RMS", "RMS load current over the 100 ms window (sampled at 4 kHz)." },
            { "IPK", "I peak", "Peak load current over the 100 ms window." },
            { "F", "Frequency", "Output frequency (SQ) or sine fundamental (SPWM)." },
            { "D", "Duty", "SQ: the T on share of the period. SPWM: modulation index M (actual)." },
            { "MODE", "Mode", "Waveform mode: SQ = asymmetric AC square wave, SPWM = sine PWM." },
        };
        for (int i = 0; i < tiles.GetLength(0); i++)
        {
            int col = i % 2, row = i / 2;
            int x = 12 + col * 162, y = 120 + row * 56;
            var tile = new Panel { Location = new Point(x, y), Size = new Size(156, 50), BackColor = CBack };
            var name = new Label
            {
                Text = tiles[i, 1], ForeColor = CGrey, AutoSize = true, Location = new Point(8, 4),
                Font = new Font("Segoe UI", 8.5f),
            };
            var v = new Label
            {
                Text = "--", ForeColor = CInk, Font = new Font("Segoe UI Semibold", 14f), AutoSize = false,
                Location = new Point(6, 20), Size = new Size(146, 28), TextAlign = ContentAlignment.MiddleLeft,
            };
            tile.Controls.Add(name);
            tile.Controls.Add(v);
            foreach (var c in new Control[] { tile, name, v }) _tip.SetToolTip(c, tiles[i, 2]);
            _read[tiles[i, 0]] = v;
            if (tiles[i, 0] == "D") lblModeTile = name;
            p.Controls.Add(tile);
        }
        return p;
    }

    Control BuildControlCard()
    {
        var p = Card("Control", 100);
        btnStart = BigButton("START", CTeal, new Point(10, 30));
        btnStop = BigButton("STOP", CRed, new Point(116, 30));
        btnClear = BigButton("CLEAR", CAmber, new Point(222, 30));
        btnStart.Click += async (_, _) => await StartAsync();
        btnStop.Click += async (_, _) => await SendAsync("OFF");
        btnClear.Click += async (_, _) => await SendAsync("CLR");
        _tip.SetToolTip(btnStart, "Start the output (ON). Asks for confirmation first.\n" +
            "Disabled while the output is on, a fault is active or no telemetry has arrived.");
        _tip.SetToolTip(btnStop, "Stop the output (OFF): both low sides on for 50 us, then all gates off.\nShortcut: Esc.");
        _tip.SetToolTip(btnClear, "Clear a fault (CLR) so the output can be started again.");

        p.Controls.AddRange(new Control[] { btnStart, btnStop, btnClear });
        AttachDisabledTips(p);
        return p;
    }

    static Button BigButton(string text, Color c, Point loc)
    {
        var b = new Button
        {
            Text = text, Location = loc, Size = new Size(98, 56), FlatStyle = FlatStyle.Flat,
            BackColor = c, ForeColor = Color.White, Font = new Font("Segoe UI", 12f, FontStyle.Bold),
        };
        b.FlatAppearance.BorderSize = 0;
        // A flat coloured button looks the same when disabled; grey it out instead.
        b.EnabledChanged += (_, _) =>
        {
            b.BackColor = b.Enabled ? c : Color.FromArgb(0xD5, 0xDA, 0xE0);
            b.ForeColor = b.Enabled ? Color.White : Color.FromArgb(0x9A, 0xA4, 0xAF);
        };
        return b;
    }

    Control BuildSettingsCard()
    {
        var p = Card("Settings", 318);
        p.Controls.Add(new Label { Text = "Mode", Location = new Point(12, 35), AutoSize = true });
        cmbMode = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Location = new Point(118, 31), Width = 104 };
        cmbMode.Items.AddRange(new object[] { "SQ", "SPWM" });
        var btnMode = SetButton(new Point(264, 30));
        btnMode.Click += async (_, _) =>
        {
            if (cmbMode.SelectedItem is string m) await SendAsync("MODE " + m);
        };
        const string modeTip = "Waveform mode: SQ (asymmetric AC square wave) or SPWM (sine PWM).\n" +
            "Can only be changed while the output is OFF. Set sends MODE.";
        _tip.SetToolTip(cmbMode, modeTip);
        _tip.SetToolTip(btnMode, modeTip);
        p.Controls.AddRange(new Control[] { cmbMode, btnMode });

        pnlSq = new Panel { Location = new Point(0, 68), Size = new Size(340, 136) };
        rowSqF = AddRow(pnlSq, 0, "Frequency", "Hz", "F", 5, 100000, 3, 100m, "SQ output frequency, 5-100000 Hz. Keeps the duty; T on and T off follow. Sends F.");
        rowTon = AddRow(pnlSq, 1, "T on (+V)", "µs", "TON", 1, 200000, 2, 1m, "SQ time at +VIN, in us. Keeps T off; the frequency follows.\nMust stay above 1 us and 2 x dead time. Sends TON.");
        rowToff = AddRow(pnlSq, 2, "T off (−V)", "µs", "TOFF", 1, 200000, 2, 1m, "SQ time at -VIN, in us. Keeps T on; the frequency follows.\nMust stay above 1 us and 2 x dead time. Sends TOFF.");
        rowDuty = AddRow(pnlSq, 3, "Duty", "%", "DUTY", 1, 99, 1, 1m, "SQ T on share of the period, 1-99 %. Keeps the frequency. Sends DUTY.");

        pnlSpwm = new Panel { Location = new Point(0, 68), Size = new Size(340, 136), Visible = false };
        rowSpF = AddRow(pnlSpwm, 0, "Fundamental", "Hz", "F", 0.1m, 1000, 2, 1m, "SPWM sine frequency, 0.1-1000 Hz and at most FC / 10. Sends F.");
        rowM = AddRow(pnlSpwm, 1, "Mod. index M", "", "M", 0, 0.95m, 3, 0.01m, "SPWM modulation index, 0-0.95: the load sees +-M x VIN.\nM ramps to this target at RAMP per second. Sends M.");
        rowFc = AddRow(pnlSpwm, 2, "Carrier FC", "Hz", "FC", 2000, 50000, 0, 1000m, "SPWM carrier frequency, 2000-50000 Hz (load ripple at 2 x FC).\nRestarts the bridge if it is running. Sends FC.");
        rowRamp = AddRow(pnlSpwm, 3, "Ramp", "1/s", "RAMP", 0.01m, 100, 2, 0.1m, "How fast M moves toward its target, per second (up to 100). Sends RAMP.");

        var common = new Panel { Location = new Point(0, 210), Size = new Size(340, 104) };
        rowDt = AddRow(common, 0, "Dead time", "ns", "DT", 50, 5000, 0, 10m, "Dead time on both edges of each leg, 50-5000 ns.\nRestarts the bridge if it is running. Sends DT.");
        rowIlim = AddRow(common, 1, "I limit", "A", "ILIM", 0.11m, 3.49m, 2, 0.1m, "Software overcurrent trip, above 0.1 and below 3.5 A (two 4 kHz samples in a row above it);\nthe current sensor saturates near 3.6 A.\nNot a hardware protection. Not in the telemetry: shows the last value sent from this PC. Sends ILIM.");
        rowVmax = AddRow(common, 2, "VIN max", "V", "VMAX", 1.1m, 16.9m, 1, 0.5m, "Software VIN overvoltage trip, 1-17 V; START is refused above it.\nNot in the telemetry: shows the last value sent from this PC. Sends VMAX.");
        rowIlim.Value = Math.Clamp(_settings.Ilim, rowIlim.Num.Minimum, rowIlim.Num.Maximum);
        rowVmax.Value = Math.Clamp(_settings.Vmax, rowVmax.Num.Minimum, rowVmax.Num.Maximum);
        rowIlim.Dirty = rowVmax.Dirty = false;
        _settings.Ilim = rowIlim.Value;   // a value from an older GUI may be above today's limit
        _settings.Vmax = rowVmax.Value;

        p.Controls.AddRange(new Control[] { pnlSq, pnlSpwm, common });
        foreach (var c in new Control[] { p, pnlSq, pnlSpwm, common }) AttachDisabledTips(c);
        return p;
    }

    Button SetButton(Point loc) => new() { Text = "Set", Location = loc, Size = new Size(64, 27) };

    SettingRow AddRow(Panel parent, int index, string label, string unit, string cmd,
                      decimal min, decimal max, int decimals, decimal inc, string tip)
    {
        int y = index * 34;
        var lbl = new Label { Text = label, Location = new Point(12, y + 6), AutoSize = true };
        var num = new NumericUpDown
        {
            Location = new Point(118, y + 3), Width = 104, Minimum = min, Maximum = max,
            DecimalPlaces = decimals, Increment = inc, ThousandsSeparator = false, TextAlign = HorizontalAlignment.Right,
        };
        var u = new Label { Text = unit, Location = new Point(226, y + 6), AutoSize = true, ForeColor = CGrey };
        var btn = SetButton(new Point(264, y + 2));
        parent.Controls.AddRange(new Control[] { lbl, num, u, btn });
        string full = tip + "\nSet (or Enter in the field) sends it. Yellow = edited, not sent yet.";
        foreach (var c in new Control[] { lbl, num, u, btn }) _tip.SetToolTip(c, full);
        foreach (Control c in num.Controls) _tip.SetToolTip(c, full);   // the inner edit box and arrows
        // Select the whole value on focus, so typing replaces it.
        num.Enter += (_, _) => BeginInvoke(() => num.Select(0, num.Text.Length));
        var row = new SettingRow(cmd, num, btn);
        btn.Click += async (_, _) => await SendSettingAsync(row);
        num.KeyDown += async (_, e) =>
        {
            if (e.KeyCode != Keys.Enter) return;
            e.SuppressKeyPress = true;
            await SendSettingAsync(row);
        };
        _rows.Add(row);
        return row;
    }

    Control BuildConsole()
    {
        var p = new TableLayoutPanel { Dock = DockStyle.Fill, ColumnCount = 1, RowCount = 2, Margin = Padding.Empty };
        p.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
        p.RowStyles.Add(new RowStyle(SizeType.Absolute, 34));
        txtConsole = new TextBox
        {
            Dock = DockStyle.Fill, Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical,
            Font = new Font("Consolas", 9f), BackColor = Color.FromArgb(0x1B, 0x22, 0x2C), ForeColor = Color.FromArgb(0xD8, 0xDE, 0xE6),
            WordWrap = false,
        };
        var bar = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false, Margin = Padding.Empty, Padding = new Padding(0, 4, 0, 0) };
        txtCmd = new TextBox { Width = 260, PlaceholderText = "Command, e.g. F 1000 (Enter, ↑/↓ history)" };
        txtCmd.KeyDown += async (_, e) =>
        {
            if (e.KeyCode == Keys.Enter) { e.SuppressKeyPress = true; await SendConsoleAsync(); }
            else if (e.KeyCode == Keys.Up && _history.Count > 0)
            {
                _historyPos = Math.Max(0, _historyPos - 1); txtCmd.Text = _history[_historyPos];
                txtCmd.SelectionStart = txtCmd.Text.Length; e.Handled = true;
            }
            else if (e.KeyCode == Keys.Down && _history.Count > 0)
            {
                _historyPos = Math.Min(_history.Count, _historyPos + 1);
                txtCmd.Text = _historyPos < _history.Count ? _history[_historyPos] : "";
                txtCmd.SelectionStart = txtCmd.Text.Length; e.Handled = true;
            }
        };
        var btnSend = new Button { Text = "Send", AutoSize = true };
        btnSend.Click += async (_, _) => await SendConsoleAsync();
        _tip.SetToolTip(txtConsole, "Everything the board prints: replies (OK / ERR), events and command echoes\n" +
            "(\"> F 1000 (ble)\", \"(touch)\"; over USB this app echoes its own commands as \"(usb)\").\n" +
            "Lines with [*] / [!] come from this app.");
        _tip.SetToolTip(txtCmd, "Type any serial-console command and press Enter (Up / Down: history).\n" +
            "ON asks for confirmation. HELP lists every command.");
        _tip.SetToolTip(btnSend, "Send the typed command to the board.");
        bar.Controls.Add(txtCmd);
        bar.Controls.Add(btnSend);
        foreach (var q in new[] { "STAT", "VER", "HELP" })
        {
            var b = new Button { Text = q, AutoSize = true, Tag = "quick" };
            _tip.SetToolTip(b, q switch
            {
                "STAT" => "Print one telemetry line now (STAT).",
                "VER" => "Firmware version, build time, pin map, LCD and BLE status (VER).",
                _ => "List every command the firmware accepts (HELP).",
            });
            b.Click += async (_, _) => await SendAsync(q);
            bar.Controls.Add(b);
        }
        chkShowTel = new CheckBox { Text = "Show telemetry", AutoSize = true, Margin = new Padding(10, 6, 0, 0) };
        var btnClr = new Button { Text = "Clear", AutoSize = true };
        btnClr.Click += (_, _) => txtConsole.Clear();
        _tip.SetToolTip(chkShowTel, "Also show the telemetry lines (10 per second at TEL 100) in the console.");
        _tip.SetToolTip(btnClr, "Clear the console.");
        AttachDisabledTips(bar);
        bar.Controls.Add(chkShowTel);
        bar.Controls.Add(btnClr);
        p.Controls.Add(txtConsole, 0, 0);
        p.Controls.Add(bar, 0, 1);
        return p;
    }

    /// <summary>
    /// WinForms shows no tooltip on a disabled control, so the container shows
    /// it instead while the mouse is over a disabled child.
    /// </summary>
    void AttachDisabledTips(Control container)
    {
        Control? shown = null;
        container.MouseMove += (_, e) =>
        {
            var child = container.GetChildAtPoint(e.Location, GetChildAtPointSkip.Invisible);
            if (child is { Enabled: false } && _tip.GetToolTip(child) is { Length: > 0 } text)
            {
                if (child != shown) { _tip.Show(text, container, e.X + 12, e.Y + 20, 10000); shown = child; }
            }
            else if (shown != null) { _tip.Hide(container); shown = null; }
        };
        container.MouseLeave += (_, _) => { if (shown != null) { _tip.Hide(container); shown = null; } };
    }

    // ----------------------------------------------------------- link flow

    bool IsSerial => ReferenceEquals(_link, _serial);

    void OnLinkChoiceChanged()
    {
        if (_link.IsConnected) return;   // the combo is disabled while connected
        _link = cmbLink.SelectedIndex == 1 ? _serial : _ble;
        _settings.Link = _link.Kind;
        _settings.Save();
        FillDeviceList();
        UpdateEnabled();
        ShowState();
    }

    /// <summary>Device box for the chosen link: BLE boards from the last scan, or the COM ports now.</summary>
    void FillDeviceList()
    {
        cmbDevice.Items.Clear();
        if (IsSerial)
        {
            var ports = SerialLink.ListPorts();
            cmbDevice.Items.Add("(auto: ESP32-S3 USB port)");
            foreach (var p in ports) cmbDevice.Items.Add(p);
            int sel = ports.FindIndex(p => p.Port.Equals(_settings.SerialPort, StringComparison.OrdinalIgnoreCase));
            cmbDevice.SelectedIndex = sel >= 0 ? sel + 1 : 0;
            RibbonBar.Style(btnScan, "Refresh", '\uE72C');
            _tip.SetToolTip(cmbDevice, "COM port of the board. \"auto\" takes the first ESP32-S3 USB port (Espressif VID 303A)" +
                ";\nRefresh lists the ports again after plugging the board in.");
            _tip.SetToolTip(btnScan, "List the COM ports again (ESP32-S3 ports first).");
            _tip.SetToolTip(btnConnect, "Open the selected COM port (115200, DTR/RTS low so the board is not reset), or close it.\n" +
                "Disconnecting while the output is on asks whether to stop it first.");
        }
        else
        {
            cmbDevice.Items.Add("(auto: first \"" + DeviceName + "\")");
            foreach (var d in _scanned) cmbDevice.Items.Add(d);
            cmbDevice.SelectedIndex = _scanned.Count > 0 ? 1 : 0;
            RibbonBar.Style(btnScan, "Scan", '\uE721');
            _tip.SetToolTip(cmbDevice, "Board to connect to. \"auto\" connects to the first board named " + DeviceName +
                ";\nScan lists every DC-AC board in range with its address and signal strength.");
            _tip.SetToolTip(btnScan, "Search for DC-AC boards over BLE for 5 s and list them in the box on the left.");
            _tip.SetToolTip(btnConnect, "Connect to the selected board over BLE (Just Works pairing, no PIN), or disconnect.\n" +
                "Disconnecting while the output is on asks whether to stop it first.");
        }
    }

    async Task ScanAsync()
    {
        if (_busy || _link.IsConnected) return;
        if (IsSerial)
        {
            FillDeviceList();
            int n = cmbDevice.Items.Count - 1;
            stStatus.Text = n == 0 ? "No COM port found. Is the board plugged in over USB?" : $"Found {n} COM port(s).";
            stStatus.ForeColor = CInk;
            Log("[*] " + stStatus.Text);
            return;
        }
        _busy = true; UpdateEnabled();
        try
        {
            var list = await _ble.ScanAsync("DCAC", TimeSpan.FromSeconds(5));
            _scanned.Clear(); _scanned.AddRange(list);
            cmbDevice.Items.Clear();
            cmbDevice.Items.Add("(auto: first \"" + DeviceName + "\")");
            foreach (var d in list) cmbDevice.Items.Add(d);
            cmbDevice.SelectedIndex = list.Count > 0 ? 1 : 0;
            stStatus.Text = list.Count == 0 ? "No DC-AC board found. Is it powered and not connected to another app?"
                                            : $"Found {list.Count} board(s).";
            Log("[*] " + stStatus.Text);
        }
        catch (Exception ex) { ShowError("Scan failed", ex); }
        finally { _busy = false; UpdateEnabled(); }
    }

    /// <summary>The output may be running: telemetry says ON, or there is none (TEL OFF, stale).</summary>
    bool RunOnOrUnknown => _last is null || _last.Run || (DateTime.Now - _lastTel) > StaleAfter;

    string RunQuestion(string doing) => _last is { Run: true } && (DateTime.Now - _lastTel) <= StaleAfter
        ? $"The output is ON. Stop it before {doing}?"
        : $"No recent telemetry, so the output state is unknown. Send OFF before {doing}?";

    /// <summary>Sends OFF and waits up to 2 s for "OK OFF" or a RUN:0 line.</summary>
    async Task<bool> SendOffConfirmedAsync()
    {
        var tcs = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        _offWait = tcs;
        try
        {
            if (IsSerial) OnLine("> OFF (usb)");
            await _link.SendAsync("OFF");
            return await Task.WhenAny(tcs.Task, Task.Delay(2000)) == tcs.Task;
        }
        catch (Exception ex) { Log("[!] OFF: " + ex.Message); return false; }
        finally { if (_offWait == tcs) _offWait = null; }
    }

    void ShowAuto()
    {
        bool on = _settings.AutoReconnect;
        RibbonBar.Style(btnAuto, "Auto reconnect", '\uE8EE', on ? null : CGrey);
        btnAuto.BackColor = on ? Color.FromArgb(232, 245, 240) : Color.White;
    }

    async Task ConnectToggleAsync()
    {
        if (_retry != null)
        {
            // "Stop retry": give up reconnecting (an attempt in flight still finishes).
            _retry.Cancel();
            Log("[*] Reconnect stopped.");
            return;
        }
        if (_busy) return;
        if (_link.IsConnected)
        {
            if (RunOnOrUnknown && !_closing)
            {
                var r = MessageBox.Show(this, RunQuestion("disconnecting"),
                    "Disconnect", MessageBoxButtons.YesNoCancel, MessageBoxIcon.Warning);
                if (r == DialogResult.Cancel) return;
                if (r == DialogResult.Yes && !await SendOffConfirmedAsync() &&
                    MessageBox.Show(this, "The board did not confirm OFF within 2 s. Disconnect anyway?", "Disconnect",
                        MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
                    return;
            }
            _userDropped = true;
            _link.Disconnect();
            return;
        }
        _busy = true; UpdateEnabled();
        lblLink.Text = "Connecting...";
        try { await ConnectCoreAsync(retry: false); }
        catch (Exception ex)
        {
            lblLink.Text = "Disconnected";
            ShowError("Connect failed", ex);
        }
        finally { _busy = false; UpdateEnabled(); }
    }

    /// <summary>
    /// Opens the chosen link. A retry goes back to the same COM port or BLE
    /// address as the link that was lost, whatever the device box shows.
    /// </summary>
    async Task ConnectCoreAsync(bool retry)
    {
        if (IsSerial)
        {
            string port = retry && _serialPortUsed is { } last ? last
                : cmbDevice.SelectedItem is SerialPortInfo p ? p.Port
                : SerialLink.ListPorts().FirstOrDefault(x => x.IsEsp32)?.Port
                  ?? throw new InvalidOperationException(
                      "No ESP32-S3 USB port found. Plug the board in, press Refresh, or pick the COM port.");
            if (retry && !SerialLink.ListPorts().Any(x => x.Port.Equals(port, StringComparison.OrdinalIgnoreCase)))
                throw new InvalidOperationException($"{port} is not there (USB unplugged?).");
            await _serial.ConnectAsync(port);
            _serialPortUsed = port;
            _settings.SerialPort = port;
            _settings.Save();
        }
        else
        {
            if (retry && _bleAddr is ulong a) await _ble.ConnectAsync(a);
            else if (cmbDevice.SelectedItem is BleDeviceInfo d) await _ble.ConnectAsync(d.Address);
            else await _ble.ConnectByNameAsync(DeviceName, TimeSpan.FromSeconds(30));
            _bleAddr = _ble.Address ?? _bleAddr;
        }
    }

    /// <summary>After a link drops by itself: try again every 3 s until it is back, or Stop retry.</summary>
    async Task RetryLoopAsync()
    {
        var cts = new CancellationTokenSource();
        _retry = cts;
        UpdateEnabled();
        Log("[*] Link lost; reconnecting every 3 s (Stop retry on the ribbon gives up).");
        int n = 0;
        try
        {
            // _link.IsConnected too: the Connected event is posted and can arrive after the attempt returns
            while (!cts.IsCancellationRequested && !_closing && !_linkUp && !_link.IsConnected)
            {
                await Task.Delay(n == 0 ? 1000 : 3000, cts.Token);
                if (_linkUp || _link.IsConnected) break;
                n++;
                lblLink.Text = $"Link lost - reconnecting ({n})...";
                _busy = true;
                UpdateEnabled();
                try { await ConnectCoreAsync(retry: true); }
                catch (Exception ex)
                {
                    stStatus.Text = $"Reconnect {n}: {ex.Message}";
                    stStatus.ForeColor = CInk;
                }
                finally { _busy = false; }
                if (!_closing) UpdateEnabled();
            }
        }
        catch (OperationCanceledException) { }
        finally
        {
            if (_retry == cts) _retry = null;
            cts.Dispose();
            if (!_closing)
            {
                if (!_linkUp && !_link.IsConnected) lblLink.Text = "Disconnected";
                else Log($"[*] Reconnected after {n} attempt(s).");
                UpdateEnabled();
            }
        }
    }

    void OnConnectionChanged(bool up)
    {
        bool lost = _linkUp && !up && !_userDropped;
        _linkUp = up;
        if (up)
        {
            _userDropped = false;
            if (IsSerial) _serialPortUsed = _link.DeviceName ?? _serialPortUsed;
            else _bleAddr = _ble.Address ?? _bleAddr;
        }
        lblLink.Text = up ? $"Connected ({_link.Kind}): {_link.DeviceName}" : "Disconnected";
        // Charts stop scrolling while disconnected, so the last data stays in view.
        DateTime? frozen = up ? null : _lastTel != DateTime.MinValue ? _lastTel : DateTime.Now;
        chartV.FrozenAt = chartI.FrozenAt = frozen;
        chartV.Invalidate(); chartI.Invalidate();
        _sd.OnConnectionChanged(up);
        _scope.OnConnectionChanged(up);
        if (up)
        {
            foreach (var r in _rows) if (r != rowIlim && r != rowVmax) r.Dirty = false;
            _lastTel = DateTime.MinValue;
            _ = SendAsync("VER", quiet: true);
            _ = SendAsync("STAT", quiet: true);
        }
        else
        {
            _last = null;
            _recShown = null;
            RibbonBar.Style(btnSdRec, "SD REC", '\uE7C8', CRed);
            _csv?.Event($"{_link.Kind} DISCONNECTED");
        }
        UpdateEnabled();
        ShowState();
        if (lost && _settings.AutoReconnect && !_closing && _retry == null) _ = RetryLoopAsync();
    }

    async Task SendAsync(string cmd, bool quiet = false)
    {
        if (!_link.IsConnected) { stStatus.Text = "Not connected."; return; }
        // The firmware echoes BLE and touch commands ("> F 1000 (ble)") but not
        // serial ones, so over USB the echo (console and CSV event) comes from here.
        if (IsSerial && !quiet) OnLine($"> {cmd.Trim()} (usb)");
        try { await _link.SendAsync(cmd); }
        catch (Exception ex)
        {
            if (!quiet) ShowError("Send failed", ex);
            else Log("[!] send " + cmd + ": " + ex.Message);
        }
    }

    async Task SendSettingAsync(SettingRow row)
    {
        string v = row.Value.ToString("0.#####", CultureInfo.InvariantCulture);
        row.Dirty = false;
        if (row == rowIlim) _pendingIlim = row.Value;
        if (row == rowVmax) _pendingVmax = row.Value;
        await SendAsync($"{row.Command} {v}");
    }

    async Task SendConsoleAsync()
    {
        string cmd = txtCmd.Text.Trim();
        if (cmd.Length == 0) return;
        string first = cmd.Split(' ', '\t')[0];
        if ((first.Equals("ON", StringComparison.OrdinalIgnoreCase) || first.Equals("START", StringComparison.OrdinalIgnoreCase))
            && !ConfirmStart()) return;
        if (_history.Count == 0 || _history[^1] != cmd) _history.Add(cmd);
        _historyPos = _history.Count;
        txtCmd.Clear();
        await SendAsync(cmd);
    }

    async Task StartAsync()
    {
        if (ConfirmStart()) await SendAsync("ON");
    }

    bool ConfirmStart()
    {
        string what = _last is null ? "(no telemetry yet)"
            : _last.IsSquare
                ? $"Mode SQ, F {_last.F:0.###} Hz, T on {_last.Ton:0.##} µs, T off {_last.Toff:0.##} µs, duty {_last.Duty:0.#} %"
                : $"Mode SPWM, F {_last.F:0.###} Hz, M {_last.MTarget:0.###}, FC {_last.Fc:0} Hz";
        string vin = _last is null ? "" : $"\r\nVIN {_last.Vin:0.00} V, DT {_last.Dt:0} ns, I limit {_settings.Ilim} A (last accepted)";
        return MessageBox.Show(this, $"Start the H-bridge output?\r\n\r\n{what}{vin}",
            "Confirm START", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) == DialogResult.Yes;
    }

    // ----------------------------------------------------------- incoming

    void OnLine(string line)
    {
        if (_closing) return;
        if (line.StartsWith("RUN:", StringComparison.Ordinal) && Telemetry.TryParse(line, out var t))
        {
            if (!t.Run) _offWait?.TrySetResult(true);
            if (chkShowTel.Checked) Log(line);
            OnTelemetry(t);
            return;
        }
        if (_sd.HandleLine(line) || _scope.HandleLine(line)) return;
        Log(line);
        if (line.StartsWith("OK OFF", StringComparison.Ordinal)) _offWait?.TrySetResult(true);
        else if (line.StartsWith("OK ILIM", StringComparison.Ordinal) && _pendingIlim is decimal il)
        { _settings.Ilim = il; _settings.Save(); _pendingIlim = null; }
        else if (line.StartsWith("OK VMAX", StringComparison.Ordinal) && _pendingVmax is decimal vm)
        { _settings.Vmax = vm; _settings.Save(); _pendingVmax = null; }
        else if (line.StartsWith("ERR ILIM", StringComparison.Ordinal)) { _pendingIlim = null; rowIlim.Dirty = true; }
        else if (line.StartsWith("ERR VMAX", StringComparison.Ordinal)) { _pendingVmax = null; rowVmax.Dirty = true; }
        if (line.StartsWith("VER:", StringComparison.Ordinal))
        {
            _fwVersion = line.Split(' ')[0][4..];
            Text = $"DC-AC H-Bridge — {_link.Kind} — FW {_fwVersion}";
        }
        if (line.StartsWith("ERR", StringComparison.Ordinal))
        {
            stStatus.Text = "Board: " + line;
            stStatus.ForeColor = CRed;
        }
        else if (line.StartsWith("OK", StringComparison.Ordinal))
        {
            stStatus.Text = "Board: " + line;
            stStatus.ForeColor = CInk;
        }
        if (line.StartsWith("FAULT:", StringComparison.Ordinal))
        {
            stStatus.Text = "Board: " + line;
            stStatus.ForeColor = CRed;
        }
        // file transfer and scope commands: not CSV events
        if (line.StartsWith("> SD ", StringComparison.Ordinal) || line.StartsWith("> ISCOPE", StringComparison.Ordinal)) return;
        if (line.StartsWith("> ", StringComparison.Ordinal) || line.StartsWith("ERR", StringComparison.Ordinal)
            || line.StartsWith("FAULT:", StringComparison.Ordinal) || line.StartsWith("OK ON", StringComparison.Ordinal))
            _csv?.Event(line);
    }

    void OnTelemetry(Telemetry t)
    {
        _last = t;
        _lastTel = t.Time;
        chartV.Add(sVin, t.Time, t.Vin);
        chartI.Add(sIrms, t.Time, t.Irms);
        chartI.Add(sIpk, t.Time, t.Ipk);
        chartV.AddRun(t.Time, t.Run);
        chartI.AddRun(t.Time, t.Run);
        _csv?.Write(t);
        if (_csv?.Error is { } csvError)
        {
            ShowError("PC CSV log stopped", new IOException(csvError));
            ToggleCsv();
        }
        if (_csv != null) stCsv.Text = $"PC CSV: {Path.GetFileName(_csv.FilePath)} ({_csv.Rows} rows)";

        var c = CultureInfo.InvariantCulture;
        _read["MODE"].Text = t.Mode;
        _read["F"].Text = FormatHz(t.F);
        lblModeTile.Text = t.IsSquare ? "Duty" : "M (actual)";
        _read["D"].Text = t.IsSquare ? $"{t.Duty:0.0} %" : t.MActual.ToString("0.000", c);
        _read["VIN"].Text = $"{t.Vin:0.00} V";
        _read["IRMS"].Text = $"{t.Irms:0.000} A";
        _read["IPK"].Text = $"{t.Ipk:0.000} A";
        if (_recShown != t.Rec)
        {
            _recShown = t.Rec;
            RibbonBar.Style(btnSdRec, t.Rec ? "Stop SD REC" : "SD REC", t.Rec ? '\uE71A' : '\uE7C8', CRed);
            btnSdRec.BackColor = t.Rec ? Color.FromArgb(0xFB, 0xE3, 0xE1) : Color.White;
        }

        // Fields follow the board until edited.
        if (!cmbMode.DroppedDown && !cmbMode.Focused) cmbMode.SelectedItem = t.Mode;
        pnlSq.Visible = t.IsSquare;
        pnlSpwm.Visible = !t.IsSquare;
        if (t.IsSquare)
        {
            rowSqF.Follow(t.F); rowTon.Follow(t.Ton); rowToff.Follow(t.Toff); rowDuty.Follow(t.Duty);
        }
        else
        {
            rowSpF.Follow(t.F); rowM.Follow(t.MTarget); rowFc.Follow(t.Fc);
        }
        rowDt.Follow(t.Dt);
        ShowState();
        UpdateEnabled();
    }

    static string FormatHz(double hz) =>
        hz >= 1000 ? $"{hz / 1000:0.###} kHz" : $"{hz:0.###} Hz";

    void ShowState()
    {
        bool up = _link.IsConnected;
        bool stale = up && (DateTime.Now - _lastTel) > StaleAfter;
        if (!up)
        {
            SetState("NOT CONNECTED", CGrey, "Scan / Connect to the board");
        }
        else if (_last is null || stale)
        {
            SetState("NO DATA", CAmber, _last is null ? "Waiting for telemetry (TEL 100 if it was turned off)"
                                                      : $"No telemetry for {(DateTime.Now - _lastTel).TotalSeconds:0} s");
        }
        else if (_last.HasFault)
        {
            SetState("FAULT", CRed, _last.Fault + " — press CLEAR");
        }
        else if (_last.Run)
        {
            SetState("OUTPUT ON", CTeal, $"{_last.Mode}  {FormatHz(_last.F)}  VIN {_last.Vin:0.00} V");
        }
        else
        {
            SetState("OFF", CGrey, $"{_last.Mode}  {FormatHz(_last.F)}  VIN {_last.Vin:0.00} V");
        }
    }

    void SetState(string text, Color back, string sub)
    {
        if (lblState.Text != text) lblState.Text = text;
        lblState.BackColor = back;
        lblStateSub.Text = sub;
    }

    void UpdateEnabled()
    {
        bool up = _link.IsConnected;
        bool retrying = _retry != null;
        btnScan.Enabled = !_busy && !up && !retrying;
        cmbDevice.Enabled = !_busy && !up && !retrying;
        cmbLink.Enabled = !_busy && !up && !retrying;
        btnConnect.Enabled = !_busy || retrying;
        string connText = retrying && !up ? "Stop retry" : up ? "Disconnect" : "Connect";
        if (btnConnect.Text != connText)
            RibbonBar.Style(btnConnect, connText, connText == "Connect" ? '\uE703' : '\uE711',
                            connText == "Connect" ? null : CRed);
        bool fault = _last?.HasFault == true;
        bool stale = (DateTime.Now - _lastTel) > StaleAfter;
        btnStart.Enabled = up && _last != null && _last.Run == false && !fault && !stale;
        btnStop.Enabled = up;
        btnClear.Enabled = up && fault;
        btnSdRec.Enabled = up && _last != null;
        foreach (var r in _rows) r.Button.Enabled = up;
        cmbMode.Enabled = up && _last?.Run == false;
        txtCmd.Enabled = up;

        bool sdIdle = up && !_sd.Transferring && !_sd.Listing;
        btnSdRefresh.Enabled = sdIdle;
        btnSdDownload.Enabled = sdIdle && _sd.SelectedFile != null;
        btnSdDelete.Enabled = sdIdle && _sd.SelectedFile != null && !_sd.SelectedIsRecording;
        btnSdCancel.Enabled = _sd.Transferring;
        btnSdReset.Enabled = _sd.HasPlot;
        btnScopeCapture.Enabled = up && !_scope.Capturing;
        btnScopeRepeat.Enabled = up || _scope.Repeat;
        btnScopeSave.Enabled = _scope.HasData;
        btnScopeReset.Enabled = _scope.HasData;
        _tip.SetToolTip(btnSdChoose, "Choose where SD files are saved (now: " + _sd.LocalFolder + ").");
    }

    void OnTick()
    {
        if (_closing) return;
        chartV.Invalidate();
        chartI.Invalidate();
        if (_link.IsConnected) { ShowState(); UpdateEnabled(); }
    }

    // ---------------------------------------------------------------- CSV

    void ToggleCsv()
    {
        if (_csv != null)
        {
            string path = _csv.FilePath; long rows = _csv.Rows;
            _csv.Dispose();
            _csv = null;
            RibbonBar.Style(btnCsv, "PC CSV", '\uE74E');
            stCsv.Text = "PC CSV: off";
            Log($"[*] CSV closed: {path} ({rows} rows)");
            return;
        }
        string folder = _settings.CsvFolder is { } f && Directory.Exists(f)
            ? f : Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        using var dlg = new SaveFileDialog
        {
            Filter = "CSV (*.csv)|*.csv", InitialDirectory = folder,
            FileName = $"dcac_{DateTime.Now:yyyyMMdd_HHmmss}.csv", Title = "Log telemetry to CSV",
        };
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        try
        {
            _csv = new CsvLogger(dlg.FileName);
            _csv.Event($"PC LOG START FW {_fwVersion ?? "?"}");
            _settings.CsvFolder = Path.GetDirectoryName(dlg.FileName);
            _settings.Save();
            RibbonBar.Style(btnCsv, "Stop PC CSV", '\uE71A', CRed);
            btnCsv.BackColor = Color.FromArgb(0xFB, 0xE3, 0xE1);
            stCsv.Text = $"PC CSV: {Path.GetFileName(dlg.FileName)}";
            Log("[*] CSV logging to " + dlg.FileName);
        }
        catch (Exception ex) { ShowError("Cannot open CSV file", ex); }
    }

    // --------------------------------------------------------------- misc

    void Log(string line)
    {
        if (txtConsole.TextLength > 200_000)
            txtConsole.Text = txtConsole.Text[^100_000..];
        txtConsole.AppendText($"{DateTime.Now:HH:mm:ss.fff}  {line}\r\n");
    }

    void ShowError(string title, Exception ex)
    {
        stStatus.Text = $"{title}: {ex.Message}";
        stStatus.ForeColor = CRed;
        Log($"[!] {title}: {ex.Message}");
    }

    protected override bool ProcessCmdKey(ref Message msg, Keys keyData)
    {
        // Esc = STOP from anywhere in the window.
        if (keyData == Keys.Escape && _link.IsConnected)
        {
            _ = SendAsync("OFF");
            return true;
        }
        return base.ProcessCmdKey(ref msg, keyData);
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        if (!_forceClose && _link.IsConnected && RunOnOrUnknown)
        {
            var r = MessageBox.Show(this, RunQuestion("closing"), "Close",
                MessageBoxButtons.YesNoCancel, MessageBoxIcon.Warning);
            if (r == DialogResult.Cancel) { e.Cancel = true; CancelInstall(); return; }
            if (r == DialogResult.Yes)
            {
                // Send OFF without blocking the UI thread, then close for real.
                e.Cancel = true;
                _ = StopThenCloseAsync();
                return;
            }
        }
        _closing = true;
        _retry?.Cancel();
        _tick.Stop();
        _csv?.Dispose();
        _ble.Dispose();
        _serial.Dispose();
        base.OnFormClosing(e);
    }

    bool _forceClose;

    async Task StopThenCloseAsync()
    {
        if (!await SendOffConfirmedAsync() &&
            MessageBox.Show(this, "The board did not confirm OFF within 2 s. Close anyway?", "Close",
                MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
        {
            CancelInstall();
            return;
        }
        _forceClose = true;
        Close();
    }

    protected override void OnFormClosed(FormClosedEventArgs e)
    {
        base.OnFormClosed(e);
        if (_installerPath is not { } msi) return;
        // The MSI replaces this copy; Restart Manager waits for this process to finish exiting.
        try { Process.Start(new ProcessStartInfo("msiexec.exe", $"/i \"{msi}\"") { UseShellExecute = true }); }
        catch (Exception ex)
        {
            MessageBox.Show($"Could not start the installer:\n{msi}\n\n{ex.Message}", "DC-AC GUI update",
                MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    // ------------------------------------------------------------- updates

    string? _installerPath;   // a downloaded update, started once the window has closed
    bool _updateBusy;

    void CancelInstall()
    {
        if (_installerPath == null) return;
        Log($"[*] Update not installed; the installer stays in {_installerPath}.");
        _installerPath = null;
    }

    /// <summary>
    /// Looks for a newer GUI on GitHub. At start it says nothing when there is none, when the
    /// PC is offline, or when that version was skipped; from the ribbon it always answers.
    /// </summary>
    async Task CheckForUpdateAsync(bool manual)
    {
        if (_updateBusy || _closing) return;
        _updateBusy = true;
        try
        {
            UpdateInfo? u;
            try { u = await UpdateChecker.FindNewerAsync(); }
            catch (Exception ex) when (ex is HttpRequestException or TaskCanceledException or InvalidOperationException
                                          or JsonException or KeyNotFoundException)
            {
                Log("[*] Update check failed: " + ex.Message);
                if (manual && !IsDisposed)
                    MessageBox.Show(this, "Could not check for updates: " + ex.Message, "Updates",
                        MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            if (IsDisposed || _closing) return;
            string have = UpdateChecker.Show(UpdateChecker.Current);
            if (u == null)
            {
                if (manual)
                    MessageBox.Show(this, $"DC-AC GUI {have} is the latest version.", "Updates",
                        MessageBoxButtons.OK, MessageBoxIcon.Information);
                return;
            }
            string ver = UpdateChecker.Show(u.Version);
            Log($"[*] DC-AC GUI {ver} is available (this is {have}).");
            if (!manual && _settings.SkippedUpdate == ver) return;
            if (AskUpdate(u, manual)) await DownloadAndInstallAsync(u);
        }
        finally { _updateBusy = false; }
    }

    bool AskUpdate(UpdateInfo u, bool manual)
    {
        string ver = UpdateChecker.Show(u.Version);
        var update = new TaskDialogButton("Update now");
        var later = new TaskDialogButton("Later");
        string notes = u.Notes.Length > 1500 ? u.Notes[..1500] + " ..." : u.Notes;
        var page = new TaskDialogPage
        {
            Caption = "DC-AC GUI update",
            Heading = $"DC-AC GUI {ver} is available",
            Text = $"You have {UpdateChecker.Show(UpdateChecker.Current)}. Update now downloads the installer " +
                   $"({u.Size / 1e6:0.0} MB), closes this window and starts the installer. " +
                   "If the output may be on, you are asked to stop it first.",
            Icon = TaskDialogIcon.Information,
            Buttons = { update, later },
            DefaultButton = update,
            Verification = manual ? null : new TaskDialogVerificationCheckBox($"Don't remind me about {ver}"),
            Expander = string.IsNullOrWhiteSpace(notes) ? null
                : new TaskDialogExpander(notes) { CollapsedButtonText = "What's new", ExpandedButtonText = "Hide" },
            Footnote = new TaskDialogFootnote(u.PageUrl),
        };
        var r = TaskDialog.ShowDialog(this, page);
        if (page.Verification?.Checked == true) { _settings.SkippedUpdate = ver; _settings.Save(); }
        return r == update;
    }

    async Task DownloadAndInstallAsync(UpdateInfo u)
    {
        string ver = UpdateChecker.Show(u.Version);
        var progress = new Progress<double>(p =>
        {
            if (IsDisposed) return;
            stStatus.Text = $"Downloading DC-AC GUI {ver}: {p:P0}";
            stStatus.ForeColor = CInk;
        });
        string path;
        try { path = await UpdateChecker.DownloadAsync(u, progress, CancellationToken.None); }
        catch (Exception ex) when (ex is HttpRequestException or TaskCanceledException or IOException
                                      or InvalidDataException or UnauthorizedAccessException)
        {
            if (!IsDisposed) ShowError("Update download failed", ex);
            return;
        }
        if (IsDisposed || _closing) return;
        stStatus.Text = $"DC-AC GUI {ver} downloaded{(u.Sha256 != null ? " (SHA-256 checked)" : "")}; closing to install.";
        Log($"[*] Update saved to {path}; closing to install.");
        _installerPath = path;
        Close();   // asks to stop the output first; the installer starts in OnFormClosed
    }

    /// <summary>One numeric setting: follows the telemetry until the user edits it.</summary>
    sealed class SettingRow
    {
        public string Command { get; }
        public NumericUpDown Num { get; }
        public Button Button { get; }
        bool _setting, _dirty;

        public SettingRow(string command, NumericUpDown num, Button button)
        {
            Command = command; Num = num; Button = button;
            num.ValueChanged += (_, _) => { if (!_setting) Dirty = true; };
        }

        public decimal Value
        {
            get => Num.Value;
            set { _setting = true; try { Num.Value = value; } finally { _setting = false; } }
        }

        public bool Dirty
        {
            get => _dirty;
            set { _dirty = value; Num.BackColor = value ? Color.FromArgb(0xFF, 0xF4, 0xC8) : SystemColors.Window; }
        }

        public void Follow(double v)
        {
            if (Dirty || Num.ContainsFocus || double.IsNaN(v)) return;
            decimal d = Math.Round((decimal)v, Num.DecimalPlaces);
            d = Math.Clamp(d, Num.Minimum, Num.Maximum);
            if (d != Num.Value) Value = d;
        }
    }
}
