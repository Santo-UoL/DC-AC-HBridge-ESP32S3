using System.Net.Http;
using System.Reflection;
using System.Security.Cryptography;
using System.Text.Json;

namespace DcAcGui;

/// <summary>A GUI release newer than the running one.</summary>
public sealed record UpdateInfo(Version Version, string PageUrl, string MsiName, string MsiUrl,
                                long Size, string? Sha256, string Notes);

/// <summary>
/// Looks for a newer GUI among the GitHub releases of the repository: releases tagged
/// gui-vX.Y.Z (not draft, not pre-release) with an .msi asset. Firmware releases with
/// other tags are ignored. No sign-in: the repository must be public.
/// </summary>
public static class UpdateChecker
{
    public const string Repo = "SantoKantor/DC-AC-HBridge-ESP32S3";
    public const string ReleasesPage = "https://github.com/" + Repo + "/releases";
    const string TagPrefix = "gui-v";

    static readonly HttpClient Http = CreateClient();

    static HttpClient CreateClient()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromMinutes(10) };
        h.DefaultRequestHeaders.UserAgent.ParseAdd("DcAcGui-update-check");
        return h;
    }

    /// <summary>The running version, e.g. 0.1.0 (from &lt;Version&gt; in DcAcGui.csproj).</summary>
    public static Version Current { get; } = Normalize(Assembly.GetEntryAssembly()?.GetName().Version ?? new Version(0, 0));

    public static string Show(Version v) => v.Revision > 0 ? v.ToString(4) : v.ToString(3);

    static Version Normalize(Version v) =>
        new(v.Major, v.Minor, Math.Max(v.Build, 0), Math.Max(v.Revision, 0));

    /// <summary>The newest GUI release if it is newer than this one, else null.</summary>
    public static async Task<UpdateInfo?> FindNewerAsync(CancellationToken ct = default)
    {
        using var req = new HttpRequestMessage(HttpMethod.Get, $"https://api.github.com/repos/{Repo}/releases?per_page=30");
        req.Headers.Accept.ParseAdd("application/vnd.github+json");
        using var cts = CancellationTokenSource.CreateLinkedTokenSource(ct);
        cts.CancelAfter(TimeSpan.FromSeconds(15));
        using var resp = await Http.SendAsync(req, cts.Token);
        if (resp.StatusCode == System.Net.HttpStatusCode.NotFound)
            throw new InvalidOperationException("the release list is not reachable (is the repository public?)");
        resp.EnsureSuccessStatusCode();
        using var doc = JsonDocument.Parse(await resp.Content.ReadAsStringAsync(cts.Token));

        UpdateInfo? best = null;
        foreach (var r in doc.RootElement.EnumerateArray())
        {
            if (r.GetProperty("draft").GetBoolean() || r.GetProperty("prerelease").GetBoolean()) continue;
            string tag = r.GetProperty("tag_name").GetString() ?? "";
            if (!tag.StartsWith(TagPrefix, StringComparison.OrdinalIgnoreCase) ||
                !Version.TryParse(tag[TagPrefix.Length..], out var v)) continue;
            v = Normalize(v);
            if (best != null && v <= best.Version) continue;
            foreach (var a in r.GetProperty("assets").EnumerateArray())
            {
                string name = a.GetProperty("name").GetString() ?? "";
                if (!name.EndsWith(".msi", StringComparison.OrdinalIgnoreCase)) continue;
                string? digest = a.TryGetProperty("digest", out var d) && d.ValueKind == JsonValueKind.String ? d.GetString() : null;
                best = new UpdateInfo(v,
                    r.GetProperty("html_url").GetString() ?? ReleasesPage,
                    name,
                    a.GetProperty("browser_download_url").GetString()!,
                    a.GetProperty("size").GetInt64(),
                    digest is not null && digest.StartsWith("sha256:", StringComparison.OrdinalIgnoreCase) ? digest[7..] : null,
                    r.TryGetProperty("body", out var b) && b.ValueKind == JsonValueKind.String ? b.GetString() ?? "" : "");
                break;
            }
        }
        return best != null && best.Version > Current ? best : null;
    }

    /// <summary>
    /// Downloads the MSI to %TEMP%\DcAcGui-update and checks its SHA-256 against the
    /// digest GitHub reports. Progress is 0..1.
    /// </summary>
    public static async Task<string> DownloadAsync(UpdateInfo u, IProgress<double> progress, CancellationToken ct)
    {
        string dir = Path.Combine(Path.GetTempPath(), "DcAcGui-update");
        Directory.CreateDirectory(dir);
        string path = Path.Combine(dir, Path.GetFileName(u.MsiName));
        string part = path + ".part";

        using (var resp = await Http.GetAsync(u.MsiUrl, HttpCompletionOption.ResponseHeadersRead, ct))
        {
            resp.EnsureSuccessStatusCode();
            long total = resp.Content.Headers.ContentLength ?? u.Size;
            await using var src = await resp.Content.ReadAsStreamAsync(ct);
            await using var dst = File.Create(part);
            var buf = new byte[81920];
            long done = 0;
            int n;
            while ((n = await src.ReadAsync(buf, ct)) > 0)
            {
                await dst.WriteAsync(buf.AsMemory(0, n), ct);
                done += n;
                if (total > 0) progress.Report((double)done / total);
            }
        }

        if (u.Sha256 is { } want)
        {
            string got;
            await using (var f = File.OpenRead(part))
                got = Convert.ToHexString(await SHA256.HashDataAsync(f, ct));
            if (!got.Equals(want, StringComparison.OrdinalIgnoreCase))
            {
                File.Delete(part);
                throw new InvalidDataException("the downloaded installer does not match its SHA-256 on GitHub; nothing was installed");
            }
        }
        File.Move(part, path, overwrite: true);
        return path;
    }
}
