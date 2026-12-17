// SPDX-License-Identifier: GPL-3.0-only
using Avalonia;
using Avalonia.Automation;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;

namespace PearMusic;

internal sealed partial class MainWindow
{
    private sealed class StudioPlot(int[] gains, IBrush accent) : Control
    {
        public double[] Spectrum = [];
        public override void Render(DrawingContext context)
        {
            double w = Bounds.Width, h = Bounds.Height;
            var grid = new Pen(Ink("#22ffffff"));
            var stroke = new Pen(accent, 2);
            context.FillRectangle(Ink("#111016"), new Rect(0, 0, w, h));
            for (int i = 1; i < 4; i++) context.DrawLine(grid, new(0, i * h / 4), new(w, i * h / 4));
            var fill = Ink("#669b91ee");
            for (int i = 0; i < Spectrum.Length; i++)
            {
                double step = w / Spectrum.Length, bar = Spectrum[i] * h;
                context.FillRectangle(fill, new Rect(i * step + 1, h - bar, Math.Max(0, step - 2), bar));
            }
            Point Curve(double x) => new(x * w, h * (.5 - Studio.Curve(gains, x * Studio.Bands - .5) / 24));
            var start = Curve(0);
            for (int i = 1; i <= 160; ++i)
            {
                var end = Curve(i / 160d);
                context.DrawLine(stroke, start, end);
                start = end;
            }
        }
    }

    private void OpenStudio()
    {
        var gains = Studio.Settings(spatial.Selected);
        var plot = new StudioPlot(gains, Ink(Accent)) { Height = 95 };
        var slopes = new Grid { ColumnDefinitions = new ColumnDefinitions("*,*,*,*,*,*,*,*,*,*") };
        var sliders = new Slider[Studio.Bands];
        string[] labels = ["31", "63", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"];
        for (int i = 0; i < sliders.Length; ++i)
        {
            int band = i;
            var slider = sliders[i] = new Slider
            {
                Orientation = Orientation.Vertical, Height = 135, Minimum = -9, Maximum = 9, Value = gains[i],
                TickFrequency = 1, IsSnapToTickEnabled = true, SmallChange = 1, LargeChange = 3,
                Foreground = Ink(Accent), HorizontalAlignment = HorizontalAlignment.Center
            };
            AutomationProperties.SetName(slider, $"{Studio.Frequency(i):0.#} Hz gain in dB");
            var label = Txt(labels[i], 13);
            var level = Txt(gains[i].ToString("+0;-0;0"), 13, Accent, true);
            label.HorizontalAlignment = level.HorizontalAlignment = HorizontalAlignment.Center;
            slider.ValueChanged += (_, _) =>
            {
                gains[band] = (int)Math.Round(slider.Value);
                level.Text = gains[band].ToString("+0;-0;0");
                plot.InvalidateVisual();
            };
            var strip = Col(4, level, slider, label);
            Grid.SetColumn(strip, i);
            slopes.Children.Add(strip);
        }
        Button Preset(string name, params int[] values) => Btn(name, () =>
        {
            for (int i = 0; i < sliders.Length; ++i) sliders[i].Value = values.Length == 0 ? 0 : values[i];
        });
        var note = PageNote("", size: 13);
        bool importing = false, closedStudio = false;
        CancellationTokenSource? session = null;
        Button apply = null!, bypass = null!, meter = null!;
        apply = Btn("Apply EQ", Apply, "sound", true);
        bypass = Btn("Bypass", () => SelectImpulse(""));
        meter = Btn("Live spectrum", ToggleSpectrum);
        var panel = Col(14,
            Line("*,Auto", DisplayText("studio", 30), Btn("", CloseDialog, "close", hint: "Close studio")),
            Line("*,Auto", Caption("Equalizer   ·   ±9 dB", Accent), meter),
            plot, slopes,
            Row(4, Preset("Flat"), Preset("Warm", 3, 3, 2, 1, 0, 0, 0, 0, -1, -1),
                Preset("Clarity", 0, 0, -1, -2, 0, 1, 2, 2, 1, 0),
                Preset("Deep bass", 6, 5, 3, 0, -1, 0, 1, 0, 0, 0),
                Preset("Vocal", -3, -2, -1, 0, 2, 3, 3, 1, 0, -1)),
            PageNote("The curve shows relative gain. Apply saves this setting as a stereo effect and replaces the current effect for Pear playback. Live spectrum shows the signal entering the effect.", size: 13),
            Line("*,Auto,Auto", note, bypass, apply));
        panel.AttachedToVisualTree += (_, _) =>
        {
            spatialChanged += Refresh;
            PropertyChanged += Visibility;
            Refresh();
        };
        panel.DetachedFromVisualTree += (_, _) =>
        {
            closedStudio = true;
            spatialChanged -= Refresh;
            PropertyChanged -= Visibility;
            StopSpectrum();
        };
        Dialog(new ScrollViewer { Content = panel }, 680);

        void Visibility(object? sender, AvaloniaPropertyChangedEventArgs e)
        {
            if (session != null && (!IsVisible || WindowState == WindowState.Minimized)) { StopSpectrum(); Refresh(); }
        }

        void StopSpectrum()
        {
            session?.Cancel();
            session = null;
            plot.Spectrum = [];
            plot.InvalidateVisual();
        }

        void Refresh()
        {
            bool ready = !importing && !spatialBusy;
            if (!ready || spatial.Selected == "") StopSpectrum();
            meter.IsEnabled = ready && spatial.Selected != "";
            meter.Content = Txt(session != null ? "Stop spectrum" : "Live spectrum", 14, bold: true);
            apply.IsEnabled = ready;
            bypass.IsEnabled = ready && spatial.Selected != "";
            note.Text = !ready ? "Preparing effect…" : spatial.Selected == "" ? "Apply an effect to enable the spectrum." :
                session != null ? "Monitoring Pear only" : "Active · " + Path.GetFileNameWithoutExtension(spatial.Selected).Replace('_', ' ');
        }

        async void Apply()
        {
            if (spatialBusy || importing) return;
            importing = true;
            Refresh();
            try
            {
                string name = await Studio.Import((int[])gains.Clone());
                if (!closing && !closedStudio && !spatialBusy) SelectImpulse(name);
            }
            catch (Exception) { if (!closing) Toast("Couldn’t save the equalizer. Check your Pear effects folder."); }
            finally { importing = false; if (!closedStudio) Refresh(); }
        }

        async void ToggleSpectrum()
        {
            if (session != null) { StopSpectrum(); Refresh(); return; }
            if (closedStudio || spatialBusy || closing || spatial.Selected == "") return;
            using var job = new CancellationTokenSource();
            session = job;
            Refresh();
            try
            {
                await StudioMonitor.Listen(spatial.StudioMonitor, frame => Dispatcher.UIThread.Post(() =>
                {
                    if (job != session) return;
                    plot.Spectrum = frame;
                    plot.InvalidateVisual();
                }), job.Token);
            }
            catch (Exception)
            {
                if (session == job && !closing) Toast("Live spectrum unavailable. Check the Pear effect and PipeWire tools.");
            }
            finally { if (session == job) { StopSpectrum(); Refresh(); } }
        }
    }
}
