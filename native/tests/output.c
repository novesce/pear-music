// SPDX-License-Identifier: GPL-3.0-only
// Run with -Wl,--wrap=execv. No commands are executed. Fake pactl data
// names a temporary player, its child, a sibling and this test process.
#include "output.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static struct app app;
static pid_t player, descendant, sibling, owner;
static bool advertise, reject, mismatched, empty_inputs;
static bool server_down, unplugged;
static char record[] = "/tmp/pear-output-XXXXXX";
extern int __real_execv(const char *, char *const []);
static int (*volatile original)(const char *, char *const []) = __real_execv;

__attribute__((used, externally_visible))
int __wrap_execv(const char *path, char *const args[])
{
    if (!strcmp(path,"/usr/bin/pacman")) {
        if (strcmp(args[1],"-Q") || strcmp(args[2],"pipewire") ||
            strcmp(args[3],"pipewire-audio") || strcmp(args[4],"libpipewire") || args[5]) _exit(93);
        dprintf(1,"pipewire 1:1.6.12-1\npipewire-audio 1:1.6.12-1\nlibpipewire 1:1.6.12-%d\n",
                mismatched ? 2 : 1);
        _exit(0);
    }
    if (!strcmp(path,"/usr/bin/pw-cli")) {
        int signal = 0;
        if (strcmp(args[0],"pw-cli") || strcmp(args[1],"-m") || strcmp(args[2],"load-module") ||
            strcmp(args[3],"libpipewire-module-raop-discover") || !strstr(args[4],"node.virtual = true") ||
            !strstr(args[4],"priority.session = 0") || args[5] || strcmp(getenv("LC_ALL"),"C") ||
            prctl(PR_GET_PDEATHSIG, &signal) < 0 || signal != SIGKILL) _exit(94);
        const char *modules=getenv("PIPEWIRE_MODULE_DIR");
        if (*app.root && (!modules || !strstr(modules,"/pipewire/1_1.6.12-1"))) _exit(95);
        dprintf(1,"sess.latency.msec should be an integer multiple of rtp.ptime\n");
        if (reject) {
            dprintf(2," can't make bro");
            dprintf(2,"wser for _raop._tcp\n");
        }
        for (;;) pause();
    }
    if (strcmp(path, "/usr/bin/pactl") || strcmp(args[0], "pactl")) _exit(90);
    if (!strcmp(args[1], "-f") && !strcmp(args[2], "json") && !strcmp(args[3], "list")) {
        if (server_down) _exit(1);
        if (!strcmp(args[4], "sinks")) {
            if (unplugged) {
                dprintf(1, "[{\"name\":\"two\"}]");
                _exit(0);
            }
            dprintf(1, "[{\"name\":\"one\",\"description\":\"Output A\"},"
                       "{\"name\":\"--switch\"},{\"name\":\"wrong name\"},"
                       "{\"name\":\"123\"},{\"name\":\"bad.monitor\"},"
                       "{\"name\":\"dupe\"},{\"name\":\"dupe\"},");
            if (advertise)
                dprintf(1,"{\"name\":\"raop_output.room.7000\",\"description\":\"Room\"},"
                          "{\"name\":\"tv\",\"description\":\"TV\",\"properties\":{\"device.api\":\"chromecast\"}},"
                          "{\"name\":\"snap\",\"description\":\"Speaker\",\"properties\":{\"device.api\":\"snapcast\"}},"
                          "{\"name\":\"tunnel.local\",\"description\":\"spoof\\nname\"},");
            dprintf(1,
                       "{\"name\":\"two\"}]");
        } else if (!strcmp(args[4], "sink-inputs")) {
            if (empty_inputs) {
                dprintf(1, "[]");
                _exit(0);
            }
            dprintf(1, "[{\"index\":401,\"properties\":{\"application.process.id\":\"%d\"}},"
                       "{\"index\":402,\"properties\":{\"application.process.id\":%d}},"
                       "{\"index\":403,\"properties\":{\"application.process.id\":\"%d\"}},"
                       "{\"index\":404,\"properties\":{\"application.process.id\":\"%d\"}},"
                       "{\"index\":405,\"properties\":{\"application.process.id\":\"%dx\"}},"
                       "{\"index\":-1,\"properties\":{\"application.process.id\":\"%d\"}}]",
                    player, descendant, sibling, owner, player, player);
        } else _exit(91);
    } else if (!strcmp(args[1], "move-sink-input")) {
        int fd = open(record, O_WRONLY | O_APPEND | O_NOFOLLOW);
        if (fd < 0) _exit(92);
        dprintf(fd, "%s %s\n", args[2], args[3]);
        close(fd);
    } else _exit(93);
    _exit(0);
}
static void pump(void)
{
    for (;;) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(app.ring, &tag, &result, &more, true) == 1);
        assert(tag >= OUTPUT_DATA && tag < OUTPUT_END);
        if (output_event(&app, tag, result, more)) return;
    }
}
static void wait_child(pid_t child)
{
    int status;
    assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
}
static void warm_browser(int record_fd)
{
    app.local.pid = 0;
    app.remote = false;
    app.have_song = false;
    assert(output_override(&app, "pear-studio-1234", player));
    assert(output_override_state(&app) == 1);
    output_update(&app, player);
    app.have_song = app.remote = app.playing = app.pending = true;
    output_update(&app, player);
    assert(output_override_state(&app) == 1);
    app.pending = false;
    output_update(&app, player);
    assert(output_override_state(&app) == 0);
    pump();
    app.playing = false;
    output_update(&app, player);
    app.playing = true;
    output_update(&app, player);
    assert(output_override_state(&app) == 1);
    app.remote = app.playing = false;
    assert(output_override(&app, NULL, player));

    // An already-existing paused stream is moved on the initial scan.
    // First playback must not move it twice.
    app.remote = true;
    assert(output_override(&app, "pearcast-abcd", player));
    pump();
    app.playing = true;
    output_update(&app, player);
    assert(output_override_state(&app) == 1);
    app.remote = app.playing = false;
    assert(output_override(&app, NULL, player));

    // Playback can begin before an earlier empty scan finishes.
    app.remote = app.pending = true;
    empty_inputs = true;
    assert(output_override(&app, "pear-studio-ace", player));
    app.pending = empty_inputs = false;
    app.playing = true;
    output_update(&app, player);
    pump();
    output_update(&app, player);
    assert(output_override_state(&app) == 0);
    pump();
    assert(output_override_state(&app) == 1);
    app.remote = app.playing = false;
    assert(output_override(&app, NULL, player));

    // Replacing the original Firefox disarms the check entirely.
    assert(output_override(&app, "pear-studio-987", player));
    app.remote = app.playing = true;
    output_update(&app, sibling);
    output_update(&app, player);
    assert(output_override_state(&app) == 1);
    app.remote = app.playing = app.have_song = false;
    assert(output_override(&app, NULL, player));
    char moved[512] = {0};
    assert(read(record_fd, moved, sizeof moved - 1) > 0);
    assert(!strcmp(moved, "401 pear-studio-1234\n402 pear-studio-1234\n"
                          "401 pearcast-abcd\n402 pearcast-abcd\n"
                          "401 pear-studio-ace\n402 pear-studio-ace\n"));
    app.local.pid = player;
}
static void reconnect(int record_fd)
{
    app.local.pid = 0;
    assert(output_select(&app, 1, 0));
    uint64_t revision = output_revision(&app);
    unplugged = true;
    assert(output_refresh(&app));
    pump();
    assert(output_count(&app) == 2 && output_active(&app) == -1);
    assert(strstr(app.status, "unavailable") && !strcmp(output_selected(), "one"));
    server_down = true;
    assert(output_refresh(&app));
    pump();
    assert(output_count(&app) == 1 && !output_select(&app, 1, 0));
    assert(output_revision(&app) == revision && !strcmp(output_selected(), "one"));
    server_down = unplugged = false;
    assert(output_refresh(&app));
    pump();
    assert(output_active(&app) == 1 && output_revision(&app) == revision);

    // The worker is ready before the player has reconnected. Only the
    // first list operation sees an empty server. Check the later moves.
    app.local.pid = player;
    app.have_song = app.playing = empty_inputs = true;
    assert(output_override(&app, "pear-studio-cafe", 0));
    empty_inputs = false;
    pump();
    assert(output_override_state(&app) == 1 && output_revision(&app) != revision);
    assert(!output_lost(&app, "pear-studio-bad"));
    assert(output_lost(&app, "pear-studio-cafe"));
    assert(!output_overridden(&app) && !strcmp(output_selected(), "one"));
    char moved[128] = {0};
    assert(read(record_fd, moved, sizeof moved - 1) > 0);
    assert(!strcmp(moved, "401 pear-studio-cafe\n402 pear-studio-cafe\n"));

    // pactl can lose its connection before the worker reports the outage.
    server_down = true;
    assert(output_override(&app, "pear-studio-dec", 0));
    server_down = false;
    pump();
    assert(output_override_state(&app) == 1 && output_lost(&app, "pear-studio-dec"));
    memset(moved, 0, sizeof moved);
    assert(read(record_fd, moved, sizeof moved - 1) > 0);
    assert(!strcmp(moved, "401 pear-studio-dec\n402 pear-studio-dec\n"));

    // A permanent loss must finish, without a fallback move or a retry loop.
    empty_inputs = true;
    assert(output_override(&app, "pear-studio-ffee", 0));
    pump();
    assert(output_override_state(&app) < 0 && output_lost(&app, "pear-studio-ffee"));
    app.playing = app.have_song = empty_inputs = false;
    app.local.pid = 0;
    assert(output_select(&app, 0, 0));
    assert(!read(record_fd, moved, sizeof moved));
    app.local.pid = player;
}
static void private_modules(void)
{
    // Exercise the optional Arch-only branch with empty fixtures. The
    // wrapped pw-cli only checks argv and environment, never loads a file.
    if (access("/usr/bin/pacman",X_OK) ||
        !access("/usr/lib/pipewire-0.3/libpipewire-module-raop-discover.so",F_OK) ||
        !access("/usr/lib/pipewire-0.3/libpipewire-module-raop-sink.so",F_OK)) return;
    char base[]="/tmp/pear-module-XXXXXX";
    assert(!unsetenv("PIPEWIRE_MODULE_DIR") && mkdtemp(base));
    COPY(app.root,base);
    assert(!chdir(base) && !mkdir("pipewire",0700));
    assert(!mkdir("pipewire/1_1.6.12-1",0700) && !chdir("pipewire/1_1.6.12-1"));
    const char *names[]={"libpipewire-module-raop-discover.so","libpipewire-module-raop-sink.so"};
    for (size_t i=0; i<2; ++i) {
        int fd=open(names[i],O_CREAT|O_EXCL|O_WRONLY,0600);
        assert(fd>=0 && write(fd,"fixture",7)==7);
        close(fd);
    }
    mismatched=true;
    assert(output_discover(&app,true));
    pump();
    assert(!output_discovering(&app) && strstr(app.status,"packages"));
    mismatched=false;
    assert(output_discover(&app,true));
    pump();
    assert(output_discovering(&app) && !getenv("PIPEWIRE_MODULE_DIR"));
    pump(); // Successful wrapped pw-cli survives until its refresh.
    assert(output_discovering(&app) && output_discover(&app,false));
    assert(!unlink(names[0]) && !unlink(names[1]) && !chdir(base));
    assert(!rmdir("pipewire/1_1.6.12-1") && !rmdir("pipewire") && !chdir("/tmp") && !rmdir(base));
    *app.root=0;
}
int main(void)
{
    assert(original);
    assert(!setenv("PULSE_SERVER", "unix:/nonexistent/pear-test", 1));
    assert(!setenv("PIPEWIRE_REMOTE", "pear-test-disabled", 1));
    assert(!setenv("PULSE_SINK", "untouched", 1));
    assert(!unsetenv("PIPEWIRE_PROPS"));
    int record_fd = mkstemp(record);
    assert(record_fd >= 0);
    owner = getpid();
    int report[2], hold[2];
    assert(!pipe(report) && !pipe(hold));
    player = fork();
    assert(player >= 0);
    if (!player) {
        close(hold[1]);
        close(report[0]);
        descendant = fork();
        if (descendant < 0) _exit(1);
        if (descendant && write(report[1], &descendant, sizeof descendant) != sizeof descendant) _exit(2);
        close(report[1]);
        char c;
        if (read(hold[0], &c, 1) != 0) _exit(3);
        if (descendant) wait_child(descendant);
        _exit(0);
    }
    close(report[1]);
    assert(read(report[0], &descendant, sizeof descendant) == sizeof descendant);
    close(report[0]);
    sibling = fork();
    assert(sibling >= 0);
    if (!sibling) {
        close(hold[1]);
        char c;
        _exit(read(hold[0], &c, 1) != 0);
    }
    close(hold[0]);
    app.storage = area_new(2 * MIB, false);
    app.ring = ring_open(false);
    assert(app.ring && ring_timeout(app.ring, 15000, 999, false));
    assert(output_refresh(&app));
    pump();
    assert(output_count(&app) == 3 && !output_active(&app));
    assert(!strcmp(output_name(&app, 1), "Output A") && !strcmp(output_name(&app, 2), "two"));
    assert(!output_select(&app, -1, 0) && !output_select(&app, 3, 0));
    app.remote = true;
    assert(output_select(&app, 1, player));
    pump();
    assert(output_active(&app) == 1);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) {
        if (!output_child()) _exit(1);
        if (strcmp(getenv("PULSE_SINK"), "one")) _exit(2);
        _exit(!strstr(getenv("PIPEWIRE_PROPS"), "target.object=one"));
    }
    wait_child(child);
    assert(!strcmp(getenv("PULSE_SINK"), "untouched") && !getenv("PIPEWIRE_PROPS"));
    app.remote = false;
    app.local.pid = player;
    assert(output_select(&app, 0, 0));
    pump();
    assert(!output_active(&app));
    char output[512] = {0};
    assert(read(record_fd, output, sizeof(output) - 1) > 0);
    assert(!strcmp(output, "401 one\n402 one\n401 @DEFAULT_SINK@\n402 @DEFAULT_SINK@\n"));
    warm_browser(record_fd);
    reconnect(record_fd);
    app.offline = true;
    assert(!output_discovering(&app) && !output_discover(&app,true));
    app.offline = false;
    assert(output_discover(&app,true));
    assert(output_discovering(&app) && !output_discover(&app,true));
    advertise = true;
    pump(); // Refresh on the delayed discovery timer.
    assert(output_count(&app)==7 && output_discovering(&app));
    assert(!strcmp(output_name(&app,1),"AirPlay · Room"));
    assert(!strcmp(output_name(&app,2),"Google Cast · TV"));
    assert(!strcmp(output_name(&app,3),"Network · Speaker"));
    assert(!strcmp(output_name(&app,4),"Network · tunnel.local"));
    assert(output_select(&app,1,0));
    pump();
    assert(output_active(&app)==1 && !output_discover(&app,false));
    assert(output_select(&app,0,0));
    pump();
    assert(output_discover(&app,false) && !output_discovering(&app));
    advertise = false;
    pump();
    assert(output_count(&app)==3);
    reject = true;
    assert(output_discover(&app,true));
    pump();
    assert(!output_discovering(&app) && strstr(app.status,"Avahi"));
    reject = false;
    private_modules();
    assert(output_discover(&app,true));
    assert(output_refresh(&app)); // cancellation
    output_close(&app);
    ring_close(app.ring);
    area_free(&app.storage);
    close(hold[1]);
    wait_child(player);
    wait_child(sibling);
    close(record_fd);
    assert(!unlink(record));
    puts("Mocked output recovery, routing, child matching, network labels and RAOP discovery passed.");
}
