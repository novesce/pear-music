// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "controls.h"
#include "cover_cache.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <jpeglib.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// Use real JPEG compression, the artwork worker and ring completions. Only
// the HTTP boundary is simulated so the suite can run offline in CI.
static struct app a;
static struct controls prefs;
static char dir[PATH_MAX], requested[880];
static int downloads, releases;
static bool busy;
static const struct song station = {.art = "https://is1-ssl.mzstatic.com/image/thumb/a/320x320AM.RSMA04.jpg"};
static const struct song album = {.art = "https://is1-ssl.mzstatic.com/image/thumb/b/320x320bb.jpg"};

bool fetch(struct app *app, const char *url, int id, unsigned version) {
    assert(app == &a && id >= 0 && id < ART && !version);
    if (busy) return false;
    COPY(requested, url);
    downloads++;
    return true;
}
void net_release(struct app *app, int id) {
    assert(app == &a && id >= 0 && id < ART);
    releases++;
}
void ui_forget_image(struct app *app, const uint32_t *pixels) {
    assert(app == &a && pixels);
}
static void start(void) {
    memset(&a, 0, sizeof a);
    a.storage = area_new(MIB, false);
    a.ring = ring_open(false);
    assert(a.storage.base && a.ring && ring_timeout(a.ring, 5000, TEST_END, false));
    a.controls = &prefs;
    COPY(a.cache, dir);
    downloads = releases = 0;
    busy = false;
}
static void finish(void) {
    art_stop(&a);
    ring_close(a.ring);
    area_free(&a.cover_area);
    area_free(&a.storage);
}
static void pump(void) {
    uint64_t tag;
    int res;
    bool more;
    assert(ring_next(a.ring, &tag, &res, &more, true) == 1 && tag == ART_DONE);
    art_event(&a, res);
}
static void complete(int slot, const unsigned char *data, size_t len) {
    assert(art_queue(&a, slot, data, len));
    while (a.covers[slot].pending) pump();
}
static unsigned char *jpeg(unsigned long *len) {
    struct jpeg_error_mgr err;
    struct jpeg_compress_struct c = {.err = jpeg_std_error(&err)};
    jpeg_create_compress(&c);
    unsigned char *data = NULL;
    jpeg_mem_dest(&c, &data, len);
    c.image_width = c.image_height = 1;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_start_compress(&c, TRUE);
    unsigned char rgb[] = {48, 123, 21};
    JSAMPROW row = rgb;
    jpeg_write_scanlines(&c, &row, 1);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    return data;
}
int main(void) {
    const char *tmp = getenv("TMPDIR");
    assert(snprintf(dir, sizeof dir, "%s/pear-covers-XXXXXX", tmp && *tmp == '/' ? tmp : "/tmp") < PATH_MAX);
    assert(mkdtemp(dir) && !chdir(dir));
    unsigned long len = 0;
    unsigned char *data = jpeg(&len);
    start();
    assert(!cover(&a, &(struct song){.art = "https://mzstatic.com.invalid/track.jpg"}));
    assert(!downloads && !a.artwork);
    prefetch_cover(&a, station.art);
    assert(a.covers[0].ahead && a.covers[0].pending);
    assert(!cover(&a, &station) && !a.covers[0].ahead);
    while (!downloads) pump();
    assert(downloads == 1 && !strcmp(requested, "https://is1-ssl.mzstatic.com/image/thumb/a/320x320bb.jpg"));
    complete(0, data, len);
    struct art *c = cover(&a, &station);
    assert(c && c->ready && releases == 1);
    uint32_t pixel = c->pixels[0];
    finish();

    struct stat st;
    assert(!stat("covers-v1", &st) && !(st.st_mode & 0077));
    start();
    assert(!cover(&a, &station));
    while (a.covers[0].pending && !downloads) pump();
    c = cover(&a, &station);
    assert(!downloads && !releases && c && c->pixels[0] == pixel);
    // A busy downloader must retry on the next visible request.
    busy = true;
    assert(!cover(&a, &album));
    while (a.covers[1].pending) pump();
    busy = false;
    assert(!cover(&a, &album) && downloads == 1);
    complete(1, (const unsigned char *)"bad", 3);
    assert(!cover(&a, &album) && downloads == 1);
    assert(a.cover_retry_armed && a.covers[1].failures == 1);
    uint64_t tag;
    int res;
    bool more;
    assert(ring_next(a.ring, &tag, &res, &more, true) == 1 && tag == ART_RETRY);
    a.cover_retry_armed = false;
    assert(!cover(&a, &album) && downloads == 2);
    clear_cache(&a);
    complete(1, data, len);
    assert(!a.covers[1].ready && access("covers-v1", F_OK));
    finish();

    // Corruption, expired entries and oversized payloads are misses.
    static struct cover_store store = {.fd = -1};
    cover_store_open(&store, dir, 0);
    assert(store.fd >= 0);
    cover_store_save(&store, album.art, data, COVER_BYTES + 1);
    assert(!cover_store_read(&store, album.art));
    cover_store_save(&store, album.art, data, len);
    assert(cover_store_read(&store, album.art) == len);
    int64_t saved = store.index[0].saved;
    store.index[0].saved = 1;
    assert(!cover_store_read(&store, album.art));
    store.index[0].saved = saved;
    assert(pwrite(store.fd, "!", 1, sizeof store.index) == 1);
    assert(!cover_store_read(&store, album.art));
    close(store.fd);
    start();
    assert(!cover(&a, &album));
    while (!downloads) pump();
    complete(0, data, len);
    assert(cover(&a, &album));
    clear_cache(&a);
    finish();

    start();
    prefs.view.no_history = true;
    prefetch_cover(&a, album.art);
    assert(!downloads && !a.artwork);
    assert(!cover(&a, &album) && downloads == 1);
    complete(0, data, len);
    assert(cover(&a, &album) && access("covers-v1", F_OK));
    finish();
    prefs.view.no_history = false;
    start();
    a.guest = true;
    prefetch_cover(&a, station.art);
    assert(!downloads && !a.artwork);
    assert(!cover(&a, &station) && downloads == 1);
    complete(0, data, len);
    assert(cover(&a, &station) && access("covers-v1", F_OK));
    finish();

    start();
    for (int i = 0; i < 10; i++) {
        char url[96];
        snprintf(url, sizeof url, "https://is1-ssl.mzstatic.com/image/thumb/%d/320x320bb.jpg", i);
        prefetch_cover(&a, url);
    }
    assert(a.covers[4].pending && !a.covers[5].pending);
    assert(!cover(&a, &station) && a.covers[5].pending);
    while (downloads < 6) pump();
    assert(downloads == 6);
    for (int i = 0; i < 6; i++) complete(i, data, len);
    clear_cache(&a);
    finish();
    assert(!symlink("other", "covers-v1"));
    store.fd = -1;
    cover_store_open(&store, dir, 1);
    assert(store.fd < 0 && access("other", F_OK));
    assert(!unlink("covers-v1") && !rmdir(dir));
    free(data);
    puts("Cover prefetch, JPEG disk hits, retry, corruption, privacy and in-flight cache clearing passed.");
}
