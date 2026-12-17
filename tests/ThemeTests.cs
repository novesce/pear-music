// SPDX-License-Identifier: GPL-3.0-only
using System.Text;
using System.Text.Json.Nodes;
using PearMusic;

internal static class ThemeTests
{
    internal static void Run()
    {
        GlassOptions();
        var source = Settings.Defaults();
        source["liquidGlass"] = false;
        if ((string?)source["accent"] != "#d9fa60" || ThemeColors.Default.ReadableAccent("") != ThemeColors.Pear ||
            ThemeColors.Contrast(ThemeColors.Pear, "#1c290d") < 4.5)
            throw new Exception("Pear accent and readable fallback required.");
        var previous = new JsonObject { ["accent"] = ThemeColors.Rose };
        Settings.UpgradeAccent(previous);
        if ((string?)previous["accent"] != ThemeColors.Pear) throw new Exception("Old default retained.");
        previous["accent"] = ThemeColors.Rose;
        Settings.UpgradeAccent(previous);
        if ((string?)previous["accent"] != ThemeColors.Rose) throw new Exception("Rose selection lost.");
        var custom = new JsonObject { ["accent"] = "#00aa77" };
        Settings.UpgradeAccent(custom);
        if ((string?)custom["accent"] != "#00aa77") throw new Exception("Custom accent changed.");
        source["accent"] = "#fe119B";
        source["scalePercent"] = 95;
        source["sidebarOpacity"] = 0;
        source["compact"] = true;
        source["showSide"] = false;
        source["showHero"] = false;
        source["translucent"] = true;
        source["windowOpacity"] = 77;
        var palette = new ThemeColors("#f5f1ef", "#e2d5d4", "#ffffff", "#efe7e4", "#332a35", "#695962");
        palette.Save(source);
        custom = new JsonObject { ["accent"] = ThemeColors.Rose };
        palette.Save(custom);
        Settings.UpgradeAccent(custom);
        if ((string?)custom["accent"] != ThemeColors.Rose) throw new Exception("Custom palette changed.");
        source["manifest"] = "private";
        source["discordEnabled"] = true;
        source["minimizeToTray"] = true;
        var json = Encoding.UTF8.GetString(ThemePreset.Export(source));
        var shape = JsonNode.Parse(json)!.AsObject();
        if (shape.Count != 10 || json.Contains("private"))
            throw new Exception("Themes must contain only portable fields.");

        var target = Settings.Defaults();
        target["reduceMotion"] = true;
        target["restoreApple"] = true;
        target["folder"] = "unchanged";
        void Load(string text)
        {
            using var file = new MemoryStream(Encoding.UTF8.GetBytes(text));
            ThemePreset.Read(file).GetAwaiter().GetResult().Apply(target);
        }
        Load(json);
        if (!ThemePreset.Export(target).SequenceEqual(ThemePreset.Export(source)) ||
            (bool)target["minimizeToTray"]! || (bool)target["discordEnabled"]! ||
            !(bool)target["reduceMotion"]! || !(bool)target["restoreApple"]! ||
            (string?)target["folder"] != "unchanged")
            throw new Exception("Theme import changed unrelated preferences or lost appearance settings.");

        source["liquidGlass"] = true;
        source["glassAmount"] = 85;
        Load(Encoding.UTF8.GetString(ThemePreset.Export(source)));
        if ((bool?)target["liquidGlass"] != true || (int?)target["glassAmount"] != 85)
            throw new Exception("Lost glass settings in version 3.");
        Load(json);
        if ((bool?)target["liquidGlass"] != false || (int?)target["glassAmount"] != 70)
            throw new Exception("Version 2 must restore the ordinary window.");
        string original = target.ToJsonString();
        void Reject(string text)
        {
            try { Load(text); }
            catch (InvalidDataException)
            {
                if (target.ToJsonString() != original) throw new Exception("Partially applied invalid theme.");
                return;
            }
            throw new Exception("Invalid theme was accepted.");
        }
        Reject("{}");
        Reject("null");
        Reject("invalid json");
        Reject(json + new string(' ', 16 * 1024));
        Reject(json.Insert(1, "\"version\": 1,"));
        Reject(json.Insert(1, "\"minimizeToTray\": true,"));
        void RejectField(string key, JsonNode? value)
        {
            var invalid = shape.DeepClone().AsObject();
            invalid[key] = value;
            Reject(invalid.ToJsonString());
        }
        RejectField("version", 3);
        RejectField("version", 1);
        RejectField("windowOpacity", 54);
        RejectField("windowOpacity", 101);
        RejectField("translucent", 1);
        RejectField("colors", null);
        Reject(json.Replace("#332a35", "#ff332a35"));
        Reject(json.Replace("#332a35", "invalid"));
        RejectField("scalePercent", 87);
        RejectField("scalePercent", 130);
        RejectField("sidebarOpacity", -1);
        RejectField("sidebarOpacity", 101);
        RejectField("accent", "#ffeezz");
        RejectField("accent", null);
        RejectField("compact", "true");

        if (ThemeColors.Read(target) != palette || (int?)target["windowOpacity"] != 77 ||
            (bool?)target["translucent"] != true) throw new Exception("Lost window colors or opacity.");
        shape["version"] = 1;
        foreach (string key in new[] { "colors", "translucent", "windowOpacity" }) shape.Remove(key);
        Load(shape.ToJsonString());
        if (ThemeColors.Read(target) != ThemeColors.Default || (bool?)target["translucent"] != false ||
            (int?)target["windowOpacity"] != ThemePreset.DefaultOpacity || (string?)target["accent"] != "#fe119B")
            throw new Exception("Legacy appearance import failed.");

        foreach (string bg in new[] { "#ffffff", "#000000", "#818181", "#f04040" })
        {
            var raw = new ThemeColors(bg, "#fafafa", "#030303", "#facedd", bg, bg);
            var visible = raw.Readable();
            var accent = visible.ReadableAccent(bg);
            foreach (var surface in new[] { bg, visible.Sidebar, visible.Panel, visible.Player })
                if (ThemeColors.Contrast(visible.Text, surface) < 4.5 ||
                    ThemeColors.Contrast(visible.Muted, surface) < 3 ||
                    ThemeColors.Contrast(accent, surface) < 3)
                    throw new Exception("Unreadable custom palette.");
        }
        if (ThemeColors.Default.Readable() != ThemeColors.Default || palette.Readable() != palette)
            throw new Exception("Changed a readable palette.");
    }

    private static void GlassOptions()
    {
        static bool Defaults(JsonObject prefs) => (string?)prefs["glassLook"] == "Default" &&
            (int?)prefs["glassDiffusion"] == 50 && (int?)prefs["glassTint"] == 0 && (int?)prefs["glassRoundness"] == 50;
        static JsonObject Export(JsonObject prefs) => JsonNode.Parse(ThemePreset.Export(prefs))!.AsObject();
        static void Load(JsonObject data, JsonObject prefs)
        {
            using var input = new MemoryStream(Encoding.UTF8.GetBytes(data.ToJsonString()));
            ThemePreset.Read(input).GetAwaiter().GetResult().Apply(prefs);
        }

        var source = Settings.Defaults();
        var target = Settings.Defaults();
        if ((bool?)source["liquidGlass"] != true || (int?)source["glassAmount"] != 70)
            throw new Exception("A new installation should enable glass at 70%.");
        source["liquidGlass"] = false;
        var plain = Export(source);
        if (!Defaults(source) || (int?)plain["version"] != 2) throw new Exception("Unexpected glass defaults.");
        source["liquidGlass"] = true;
        source["glassAmount"] = 81;
        var previous = Export(source);
        if ((int?)previous["version"] != 3 || previous.Count != 12) throw new Exception("Incompatible version 3.");

        source["glassDiffusion"] = 0;
        source["glassRoundness"] = 100;
        source["glassTint"] = 27;
        source["manifest"] = "private";
        foreach (string name in Enum.GetNames<GlassLook>())
        {
            source["glassLook"] = name;
            var portable = Export(source);
            if ((int?)portable["version"] != 4 || portable.Count != 16 || portable.ContainsKey("manifest"))
                throw new Exception("Unexpected glass theme fields.");
            Load(portable, target);
            if (!JsonNode.DeepEquals(Export(target), portable)) throw new Exception("Glass theme lost a control.");
        }
        source["liquidGlass"] = false;
        var tuned = Export(source);
        Load(tuned, target);
        if ((bool?)target["liquidGlass"] != false || (int?)target["glassTint"] != 27)
            throw new Exception("Disabled glass should retain its controls.");

        var profile = new JsonObject();
        Settings.CopyGlassOptions(source, profile);
        if (profile.Count != 4) throw new Exception("Unexpected glass profile contents.");
        Settings.CopyGlassOptions(new JsonObject(), target);
        if (!Defaults(target)) throw new Exception("Legacy profile did not reset glass options.");
        Settings.CopyGlassOptions(profile, target);
        if (!JsonNode.DeepEquals(Export(target), tuned)) throw new Exception("Glass profile round trip failed.");
        profile["glassLook"] = "Unrecognized";
        profile["glassTint"] = -5;
        Settings.CopyGlassOptions(profile, profile);
        if ((string?)profile["glassLook"] != "Default" || (int?)profile["glassTint"] != 0 ||
            (int?)profile["glassRoundness"] != 100) throw new Exception("Damaged profile settings were not isolated.");

        void Reject(string key, JsonNode? value)
        {
            var bad = tuned.DeepClone().AsObject();
            if (value == null) bad.Remove(key);
            else bad[key] = value;
            var before = target.ToJsonString();
            try { Load(bad, target); }
            catch (InvalidDataException) when (before == target.ToJsonString()) { return; }
            throw new Exception($"Invalid glass theme accepted for {key}.");
        }
        Reject("version", 3);
        Reject("glassLook", "default");
        Reject("glassLook", "1");
        Reject("glassLook", null);
        Reject("liquidGlass", null);
        Reject("glassAmount", null);
        foreach (string key in new[] { "glassRoundness", "glassTint", "glassDiffusion" })
        {
            Reject(key, null);
            Reject(key, -1);
            Reject(key, 101);
            Reject(key, 1.5);
            Reject(key, "20");
        }

        var legacy = plain.DeepClone().AsObject();
        legacy["version"] = 1;
        foreach (var key in new[] { "colors", "translucent", "windowOpacity" }) legacy.Remove(key);
        foreach (var theme in new[] { legacy, plain, previous })
        {
            Load(tuned, target);
            Load(theme, target);
            if (!Defaults(target) || (int?)target["glassAmount"] != (theme == previous ? 81 : 70))
                throw new Exception("Legacy theme should restore original glass controls.");
        }
    }
}
