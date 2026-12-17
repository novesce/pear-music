// SPDX-License-Identifier: GPL-3.0-only
namespace PearMusic;

// Pure transport decisions shared by the desktop and the behavior harness.
internal static class MixPlan
{
    internal static int Window(int seconds, double duration, double position, double speed)
    {
        if (!double.IsFinite(duration) || duration < 3 || !double.IsFinite(position) ||
            position < 0 || position >= duration || speed is not (>= .5 and <= 2)) return 0;
        double length = Math.Min(Math.Clamp(seconds, 1, 10), Math.Min(duration / 3, duration - position) / speed);
        return length < .5 ? 0 : (int)(length * 1000);
    }

    internal static bool Due(int seconds, double duration, double position, double speed) =>
        Window(seconds, duration, position, speed) > 0 &&
        duration - position <= Math.Min(duration / 3, (Math.Clamp(seconds, 1, 10) + .25) * speed);

    internal static MixAction Stream(bool eligible, string current, string next, string kind, int repeat,
        bool enabled)
    {
        if (!eligible || !enabled || current.Length == 0 || next.Length == 0 || current == next ||
            kind == "music-video" || repeat == 2)
            return MixAction.Direct;
        return MixAction.Echo;
    }
}
