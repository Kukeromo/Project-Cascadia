# SPDX-License-Identifier: GPL-2.0-only
"""Check A5 SPI probe and detach with simulated resources."""
import argparse
from hashlib import sha256
import os
from pathlib import Path
import subprocess as sp
import tempfile

here = Path(__file__).resolve().parent
src = Path("devices/a5/patches/files-sandcastle-port/drivers/spi/spi-s5l8940x.c")
env = dict(PATH="/usr/bin:/bin", GIT_CONFIG_GLOBAL="/dev/null", GIT_CONFIG_NOSYSTEM="1")


def read(path, digest):
    if path.resolve() != path or not path.is_file():
        raise SystemExit("Expected regular file: " + path.name)
    data = path.read_bytes()
    if sha256(data).hexdigest() != digest:
        raise SystemExit("Changed input needs review: " + path.name)
    return data


def cut(s, first, last):
    start = s.index(first)
    return s[start:s.index(last, start)]


def helpers(linux):
    # Use the real resource ownership helpers with dummy low-level operations.
    clk = read(linux/"drivers/clk/clk-devres.c",
               "a5fe33a925daec5defad8285ef7944b3710d2145ff39bc2957f813907e1fb17f").decode()
    spi = read(linux/"drivers/spi/spi.c",
               "13060166a01aae7dfc9f3b9ee5195b59696c422527ad7fe8457bec99c21342ee").decode()
    return (cut(clk,"struct devm_clk_state {","EXPORT_SYMBOL(devm_clk_get);") +
            cut(clk,"struct clk *devm_clk_get_enabled(","EXPORT_SYMBOL_GPL(devm_clk_get_enabled);") +
            cut(spi,"static void devm_spi_release_controller(","EXPORT_SYMBOL_GPL(__devm_spi_alloc_controller);") +
            cut(spi,"static void devm_spi_unregister(","EXPORT_SYMBOL_GPL(devm_spi_register_controller);"))


def probe(tmp, args):
    orig = read(args.source.resolve()/src,
                "38665198adc880d6b308b3ab3480413082fb70b476129022711f79abd9f2be98")
    change = read(here/"contribution.patch",
                  "923da7a4440d901dadb5f6bb3cb472b216ca85471b3083bc91341324e7c97fcf")
    (tmp/"lifecycle.c").write_bytes(read(here/"lifecycle.c",
                  "593cda62da77d6b969baf0668c5fdfc27a6d50c3353b42998d0ebc49a2aac789"))
    driver = tmp/src
    driver.parent.mkdir(parents=True)
    driver.write_bytes(orig)
    apply = ["git", "apply", "--no-index", "--whitespace=error"]
    sp.run(apply, input=change, env=env, cwd=tmp, timeout=10, check=True)
    revised = read(driver, "cba774ed1864178cf1e1293e91503576e4f64f8cc809fc5c3c84e5acee87d062")
    sp.run(apply+["-R"], input=change, env=env, cwd=tmp, timeout=10, check=True)
    assert driver.read_bytes() == orig

    cc = ["gcc","-fsanitize=address,undefined","-fno-sanitize-recover=all",
          "-fno-pie","-no-pie"]
    emu = []
    if args.arm:
        cc = ["arm-linux-gnueabihf-gcc","-mcpu=cortex-a9","-mfpu=vfpv3-d16","-static"]
        emu = [str(args.arm.resolve()),"-cpu","cortex-a9"]
    cc += ["-std=c11","-O2","-Wall","-Wextra","-Werror","-Wno-unused-parameter",
           "-Wno-unused-function"]
    if args.linux:
        (tmp/"kernel.inc").write_text(helpers(args.linux.resolve()))
        cc += ["-DCORE"]
    for label, text, rc, expected in [
        ("original",orig.decode(),1,(48,40,8,10,10,"CUHI")),
        ("revised",revised.decode(),0,(0,0,0,0,0,"UIHC"))]:
        body = cut(text,"static int hx_spi_probe(", "MODULE_ALIAS(")
        remove = [ "-DREMOVE" ] if ".remove = hx_spi_remove," in text else []
        (tmp/"driver.inc").write_text(body)
        sp.run(cc+remove+["lifecycle.c","-o","check"], env=env, cwd=tmp, timeout=40, check=True)
        run = sp.run(emu+["./check"], text=True, env=env, cwd=tmp, stdout=sp.PIPE, timeout=10)
        print(label,run.stdout,end="")
        exp = ("cases=92 clock imbalance=%d controller imbalance=%d early release on detach=%d\n"
               "after 10 IRQ deferrals and a normal attach/detach: extra clocks=%d hosts=%d order=%s\n") % expected
        assert run.returncode==rc and run.stdout==exp, run.returncode
    print("PASS", "Cortex-A9" if args.arm else "native", "Linux helpers" if args.linux else "portable model")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Assertions must be enabled")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source",type=Path)
    parser.add_argument("--linux",type=Path,help="Matching Linux 6.12 source root")
    parser.add_argument("--arm",type=Path,help="Path to qemu-arm")
    with tempfile.TemporaryDirectory() as td:
        probe(Path(td).resolve(),parser.parse_args())
