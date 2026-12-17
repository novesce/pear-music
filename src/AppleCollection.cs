// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

// Cloud views have independent cursors. None of this data is written to
// Pear's local favorites, and ending the account session clears all lists.
internal sealed class AppleCollection
{
    public List<JsonObject> Songs { get; } = [];
    public bool Loaded { get; private set; }
    public int? NextOffset { get; private set; }
    public string Error { get; private set; } = "";
    public string Warning { get; private set; } = "";
    public int RequestOffset { get; private set; }

    public void Clear()
    {
        Songs.Clear();
        Loaded = false;
        NextOffset = null;
        Error = Warning = "";
        RequestOffset = 0;
    }

    public void Begin(bool more)
    {
        RequestOffset = more ? NextOffset ?? 0 : 0;
        Error = "";
    }

    public void Receive(JsonObject result)
    {
        Error = (string?)result["error"] ?? "";
        if (Error.Length > 0) return;
        if (result["songs"] is not JsonArray songs)
        {
            Error = "Apple Music returned an incomplete song list. Try again.";
            return;
        }
        Loaded = true;
        if (RequestOffset == 0) Songs.Clear();
        Songs.AddRange(songs.OfType<JsonObject>());
        Warning = (string?)result["warning"] ?? "";
        NextOffset = null;
        if ((bool?)result["more"] != true) return;
        if (result["nextOffset"] is JsonValue next && next.TryGetValue<int>(out int offset) && offset > RequestOffset)
            NextOffset = offset;
        else
            Warning = "Apple Music didn’t provide a valid next page. Refresh to try again.";
    }
}
