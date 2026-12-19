// SPDX-License-Identifier: GPL-3.0-only
// Validated Apple Music cloud library playlist & rating helpers.
// Keeps every mutation strictly scoped to a user's private library playlist
// (p.<id>) or catalog song ID, with zero implicit retries.

const CATALOG_ID = /^[1-9][0-9]{0,19}$/;
const LIBRARY_SONG_ID = /^i\.[\w-]{1,126}$/;
const PRIVATE_PLAYLIST_ID = /^p\.[\w-]{1,126}$/;
const CONTROL_CHARS = /[\x00-\x1f\x7f-\x9f]/;

export function isPrivatePlaylistId(id) {
    return typeof id === 'string' && PRIVATE_PLAYLIST_ID.test(id);
}

export function isTrackId(id) {
    return typeof id === 'string' && (CATALOG_ID.test(id) || LIBRARY_SONG_ID.test(id));
}

export function buildRenamePlaylistRequest(playlistId, newName) {
    if (!isPrivatePlaylistId(playlistId) || typeof newName !== 'string') return null;
    const trimmed = newName.trim();
    if (!trimmed || trimmed.length > 120 || CONTROL_CHARS.test(newName)) return null;
    return {
        method: 'PATCH',
        path: '/v1/me/library/playlists/' + playlistId,
        body: JSON.stringify({ attributes: { name: trimmed } })
    };
}

export function buildRemoveTrackRequest(playlistId, trackId) {
    if (!isPrivatePlaylistId(playlistId) || !isTrackId(trackId)) return null;
    const type = trackId.startsWith('i.') ? 'library-songs' : 'songs';
    return {
        method: 'DELETE',
        path: '/v1/me/library/playlists/' + playlistId + '/tracks?ids%5B' + type + '%5D=' + trackId,
        body: null
    };
}

export function buildReorderTracksRequest(playlistId, trackIds) {
    if (!isPrivatePlaylistId(playlistId) || !Array.isArray(trackIds) ||
        trackIds.length === 0 || trackIds.length > 100) return null;
    const data = [];
    for (const id of trackIds) {
        if (!isTrackId(id)) return null;
        data.push({ type: id.startsWith('i.') ? 'library-songs' : 'songs', id });
    }
    return {
        method: 'PUT',
        path: '/v1/me/library/playlists/' + playlistId + '/tracks',
        body: JSON.stringify({ data })
    };
}

export function buildSongRatingRequest(songId, rating) {
    if (typeof songId !== 'string' || !CATALOG_ID.test(songId)) return null;
    if (rating !== 1 && rating !== -1 && rating !== 0) return null;
    if (rating === 0) {
        return {
            method: 'DELETE',
            path: '/v1/me/ratings/songs/' + songId,
            body: null
        };
    }
    return {
        method: 'PUT',
        path: '/v1/me/ratings/songs/' + songId,
        body: JSON.stringify({ type: 'rating', attributes: { value: rating } })
    };
}
