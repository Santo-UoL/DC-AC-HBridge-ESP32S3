using System.Drawing.Drawing2D;

namespace DcAcGui;

/// <summary>
/// A light rolling trend chart: one or more series against time, newest on the
/// right. The Y axis autoscales from 0 to a 1-2-5 full scale (like the LCD GRAPH
/// page); a green strip at the bottom marks when the output was on.
/// History is kept for <see cref="MaxHistory"/>; <see cref="SpanSeconds"/> is the
/// visible window.
/// </summary>
public sealed class TrendChart : Control
{
    public sealed class Series
    {
        public required string Name { get; init; }
        public required Color Color { get; init; }
        public string Unit { get; init; } = "";
        public string Format { get; init; } = "0.000";
        public float Width { get; init; } = 2f;
        internal readonly List<(DateTime t, double v)> Points = new();
        public double Last => Points.Count > 0 ? Points[^1].v : double.NaN;
    }

    static readonly Color CGrid = Color.FromArgb(0xE3, 0xE8, 0xEE);
    static readonly Color CAxis = Color.FromArgb(0x6B, 0x7A, 0x8D);
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);
    static readonly Color CRun = Color.FromArgb(0x1F, 0xA3, 0x7A);

    readonly List<Series> _series = new();
    readonly List<(DateTime t, bool on)> _run = new();
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public TimeSpan MaxHistory { get; set; } = TimeSpan.FromMinutes(10);
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public int SpanSeconds { get; set; } = 60;
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public string Title { get; set; } = "";
    /// <summary>
    /// Set while disconnected: the chart stops scrolling and ends at this time
    /// (the last data), with <see cref="FrozenNote"/> shown at the top right.
    /// </summary>
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public DateTime? FrozenAt { get; set; }
    [System.ComponentModel.DesignerSerializationVisibility(System.ComponentModel.DesignerSerializationVisibility.Hidden)]
    public string FrozenNote { get; set; } = "Disconnected - paused";

    public TrendChart()
    {
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                 ControlStyles.UserPaint | ControlStyles.ResizeRedraw, true);
        BackColor = Color.White;
        Font = new Font("Segoe UI", 8.5f);
    }

    public Series AddSeries(Series s) { _series.Add(s); return s; }

    public void Add(Series s, DateTime t, double v)
    {
        s.Points.Add((t, v));
        Trim(s.Points, t);
    }

    public void AddRun(DateTime t, bool on)
    {
        _run.Add((t, on));
        Trim(_run, t);
    }

    void Trim<T>(List<(DateTime t, T v)> list, DateTime now)
    {
        DateTime cut = now - MaxHistory;
        int n = 0;
        while (n < list.Count && list[n].t < cut) n++;
        if (n > 0) list.RemoveRange(0, n);
    }

    public void Clear()
    {
        foreach (var s in _series) s.Points.Clear();
        _run.Clear();
        Invalidate();
    }

    static double NiceScale(double max)
    {
        if (!(max > 0) || double.IsInfinity(max)) return 1;
        double p = Math.Pow(10, Math.Floor(Math.Log10(max)));
        foreach (double m in new[] { 1, 2, 5, 10 })
            if (m * p >= max) return m * p;
        return 10 * p;
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.Clear(BackColor);

        const int left = 52, right = 12, top = 24, bottom = 26, strip = 5;
        var plot = new Rectangle(left, top, Math.Max(10, Width - left - right), Math.Max(10, Height - top - bottom - strip - 2));
        DateTime now = FrozenAt ?? DateTime.Now;
        DateTime t0 = now - TimeSpan.FromSeconds(SpanSeconds);

        // Title and legend with latest values.
        using (var bold = new Font(Font, FontStyle.Bold))
        using (var ink = new SolidBrush(CInk))
        {
            g.DrawString(Title, bold, ink, 6, 4);
            float x = 6 + g.MeasureString(Title, bold).Width + 14;
            foreach (var s in _series)
            {
                using var b = new SolidBrush(s.Color);
                g.FillRectangle(b, x, 10, 14, 3);
                string txt = $"{s.Name} {(double.IsNaN(s.Last) ? "--" : s.Last.ToString(s.Format))} {s.Unit}";
                g.DrawString(txt, Font, ink, x + 18, 4);
                x += 18 + g.MeasureString(txt, Font).Width + 12;
            }
            if (FrozenAt is not null)
            {
                using var amber = new SolidBrush(Color.FromArgb(0xC2, 0x7C, 0x1A));
                var size = g.MeasureString(FrozenNote, bold);
                g.DrawString(FrozenNote, bold, amber, Width - right - size.Width, 4);
            }
        }

        double max = 0;
        foreach (var s in _series)
            foreach (var (t, v) in s.Points)
                if (t >= t0 && v > max && !double.IsNaN(v)) max = v;
        double full = NiceScale(max * 1.05);

        using var gridPen = new Pen(CGrid);
        using var axisBrush = new SolidBrush(CAxis);
        using var fmtR = new StringFormat { Alignment = StringAlignment.Far, LineAlignment = StringAlignment.Center };
        // Five divisions: a 1-2-5 full scale gives round labels (0.1, 0.2 ... / 0.4, 0.8 ...).
        for (int i = 0; i <= 5; i++)
        {
            float y = plot.Bottom - i * plot.Height / 5f;
            g.DrawLine(gridPen, plot.Left, y, plot.Right, y);
            double val = full * i / 5;
            g.DrawString(val.ToString("0.####"),
                         Font, axisBrush, new RectangleF(0, y - 8, left - 6, 16), fmtR);
        }
        using var fmtC = new StringFormat { Alignment = StringAlignment.Center };
        int step = SpanSeconds <= 30 ? 5 : SpanSeconds <= 60 ? 10 : SpanSeconds <= 300 ? 60 : 120;
        for (int s = 0; s <= SpanSeconds; s += step)
        {
            float x = plot.Right - (float)s / SpanSeconds * plot.Width;
            g.DrawLine(gridPen, x, plot.Top, x, plot.Bottom);
            if (s == 0)
            {
                // right-aligned at the end of the axis so the frozen time isn't cut off
                using var fmtEnd = new StringFormat { Alignment = StringAlignment.Far };
                g.DrawString(FrozenAt is null ? "now" : "stopped " + FrozenAt.Value.ToString("HH:mm:ss"),
                             Font, axisBrush, x + 4, plot.Bottom + strip + 4, fmtEnd);
            }
            else g.DrawString($"-{s}s", Font, axisBrush, x, plot.Bottom + strip + 4, fmtC);
        }
        g.DrawRectangle(Pens.Silver, plot);

        float X(DateTime t) => plot.Right - (float)((now - t).TotalSeconds / SpanSeconds) * plot.Width;
        float Y(double v) => plot.Bottom - (float)(Math.Clamp(v / full, 0, 1.02) * plot.Height);

        // Output-on strip under the plot.
        using (var runBrush = new SolidBrush(CRun))
        {
            for (int i = 0; i < _run.Count; i++)
            {
                if (!_run[i].on) continue;
                DateTime a = _run[i].t, b = i + 1 < _run.Count ? _run[i + 1].t : now;
                if (b < t0) continue;
                if ((b - a).TotalSeconds > 2) b = a + TimeSpan.FromSeconds(0.5); // a gap in the data
                float xa = Math.Max(plot.Left, X(a)), xb = Math.Min(plot.Right, X(b));
                if (xb > xa) g.FillRectangle(runBrush, xa, plot.Bottom + 2, Math.Max(1, xb - xa), strip);
            }
        }

        g.SetClip(new Rectangle(plot.Left, plot.Top - 2, plot.Width, plot.Height + 3));
        foreach (var s in _series)
        {
            using var pen = new Pen(s.Color, s.Width) { LineJoin = LineJoin.Round };
            var pts = new List<PointF>();
            DateTime prev = DateTime.MinValue;
            void Flush()
            {
                if (pts.Count > 1) g.DrawLines(pen, pts.ToArray());
                else if (pts.Count == 1) { using var dot = new SolidBrush(s.Color); g.FillEllipse(dot, pts[0].X - 1.5f, pts[0].Y - 1.5f, 3, 3); }
                pts.Clear();
            }
            foreach (var (t, v) in s.Points)
            {
                if (t < t0 - TimeSpan.FromSeconds(1)) { prev = t; continue; }
                if (double.IsNaN(v) || (prev != DateTime.MinValue && (t - prev).TotalSeconds > 2)) Flush();
                if (!double.IsNaN(v)) pts.Add(new PointF(X(t), Y(v)));
                prev = t;
            }
            Flush();
        }
        g.ResetClip();
    }
}
