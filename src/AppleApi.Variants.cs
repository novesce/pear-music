// SPDX-License-Identifier: GPL-3.0-only
using System.Text.Json.Nodes;

namespace PearMusic;

internal sealed partial class AppleApi
{
    // Catalog availability describes this exact release in one storefront.
    // It says nothing about the stream selected by the player's decoder.
    private static readonly (string Key, string Label)[] VariantLabels =
    [
        ("dolby-atmos", "Dolby Atmos"), ("dolby-audio", "Dolby Audio"),
        ("hi-res-lossless", "Hi-Res Lossless"), ("lossless", "Lossless"), ("lossy-stereo", "Lossy stereo")
    ];

    internal async Task<(string Market, string[] Labels)> AudioVariants(string id, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (!IsSongNumber(id)) throw new ArgumentException("Choose a catalog song.");
        string market = Personal ? await Storefront(token) : CatalogMarket;
        if (!MarketCode(market)) throw new ArgumentException("Choose a catalog region.");
        // The direct API needs a user token for the storefront, never for the catalog read.
        var page = await SendAsync(HttpMethod.Get, $"/v1/catalog/{market}/songs?ids={id}&extend=audioVariants", false, token);
        token.ThrowIfCancellationRequested();
        if (page["next"] != null || page["data"] is not JsonArray data || data.Count > 1)
            throw new InvalidDataException();
        if (data.Count == 0) return (market, []);
        if (data[0] is not JsonObject row || CollectionString(row["type"]) != "songs" || CollectionString(row["id"]) != id)
            throw new InvalidDataException();
        if (row["attributes"] is not JsonObject attributes || attributes["audioVariants"] == null) return (market, []);
        if (attributes["audioVariants"] is not JsonArray { Count: <= 32 } values) throw new InvalidDataException();
        var labels = VariantLabels.Where(pair => values.Any(v => CollectionString(v) == pair.Key))
            .Select(pair => pair.Label).ToArray();
        return (market, labels);
    }
}
