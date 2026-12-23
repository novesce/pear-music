// SPDX-License-Identifier: GPL-3.0-only
.section .rodata
.balign 65536
.globl pear_asset_begin,pear_asset_end
pear_asset_begin:
.globl pear_font,pear_font_end
pear_font:
.incbin "../assets/fonts/GoogleSans.ttf"
pear_font_end:
.globl js_MusicKit
js_MusicKit:
.incbin "../src/Apple/MusicKit.js"
.byte 0
.globl js_Session
js_Session:
.incbin "../src/Apple/Session.js"
.byte 0
.globl js_SongInfo
js_SongInfo:
.incbin "../src/Apple/SongInfo.js"
.byte 0
.globl js_Favorite
js_Favorite:
.incbin "favorite.js"
.byte 0
.globl js_Transport
js_Transport:
.incbin "../src/Apple/Transport.js"
.byte 0
.globl js_HiddenMedia
js_HiddenMedia:
.incbin "../src/Apple/HiddenMedia.js"
.byte 0
.globl js_Spatial
js_Spatial:
.incbin "../src/Apple/Spatial.js"
.byte 0
.globl js_Loudness
js_Loudness:
.incbin "../src/Apple/Loudness.js"
.byte 0
.globl js_Pages
js_Pages:
.incbin "../src/Apple/Pages.js"
.byte 0
.section .note.GNU-stack,"",%progbits
.section .rodata
.globl pear_logo,pear_logo_end
pear_logo:
.incbin "../assets/pear-music.png"
pear_logo_end:
.globl pear_note,pear_note_end
pear_note:
.incbin "../assets/pear-music-note.png"
pear_note_end:
.balign 65536
pear_asset_end:
.section .rodata
.globl pear_icons,pear_icons_end
pear_icons:
.incbin "tools/icons.png"
pear_icons_end:
.globl plugins_rehearsal,plugins_liner
plugins_rehearsal:
.incbin "../assets/plugins/rehearsal.json"
.byte 0
plugins_liner:
.incbin "../assets/plugins/liner-notes.json"
.byte 0
