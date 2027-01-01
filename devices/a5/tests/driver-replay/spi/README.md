# A5 SPI probe and removal regression

From the root of this test branch on Linux, with Python 3.9 or later, Git, GCC and its AddressSanitizer and UndefinedBehaviorSanitizer runtimes installed, run

```sh
python3 -ISB devices/a5/tests/driver-replay/spi/replay.py .
```

The runner checks the original driver from b2f8658411c838b1bffae8cd6cda1a2609add269, applies the proposed diff in a temporary directory, checks the new file, and verifies the reverse diff. It compiles each probe and the original remove function with a small resource model. A successful test requires the original to reproduce the imbalance and the new version to pass. Run from this test checkout, which keeps the original driver in place.

The 92 cases include 84 failed probes and eight successful attaches followed by removal. The clock is initially unused or already enabled elsewhere. The model also exercises ten consecutive attempts with a deferred IRQ followed by a normal attach and removal. An initial clock enable belonging to another user must survive.

| Observation | Original | With change |
| --- | ---: | ---: |
| Clock enable left over on failure | 48 | 0 |
| Controller reference left over on failure | 40 | 0 |
| Removal with early release | 8 | 0 |
| Extra enables after ten deferrals and final removal | 10 | 0 |
| Extra references after that sequence | 10 | 0 |

The first two counts can overlap. The trace should go from `CUHI` to `UIHC`. U unregisters the bus, I frees the IRQ, H drops the host reference and C disables the clock.

Pass `--linux /path/to/linux-6.12` to use the pinned clock and SPI resource helpers from Linux 6.12. Pass `--arm /path/to/qemu-arm` for Cortex-A9 emulation with the ARM hard-float GCC cross compiler and static C libraries. These options can be combined.

This fixture simulates resource ownership, registration and interrupt handling. It does not load a driver, use a device or test physical power transitions.
