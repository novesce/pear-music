# Pear command plugins

A plugin adds choices to the command palette and the Plugins panel.
Pear runs one action per click. Plugins cannot run scripts, read files
or specify network endpoints. Import a local JSON file to install it.
Review the actual actions alongside the titles before enabling it.

```json
{
  "format": 1,
  "id": "wind-down",
  "name": "Wind down",
  "description": "Set a short sleep timer.",
  "commands": [
    { "title": "Pause in 12 minutes", "action": "sleep", "value": 12 }
  ]
}
```

IDs start with a lowercase ASCII letter and allow lowercase letters,
digits and dashes, up to 40 characters. Names can have up to 36 characters,
descriptions up to 150 and command titles up to 48. Each plugin needs
1–12 commands with unique titles. Import up to 12 plugins, each at most
16 KiB of UTF-8 JSON. Keep only the fields required by the action.

| Action | Extra field | Result |
| --- | --- | --- |
| `mark`, `loop`, `clear` | None | Mark a position, repeat from that mark or clear the loop. Set both points from the same plugin on the same song. |
| `seek` | `value` | Move by a nonzero whole number of seconds from −120 to 120. |
| `speed` | `value` | Save a playback speed of 0.5, 0.75, 0.9, 1, 1.1, 1.25, 1.5, 1.75 or 2. |
| `sleep` | `value` | Replace the current sleep timer with a whole number of minutes from 1 to 180. |
| `artist`, `album` | None | Search the Apple catalog using the current artist or album. |
| `copy` | `text` | Copy a template up to 180 characters with placeholders `{title}`, `{artist}`, `{album}`, `{time}` and `{url}`. The URL requires an Apple catalog song. |

Try [Rehearsal](rehearsal.json) and [Liner notes](liner-notes.json) for
working examples. Remove an imported plugin through its Commands view
before installing a new version with the same ID.
