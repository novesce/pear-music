# Pear Music — Design System & Editorial Research

Pear Music's native interface pairs **Japanese editorial print discipline** with **restrained Liquid Glass** on floating controls, following Novesce's design mandate.

## Primary Japanese Editorial References

Research across primary Japanese editorial web design institutions informed our grid, typography, whitespace (*Ma*), surface hierarchy, and restraint:

| Institution / Publication | What We Borrowed |
| --- | --- |
| **Nippon Design Center** (`ndc.co.jp`) | Strict structural grids, unadorned monochrome ink surfaces, single decisive vermilion/hanko accent marks, zero decorative clutter. |
| **21_21 DESIGN SIGHT** (`2121designsight.jp`) | Generous horizontal and vertical margins (*Ma*), crisp architectural hairline dividers between exhibition blocks, flat typographic authority over ornamental borders. |
| **Casa BRUTUS** (`casabrutus.com`) | Editorial section numbering (`01`, `02`, ...), `N°` captions (`N° 01 · Japan`), high-contrast title-to-metadata hierarchy. |
| **MUJI** (`muji.com/jp`) | Neutral, material-honest planes (`Sumi` dark ink and `Washi` warm paper) where artwork provides the primary color energy. |
| **D&DEPARTMENT** (`d-department.com`) | Utilitarian catalog tables with clear column headers, hairline row dividers, and tabular indices (`01`, `02`, ...). |
| **Tokyo Art Beat** (`tokyoartbeat.com`) | Compact, scannable typographic metadata badges (codec, bitrate, sample rate) framed with `1px` hairlines instead of saturated SaaS pills. |
| **Takram** (`takram.com`) | Quiet, disciplined motion and precision-crafted interactive controls that respond cleanly without gratuitous bounce or glow. |
| **BRUTUS** (`brutus.jp`) | Confident display headlines balanced by calm, legible secondary copy and strict horizontal alignment. |
| **IDEA Magazine** (`idea-mag.com`) | Print-first typographic rhythm, tabular numerals (`tnum`), crisp index/issue numbering, and strict vertical rhythm rules. |
| **Digital Agency Japan Design System (DADS)** (`design.digital.go.jp`) | High WCAG contrast floors (4.5:1 text, 3:1 muted/accent enforced by `theme_apply()`), unambiguous focus states, accessible controls, and clear semantic grouping. |

## Core Design Rules

### 1. Neutral Ruled Planes & Hairlines
- Content planes (Preferences cards, track lists, download card, status strip, album art frames, input fields) sit on neutral planes with **`1px` hairlines** (`RULE_SOFT`, `RULE_STRONG`) instead of heavy shadows or thick borders.
- Active content planes, hero frames, sidebar headers, and modal sheets carry a crisp **`2px` top-left stamp-accent bar** (`accent_bar()`).
- Track rows are separated by quiet horizontal rules and anchored with zero-padded tabular indices (`01`, `02`, ...) under the `N°` column header.
- **No decorative Japanese text or romaji** (no gratuitous kanji/kana labels or faux words like `KAIGI`).
- **No font-rendered `/` slashes** as visual separators; use middots (`·`), spacing, and `1px` rules.

### 2. Restrained Radii
- Content planes, cards, inputs, badges, and buttons: **`2px`–`4px`** (`pref_radius()`, `editorial_radius()`).
- Artwork thumbnails and collages: **`2px`–`3px`** framed with `1px` `RULE_SOFT`.
- Floating chrome (`sidebar`, `toolbar` capsules, `player deck`, modal sheets): restrained scaling via `editorial_radius(a, base)`.

### 3. Liquid Glass Budget (Floating Control Plane Only)
Liquid Glass (Vulkan optical refraction & blur shaders) is restricted strictly to the **floating control plane**:
- Sidebar (`sidebar()`, `compact_sidebar()`)
- Toolbar capsules (`capsule()`, detached search field)
- Player deck (`deck()`)
- Pinned Preferences section jump bar (`pref_sections()` when `pinned`)
- Modal sheets (`sheet()`)
- Floating top-right action pills (`pill()`)

Hard rules:
- **Never** apply glass to long scrolling lists, track rows, or Preferences cards.
- **Never** nest glass inside glass.
- Keep active lenses strictly **`a->count <= 12`** per frame (enforced by `--test` / `offscreen()`).

### 4. Palettes (`native/tools/palettes.h`)
Both editorial themes respect automated WCAG contrast adjustment in `theme_apply()`:

- **Sumi** (Dark Ink / Bone / Vermilion):
  - Window `#0c0c0e`, Sidebar `#141417`, Panels `#16161a`, Player `#111114`
  - Text `#f4f1ea` (warm bone), Muted `#938f87`
  - Stamp accent `#d94336` (vermilion)
- **Washi** (Warm Paper / Sumi / Hanko Red):
  - Window `#f4f0e8`, Sidebar `#ebe6dc`, Panels `#f8f5ef`, Player `#efebe2`
  - Text `#18181b` (sumi ink), Muted `#5e5a53`
  - Stamp accent `#b82d20` (hanko red)

When **Follow system color scheme** is enabled in Preferences, Pear watches `org.freedesktop.portal.Settings` (`org.freedesktop.appearance.color-scheme`) and switches automatically between **Sumi** (dark) and **Washi** (light).

### 5. Typography & Shaping
- Text layout and shaping use **HarfBuzz + Fontconfig + FriBidi + FreeType2** (`native/text.c`) for accurate kerning, ligatures, BiDi ordering, fallback scripts (CJK, Thai, Arabic, etc.), and cluster-accurate wrapping.
- All indices, durations, counts, and captions (`N°`, `01`, `3:42`, `44.1 kHz`, `01 · 05`) use tabular figures (`text_tab()`).
- Section headings use numbered editorial cadence: `01 · Connections`, `02 · Appearance`, `03 · Layout`, `04 · Lyrics`, `05 · Playback`, `06 · Spatial audio`, `07 · Accessibility`, `08 · Keyboard shortcuts`, `09 · Backup and storage`.

### 6. Color & Accessibility Invariants
- `theme_apply()` mathematically blends text, muted text, and accents toward black or white until WCAG luminance contrast meets ≥ 4.5:1 (primary text) and ≥ 3.0:1 (muted text and accents).
- `check_progress()` guarantees byte-identical partial deck redraws.
- `check_parallel()` guarantees byte-identical 1-thread vs 4-thread raster output.
- Legacy mode (`--legacy` / Preferences toggle) replaces GPU lenses with flat neutral ruled planes while preserving exact geometry and contrast.
