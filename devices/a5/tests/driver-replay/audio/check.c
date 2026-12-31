// SPDX-License-Identifier: GPL-2.0-only
/* Synthetic registers and an ALSA stop callback. No audio backend. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>
typedef uint32_t u32, dma_addr_t, __le32;
typedef uint64_t u64, ktime_t;
#define __iomem
#define BIT(x) (1U << (x))
#define container_of(ptr,type,field) ((type *)((char *)(ptr)-offsetof(type,field)))
#define NSEC_PER_SEC 1000000000ULL
#define NSEC_PER_MSEC 1000000ULL
#define min_t(t,a,b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define div_u64(a,b) ((a)/(b))
#define ns_to_ktime(n) (n)
#define cpu_to_le32(n) (n)
#define wmb() ((void)0)
#define dev_dbg(...) ((void)0)
#define dev_err(...) (errors++)
#define udelay(n) assert((n)==10)
#define spin_lock_irqsave(l,f) do { assert(!*(l)); *(l)=1; (f)=5; } while(0)
#define spin_unlock_irqrestore(l,f) do { assert(*(l) && (f)==5); *(l)=0; } while(0)
enum { SNDRV_PCM_TRIGGER_START, SNDRV_PCM_TRIGGER_RESUME, SNDRV_PCM_TRIGGER_PAUSE_RELEASE,
       SNDRV_PCM_TRIGGER_STOP, SNDRV_PCM_TRIGGER_SUSPEND, SNDRV_PCM_TRIGGER_PAUSE_PUSH };
enum hrtimer_restart { HRTIMER_NORESTART, HRTIMER_RESTART };
struct hrtimer { int active; };
#ifdef CORE
#include "alsa.h"
#else
struct snd_pcm_runtime { u32 dma_addr; unsigned frame_bytes, bytes; };
struct snd_pcm_substream { int stream; struct snd_pcm_runtime *runtime; };
#endif
struct s5l_audio;
struct snd_soc_component { struct s5l_audio *a; };
struct variant {
    int (*port_prepare)(struct s5l_audio *);
    void (*port_start)(struct s5l_audio *,bool);
    void (*port_stop)(struct s5l_audio *,bool);
};
#include "registers.inc"
struct s5l_audio {
    void *mca, *cdma, *i2s;
    const struct variant *v;
    struct s5l_dir dir[2];
    unsigned width, rate;
    int lock;
};
static u32 registers[0x21000/4], port[32], commands[8*CDMA_MAX_CMDS];
static struct s5l_audio audio;
static struct snd_soc_component component = { &audio };
static struct snd_pcm_runtime runtime;
static struct snd_pcm_substream stream;
static struct s5l_dir *dir;
static unsigned errors, attempts, forwards, elapsed, xruns, stop_requests, cancels;
static bool block, inside_tick, stop_in_gap;
#define snd_soc_component_get_drvdata(c) ((c)->a)
#define snd_pcm_lib_buffer_bytes(s) ((s)->runtime->bytes)
#define bytes_to_frames(rt,n) ((n)/(rt)->frame_bytes)
#define HRTIMER_MODE_REL 1
static u32 readl(void *p) { return *(u32 *)p; }
static void writel(u32 v, void *p) {
    void *base = audio.cdma + CDMA_CH(dir->ch);
    if (p==base+CDMA_DCR) {
        ++attempts;
        if (block) v=0;
    }
    if (p==base+CDMA_CSR) v = v==CDMA_CSR_START ? CDMA_CSR_RUNNING : 0;
    *(u32 *)p=v;
}
static void hrtimer_start(struct hrtimer *t, ktime_t tick,int mode) {
    assert(!audio.lock && tick>0 && mode==HRTIMER_MODE_REL);
    t->active=1;
}
static void hrtimer_forward_now(struct hrtimer *t,ktime_t tick) {
    assert(!audio.lock && inside_tick && t==&dir->timer && tick==dir->tick);
    ++forwards;
}
static int hrtimer_try_to_cancel(struct hrtimer *t) {
    assert(!audio.lock); ++cancels;
    if (inside_tick) return -1;
    t->active=0;
    return 1;
}
static void hrtimer_cancel(struct hrtimer *t) { assert(!inside_tick); t->active=0; }
static void snd_pcm_period_elapsed(struct snd_pcm_substream *ss) {
    assert(!audio.lock && inside_tick && ss==&stream); ++elapsed;
}
#ifdef CORE
#include "alsa.inc"
#else
static int snd_pcm_stop_xrun(struct snd_pcm_substream *ss);
#endif
#include "driver.inc"

/* The kernel takes the PCM lock, checks the stream is still running, and may
 * invoke STOP synchronously. A process can also have stopped the stream first. */
#ifdef CORE
static int call_driver(struct snd_pcm_substream *ss,int cmd) {
    assert(ss==&stream && cmd==SNDRV_PCM_TRIGGER_STOP && !audio.lock);
    return s5l_pcm_trigger(&component,ss,cmd);
}
static void before_lock(struct snd_pcm_substream *ss) {
    assert(ss==&stream && !audio.lock && inside_tick);
    ++stop_requests;
    if (stop_in_gap) assert(!snd_pcm_stop(ss,SNDRV_PCM_STATE_SETUP));
}
#else
static int snd_pcm_stop_xrun(struct snd_pcm_substream *ss) {
    assert(!audio.lock && inside_tick && ss==&stream);
    ++stop_requests;
    if (stop_in_gap) assert(!s5l_pcm_trigger(&component,ss,SNDRV_PCM_TRIGGER_STOP));
    if (dir->running) {
        ++xruns;
        assert(!s5l_pcm_trigger(&component,ss,SNDRV_PCM_TRIGGER_STOP));
    }
    return 0;
}
#endif
static int prepare_port(struct s5l_audio *a) { assert(a==&audio); return 0; }
static const struct variant mini={prepare_port,s5l_port_start,s5l_port_stop};
static const struct variant i2s={prepare_port,s5x_port_start,s5x_port_stop};
static void reset(unsigned capture,unsigned width,unsigned rate,unsigned periods,unsigned size) {
    memset(&audio,0,sizeof audio);
    memset(registers,0,sizeof registers);
    memset(port,0,sizeof port);
    audio.mca=audio.i2s=port;
    audio.cdma=registers;
    audio.v=capture ? &i2s : &mini;
    audio.width=width;
    audio.rate=rate;
    stream=(struct snd_pcm_substream){.stream=capture,.runtime=&runtime};
    runtime=(struct snd_pcm_runtime){.dma_addr=0x200000,.frame_bytes=2*width,.bytes=periods*size};
    dir=&audio.dir[capture];
    *dir=(struct s5l_dir){.a=&audio,.capture=capture,.substream=&stream,
        .ch=capture ? 0x20 : 0x17, .req=capture ? 0 : 0xb,
        .fifo=capture ? 0x34190038 : 0x34196028,.cmds=commands,.cmds_dma=0x100000,
        .periods=periods,.period_bytes=size};
    errors=attempts=forwards=elapsed=xruns=stop_requests=cancels=0;
    block=inside_tick=stop_in_gap=false;
}
static void fresh(void) {
    block=false;
    assert(!s5l_pcm_prepare(&component,&stream));
    assert(!s5l_pcm_trigger(&component,&stream,SNDRV_PCM_TRIGGER_START));
#ifdef CORE
    stream.ops=&ops;
    runtime.status=&status;
    runtime.stop_operating=false;
    __snd_pcm_set_state(&runtime,SNDRV_PCM_STATE_RUNNING);
#endif
    assert(!audio.lock && dir->running && dir->timer.active);
    assert(readl(s5l_ch(dir)+CDMA_CAR)==dir->cmds_dma);
}
static void step(unsigned period,bool stopped) {
    assert(!inside_tick && period<dir->periods && dir->timer.active);
    *(u32 *)(s5l_ch(dir)+CDMA_MAR)=dir->buf_dma + period*dir->period_bytes;
    if (stopped) *(u32 *)(s5l_ch(dir)+CDMA_CSR)=0;
    inside_tick=true;
    dir->timer.active=(s5l_tick(&dir->timer)==HRTIMER_RESTART);
    inside_tick=false;
    assert(!audio.lock);
}
static void close_and_check(void) {
    if (dir->running) assert(!s5l_pcm_trigger(&component,&stream,SNDRV_PCM_TRIGGER_STOP));
    assert(!audio.lock && !dir->timer.active && !dir->running);
    assert(s5l_tick(&dir->timer)==HRTIMER_NORESTART);
    assert(!audio.lock);
}
static unsigned control(unsigned pos) {
    fresh();
    step(0,false);
    assert(!elapsed && attempts==1 && forwards==1);
    step(pos,true);
    assert(attempts==2 && !errors && !stop_requests && elapsed==(pos!=0));
    assert(dir->running && dir->timer.active && forwards==2);
    assert(readl(s5l_ch(dir)+CDMA_CAR)==dir->cmds_dma+32*((pos+1)%dir->periods));
    close_and_check();
    block=true;
    assert(s5l_pcm_trigger(&component,&stream,SNDRV_PCM_TRIGGER_START)==-EBUSY);
    assert(!dir->running && !dir->timer.active && !stop_requests && !audio.lock);
    return 1;
}
static unsigned failure(unsigned pos,bool racing) {
    fresh();
    block=true;
    stop_in_gap=racing;
#ifdef CORE
    if (!dir->capture && audio.width==4)
        __snd_pcm_set_state(&runtime,SNDRV_PCM_STATE_DRAINING);
#endif
    step(pos,true);
    bool ok=attempts==2 && errors==1 && stop_requests==1 && xruns==!racing &&
        !dir->running && !dir->timer.active && cancels==1 && !forwards && !elapsed &&
        !dir->last_period && !readl(s5l_ch(dir)+CDMA_CSR) &&
        !(port[(dir->capture?I2S_RXCOM:MCA_TX_CFG)/4]&1);
    close_and_check();
#ifdef CORE
    int wanted = racing ? SNDRV_PCM_STATE_SETUP : SNDRV_PCM_STATE_XRUN;
    ok = ok && runtime.stop_operating && runtime.state==wanted && status.state==wanted;
#endif
    unsigned delivered=elapsed;
    fresh();
    step(1,false);
    assert(elapsed==delivered+1 && dir->timer.active && dir->running);
    close_and_check();
    return ok;
}
int main(void) {
    unsigned controls=0, failures=0, passed=0;
    reset(0,2,48000,4,4096);
    fresh();
    assert(dir->tick==10000000);
    block=true;
    for (int i=0; i<100 && dir->timer.active; i++) step(1,true);
    printf("100 scheduled ticks: failed restarts=%u elapsed=%u xruns=%u rearmed=%d\n",
           errors,elapsed,xruns,dir->timer.active);
    close_and_check();
    const unsigned rates[]={32000,44100,48000}, lengths[]={2,4,64};
    for (unsigned mode=0; mode<3; mode++)
        for (unsigned r=0; r<3; r++)
            for (unsigned n=0; n<3; n++)
                for (unsigned pos=0; pos<lengths[n]; pos++) {
                    reset(mode==2,mode==1 ? 4 : 2,rates[r],lengths[n],n==0?256:4096);
                    controls+=control(pos);
                    for (unsigned gap=0; gap<2; gap++) {
                        reset(mode==2,mode==1 ? 4 : 2,rates[r],lengths[n],n==0?256:4096);
                        passed+=failure(pos,gap);
                        ++failures;
                    }
                }
    printf("controls %u, failed-restart handling %u/%u, fresh attempts %u/%u\n",
           controls,passed,failures,failures,failures);
    return passed!=failures;
}
