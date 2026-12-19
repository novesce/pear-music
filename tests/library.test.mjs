// SPDX-License-Identifier: GPL-3.0-only
import test from 'node:test';
import assert from 'node:assert/strict';
import {
    buildRenamePlaylistRequest,
    buildRemoveTrackRequest,
    buildReorderTracksRequest,
    buildSongRatingRequest
} from '../src/Apple/Library.js';

test('Library.js validates private cloud playlist rename, remove, and reorder requests', () => {
    const ren = buildRenamePlaylistRequest('p.List_1', '  Evening Ambient  ');
    assert.deepEqual(ren, {
        method: 'PATCH',
        path: '/v1/me/library/playlists/p.List_1',
        body: JSON.stringify({ attributes: { name: 'Evening Ambient' } })
    });
    assert.equal(buildRenamePlaylistRequest('pl.public', 'Test'), null);
    assert.equal(buildRenamePlaylistRequest('p.List_1', '   '), null);
    assert.equal(buildRenamePlaylistRequest('p.List_1', 'Bad\nName'), null);

    assert.deepEqual(buildRemoveTrackRequest('p.List_1', 'i.songA'), {
        method: 'DELETE',
        path: '/v1/me/library/playlists/p.List_1/tracks?ids%5Blibrary-songs%5D=i.songA',
        body: null
    });
    assert.deepEqual(buildRemoveTrackRequest('p.List_1', '98765'), {
        method: 'DELETE',
        path: '/v1/me/library/playlists/p.List_1/tracks?ids%5Bsongs%5D=98765',
        body: null
    });
    assert.equal(buildRemoveTrackRequest('pl.public', '98765'), null);
    assert.equal(buildRemoveTrackRequest('p.List_1', '0012'), null);

    const reord = buildReorderTracksRequest('p.List_1', ['i.b', '123', 'i.a']);
    assert.deepEqual(reord, {
        method: 'PUT',
        path: '/v1/me/library/playlists/p.List_1/tracks',
        body: JSON.stringify({
            data: [
                { type: 'library-songs', id: 'i.b' },
                { type: 'songs', id: '123' },
                { type: 'library-songs', id: 'i.a' }
            ]
        })
    });
    assert.equal(buildReorderTracksRequest('p.List_1', []), null);
    assert.equal(buildReorderTracksRequest('pl.public', ['123']), null);
});

test('Library.js validates Suggest Less (-1), Love (1), and Clear Rating (0) requests', () => {
    assert.deepEqual(buildSongRatingRequest('12345', -1), {
        method: 'PUT',
        path: '/v1/me/ratings/songs/12345',
        body: JSON.stringify({ type: 'rating', attributes: { value: -1 } })
    });
    assert.deepEqual(buildSongRatingRequest('12345', 1), {
        method: 'PUT',
        path: '/v1/me/ratings/songs/12345',
        body: JSON.stringify({ type: 'rating', attributes: { value: 1 } })
    });
    assert.deepEqual(buildSongRatingRequest('12345', 0), {
        method: 'DELETE',
        path: '/v1/me/ratings/songs/12345',
        body: null
    });
    assert.equal(buildSongRatingRequest('0123', -1), null);
    assert.equal(buildSongRatingRequest('12345', 2), null);
});
