using System.Text.Json.Nodes;

namespace PearMusic;
internal static class PlaybackTests
{
    public static void Run()
    {
        var session = new Playback();
        var songs = JsonNode.Parse("""{"tracks":[{"id":"1"},{"id":"2"},{"id":"3"}]}""")!.AsObject();
        session.Select(songs);
        var end = new JsonObject { ["ended"] = true };
        var paused = new JsonObject { ["ended"] = true, ["repeat"] = 2 };
        JsonObject? queued = new() { ["id"] = "4" };
        JsonObject? Pop() => Interlocked.Exchange(ref queued, null);
        void Check(JsonObject input, string? expected)
        {
            if ((string?)session.Advance(input, Pop)?["id"] != expected)
                throw new Exception("Unexpected queue or playback order.");
        }
        Check(paused, "1");
        Check(end, "4");
        Check(new() { ["back"] = true }, "1");
        Check(end, "4");
        Check(end, "2");
        Check(end, "3");
        Check(end, null);
        Check(new() { ["repeat"] = 1, ["ended"] = true }, "1");
        session.Select(songs);
        var shuffle = new JsonObject { ["ended"] = true, ["shuffle"] = true };
        var a = session.Advance(shuffle, Pop);
        var b = session.Advance(shuffle, Pop);
        if (a == null || b == null || a == b || (string?)a["id"] == "1" || (string?)b["id"] == "1")
            throw new Exception("Shuffle repeated a song.");
        Check(shuffle, null);
        session.Reset();
        Check(end, null);
    }
}
