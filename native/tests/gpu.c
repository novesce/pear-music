// SPDX-License-Identifier: GPL-3.0-only
// Offscreen exercise of the installed driver's descriptor heaps, not a mock.
// The explicit readback wait is for tests only.
#include "vk.h"
#include "software_glass.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { MAX_W = 349, MAX_H = 237, PIXELS = MAX_W*MAX_H };
static uint32_t bg[PIXELS], overlay[PIXELS], out[PIXELS], reference[PIXELS];
static bool in_place;

#define REQUIRE(cond) do { if (!(cond)) { \
    fprintf(stderr,"GPU regression at %s:%d: %s\n",__FILE__,__LINE__,#cond); \
    return false; } } while (0)

static bool frame(struct pear_gpu *g, bool update, const struct lens *lenses, unsigned count)
{
    int fd=gpu_draw(g,update ? bg : NULL,overlay,lenses,count);
    REQUIRE(fd>=-1);
    bool ok=gpu_readback(g,out);
    if (fd>=0) close(fd);
    REQUIRE(ok);
    return true;
}

// src is either the client's own overlay or one kept in the GPU's upload
// memory (gpu_ui_memory). That one is read in place, all of it: a region
// only limits what is copied from a client overlay.
static bool partial_frames(struct pear_gpu *g,unsigned w,unsigned h,const struct lens *lens,uint32_t *src)
{
    bool resident=src==gpu_ui_memory(g);
    const int32_t rects[][4]={
        { 7, 11, 18, 20 },                         // odd width, nonzero stride
        { INT32_MIN, -200, 5, 3 },                 // clip at upper left
        { (int32_t)w-1,(int32_t)h-1,INT32_MAX,INT32_MAX },
        { (int32_t)w, 10, INT32_MAX, 13 },         // outside
        { 1, 20, 1, 24 },                         // empty
        { INT32_MAX, 12, INT32_MIN, 13 },         // malformed
        { -800, 31, INT32_MAX, 39 }               // contiguous whole rows
    };
    // Paint a different pattern across the *entire* client buffer each
    // time. Pixels outside the update must remain from the previous frame.
    size_t bytes=(size_t)w*h*sizeof *out;
    memcpy(reference,out,bytes);
    for (unsigned j=0;j<sizeof rects/sizeof rects[0];j++) {
        const int32_t *r=rects[j];
        for (int32_t y=0;y<(int32_t)h;y++) for (int32_t x=0;x<(int32_t)w;x++) {
            unsigned i=(unsigned)y*w+(unsigned)x;
            src[i]=0xff000000u | ((j*0x204031u+i*11u)&0xffffffu);
            if (resident || (x>=r[0] && x<r[2] && y>=r[1] && y<r[3])) reference[i]=src[i];
        }
        int fd=gpu_draw_region(g,NULL,src,lens,1,r,NULL);
        REQUIRE(fd>=-1);
        bool ok=gpu_readback(g,out);
        if (fd>=0) close(fd);
        REQUIRE(ok && !memcmp(reference,out,bytes));
    }
    // An empty region cannot suppress a full upload after a background change.
    int fd=gpu_draw_region(g,bg,src,lens,1,rects[4],NULL);
    REQUIRE(fd>=-1);
    bool ok=gpu_readback(g,out);
    if (fd>=0) close(fd);
    REQUIRE(ok && !memcmp(src,out,bytes));
    return true;
}

static bool exercise(struct pear_gpu *g,unsigned w,unsigned h)
{
    unsigned n=w*h;
    REQUIRE(gpu_resize(g,w,h));
    REQUIRE(!gpu_readback(g,out));
    REQUIRE(gpu_draw(g,NULL,overlay,NULL,0)==-2);
    REQUIRE(gpu_draw(g,bg,overlay,NULL,1)==-2);
    struct lens lenses[256]={{0}};
    REQUIRE(gpu_draw(g,bg,overlay,lenses,257)==-2);
    memset(overlay,0,n*sizeof *overlay);
    // The final texel falls outside a multiple of the local workgroup size.
    for (unsigned i=0;i<n;i++) bg[i]=0xff115577;
    overlay[n-1]=0xff552233;
    overlay[0]=0x8000007f;
    REQUIRE(frame(g,true,NULL,0));
    REQUIRE(out[0]==0xff082aba && out[n-1]==overlay[n-1]);
    for (unsigned i=1;i<n-1;i++) REQUIRE(out[i]==bg[i]);

    // A uniform old field makes the pixel result independent of filtering.
    // Only the first submit uploads it. The overlay stays sharp throughout.
    struct backdrop_fade fade={.previous=1};
    for (unsigned i=0;i<FADE_SIDE*FADE_SIDE;i++) fade.field[i]=0xff553311;
    for (unsigned i=0;i<=2;i++) {
        fade.previous=1.f-.5f*i;
        int fd=gpu_draw_region(g,i ? NULL : bg,overlay,NULL,0,NULL,&fade);
        REQUIRE(fd>=-1 && gpu_readback(g,out));
        if (fd>=0) close(fd);
        REQUIRE(out[n-1]==overlay[n-1]);
        REQUIRE(out[1]==(i==0 ? 0xff553311 : i==1 ? 0xff334444 : bg[1]));
    }

    // Transition from no lenses to a lens without uploading the background.
    unsigned center=(h/2)*w+w/2;
    lenses[0]=(struct lens){w/2.f,h/2.f,90,80,25,8,0.7f,1};
    REQUIRE(frame(g,false,lenses,1));
    REQUIRE(out[center]!=bg[center]);
    REQUIRE(out[center-79*w-89]==bg[center]); // rounded corner
    REQUIRE(out[center-79*w]!=bg[center]);      // straight edge
    REQUIRE(partial_frames(g,w,h,lenses,overlay));
    uint32_t *resident=gpu_ui_memory(g);
    if (resident) REQUIRE(partial_frames(g,w,h,lenses,resident));
    in_place|=resident!=NULL;
    memset(overlay,0,n*sizeof *overlay);

    // Every other source texel is white. Blurred interiors must converge
    // near mid-gray instead of aliasing into bright or dark blocks.
    for (unsigned i=0;i<n;i++) bg[i]=((i%w+i/w)&1) ? 0xffffffff : 0xff000000;
    REQUIRE(frame(g,true,lenses,1));
    for (unsigned y=h/2-24;y<h/2+24;y++) for (unsigned x=w/2-36;x<w/2+36;x++) {
        uint32_t p=out[y*w+x];
        for (unsigned bit=0;bit<24;bit+=8) {
            int channel=(int)((p>>bit)&255);
            REQUIRE(abs(channel-128)<=10);
        }
    }
    memcpy(reference,out,n*sizeof *out);
    overlay[center]=0xff0055aa;
    REQUIRE(frame(g,false,lenses,1));
    REQUIRE(out[center]==overlay[center]);
    overlay[center]=0;
    REQUIRE(frame(g,false,lenses,1));
    REQUIRE(memcmp(reference,out,n*sizeof *out)==0);
    // Moving the visible instance to the final slot exercises the exact BDA limit.
    lenses[255]=lenses[0];
    lenses[0].opacity=0;
    REQUIRE(frame(g,false,lenses,256));
    REQUIRE(memcmp(reference,out,n*sizeof *out)==0);
    return true;
}

// Exercise the complete material on a colourful field. Odd dimensions force
// fractional taps at every blur level. Use a fractional outer boundary to
// avoid implementation-dependent SDF ties exactly at the shadow cutoff.
static bool match_software(struct pear_gpu *g,struct glass_optics opt)
{
    enum { W=MAX_W, H=MAX_H };
    struct lens panes[]={{128.25f,57.75f,134,27,19,25,1.2f,.91f},
                         {268.25f,146.25f,101,77,32,12,.75f,1},
                         {76.25f,179.25f,35,35,35,14,.7f,.86f}};
    REQUIRE(gpu_resize(g,W,H));
    opt.caustic=.84f;
    opt.dispersion=.36f;
    opt.magnify=.065f;
    opt.outer_catch=.6f;
    opt.rim_width=1.2f;
    gpu_glass_optics(g,&opt);
    for (unsigned y=0;y<H;y++) for (unsigned x=0;x<W;x++) {
        unsigned i=y*W+x;
        bg[i]=0xff000000u | x*255/W | (y*255/H)<<8 | (x+y)*255/(W+H)<<16;
        overlay[i]=i%29==0 ? 0xff238765 : i%7==0 ? 0x40081030 : 0;
    }
    struct software_glass *cache=NULL;
    for (int look=1;look<=6;look++) {
        int diffusion=look==3 ? 0 : look*15;
        struct glass_material m=glass_material(look,diffusion,93,2);
        gpu_glass(g,look,diffusion,93,2);
        REQUIRE(frame(g,look==1,panes,3));
        REQUIRE(glass_prepare(&cache,bg,W,H,1,&m,&opt,panes,3));
        glass_span(cache,reference,overlay,bg,0,W*H,false);
        unsigned peak=0,total=0;
        for (unsigned i=0;i<W*H;i++) {
            REQUIRE((reference[i]>>24)==255);
            if (overlay[i]>>24==255) REQUIRE(reference[i]==overlay[i]);
            for (int k=0;k<24;k+=8) {
                unsigned diff=abs((int)(reference[i]>>k&255)-(int)(out[i]>>k&255));
                if (diff>peak) peak=diff;
                total+=diff;
            }
        }
        // Different texture units can round a bilinear tap differently.
        // Check both local errors and systematic drift across the field.
        // The GeForce reference rounds up to 5.9% of channels by one
        // level. Allow 1/16 only for single-level differences.
        unsigned limit=W*H*3/(peak==1 ? 16 : 20);
        if (peak>3 || total>limit)
            fprintf(stderr,"Glass %d, max %u, total %u\n",look,peak,total);
        REQUIRE(peak<=3 && total<=limit);
    }
    glass_free(cache);
    return true;
}

static bool materials(struct pear_gpu *g)
{
    const unsigned w=256,h=192,center=w*(h/2)+w/2;
    struct lens pane={w/2.f,h/2.f,96,64,24,24,1,1};
    REQUIRE(gpu_resize(g,w,h));
    memset(overlay,0,sizeof overlay);
    for (unsigned i=0;i<w*h;i++) bg[i]=((i%w+i/w)&1) ? 0xffffffffu : 0xff000000u;
    // A clear face at zero diffusion transmits the original texture.
    gpu_glass(g,3,0,100,1);
    REQUIRE(frame(g,true,&pane,1));
    REQUIRE(out[center]==bg[center] && out[center+1]==bg[center+1]);
    // A slider edit must invalidate the cached pyramid without uploading
    // another backdrop. The area outside the lens must never become blurry.
    gpu_glass(g,3,100,100,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE((out[center]&255)>80 && (out[center+1]&255)<180);
    REQUIRE(out[0]==bg[0] && out[1]==bg[1]);
    gpu_glass(g,4,100,100,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE(abs((int)(out[center]&255)-128)<6);
    gpu_glass(g,4,100,50,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE(abs((int)(out[center]&255)-64)<4);
    gpu_glass(g,4,100,0,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE(!memcmp(out,bg,(size_t)w*h*4));

    // Regular glass has a clearer dock. Crystal should retain detail and
    // have no white specular rim over a flat field.
    gpu_glass(g,2,50,100,1);
    REQUIRE(frame(g,false,&pane,1));
    unsigned face=out[center]&255;
    pane.hh=40;
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE((out[center]&255)+25 < face);
    pane.hh=64;
    gpu_glass(g,6,0,100,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE((out[center]&255)<8);
    for (unsigned i=0;i<w*h;i++) bg[i]=0xff4d6591u;
    REQUIRE(frame(g,true,&pane,1));
    REQUIRE(out[center]==out[center-64*w]);
    unsigned crystal=out[center]&255;
    gpu_glass(g,5,45,100,2);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE((out[center]&255)>crystal+8);

    // Exercise dynamic diffusion on features large enough to distinguish
    // blur kernels. Switching back must match a freshly uploaded image.
    for (unsigned i=0;i<w*h;i++) bg[i]=(i%w&16) ? 0xffffffffu : 0xff000000u;
    gpu_glass(g,4,5,100,1);
    REQUIRE(frame(g,true,&pane,1));
    memcpy(reference,out,(size_t)w*h*4);
    gpu_glass(g,4,100,100,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE(memcmp(reference,out,(size_t)w*h*4));
    gpu_glass(g,4,5,100,1);
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE(!memcmp(reference,out,(size_t)w*h*4));

    // Window translucency changes the backdrop only. Check both full and
    // partial foreground coverage and the premultiplied bounds of vivid red.
    REQUIRE(gpu_translucency(g,60));
    gpu_glass(g,5,0,100,1);
    for (unsigned i=0;i<w*h;i++) bg[i]=0xff0000ffu;
    overlay[0]=0xff123456u;
    overlay[1]=0x80008000u;
    REQUIRE(frame(g,true,&pane,1));
    REQUIRE(out[0]==overlay[0] && out[1]==0xcc00804cu && out[2]==0x99000099u);
    REQUIRE(out[center]==0x99000099u);
    REQUIRE(gpu_translucency(g,100));
    REQUIRE(frame(g,false,&pane,1));
    REQUIRE(out[2]==bg[2] && out[0]==overlay[0]);

    // Outer drop shadow (26A434 shadowProfile cubic-odd polynomial) must decay
    // monotonically back to the flat backdrop with no ghost dark band at its tail.
    memset(overlay,0,(size_t)w*h*4);
    for (unsigned i=0;i<w*h;i++) bg[i]=0xff808080u;
    struct glass_optics opt = {
        .refraction=1.f, .dispersion=-1.f, .specular=1.f, .fresnel=1.f,
        .key_x=0.f, .key_y=-1.f, .saturation=1.f, .outer_catch=-1.f,
        .shadow=0.68f, .caustic=0.f, .rim_width=1.f, .magnify=0.f,
        .kf_m0={0.97120714f,-0.16421387f,-0.016494242f,0.12749985f},
        .kf_m1={-0.048786223f,0.85587746f,-0.016592238f,0.12749985f},
        .kf_m2={-0.048844453f,-0.1640854f,1.0034289f,0.12749985f},
        .kf_lobe0={1.0f,0.17364818f,0.0f,0.75f},
        .kf_lobe1={8.0f,0.6156615f,11.333333f,0.0f}
    };
    gpu_glass_optics(g,&opt);
    gpu_glass(g,2,50,100,2);
    REQUIRE(frame(g,true,&pane,1));
    unsigned edge = (unsigned)(pane.cx + pane.hw) + 1;
    unsigned prev = out[(h/2)*w + edge] & 255;
    REQUIRE(prev < 120);
    for (unsigned x = edge + 1; x < edge + 30 && x < w; x++) {
        unsigned cur = out[(h/2)*w + x] & 255;
        REQUIRE(cur >= prev);
        prev = cur;
    }
    REQUIRE(prev >= 127);
    REQUIRE(match_software(g,opt));
    opt.shadow = 0.f;
    gpu_glass_optics(g,&opt);
    return true;
}

static bool surfaces(struct pear_gpu *g)
{
    // Include overlapping and partly clipped controls and a fractional edge
    // straddling an 8-pixel boundary. Test both ends of the workgroup mask.
    enum { W=MAX_W, H=MAX_H, N=12 };
    const struct lens panes[N] = {
        {48,120,42,95,24,15,.5f,.85f}, {175,215,158,20,20,15,.8f,.88f},
        {130,20,65,16,16,12,.7f,.75f}, {265,20,51,16,16,12,.7f,.8f},
        {54,50,28,14,13,8,.5f,.9f},    {135,95,34,24,16,11,.7f,.8f},
        {170,136,49,28,22,12,.6f,.9f}, {219,72,28,20,17,13,.6f,.6f},
        {192,98,54,38,20,14,1,.8f},    {-3,178,21,17,11,8,.8f,1},
        {349,231,25,19,14,12,.8f,1},   {284.25f,149.5f,20,18,13,9,.8f,1}
    };
    REQUIRE(gpu_resize(g,W,H));
    gpu_glass(g,2,70,94,2);
    for (unsigned i=0;i<W*H;i++) {
        bg[i]=0xff000000u | ((i*0x31ca5u)&0xffffffu);
        overlay[i]=i%29==0 ? 0xff238765 : i%7==0 ? 0x40081030 : 0;
    }
    REQUIRE(frame(g,true,panes,N));
    memcpy(reference,out,sizeof reference);
    REQUIRE(reference[0]==overlay[0] && reference[149*W+284]!=bg[149*W+284]);
    // Rendering exactly the same stack via the unculled fallback must
    // produce identical pixels, including the high bit and overlapping rims.
    static const unsigned offsets[]={32,32-N,32-N/2};
    for (unsigned i=0;i<sizeof offsets/sizeof *offsets;i++) {
        struct lens shifted[32+N]={{0}};
        memcpy(shifted+offsets[i],panes,sizeof panes);
        REQUIRE(frame(g,false,shifted,offsets[i]+N));
        REQUIRE(!memcmp(reference,out,sizeof reference));
    }
    return true;
}

// Reconstruct a few tiles, move into unprepared tiles, then compare
// against the same scene after forcing a complete reconstruction.
static bool sparse(struct pear_gpu *g)
{
    struct lens small={-1,5,29,20,9,12,.7f,1};
    struct lens panes[]={{342,231,35,25,9,12,.8f,1},
                         {280,191,71,22,12,12,.85f,.6f},
                         {191.5f,64.25f,30,30,15,16,.8f,.8f}};
    struct lens full={175,119,176,120,20,12,.75f,1};
    REQUIRE(gpu_resize(g,MAX_W,MAX_H));
    for (unsigned step=0;step<4;step++) {
        for (unsigned i=0;i<PIXELS;i++)
            bg[i]=0xff000000u | ((i*0x31ca5u+step*0x72164u)&0xffffffu);
        gpu_glass(g,step==0 ? 3 : 2,step<2 ? 0 : 93,97,2);
        REQUIRE(frame(g,true,NULL,0));
        REQUIRE(frame(g,false,&small,1));
        REQUIRE(frame(g,false,panes,3));
        memcpy(reference,out,sizeof reference);
        REQUIRE(frame(g,false,panes,3));
        REQUIRE(!memcmp(reference,out,sizeof reference));
        REQUIRE(frame(g,true,&full,1));
        REQUIRE(frame(g,false,panes,3));
        REQUIRE(!memcmp(reference,out,sizeof reference));
        panes[1].cx-=57;
        panes[2].opacity=step==1 ? 0 : .7f;
    }
    return true;
}

int main(int argc,char **argv)
{
    if (argc>2) return 2;
    struct pear_gpu *g=gpu_open(NULL,NULL,argc==2 ? argv[1] : NULL,MAX_W,MAX_H);
    if (!g) return 1;
    bool ok=!gpu_resize(g,0,0) && exercise(g,MAX_W,MAX_H) &&
            exercise(g,264,196) && exercise(g,257,199) && materials(g) && surfaces(g) && sparse(g);
    gpu_close(g);
    if (!ok) return 1;
    printf("GPU readback passed: software glass comparison, glass styles, 12 overlapping surfaces, diffusion, premultiplied alpha, checkerboard, cache, dirty rectangles%s, resize and lens bounds.\n",
           in_place ? " (copied and in place)" : "");
    return 0;
}
