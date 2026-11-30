#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the PPN package and row checks on the host, without a controller."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest


A5 = Path(__file__).resolve().parents[1]
DRIVER = A5 / "patches/files/drivers/mtd/nand/apple/apple_ppn.c"
KBUILD = DRIVER.with_name("Kbuild")


def function(text, name):
    start = text.index(name)
    start = text.rfind("\n", 0, start) + 1
    return text[start:text.index("\n}", start) + 2]


PRELUDE = r"""
#include <assert.h>
#include <string.h>
#include "sftl.h"
#define NBUS 2
#define NCAU 2
#define FIRMWARE_BYTES 16
#define BIT(n) (1u << (n))
struct apple_ppn { unsigned int slc_row_bit; };
#define dev_err(...) ((void)0)
static uint32_t get_unaligned_le32(const u8 *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 |
           (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
"""


MAIN = r"""
static void put32(u8 *p, uint32_t value)
{
    for (int i = 0; i < 4; ++i)
        p[i] = (value >> (8 * i)) & 0xff;
}

/* Fields read from this 080100P on both buses (0x10 through 0x40). */
static const u32 words[] = {2, 1, 1064, 11, 256, 128, 8, 1, 2, 16448, 1, 16, 4};

int main(void)
{
    u8 params[512] = "PPN Device Info";
    u8 fw[NBUS][FIRMWARE_BYTES] = {"080100P", "080100P"};
    struct apple_ppn p = {0};

    for (unsigned int i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
        put32(params + 0x10 + 4 * i, words[i]);
    assert(check_params(&p, params) == 0);
    assert(has_080100p_params(params));
    for (unsigned int off = 0x10; off <= 0x40; off += 4) {
        params[off] ^= 1;
        assert(check_params(&p, params) < 0 || !has_080100p_params(params));
        params[off] ^= 1;
    }
    params[2] = 'X';
    assert(check_params(&p, params) < 0);

#ifdef SFTL_080100P_LAYOUT
    _Static_assert(SFTL_NUM_SB == 1056u, "080100P FTL layout");
    assert(select_package(&p, fw, true) == 0);
    /* VFL block 1063, page 0; SLC mode observed on the 080100P. */
    assert(make_row(&p, 0, 1063, 0, false) == 0x42700);
    assert(make_row(&p, 0, 1063, 0, true) == 0x142700);
    assert(make_row(&p, 1, 1063, 5, true) == 0x1c2705);
#else
    _Static_assert(SFTL_NUM_SB == 1055u, "Hynix FTL layout");
    assert(select_package(&p, fw, true) == -ENODEV);
#endif
    assert(select_package(&p, fw, false) == -ENODEV);
    fw[1][15] = 'X';
    assert(select_package(&p, fw, true) == -ENODEV);
    fw[0][15] = 'X';
    assert(select_package(&p, fw, true) == -ENODEV);
    for (unsigned int n = 0; n < NBUS; ++n)
        memcpy(fw[n], "040472P_HYNIX_B_", FIRMWARE_BYTES);
#ifdef SFTL_080100P_LAYOUT
    assert(select_package(&p, fw, true) == -ENODEV);
#else
    assert(select_package(&p, fw, false) == 0);
    assert(make_row(&p, 0, 1063, 0, false) == 0x42700);
    assert(make_row(&p, 0, 1063, 0, true) == 0x842700);
    assert(make_row(&p, 1, 1063, 5, true) == 0x8c2705);
#endif
    memcpy(fw[1], "080100P\0\0\0\0\0\0\0\0", FIRMWARE_BYTES);
    assert(select_package(&p, fw, true) == -ENODEV);
    return 0;
}
"""


class PackageTests(unittest.TestCase):
    def test_package_and_geometry(self):
        text = DRIVER.read_text()
        code = "\n".join([PRELUDE, function(text, "check_params("),
                          function(text, "has_080100p_params("),
                          function(text, "select_package("),
                          function(text, "static u32 make_row("), MAIN])
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / "profiles.c"
            exe = Path(d) / "profiles"
            c.write_text(code)
            for defines in ([], ["-DSFTL_NO_WRITE"],
                            ["-DSFTL_NO_WRITE", "-DSFTL_080100P_READONLY"],
                            ["-DSFTL_080100P_WRITE"]):
                with self.subTest(defines=defines):
                    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-O2",
                                    "-I", str(DRIVER.parent),
                                    *defines, str(c), "-o", str(exe)], check=True)
                    subprocess.run([str(exe)], check=True)

    def test_writer_exclusion(self):
        for defines in ([], ["-DSFTL_NO_WRITE"]):
            with self.subTest(defines=defines):
                cmd = [os.environ.get("CC", "cc"), "-E", "-DSFTL_080100P_READONLY",
                       *defines, str(DRIVER.with_name("sftl_write.c"))]
                result = subprocess.run(cmd, stdout=subprocess.DEVNULL,
                                        stderr=subprocess.PIPE, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("080100P NAND", result.stderr)

    def test_writer_profile_matches_installer(self):
        helper = A5 / "tools/nand-volume/Kbuild"
        for path in (KBUILD, helper):
            template = f'include {path}\nall:\n\t@echo "$(ccflags-y)"\n'
            for switch in ("SFTL_080100P_WRITE=1", "CONFIG_APPLE_SFTL_080100P_WRITE=y"):
                with self.subTest(path=path, switch=switch):
                    args = ["make", "-s", "-f", "-", "KBUILD_EXTMOD=external", switch]
                    flags = subprocess.check_output(args, input=template, text=True).split()
                    self.assertIn("-DSFTL_080100P_WRITE", flags)
                    for conflict in ("SFTL_READONLY=1", "SFTL_080100P_READONLY=1"):
                        failed = subprocess.run([*args, conflict], input=template,
                                                text=True, capture_output=True)
                        self.assertNotEqual(failed.returncode, 0)

    def test_profile_kbuild(self):
        makefile = f"""include {KBUILD}
all:
	@echo "$(ccflags-y) $(apple_ftl-y)"
"""
        modes = [
            (["KBUILD_EXTMOD=external"], False, False),
            (["KBUILD_EXTMOD=external", "SFTL_READONLY=1"], True, False),
            (["KBUILD_EXTMOD=external", "SFTL_080100P_READONLY=1"], True, True),
            (["CONFIG_APPLE_SFTL_080100P_READONLY=y"], True, True),
        ]
        for switches, readonly, variant in modes:
            with self.subTest(switches=switches):
                args = ["make", "-s", "-f", "-", "CONFIG_APPLE_SFTL_WRITE=y", *switches]
                output = subprocess.check_output(args, input=makefile, text=True).split()
                self.assertEqual("-DSFTL_NO_WRITE" in output, readonly)
                self.assertEqual("-DSFTL_080100P_READONLY" in output, variant)
                self.assertEqual("sftl_write.o" in output, not readonly)


if __name__ == "__main__":
    unittest.main()
