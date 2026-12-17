// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using System.Text.Json;

namespace PearMusic;

internal static class Settings
{
    private static readonly string Root = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData,
        Environment.SpecialFolderOption.DoNotVerify);
    private static readonly string FileName = Path.Combine(Root, LegacyData.CurrentId, "preferences.json");
    internal const string DefaultGlassLook = nameof(GlassLook.Default);
    internal const int DefaultGlassDiffusion = 50, DefaultGlassTint = 0, DefaultGlassRoundness = 50;
    private static readonly string[] Looks = Enum.GetNames<GlassLook>();
    internal static bool KnownGlassLook(string? value) => Array.IndexOf(Looks, value) >= 0;

    // Old profiles have no tuning fields. Recover each damaged local value
    // separately, so a future look name cannot erase valid slider positions.
    internal static void CopyGlassOptions(JsonObject source, JsonObject target)
    {
        int Percent(string key, int fallback) => source[key] is JsonValue node &&
            node.TryGetValue<int>(out var value) && value is >= 0 and <= 100 ? value : fallback;
        target["glassLook"] = source["glassLook"] is JsonValue look && look.TryGetValue<string>(out var name) &&
            KnownGlassLook(name) ? name : DefaultGlassLook;
        target["glassDiffusion"] = Percent("glassDiffusion", DefaultGlassDiffusion);
        target["glassTint"] = Percent("glassTint", DefaultGlassTint);
        target["glassRoundness"] = Percent("glassRoundness", DefaultGlassRoundness);
    }

    public static JsonObject Defaults() => new()
    {
        ["market"] = "th",
        ["accent"] = ThemeColors.Pear,
        ["accentVersion"] = 2,
        ["themeColors"] = JsonSerializer.SerializeToNode(ThemeColors.Default, ThemePreset.Options),
        ["translucent"] = false,
        ["liquidGlass"] = true,
        ["glassAmount"] = 70,
        ["glassLook"] = DefaultGlassLook,
        ["glassDiffusion"] = DefaultGlassDiffusion,
        ["glassTint"] = DefaultGlassTint,
        ["glassRoundness"] = DefaultGlassRoundness,
        ["windowOpacity"] = ThemePreset.DefaultOpacity,
        ["level"] = .7,
        ["impulse"] = "",
        ["scalePercent"] = 100,
        ["compact"] = false,
        ["showHero"] = true,
        ["showSide"] = true,
        ["sidebarOpacity"] = 50,
        ["reduceMotion"] = false,
        ["minimizeToTray"] = false,
        ["rememberVolume"] = true,
        ["historyEnabled"] = true,
        ["autoplay"] = true,
        ["allowPreviews"] = false,
        ["preferLossless"] = false,
        ["downloadTemplate"] = DownloadName.Templates[0],
        ["keys"] = new JsonObject(),
        ["profiles"] = new JsonArray(),
        ["discordEnabled"] = false,
        ["discordLocal"] = false,
        ["discordArt"] = true,
        ["discordId"] = "1582405750058254399"
    };
    // Older builds saved the default as a literal color. Upgrade that one
    // palette once, so choosing Rose again or importing a theme still sticks.
    internal static void UpgradeAccent(JsonObject settings)
    {
        if (settings.ContainsKey("accentVersion")) return;
        if (settings["accent"] is JsonValue value && value.TryGetValue<string>(out var color) &&
            string.Equals(color, ThemeColors.Rose, StringComparison.OrdinalIgnoreCase) &&
            ThemeColors.Read(settings) == ThemeColors.Default)
            settings["accent"] = ThemeColors.Pear;
        settings["accentVersion"] = 2;
    }

    public static JsonObject Read()
    {
        var settings = Defaults();
        try
        {
            if (File.Exists(FileName))
            {
                if (JsonNode.Parse(File.ReadAllText(FileName)) is JsonObject data)
                {
                    UpgradeAccent(data);
                    CopyGlassOptions(data, data);
                    foreach (var entry in data)
                        if (entry.Value != null && (settings[entry.Key] == null ||
                            entry.Value.GetValueKind() == settings[entry.Key]!.GetValueKind() ||
                            entry.Value.GetValueKind() is JsonValueKind.True or JsonValueKind.False &&
                                settings[entry.Key]!.GetValueKind() is JsonValueKind.True or JsonValueKind.False))
                            settings[entry.Key] = entry.Value.DeepClone();
                }
                return settings;
            }
            // Import ordinary appearance and playback preferences once. No
            // browser data or sign-in state is imported into the new player.
            var old = Path.Combine(Root, "Novesce", LegacyData.LegacyId + ".conf");
            if (File.Exists(old)) foreach (var line in File.ReadLines(old))
            {
                var fields = line.Split('=', 2);
                if (fields.Length != 2 || fields[0] == "restoreApple" || settings[fields[0]] is not { } value) continue;
                string s = fields[1].Trim();
                if (s.StartsWith('"') && s.EndsWith('"') && s.Length > 1) s = s[1..^1].Replace("\\\"", "\"");
                switch (value.GetValueKind())
                {
                    case JsonValueKind.String: settings[fields[0]] = s; break;
                    case JsonValueKind.Number:
                        if (double.TryParse(s, System.Globalization.CultureInfo.InvariantCulture, out var d) && double.IsFinite(d))
                            settings[fields[0]] = d;
                        break;
                    case JsonValueKind.Array:
                    case JsonValueKind.Object:
                        try { if (JsonNode.Parse(s) is { } copy && copy.GetValueKind() == value.GetValueKind()) settings[fields[0]] = copy; }
                        catch (JsonException) { }
                        break;
                    default: if (bool.TryParse(s, out var flag)) settings[fields[0]] = flag; break;
                }
            }
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException) { }
        return settings;
    }
    public static bool Write(JsonObject prefs)
    {
        var temp = FileName + "." + Guid.NewGuid().ToString("N");
        try
        {
            var dir = Path.GetDirectoryName(FileName)!;
            if (OperatingSystem.IsLinux()) Directory.CreateDirectory(dir, UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute);
            File.WriteAllText(temp, prefs.ToJsonString());
            if (OperatingSystem.IsLinux()) File.SetUnixFileMode(temp, UnixFileMode.UserRead | UnixFileMode.UserWrite);
            File.Move(temp, FileName, true);
            return true;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return false; }
    }
}
