using System.Drawing.Drawing2D;

namespace DcAcGui;

/// <summary>
/// Chart of one ISCOPE capture against time in ms, for the Scope page.
/// Unlike <see cref="LogChart"/> the Y axis is signed (the current swings both
/// ways) and is scaled once over the whole capture, so it stays put while
/// zooming. Mouse wheel zooms the time axis around the cursor, dragging pans,
/// double-click shows everything; hovering shows the values of the nearest
/// sample. Clicking a legend entry hides or shows that trace. Charts that share
/// a <see cref="ViewChanged"/> / <see cref="HoverChanged"/> link move together.
/// </summary>
public sealed class ScopeChart : Control
{
    public sealed class Series
    {
        public required string Name { get; init; }
        public required Color Color { get; init; }
        public string Unit { get; init; } = "";
        public string Format { get; init; } = "0.00";
        public float Width { get; init; } = 1.8f;
        public bool Dashed { get; init; }
        public bool Visible { get; set; } = true;
        public double[] Y { get; set; } = [];
    }

    static readonly Color CGrid = Color.FromArgb(0xE3, 0xE8, 0xEE);
    static readonly Color CZero = Color.FromArgb(0xB4, 0xBE, 0xCA);
    static readonly Color CAxis = Color.FromArgb(0x6B, 0x7A, 0x8D);
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);

    readonly List<Series> _series = new();
    readonly List<(RectangleF Box, Series S)> _legend = new();
    double[] _t = [];           // ms
    double _v0, _v1;            // visible time range, ms
    double _y0, _y1, _yStep;    // Y scale over the whole capture
    double? _hover;
    Point? _dragFrom;
    double _dragV0, _dragV1;
    Rectangle _plot;

    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public string Title { get; set; } = "";
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public string EmptyText { get; set; } = "No capture yet";
    /// <summary>Smallest Y range shown, so noise around 0 isn't blown up to full height.</summary>
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public double MinRange { get; set; } = 1;

    public event EventHandler<(double From, double To)>? ViewChanged;
    public event EventHandler<double?>? HoverChanged;

    public ScopeChart()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Color.White;
        Font = new Font("Segoe UI", 8.5f);
    }

    public Series AddSeries(Series s) { _series.Add(s); return s; }

    public bool HasData => _t.Length > 0;

    /// <summary>Time of each sample in ms; set every series' Y first.</summary>
    public void SetData(double[] tMs)
    {
        _t = tMs;
        Rescale();
        ResetView(raise: false);
    }

    public void Clear()
    {
        _t = [];
        foreach (var s in _series) s.Y = [];
        _hover = null;
        Invalidate();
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

    void Rescale()
    {
        double lo = 0, hi = 0;
        foreach (var s in _series)
        {
            if (!s.Visible) continue;
            foreach (double v in s.Y)
                if (!double.IsNaN(v)) { lo = Math.Min(lo, v); hi = Math.Max(hi, v); }
        }
        if (hi - lo < MinRange)
        {
            if (lo >= 0) hi = lo + MinRange;            // all positive: keep 0 at the bottom
            else if (hi <= 0) lo = hi - MinRange;
            else { double mid = (lo + hi) / 2; lo = mid - MinRange / 2; hi = mid + MinRange / 2; }
        }
        double pad = (hi - lo) * 0.04;
        if (hi > 0) hi += pad;
        if (lo < 0) lo -= pad;
        _yStep = NiceStep(hi - lo, 6);
        _y0 = Math.Floor(lo / _yStep) * _yStep;
        _y1 = Math.Ceiling(hi / _yStep) * _yStep;
    }

    // ----------------------------------------------------------------- mouse

    protected override void OnMouseWheel(MouseEventArgs e)
    {
        base.OnMouseWheel(e);
        if (!HasData || _plot.Width < 10 || _t.Length < 2) return;
        double at = XToT(e.X);
        double k = e.Delta > 0 ? 0.8 : 1.25;
        double full = _t[^1] - _t[0];
        double minSpan = Math.Max(full / _t.Length * 4, 0.005);
        double span = Math.Clamp((_v1 - _v0) * k, minSpan, Math.Max(minSpan, full));
        double f = (at - _v0) / (_v1 - _v0);
        _v0 = at - f * span; _v1 = _v0 + span;
        ClampView();
        Invalidate();
        ViewChanged?.Invoke(this, (_v0, _v1));
    }

    protected override void OnMouseDown(MouseEventArgs e)
    {
        base.OnMouseDown(e);
        if (e.Button != MouseButtons.Left) return;
        foreach (var (box, s) in _legend)
            if (box.Contains(e.Location))
            {
                s.Visible = !s.Visible;
                Rescale();
                Invalidate();
                return;
            }
        if (HasData && _plot.Contains(e.Location)) { _dragFrom = e.Location; _dragV0 = _v0; _dragV1 = _v1; Cursor = Cursors.SizeWE; }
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
        if (_dragFrom == null)
            Cursor = _legend.Any(l => l.Box.Contains(e.Location)) ? Cursors.Hand : Cursors.Default;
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
        if (HasData && _plot.Contains(e.Location)) ResetView();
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

    static double NiceStep(double span, int maxTicks)
    {
        double raw = span / Math.Max(1, maxTicks);
        if (!(raw > 0) || double.IsInfinity(raw)) return 1;
        double p = Math.Pow(10, Math.Floor(Math.Log10(raw)));
        foreach (double m in new[] { 1, 2, 5, 10 })
            if (m * p >= raw) return m * p;
        return 10 * p;
    }

    static string Decimals(double step) => "0." + new string('#', Math.Clamp((int)Math.Ceiling(-Math.Log10(step)), 0, 6));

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
        const int left = 56, right = 12, top = 24, bottom = 22;
        _plot = new Rectangle(left, top, Math.Max(10, Width - left - right), Math.Max(10, Height - top - bottom));
        var plot = _plot;

        using var bold = new Font(Font, FontStyle.Bold);
        using var ink = new SolidBrush(CInk);
        using var axisBrush = new SolidBrush(CAxis);
        using var hiddenBrush = new SolidBrush(Color.FromArgb(0xB4, 0xBE, 0xCA));

        // title and legend (click an entry to hide / show it)
        g.DrawString(Title, bold, ink, 6, 4);
        float lx = 6 + g.MeasureString(Title, bold).Width + 14;
        int hi = _hover is { } hv && HasData ? IndexAt(hv) : -1;
        _legend.Clear();
        foreach (var s in _series)
        {
            using var b = new SolidBrush(s.Visible ? s.Color : hiddenBrush.Color);
            g.FillRectangle(b, lx, 10, 14, 3);
            string val = s.Visible && hi >= 0 && hi < s.Y.Length ? s.Y[hi].ToString(s.Format) + " " + s.Unit : "";
            string txt = $"{s.Name} {val}".TrimEnd();
            var size = g.MeasureString(txt, Font);
            g.DrawString(txt, Font, s.Visible ? ink : hiddenBrush, lx + 18, 4);
            _legend.Add((new RectangleF(lx - 2, 2, 18 + size.Width + 4, 18), s));
            lx += 18 + size.Width + 12;
        }
        if (hi >= 0)
            g.DrawString($"t = {_t[hi]:0.000} ms", Font, axisBrush, lx, 4);

        using var gridPen = new Pen(CGrid);
        if (!HasData)
        {
            g.DrawRectangle(Pens.Silver, plot);
            using var fmt = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center };
            g.DrawString(EmptyText, Font, axisBrush, plot, fmt);
            return;
        }

        float X(double t) => (float)(plot.Left + (t - _v0) / (_v1 - _v0) * plot.Width);
        float Y(double v) => (float)(plot.Bottom - (v - _y0) / (_y1 - _y0) * plot.Height);

        // Y grid
        using var fmtR = new StringFormat { Alignment = StringAlignment.Far, LineAlignment = StringAlignment.Center };
        string yFmt = Decimals(_yStep);
        for (double v = _y0; v <= _y1 + _yStep * 1e-6; v += _yStep)
        {
            float y = Y(v);
            g.DrawLine(gridPen, plot.Left, y, plot.Right, y);
            g.DrawString((Math.Abs(v) < _yStep * 1e-6 ? 0 : v).ToString(yFmt), Font, axisBrush, new RectangleF(0, y - 8, left - 6, 16), fmtR);
        }
        if (_y0 < 0 && _y1 > 0)
        {
            using var zeroPen = new Pen(CZero, 1.2f);
            g.DrawLine(zeroPen, plot.Left, Y(0), plot.Right, Y(0));
        }

        // time grid
        using var fmtC = new StringFormat { Alignment = StringAlignment.Center };
        double step = NiceStep(_v1 - _v0, Math.Max(2, plot.Width / 90));
        string tFmt = Decimals(step);
        for (double t = Math.Ceiling(_v0 / step) * step; t <= _v1 + step * 1e-6; t += step)
        {
            float x = X(t);
            g.DrawLine(gridPen, x, plot.Top, x, plot.Bottom);
            g.DrawString((Math.Abs(t) < step * 1e-6 ? 0 : t).ToString(tFmt) + " ms", Font, axisBrush, x, plot.Bottom + 4, fmtC);
        }
        g.DrawRectangle(Pens.Silver, plot);

        // traces
        int i0 = Math.Max(0, IndexAt(_v0) - 1), i1 = Math.Min(_t.Length - 1, IndexAt(_v1) + 1);
        bool dots = i1 > i0 && plot.Width / (double)(i1 - i0) >= 9;
        g.SetClip(new Rectangle(plot.Left, plot.Top - 2, plot.Width, plot.Height + 4));
        foreach (var s in _series)
        {
            if (!s.Visible) continue;
            using var pen = new Pen(s.Color, s.Width) { LineJoin = LineJoin.Round };
            if (s.Dashed) pen.DashStyle = DashStyle.Dash;
            var pts = new List<PointF>();
            for (int i = i0; i <= i1 && i < s.Y.Length; i++)
                if (!double.IsNaN(s.Y[i])) pts.Add(new PointF(X(_t[i]), Y(s.Y[i])));
            if (pts.Count > 1) g.DrawLines(pen, pts.ToArray());
            if (dots)
            {
                using var b = new SolidBrush(s.Color);
                foreach (var p in pts) g.FillEllipse(b, p.X - 2.2f, p.Y - 2.2f, 4.4f, 4.4f);
            }
        }
        g.ResetClip();

        // cursor on the nearest sample
        if (hi >= 0)
        {
            float x = X(_t[hi]);
            using var cur = new Pen(Color.FromArgb(0x90, 0x6B, 0x7A, 0x8D));
            g.DrawLine(cur, x, plot.Top, x, plot.Bottom);
            foreach (var s in _series)
            {
                if (!s.Visible || hi >= s.Y.Length || double.IsNaN(s.Y[hi])) continue;
                using var b = new SolidBrush(s.Color);
                float y = Y(s.Y[hi]);
                g.FillEllipse(Brushes.White, x - 4, y - 4, 8, 8);
                g.FillEllipse(b, x - 3, y - 3, 6, 6);
            }
        }
    }
}
