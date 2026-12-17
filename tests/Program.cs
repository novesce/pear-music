using PearMusic;

if (args is ["--check-cider", _, ..])
{
    foreach (var archive in args.Skip(1)) await CiderSmoke.Check(archive);
    return;
}

if (args is ["--check-surfaces"])
{
    await PlayerSurfaceTests.Run();
    return;
}

if (args is ["--check-glass", ..])
{
    if (args.Length != 2) throw new ArgumentException("Expected --check-glass <fixture-directory>.");
    GlassParity.Run(args[1]);
    return;
}

LegacyDataTests.Run();
LibraryTests.Run();
FavoriteSongsTests.Run();
ImpulseResponseTests.Run();
PlayerOutputTests.Run();
ThemeTests.Run();
GlassTests.Run();
AppleCollectionTests.Run();
AppleCredentialsTests.Run();
AppleConsentTests.Run().GetAwaiter().GetResult();
AppleApiTests.Run().GetAwaiter().GetResult();
AppleSessionTests.Run().GetAwaiter().GetResult();
RoomTests.Run().GetAwaiter().GetResult();
StudioTests.Run();
AutoMixTests.Run();
HeadphoneSceneTests.Run();
ListeningTests.Run();
CommunityLyricsTests.Run();
AtmosTrackTests.Run().GetAwaiter().GetResult();
VariantTests.Run().GetAwaiter().GetResult();
PluginItemTests.Run().GetAwaiter().GetResult();
LastFmTests.Run();
PluginTests.Run();
CiderPackageTests.Run();
CiderStoreTests.Run();
CiderRuntimeTests.Run().GetAwaiter().GetResult();
AirPlayTests.Run();
GoogleCastTests.Run();
CastRelayTests.Run().GetAwaiter().GetResult();
AppleSaveTests.Run().GetAwaiter().GetResult();
ApplePlaylistsTests.Run().GetAwaiter().GetResult();
AppleApiCollectionsTests.Run().GetAwaiter().GetResult();
CatalogTests.Run();
ArtworkCacheTests.Run().GetAwaiter().GetResult();
CatalogLinkTests.Run();
DownloadSourcesTests.Run();
DownloadNameTests.Run();
ProgressiveAudioTests.Run().GetAwaiter().GetResult();
LosslessTrackTests.Run().GetAwaiter().GetResult();
StreamPlayerTests.Run().GetAwaiter().GetResult();
MediaTests.Run().GetAwaiter().GetResult();
PlaybackTests.Run();
await PlaybackEngineTests.Run();
FirefoxRuntimeTests.Run();
await PlayerSurfaceTests.Run();
GeckoInstallerTests.Run();
GeckoScheduleTests.Run();
SignInTests.Run();
FlacEncoderTests.Run();
DownloadsTests.Run().GetAwaiter().GetResult();
DiscordTests.Run();
Console.WriteLine("Pear Music checks passed.");
