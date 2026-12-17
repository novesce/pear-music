// SPDX-License-Identifier: GPL-3.0-only
// This test uses only a mock Unix listener in its own temporary runtime tree.
#include "app.h"
#include "discord.h"
#include <assert.h>
#include <errno.h>
#include <jansson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static struct app a;

static void pump(void) {
    assert(ring_timeout(a.ring, 8, TEST_END, false));
    for (;;) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(a.ring, &tag, &result, &more, true) == 1);
        if (tag == TEST_END) return;
        assert(tag >= DISCORD_START && tag < DISCORD_END);
        discord_event(&a, tag, result, more);
        discord_update(&a);
    }
}

static void exact(int fd, void *buf, size_t size) {
    unsigned char *p = buf;
    for (int i = 0; i < 100 && size; ++i) {
        ssize_t n = recv(fd, p, size, MSG_DONTWAIT);
        if (n < 0 && errno == EAGAIN) {
            pump();
            continue;
        }
        assert(n > 0);
        p += n;
        size -= n;
    }
    assert(!size);
}

static json_t *read_packet(int fd, int op) {
    unsigned char header[8];
    char data[4096];
    exact(fd, header, sizeof header);
    assert(header[0] == op && !header[1] && !header[2] && !header[3]);
    size_t size = header[4] + header[5] * 256;
    assert(size && size < sizeof data && !header[6] && !header[7]);
    exact(fd, data, size);
    json_t *obj = json_loadb(data, size, JSON_REJECT_DUPLICATES, NULL);
    assert(json_is_object(obj));
    return obj;
}

static void send_packet(int fd, int op, const char *message) {
    size_t len = strlen(message);
    assert(len < 256);
    unsigned char header[] = {op, 0, 0, 0, (unsigned char)len, 0, 0, 0};
    assert(send(fd, header, 5, MSG_NOSIGNAL) == 5);
    pump();
    assert(send(fd, header + 5, 3, MSG_NOSIGNAL) == 3);
    assert(send(fd, message, len, MSG_NOSIGNAL) == (ssize_t)len);
}

static const char *str(json_t *obj, const char *field) {
    const char *s = json_string_value(json_object_get(obj, field));
    assert(s);
    return s;
}

static json_t *activity(int fd) {
    json_t *request = read_packet(fd, 1);
    assert(!strcmp(str(request, "cmd"), "SET_ACTIVITY"));
    json_t *args = json_object_get(request, "args");
    assert(json_integer_value(json_object_get(args, "pid")) == getpid());
    json_t *data = json_incref(json_object_get(args, "activity"));
    char reply[128];
    snprintf(reply, sizeof reply, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%s\"}", str(request, "nonce"));
    json_decref(request);
    send_packet(fd, 1, reply);
    pump();
    return data;
}

static int start(int server) {
    discord_update(&a);
    int peer = accept4(server, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    assert(peer >= 0);
    json_t *hello = read_packet(peer, 0);
    assert(json_integer_value(json_object_get(hello, "v")) == 1);
    assert(!strcmp(str(hello, "client_id"), "1582405750058254399"));
    json_decref(hello);
    send_packet(peer, 1, "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\"}");
    return peer;
}

int main(void) {
    char runtime[] = "/tmp/pear-discord-XXXXXX";
    assert(mkdtemp(runtime) && !setenv("XDG_RUNTIME_DIR", runtime, 1));
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s/discord-ipc-1", runtime);
    int server = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    assert(server >= 0 && !bind(server, (void *)&addr, sizeof addr) && !listen(server, 3));
    a.ring = ring_open(false);
    assert(a.ring);
    a.have_song = a.playing = a.remote = true;
    a.position = 28;
    a.duration = 244;
    a.speed = 1;
    COPY(a.current.name, "A song");
    COPY(a.current.id, "12345678");
    COPY(a.current.artist, "An artist");
    COPY(a.current.art, "https://is1-ssl.mzstatic.com/image/cover/{w}x{h}bb.jpg");
    COPY(a.market, "th");
    discord_update(&a);
    assert(!a.discord);
    a.presence = true;
    a.guest = true;
    discord_update(&a);
    assert(!a.discord);
    a.guest = false;
    a.current.path = "/private/song.flac";
    discord_update(&a);
    assert(!a.discord);
    a.current.path = NULL;
    assert(accept(server, NULL, NULL) < 0 && errno == EAGAIN);
    for (int scenario = 0; scenario < 3; ++scenario) {
        a.playing = a.presence = true;
        a.current.path = NULL;
        a.speed = 1;
        if (scenario) COPY(a.current.art, "https://fake.mzstatic.com@other.example/not-cover");
        int fd = start(server);
        json_t *data = activity(fd);
        assert(json_integer_value(json_object_get(data, "type")) == 2);
        assert(!strcmp(str(data, "details"), "A song") && !strcmp(str(data, "state"), "An artist"));
        assert(!strcmp(str(data, "details_url"), "https://music.apple.com/th/song/12345678"));
        json_t *assets = json_object_get(data, "assets");
        if (!scenario)
            assert(!strcmp(str(assets, "large_image"), "https://is1-ssl.mzstatic.com/image/cover/512x512bb.jpg"));
        else assert(!assets);
        json_t *times = json_object_get(data, "timestamps");
        long long begin = json_integer_value(json_object_get(times, "start"));
        assert(llabs(time(NULL) - begin - 28) <= 1 && json_integer_value(json_object_get(times, "end")) - begin == 244);
        json_decref(data);
        assert(!strcmp(discord_status(&a), "Sharing now playing"));
        discord_update(&a);
        send_packet(fd, 3, "{\"ping\":true}");
        json_t *pong = read_packet(fd, 4);
        assert(json_is_true(json_object_get(pong, "ping")));
        json_decref(pong);
        if (!scenario) {
            a.speed = 2;
            discord_update(&a);
            data = activity(fd);
            times = json_object_get(data, "timestamps");
            begin = json_integer_value(json_object_get(times, "start"));
            assert(json_integer_value(json_object_get(times, "end")) - begin == 122);
            json_decref(data);
            a.playing = false;
        } else if (scenario == 1) a.presence = false;
        else a.current.path = "/private/song.flac";
        discord_update(&a);
        data = activity(fd);
        assert(json_is_null(data));
        json_decref(data);
        char buf;
        assert(recv(fd, &buf, 1, MSG_DONTWAIT) == 0);
        close(fd);
    }
    a.current.path = NULL;
    int fd = start(server);
    json_decref(activity(fd));
    unsigned char over[] = {1, 0, 0, 0, 1, 0, 1, 0};
    assert(send(fd, over, sizeof over, MSG_NOSIGNAL) == sizeof over);
    pump();
    assert(strstr(discord_status(&a), "unavailable"));
    close(fd);
    discord_close(&a);
    ring_close(a.ring);
    close(server);
    assert(!unlink(addr.sun_path) && !rmdir(runtime));
    puts("Isolated Discord IPC, opt-in, timing, privacy, ping and oversized payload checks passed.");
}
