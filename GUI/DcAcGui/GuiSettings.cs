using System.Text.Json;

namespace DcAcGui;

/// <summary>
/// User settings kept between runs, as JSON under the user's local app data.
/// A missing or unreadable file gives the defaults.
/// </summary>
public sealed class GuiSettings
{
    private static readonly string FilePath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "DcAcGui", "gui-settings.json");

    public string? CsvFolder { get; set; }       // where the last PC CSV log went
    public decimal Ilim { get; set; } = 3m;      // the firmware does not report ILIM/VMAX,
    public decimal Vmax { get; set; } = 16m;     // so the last values sent are kept here
    public int ChartSpanS { get; set; } = 60;
    public string Link { get; set; } = "BLE";    // "BLE" or "USB": the link chosen last
    public string? SerialPort { get; set; }      // COM port connected last over USB
    public bool AutoReconnect { get; set; } = true;   // reconnect by itself when the link drops
    public string? SdFolder { get; set; }        // where SD card downloads go (default Documents\DcAcGui\SD)
    public string? SkippedUpdate { get; set; }   // "don't remind me" for this GUI version at start
    public string ScopeSpacing { get; set; } = "Auto";   // ISCOPE sample spacing: Auto, Fastest or µs
    public string? ScopeFolder { get; set; }     // where scope captures are saved (default Documents\DcAcGui\Scope)

    public static GuiSettings Load()
    {
        try
        {
            return JsonSerializer.Deserialize<GuiSettings>(File.ReadAllText(FilePath)) ?? new GuiSettings();
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException or JsonException)
        {
            return new GuiSettings();
        }
    }

    /// <summary>Writes through a temp file so a crash can't leave half a file.</summary>
    public bool Save()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
            string temp = FilePath + ".tmp";
            File.WriteAllText(temp, JsonSerializer.Serialize(this));
            File.Move(temp, FilePath, overwrite: true);
            return true;
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }
}
