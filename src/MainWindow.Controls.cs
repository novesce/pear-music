// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using PathShape = Avalonia.Controls.Shapes.Path;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private static string TextOf(JsonNode? obj, string key, string fallback = "") =>
        obj?[key] is JsonValue v && v.TryGetValue<string>(out var s) ? s : fallback;
    private static bool Flag(JsonNode? obj, string key, bool fallback = false) =>
        obj?[key] is JsonValue v && v.TryGetValue<bool>(out var b) ? b : fallback;
    private static double Num(JsonNode? obj, string key, double fallback = 0) =>
        obj?[key] is JsonValue v && v.GetValueKind() == System.Text.Json.JsonValueKind.Number &&
        double.TryParse(v.ToString(), System.Globalization.CultureInfo.InvariantCulture, out double n) && double.IsFinite(n) ? n : fallback;
    private static string TimeText(double seconds) => $"{(int)seconds / 60}:{(int)seconds % 60:D2}";
    private static List<JsonObject> Items(JsonNode? node) => node is JsonArray a ? a.OfType<JsonObject>().ToList() : [];
    private static IBrush Ink(string color) => Brush.Parse(color);
    private static StackPanel Col(double spacing, params Control[] items) => Stack(Orientation.Vertical, spacing, items);
    private static StackPanel Row(double spacing, params Control[] items) => Stack(Orientation.Horizontal, spacing, items);
    private static StackPanel Stack(Orientation direction, double spacing, Control[] items)
    {
        var s = new StackPanel { Orientation = direction, Spacing = spacing };
        foreach (var item in items) s.Children.Add(item);
        return s;
    }
    private static Grid Line(string columns, params Control[] items)
    {
        var line = new Grid { ColumnDefinitions = new ColumnDefinitions(columns), ColumnSpacing = 12 };
        for (int i = 0; i < items.Length; i++)
        {
            Grid.SetColumn(items[i], i);
            items[i].VerticalAlignment = VerticalAlignment.Center;
            line.Children.Add(items[i]);
        }
        return line;
    }
    private static Grid Rows(string rows, params Control[] items)
    {
        var grid = new Grid { RowDefinitions = new RowDefinitions(rows) };
        for (int i = 0; i < items.Length; i++) { Grid.SetRow(items[i], i); grid.Children.Add(items[i]); }
        return grid;
    }

    private IBrush OverlayInk(byte alpha) => new SolidColorBrush(
        colors.Light ? Color.FromArgb(alpha, 0, 0, 0) : Color.FromArgb(alpha, 255, 255, 255));

    // Existing views use the original palette as semantic text styles.
    // Preserve those individual shades until a custom palette is applied.
    private IBrush ContentInk(string role)
    {
        if (role == "on-accent")
            return Ink(Accent == ThemeColors.Pear ? "#1c290d" : ThemeColors.On(Accent));
        if (role == Accent || colors == ThemeColors.Default) return Ink(role);
        return Ink(role switch
        {
            "#92e6bf" => colors.Light ? "#186e47" : role,
            "#ffb3b9" or "#ffbcab" => colors.Light ? "#af3648" : role,
            "#ffffff" or "#f8f4fb" or "#f9f4ff" or "#fcf8ff" or "#faf9fb" or "#eee8f4"
                or "#f6f3fa" or "#faf8fc" or "#e1dce8" or "#e7e3eb" or "#eae6ed" or "#ebe7ee"
                or "#d3d0d8" or "#f5f2f6" => colors.Text,
            _ => colors.Muted
        });
    }

    private TextBlock Txt(string text, double size = 14, string color = "#f8f4fb", bool bold = false) => new()
    {
        Text = text,
        FontSize = size,
        Foreground = ContentInk(color),
        TextTrimming = TextTrimming.CharacterEllipsis,
        FontWeight = bold ? (size >= 21 ? FontWeight.Bold : FontWeight.SemiBold) : FontWeight.Normal,
        LetterSpacing = size > 23 ? -0.7 : 0,
        VerticalAlignment = VerticalAlignment.Center
    };
    private TextBlock DisplayText(string text, double size, string color = "#faf9fb")
    {
        var label = Txt(text, size, color);
        label.FontWeight = GlassEnabled ? FontWeight.SemiBold : FontWeight.Light;
        label.LetterSpacing = GlassEnabled ? 0 : -size * .02;
        return label;
    }
    private TextBlock Caption(string text, string color = "#aaa5af")
    {
        var label = Txt(text.ToUpperInvariant(), 11, color, true);
        label.LetterSpacing = 1.65;
        return label;
    }
    private Border Card(Control content, string color = "#19181e", double padding = 18) => new()
    {
        Background = Ink(colors == ThemeColors.Default ? color : colors.Panel),
        CornerRadius = new(GlassEnabled ? 18 : 4),
        Padding = new(padding),
        Child = content
    };
    private TextBox Input(string placeholder) => new()
    {
        Watermark = placeholder,
        CornerRadius = new(GlassEnabled ? 12 : 4),
        MinHeight = 42,
        Padding = new(13, 8),
        VerticalContentAlignment = VerticalAlignment.Center,
        Background = Ink(colors.Panel),
        BorderThickness = new(1),
        BorderBrush = Ink("#37353d"),
        Foreground = ContentInk("#fcf8ff")
    };
    private readonly Dictionary<string, Geometry> shapes = [];
    private new Control Icon(string glyph, double size = 20, string color = "#eee8f4", bool filled = false, bool fixedColor = false)
    {
        if (!shapes.TryGetValue(glyph, out var shape))
            shapes[glyph] = shape = Geometry.Parse(Paths.GetValueOrDefault(glyph, Paths["music"]));
        var ink = fixedColor ? Ink(color) : ContentInk(color);
        var path = new PathShape
        {
            Data = shape,
            Stroke = ink,
            StrokeThickness = 1.7,
            StrokeLineCap = PenLineCap.Round,
            StrokeJoin = PenLineJoin.Round,
            Fill = filled || glyph is "play" or "pause" or "next" or "previous" or "sparkle" ? ink : null
        };
        return new Viewbox
        {
            Width = size,
            Height = size,
            IsHitTestVisible = false,
            VerticalAlignment = VerticalAlignment.Center,
            Child = new Canvas { Width = 24, Height = 24, Children = { path } }
        };
    }
    private Button Btn(string text, Action click, string glyph = "", bool primary = false, string hint = "")
    {
        string color = primary ? "on-accent" : "#eee8f4";
        var content = Row(9);
        if (glyph != "") content.Children.Add(Icon(glyph, 18, color));
        if (text != "") content.Children.Add(Txt(text, 14, color, true));
        var button = new Button
        {
            Content = content,
            CornerRadius = new(GlassEnabled ? 20 : 4),
            Height = 39,
            Padding = text == "" ? new(8) : new(15, 6),
            MinWidth = 37,
            Background = primary ? Ink(Accent) : Brushes.Transparent,
            Foreground = ContentInk(color),
            BorderThickness = new(0),
            Cursor = Hand,
            VerticalAlignment = VerticalAlignment.Center,
            HorizontalContentAlignment = HorizontalAlignment.Center,
            VerticalContentAlignment = VerticalAlignment.Center
        };
        if (primary)
        {
            button.Resources["ButtonBackgroundPointerOver"] = Ink(Accent == ThemeColors.Pear ? "#eaff9e" : Accent);
            button.Resources["ButtonBackgroundPressed"] = Ink(Accent == ThemeColors.Pear ? "#b3df46" : Accent);
        }
        button.Click += (_, e) => { e.Handled = true; click(); };
        AutomationProperties.SetName(button, hint != "" ? hint : text);
        if (hint != "") ToolTip.SetTip(button, hint);
        return button;
    }
    private static readonly Avalonia.Input.Cursor Hand = new(Avalonia.Input.StandardCursorType.Hand);
    private readonly Grid overlay = new() { IsVisible = false, Background = Ink("#aa090610") };
    private readonly Border banner = new()
    {
        IsVisible = false,
        HorizontalAlignment = HorizontalAlignment.Center,
        VerticalAlignment = VerticalAlignment.Bottom,
        Margin = new(16, 16, 16, 115),
        MaxWidth = 660,
        Padding = new(20, 12),
        Background = Ink("#f527252d"),
        BorderBrush = Ink("#514d5a"),
        BorderThickness = new(1),
        CornerRadius = new(5)
    };
    private readonly DispatcherTimer fade = new() { Interval = TimeSpan.FromSeconds(5) };
    private void Toast(string message)
    {
        if (closing || string.IsNullOrWhiteSpace(message)) return;
        var label = Txt(message, 14, bold: true);
        label.TextWrapping = TextWrapping.Wrap;
        banner.Child = label; banner.IsVisible = true;
        fade.Stop(); fade.Start();
    }
    private void Dialog(Control body, double width = 520)
    {
        if (mini) Mini();
        CloseDialog();
        var card = Card(body, "#fa1b1a20", 24);
        card.Width = width;
        card.MaxHeight = Math.Max(440, Bounds.Height / scale - 40);
        card.HorizontalAlignment = HorizontalAlignment.Center;
        card.VerticalAlignment = VerticalAlignment.Center;
        card.BorderThickness = new(1); card.BorderBrush = Ink("#46434c");
        card.CornerRadius = new(GlassEnabled ? 26 : 6);
        if (GlassEnabled)
        {
            GlassFrame(card, 26);
            card.SizeChanged += (_, _) => RefreshGlass();
            RefreshGlass();
        }
        overlay.Children.Add(card); overlay.IsVisible = true;
        frame.IsEnabled = false;
        SetFocus(body);
    }
    private static void SetFocus(Control body)
    {
        Dispatcher.UIThread.Post(() =>
        {
            var fields = Avalonia.VisualTree.VisualExtensions.GetVisualDescendants(body).OfType<TextBox>();
            fields.FirstOrDefault(x => x.IsEffectivelyVisible && x.IsEnabled)?.Focus();
        }, DispatcherPriority.Loaded);
    }
    private void CloseDialog()
    {
        if (GlassEnabled && overlay.IsVisible && overlay.Children.FirstOrDefault() is Border modal)
        {
            ClearSurface(modal);
            RefreshGlass();
        }
        overlay.IsVisible = false; overlay.Children.Clear(); frame.IsEnabled = true;
    }

    private static readonly HttpClient pictures = new(new SocketsHttpHandler
    {
        AllowAutoRedirect = false,
        UseCookies = false,
        MaxConnectionsPerServer = 6
    })
    {
        DefaultRequestVersion = System.Net.HttpVersion.Version20,
        Timeout = TimeSpan.FromSeconds(12),
        MaxResponseContentBufferSize = 4 * 1024 * 1024
    };
    private readonly ArtworkCache<Bitmap> covers = new(pictures, Catalog.CacheDirectory(),
        (bytes, width) => Bitmap.DecodeToWidth(new MemoryStream(bytes), width, BitmapInterpolationMode.MediumQuality));
    private Border Cover(string url, double size, bool panorama = false, bool chart = false)
    {
        var box = Card(Icon("music", Math.Min(size / 2, 32), Accent), "#28252d", 0);
        box.Width = box.Height = size;
        box.CornerRadius = new(GlassEnabled ? Math.Clamp(size / 7, 6, 14) : 1);
        box.ClipToBounds = true;
        if (url.Length == 0) return box;
        var resolution = size < 80 ? 120 : size > 500 ? 1200 : size > 180 ? 500 : 320;
        // A WrapPanel may attach an entire collection. Limit requests to the
        // visible area and one nearby row so it doesn't block the next page.
        var placeholder = box.Background;
        bool nearby = false, loading = false;
        box.EffectiveViewportChanged += Visible;
        async void Visible(object? sender, EffectiveViewportChangedEventArgs args)
        {
            var view = args.EffectiveViewport;
            var bounds = new Rect(box.Bounds.Size);
            // Retain a small margin on the way out. A long scroll must not
            // leave every bitmap pinned by a brush after cache eviction.
            bool visible = view.Width > 0 && view.Height > 0 && view.Intersects(bounds.Inflate(nearby ? 360 : 120));
            if (nearby == visible) return;
            nearby = visible;
            if (!nearby)
            {
                if (box.Background is ImageBrush)
                {
                    box.Background = placeholder;
                    box.Child = Icon("music", Math.Min(size / 2, 32), Accent);
                }
                return;
            }
            if (loading || box.Background is ImageBrush) return;
            loading = true;
            var bitmap = await covers.Get(url, resolution, chart);
            loading = false;
            if (bitmap == null || closing || !nearby) return;
            box.Background = new ImageBrush(bitmap)
            {
                Stretch = Stretch.UniformToFill,
                AlignmentY = panorama ? AlignmentY.Top : AlignmentY.Center,
                SourceRect = panorama ? new RelativeRect(0, .08, 1, .92, RelativeUnit.Relative) : RelativeRect.Fill
            };
            box.Child = null;
        }
        return box;
    }
}
