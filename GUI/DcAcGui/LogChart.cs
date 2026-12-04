using System.Drawing.Drawing2D;

namespace DcAcGui;

/// <summary>
/// Chart of a whole log file against its own time axis (time_s), for the SD
/// card page. Y autoscales from 0 (1-2-5 full scale, like the live charts);
/// a green strip marks when the output was on and amber ticks mark events.
/// Mouse wheel zooms the time axis around the cursor, dragging pans,
/// double-click shows everything; hovering shows the values under the cursor.
/// Charts that share a <see cref="ViewChanged"/> / <see cref="HoverChanged"/>
/// link zoom and point together.
/// </summary>
public sealed class LogChart : Control
{
    public sealed class Series
    {
        public required string Name { get; init; }
        public required Color Color { get; init; }
        public string Unit { get; init; } = "";
        public string Format { get; init; } = "0.000";
        public float Width { get; init; } = 2f;
        public double[] Y { get; set; } = [];
    }

    static readonly Color CGrid = Color.FromArgb(0xE3, 0xE8, 0xEE);
    static readonly Color CAxis = Color.FromArgb(0x6B, 0x7A, 0x8D);
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);
    static readonly Color CRun = Color.FromArgb(0x1F, 0xA3, 0x7A);
    static readonly Color CEvent = Color.FromArgb(0xE8, 0xA3, 0x3D);

    readonly List<Series> _series = new();
    double[] _t = [];
    bool[] _run = [];
    (double T, string Text)[] _events = [];
    double _v0, _v1;            // visible time range
    double? _hover;             // time under the cursor (own or linked)
    Point? _dragFrom;
    double _dragV0, _dragV1;
    Rectangle _plot;

    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public string Title { get; set; } = "";
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public string EmptyText { get; set; } = "No file loaded";

    /// <summary>The visible range changed by the user (zoom, pan, reset).</summary>
    public event EventHandler<(double From, double To)>? ViewChanged;
    /// <summary>The hovered time changed (null = the mouse left).</summary>
    public event EventHandler<double?>? HoverChanged;

    public LogChart()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Color.White;
        Font = new Font("Segoe UI", 8.5f);
    }

    public Series AddSeries(Series s) { _series.Add(s); return s; }

    public bool HasData => _t.Length > 0;
    public double Duration => _t.Length > 0 ? _t[^1] - _t[0] : 0;

    public void SetData(double[] t, bool[] run, (double T, string Text)[] events)
    {
        _t = t; _run = run; _events = events;
        ResetView(raise: false);
    }

    public void ResetView(bool raise = true)
    {
        _v0 = _t.Length > 0 ? _t[0] : 0;
        _v1 = _t.Length > 1 ? _t[^1] : _v0 + 1;
        if (_v1 <= _v0) _v1 = _v0 + 1;
        Invalidate();
        if (raise) ViewChanged?.Invoke(this, (_v0, _v1));
    }

    public void SetView(double from, double to) { _v0 = from; _v1 = to; Invalidate(); }
    public void SetHover(double? t) { _hover = t; Invalidate(); }

    // ----------------------------------------------------------------- mouse

    protected override void OnMouseWheel(MouseEventArgs e)
    {
        base.OnMouseWheel(e);
        if (!HasData || _plot.Width < 10) return;
        double at = XToT(e.X);
        double k = e.Delta > 0 ? 0.8 : 1.25;
        double full0 = _t[0], full1 = _t[^1];
        double span = Math.Clamp((_v1 - _v0) * k, 0.5, Math.Max(1, full1 - full0));
        double f = (at - _v0) / (_v1 - _v0);
        _v0 = at - f * span; _v1 = _v0 + span;
        ClampView();
        Invalidate();
        ViewChanged?.Invoke(this, (_v0, _v1));
    }

    protected override void OnMouseDown(MouseEventArgs e)
    {
        base.OnMouseDown(e);
        if (e.Button == MouseButtons.Left && HasData) { _dragFrom = e.Location; _dragV0 = _v0; _dragV1 = _v1; Cursor = Cursors.SizeWE; }
    }

    protected override void OnMouseUp(MouseEventArgs e)
    {
        base.OnMouseUp(e);
        _dragFrom = null;
        Cursor = Cursors.Default;
    }

    protected override void OnMouseMove(MouseEventArgs e)
    {
        base.OnMouseMove(e);
        if (!HasData || _plot.Width < 10) return;
        if (_dragFrom is { } from)
        {
            double dt = (e.X - from.X) / (double)_plot.Width * (_dragV1 - _dragV0);
            _v0 = _dragV0 - dt; _v1 = _dragV1 - dt;
            ClampView();
            ViewChanged?.Invoke(this, (_v0, _v1));
        }
        _hover = _plot.Contains(e.Location) ? XToT(e.X) : null;
        HoverChanged?.Invoke(this, _hover);
        Invalidate();
    }

    protected override void OnMouseLeave(EventArgs e)
    {
        base.OnMouseLeave(e);
        _hover = null;
        HoverChanged?.Invoke(this, null);
        Invalidate();
    }

    protected override void OnMouseDoubleClick(MouseEventArgs e)
    {
        base.OnMouseDoubleClick(e);
        if (HasData) ResetView();
    }

    void ClampView()
    {
        double span = _v1 - _v0, a = _t[0], b = _t[^1];
        if (span >= b - a) { _v0 = a; _v1 = Math.Max(b, a + span); return; }
        if (_v0 < a) { _v0 = a; _v1 = a + span; }
        if (_v1 > b) { _v1 = b; _v0 = b - span; }
    }

    double XToT(int x) => _v0 + (x - _plot.Left) / (double)Math.Max(1, _plot.Width) * (_v1 - _v0);

    // ----------------------------------------------------------------- paint

    static double NiceScale(double max)
    {
        if (!(max > 0) || double.IsInfinity(max)) return 1;
        double p = Math.Pow(10, Math.Floor(Math.Log10(max)));
        foreach (double m in new[] { 1, 2, 5, 10 })
            if (m * p >= max) return m * p;
        return 10 * p;
    }

    static double NiceStep(double span, int maxTicks)
    {
        double raw = span / Math.Max(1, maxTicks);
        double p = Math.Pow(10, Math.Floor(Math.Log10(raw)));
        foreach (double m in new[] { 1, 2, 5, 10 })
            if (m * p >= raw) return m * p;
        return 10 * p;
    }

    static string FormatT(double s, double step)
    {
        if (step >= 60 || s >= 600)
        {
            var ts = TimeSpan.FromSeconds(Math.Round(s));
            return ts.TotalHours >= 1 ? $"{(int)ts.TotalHours}:{ts.Minutes:00}:{ts.Seconds:00}" : $"{ts.Minutes}:{ts.Seconds:00}";
        }
        return step < 1 ? $"{s:0.0} s" : $"{s:0} s";
    }

    int IndexAt(double t)
    {
        int i = Array.BinarySearch(_t, t);
        if (i < 0) i = ~i;
        if (i >= _t.Length) return _t.Length - 1;
        if (i > 0 && t - _t[i - 1] < _t[i] - t) i--;
        return i;
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.Clear(BackColor);
        const int left = 52, right = 12, top = 24, bottom = 26, strip = 5;
        _plot = new Rectangle(left, top, Math.Max(10, Width - left - right), Math.Max(10, Height - top - bottom - strip - 2));
        var plot = _plot;

        using var bold = new Font(Font, FontStyle.Bold);
        using var ink = new SolidBrush(CInk);
        using var axisBrush = new SolidBrush(CAxis);
        g.DrawString(Title, bold, ink, 6, 4);
        float lx = 6 + g.MeasureString(Title, bold).Width + 14;
        int hi = _hover is { } hv && HasData ? IndexAt(hv) : -1;
        foreach (var s in _series)
        {
            using var b = new SolidBrush(s.Color);
            g.FillRectangle(b, lx, 10, 14, 3);
            string val = hi >= 0 && hi < s.Y.Length ? s.Y[hi].ToString(s.Format) + " " + s.Unit : "";
            string txt = $"{s.Name} {val}".TrimEnd();
            g.DrawString(txt, Font, ink, lx + 18, 4);
            lx += 18 + g.MeasureString(txt, Font).Width + 12;
        }
        if (hi >= 0)
            g.DrawString($"t = {_t[hi]:0.0} s", Font, axisBrush, lx, 4);

        using var gridPen = new Pen(CGrid);
        if (!HasData)
        {
            g.DrawRectangle(Pens.Silver, plot);
            using var fmt = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center };
            g.DrawString(EmptyText, Font, axisBrush, plot, fmt);
            return;
        }

        int i0 = Math.Max(0, IndexAt(_v0) - 1), i1 = Math.Min(_t.Length - 1, IndexAt(_v1) + 1);
        double max = 0;
        foreach (var s in _series)
            for (int i = i0; i <= i1 && i < s.Y.Length; i++)
                if (s.Y[i] > max && !double.IsNaN(s.Y[i])) max = s.Y[i];
        double full = NiceScale(max * 1.05);

        using var fmtR = new StringFormat { Alignment = StringAlignment.Far, LineAlignment = StringAlignment.Center };
        for (int i = 0; i <= 5; i++)
        {
            float y = plot.Bottom - i * plot.Height / 5f;
            g.DrawLine(gridPen, plot.Left, y, plot.Right, y);
            g.DrawString((full * i / 5).ToString("0.####"), Font, axisBrush, new RectangleF(0, y - 8, left - 6, 16), fmtR);
        }
        using var fmtC = new StringFormat { Alignment = StringAlignment.Center };
        double step = NiceStep(_v1 - _v0, Math.Max(2, plot.Width / 90));
        for (double t = Math.Ceiling(_v0 / step) * step; t <= _v1 + 1e-9; t += step)
        {
            float x = (float)(plot.Left + (t - _v0) / (_v1 - _v0) * plot.Width);
            g.DrawLine(gridPen, x, plot.Top, x, plot.Bottom);
            g.DrawString(FormatT(t, step), Font, axisBrush, x, plot.Bottom + strip + 4, fmtC);
        }
        g.DrawRectangle(Pens.Silver, plot);

        float X(double t) => (float)(plot.Left + (t - _v0) / (_v1 - _v0) * plot.Width);
        float Y(double v) => plot.Bottom - (float)(Math.Clamp(v / full, 0, 1.02) * plot.Height);

        // output-on strip
        using (var runBrush = new SolidBrush(CRun))
            for (int i = i0; i < i1 && i < _run.Length; i++)
            {
                if (!_run[i] || _t[i + 1] - _t[i] > 2) continue;
                float xa = Math.Max(plot.Left, X(_t[i])), xb = Math.Min(plot.Right, X(_t[i + 1]));
                if (xb > xa) g.FillRectangle(runBrush, xa, plot.Bottom + 2, Math.Max(1, xb - xa), strip);
            }

        // events
        using (var evPen = new Pen(CEvent, 1f) { DashStyle = DashStyle.Dash })
            foreach (var (t, _) in _events)
                if (t >= _v0 && t <= _v1) g.DrawLine(evPen, X(t), plot.Top, X(t), plot.Bottom);

        g.SetClip(new Rectangle(plot.Left, plot.Top - 2, plot.Width, plot.Height + 3));
        int n = i1 - i0 + 1;
        foreach (var s in _series)
        {
            using var pen = new Pen(s.Color, s.Width) { LineJoin = LineJoin.Round };
            var pts = new List<PointF>();
            void Flush()
            {
                if (pts.Count > 1) g.DrawLines(pen, pts.ToArray());
                pts.Clear();
            }
            if (n <= plot.Width * 3)
            {
                for (int i = i0; i <= i1 && i < s.Y.Length; i++)
                {
                    if (i > i0 && _t[i] - _t[i - 1] > 2) Flush();   // a gap in the log
                    if (!double.IsNaN(s.Y[i])) pts.Add(new PointF(X(_t[i]), Y(s.Y[i])));
                }
            }
            else
            {
                // more rows than pixels: min and max per pixel column
                int col = int.MinValue; double lo = 0, hiV = 0; double lastT = double.NaN;
                for (int i = i0; i <= i1 && i < s.Y.Length; i++)
                {
                    if (double.IsNaN(s.Y[i])) continue;
                    if (!double.IsNaN(lastT) && _t[i] - lastT > 2) { if (col != int.MinValue) { pts.Add(new PointF(col, Y(lo))); pts.Add(new PointF(col, Y(hiV))); } col = int.MinValue; Flush(); }
                    lastT = _t[i];
                    int c = (int)X(_t[i]);
                    if (c != col)
                    {
                        if (col != int.MinValue) { pts.Add(new PointF(col, Y(lo))); pts.Add(new PointF(col, Y(hiV))); }
                        col = c; lo = hiV = s.Y[i];
                    }
                    else { lo = Math.Min(lo, s.Y[i]); hiV = Math.Max(hiV, s.Y[i]); }
                }
                if (col != int.MinValue) { pts.Add(new PointF(col, Y(lo))); pts.Add(new PointF(col, Y(hiV))); }
            }
            Flush();
        }
        g.ResetClip();

        // cursor and the nearest event's text
        if (hi >= 0)
        {
            float x = X(_t[hi]);
            using var cur = new Pen(Color.FromArgb(0x90, 0x6B, 0x7A, 0x8D));
            g.DrawLine(cur, x, plot.Top, x, plot.Bottom);
            var near = _events.Where(ev => Math.Abs(X(ev.T) - x) < 4).Select(ev => ev.Text).FirstOrDefault();
            if (near != null)
            {
                var sz = g.MeasureString(near, Font);
                float bx = Math.Min(x + 6, plot.Right - sz.Width - 4);
                g.FillRectangle(Brushes.White, bx - 2, plot.Top + 4, sz.Width + 4, sz.Height);
                { using var evBrush = new SolidBrush(CEvent); g.DrawString(near, Font, evBrush, bx, plot.Top + 4); }
            }
        }
    }
}
