# SPDX-License-Identifier: GPL-2.0-only
"""Offline two-channel CS35L19 volume replay. Source files only."""
from pathlib import Path
import argparse,hashlib,os,subprocess as sp,tempfile

HERE=Path(__file__).resolve().parent
DRIVER=Path('devices/a5/patches/files/sound/soc/codecs/cs35l19.c')
MAIN='a6c1f6fea04a0de7e8d574342edba8f8b77c050bee2aa63d84bef24a6558008c'
PR='7e5a3d72e413bcd017dbda78d27ada847f6588ea3d16a4a2b73d3c4875b4c30e'
PINS={
    'read-main.patch':('c3e23e58891c7b730bbfed990cc5afcfebb9adce39601baf981c4ac114307544','c89ee89f5b70239f1814b4b958dd47893c1c1ed776d6d2f9b3cb11add4656cf5'),
    'read-187.patch':('92bcfa8738fe125a031e5b78f2d5ba7eaf78071522f1cbac327dd7c44f6157ec','5be0abbc2e0839308043686bde269b268d0ec3dcbbfdd0393d57545fa419c2fc'),
    'restore-187.patch':('c52e9f0a5880ff9c475b9d62d49f22b8e88409abf2b96989fd604de6ee148256','2765d918b2350dbbd9664bd189df0c9d9afc791e2811556b506305b42abaec24')
}
def read(p,pin):
    if p.is_symlink() or not p.is_file():
        raise ValueError('expected regular file '+p.name)
    data=p.read_bytes()
    if hashlib.sha256(data).hexdigest()!=pin:
        raise ValueError('unreviewed version of '+p.name)
    return data.decode()
def patched(root,code,name):
    folder=root/'patch'
    dest=folder/DRIVER
    dest.parent.mkdir(parents=True,exist_ok=True)
    dest.write_text(code)
    patch=read(HERE/name,PINS[name][0])
    for extra in ([],['-R']):
        sp.run(['git','apply','--no-index','--whitespace=error-all',*extra],input=patch,
               text=True,cwd=folder,timeout=8,check=True,
               env=dict(PATH='/usr/bin:/bin',GIT_CONFIG_NOSYSTEM='1',GIT_CONFIG_GLOBAL='/dev/null',
                        GIT_CEILING_DIRECTORIES=str(root.resolve()),LC_ALL='C'))
        if not extra:
            result=read(dest,PINS[name][1])
    if code!=dest.read_text():
        raise ValueError('reversal failed')
    return result
def between(s,start,end):
    i=s.index(start)
    return s[i:s.index(end,i)]+'\n'
def funcs(s,*starts):
    return ''.join(between(s,key,'\n}')+'}\n' for key in starts)
def prepare(root,main,linux,pr=None):
    if not __debug__:raise RuntimeError('enable checks')
    base=read(main/DRIVER,MAIN)
    btn=read(main/'devices/a5/tools/p105-keys.c','41877fc1a3d5b651e8e0e49f90cc2615fb2675675b5f427c7cbce4fb37970ef5')
    comp=read(linux/'sound/soc/soc-component.c','7155e99105124ae2a1116fe3d81dc81692bb27c474b9f500e46023f330b6df0f')
    ops=read(linux/'sound/soc/soc-ops.c','d134603a57257ec6c4ee05e32cb1deddc862a99e383d1748a1b6671be3b025c4')
    h=read(linux/'include/sound/soc.h','e5f494e4638244b78700133f6400a57a22856a02f07588311dacc1e84d9e3961')
    fixture=read(HERE/'check.c','a0b07b654885a95c357fb0b826be71fb27db5890e6abfeb4f9bb1e1130d3c201')
    variants={'main':base,'main-checked':patched(root,base,'read-main.patch')}
    if pr:
        original=read(pr if pr.is_file() else pr/DRIVER,PR)
        get=patched(root,original,'read-187.patch')
        variants.update({'pr':original,'pr-checked':get,'pr-restored':patched(root,get,'restore-187.patch')})
    common=between(h,'#define SOC_SINGLE_SX_TLV(', '#define SOC_SINGLE_RANGE_TLV(')
    common+=funcs(h,'static inline bool snd_soc_volsw_is_stereo(')
    common+=funcs(comp,'#define soc_component_ret_reg_rw(', 'static unsigned int soc_component_read_no_lock(',
                  'unsigned int snd_soc_component_read(', 'void snd_soc_component_suspend(', 'void snd_soc_component_resume(')
    common+=funcs(ops,'int snd_soc_get_volsw_sx(', 'int snd_soc_put_volsw_sx(')
    common+=between(btn,'#define VOL_STEPS','/* the control device of a card')
    keys=funcs(btn,'static int vol_get(', 'static void vol_set(', 'static void vol_step(')
    for name,s in variants.items():
        folder=root/name
        folder.mkdir()
        sleep=name.startswith('pr')
        code=common+between(s,'#define CS35L19_DEVID_AB','static void cs35l19_alive(')
        code+=funcs(s,'static int cs35l19_power_on(', 'static void cs35l19_power_off(', 'static int cs35l19_amp_event(')
        if 'static int cs35l19_vol_get(' in s:
            code+=funcs(s,'static int cs35l19_vol_get(')
        if sleep:
            code+=funcs(s,'static int cs35l19_vol_put(', 'static int cs35l19_suspend(', 'static int cs35l19_resume(')
        code+=between(s,'static const struct snd_kcontrol_new cs35l19_controls[]','static const struct snd_soc_dapm_widget cs35l19_widgets[]')
        prefix=f'#define SLEEP {int(sleep)}\n#define CHECKED {int(name not in ("main","pr"))}\n#define RESTORE {int(name=="pr-restored")}\n'
        (folder/'code.inc').write_text(code)
        (folder/'keys.inc').write_text(keys)
        (folder/'check.c').write_text(prefix+fixture)
    return list(variants)
if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ['main','linux']:
        parser.add_argument(name,type=Path)
    parser.add_argument('--pr187',type=Path)
    args=parser.parse_args()
    os.umask(0o077)
    with tempfile.TemporaryDirectory() as td:
        root=Path(td)
        for name in prepare(root,args.main,args.linux,args.pr187):
            print(name,flush=True)
            folder=root/name
            sp.run(['cc','-O2','-std=gnu11','-Wall','-Wextra','-Werror','-Wno-unused-parameter',
                    '-Wno-sign-compare','-fsanitize=undefined','-fno-sanitize-recover=all','check.c','-o','test'],
                   cwd=folder,check=True,timeout=30)
            sp.run(['./test'],cwd=folder,check=True,timeout=10)
