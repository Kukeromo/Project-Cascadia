// SPDX-License-Identifier: GPL-2.0-only
/* Screenpad to A5 KMS, with synthetic 32-bit pixels and simulated copy engine. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32, dma_addr_t;
enum { W=768, H=1024, BOOT=1, PLANE=2, LAYER=3, PIXELS=W*H,
       DRM_MODE_ROTATE_0=1, DRM_MODE_ROTATE_MASK=15,
       APPLE_SGX_OVERLAY_QUERY=1, APPLE_SGX_OVERLAY_MAX_RECTS=16,
       SGX_CLCD_L0_BASE=0x44, SGX_KMS_ALIGN_PX=16, SGX_KMS_ALIGN=64 };
struct drm_rect { int x1,y1,x2,y2; };
struct drm_file { int id; };
struct drm_device { int id; };
struct drm_gem_object { u32 va, size, refs; };
struct drm_framebuffer { struct drm_gem_object *obj[1]; u32 pitches[1],offsets[1]; };
struct drm_plane_state {
    struct drm_framebuffer *fb;
    struct drm_rect src;
    bool visible;
    u32 rotation;
};
struct drm_crtc_state { bool active; };
struct drm_simple_display_pipe {
    struct { struct drm_device *dev; struct drm_plane_state *state; } plane;
    struct { struct drm_crtc_state *state; } crtc;
};
struct drm_apple_sgx_overlay_rect { uint16_t x,y,w,h; };
struct drm_apple_sgx_overlay {
    u32 flags,handle,pitch;
    uint16_t width,height;
    u32 nrects;
    struct drm_apple_sgx_overlay_rect rects[16];
    uint16_t out_width,out_height;
    u32 out_rotation;
};
struct apple_sgx_over { u32 va,stride,w,h,x,y,dw,dh; };
struct apple_sgx { u32 fb_w,fb_h,fb_stride; struct apple_sgx_kms *kms; };
struct apple_sgx_kms {
    struct apple_sgx *sgx;
    struct drm_simple_display_pipe pipe;
    char *clcd;
    dma_addr_t boot_pa,shown;
    bool flipped;
    u32 n_pointed,n_copied;
    int ov_lock;
    struct drm_file *ov_owner;
    struct drm_gem_object *ov_obj;
    u32 ov_pitch,ov_w,ov_h,ov_n;
    struct drm_rect ov_rects[16];
};
struct drm_modeset_acquire_ctx { int flag; };
struct drm_atomic_helper_damage_iter { int flag; };
static bool direct_scanout;
static struct drm_device dev;
static struct drm_file owner,other;
static struct drm_gem_object plane={0,W*H*4,0}, overlay={0x400000,4096*H,0};
static struct drm_framebuffer fb={{&plane},{W*4},{0}};
static struct drm_plane_state state={&fb,{0,0,W<<16,H<<16},true,DRM_MODE_ROTATE_0};
static struct drm_plane_state previous;
static struct drm_crtc_state crtc={true};
static struct apple_sgx_kms kms;
static struct apple_sgx chip={W,H,W,&kms};
static char clcd[128];
static u32 pixels[PIXELS],expected[PIXELS],base[PIXELS];
static u32 copies,full,waits,points,errors,programmed;
static bool pending;

#define READ_ONCE(x) (x)
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define round_down(x,n) ((x)&~((n)-1))
#define round_up(x,n) round_down((x)+(n)-1,n)
#define ilog2(x) __builtin_ctz(x)
#define container_of(p,t,m) ((t*)((char*)(p)-offsetof(t,m)))
#define DRM_RECT_INIT(x,y,w,h) {x,y,(x)+(w),(y)+(h)}
#define drm_rect_width(r) ((r)->x2-(r)->x1)
#define drm_rect_height(r) ((r)->y2-(r)->y1)
#define drm_plane_state_src(s) ((s)->src)
#define drm_rect_visible(r) (drm_rect_width(r)>0 && drm_rect_height(r)>0)
#define drm_rect_equals(a,b) (!memcmp((a),(b),sizeof(struct drm_rect)))
#define drm_err_ratelimited(...) (++errors)
#define drm_rect_rotate(r,w,h,rot) assert((rot)==DRM_MODE_ROTATE_0)
#define apple_sgx_bo_va(o) ((o)->va)
#define mutex_lock(m) do { assert(!*(m)); *(m)=1; } while (0)
#define mutex_unlock(m) do { assert(*(m)); *(m)=0; } while (0)
#define DRM_MODESET_LOCK_ALL_BEGIN(d,c,f,r) do { assert((d)==&dev); (c).flag=1; (r)=0; } while (0)
#define DRM_MODESET_LOCK_ALL_END(d,c,r) assert((c).flag)
#define drm_atomic_helper_damage_iter_init(i,o,s) ((i)->flag=1)
#define drm_atomic_for_each_plane_damage(i,r) \
    for (*(r)=(struct drm_rect)DRM_RECT_INIT(0,0,W,H); (i)->flag; (i)->flag=0)

static bool drm_rect_intersect(struct drm_rect *r,const struct drm_rect *b)
{
    r->x1=max(r->x1,b->x1); r->x2=min(r->x2,b->x2);
    r->y1=max(r->y1,b->y1); r->y2=min(r->y2,b->y2);
    return drm_rect_visible(r);
}
static void drm_rect_translate(struct drm_rect *r,int dx,int dy)
{
    r->x1+=dx; r->x2+=dx; r->y1+=dy; r->y2+=dy;
}
static bool apple_sgx_bo_contig(struct drm_gem_object *o,dma_addr_t *pa)
{
    assert(o==&plane); *pa=PLANE; return true;
}
static struct drm_gem_object *drm_gem_object_lookup(struct drm_file *f,u32 handle)
{
    assert((f==&owner || f==&other) && handle==LAYER);
    ++overlay.refs;
    return &overlay;
}
static void drm_gem_object_put(struct drm_gem_object *o)
{
    assert(o==&overlay && o->refs);
    if (!--o->refs) assert(!pending);
}
static void writel(u32 pa, char *addr)
{
    assert(addr==clcd+SGX_CLCD_L0_BASE && !pending);
    assert(pa==PLANE || (pa==BOOT && waits>0));
    programmed=pa; ++points;
}
static int apple_sgx_blt_sync(struct apple_sgx *gpu)
{
    assert(gpu==&chip); ++waits; pending=false;
    return 0;
}
enum { OV_PITCH=4096, ROW=OV_PITCH/4, DRM_MODE_ROTATE_90=2,
       DRM_MODE_ROTATE_180=4, DRM_MODE_ROTATE_270=8 };
struct box { int x0,y0,x1,y1; };
static int kturn, scr_rot, pl_w=W, pl_h=H, cw;
static u32 cv[PIXELS], storage[ROW*H];
static uint8_t *ov_map=(uint8_t *)storage;
static bool corrupt_stride;
#include "screenpad.inc"

static u32 blend(u32 bg, u32 fg)
{
    unsigned a=fg>>24;
    u32 rgb=0;
    for (unsigned shift=0;shift<24;shift+=8)
        rgb |= ((((bg>>shift)&255)*(255-a)+((fg>>shift)&255)*a)/255)<<shift;
    return rgb;
}
static int apple_sgx_fb_show(struct apple_sgx *gpu,u32 va,u32 stride,u32 w,u32 h,
                              u32 x,u32 y,unsigned rot,const struct apple_sgx_over *o)
{
    assert(gpu==&chip && kms.ov_lock && !rot);
    assert(stride==W && va==4*(W*y+x) && x+w<=W && y+h<=H);
    ++copies;
    if (w==W && h==H) ++full;
    if (o) {
        assert(overlay.refs && o->stride==ROW && o->dw==o->w && o->dh==o->h);
        assert(o->x+o->w<=w && o->y+o->h<=h);
        assert(o->va==overlay.va+4*((y+o->y)*ROW+x+o->x));
    }
    /* Read by the actual submitted texture address and row pitch. */
    for (u32 dy=0;dy<h;dy++) {
        u32 dst=(y+dy)*W+x;
        memcpy(pixels+dst,base+dst,w*4);
        if (o && dy-o->y<o->h) {
            u32 row=(o->va-overlay.va)/4+(dy-o->y)*(corrupt_stride?W:o->stride);
            assert(row+o->w<=ROW*H);
            for (u32 dx=0;dx<o->w;dx++) {
                u32 i=dst+o->x+dx;
                pixels[i]=blend(base[i],storage[row+dx]);
            }
        }
    }
    pending=true;
    return 0;
}
/* Match the Linux build for signed DRM sizes versus unsigned buffer dimensions. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "driver.inc"
#pragma GCC diagnostic pop

static void start(void)
{
    assert(!overlay.refs && !kms.ov_lock && !pending);
    memset(&kms,0,sizeof kms);
    memset(pixels,0,sizeof pixels);
    kms.clcd=clcd; kms.boot_pa=kms.shown=programmed=BOOT;
    kms.pipe.plane.state=&state; kms.pipe.plane.dev=&dev;
    kms.pipe.crtc.state=&crtc; kms.sgx=&chip;
    direct_scanout=true;
    copies=full=waits=points=errors=0;
    sgx_kms_update(&kms.pipe,&previous);
    assert(!copies && points==1 && programmed==PLANE);
    points=0;
}
static void controls(struct drm_apple_sgx_overlay *arg, unsigned turns, unsigned count)
{
    scr_rot=1<<turns;
    cw=(turns&1)?H:W;
    unsigned height=(turns&1)?W:H;
    memset(cv,0,sizeof cv);
    memset(storage,0xa5,sizeof storage);
    memcpy(expected,base,sizeof base);
    *arg=(struct drm_apple_sgx_overlay){.handle=LAYER,.pitch=OV_PITCH,
                                       .width=W,.height=H,.nrects=count};
    /* Nonzero origins and rectangles touching the last row and column. */
    for (unsigned n=0;n<count;n++) {
        unsigned x=(n%4+1)*cw/4-64, y=(n/4+1)*height/4-80;
        struct drm_apple_sgx_overlay_rect rect={x,y,64,80};
        box_to_plane(&rect,&arg->rects[n]);
        for (unsigned r=y;r<y+80;r++) {
            for (unsigned c=x;c<x+64;c++) {
                u32 color=(r*19u+c*61u+n)*0x9e3779b1u;
                cv[r*cw+c]=color;
                /* Independent forward mapping from logical controls to panel. */
                unsigned px,py;
                switch (turns) {
                case 0: px=c; py=r; break;
                case 1: px=r; py=H-1-c; break;
                case 2: px=W-1-c; py=H-1-r; break;
                default: px=W-1-r; py=c; break;
                }
                unsigned i=py*W+px;
                assert(px<W && py<H);
                expected[i]=blend(base[i],color);
            }
        }
    }
    to_plane(&(struct box){0,0,cw,(int)height});
    for (unsigned row=0;row<H;row++)
        for (unsigned col=W;col<ROW;col++)
            assert(storage[row*ROW+col]==0xa5a5a5a5u);
}

static int scene(unsigned turns, unsigned count)
{
    struct drm_apple_sgx_overlay arg;
    start();
    controls(&arg,turns,count);
    assert(!apple_sgx_kms_overlay(&chip,&owner,&arg));
    assert(points==1 && waits==1 && programmed==BOOT && !errors && full==1);
    assert(copies==(REVISED?1:count+1));
    assert(!kms.ov_lock && overlay.refs==1);
    bool match=!memcmp(pixels,expected,sizeof expected);
    unsigned submitted=copies;
    apple_sgx_kms_overlay_close(&chip,&owner);
    assert(!overlay.refs && !kms.ov_n && !kms.ov_obj);
    assert(copies==submitted+count && waits==2 && !errors);
    /* Closing queues a final background redraw. Drain it between scenes. */
    assert(pending && !apple_sgx_blt_sync(&chip));
    /* A deliberately wrong pitch can paint padding in transparent gaps outside
     * the damage rectangles, so test removal only for the valid geometry. */
    if (!corrupt_stride) assert(!memcmp(pixels,base,sizeof base));
    assert(match!=corrupt_stride);
    return submitted;
}
int main(void)
{
    for (unsigned i=0;i<PIXELS;i++) base[i]=(i*0x1f35d71u)&0xffffff;
    unsigned sum=0;
    for (unsigned t=0;t<4;t++)
        for (unsigned n=1;n<=16;n++)
            sum+=scene(t,n);
    assert(sum==(REVISED?64:608));
    printf("4096-byte overlay rows, 4 software orientations, 64 openings: %u copy submissions, 128/128 RGB comparisons passed.\n",sum);
    corrupt_stride=true;
    for (unsigned t=0;t<4;t++) scene(t,4);
    puts("Negative controls: 4/4 incorrect pitch simulations changed the image as expected.");
}
