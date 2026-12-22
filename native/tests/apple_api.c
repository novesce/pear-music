// SPDX-License-Identifier: GPL-3.0-only
// No network, desktop profile, Secret Service, OAuth or player. Test the
// normal asynchronous path with a fake secret-tool and fake transports.
#include "apple_api.h"
#include "firefox.h"
#include <assert.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <openssl/pem.h>
#include <openssl/ecdsa.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct app a;
static bool importing, fail_store;
static char imported[512], expected_save[1024];
static const char *fake, *expected_scope = "pear-music";
static char path[1024];
static unsigned char *private_reply;
static int public_calls, private_calls, ff_calls, completed;
static json_t *mapped;
extern int __real_execv(const char *, char *const[]);
static int (*volatile original)(const char *, char *const[]) = __real_execv;

__attribute__((used, externally_visible)) int __wrap_execv(const char *binary, char *const args[]) {
    if (importing && !strcmp(args[1], "store")) {
        if (strcmp(binary, "/usr/bin/secret-tool") || strcmp(args[0], "secret-tool") ||
            strcmp(args[2], "--label=Pear Music · Apple Music API") || strcmp(args[3], "application") ||
            strcmp(args[4], expected_scope) || strcmp(args[5], "service") ||
            strcmp(args[6], "apple-music-api") || args[7])
            _exit(93);
        char input[1024];
        ssize_t count = read(0, input, sizeof input);
        if (count != (ssize_t)strlen(expected_save) || memcmp(expected_save, input, (size_t)count) ||
            read(0, input, 1))
            _exit(94);
        _exit(fail_store ? 1 : 0);
    }
    if (strcmp(binary, "/usr/bin/secret-tool") || strcmp(args[0], "secret-tool") ||
        strcmp(args[1], "lookup") || strcmp(args[2], "application") ||
        strcmp(args[3], expected_scope) || strcmp(args[4], "service") ||
        strcmp(args[5], "apple-music-api") || args[6])
        _exit(91);
    size_t n = strlen(fake);
    if (write(1, fake, n) != (ssize_t)n) _exit(92);
    _exit(0);
}
static void settle(void) {
    for (;;) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
        assert(tag >= APPLE_START && tag < APPLE_END);
        if (apple_api_event(&a, tag, result, more)) break;
    }
    assert(!strstr(apple_api_status(&a), "mock-user"));
    assert(!strstr(apple_api_status(&a), "mock-developer"));
}
static void connect_fake(const char *json) {
    fake = json;
    assert(apple_api_toggle(&a));
    settle();
}
bool net_apple_get(struct app *app, const char *url, int request, unsigned version,
                   struct curl_slist *headers, unsigned char *library) {
    (void)version;
    assert(apple_api_safe_get(url, request, headers->next != NULL));
    if (importing) {
        assert(request == APPLE_LIBRARY && library && app == &a);
        private_reply = library;
        assert(!strncmp(headers->data, "Authorization: Bearer ", 22));
        COPY(imported, headers->data + 22);
        assert(!strstr(imported, "PRIVATE KEY"));
        assert(!strcmp(url, headers->next ? "https://api.music.apple.com/v1/me/storefront"
                                          : "https://api.music.apple.com/v1/storefronts/us"));
        if (headers->next) assert(!strcmp(headers->next->data, "Music-User-Token: mock-user+"));
        snprintf(expected_save, sizeof expected_save, "[\"%s\",\"%s\"]", imported,
                 headers->next ? "mock-user+" : "");
        return true;
    }
    assert(app == &a && headers && !strcmp(headers->data, "Authorization: Bearer mock-developer"));
    if (request == APPLE_LIBRARY) {
        assert(library && headers->next && !headers->next->next);
        assert(!strcmp(headers->next->data, "Music-User-Token: mock-user+"));
        private_reply = library;
    } else
        assert(!library && !headers->next);
    assert(!strstr(url, "mock-user") && !strstr(url, "mock-developer"));
    COPY(path, url);
    ++private_calls;
    return true;
}
void net_apple_cancel(struct app *app) { assert(app == &a); }
bool fetch(struct app *app, const char *url, int request, unsigned version) {
    assert(app == &a && request < 0 && request >= -3 && version == 9);
    assert(!strcmp(url, "https://public.invalid"));
    ++public_calls;
    return true;
}
bool firefox_collection(struct firefox *ff, const char *route, unsigned offset,
                        void (*done)(void *, json_t *), void *arg) {
    assert(!ff && route && offset == 0 && done && arg == &a);
    ++ff_calls;
    return true;
}
void received(struct app *app, int request, unsigned version, const unsigned char *data, size_t len) {
    assert(app == &a && request < 0 && version == 9 && data && len);
    json_decref(mapped);
    mapped = json_loadb((const char *)data, len, JSON_REJECT_DUPLICATES, NULL);
    assert(mapped);
}
static void page(void *arg, json_t *result) {
    assert(arg == &a && result);
    assert(!strcmp(json_string_value(json_object_get(result, "next")), "?offset=50"));
    ++completed;
}
static void answer(int request, long code, const char *json) {
    if (request == APPLE_LIBRARY) memcpy(private_reply, json, strlen(json));
    apple_api_received(&a, request, 9, code,
                       request == APPLE_LIBRARY ? private_reply : (unsigned char *)json, strlen(json));
}
static void fixture(const char *file, const char *value) {
    int fd = open(file, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
    assert(fd >= 0 && write(fd, value, strlen(value)) == (ssize_t)strlen(value) && !close(fd));
}
static size_t decode(const char *src, size_t n, unsigned char *buf) {
    char data[512];
    assert(n + 4 < sizeof data);
    size_t len = n;
    for (size_t i = 0; i < n; i++) data[i] = src[i] == '-' ? '+' : src[i] == '_' ? '/' : src[i];
    while (len % 4) data[len++] = '=';
    int count = EVP_DecodeBlock(buf, (unsigned char *)data, (int)len);
    assert(count >= (int)(len - n));
    buf[count - (len - n)] = 0;
    return (size_t)count - (len - n);
}
static void check_signed(EVP_PKEY *key) {
    unsigned char part[512];
    const char *header = strchr(imported, '.'), *data = header ? strchr(header + 1, '.') : NULL;
    assert(header && data);
    decode(imported, (size_t)(header - imported), part);
    assert(!strcmp((char *)part, "{\"alg\":\"ES256\",\"kid\":\"TESTKEY123\"}"));
    decode(header + 1, (size_t)(data - header - 1), part);
    json_t *obj = json_loads((char *)part, 0, NULL);
    assert(obj && !strcmp(json_string_value(json_object_get(obj, "iss")), "TEAMABCD12"));
    assert(json_integer_value(json_object_get(obj, "exp")) -
               json_integer_value(json_object_get(obj, "iat")) ==
           30 * 86400);
    json_decref(obj);
    assert(decode(data + 1, strlen(data + 1), part) == 64);
    ECDSA_SIG *sig = ECDSA_SIG_new();
    assert(sig && ECDSA_SIG_set0(sig, BN_bin2bn(part, 32, NULL), BN_bin2bn(part + 32, 32, NULL)));
    unsigned char *der = NULL;
    int n = i2d_ECDSA_SIG(sig, &der);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    assert(n > 0 && ctx && EVP_DigestVerifyInit(ctx, NULL, EVP_sha256(), NULL, key) == 1);
    assert(EVP_DigestVerify(ctx, der, (size_t)n, (unsigned char *)imported,
                            (size_t)(data - imported)) == 1);
    EVP_MD_CTX_free(ctx);
    OPENSSL_free(der);
    ECDSA_SIG_free(sig);
}
static void import_tests(char *temp) {
    char dev[512], user[512], p8[512];
    snprintf(dev, sizeof dev, "%s/developer", temp);
    snprintf(user, sizeof user, "%s/user", temp);
    snprintf(p8, sizeof p8, "%s/key.p8", temp);
    const char *marker = "pear-music/api-keyring.v2";
    expected_scope = "pear-music";
    importing = true;
    fixture(dev, "not-a-token");
    assert(apple_api_import(&a, dev, NULL, NULL, NULL));
    settle();
    assert(!apple_api_enabled(&a) && !unlink(dev));
    fixture(dev, "e30.e30.YWJj\r\n");
    assert(!chmod(dev, 0666));
    assert(apple_api_import(&a, dev, NULL, NULL, NULL));
    settle();
    assert(!apple_api_enabled(&a) && !chmod(dev, 0600));
    assert(!apple_api_import(&a, "developer", NULL, NULL, NULL));
    assert(!apple_api_import(&a, p8, "BAD", "TESTKEY123", NULL));
    assert(!apple_api_import(&a, dev, NULL, NULL, dev));
    assert(!symlink(dev, user));
    assert(apple_api_import(&a, dev, NULL, NULL, user));
    settle();
    assert(!apple_api_enabled(&a) && !unlink(user));
    fixture(user, "mock-user+\ninjected");
    assert(apple_api_import(&a, dev, NULL, NULL, user));
    settle();
    assert(!apple_api_enabled(&a) && !unlink(user));
    fixture(user, "mock-user+\n");
    assert(apple_api_import(&a, dev, NULL, NULL, user));
    settle();
    assert(apple_api_enabled(&a) && !strcmp(imported, "e30.e30.YWJj"));
    answer(APPLE_LIBRARY, 401, "{}");
    settle();
    assert(!apple_api_enabled(&a) && access(marker, F_OK));
    const char *good = "{\"data\":[{\"id\":\"th\"}]}";
    assert(apple_api_import(&a, dev, NULL, NULL, NULL));
    settle();
    answer(APPLE_LIBRARY, 200, good); // mismatched catalog region
    settle();
    assert(!apple_api_enabled(&a) && access(marker, F_OK));
    fail_store = true;
    assert(apple_api_import(&a, dev, NULL, NULL, user));
    settle();
    answer(APPLE_LIBRARY, 200, good);
    settle();
    assert(!apple_api_enabled(&a) && access(marker, F_OK));
    fail_store = false;
    assert(apple_api_import(&a, dev, NULL, NULL, user));
    settle();
    answer(APPLE_LIBRARY, 200, good);
    settle();
    struct stat st;
    assert(apple_api_enabled(&a) && !stat(marker, &st) && !st.st_size && !(st.st_mode & 0077));
    assert(apple_api_toggle(&a));
    fail_store = true;
    assert(apple_api_import(&a, dev, NULL, NULL, user));
    settle();
    answer(APPLE_LIBRARY, 200, good);
    settle();
    struct stat before;
    assert(!apple_api_enabled(&a) && !stat(marker, &before) && before.st_ino == st.st_ino &&
           !before.st_size);
    fail_store = false;
    // A one-off, disposable P-256 key. Verify the actual JWS before allowing
    // the mock storefront to authorize the mock Secret Service write.
    EVP_PKEY *key = EVP_EC_gen("prime256v1");
    int fd = open(p8, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(key && fd >= 0);
    FILE *out = fdopen(fd, "w");
    assert(out && PEM_write_PrivateKey(out, key, NULL, NULL, 0, NULL, NULL) && !fclose(out));
    assert(apple_api_import(&a, p8, "TEAMABCD12", "TESTKEY123", ""));
    settle();
    assert(apple_api_enabled(&a));
    check_signed(key);
    EVP_PKEY_free(key);
    answer(APPLE_LIBRARY, 200, "{\"data\":[{\"id\":\"us\"}]}");
    settle();
    assert(apple_api_enabled(&a) && !stat(marker, &st) && !st.st_size);
    assert(apple_api_toggle(&a));
    assert(!unlink(p8) && !unlink(dev) && !unlink(user) && !unlink(marker));
}
int main(void) {
    assert(original);
    const char *bad_url[] = {"http://api.music.apple.com/v1/me/storefront",
                             "https://api.music.apple.com.example/v1/me/storefront",
                             "https://api.music.apple.com/v1/storefronts/usa",
                             "https://api.music.apple.com/v1/storefronts/US",
                             "https://api.music.apple.com/v1/me/storefront?x=1",
                             "https://api.music.apple.com/v1/me/library/../storefront",
                             "https://api.music.apple.com/v1/me/library/%2E%2E/storefront"};
    for (unsigned i = 0; i < LEN(bad_url); ++i) {
        assert(!apple_api_safe_get(bad_url[i], APPLE_LIBRARY, false));
        assert(!apple_api_safe_get(bad_url[i], APPLE_LIBRARY, true));
    }
    assert(!apple_api_safe_get("https://api.music.apple.com/v1/catalog/us/charts", -1, true));
    assert(!apple_api_safe_get("https://api.music.apple.com/v1/storefronts/us", APPLE_LIBRARY, true));
    assert(!apple_api_safe_get("https://api.music.apple.com/v1/me/storefront", APPLE_LIBRARY, false));
    assert(apple_api_safe_get("https://api.music.apple.com/v1/catalog/us/search?term=ABC..%23", -2,
                              false));
    char temp[] = "/tmp/pear-api-XXXXXX";
    assert(mkdtemp(temp) && !chdir(temp));
    assert(!setenv("HOME", temp, 1) && !setenv("XDG_CONFIG_HOME", temp, 1));
    assert(!setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/pear-test", 1));
    assert(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
    a.ring = ring_open(false);
    if (!a.ring) {
        assert(!rmdir(temp));
        curl_global_cleanup();
        puts("Apple API test skipped (io_uring unavailable).");
        return 0;
    }
    COPY(a.market, "us");
    COPY(a.query, "A&B /?");
    const char *public = "https://public.invalid";
    assert(apple_api_fetch(&a, public, -1, 9) && public_calls == 1);
    assert(apple_api_collection(&a, "songs", 0, page, &a) && ff_calls == 1);
    assert(!apple_api_toggle(&a));
    assert(!mkdir("pear-music", 0700));
    const char *marker = "pear-music/api-keyring.v2";
    assert(!symlink("/nonexistent/pear-test", marker));
    assert(!apple_api_toggle(&a));
    assert(!unlink(marker));
    int fd = open(marker, O_CREAT | O_EXCL | O_WRONLY, 0600);
    assert(fd >= 0 && write(fd, "x", 1) == 1 && !apple_api_toggle(&a));
    assert(!ftruncate(fd, 0) && !close(fd));
    a.offline = true;
    assert(!apple_api_toggle(&a) && !apple_api_fetch(&a, public, -1, 9));
    a.offline = false;
    a.guest = true;
    assert(!apple_api_toggle(&a) && !apple_api_collection(&a, "songs", 0, page, &a));
    a.guest = false;
    const char *bad[] = {"[\"\",\"\"]",        "[\"a\",\"b\\r\\nc\"]", "[\"a\",\"\\u0000\"]", "[\"a\"]",
                         "[\"a\",\"b\",\"\"]", "[\"x\",\"\\u\"",       "[\"a\",\"b\"]!"};
    for (size_t i = 0; i < LEN(bad); i++) {
        connect_fake(bad[i]);
        assert(!apple_api_enabled(&a));
    }
    connect_fake("[\"mock-developer\",\"\"]");
    assert(apple_api_enabled(&a));
    assert(apple_api_collection(&a, "albums", 0, page, &a) && ff_calls == 2);
    assert(apple_api_fetch(&a, public, -1, 9));
    assert(!strcmp(
        path,
        "https://api.music.apple.com/v1/catalog/us/charts?types=songs&chart=most-played&limit=50"));
    answer(-1, 200,
           "{\"results\":{\"songs\":[{\"data\":[{\"id\":\"42\",\"type\":\"songs\","
           "\"attributes\":{\"name\":\"Hello\",\"artistName\":\"Artist\"}}]}]}}");
    json_t *feed = json_object_get(mapped, "feed");
    assert(json_array_size(json_object_get(feed, "results")) == 1);
    assert(apple_api_toggle(&a) && !apple_api_enabled(&a));
    assert(!rename(marker, "pear-music/api-keyring"));
    expected_scope = "girlie-music";
    connect_fake("[\"mock-developer\",\"mock-user\\u002b\"]\n");
    assert(apple_api_enabled(&a));
    assert(apple_api_fetch(&a, public, -3, 9));
    assert(!strcmp(path, "https://api.music.apple.com/v1/catalog/us/"
                         "search?types=music-videos&limit=25&term=A%26B%20%2F%3F"));
    answer(-3, 200,
           "{\"results\":{\"music-videos\":{\"data\":[{\"id\":\"73\",\"type\":\"music-videos\","
           "\"attributes\":{\"name\":\"Song\",\"durationInMillis\":83000}}]}}}");
    json_t *song = json_array_get(json_object_get(mapped, "results"), 0);
    assert(json_integer_value(json_object_get(song, "trackId")) == 73);
    assert(json_integer_value(json_object_get(song, "trackTimeMillis")) == 83000);
    assert(!apple_api_collection(&a, "../storefront", 0, page, &a));
    assert(!apple_api_collection(&a, "albums/l.bad?oops/tracks", 0, page, &a));
    assert(!apple_api_collection(&a, "artists/r.bad/../../secret", 0, page, &a));
    assert(!apple_api_collection(&a, "playlists/p.bad%2F/tracks", 0, page, &a));
    assert(!apple_api_collection(&a, "songs", UINT_MAX, page, &a));
    assert(apple_api_collection(&a, "playlists/p.Example_9/tracks", 0, page, &a));
    assert(!strcmp(path, "https://api.music.apple.com/v1/me/library/playlists/p.Example_9/"
                         "tracks?limit=50&offset=0&include=catalog&extend=inFavorites"));
    assert(!apple_api_collection(&a, "songs", 0, page, &a));
    answer(APPLE_LIBRARY, 200,
           "{\"data\":[],\"next\":\"https://invalid.example/?limit=50&offset=50&untrusted=x\"}");
    assert(completed == 1 && private_calls == 3);
    assert(apple_api_collection(&a, "artists/r.Example/albums", 0, page, &a));
    answer(APPLE_LIBRARY, 200, "{\"data\":[],\"next\":\"?offset=50&offset=100\"}");
    assert(ff_calls == 3 && completed == 1);
    assert(apple_api_collection(&a, "editable", 0, page, &a) && ff_calls == 4);
    assert(apple_api_collection(&a, "favorite-playlists", 0, page, &a));
    assert(!strcmp(path,
                   "https://api.music.apple.com/v1/me/library/playlists?limit=100&offset=0&l=en-US"));
    answer(APPLE_LIBRARY, 200, "{}");
    assert(ff_calls == 5);
    assert(apple_api_fetch(&a, public, -2, 9));
    answer(-2, 401, "{}");
    assert(!apple_api_enabled(&a) && public_calls == 2);
    assert(apple_api_collection(&a, "songs", 0, page, &a) && ff_calls == 6);
    assert(!unlink("pear-music/api-keyring") && !rmdir("pear-music"));
    import_tests(temp);
    // Suggest Less (-1), Love (+1), Clear Rating (0), and private cloud playlist editing builders.
    {
        char url[384], method[16], body[2048];
        assert(apple_api_rating_request("123456789", -1, url, sizeof url, method, sizeof method, body,
                                        sizeof body));
        assert(!strcmp(url, "https://api.music.apple.com/v1/me/ratings/songs/123456789"));
        assert(!strcmp(method, "PUT"));
        assert(!strcmp(body, "{\"type\":\"rating\",\"attributes\":{\"value\":-1}}"));

        assert(apple_api_rating_request("123456789", 1, url, sizeof url, method, sizeof method, body,
                                        sizeof body));
        assert(!strcmp(method, "PUT") && !strcmp(body, "{\"type\":\"rating\",\"attributes\":{\"value\":1}}"));

        assert(apple_api_rating_request("123456789", 0, url, sizeof url, method, sizeof method, body,
                                        sizeof body));
        assert(!strcmp(method, "DELETE") && !body[0]);

        assert(!apple_api_rating_request("0123", -1, url, sizeof url, method, sizeof method, body, sizeof body));
        assert(!apple_api_rating_request("ra.123", -1, url, sizeof url, method, sizeof method, body, sizeof body));
        assert(!apple_api_rating_request("123", 2, url, sizeof url, method, sizeof method, body, sizeof body));

        assert(apple_api_playlist_rename_request("p.MyList_1", "Late Night Jazz", url, sizeof url, body,
                                                 sizeof body));
        assert(!strcmp(url, "https://api.music.apple.com/v1/me/library/playlists/p.MyList_1"));
        assert(!strcmp(body, "{\"attributes\":{\"name\":\"Late Night Jazz\"}}"));
        assert(!apple_api_playlist_rename_request("pl.catalog", "No", url, sizeof url, body, sizeof body));
        assert(!apple_api_playlist_rename_request("p.MyList_1", "   ", url, sizeof url, body, sizeof body));
        assert(!apple_api_playlist_rename_request("p.MyList_1", "Bad\nName", url, sizeof url, body, sizeof body));

        assert(apple_api_playlist_remove_request("p.MyList_1", "i.abc123", url, sizeof url));
        assert(!strcmp(url, "https://api.music.apple.com/v1/me/library/playlists/p.MyList_1/tracks?ids%5Blibrary-songs%5D=i.abc123"));
        assert(apple_api_playlist_remove_request("p.MyList_1", "42", url, sizeof url));
        assert(!strcmp(url, "https://api.music.apple.com/v1/me/library/playlists/p.MyList_1/tracks?ids%5Bsongs%5D=42"));
        assert(!apple_api_playlist_remove_request("pl.catalog", "42", url, sizeof url));
        assert(!apple_api_playlist_remove_request("p.MyList_1", "bad/id", url, sizeof url));

        const char *order[] = {"i.track2", "999", "i.track1"};
        assert(apple_api_playlist_reorder_request("p.MyList_1", order, 3, url, sizeof url, body, sizeof body));
        assert(!strcmp(url, "https://api.music.apple.com/v1/me/library/playlists/p.MyList_1/tracks"));
        assert(!strcmp(body, "{\"data\":[{\"type\":\"library-songs\",\"id\":\"i.track2\"},"
                             "{\"type\":\"songs\",\"id\":\"999\"},"
                             "{\"type\":\"library-songs\",\"id\":\"i.track1\"}]}"));
        assert(!apple_api_playlist_reorder_request("p.MyList_1", order, 0, url, sizeof url, body, sizeof body));
        assert(!apple_api_playlist_reorder_request("p.MyList_1", order, 1, url, sizeof url, body, sizeof body));
        assert(!apple_api_playlist_reorder_request("p.MyList_1", order, LIST_MAX + 1, url, sizeof url, body, sizeof body));
        assert(!apple_api_playlist_reorder_request("pl.public", order, 3, url, sizeof url, body, sizeof body));

        char ids[257][21];
        const char *tracks[LEN(ids)];
        for (size_t i = 0; i < LEN(ids); ++i) {
            snprintf(ids[i], sizeof ids[i], "i.track%zu", LEN(ids) - i);
            tracks[i] = ids[i];
        }
        size_t capacity = LEN(ids) * 64;
        char *full = malloc(capacity);
        assert(full && apple_api_playlist_reorder_request("p.mine", tracks, LEN(ids), url, sizeof url, full, capacity));
        json_t *obj = json_loads(full, JSON_REJECT_DUPLICATES, NULL);
        json_t *data = json_object_get(obj, "data");
        assert(json_object_size(obj) == 1 && json_array_size(data) == LEN(ids));
        for (size_t i = 0; i < LEN(ids); ++i)
            assert(!strcmp(json_string_value(json_object_get(json_array_get(data, i), "id")), tracks[i]));
        json_decref(obj);
        assert(!apple_api_playlist_reorder_request("p.mine", tracks, LEN(ids), url, sizeof url, full, strlen(full)));
        assert(!*full);
        tracks[256] = tracks[0];
        assert(!apple_api_playlist_reorder_request("p.mine", tracks, LEN(ids), url, sizeof url, full, capacity));
        tracks[256] = "i.bad/id";
        assert(!apple_api_playlist_reorder_request("p.mine", tracks, LEN(ids), url, sizeof url, full, capacity));
        free(full);
    }
    apple_api_close(&a);
    json_decref(mapped);
    ring_close(a.ring);
    curl_global_cleanup();
    assert(!rmdir("pear-music") && !rmdir(temp));
    puts("Apple API signing, validated import, keyring isolation, GETs, mapping and fallback passed.");
}
