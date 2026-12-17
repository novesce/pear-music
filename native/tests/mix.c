// SPDX-License-Identifier: GPL-3.0-only
#include "app.h"
#include "mix.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void verify_kernels(int rate) {
    struct mixer *m = mix_new(rate);
    assert(m);
    struct mix_options settings = MIX_DEFAULTS;
    settings.energy = true;
    struct mix_frame a[512], b[512], y[512];
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {
            mix_request(m,MIX_OVERLAP,1,2350,settings);
            assert(mix_last_beat(m) == rate / 2 && mix_frames(m) == rate * 2);
        }
        for (int k = 0; k < rate*4; k += 512) {
            int n = rate*4-k;
            if (n > 512) n = 512;
            for (int j = 0; j < n; j++) {
                int i = k + j;
                float pulse = i % (rate / 2) < rate / 20 ? .5f : .05f;
                float x = pulse * sinf(6.28318531f * 100 * i / rate);
                float z = .9f * sinf(6.28318531f * 1300 * i / rate);
                a[j] = (struct mix_frame){x,x};
                b[j] = (struct mix_frame){z,z};
            }
            mix_render(m,a,b,y,n);
            if (!pass) assert(!memcmp(a,y,n*sizeof *a));
            else if (k > rate*3) assert(!memcmp(b,y,n*sizeof *b));
            for (int j = 0; j < n; j++)
                assert(fabsf(y[j].l) <= .961f && y[j].r == y[j].l);
        }
    }
    mix_request(m,MIX_ECHO,1,1200,settings);
    mix_render(m,NULL,NULL,y,512);
    float peak = 0;
    for (unsigned i = 0; i < LEN(y); i++) peak = fmaxf(peak,fabsf(y[i].l));
    assert(peak > .02f);
    mix_request(m,MIX_DIRECT,0,0,settings);
    mix_render(m,NULL,NULL,y,512);
    for (unsigned i = 0; i < LEN(y); i++) assert(!y[i].l && !y[i].r);
    mix_free(m);
}

// 3 seconds of uncompressed mono 8-bit PCM. These files are synthetic,
// private to this test and only streamed to memory or mpv's null sink.
static int write_sample(char *name, int frequency) {
    int fd = mkstemps(name,4);
    assert(fd >= 0);
    unsigned char wave[44 + 24000] = {
        'R','I','F','F',0xe4,0x5d,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,1,0,0x40,0x1f,0,0,0x40,0x1f,0,0,1,0,8,0,
        'd','a','t','a',0xc0,0x5d,0,0
    };
    for (int i = 0; i < 24000; i++) wave[i+44] = (unsigned char)(128 + 64 * sin(6.283185307 * frequency * i / 8000));
    assert(write(fd,wave,sizeof wave) == sizeof wave);
    assert(!lseek(fd,0,SEEK_SET));
    return fd;
}
static void read_sample(struct ring *ring,int left,int right) {
    struct mix_options o = MIX_DEFAULTS;
    o.adaptive = false;
    pid_t child = 0;
    int fd = mix_stream(ring,left,"wav",right,"wav",o,&child);
    assert(fd >= 0 && child > 0);
    FILE *in = fdopen(fd,"rb");
    char header[44];
    assert(in && fread(header,1,sizeof header,in) == sizeof header);
    assert(!memcmp(header,"RIFF",4) && !memcmp(header+8,"WAVE",4));
    struct mix_frame sample[512];
    int frame_count = 0, crossings[5] = {0};
    float previous = 0;
    size_t n;
    while ((n = fread(sample,sizeof *sample,LEN(sample),in))) {
        for (size_t i = 0; i < n; i++) {
            assert(frame_count < 5*48000);
            float x = sample[i].l;
            assert(isfinite(x) && x == sample[i].r && fabsf(x) < .961f);
            if (x > 0 && previous <= 0) crossings[frame_count/48000]++;
            previous = x;
            frame_count++;
        }
    }
    assert(!ferror(in));
    fclose(in);
    int status;
    assert(waitpid(child,&status,0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(frame_count == 5*48000);
    assert(abs(crossings[0] - 220) <= 1 && abs(crossings[4] - 880) <= 1);
}
static void step(struct app *a) {
    uint64_t tag;
    int result;
    bool more;
    assert(ring_next(a->ring,&tag,&result,&more,true) == 1 && tag != TEST_END);
    assert(tag >= MPV_READ && tag <= MPV_EXIT);
    local_event(a,tag,result,more);
    if (a->status[0] && strcmp(a->status,"Auto Mix finished")) {
        fprintf(stderr,"Unexpected error: %s\n",a->status);
        abort();
    }
}
int main(void) {
    assert(!mix_new(7999) && !mix_new(192001));
    assert(mix_window(6,180,178,2) == 1000 && mix_window(10,6,2,1) == 2000);
    assert(!mix_window(6,180,180,1) && !mix_window(6,NAN,0,1));
    assert(mix_curve(.5f,true) > mix_curve(.5f,false));
    verify_kernels(44100);
    verify_kernels(48000);
    verify_kernels(96000);
    static struct app a;
    assert(restrict_self());
    a.ring = ring_open(false);
    assert(a.ring);
    local_init(&a);
    a.local.muted_test = true;
    a.speed = 2;
    a.equalizer = 1;
    a.volume = .1;
    char first[] = "/tmp/pear-mix-XXXXXX.wav", second[] = "/tmp/pear-mix-XXXXXX.wav";
    int left = write_sample(first,220), right = write_sample(second,880);
    read_sample(a.ring,left,right);
    close(left);
    close(right);
    assert(ring_timeout(a.ring,10000,TEST_END,false));
    assert(!local_mix(&a,first,first,MIX_DEFAULTS));
    assert(!local_mix(&a,first,"https://example.invalid/file.wav",MIX_DEFAULTS));
    a.status[0] = 0;
    assert(local_mix(&a,first,second,MIX_DEFAULTS));
    step(&a);
    local_stop(&a); // Cancel between the two pinned opens.
    assert(a.local.mix_input == -1 && !a.local.opening && !a.local.pid);
    assert(local_mix(&a,first,second,MIX_DEFAULTS));
    while (a.pending || !a.playing) step(&a);
    assert(a.local.mix_worker > 0);
    local_control(&a,"pause",0);
    while (a.playing) step(&a);
    local_control(&a,"speed",1.5);
    local_control(&a,"eq",2);
    local_control(&a,"eq",3);
    local_control(&a,"eq",0);
    local_control(&a,"toggle",0);
    while (a.local.pid) step(&a);
    assert(!a.auto_advance && !a.playing && !strcmp(a.status,"Auto Mix finished"));
    local_free(&a);
    ring_close(a.ring);
    assert(waitpid(-1,NULL,WNOHANG) < 0 && errno == ECHILD);
    assert(!unlink(first) && !unlink(second));
    puts("Auto Mix tempo, spectral fade, echo, two-file stream, EQ and null-output controls passed.");
}
