// SPDX-License-Identifier: GPL-3.0-only
// --unit never contacts Apple. No option tests the real signed-out player.
// --repeat reopens the same temporary signed-out profile. --login requires
// an isolated display. None of these tests require credentials or playback.
#include "app.h"
#include "firefox.h"
#include <assert.h>
#include <curl/curl.h>
#include <errno.h>
#include <ftw.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int cleanup(const char *path,const struct stat *st,int type,struct FTW *where)
{
    (void)st;
    (void)type;
    (void)where;
    return remove(path);
}
static void library(void *opaque,json_t *page)
{
    assert(page==NULL);
    ++*(int *)opaque;
}
static double now(void)
{
    struct timespec t;
    assert(!clock_gettime(CLOCK_MONOTONIC,&t));
    return t.tv_sec + t.tv_nsec*1e-9;
}

// Invoked through the real child launcher instead of Firefox in --unit.
static int browser_fixture(int argc, char **argv)
{
    assert(argc==9 && !strcmp(argv[3],"--profile") && !strcmp(argv[7],"--headless"));
    char dir[PATH_MAX];
    assert(snprintf(dir,sizeof dir,"%s/.browser",argv[4]) < PATH_MAX);
    assert(getenv("HOME") && !strcmp(getenv("HOME"),dir));
    assert(!getenv("XDG_CONFIG_HOME") && !getenv("XDG_DATA_HOME") && !getenv("XDG_CACHE_HOME"));
    assert(!getenv("XRE_PROFILE_PATH") && !getenv("XRE_PROFILE_LOCAL_PATH") && !getenv("MOZ_SAFE_MODE_RESTART"));
    assert(getenv("MOZ_DISABLE_AUTO_SAFE_MODE") && !strcmp(getenv("MOZ_DISABLE_AUTO_SAFE_MODE"),"1"));
    assert(getenv("MOZ_NEW_INSTANCE") && !strcmp(getenv("MOZ_NEW_INSTANCE"),"1"));
    assert(getpgrp()==getpid());
    char marker[PATH_MAX];
    assert(snprintf(marker,sizeof marker,"%s/fixture-started",dir) < PATH_MAX);
    FILE *file=fopen(marker,"w");
    assert(file && !fclose(file));
    return 0;
}

static void check_isolated_launch(struct ring *r, struct firefox *f, const char *home)
{
    char exe[PATH_MAX];
    ssize_t n=readlink("/proc/self/exe",exe,sizeof exe-1);
    assert(n>0 && n<(ssize_t)sizeof exe-1);
    exe[n]=0;
    assert(!setenv("PEAR_FIREFOX",exe,1));
    assert(!setenv("XRE_PROFILE_PATH",home,1) && !setenv("XRE_PROFILE_LOCAL_PATH",home,1));
    assert(!setenv("MOZ_SAFE_MODE_RESTART","1",1));
    assert(ring_timeout(r,10000,TEST_END,false));
    assert(firefox_play(f,"123",0));
    while (firefox_state(f)->pending || firefox_pid(f)) {
        uint64_t tag; int res; bool more;
        assert(ring_next(r,&tag,&res,&more,true)==1 && tag!=TEST_END);
        firefox_event(f,tag,res,more);
    }
    char profile[PATH_MAX], marker[PATH_MAX];
    assert(firefox_profile(f,profile));
    assert(snprintf(marker,sizeof marker,"%s/.browser/fixture-started",profile) < PATH_MAX);
    assert(!access(marker,F_OK));
    assert(!strcmp(getenv("HOME"),home) && !strcmp(getenv("XRE_PROFILE_PATH"),home));
    ring_unwatch(r,TEST_END);
}

int main(int argc,char **argv)
{
    if (argc>1 && !strcmp(argv[1],"--no-remote")) return browser_fixture(argc,argv);
    assert(!ff_guest_confirmed(false, true, 0, 30000));
    assert(!ff_guest_confirmed(false, false, 3000, 30000));
    assert(!ff_guest_confirmed(true, false, 0, 30000));
    assert(!ff_guest_confirmed(true, false, 3000, 14999));
    assert(ff_guest_confirmed(true, false, 3000, 15000));
    assert(ff_guest_confirmed(true, true, 0, 10));
    bool unit=argc==2 && !strcmp(argv[1],"--unit");
    bool login=argc==2 && !strcmp(argv[1],"--login");
    bool repeat=argc==2 && !strcmp(argv[1],"--repeat");
    assert(argc==1 || unit || login || repeat);
    char home[]="/tmp/pear-firefox-XXXXXX";
    assert(mkdtemp(home));
    const char *names[]={"HOME","XDG_DATA_HOME","XDG_CONFIG_HOME","XDG_CACHE_HOME","XDG_RUNTIME_DIR"};
    for (size_t i=0;i<LEN(names);i++) assert(!setenv(names[i],home,1));
    unsetenv("WAYLAND_DISPLAY");
    if (!login) unsetenv("DISPLAY");
    assert(!setenv("PULSE_SERVER","unix:/nonexistent/pear-test",1));
    assert(!setenv("DBUS_SESSION_BUS_ADDRESS","unix:path=/nonexistent/pear-test",1));
    assert(!unsetenv("SESSION_MANAGER"));
    char root[256];
    snprintf(root,sizeof root,"%s/player",home);

    sigset_t blocked;
    sigemptyset(&blocked); sigaddset(&blocked,SIGTERM); sigaddset(&blocked,SIGINT);
    assert(!sigprocmask(SIG_BLOCK,&blocked,NULL));
    assert(restrict_self());
    assert(!curl_global_init(CURL_GLOBAL_DEFAULT));
    struct ring *r=ring_open(false);
    assert(r && !firefox_new(r,"relative/path","us"));
    struct firefox *f=firefox_new(r,root,"us");
    assert(f && !firefox_state(f)->pending && !firefox_pid(f));
    int callbacks=0;
    assert(!firefox_play(f,"001",0));
    assert(!firefox_play(f,"ra.123')",0));
    assert(!firefox_play(f,"1",NAN));
    assert(!firefox_play(f,"123456789012345678901",0));
    assert(!firefox_favorite(f,"ra.123",true));
    assert(!firefox_library(f,UINT_MAX,library,&callbacks));
    json_t *ids=json_pack("[s,s]","123","123");
    assert(ids && !firefox_playlist_add(f,"pl.catalog",ids));
    assert(!firefox_playlist_add(f,"p.",ids));
    assert(!firefox_playlist_add(f,"p.unsafe/../tracks",ids));
    assert(!firefox_playlist_add(f,"p.abc%27",ids));
    assert(!firefox_playlist_add(f,"p.id?offset=10",ids));
    assert(!firefox_playlist_add(f,"p.id",NULL));
    assert(!json_array_append_new(ids,json_string("/tmp/local.wav")));
    assert(!firefox_playlist_add(f,"p.id",ids));
    json_decref(ids);
    assert(access(root,F_OK)==-1 && errno==ENOENT);

    if (unit) {
        // Never substitute an installed browser for a broken override.
        assert(!setenv("PEAR_FIREFOX","/nonexistent/pear-firefox",1));
        assert(!firefox_login(f));
        assert(!firefox_forget_pages(f) && !firefox_pid(f));
        assert(firefox_state(f)->account==FF_UNKNOWN && !firefox_take_login(f));
        // X_OK also succeeds for a searchable directory, which cannot launch a browser.
        char profile[PATH_MAX];
        assert(!setenv("PEAR_FIREFOX",home,1));
        assert(!firefox_profile(f,profile) && !firefox_login(f) && !firefox_forget_pages(f));
        assert(!setenv("PEAR_FIREFOX","/nonexistent/pear-firefox",1));
        assert(!firefox_play(f,"ra.978194965",0));
        assert(!firefox_state(f)->pending);
        assert(!firefox_library(f,0,library,&callbacks) && callbacks==1);
        assert(!setenv("PEAR_FIREFOX","/bin/false",1));
        assert(firefox_profile(f,profile) && strstr(profile,"/player/firefox"));
        assert(firefox_login(f));
        assert(firefox_state(f)->account==FF_SIGNING_IN && !firefox_state(f)->authorized);
        assert(firefox_forget_pages(f) && !firefox_forget_pages(f));
        assert(firefox_login(f) && !firefox_forget_pages(f));
        assert(!firefox_library(f,0,library,&callbacks) && callbacks==2);
        assert(!firefox_play(f,"123",0) && firefox_state(f)->pending);
        firefox_control(f,"stop",0);
        assert(!firefox_state(f)->pending && !firefox_state(f)->authorized && !firefox_take_login(f));
        assert(firefox_state(f)->account==FF_UNKNOWN && !firefox_pid(f));
        assert(firefox_play(f,"123",0));
        firefox_control(f,"stop",0); // Pending first-run preferences must not start the child.
        assert(!firefox_state(f)->pending);
        check_isolated_launch(r,f,home);
    } else {
        assert(ring_timeout(r,45000,TEST_END,false));
        double start=now();
        if (login) assert(firefox_login(f));
        else assert(firefox_library(f,0,library,&callbacks));
        for (;;) {
            uint64_t tag; int res; bool more;
            assert(ring_next(r,&tag,&res,&more,true)==1);
            assert(tag!=TEST_END);
            firefox_event(f,tag,res,more);
            const struct ff_state *state=firefox_state(f);
            assert(!state->playing && !state->authorized);
            if (login && !strcmp(state->message,"Apple sign-in is open in Firefox")) break;
            if (!state->pending) {
                fprintf(stderr,"%s\n",state->message);
                assert(!login && !strcmp(state->message,"Sign in to Apple Music first"));
                assert(callbacks==1 || (repeat && callbacks==2));
                fprintf(stderr,"%s profile signed-out verdict: %.3f s\n",
                        callbacks==1?"Fresh":"Reopened",now()-start);
                if (repeat && callbacks==1) {
                    start=now();
                    assert(firefox_library(f,0,library,&callbacks));
                    assert(firefox_state(f)->pending);
                    continue;
                }
                break;
            }
        }
    }
    firefox_free(f);
    ring_close(r);
    assert(waitpid(-1,NULL,WNOHANG)==-1 && errno==ECHILD);
    curl_global_cleanup();
    assert(!nftw(home,cleanup,32,FTW_PHYS|FTW_DEPTH));
    puts(unit?"Firefox validation and cancellation passed.":login?
        "Apple sign-in displayed on the isolated Firefox profile.":
        "Firefox BiDi, signed-out Apple Music detection and cleanup passed.");
}
