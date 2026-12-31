# SPDX-License-Identifier: GPL-2.0-only
"""Exercise actual screenpad row layout through the A5 KMS overlay path."""
import argparse
from hashlib import sha256
from pathlib import Path
import subprocess as sp
import tempfile

HERE=Path(__file__).resolve().parent
DRIVER=Path('drivers/gpu/drm/apple-sgx/apple_sgx_kms.c')
REL=Path('devices/a5/patches/files')/DRIVER
PAD=Path('devices/a5/tools/screenpad/screenpad.c')
PUBLIC='6e41cbe32232fa166d324a54ea699d9db1d59e63b9688f1ba0ed9b7bc04dede4'
OLDER='fef96c1c6a066ce70749ff0af96e5245446948cad82bc973de0a3d0a7a5cf89c'
FIXED={PUBLIC:'5a29ca364779b05a50d5bf432da0d028176d9a9a5d01c418061f564094547fdf',
       OLDER:'9b86ccfcc3c8b43d318858123c997e8b623db4a6a03154d22319ba10e479b282'}
INPUTS={'contribution.patch':'77883344a3746fd0acfb66aeca92dd304aebb7d6f3c9b061f7dc834fc46f66a4',
        'padded.c':'be75408906d4e0241bc8233e3945d2a8d069d51597e9fcf8edda50a68f9f3af3'}
SCREENPAD='014c5ac2d0e232f49d194de570a754f92bd5ff226be8e9ed96e1bf9f931f55cd'
ENV={'PATH':'/usr/bin:/bin','GIT_CONFIG_GLOBAL':'/dev/null','GIT_CONFIG_NOSYSTEM':'1'}

def checked(path,sha):
    if path.resolve()!=path or not path.is_file():
        raise SystemExit('Expected regular input file '+path.name)
    raw=path.read_bytes()
    if sha256(raw).hexdigest()!=sha:
        raise SystemExit('Changed input needs review: '+path.name)
    return raw

def section(raw,start,end):
    src=raw.decode()
    i=src.index(start)
    return src[i:src.index(end,i)]+'\n'

def kms(raw):
    end='/* The line the display scans.' if b'/* The line the display scans.' in raw else '/* After the layer\'s base moved:'
    return (section(raw,'static bool sgx_kms_over(',end)+
            section(raw,'/* The screen under rects (overlay coordinates)','/* debugfs apple-sgx/screen:'))

def run(args):
    public=args.cascadia.resolve()
    sources=[('public',PUBLIC,checked(public/REL,PUBLIC))]
    if args.kernel:
        sources.append(('older',OLDER,checked(args.kernel.resolve()/DRIVER,OLDER)))
    pad=checked(public/PAD,SCREENPAD)
    draws=section(pad,'static void box_to_plane(','static int shown;')+section(pad,'static void to_plane(','/* box b of the canvas drawn again')
    files={k:checked(HERE/k,v) for k,v in INPUTS.items()}
    git=['git','apply','--no-index','--whitespace=error']
    cc=['gcc','-fno-pie','-no-pie','-fsanitize=address,undefined','-fno-sanitize-recover=all']
    run=[]
    if args.arm:
        cc=['arm-linux-gnueabihf-gcc','-mcpu=cortex-a9','-mfpu=vfpv3-d16','-static']
        run=[str(args.arm.resolve()),'-cpu','cortex-a9']
    with tempfile.TemporaryDirectory() as temp:
        wd=Path(temp).resolve()
        (wd/'padded.c').write_bytes(files['padded.c'])
        (wd/'screenpad.inc').write_text(draws)
        target=wd/REL
        target.parent.mkdir(parents=True)
        public_sections=[]
        for name,base,data in sources:
            target.write_bytes(data)
            sp.run(git,input=files['contribution.patch'],check=True,timeout=10,cwd=wd,env=ENV)
            revised=checked(target,FIXED[base])
            sp.run(git+['-R'],input=files['contribution.patch'],check=True,timeout=10,cwd=wd,env=ENV)
            checked(target,base)
            pieces=[kms(data),kms(revised)]
            if not public_sections:
                public_sections=pieces
            else:
                assert pieces==public_sections,'Different driver sections'
            for index,driver in enumerate(pieces):
                print(name,'fixed' if index else 'original',flush=True)
                (wd/'driver.inc').write_text(driver)
                sp.run(cc+['-std=c11','-O2','-Wall','-Wextra','-Werror',f'-DREVISED={index}',
                           'padded.c','-o','test'],env=ENV,cwd=wd,timeout=40,check=True)
                sp.run(run+['./test'],env=ENV,cwd=wd,check=True,timeout=60)
    print('PASS','Cortex-A9' if args.arm else 'native')

if __name__=='__main__':
    if not __debug__:
        raise SystemExit('Assertions required')
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cascadia',type=Path)
    parser.add_argument('--kernel',type=Path,help='Optional older 080100p kernel source root')
    parser.add_argument('--arm',type=Path,help='Use a trusted local qemu-arm')
    run(parser.parse_args())
