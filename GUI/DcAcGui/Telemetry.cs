using System.Globalization;
using System.Text.RegularExpressions;

namespace DcAcGui;

/// <summary>
/// One telemetry line from the firmware (printTelemetry in src/main.cpp):
/// RUN:1 MODE:SQ F:20000.000 D:50.0 TON:25.00 TOFF:25.00 FC:20000 M:0.000/0.800 DT:300
/// VIN:7.02 VA:3.51 VB:3.49 I:0.002 IRMS:1.234 IPK:2.100 FLT:NONE REC:0
/// FLT can hold a space ("START FAILED"), so it is matched up to " REC:".
/// </summary>
public sealed record Telemetry(
    DateTime Time, bool Run, string Mode, double F, double Duty, double Ton, double Toff,
    double Fc, double MActual, double MTarget, double Dt,
    double Vin, double Va, double Vb, double I, double Irms, double Ipk, string Fault, bool Rec)
{
    public bool IsSquare => Mode == "SQ";
    public bool HasFault => Fault != "NONE";

    static readonly Regex Rx = new(
        @"^RUN:(?<run>[01]) MODE:(?<mode>\S+) F:(?<f>\S+) D:(?<d>\S+) TON:(?<ton>\S+) TOFF:(?<toff>\S+) " +
        @"FC:(?<fc>\S+) M:(?<ma>[^/\s]+)/(?<mt>\S+) DT:(?<dt>\S+) VIN:(?<vin>\S+) VA:(?<va>\S+) VB:(?<vb>\S+) " +
        @"I:(?<i>\S+) IRMS:(?<irms>\S+) IPK:(?<ipk>\S+) FLT:(?<flt>.*?) REC:(?<rec>[01])\s*$",
        RegexOptions.Compiled);

    public static bool TryParse(string line, out Telemetry t)
    {
        t = null!;
        var m = Rx.Match(line);
        if (!m.Success) return false;
        double D(string g) => double.Parse(m.Groups[g].Value, NumberStyles.Float, CultureInfo.InvariantCulture);
        try
        {
            t = new Telemetry(DateTime.Now, m.Groups["run"].Value == "1", m.Groups["mode"].Value,
                D("f"), D("d"), D("ton"), D("toff"), D("fc"), D("ma"), D("mt"), D("dt"),
                D("vin"), D("va"), D("vb"), D("i"), D("irms"), D("ipk"),
                m.Groups["flt"].Value.Trim(), m.Groups["rec"].Value == "1");
            return true;
        }
        catch (FormatException) { return false; }
    }
}
