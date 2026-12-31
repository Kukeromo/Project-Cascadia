# SPDX-License-Identifier: GPL-2.0-only
"""Test copies queued by the SGX KMS overlay on temporary copies of public source."""
from hashlib import sha256
from pathlib import Path
import argparse
import subprocess as sp
import tempfile

here = Path(__file__).resolve().parent
source = Path("devices/a5/patches/files/drivers/gpu/drm/apple-sgx/apple_sgx_kms.c")
env = dict(PATH="/usr/bin:/bin", GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_NOSYSTEM="1")


def checked(path, sha):
    data = path.read_bytes()
    if path.resolve() != path or sha256(data).hexdigest() != sha:
        raise SystemExit("Changed input needs review: " + path.name)
    return data


def extract(data):
    text = data.decode()
    def part(start, stop):
        i = text.index(start)
        return text[i:text.index(stop, i)]
    return (part("static bool sgx_kms_over(", "/* The line the display scans.") +
            part("/* The screen under rects (overlay coordinates)", "/* debugfs apple-sgx/screen:"))


def check(base, arm):
    before = checked(base.resolve()/source,"6e41cbe32232fa166d324a54ea699d9db1d59e63b9688f1ba0ed9b7bc04dede4")
    patch = checked(here/"contribution.patch","77883344a3746fd0acfb66aeca92dd304aebb7d6f3c9b061f7dc834fc46f66a4")
    mock = checked(here/"mock.c","235117d56e5f2f7e4e98146288f927d53dcad6b32a425b999a5d212312197292")
    with tempfile.TemporaryDirectory() as name:
        tmp = Path(name).resolve()
        f = tmp/source
        f.parent.mkdir(parents=True)
        f.write_bytes(before)
        git = ["git","apply","--whitespace=error","--no-index"]
        sp.run(git, input=patch, check=True, timeout=10, cwd=tmp, env=env)
        after = checked(f,"5a29ca364779b05a50d5bf432da0d028176d9a9a5d01c418061f564094547fdf")
        sp.run(git+["-R"], input=patch, check=True, timeout=10, cwd=tmp, env=env)
        assert f.read_bytes() == before
        (tmp/"mock.c").write_bytes(mock)
        cc = ["gcc", "-fno-pie","-no-pie","-fsanitize=address,undefined","-fno-sanitize-recover=all"]
        if arm:
            cc = ["arm-linux-gnueabihf-gcc","-mcpu=cortex-a9","-mfpu=vfpv3-d16","-static"]
        run = [str(arm.resolve()),"-cpu","cortex-a9"] if arm else []
        for i, data in enumerate([before, after]):
            (tmp/"actual.inc").write_text(extract(data))
            sp.run([*cc,"-std=c11","-O2","-Wall","-Wextra","-Werror","-Wno-sign-compare",f"-DREVISED={i}",
                    "mock.c","-o","test"],cwd=tmp,check=True,timeout=40,env=env)
            print("revised" if i else "original", flush=True)
            sp.run(run+["./test"],cwd=tmp,check=True,timeout=35,env=env)
    print("PASS", "ARM" if arm else "native")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Tests require assertions")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cascadia",type=Path)
    parser.add_argument("--arm",type=Path)
    args = parser.parse_args()
    check(args.cascadia,args.arm)
