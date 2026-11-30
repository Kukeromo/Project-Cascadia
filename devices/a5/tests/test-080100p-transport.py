#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the opt-in MLC writer with fake controller calls; no hardware access."""

import os
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest


package_test = runpy.run_path(str(Path(__file__).with_name("test-ppn-package.py")))
driver = package_test["DRIVER"]
function = package_test["function"]


PRELUDE = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sftl.h"
#define NBUS 2
#define BIT(n) (1u << (n))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, val) ((x) = (val))
#define dev_err(dev, ...) do { if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define mutex_lock(x) do { assert(!*(x)); *(x) = 1; } while (0)
#define mutex_unlock(x) do { assert(*(x)); *(x) = 0; } while (0)
struct ppn_bus { unsigned int index; };
struct apple_ppn {
    struct ppn_bus bus[NBUS];
    int lock;
    bool gone, write_halted;
    unsigned int slc_row_bit;
};
static struct apple_ppn p = { .bus = {{0}, {1}}, .slc_row_bit = 20 };
static bool allow_write = true;
static char trace[256];
static unsigned length, ordinal, addresses[8], buses[8], naddresses;
static const struct ppn_bus *active;
static int issue_error, wait_error, injected, erase_injected;
static unsigned fail_at_address;
static u8 poll_result = 0x62, raw_result = 0x40;
static int inject_program_now(void) { return injected; }
static bool inject_erase_now(void) { return erase_injected; }
static void record(char event) {
    assert(p.lock && length < sizeof(trace)-1);
    trace[length++] = event;
    trace[length] = 0;
}
static void bus_soft_reset(const struct ppn_bus *b) {
    assert(!active); (void)b; record('R');
}
static void ce_select(const struct ppn_bus *b) { assert(!active); active = b; record('S'); }
static void ce_deselect(const struct ppn_bus *b) { assert(active == b); active = NULL; record('D'); }
static void clear_events(const struct ppn_bus *b) { assert(active == b); record('C'); }
static void address(const struct ppn_bus *b, unsigned int row, unsigned int n) {
    assert(active == b && n == 4 && naddresses < 8);
    addresses[naddresses] = row; buses[naddresses++] = b->index;
}
static int cmd_addr(const struct ppn_bus *b, u32 cmd, u32 row, unsigned int n) {
    assert(cmd == 0x8a); address(b, row, n); record('A'); return issue_error;
}
static int cmd_addr_cmd(const struct ppn_bus *b, u32 a, u32 z, u32 row, unsigned int n) {
    assert(a == 0x6a && z == 0xd7); address(b, row, n); record('E'); return issue_error;
}
static u8 data[SFTL_PAGE_SIZE], meta[SFTL_META_PAGE];
static int tx_unit(const struct ppn_bus *b, const u8 *d, const u8 *m) {
    assert(active == b);
    unsigned unit = ordinal++ % 4;
    assert(d == data + unit * 4096 && m == meta + unit * 16);
    record('T'); return 0;
}
static int cmd_only(const struct ppn_bus *b, u32 cmd) {
    assert(active == b);
    assert(cmd == 0x17 || cmd == 0x79 || cmd == 0x77);
    record(cmd == 0x17 ? 'F' : cmd == 0x79 ? 'W' : 'Z'); return 0;
}
static int poll_wait(const struct ppn_bus *b, unsigned int us, u8 *st) {
    assert(active == b && us == 2000000);
    *st = naddresses == fail_at_address ? 0x41 : poll_result;
    record('P'); return wait_error;
}
static int op_status(const struct ppn_bus *b, u8 *st) {
    assert(active == b); *st = raw_result; record('O'); return 0;
}
static void fresh(void) {
    assert(!active && !p.lock); length = ordinal = naddresses = 0; trace[0] = 0;
    p.write_halted = false; injected = erase_injected = wait_error = issue_error = 0;
    poll_result = 0x62; raw_result = 0x40; fail_at_address = 0;
}
"""

MAIN = r"""
int main(void) {
    _Static_assert(SFTL_NUM_SB == 1056, "wrong geometry");
    struct sftl_prog pages[] = {
        {.bank = 3, .block = 1055, .page = 255, .data = data, .meta = meta},
        {.bank = 0, .block = 7, .page = 0, .data = data, .meta = meta}
    };
    const struct sftl_prog good = pages[1];
    const struct sftl_prog bad[] = {
        {.bank=4, .data=data, .meta=meta}, {.slc=true, .data=data, .meta=meta},
        {.block=1056, .data=data, .meta=meta}, {.page=256, .data=data, .meta=meta},
        {.data=NULL, .meta=meta}, {.data=data, .meta=NULL}
    };
    assert(apple_ppn_program(&p, pages, 2) == 0);
    assert(!strcmp(trace, "RSCATTTTFWPDRRSCATTTTFWPDR"));
    assert(buses[0] == 1 && addresses[0] == (0x80000u | (1055u << 8) | 255u));
    assert(buses[1] == 0 && addresses[1] == 7u << 8);
    fresh();
    assert(apple_ppn_program(&p, NULL, 1) == -EINVAL);
    for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); ++i) {
        pages[1] = bad[i];
        assert(apple_ppn_program(&p, pages, 2) == -EINVAL && !length);
    }
    pages[1] = good;
    assert(apple_ppn_erase(&p, 4, 1) == -EINVAL);
    assert(apple_ppn_erase(&p, 0, 1056) == -EINVAL && !length);
    allow_write = false;
    assert(!apple_ppn_write_allowed(&p));
    assert(apple_ppn_program(&p, pages, 2) == -EPERM);
    assert(apple_ppn_erase(&p, 0, 10) == -EPERM && !length);
    allow_write = true;
    assert(apple_ppn_write_allowed(&p));
    p.gone = true;
    assert(apple_ppn_program(&p, pages, 2) == -ENODEV);
    assert(apple_ppn_erase(&p, 0, 10) == -ENODEV && !length);
    p.gone = false;
    assert(apple_ppn_erase(&p, 2, 1055) == 0);
    assert(!strcmp(trace, "RSCEWPOZDR") && buses[0] == 0);
    assert(addresses[0] == (0x80000u | (1055u << 8)));

    for (unsigned i = 0; i < 7; ++i) {
        fresh();
        switch (i) {
        case 0: poll_result = 0x02; break; /* no ready */
        case 1: poll_result = 0x41; break;
        case 2: poll_result = 0x50; break;
        case 3: issue_error = -ETIMEDOUT; break;
        case 4: wait_error = -ETIMEDOUT; break;
        case 5: injected = 1; break;
        case 6: injected = 2; break;
        }
        assert(apple_ppn_program(&p, pages, 2) == (issue_error || wait_error ? -ETIMEDOUT : -EIO));
        assert(naddresses == (unsigned)(injected != 1));
        assert(!active && p.write_halted && !apple_ppn_write_allowed(&p));
        unsigned before = length;
        assert(apple_ppn_program(&p, pages, 2) == -EROFS);
        assert(apple_ppn_erase(&p, 0, 10) == -EROFS && length == before);
    }
    fresh();
    struct sftl_prog three[] = {pages[0], pages[1], pages[0]};
    fail_at_address = 2;
    assert(apple_ppn_program(&p, three, 3) == -EIO && naddresses == 2 && p.write_halted);
    assert(buses[0] == 1 && buses[1] == 0 && !active);
    for (unsigned i = 0; i < 4; ++i) {
        fresh();
        switch (i) {
        case 0: raw_result = 0x62; break; /* erase raw status must be exactly 0x40 */
        case 1: issue_error = -ETIMEDOUT; break;
        case 2: wait_error = -ETIMEDOUT; break;
        case 3: erase_injected = 1; break;
        }
        assert(apple_ppn_erase(&p, 0, 10) < 0 && p.write_halted && !active);
        unsigned before = length;
        assert(apple_ppn_program(&p, pages, 2) == -EROFS);
        assert(apple_ppn_erase(&p, 0, 10) == -EROFS && length == before);
    }
}
"""


class WriterTests(unittest.TestCase):
    def test_mlc_commands_and_failure_stop(self):
        text = driver.read_text()
        write_path = text[text.index("static bool mapped_080100p_block("):]
        constants = ["ROW_ADDR_BYTES", "OP_ERASE", "OP_ERASE_CONFIRM", "OP_PROGRAM",
                     "OP_PROG_CONFIRM", "OP_STATUS_WAIT", "OP_END", "ST_READY",
                     "ST_GENERAL_ERR", "ST_FAIL", "WAIT_STATUS_US", "WAIT_ERASE_US"]
        defines = [next(line for line in text.splitlines()
                        if line.split()[:2] == ["#define", name]) for name in constants]
        functions = [function(text, name) for name in ["static u32 make_row(", "static int tx_page("]]
        functions += [function(write_path, name) for name in
                      ["static bool mapped_080100p_block(", "static void halt_080100p_writes(",
                       "int apple_ppn_erase(", "static int program_issue(",
                       "int apple_ppn_program(", "bool apple_ppn_write_allowed("]]
        code = "\n".join([PRELUDE, *defines, *functions, MAIN])
        with tempfile.TemporaryDirectory() as directory:
            src = Path(directory) / "writer.c"
            exe = src.with_suffix("")
            src.write_text(code)
            subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-DSFTL_080100P_WRITE", "-I", str(driver.parent),
                            str(src), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
