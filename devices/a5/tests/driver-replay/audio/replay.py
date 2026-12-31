# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the A5 PCM timer, trigger and DMA functions with mock transfers."""
from pathlib import Path
import argparse
from hashlib import sha256
import subprocess as sp
import tempfile

rel = Path('devices/a5/patches/files/sound/soc/apple/s5l-audio.c')
here = Path(__file__).resolve().parent
env = dict(PATH='/usr/bin:/bin', GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL='/dev/null')


def reviewed(file, expected):
    if file != file.resolve() or not file.is_file():
        raise ValueError('Unexpected input ' + file.name)
    data = file.read_bytes()
    if sha256(data).hexdigest()!=expected:
        raise ValueError('Changed input needs review: ' + file.name)
    return data


def emit(root, src):
    def section(left,right):
        a = src.index(left)
        return src[a:src.index(right, a)]+'\n'
    def function(name):
        return section(name,'\n}')+'}\n'
    regs = section('#define MCA_FMT', 'struct s5l_audio;')
    regs += 'struct s5l_audio;\n'+section('struct s5l_dir {','struct s5l_audio {')
    (root/'registers.inc').write_text(regs)
    functions = ('static void s5l_port_start(', 'static void s5l_port_stop(',
                 'static void s5x_port_start(', 'static void s5x_port_stop(',
                 'static void __iomem *s5l_ch(', 'static void s5l_dma_stop(',
                 'static int s5l_dma_start(', 'static void s5l_build_ring(',
                 'static unsigned int s5l_dma_pos(', 'static enum hrtimer_restart s5l_tick(',
                 'static struct s5l_dir *s5l_dir_of(', 'static int s5l_pcm_prepare(',
                 'static int s5l_pcm_trigger(')
    (root/'driver.inc').write_text(''.join(function(f) for f in functions))


def linux_pcm(work, linux):
    pcm = reviewed(linux/'include/sound/pcm.h',
                   'a9a791c45cb37e2c516a0b2f6a435ddc3002b72c8f49572e0f15edc09da2b8bf').decode()
    lib = reviewed(linux/'sound/core/pcm_lib.c',
                   '9cea91e8f6f5b9b465357cd4fa0e41ebc16c2b14a65baae739d03a685bed0991').decode()
    native = reviewed(linux/'sound/core/pcm_native.c',
                      '725a52bf764d95248c74de0058147afab5d7ff54e7695acb79194776bd4f2b2b').decode()
    def member(data, start, end='\n}'):
        i = data.index(start)
        return data[i:data.index(end, i)+len(end)]+'\n'
    parts = [member(pcm, 'static inline int snd_pcm_running('),
             member(pcm, 'static inline void __snd_pcm_set_state('),
             member(native, 'struct action_ops {', '\n};'),
             member(native, 'static int snd_pcm_action_single('),
             member(native, 'static int snd_pcm_pre_stop('),
             member(native, 'static int snd_pcm_do_stop('),
             member(native, 'static void snd_pcm_post_stop('),
             member(native, 'static const struct action_ops snd_pcm_action_stop = {', '\n};'),
             member(native, 'int snd_pcm_stop('),
             member(lib, 'void __snd_pcm_xrun('),
             member(native, 'int snd_pcm_stop_xrun(')]
    (work/'alsa.inc').write_text(''.join(parts))
    (work/'alsa.h').write_bytes(reviewed(here/'alsa.h',
                               'c93b2a99b0fb8debb4a55e9971faeba09cd2b8d1858f7ef05f922c1108e1e5a8'))


def test(work, arm):
    cc = ['gcc','-fno-pie','-no-pie','-fsanitize=address,undefined',
          '-fno-sanitize-recover=all']
    if arm:
        cc = ['arm-linux-gnueabihf-gcc','-static','-mcpu=cortex-a9','-mfpu=vfpv3-d16']
    if (work/'alsa.inc').exists():
        cc.append('-DCORE')
    sp.run(cc+['-std=gnu11','-O2','-Wall','-Wextra','-Werror','-Wno-unused-function',
               '-Wno-unused-parameter','check.c','-o','test'],cwd=work,env=env,check=True,timeout=45)
    cmd = [str(arm.resolve()),'-cpu','cortex-a9'] if arm else []
    return sp.run(cmd+['./test'],cwd=work,env=env,text=True,stdout=sp.PIPE,timeout=20)


def run(source, arm, linux):
    base=reviewed(source.resolve()/rel,'40b31456def2b238bd5bfb159712b71d747467e8f346b7b8cc047e64f94090a0')
    patch=reviewed(here/'contribution.patch','c88e945c2a09eee7887f78d4c8b352f0b429607d7dc1547c59c99231ca90cd59')
    check=reviewed(here/'check.c','e5a5e8fe1ec6e4bb3a22247c72bf129d6c6835614817fa63914b11165605ca46')
    with tempfile.TemporaryDirectory() as tmp:
        root=Path(tmp).resolve()
        if linux:
            linux_pcm(root,linux.resolve())
        f=root/rel
        f.parent.mkdir(parents=True)
        f.write_bytes(base)
        (root/'check.c').write_bytes(check)
        cmd=['git','apply','--no-index','--whitespace=error']
        sp.run(cmd,input=patch,cwd=root,env=env,check=True,timeout=10)
        new=reviewed(f,'acbbe107a8cd886c5747ecbba7f934dc6b0706fa79cce8f17ef54f514212100b')
        sp.run(cmd+['-R'],input=patch,cwd=root,env=env,check=True,timeout=10)
        assert f.read_bytes()==base
        for label,data,rc,expected,total in (
            ('original',base,1,'100 elapsed=1 xruns=0 rearmed=1',0),
            ('revised',new,0,'1 elapsed=0 xruns=1 rearmed=0',1260)):
            emit(root,data.decode())
            proc=test(root,arm)
            print(label,proc.stdout.rstrip())
            assert proc.returncode==rc
            assert proc.stdout.splitlines()==[
                '100 scheduled ticks: failed restarts='+expected,
                f'controls 630, failed-restart handling {total}/1260, fresh attempts 1260/1260']
    print('PASS', 'Cortex-A9' if arm else 'native', 'Linux PCM' if linux else 'portable model')


if __name__=='__main__':
    if not __debug__: raise SystemExit('Assertions required')
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source',type=Path)
    parser.add_argument('--arm',type=Path)
    parser.add_argument('--linux',type=Path,help='Linux 6.12 source for ALSA error dispatch')
    opt=parser.parse_args()
    run(opt.source,opt.arm,opt.linux)
