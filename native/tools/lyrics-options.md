# Spicy Lyrics settings in Pear

Reference [710ce3f](https://github.com/Spikerko/spicy-lyrics/tree/710ce3fdce6954acb14423b613cbd900e567ecf8/src/components/ReactComponents/SettingsPanel).
The coverage check inventories the controls in the settings panels, winter options and
[experiment list](https://github.com/Spikerko/spicy-lyrics/blob/710ce3fdce6954acb14423b613cbd900e567ecf8/src/utils/experiments.ts).
A listed control can have different behavior or no counterpart. The numerical tests
cover specific timing and motion functions. They cannot establish pixel equality.

## Lyrics and playback

| Reference keys | Pear behavior |
| --- | --- |
| `rendererVisualStyle`, `minimalLyricsMode` | Spring or Bloom, with optional fading of previous lines. The fixture tests both three and five second thresholds for instrumental gaps. |
| `syllableMerge`, `syllablePace` | Off, All, Even and Held. Test both even letter distribution and timing from the original syllables. |
| `lyricsSize`, `duetLinePadding` | 60–200% in 5% steps. Opposite singers use 15% or 5% inset. Google Sans and native line wrapping affect geometry. |
| `romanizationDisplay` | Under line or Replace for available pronunciation data. Pear also offers Off. |
| `lineHoverBackground`, `showScrollToActive` | Independent hover highlight and return-to-line control. Hiding the button leaves wheel scrolling enabled. |
| `creditsFollowLastLine`, `pinnedCredits` | Follow the last singer or align left. Pin the source, pin all credits or scroll them. A long pinned credit truncates to one line. |
| `playbackOffset` | Global and per-song offsets in Pear use positive for earlier. Negate a Spicy delay to move the text the same way. |
| `seekFadeCompensation` | Seek 300 ms before the clicked line when enabled. Decoder and audio device delays vary. |
| `smoothScrolling`, `scrollLeadEnabled`, `scrollLeadMs` | Smooth follow, independent early scroll toggle and 0–800 ms lead in 10 ms steps. Older saved lead values up to 1000 ms are retained. |
| `staticAutoScroll` | Off by default. Even pacing uses track duration with a manual override. There is no Spotify loudness or vocal-analysis data in Pear. |
| `animationFpsCapEnabled`, `animationFpsCap` | Optional 15–240 fps cap in steps of five. Pear caps animation redraws and leaves input responsive. |
| `backgroundLinePop`, `keepOverlappingLines`, `springLineSpacing` | Bloom backing vocals, held overlapping lines during fade and Spring spacing have separate controls. |
| `refinedCredits`, `romajiAsWritten` | Partial. Native dim credits and supplied romanization. No community author links or Japanese spelling switch. |

## View and host differences

| Reference keys | Pear behavior |
| --- | --- |
| `skipSpicyFont`, `largerCinemaLyrics` | Pear keeps its native font and uses the size slider in sidebar and immersive views. |
| `backgroundStyle`, `backgroundBlur`, `showNpvDynamicBg`, `refinedBackground`, `musicReactiveBackground` | Pear uses its own glass, artwork and backdrop settings. The background effects and composition differ. |
| `npvLyrics`, `hideNpvLyricsWhenUnavailable`, `showNoLyricsNotice`, `showQueueWhenNoLyrics` | Lyrics drawer, empty state and hide-empty option. No automatic Spotify queue fallback. |
| `showVolumeSlider`, `scrubPreview`, `newProgressBarStyling` | Pear player controls and seek preview use its own layout. |
| `motionArtwork`, `motionArtworkBackground`, `motionArtworkPriority`, `motionArtworkOnStage`, `canvasImmersive`, `npvCanvasBackground` | Apple motion cover support depends on the track. No Spotify Canvas or matching priority selector. |
| `viewControlsPosition`, `timelineOutsideMediaContent`, `releaseYearPosition`, `lockedMediaBox`, `playerBelowCover`, `groupedViewControls`, `portraitFullscreen`, `nextUpCard` | Native player, queue, immersive view and responsive layout. These individual host layout flags are absent. |
| `popupLyricsAllowed`, `popupDock`, `removeSpotifyLyricsButton`, `lyricsSkeleton` | No Spotify popup, dock, button replacement or corresponding loading animation. |
| `clearCurrentSongCaches`, `clearStoredLyricsCache`, `clearCurrentSongState` | Reload lyrics, clear lyrics cache and reset song offset in Pear. Different storage and cache scopes. |
| `ttmlReviewerMode`, `developerMode`, `copyBugReport`, `loadStats` | Local TTML import, editor and offline tools. No reviewer account, upstream diagnostics panel or bug-report exporter. |
| `winterSnowWhen`, `winterSnowAmount`, `winterSnowReactsToMusic`, `winterSnowFrost`, `winterSnowAlways`, `winterFrostedLyrics`, `winterClearCache` | No winter overlay or seasonal cache. |
