// SPDX-License-Identifier: GPL-2.0-only
/* Apple SGX KMS with simulated plane, buffers and copy engine. No real device. */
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
static struct drm_gem_object plane={0,W*H*4,0}, overlay={0x400000,W*H*4,0};
static struct drm_framebuffer fb={{&plane},{W*4},{0}};
static struct drm_plane_state state={&fb,{0,0,W<<16,H<<16},true,DRM_MODE_ROTATE_0};
static struct drm_plane_state previous;
static struct drm_crtc_state crtc={true};
static struct apple_sgx_kms kms;
static struct apple_sgx chip={W,H,W,&kms};
static char clcd[128];
static uint8_t pixels[PIXELS],alpha[PIXELS],expected[PIXELS];
static u32 copies,full,waits,points,errors,programmed;
static bool reject_copy,fail_wait,pending;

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
    if (fail_wait) { fail_wait=false; return -EIO; }
    return 0;
}
static uint8_t base(u32 i) { return (i*17u+i/W)%229u; }
static int apple_sgx_fb_show(struct apple_sgx *gpu,u32 va,u32 stride,u32 w,u32 h,
                              u32 x,u32 y,unsigned rot,const struct apple_sgx_over *o)
{
    assert(gpu==&chip && kms.ov_lock && !rot);
    assert(stride==W && va==4*(W*y+x) && x+w<=W && y+h<=H);
    ++copies;
    if (w==W && h==H) ++full;
    if (reject_copy) { reject_copy=false; return -EBUSY; }
    if (o) {
        assert(overlay.refs && o->stride==W && o->dw==o->w && o->dh==o->h);
        assert(o->x+o->w<=w && o->y+o->h<=h);
        assert(o->va==overlay.va+va+4*(o->x+o->y*W));
    }
    /* One grayscale channel of a straight-alpha blend. Later jobs wait
     * for earlier jobs, and the final job still needs explicit completion. */
    for (u32 dy=0; dy<h; ++dy)
        for (u32 dx=0; dx<w; ++dx) {
            u32 i=(y+dy)*W+x+dx;
            u32 a=(o && dx-o->x<o->w && dy-o->y<o->h) ? alpha[i] : 0;
            pixels[i]=(255*a+base(i)*(255-a))/255;
        }
    pending=true;
    return 0;
}

#include "actual.inc"

static void clear_counts(void) { copies=full=waits=points=errors=0; }
static void reset(bool direct)
{
    assert(!overlay.refs && !kms.ov_lock);
    pending=fail_wait=reject_copy=false;
    memset(&kms,0,sizeof kms);
    memset(pixels,0,sizeof pixels);
    state.visible=crtc.active=true;
    kms.clcd=clcd; kms.boot_pa=kms.shown=programmed=BOOT;
    kms.pipe.plane.state=&state; kms.pipe.plane.dev=&dev;
    kms.pipe.crtc.state=&crtc; kms.sgx=&chip;
    direct_scanout=direct;
    clear_counts();
    sgx_kms_update(&kms.pipe,&previous);
    if (direct) assert(!copies && points==1 && programmed==PLANE);
    else assert(copies==1 && !points && programmed==BOOT);
    clear_counts();
}
static struct drm_apple_sgx_overlay layer(u32 count)
{
    struct drm_apple_sgx_overlay arg={.handle=LAYER,.pitch=W*4,.width=W,.height=H,.nrects=count};
    for (u32 i=0;i<count;++i)
        arg.rects[i]=(struct drm_apple_sgx_overlay_rect){5+i%4*192,17+i/4*256,151,193};
    return arg;
}
/* Expected screen independent of the driver's 16-pixel rounding,
 * bounding boxes and the sequence of submissions. */
static void paint(const struct drm_apple_sgx_overlay *arg)
{
    memset(alpha,0,sizeof alpha);
    for (u32 k=0;k<arg->nrects;++k) {
        struct drm_apple_sgx_overlay_rect r=arg->rects[k];
        for (int y=r.y;y<min(H,r.y+r.h);++y)
            for (int x=r.x;x<min(W,r.x+r.w);++x)
                alpha[y*W+x]=(x*13+y*7+k*33)%256;
    }
    for (u32 i=0;i<PIXELS;++i) {
        u32 a=arg->width==W && arg->height==H ? alpha[i] : 0;
        expected[i]=base(i)+(255-base(i))*a/255;
    }
}
static void check(void)
{
    assert(!memcmp(pixels,expected,sizeof pixels));
    assert(programmed==BOOT && kms.shown==BOOT && !kms.ov_lock);
}
static void clear(void)
{
    apple_sgx_kms_overlay_close(&chip,&owner);
    assert(!overlay.refs && !kms.ov_obj && !kms.ov_n);
}
int main(void)
{
    u32 attempts=0;
    struct drm_apple_sgx_overlay a, query={.flags=APPLE_SGX_OVERLAY_QUERY};
    for (u32 n=1;n<=16;++n) {
        reset(true);
        a=layer(n);
        paint(&a);
        assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
        assert(a.out_width==W && a.out_height==H && a.out_rotation==DRM_MODE_ROTATE_0);
        assert(waits==1 && points==1 && full==1 && !errors && overlay.refs==1);
        assert(copies==(REVISED ? 1u : n+1));
        attempts+=copies;
        check();
        u32 was=copies;
        assert(!apple_sgx_kms_overlay(&chip,&other,&query));
        assert(apple_sgx_kms_overlay(&chip,&other,&a)==-EBUSY);
        apple_sgx_kms_overlay_close(&chip,&other);
        assert(copies==was && overlay.refs==1 && kms.ov_owner==&owner);
        clear();
        assert(copies==was+n && waits==2);
        for (u32 i=0;i<PIXELS;++i) assert(pixels[i]==base(i));
    }
    printf("Direct to overlay, 1 through 16 rectangles: %u submissions, 16 full copies, "
           "all pixels matched on appearance and removal.\n", attempts);

    /* No scanout change when empty or clipped away. A nonempty replacement
     * goes through the full pass, including overlapping and clipped areas. */
    reset(true);
    a=layer(0);
    assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
    a=layer(1); a.rects[0].x=W+16;
    assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
    assert(!copies && !points && overlay.refs==1 && !kms.ov_n);
    a=layer(3); a.rects[1].x=26; a.rects[2].x=W-3; a.rects[2].y=H-8;
    paint(&a);
    assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
    assert(full==1 && copies==(REVISED ? 1 : 4) && waits==3);
    check();
    clear();

    reset(true);
    a=layer(2); a.width=W-16;
    paint(&a);
    assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
    check();
    clear();

    reset(false);
    a=layer(2);
    paint(&a);
    assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
    assert(copies==2 && !full && !points);
    check();
    a.rects[1].x=470;
    clear_counts();
    paint(&a);
    assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
    assert(copies==3 && !full && waits==1 && !points);
    check(); clear();

    for (int mode=0;mode<2;++mode) {
        reset(true);
        a=layer(3);
        state.visible=mode; crtc.active=!mode;
        assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
        assert(!copies && !points && !waits);
        state.visible=crtc.active=true;
        paint(&a);
        sgx_kms_update(&kms.pipe,&previous);
        assert(copies==1 && full==1 && waits==1 && points==1);
        check(); clear();
    }
    puts("Empty, clipped, overlapping, wrong-size, moved, inactive and hidden controls passed.");

    for (int mode=0;mode<2;++mode) {
        reset(true);
        a=layer(4); paint(&a);
        reject_copy=!mode; fail_wait=mode;
        assert(!apple_sgx_kms_overlay(&chip,&owner,&a));
        assert(points==1 && waits==1 && full==1 && copies==5 && errors==(u32)!mode);
        if (!mode) {
            /* Only the four retried rectangles are updated after rejection. */
            for (u32 i=0;i<PIXELS;++i) if (alpha[i]) assert(pixels[i]==expected[i]);
        } else check();
        clear();
    }
    puts("Rejected full submission and failed wait each retain all four fallback attempts.");
}
