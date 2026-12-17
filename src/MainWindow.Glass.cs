// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Controls;
using Avalonia.Automation;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using Avalonia.Threading;
using Bitmap = Avalonia.Media.Imaging.Bitmap;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private bool GlassEnabled => Flag(prefs, "liquidGlass", true);
    private int GlassPercent(string key, int fallback) => (int)Math.Clamp(Num(prefs, key, fallback), 0, 100);
    private GlassLook CurrentGlassLook => Enum.TryParse<GlassLook>(TextOf(prefs, "glassLook"), out var look)
        && Enum.IsDefined(look) ? look : GlassLook.Default;

    private void GlassFrame(Border target, double radius)
    {
        if (!GlassEnabled)
        {
            target.CornerRadius = new(0);
            target.BoxShadow = default;
            if (target == rail) target.BorderThickness = new(0);
            return;
        }
        target.CornerRadius = new(radius * GlassPercent("glassRoundness", Settings.DefaultGlassRoundness) / 50d);
        target.BoxShadow = BoxShadows.Parse("0 5 18 0 #20000000");
        target.BorderThickness = new(1);
        target.BorderBrush = new LinearGradientBrush
        {
            StartPoint = new RelativePoint(.5, 0, RelativeUnit.Relative),
            EndPoint = new RelativePoint(.5, 1, RelativeUnit.Relative),
            GradientStops =
            {
                new GradientStop(Color.Parse(colors.Light ? "#b0ffffff" : "#42ffffff"), 0),
                new GradientStop(Color.Parse(colors.Light ? "#20000000" : "#16ffffff"), 1)
            }
        };
    }

    private readonly Border glassScene = new() { IsHitTestVisible = false };
    private string glassCover = "";
    private System.Numerics.Vector3[]? glassArt;
    private CancellationTokenSource? glassJob;
    private readonly DispatcherTimer glassDelay = new() { Interval = TimeSpan.FromMilliseconds(65) };
    private readonly Dictionary<Border, Bitmap> surfaces = [];
    private readonly SemaphoreSlim glassWorker = new(1, 1);

    private void InitGlass()
    {
        glassDelay.Tick += (_, _) => { glassDelay.Stop(); RenderGlass(); };
        foreach (var border in new[] { frame, footer, rail })
            border.SizeChanged += (_, _) => RefreshGlass();
    }

    private void RefreshGlass()
    {
        glassDelay.Stop();
        glassJob?.Cancel();
        if (closing || !GlassEnabled)
        {
            foreach (var target in surfaces.Keys.ToArray()) ClearSurface(target);
            glassCover = "";
            glassArt = null;
            return;
        }
        glassDelay.Start();
    }

    private void ClearSurface(Border target)
    {
        if (!surfaces.Remove(target, out var old)) return;
        if (target.Background is ImageBrush brush && brush.Source == old) target.Background = null;
        old.Dispose();
    }

    // Navigation rebuilds the controls inside the rail and the player.
    // Their background belongs to the pane, independent of its children.
    private ImageBrush? GlassBrush(Border target) => GlassEnabled && target.Background is ImageBrush brush &&
        surfaces.TryGetValue(target, out var image) && brush.Source == image ? brush : null;

    private async void GlassArtwork(string url)
    {
        if (!GlassEnabled || glassCover == url) return;
        glassCover = url;
        // Keep the previous material while the next cover loads. Painting
        // the procedural fallback first used to flash between album colors.
        System.Numerics.Vector3[]? next = null;
        if (url.Length != 0)
        {
            try
            {
                var art = await covers.Get(url, 120);
                if (closing || !GlassEnabled || glassCover != url) return;
                if (art != null)
                {
                    using var small = art.CreateScaledBitmap(new PixelSize(LiquidGlass.CoverSide, LiquidGlass.CoverSide),
                        BitmapInterpolationMode.HighQuality);
                    next = LiquidGlass.SoftenCover(Pixels(small));
                }
            }
            catch (Exception) { /* The procedural backdrop also works offline. */ }
        }
        if (closing || !GlassEnabled || glassCover != url || glassArt == null && next == null) return;
        glassArt = next;
        RefreshGlass();
    }

    private static unsafe uint[] Pixels(Bitmap bitmap)
    {
        var size = bitmap.PixelSize;
        var pixels = new uint[checked(size.Width * size.Height)];
        // Render targets and decoded covers need not share channel order.
        using var converted = new WriteableBitmap(size, new Vector(96, 96), PixelFormat.Bgra8888, AlphaFormat.Premul);
        using var buffer = converted.Lock();
        bitmap.CopyPixels(buffer, AlphaFormat.Premul);
        for (int y = 0; y < size.Height; y++)
            new ReadOnlySpan<uint>((byte*)buffer.Address + y * buffer.RowBytes, size.Width)
                .CopyTo(pixels.AsSpan(y * size.Width));
        return pixels;
    }

    private unsafe void PaintGlass(Border target, uint[] pixels, int w, int h)
    {
        Bitmap image;
        fixed (uint* ptr = pixels)
            image = new Bitmap(PixelFormat.Bgra8888, AlphaFormat.Unpremul, (nint)ptr,
                new PixelSize(w, h), new Vector(96, 96), w * 4);
        surfaces.TryGetValue(target, out var old);
        RenderOptions.SetBitmapInterpolationMode(target, BitmapInterpolationMode.HighQuality);
        target.Background = new ImageBrush(image)
        {
            Stretch = Stretch.Fill,
            Opacity = target == rail ? SidebarOpacity / 100d : 1
        };
        surfaces[target] = image;
        old?.Dispose();
    }

    private async void RenderGlass()
    {
        if (closing || !GlassEnabled || frame.Bounds.Width < 2 || frame.Bounds.Height < 2) return;
        using var job = glassJob = new CancellationTokenSource();
        try
        {
            var area = frame.Bounds.Size;
            double ratio = Math.Min(.333, 680 / Math.Max(area.Width, area.Height));
            int w = Math.Max(2, (int)Math.Round(area.Width * ratio)), h = Math.Max(2, (int)Math.Round(area.Height * ratio));
            float strength = GlassPercent("glassAmount", 70) / 100f;
            var look = CurrentGlassLook;
            int diffusion = GlassPercent("glassDiffusion", Settings.DefaultGlassDiffusion);
            float tint = GlassPercent("glassTint", Settings.DefaultGlassTint) / 100f;
            bool light = colors.Light;
            uint background = Color.Parse(colors.Background).ToUInt32(), accent = Color.Parse(Accent).ToUInt32();
            var art = glassArt;
            var panels = new List<(Border Target, LiquidGlass.Surface Shape)>();
            void Add(Border target, string color, GlassRole role)
            {
                if (!target.IsEffectivelyVisible || target.Bounds.Width < 2 || target.Bounds.Height < 2 ||
                    target.TranslatePoint(new Point(), frame) is not { } origin) return;
                var size = target.Bounds.Size;
                // Keep fine highlights near display resolution on HiDPI
                // dialogs. The always-visible rail and player stay small.
                bool dialog = role == GlassRole.Popover;
                double desired = dialog ? Math.Max(1.25, RenderScaling * scale) : 1.25;
                int budget = dialog ? 1_600_000 : 720_000;
                double density = Math.Min(desired, Math.Min(3072 / Math.Max(size.Width, size.Height),
                    Math.Sqrt(budget / (size.Width * size.Height))));
                int pw = Math.Max(2, (int)(size.Width * density)), ph = Math.Max(2, (int)(size.Height * density));
                double radius = Math.Min(target.CornerRadius.TopLeft, Math.Min(size.Width, size.Height) / 2);
                panels.Add((target, new(pw, ph, (float)(radius * density),
                    new((float)(origin.X * ratio), (float)(origin.Y * ratio)),
                    new((float)(size.Width * ratio), (float)(size.Height * ratio)),
                    Color.Parse(color).ToUInt32(), strength, light, role, look, diffusion, accent, tint)));
            }
            Add(rail, colors.Sidebar, GlassRole.Regular);
            Add(footer, colors.Player, GlassRole.Dock);
            Border? modal = overlay.IsVisible && overlay.Children.Count == 1 ? overlay.Children[0] as Border : null;
            uint[]? under = null;
            if (modal != null)
            {
                Add(modal, colors.Panel, GlassRole.Popover);
                // The overlay is a sibling of frame. Never sample another
                // window or the dialog itself, even during a resize.
                try
                {
                    using var snapshot = new RenderTargetBitmap(new PixelSize(w,h), new Vector(96 * ratio, 96 * ratio));
                    snapshot.Render(frame);
                    under = Pixels(snapshot);
                }
                catch (Exception) { /* Software backends may lack readback. */ }
            }
            var token = job.Token;
            // Never overlap GL contexts while resizing. A canceled refresh
            // leaves the previous brushes visible until a whole batch is ready.
            await glassWorker.WaitAsync(token);
            uint[] field;
            List<uint[]> panes;
            try
            {
                (field, panes) = await Task.Run(() =>
                {
                    var field = LiquidGlass.Backdrop(w, h, background, accent, art, strength);
                    var backdrop = new LiquidGlass(w, h, field);
                    LiquidGlass? dialog = null;
                    List<uint[]> Draw(GlassDevice? device)
                    {
                        var images = new List<uint[]>(panels.Count);
                        foreach (var panel in panels)
                        {
                            var glass = backdrop;
                            if (panel.Target == modal && under != null)
                                glass = dialog ??= LiquidGlass.DialogBackdrop(w, h, under, panel.Shape.Tint, ratio, token);
                            images.Add(glass.Render(panel.Shape, token, device));
                        }
                        return images;
                    }

                    token.ThrowIfCancellationRequested();
                    try
                    {
                        using var device = new GlassDevice();
                        return (field, Draw(device));
                    }
                    catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException
                        or PlatformNotSupportedException or InvalidOperationException)
                    {
                        System.Diagnostics.Trace.WriteLine($"Liquid Ass using software fallback: {ex.Message}");
                        return (field, Draw(null));
                    }
                }, token);
            }
            finally { glassWorker.Release(); }
            if (job.IsCancellationRequested || closing) return;
            PaintGlass(glassScene, field, w, h);
            glassScene.Opacity = (Translucent && CanBlend ? WindowFill / 100d : 1) * .88;
            for (int i = 0; i < panels.Count; i++)
            {
                var (target, shape) = panels[i];
                PaintGlass(target, panes[i], shape.Width, shape.Height);
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception) { if (!closing) Toast("Liquid Ass unavailable on this display. Using the theme colors."); }
        finally { if (glassJob == job) glassJob = null; }
    }

    private Control GlassControls()
    {
        var toggle = StyledToggle("Liquid Ass", GlassEnabled);
        void Persist()
        {
            if (!Settings.Write(prefs)) Toast("Couldn’t save the glass settings.");
        }

        Grid Adjustment(string label, string key, int fallback, out Slider control)
        {
            var slider = control = DeckSlider("Liquid Ass " + label);
            slider.Maximum = 100;
            slider.TickFrequency = slider.SmallChange = 5;
            slider.IsSnapToTickEnabled = true;
            slider.Value = GlassPercent(key, fallback);
            var value = Txt($"{slider.Value}%", 13, colors.Muted);
            value.TextAlignment = TextAlignment.Right;
            slider.ValueChanged += (_, _) =>
            {
                prefs[key] = (int)slider.Value;
                value.Text = $"{slider.Value}%";
                if (key == "glassRoundness")
                {
                    GlassFrame(rail, 23);
                    GlassFrame(footer, mini ? 19 : 28);
                }
                RefreshGlass();
            };
            slider.PointerCaptureLost += (_, _) => Persist();
            slider.LostFocus += (_, _) => Persist();
            return Line("104,*,44", Txt(label), slider, value);
        }

        var intensity = Adjustment("Intensity", "glassAmount", 70, out var amount);
        var advanced = Col(10,
            Adjustment("Diffusion", "glassDiffusion", Settings.DefaultGlassDiffusion, out var diffusion),
            Adjustment("Accent tint", "glassTint", Settings.DefaultGlassTint, out var tint),
            Adjustment("Roundness", "glassRoundness", Settings.DefaultGlassRoundness, out var roundness));
        advanced.IsVisible = false;
        var styles = new (GlassLook Look, string Name, int Blur, string Description)[]
        {
            (GlassLook.Default, "Regular", Settings.DefaultGlassDiffusion, "Soft glass that picks up album colors"),
            (GlassLook.Clear, "Clear", 20, "See more of the background"),
            (GlassLook.Frosted, "Frosted", 85, "Soften detail behind the controls"),
            (GlassLook.Vivid, "Vivid", 45, "Bring out the colors of the artwork"),
            (GlassLook.Crystal, "Crystal", 0, "Sharp reflections with prismatic edges")
        };
        var buttons = new List<Button>();
        void Highlight()
        {
            for (int i = 0; i < styles.Length; i++)
            {
                var selected = CurrentGlassLook == styles[i].Look;
                var button = buttons[i];
                button.Content = Txt(styles[i].Name, 13, selected ? "on-accent" : colors.Text, selected);
                button.Background = selected ? Ink(Accent) : Brushes.Transparent;
                button.Resources["ButtonBackgroundPointerOver"] = selected ? Ink(Accent) : OverlayInk(0x21);
                button.Resources["ButtonBackgroundPressed"] = selected ? Ink(Accent) : OverlayInk(0x32);
                AutomationProperties.SetName(button, styles[i].Name + (selected ? ", selected" : ""));
            }
        }
        void Select(GlassLook look, int blur)
        {
            prefs["glassLook"] = look.ToString();
            diffusion.Value = blur;
            Highlight();
            RefreshGlass();
            Persist();
        }
        foreach (var style in styles)
        {
            var button = Btn("", () => Select(style.Look, style.Blur), hint: style.Description);
            button.Height = 32;
            button.MinWidth = 0;
            button.Padding = new(2, 0);
            button.CornerRadius = new(16);
            button.HorizontalAlignment = Avalonia.Layout.HorizontalAlignment.Stretch;
            buttons.Add(button);
        }
        Highlight();
        var options = Line("*,*,*,*,*", buttons.ToArray());
        options.ColumnSpacing = 2;
        var picker = new Border { CornerRadius = new(20), Background = OverlayInk(0x14), Padding = new(4), Child = options };
        var detail = Txt("Fine tune", 14, Accent, true);
        var more = Btn("", () =>
        {
            advanced.IsVisible = !advanced.IsVisible;
            detail.Text = advanced.IsVisible ? "Show less" : "Fine tune";
        }, hint: "Show or hide glass adjustments");
        more.Content = detail;
        more.Padding = new(0);
        var reset = Btn("Reset", () =>
        {
            amount.Value = 70;
            tint.Value = Settings.DefaultGlassTint;
            roundness.Value = Settings.DefaultGlassRoundness;
            Select(GlassLook.Default, Settings.DefaultGlassDiffusion);
        }, hint: "Restore the default glass look");
        var controls = Col(8, picker, intensity, Line("Auto,*,Auto", more, new Border(), reset), advanced);
        controls.IsVisible = GlassEnabled;
        toggle.IsCheckedChanged += (_, _) =>
        {
            prefs["liquidGlass"] = toggle.IsChecked == true;
            controls.IsVisible = GlassEnabled;
            Persist();
            Sidebar(); Toolbar(); BuildDeck(); UpdatePlayback(); RefreshGlass();
        };
        return Col(6, Line("*,Auto", Txt("Liquid Ass", 15, bold: true), toggle), controls);
    }
}
