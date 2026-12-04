namespace DcAcGui;

/// <summary>
/// A small Office-style ribbon (same look as the smart-dressing GUI): a teal row
/// with the app title, the page tabs and a status text on the right, above the
/// selected page's groups of large buttons. WinForms has no ribbon of its own.
/// </summary>
public sealed class RibbonBar : Panel
{
    const int HeaderHeight = 30;
    const int BodyHeight = 92;
    const int GroupCaptionHeight = 18;
    public static readonly Size LargeButton = new(78, 68);
    static readonly Font ButtonFont = new("Segoe UI", 8.5f);   // shared: Style runs on every toggle

    static readonly Color CHeaderBack = Color.FromArgb(0x1F, 0xA3, 0x7A);
    static readonly Color CBody = Color.White;
    static readonly Color CInk = Color.FromArgb(0x20, 0x2A, 0x36);
    static readonly Color CCaption = Color.FromArgb(0x6B, 0x7A, 0x8D);
    static readonly Color CLine = Color.FromArgb(0xD9, 0xDF, 0xE6);
    static readonly Color CHover = Color.FromArgb(232, 245, 240);
    static readonly Color CDisabled = Color.FromArgb(0xB4, 0xBC, 0xC6);

    readonly FlowLayoutPanel _headers;
    readonly Panel _body;
    readonly Dictionary<Button, (string Title, FlowLayoutPanel Page)> _pages = new();

    /// <summary>The status text at the right end of the tab row.</summary>
    public Label StatusLabel { get; }

    /// <summary>Raised with the page title when another tab is chosen.</summary>
    public event EventHandler<string>? PageChanged;

    public string SelectedPage { get; private set; } = "";

    public RibbonBar(string title)
    {
        Dock = DockStyle.Top;
        Height = HeaderHeight + BodyHeight + 1;
        BackColor = CLine;

        _body = new Panel { Dock = DockStyle.Top, Height = BodyHeight, BackColor = CBody };
        var tabRow = new Panel { Dock = DockStyle.Top, Height = HeaderHeight, BackColor = CHeaderBack };
        var titleLabel = new Label
        {
            Text = title, Dock = DockStyle.Left, AutoSize = true, ForeColor = Color.White,
            Font = new Font("Segoe UI Semibold", 11f), Padding = new Padding(10, 5, 16, 0),
        };
        _headers = new FlowLayoutPanel
        {
            Dock = DockStyle.Fill, BackColor = CHeaderBack, WrapContents = false, Margin = Padding.Empty,
        };
        StatusLabel = new Label
        {
            Dock = DockStyle.Right, AutoSize = true, ForeColor = Color.White,
            Font = new Font("Segoe UI", 9.5f), Padding = new Padding(8, 7, 12, 0), Text = "",
        };
        tabRow.Controls.Add(_headers);
        tabRow.Controls.Add(StatusLabel);
        tabRow.Controls.Add(titleLabel);
        Controls.Add(_body);
        Controls.Add(tabRow);
    }

    /// <summary>Adds a page; the first one added is selected.</summary>
    public FlowLayoutPanel AddPage(string title)
    {
        var page = new FlowLayoutPanel
        {
            Dock = DockStyle.Fill, BackColor = CBody, WrapContents = false, Visible = _pages.Count == 0,
            Padding = new Padding(4, 0, 0, 0),
        };
        _body.Controls.Add(page);
        if (_pages.Count == 0) SelectedPage = title;

        var header = new Button
        {
            Text = title, AutoSize = true, Height = HeaderHeight, Margin = Padding.Empty,
            Padding = new Padding(12, 0, 12, 0), FlatStyle = FlatStyle.Flat,
            Font = new Font("Segoe UI", 9.5f), TabStop = false,
        };
        header.FlatAppearance.BorderSize = 0;
        header.Click += (_, _) => SelectPage(title);
        _pages[header] = (title, page);
        _headers.Controls.Add(header);
        PaintHeader(header, page.Visible);
        return page;
    }

    public void SelectPage(string title)
    {
        bool changed = SelectedPage != title;
        foreach (var (header, p) in _pages)
        {
            p.Page.Visible = p.Title == title;
            PaintHeader(header, p.Page.Visible);
        }
        SelectedPage = title;
        if (changed) PageChanged?.Invoke(this, title);
    }

    /// <summary>Adds a captioned group of controls to a page; returns the panel holding them.</summary>
    public static Panel AddGroup(FlowLayoutPanel page, string caption, params Control[] items)
    {
        var row = new FlowLayoutPanel { Dock = DockStyle.Fill, WrapContents = false, BackColor = CBody, Padding = new Padding(2, 2, 2, 0) };
        row.Controls.AddRange(items);
        var label = new Label
        {
            Text = caption, Dock = DockStyle.Bottom, Height = GroupCaptionHeight, TextAlign = ContentAlignment.MiddleCenter,
            ForeColor = CCaption, Font = new Font("Segoe UI", 8f),
        };
        int width = items.Sum(c => c.Width + c.Margin.Horizontal) + 10;
        var group = new Panel { Width = width, Height = BodyHeight - 2, Margin = new Padding(0, 0, 1, 0), BackColor = CLine };
        var inner = new Panel { Dock = DockStyle.Left, Width = width - 1, BackColor = CBody };
        inner.Controls.Add(row);
        inner.Controls.Add(label);
        group.Controls.Add(inner);
        page.Controls.Add(group);
        return row;
    }

    /// <summary>Controls stacked in a column, e.g. two combo boxes in one group.</summary>
    public static Panel Stack(int width, params Control[] items)
    {
        var p = new FlowLayoutPanel
        {
            FlowDirection = FlowDirection.TopDown, WrapContents = false, Width = width,
            Height = BodyHeight - GroupCaptionHeight - 6, BackColor = CBody, Margin = new Padding(4, 4, 4, 0),
        };
        foreach (var c in items) { c.Margin = new Padding(0, 0, 0, 6); c.Width = width; }
        p.Controls.AddRange(items);
        return p;
    }

    /// <summary>Styles a button as a large ribbon button with a Segoe MDL2 glyph above its text.</summary>
    public static T Style<T>(T button, string text, char glyph, Color? glyphColor = null) where T : Button
    {
        button.Text = text;
        button.Size = LargeButton;
        button.Margin = new Padding(1, 0, 1, 0);
        button.FlatStyle = FlatStyle.Flat;
        button.FlatAppearance.BorderSize = 0;
        button.FlatAppearance.MouseOverBackColor = CHover;
        button.BackColor = CBody;
        button.ForeColor = CInk;
        button.Font = ButtonFont;
        button.TextImageRelation = TextImageRelation.ImageAboveText;
        button.TabStop = false;
        SetGlyph(button, glyph, glyphColor);
        if (button.Tag is not "ribbon")
        {
            button.Tag = "ribbon";
            button.EnabledChanged += (_, _) => button.ForeColor = button.Enabled ? CInk : CDisabled;
        }
        return button;
    }

    /// <summary>Changes the glyph (and its colour) of a ribbon button, e.g. for a toggle.</summary>
    public static void SetGlyph(Button button, char glyph, Color? color = null)
    {
        var old = button.Image;
        button.Image = RenderGlyph(glyph, color ?? CHeaderBack);
        old?.Dispose();
    }

    static void PaintHeader(Button header, bool isSelected)
    {
        header.BackColor = isSelected ? CBody : CHeaderBack;
        header.ForeColor = isSelected ? CHeaderBack : Color.White;
        header.FlatAppearance.MouseOverBackColor = isSelected ? CBody : Color.FromArgb(0x2B, 0xB5, 0x8A);
    }

    static Bitmap RenderGlyph(char glyph, Color color)
    {
        const int size = 30;
        var bitmap = new Bitmap(size, size);
        using var graphics = Graphics.FromImage(bitmap);
        using var font = new Font("Segoe MDL2 Assets", 20f, GraphicsUnit.Pixel);
        using var brush = new SolidBrush(color);
        using var format = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center };
        graphics.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
        graphics.DrawString(glyph.ToString(), font, brush, new RectangleF(0, 0, size, size), format);
        return bitmap;
    }
}
