// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the Linux PCM error dispatch for one stream. Mock only the
 * lock boundary, clock, debug output, wakeups, and the component bridge. */
typedef int snd_pcm_state_t;
enum { SNDRV_PCM_STATE_OPEN, SNDRV_PCM_STATE_RUNNING, SNDRV_PCM_STATE_DRAINING,
       SNDRV_PCM_STATE_XRUN, SNDRV_PCM_STATE_SETUP };
#define SNDRV_PCM_STREAM_PLAYBACK 0
#define SNDRV_PCM_TSTAMP_ENABLE 1
#define snd_pcm_trigger_tstamp(s) ((void)0)
#define snd_pcm_timer_notify(...) ((void)0)
#define wake_up(s) ((void)0)
#define trace_xrun(s) (++xruns)
#define snd_pcm_gettime(s,t) memset(t,0,sizeof *(t))
#define xrun_debug(...) 0
#define snd_pcm_debug_name(s,n,b) ((void)(n))
#define pcm_warn(...) ((void)0)
#define dump_stack_on_xrun(s) ((void)0)
#define snd_pcm_action snd_pcm_action_single
struct timespec64 { long tv_sec, tv_nsec; };
struct pcm_status { int state; struct timespec64 tstamp; };
struct snd_pcm_substream;
struct pcm_ops { int (*trigger)(struct snd_pcm_substream *, int); };
struct snd_pcm_runtime {
    u32 dma_addr;
    unsigned frame_bytes, bytes;
    int state, tstamp_mode, stop_operating;
    struct pcm_status *status;
    struct snd_pcm_substream *trigger_master;
};
struct snd_pcm_substream { int stream; struct snd_pcm_runtime *runtime; struct pcm_ops *ops; };
static int call_driver(struct snd_pcm_substream *,int);
static struct pcm_status status;
static struct pcm_ops ops={call_driver};
static void before_lock(struct snd_pcm_substream *);
#define guard(x) before_lock
