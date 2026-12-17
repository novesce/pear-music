// SPDX-License-Identifier: GPL-3.0-only
// A built ES module using the same host objects as a bundled PluginKit plugin.
export default {
    identifier: 'music.pear.phrases',
    setup() {
        const menu = window.__PLUGINSYS__.Components.MainMenu;
        const player = window.__PLUGINSYS__.Stores.appleMusicStore;
        menu.addMenuItem({
            label: 'Replay 12 seconds',
            onClick() {
                const audio = player.audioElement;
                audio.currentTime = Math.max(0, audio.currentTime - 12);
            }
        });
        menu.addMenuItem({
            label: 'Copy track and artist',
            onClick() {
                const song = player.nowPlayingItem?.attributes;
                if (song) return navigator.clipboard.writeText(song.name + ' · ' + song.artistName);
            }
        });
    }
};
