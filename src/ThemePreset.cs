// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization;
using Avalonia.Media;

namespace PearMusic;

internal sealed record ThemeColors(string Background, string Sidebar, string Panel, string Player, string Text, string Muted)
{
    internal static readonly ThemeColors Default = new("#0c0b0f", "#2a2831", "#19181e", "#121116", "#f8f4fb", "#bcb8c2");
    internal const string Pear = "#d9fa60";
    internal const string Rose = "#ffadd3";
    internal static bool Hex(string? value) => value is { Length: 7 } && value[0] == '#' && value.Skip(1).All(char.IsAsciiHexDigit);
    internal bool Valid => Hex(Background) && Hex(Sidebar) && Hex(Panel) && Hex(Player) && Hex(Text) && Hex(Muted);
    internal bool Light => Luminance(Background) > .179;

    internal static ThemeColors Read(JsonObject prefs)
    {
        try
        {
            var saved = prefs["themeColors"]?.Deserialize<ThemeColors>(ThemePreset.Options);
            if (saved is { Valid: true }) return saved;
        }
        catch (JsonException) { }
        return Default;
    }

    internal void Save(JsonObject prefs) =>
        prefs["themeColors"] = JsonSerializer.SerializeToNode(this, ThemePreset.Options);

    private static double Luminance(string hex)
    {
        static double Linear(byte component)
        {
            double x = component / 255.0;
            return x <= .04045 ? x / 12.92 : Math.Pow((x + .055) / 1.055, 2.4);
        }
        var c = Color.Parse(hex);
        return .2126 * Linear(c.R) + .7152 * Linear(c.G) + .0722 * Linear(c.B);
    }

    internal static double Contrast(string a, string b)
    {
        var ratio = (Luminance(a) + .05) / (Luminance(b) + .05);
        return Math.Max(ratio, 1 / ratio);
    }

    internal static string On(string hex) => Luminance(hex) > .179 ? "#000000" : "#ffffff";

    // Preserve the requested palette in settings. Blend only the displayed
    // colors that would otherwise hide controls or text on a solid surface.
    private static string Adjust(string value, string target, double minimum, params string[] against)
    {
        if (against.All(bg => Contrast(value, bg) >= minimum)) return value;
        var start = Color.Parse(value);
        var end = Color.Parse(target);
        for (int part = 1; part < 32; part++)
        {
            int Blend(int a, int b) => a + (b - a) * part / 32;
            var color = $"#{Blend(start.R, end.R):x2}{Blend(start.G, end.G):x2}{Blend(start.B, end.B):x2}";
            if (against.All(bg => Contrast(color, bg) >= minimum)) return color;
        }
        return target;
    }

    internal ThemeColors Readable()
    {
        string ink = On(Background);
        string Surface(string value) => Adjust(value, Background, 4.5, ink);
        string sidebar = Surface(Sidebar), panel = Surface(Panel), player = Surface(Player);
        return new(Background, sidebar, panel, player,
            Adjust(Text, ink, 4.5, Background, sidebar, panel, player),
            Adjust(Muted, ink, 3, Background, sidebar, panel, player));
    }

    internal string ReadableAccent(string raw) => Adjust(Hex(raw) ? raw : Pear, On(Background), 3,
        Background, Sidebar, Panel, Player);
}

// Accounts, local paths, shortcuts and playback settings stay on this device.
internal sealed record ThemePreset(int Version, string Accent, int ScalePercent,
    int SidebarOpacity, bool ShowSide, bool ShowHero, bool Compact,
    ThemeColors? Colors = null, bool? Translucent = null, int? WindowOpacity = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] bool? LiquidGlass = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] int? GlassAmount = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] string? GlassLook = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] int? GlassDiffusion = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] int? GlassTint = null,
    [property: JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)] int? GlassRoundness = null)
{
    internal const int DefaultOpacity = 84, MinimumOpacity = 55;
    internal static readonly JsonSerializerOptions Options = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
        UnmappedMemberHandling = JsonUnmappedMemberHandling.Disallow,
        RespectRequiredConstructorParameters = true,
        AllowDuplicateProperties = false,
        MaxDepth = 3,
        WriteIndented = true
    };

    private ThemePreset Validate()
    {
        bool untuned = GlassLook == null && GlassDiffusion == null && GlassTint == null && GlassRoundness == null;
        bool legacy = untuned && LiquidGlass == null && GlassAmount == null;
        bool palette = Colors is { Valid: true } && Translucent != null && WindowOpacity is >= MinimumOpacity and <= 100;
        bool glass = palette && LiquidGlass != null && GlassAmount is >= 0 and <= 100;
        bool validVersion = Version switch
        {
            1 => legacy && Colors == null && Translucent == null && WindowOpacity == null,
            2 => legacy && palette,
            3 => glass && untuned,
            4 => glass && Settings.KnownGlassLook(GlassLook) && GlassDiffusion is >= 0 and <= 100 &&
                GlassTint is >= 0 and <= 100 && GlassRoundness is >= 0 and <= 100,
            _ => false
        };
        if (!validVersion || !ThemeColors.Hex(Accent) || ScalePercent is < 85 or > 125 ||
            ScalePercent % 5 != 0 || SidebarOpacity is < 0 or > 100) throw new InvalidDataException();
        return this;
    }

    public static byte[] Export(JsonObject prefs)
    {
        int Number(string key, int fallback) =>
            int.TryParse(prefs[key]?.ToString(), out int value) ? value : fallback;
        bool glass = (bool?)prefs["liquidGlass"] ?? false;
        int amount = Number("glassAmount", 70);
        string look = (string?)prefs["glassLook"] ?? Settings.DefaultGlassLook;
        int diffusion = Number("glassDiffusion", Settings.DefaultGlassDiffusion);
        int tint = Number("glassTint", Settings.DefaultGlassTint);
        int roundness = Number("glassRoundness", Settings.DefaultGlassRoundness);
        // Keep older readers compatible whenever the new fields are redundant.
        bool tuned = look != Settings.DefaultGlassLook || diffusion != Settings.DefaultGlassDiffusion ||
            tint != Settings.DefaultGlassTint || roundness != Settings.DefaultGlassRoundness;
        bool extended = tuned || glass || amount != 70;
        var theme = new ThemePreset(tuned ? 4 : extended ? 3 : 2, (string?)prefs["accent"] ?? ThemeColors.Pear,
            Number("scalePercent", 100), Number("sidebarOpacity", 50),
            (bool?)prefs["showSide"] ?? true, (bool?)prefs["showHero"] ?? true,
            (bool?)prefs["compact"] ?? false, ThemeColors.Read(prefs),
            (bool?)prefs["translucent"] ?? false, Number("windowOpacity", DefaultOpacity),
            extended ? glass : null, extended ? amount : null, tuned ? look : null,
            tuned ? diffusion : null, tuned ? tint : null, tuned ? roundness : null);
        return JsonSerializer.SerializeToUtf8Bytes(theme.Validate(), Options);
    }

    public static async Task<ThemePreset> Read(Stream input)
    {
        const int limit = 16 * 1024;
        var buffer = new byte[limit + 1];
        int length = await input.ReadAtLeastAsync(buffer, buffer.Length, throwOnEndOfStream: false);
        if (length > limit) throw new InvalidDataException();
        try
        {
            var theme = JsonSerializer.Deserialize<ThemePreset>(buffer.AsSpan(0, length), Options);
            return theme?.Validate() ?? throw new InvalidDataException();
        }
        catch (JsonException) { throw new InvalidDataException(); }
    }

    public void Apply(JsonObject prefs)
    {
        Validate();
        prefs["accent"] = Accent;
        prefs["scalePercent"] = ScalePercent;
        prefs["sidebarOpacity"] = SidebarOpacity;
        prefs["showSide"] = ShowSide;
        prefs["showHero"] = ShowHero;
        prefs["compact"] = Compact;
        (Colors ?? ThemeColors.Default).Save(prefs);
        prefs["translucent"] = Translucent ?? false;
        prefs["windowOpacity"] = WindowOpacity ?? DefaultOpacity;
        prefs["liquidGlass"] = LiquidGlass ?? false;
        prefs["glassAmount"] = GlassAmount ?? 70;
        prefs["glassLook"] = GlassLook ?? Settings.DefaultGlassLook;
        prefs["glassDiffusion"] = GlassDiffusion ?? Settings.DefaultGlassDiffusion;
        prefs["glassTint"] = GlassTint ?? Settings.DefaultGlassTint;
        prefs["glassRoundness"] = GlassRoundness ?? Settings.DefaultGlassRoundness;
    }
}
