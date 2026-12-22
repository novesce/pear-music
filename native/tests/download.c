// SPDX-License-Identifier: GPL-3.0-only
// Synthetic input, temporary HOME, no network unless a loopback fixture is supplied.
#include "app.h"
#include "download.h"
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void complete(struct app *a) {
    while (download_active(a)) {
        uint64_t tag;
        int result;
        bool more;
        assert(ring_next(a->ring,&tag,&result,&more,true)==1);
        assert(tag>=660 && tag<680);
        download_event(a,tag,result,more);
    }
}
static void make_wav(const char *path) {
    unsigned char data[44 + 24000] = {
        'R','I','F','F',0xe4,0x5d,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,1,0,0x40,0x1f,0,0,0x40,0x1f,0,0,1,0,8,0,
        'd','a','t','a',0xc0,0x5d,0,0
    };
    memset(data+44,128,24000);
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600);
    assert(fd>=0);
    assert(write(fd,data,sizeof data)==sizeof data);
    close(fd);
}
// Same representative keys and ambiguity rules as DownloadSourcesTests.cs.
// Both HOME and XDG_CONFIG_HOME point to this disposable test fixture.
static void put(const char *name,const char *text) {
    int fd=open(name,O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);
    size_t n=strlen(text);
    assert(fd>=0 && write(fd,text,n)==(ssize_t)n);
    close(fd);
}
static void expect_lookup(struct app *a,const struct song *song,const char *message) {
    int before=a->tabs[FILES].n;
    assert(download_song(a,song));
    complete(a);
    assert(strstr(download_status(a),message));
    assert(a->tabs[FILES].n==before+(!strcmp(message,"Saved")));
}
static unsigned plays;
static bool mock_player(struct app *a, const struct song *song, int fd) {
    assert(!strcmp(song->id,"99") && !song->path && fd>=0);
    struct stat st;
    assert(!fstat(fd,&st));
    if (plays==0) assert(S_ISREG(st.st_mode));
    else assert(S_ISFIFO(st.st_mode));
    ++plays;
    download_cancel_pending_play(a); // Playback owns it now.
    char data[4096];
    ssize_t n = read(fd,data,sizeof data);
    assert(n >= 4 && !memcmp(data,"fLaC",4));
    while ((n=read(fd,data,sizeof data))>0) {}
    assert(n==0);
    return true;
}
static void check_sources(struct app *a,const char *base,unsigned port) {
    a->offline=true;
    assert(!chdir(base));
    assert(!mkdir("pear-music",0700));
    struct song song={.id="99",.artist="BEYONCE",.name="Don't Go 1"};
    make_wav("Music/Beyoncé – Don’t Go #1.wav");
    a->guest=true;
    assert(!download_song(a,&song));
    a->guest=false;
    song.video=true;
    assert(!download_song(a,&song));
    song.video=false;
    expect_lookup(a,&song,"Saved");
    assert(!unlink("Music/Beyoncé – Don’t Go #1.wav"));
    assert(!mkdir("Sources",0700));
    assert(!mkdir("Sources/Band",0700));
    assert(!mkdir("Sources/Band/First Album",0700));
    char config[512];
    const char *prefs="pear-music/preferences.json";
    snprintf(config,sizeof config,"{\"folder\":\"%s/Sources\"}",base);
    put(prefs,config);
    song=(struct song){.id="99",.artist="Band",.name="Track Name",.album="First Album"};
    make_wav("Sources/Band/First Album/03 - Track Name.wav");
    expect_lookup(a,&song,"Saved");
    COPY(song.album,"Another Album");
    expect_lookup(a,&song,"No matching");
    COPY(song.album,"First Album");
    make_wav("Sources/Band - Track Name.wav");
    expect_lookup(a,&song,"Multiple");
    make_wav("Sources/99.wav");
    expect_lookup(a,&song,"Saved"); // Numeric ID outranks two names.
    // The mocked renderer should never see an ordinary WAV disguised as FLAC.
    make_wav("Sources/99.flac");
    int count = a->tabs[FILES].n;
    assert(download_lossless(a,&song,mock_player));
    complete(a);
    assert(!plays && strstr(a->status,"valid FLAC"));
    assert(!unlink("Sources/99.flac"));
    // Valid metadata but no valid first FLAC frame must be rejected as well.
    int original=open(a->tabs[FILES].songs[0].path,O_RDONLY);
    int corrupt=open("Sources/99.flac",O_WRONLY|O_CREAT|O_EXCL,0600);
    unsigned char header[64];
    assert(original>=0 && corrupt>=0 && read(original,header,sizeof header)==sizeof header);
    header[4]=128; // Make STREAMINFO the only metadata block.
    memset(header+42,0,sizeof header-42);
    assert(write(corrupt,header,sizeof header)==sizeof header);
    close(original); close(corrupt);
    assert(download_lossless(a,&song,mock_player));
    complete(a);
    assert(!plays && strstr(a->status,"valid FLAC"));
    assert(!unlink("Sources/99.flac"));
    assert(!link(a->tabs[FILES].songs[0].path,"Sources/99.flac"));
    char folder[512], links[512];
    snprintf(folder,sizeof folder,"%s/Sources",base);
    snprintf(links,sizeof links,"%s/map.json",base);
    assert(download_sources(a,folder,""));
    assert(!download_sources(a,base,NULL));
    assert(!download_sources(a,"/",""));
    assert(!download_sources(a,"relative",NULL));
    assert(!download_sources(a,NULL,"https://example.invalid/private.json"));
    put(prefs,"malformed"); // Both native overrides bypass invalid desktop settings.
    assert(download_lossless(a,&song,mock_player));
    download_cancel_pending_play(a);
    COPY(a->status,"New track");
    complete(a);
    assert(!plays && !strcmp(a->status,"New track") && !strcmp(download_status(a),"Cancelled"));
    assert(download_lossless(a,&song,mock_player));
    complete(a);
    assert(plays==1 && strstr(a->status,"Local FLAC") && strstr(a->status,"8000 Hz"));
    assert(a->tabs[FILES].n==count);
    assert(!unlink("Sources/99.flac"));
    expect_lookup(a,&song,"Saved");
    assert(download_sources(a,"",""));
    expect_lookup(a,&song,"No matching");
    assert(download_sources(a,NULL,NULL));
    expect_lookup(a,&song,"Could not scan");
    put(prefs,config);
    make_wav("Sources/Band/99.wav");
    expect_lookup(a,&song,"Multiple");
    assert(!unlink("Sources/Band/99.wav"));
    make_wav("Sources/テスト - バンド.wav");
    struct song japanese={.id="98765",.artist="テスト",.name="バンド"};
    expect_lookup(a,&japanese,"Saved");
    COPY(japanese.name,"ハント");
    expect_lookup(a,&japanese,"No matching");
    assert(!symlink("99.wav","Sources/555.wav"));
    assert(!symlink("../Sources","Sources/loop"));
    make_wav("Sources/.555.wav");
    struct song hidden={.id="555",.name="Not Here"};
    expect_lookup(a,&hidden,"No matching");
    snprintf(config,sizeof config,"{\"folder\":\"%s\"}",base);
    put(prefs,config);
    expect_lookup(a,&song,"Could not scan");
    snprintf(config,sizeof config,"{\"folder\":\"%s/Sources\",\"manifest\":\"%s/map.json\"}",base,base);
    put(prefs,config);
    put("map.json","{\"99\":\"https://music.apple.com/private.wav\"}");
    expect_lookup(a,&song,"source JSON");
    put("map.json","{\"99\":\"https://x.invalid/a\",\"99\":\"https://x.invalid/b\"}");
    expect_lookup(a,&song,"source JSON");
    put("map.json","{\"99\":\"https://x.invalid/source?token=private\"}");
    expect_lookup(a,&song,"online session"); // Explicit mapping outranks ID file.
    assert(!strstr(a->status,"private"));
    assert(download_sources(a,NULL,""));
    expect_lookup(a,&song,"Saved"); // Disable inherited manifest, retain desktop folder.
    assert(download_sources(a,"",links));
    expect_lookup(a,&song,"online session"); // Explicit manifest, no folder.
    assert(download_song(a,&song));
    download_cancel(a);
    complete(a);
    assert(!strcmp(download_status(a),"Cancelled"));
    if (port) {
        a->offline=false;
        snprintf(config,sizeof config,"{\"99\":\"https://127.0.0.1:%u/file?token=private\"}",port);
        put("map.json",config);
        expect_lookup(a,&song,"Saved");
        struct list *saved=&a->tabs[FILES];
        assert(strstr(saved->songs[saved->n-1].path,"Band - Track Name"));
        assert(!strstr(saved->songs[saved->n-1].path,"private"));
        count=saved->n;
        assert(download_lossless(a,&song,mock_player));
        complete(a);
        assert(plays==1 && strstr(a->status,"invalid FLAC"));
        snprintf(config,sizeof config,"{\"99\":\"https://127.0.0.1:%u/stream?token=private\"}",port);
        put("map.json",config);
        assert(download_lossless(a,&song,mock_player));
        complete(a);
        assert(plays==2 && strstr(a->status,"HTTPS FLAC") && !strstr(a->status,"private"));
        assert(saved->n==count);
        puts("Progressive HTTPS FLAC, no file persistence and malformed body checks passed.");
    }
    assert(!unlink("Sources/テスト - バンド.wav") && !unlink("Sources/99.wav"));
    assert(!unlink("Sources/555.wav") && !unlink("Sources/loop") && !unlink("Sources/.555.wav"));
    assert(!unlink("Sources/Band - Track Name.wav") && !unlink("Sources/Band/First Album/03 - Track Name.wav"));
    assert(!unlink("map.json") && !unlink(prefs) && !rmdir("pear-music"));
    assert(!rmdir("Sources/Band/First Album") && !rmdir("Sources/Band") && !rmdir("Sources"));
    assert(!chdir("/tmp"));
    puts("Catalog source ID, folder, artist/title/album, manifest priority and ambiguity checks passed.");
}
int main(int argc,char **argv) {
    assert(download_url_supported("https://example.invalid/a/b%20c.wav?x=1&v=2"));
    assert(!download_url_supported("https://music.apple.com./song.wav"));
    assert(!download_url_supported("https://audio-ssl.itunes.apple.com/song.wav"));
    assert(!download_url_supported("http://example.invalid/song.wav"));
    assert(!download_url_supported("https://example.invalid/file.m3u8"));
    assert(!download_url_supported("https://example.invalid/song.wav#foo"));
    assert(!download_url_supported("https://example.invalid/song.mp3\"\noutput=bad"));
    assert(!download_url_supported("https://user:pass@example.invalid/name.wav"));
    assert(!download_url_supported("file:///tmp/file.wav"));
    char base[]="/tmp/pear-offline-test-XXXXXX";
    assert(mkdtemp(base) && !setenv("HOME",base,1));
    assert(!setenv("XDG_CONFIG_HOME",base,1));
    char path[512],symlink_path[512],invalid[512];
    snprintf(path,sizeof path,"%s/My song.wav",base);
    snprintf(symlink_path,sizeof symlink_path,"%s/link.wav",base);
    snprintf(invalid,sizeof invalid,"%s/invalid.mka",base);
    make_wav(path);
    assert(!symlink(path,symlink_path));
    make_wav(invalid);
    static struct app a;
    assert(lists_init(&a));
    a.storage=area_new(2*MIB,false);
    a.offline=true;
    assert(restrict_self());
    a.ring=ring_open(false);
    assert(a.ring && ring_timeout(a.ring,10000,TEST_END,false));
    assert(!download_start(&a,DOWNLOAD_AUDIO,"https://example.invalid/song.wav"));
    assert(!download_start(&a,DOWNLOAD_FLAC,symlink_path));
    assert(!download_start(&a,DOWNLOAD_ATMOS_SPEAKERS,path));
    assert(download_start(&a,DOWNLOAD_FLAC,path));
    assert(!download_start(&a,DOWNLOAD_FLAC,path));
    complete(&a);
    struct list *saved=&a.tabs[FILES];
    assert(saved->n==1 && strstr(download_status(&a),"Saved"));
    char check[4];
    int fd=open(saved->songs[0].path,O_RDONLY);
    assert(fd>=0 && read(fd,check,4)==4 && !memcmp(check,"fLaC",4));
    close(fd);
    assert(download_start(&a,DOWNLOAD_FLAC,path));
    complete(&a);
    assert(saved->n==2 && strstr(saved->songs[1].path,"My song (2).flac"));
    assert(download_start(&a,DOWNLOAD_FLAC,invalid));
    complete(&a);
    assert(saved->n==2 && strstr(download_status(&a),"Could not"));
    assert(download_start(&a,DOWNLOAD_FLAC,path));
    download_cancel(&a);
    complete(&a);
    assert(!strcmp(download_status(&a),"Cancelled") && saved->n==2);
    unsigned port=0;
    if (argc==2) {
        char url[256];
        assert(sscanf(argv[1],"%u",&port)==1 && port>0 && port<65536);
        snprintf(url,sizeof url,"https://127.0.0.1:%u/fixture.wav?test=1&v=2",port);
        a.offline=false;
        assert(download_start(&a,DOWNLOAD_AUDIO,url));
        complete(&a);
        assert(saved->n==3 && strstr(saved->songs[2].path,"/fixture.wav"));
        assert(download_start(&a,DOWNLOAD_FLAC,url));
        complete(&a);
        assert(saved->n==4 && strstr(saved->songs[3].path,"/fixture.flac"));
        snprintf(url,sizeof url,"https://127.0.0.1:%u/corrupt.wav",port);
        assert(download_start(&a,DOWNLOAD_AUDIO,url));
        complete(&a);
        assert(saved->n==4 && strstr(download_status(&a),"Could not"));
        puts("Loopback HTTPS direct file, conversion and invalid content checks passed.");
    }
    check_sources(&a,base,port);
    assert(download_start(&a,DOWNLOAD_FLAC,path));
    download_free(&a);
    ring_close(a.ring);
    assert(waitpid(-1,NULL,WNOHANG)<0 && errno==ECHILD);
    for (int i=0; i<saved->n; ++i) assert(!unlink(saved->songs[i].path));
    assert(!unlink(path) && !unlink(symlink_path) && !unlink(invalid));
    snprintf(path,sizeof path,"%s/Music/Pear Music",base);
    assert(!rmdir(path));
    snprintf(path,sizeof path,"%s/Music",base);
    assert(!rmdir(path) && !rmdir(base));
    area_free(&a.storage);
    puts("URL validation, FLAC conversion, safe naming, cancellation and private staging checks passed.");
}
