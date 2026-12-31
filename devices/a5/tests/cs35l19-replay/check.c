// SPDX-License-Identifier: GPL-2.0-only
/* All I/O here is in-memory. No hardware files, sound libraries or sleep. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#ifdef NDEBUG
#error Enable assertions
#endif
#define EPROBE_DEFER 517
#define ENOTSUPP 524
#define dev_warn(...) ((void)0)
#define dev_err(...) ((void)0)
#define dev_warn_ratelimited(...) ((void)0)
#define fls(n) (32 - __builtin_clz(n))
struct mutex { int held; };
static void mutex_lock(struct mutex *m) { assert(!m->held); m->held=1; }
static void mutex_unlock(struct mutex *m) { assert(m->held); m->held=0; }
struct regmap {
    unsigned int r[128], reads, writes, enabled;
    int fail_read, fail_write, err, poison;
    struct mutex *lock;
};
static int regmap_read(struct regmap *m, unsigned int r, unsigned int *val)
{
    assert(r<128);
    if (r==0x10) {
        if (m->lock) assert(m->lock->held);
        ++m->reads;
        if (m->fail_read>0) {
            --m->fail_read;
            if (m->poison) *val=0x18;
            return m->err;
        }
    }
    *val=m->r[r]; return 0;
}
static int regmap_write(struct regmap *m, unsigned int r, unsigned int val)
{
    assert(r<128 && val<256);
    if (r==0x10) {
        if (m->lock) assert(m->lock->held);
        ++m->writes;
        if (m->fail_write>0) { --m->fail_write; return m->err; }
    }
    if (r==0x06 && val==0) { ++m->enabled; assert(m->r[0x10]==0x19); }
    m->r[r]=val; return 0;
}
static int regmap_update_bits(struct regmap *m,unsigned r,unsigned mask,unsigned val)
{
    return regmap_write(m,r,(m->r[r]&~mask)|(val&mask));
}
struct snd_soc_component;
struct ops {
    unsigned (*read)(struct snd_soc_component *,unsigned);
    int (*suspend)(struct snd_soc_component *), (*resume)(struct snd_soc_component *);
};
struct snd_soc_component {
    struct regmap *regmap;
    struct cs35l19 *data;
    struct mutex io_mutex;
    struct ops *driver;
    int suspended;
};
struct soc_mixer_control { int min,max,platform_max,reg,rreg; unsigned shift,rshift; };
struct snd_kcontrol { unsigned long private_value; struct snd_soc_component *comp; };
struct snd_ctl_elem_value {
    struct { unsigned iface; char name[44]; } id;
    struct { struct { long value[2]; } integer; } value;
};
typedef int (*control_fn)(struct snd_kcontrol *,struct snd_ctl_elem_value *);
struct snd_kcontrol_new {
    const char *name;
    unsigned iface,access,info;
    struct { int p; } tlv;
    control_fn get,put;
    unsigned long private_value;
};
#define SNDRV_CTL_ELEM_ACCESS_TLV_READ 1
#define SNDRV_CTL_ELEM_ACCESS_READWRITE 2
#define SNDRV_CTL_ELEM_IFACE_MIXER 2
#define snd_soc_info_volsw_sx 0
#define cs35l19_vol_tlv 0
#define snd_kcontrol_chip(k) ((k)->comp)
#define snd_soc_kcontrol_component(k) ((k)->comp)
#define snd_soc_component_get_drvdata(c) ((c)->data)
static int snd_soc_component_update_bits(struct snd_soc_component *c, unsigned r,
                                         unsigned mask,unsigned val)
{
    unsigned old;
    int ret=regmap_read(c->regmap,r,&old);
    if (ret || ((old&mask)==(val&mask))) return ret;
    ret=regmap_update_bits(c->regmap,r,mask,val);
    return ret ? ret : 1;
}
typedef unsigned char u8;
struct delayed_work { int unused; };
struct clk { int on; };
struct snd_soc_dapm_widget { struct snd_soc_component *dapm; };
#define snd_soc_dapm_to_component(d) (d)
#define usleep_range(a,b) ((void)0)
#define SND_SOC_DAPM_PRE_PMU 1
#define SND_SOC_DAPM_POST_PMD 2
#define devm_clk_get(dev,name) NULL
#define IS_ERR(p) (!(p))
#define dev_err_probe(...) (-1)
#define cs35l19_alive_start(cs) ((void)0)
#define cs35l19_alive_stop(cs) ((void)0)
static int clk_prepare_enable(struct clk *clk) { assert(!clk->on); clk->on=1; return 0; }
static void clk_disable_unprepare(struct clk *clk) { assert(clk->on); clk->on=0; }
#include "code.inc"

struct channel {
    struct clk clk;
    struct regmap map;
    struct cs35l19 cs;
    struct snd_soc_component comp;
    struct snd_kcontrol kc;
};
static struct channel left,right;
static struct ops ops={
#if SLEEP
    .suspend=cs35l19_suspend, .resume=cs35l19_resume,
#else
    .read=NULL,
#endif
};
static void init(struct channel *c, unsigned raw)
{
    memset(c,0,sizeof(*c));
    c->map.err=-EIO;
    c->map.r[0x10]=raw;
    c->cs.mclk=&c->clk;
    c->cs.regmap=&c->map;
    memcpy(c->cs.cfg,cs35l19_default_cfg,sizeof(c->cs.cfg));
    c->cs.rev=0xb0;
    c->cs.slot=(c==&right);
#if RESTORE
    c->cs.sleep_vol=CS35L19_VOL_MIN;
    c->map.lock=&c->cs.vol_lock;
#endif
    c->comp=(struct snd_soc_component){.regmap=&c->map,.data=&c->cs,.driver=&ops};
    c->kc=(struct snd_kcontrol){cs35l19_controls[0].private_value,&c->comp};
}
static void unlocked(struct channel *c)
{
    assert(!c->comp.io_mutex.held);
#if SLEEP
    assert(!c->cs.vol_lock.held);
#endif
}
static int control(struct channel *c,bool set,struct snd_ctl_elem_value *e)
{
    control_fn fn=set ? cs35l19_controls[0].put : cs35l19_controls[0].get;
    int ret=fn(&c->kc,e);
    unlocked(c);
    return ret;
}
static int read_level(struct channel *c,long *out)
{
    struct snd_ctl_elem_value e={0};
    e.value.integer.value[0]=-777;
    int ret=control(c,false,&e);
    *out=e.value.integer.value[0]; return ret;
}
static int put(struct channel *c,long level)
{
    struct snd_ctl_elem_value e={0};
    e.value.integer.value[0]=level;
    return control(c,true,&e);
}
#define SNDRV_CTL_IOCTL_ELEM_READ 10
#define SNDRV_CTL_IOCTL_ELEM_WRITE 11
static unsigned requests;
static int ioctl(int fd,int op,struct snd_ctl_elem_value *e)
{
    assert(fd==42 && (op==10 || op==11));
    int i=strcmp(e->id.name,SPEAKERS[0].ctls[0])!=0;
    assert(strcmp(e->id.name,SPEAKERS[0].ctls[i])==0);
    if (op==11) requests++;
    int ret=control(i?&right:&left,op==11,e);
    return ret<0 ? -1 : 0;
}
static int sound_ctl(const struct speakers **sp) { *sp=&SPEAKERS[0]; return 42; }
#define close(fd) assert((fd)==42)
#define fprintf(...) ((void)0)
#define perror(name) assert(0)
#include "keys.inc"
#undef fprintf
static unsigned raw(unsigned gain) { return (gain+52)&255; }
static int play(struct channel *c)
{
    struct snd_soc_dapm_widget w={&c->comp};
    int ret=cs35l19_amp_event(&w,NULL,SND_SOC_DAPM_PRE_PMU);
    unlocked(c);
    if (ret) { assert(!c->clk.on); return ret; }
    assert(c->clk.on);
    assert(!cs35l19_amp_event(&w,NULL,SND_SOC_DAPM_POST_PMD));
    unlocked(c);
    assert(!c->clk.on);
    return ret;
}
static void mixer(void)
{
    assert(!strcmp(SPEAKERS[0].card,"iPadMini"));
    int invalid=0,valid=0;
    long v;
    for (unsigned r=0;r<256;r++) {
        init(&left,r);
        int ret=read_level(&left,&v);
        if (r<=24 || r>=52) {
            assert(!ret && v==(long)((r+204)%256));
            assert(put(&left,v)==0);
            assert(put(&left,(v+1)%229)==1);
            assert(left.map.r[16]==raw((v+1)%229));
            valid++;
        } else {
            if (CHECKED) assert(ret==-ERANGE && v==-777);
            else assert(!ret && v>228);
            invalid++;
        }
    }
    assert(valid==229 && invalid==27);
    init(&left,52);
    assert(put(&left,-1)==-EINVAL && put(&left,229)==-EINVAL);
    assert(!left.map.writes);
    for (int i=0;i<=16;i++) for (int up=0;up<=1;up++) {
        int j=i+(up?1:-1);
        if (j<0) j=0;
        if (j>16) j=16;
        unsigned value=raw(i?100+i*8:0),expect=raw(j?100+j*8:0);
        init(&left,value); init(&right,value); requests=0;
        vol_step(up);
        assert(requests==2 && left.map.r[16]==expect && right.map.r[16]==expect);
    }
    init(&left,raw(108));
    assert(!play(&left) && left.map.r[16]==raw(108));
    int errors[]={-EIO,-EREMOTEIO,-ENXIO,-ETIMEDOUT,-EAGAIN};
    int total=0,wrong=0;
    for (unsigned i=0;i<5;i++) for (int poison=0;poison<2;poison++) {
        init(&left,raw(108));
        left.map.err=errors[i]; left.map.fail_read=1; left.map.poison=poison;
        int ret=read_level(&left,&v);
        if (CHECKED) assert(ret==errors[i] && v==-777);
        else assert(!ret && v==((errors[i]+204)&255));
        for (int up=0;up<=1;up++) {
            init(&left,raw(108)); init(&right,raw(108)); requests=0;
            left.map.err=errors[i]; left.map.fail_read=1; left.map.poison=poison;
            vol_step(up); total++;
            if (requests) wrong++;
            if (CHECKED) {
                assert(!requests && !left.map.writes && !right.map.writes);
                assert(left.map.r[16]==raw(108) && right.map.r[16]==raw(108));
            } else assert(requests==2);
            if (!i && !poison && !up) {
                assert(left.map.r[16]==raw(CHECKED?108:196) && right.map.r[16]==left.map.r[16]);
                printf("EIO + Down at 108: get=%ld, left/right=%u/%u, requests=%u\n",v,
                       (left.map.r[16]+204)%256,(right.map.r[16]+204)%256,requests);
            }
        }
    }
    printf("all 256 register values and 34 normal button steps checked. Faults issuing writes: %d/%d\n",wrong,total);
}
#if SLEEP
static void cycle(struct channel *c, int badread, int badwrite)
{
    c->map.fail_read=badread;
    c->map.fail_write=badwrite;
    snd_soc_component_suspend(&c->comp);
    assert(c->comp.suspended);
    unlocked(c);
    c->map.r[16]=0;   /* amplifier reset to 0 dB */
    snd_soc_component_resume(&c->comp);
    assert(!c->comp.suspended);
    unlocked(c);
}
static void sleep_faults(void)
{
    init(&left,raw(108));
    cycle(&left,2,0);
    assert(left.map.r[16]==(RESTORE?52:0));
    printf("First save fails: level %u\n",(left.map.r[16]+204)%256);
    init(&left,raw(212));
    cycle(&left,0,0);
    assert(put(&left,108)==1);
    cycle(&left,2,0);
    assert(left.map.r[16]==raw(RESTORE?0:212));
    printf("Old 212, current 108, save fails: level %u\n",(left.map.r[16]+204)%256);
    init(&left,raw(108));
    cycle(&left,0,2);
    left.map.fail_write=0;
    assert(!play(&left));
    assert(left.map.r[16]==raw(RESTORE?108:204));
    printf("Restore fails, bus recovers before playback: level %u\n",(left.map.r[16]+204)%256);
#if RESTORE
    int count=0;
    for (unsigned val=0;val<256;val++) {
        for (int rd=0;rd<=2;rd++) for (int wr=0;wr<=2;wr++) for (int poison=0;poison<2;poison++) {
            init(&left,val);
            left.map.poison=poison;
            cycle(&left,rd,wr);
            assert(left.map.reads==(rd?2U:1U) && left.map.writes==(wr?2U:1U));
            unsigned want=rd==2 || (val>25 && val<52) ? 52 : val;
            assert(left.cs.sleep_vol==want);
            assert(left.cs.restore_pending==(wr==2));
            assert(left.map.r[16]==(wr==2?0:want));
            long level;
            int ret=read_level(&left,&level);
            if (want==25) assert(ret==-ERANGE && level==-777);
            else assert(!ret && level==(long)((want+204)%256));
            assert(!play(&left) && left.map.r[16]==want && !left.cs.restore_pending);
            count++;
        }
    }
    printf("Power cycle combinations passed: %d\n",count);
    /* Another failed suspend before playback must keep the pending target.
     * The other channel remains independent. */
    init(&left,raw(108)); init(&right,raw(140));
    cycle(&left,0,2); cycle(&right,0,0);
    cycle(&left,0,2);
    assert(left.cs.restore_pending && left.cs.sleep_vol==raw(108) && left.map.reads==1);
    assert(!right.cs.restore_pending && right.map.r[16]==raw(140));
    left.map.fail_write=1;
    assert(play(&left)==-EIO && left.cs.restore_pending && !left.map.enabled);
    assert(!play(&left) && !left.cs.restore_pending && left.map.r[16]==raw(108));
    /* A new explicit setting wins, even if it already matched reset hardware. */
    for (int mode=0;mode<3;mode++) {
        init(&left,raw(108)); cycle(&left,0,2);
        left.map.fail_write=(mode==2);
        assert(put(&left,mode==1?204:132)==(mode==2?-EIO:mode==1?0:1));
        assert(left.cs.restore_pending==(mode==2));
        assert(!play(&left) && left.map.r[16]==raw(mode==2?108:mode==1?204:132));
    }
    init(&left,raw(108)); init(&right,raw(108));
    cycle(&left,0,2); cycle(&right,0,2);
    vol_step(0);
    assert(!left.cs.restore_pending && !right.cs.restore_pending);
    assert(left.map.r[16]==52 && right.map.r[16]==52);
    puts("PASS repeated sleep, channel independence, failed retry before power, user override and Down");
#endif
}
#endif
int main(void)
{
    mixer();
#if SLEEP
    sleep_faults();
#endif
    return 0;
}
