// SPDX-License-Identifier: GPL-3.0-only
// Synthetic lyrics and a private loopback Ollama. The real worker, curl and
// ring run together, with the test thread deciding when each reply arrives.
#include "translate.h"
#include <arpa/inet.h>
#include <assert.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

enum { OLLAMA = 900, SHORT_SHEET = 5 };
static const char model[] = "qwen2.5:0.5b";
static const struct {
    const char *source, *original, *local;
} rows[] = {
    {"Hello", "inline-a", "Bonjour"}, {"Good evening", "", "Bonsoir"},
    {"", "inline-b", NULL}, {"Hello", "", "Bonjour"}, {" \t ", "", NULL},
    {"One", "", "Un"}, {"Two", "", "Deux"}, {"Three", "", "Trois"},
    {"Four", "", "Quatre"}, {"Five", "", "Cinq"}, {"Six", "", "Six"},
    {"Seven", "", "Sept"}, {"Eight", "", "Huit"}, {"Nine", "", "Neuf"},
    {"Ten", "", "Dix"}, {"Good evening", "", "Bonsoir"},
    {"Eleven", "", "Onze"}, {"Twelve", "", "Douze"}
};
static const int first[] = {0, 1, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
static const int last[] = {16, 17};
static struct lyrics {
    unsigned generation;
    int count;
    char source[LEN(rows)][32], original[LEN(rows)][32];
} sheet = {.generation = 7};
static struct app a = {.lyrics = &sheet, .snapshot_epoch = 3, .have_song = true};

unsigned lyrics_generation(const struct app *app) { return app->lyrics->generation; }
int lyrics_count(const struct app *app) { return app->lyrics->count; }
const char *lyrics_text(const struct app *app, int i) {
    return i >= 0 && i < lyrics_count(app) ? app->lyrics->source[i] : "";
}
const char *lyrics_translation(const struct app *app, int i) {
    return i >= 0 && i < lyrics_count(app) ? app->lyrics->original[i] : "";
}

static int event(uint64_t expected) {
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
    assert(tag == expected && more == (tag == OLLAMA) && result >= 0);
    return result;
}
static const char *field(json_t *object, const char *key) {
    const char *value = json_string_value(json_object_get(object, key));
    assert(value);
    return value;
}
static FILE *request(const char *route, json_t **body) {
    int fd = event(OLLAMA);
    assert(!fcntl(fd, F_SETFL, 0));
    FILE *client = fdopen(fd, "r");
    char header[1024], data[16384];
    assert(client && fgets(header, sizeof header, client));
    assert(!strncmp(header, route, strlen(route)));
    size_t length = 0;
    for (;;) {
        assert(fgets(header, sizeof header, client));
        if (!strcmp(header, "\r\n")) break;
        assert(strncasecmp(header, "Authorization:", 14) && strncasecmp(header, "Cookie:", 7));
        if (!strncasecmp(header, "Content-Length:", 15))
            assert(sscanf(header + 15, "%zu", &length) == 1);
    }
    if (body) {
        assert(length && length < sizeof data && fread(data, 1, length, client) == length);
        data[length] = 0;
        assert(!strstr(data, "inline-"));
        *body = json_loadb(data, length, JSON_REJECT_DUPLICATES, NULL);
        assert(!strcmp(field(*body, "model"), model));
    } else assert(!length);
    return client;
}
static void reply(FILE *client, const char *json) {
    assert(dprintf(fileno(client), "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                                  "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                   strlen(json), json) > 0);
    assert(!fclose(client));
}
static void start(int count) {
    sheet.count = count;
    assert(translation_start(&a, 0) && a.translating);
    assert(!translation_start(&a, 0));
    reply(request("GET /api/tags HTTP/", NULL),
          "{\"models\":[{\"name\":\"qwen2.5:0.5b\",\"model\":\"qwen2.5:0.5b\",\"size\":397000000}]}");
    json_t *body;
    FILE *client = request("POST /api/show HTTP/", &body);
    assert(json_object_size(body) == 1);
    json_decref(body);
    reply(client, "{\"capabilities\":[\"completion\"]}");
}

static FILE *generate(const int *indices, size_t count) {
    json_t *body;
    FILE *client = request("POST /api/generate HTTP/", &body);
    assert(json_is_false(json_object_get(body, "stream")));
    assert(strstr(field(body, "system"), translation_language(0)));
    json_t *prompt = json_loads(field(body, "prompt"), JSON_REJECT_DUPLICATES, NULL);
    json_t *format = json_object_get(body, "format");
    assert(!strcmp(field(format, "type"), "object"));
    assert(json_is_false(json_object_get(format, "additionalProperties")));
    json_t *properties = json_object_get(format, "properties");
    json_t *required = json_object_get(format, "required");
    assert(count <= 12 && json_object_size(properties) == count);
    assert(json_object_size(prompt) == count && json_array_size(required) == count);
    for (size_t i = 0; i < count; ++i) {
        char key[24];
        snprintf(key, sizeof key, "L%d", indices[i]);
        assert(!strcmp(field(prompt, key), rows[indices[i]].source));
        assert(!strcmp(field(json_object_get(properties, key), "type"), "string"));
    }
    // Required keys must cover the same set exactly once, in any order.
    for (size_t i = 0; i < count; ++i) {
        const char *key = json_string_value(json_array_get(required, i));
        assert(key && !json_object_del(prompt, key));
    }
    json_decref(prompt);
    json_decref(body);
    return client;
}
static void answer(FILE *client, const char *text) {
    json_t *result = json_pack("{s:b,s:s}", "done", 1, "response", text);
    char *data = json_dumps(result, JSON_COMPACT);
    assert(data);
    reply(client, data);
    free(data);
    json_decref(result);
}
static void check(bool visible) {
    assert(!a.translating && translated_current(&a) == visible);
    assert(!strstr(a.status, "inline-") && !strstr(a.status, "Good evening") && !strstr(a.status, "Bonjour"));
    if (visible) {
        assert(a.translated.count == sheet.count);
        assert(a.translated.language && !strcmp(a.translated.language, translation_language(0)));
    } else assert(!a.translated.lines);
    for (int i = 0; i < sheet.count; ++i) {
        assert(!strcmp(lyrics_text(&a, i), rows[i].source));
        assert(!strcmp(lyrics_translation(&a, i), rows[i].original));
        const char *expected = visible && rows[i].local ? rows[i].local : rows[i].original;
        assert(!strcmp(translated_line(&a, i), expected));
    }
}
static void finish(bool success) {
    int result = event(TRANSLATION_DONE);
    assert(a.translating && !a.translated.lines);
    translation_event(&a, result);
    check(success);
}

static const char valid[] = "{\"L0\":\"Bonjour\",\"L1\":\"Bonsoir\"}";
static void success(void) {
    start(SHORT_SHEET);
    answer(generate(first, 2), valid);
    finish(true);
    translation_clear(&a);
    check(false);
}
static void batches(bool complete) {
    start(LEN(rows));
    // Reverse the reply order. UI rows must follow keys, including repeats
    // on either side of the batch boundary and gaps for blank lines.
    answer(generate(first, LEN(first)),
           "{\"L14\":\"Dix\",\"L13\":\"Neuf\",\"L12\":\"Huit\",\"L11\":\"Sept\","
           "\"L10\":\"Six\",\"L9\":\"Cinq\",\"L8\":\"Quatre\",\"L7\":\"Trois\","
           "\"L6\":\"Deux\",\"L5\":\"Un\",\"L1\":\"Bonsoir\",\"L0\":\"Bonjour\"}");
    answer(generate(last, LEN(last)), complete ? "{\"L16\":\"Onze\",\"L17\":\"Douze\"}" : "{\"L16\":\"Onze\"}");
    finish(complete);
    if (complete) {
        ++a.snapshot_epoch;
        assert(!translated_current(&a) && !strcmp(translated_line(&a, 0), rows[0].original));
        translation_update(&a);
        check(false);
    }
}
static void invalid(void) {
    const char *bad[] = {
        "{\"L0\":\"Bonjour\"}",
        "{\"L0\":\"Bonjour\",\"L1\":\"Bonsoir\",\"L2\":\"extra\"}",
        "{\"L0\":\"Bonjour\",\"L2\":\"wrong row\"}",
        "{\"L0\":\"Bonjour\",\"L1\":\"Bonsoir\",\"L1\":\"duplicate\"}",
        "{\"L0\":\"Bonjour\",\"L1\":42}",
        "{\"L0\":\"Bonjour\",\"L1\":\" \"}"
    };
    for (size_t i = 0; i < LEN(bad); ++i) {
        start(SHORT_SHEET);
        answer(generate(first, 2), bad[i]);
        finish(false);
    }
    batches(false); // a bad final batch must discard the entire result
}
static void local_only(void) {
    // Neither a cloud-only model nor a local-looking alias for one may
    // receive lyrics. Also reject bad ports and changes of profile.
    assert(translation_start(&a, 0));
    reply(request("GET /api/tags HTTP/", NULL),
          "{\"models\":[{\"name\":\"qwen:cloud\"}]}");
    finish(false);
    assert(translation_start(&a, 0));
    reply(request("GET /api/tags HTTP/", NULL), "{\"models\":[{\"name\":\"qwen2.5:0.5b\"}]}");
    json_t *body;
    FILE *client = request("POST /api/show HTTP/", &body);
    json_decref(body);
    reply(client, "{\"remote_host\":\"https://example.invalid\"}");
    finish(false);
    start(SHORT_SHEET);
    answer(generate(first, 2), valid);
    ++a.snapshot_epoch;
    finish(false);
    assert(!translation_start(&a, -1) && !translation_start(&a, 200));
    char port[6];
    COPY(port, getenv("PEAR_OLLAMA_PORT"));
    assert(!setenv("PEAR_OLLAMA_PORT", "80@outside", 1));
    assert(!translation_start(&a, 0));
    assert(!setenv("PEAR_OLLAMA_PORT", port, 1));
}

static void interrupted(void) {
    start(SHORT_SHEET);
    answer(generate(first, 2), valid);
    int result = event(TRANSLATION_DONE);
    ++sheet.generation; // same song and count, edited before UI dispatch
    translation_event(&a, result);
    check(false);

    // A cancel that arrives after inference but before dispatch must still win.
    start(SHORT_SHEET);
    answer(generate(first, 2), valid);
    result = event(TRANSLATION_DONE);
    translation_cancel(&a);
    translation_event(&a, result);
    check(false);

    start(SHORT_SHEET);
    FILE *pending = generate(first, 2);
    translation_cancel(&a);
    finish(false); // must complete without the server sending a response
    assert(!fclose(pending));
}

static char *saved(const char *name) {
    const char *value = getenv(name);
    if (!value) return NULL;
    char *copy = strdup(value);
    assert(copy);
    return copy;
}
static void restore(const char *name, char *value) {
    assert(!(value ? setenv(name, value, 1) : unsetenv(name)));
    const char *current = getenv(name);
    assert(value ? current && !strcmp(value, current) : !current);
    free(value);
}
int main(void) {
    alarm(15);
    for (size_t i = 0; i < LEN(rows); ++i) {
        COPY(sheet.source[i], rows[i].source);
        COPY(sheet.original[i], rows[i].original);
    }
    int server = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof local;
    assert(server >= 0 && !bind(server, (void *)&local, size));
    assert(!getsockname(server, (void *)&local, &size) && !listen(server, 1));
    unsigned port = ntohs(local.sin_port);
    assert(port && port != 11434);
    char number[6];
    snprintf(number, sizeof number, "%u", port);
    char *old_port = saved("PEAR_OLLAMA_PORT"), *old_model = saved("PEAR_OLLAMA_MODEL");
    assert(!setenv("PEAR_OLLAMA_PORT", number, 1) && !unsetenv("PEAR_OLLAMA_MODEL"));
    assert(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
    a.ring = ring_open(false);
    assert(a.ring && ring_accept(a.ring, server, OLLAMA));
    assert(ring_timeout(a.ring, 5000, TEST_END, false));
    success();
    batches(true);
    invalid();
    interrupted();
    local_only();
    translation_stop(&a);
    ring_close(a.ring);
    close(server);
    curl_global_cleanup();
    const char *configured = getenv("PEAR_OLLAMA_PORT");
    assert(configured && !strcmp(configured, number) && !getenv("PEAR_OLLAMA_MODEL"));
    restore("PEAR_OLLAMA_MODEL", old_model);
    restore("PEAR_OLLAMA_PORT", old_port);
    puts("Local lyric translation, batching, validation, stale results and cancellation passed.");
}
