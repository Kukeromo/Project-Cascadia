# A5 audio and overlay regression tests

These are standalone test fixtures on a separate review branch. They run against the public files in this checkout at base `b2f8658411c838b1bffae8cd6cda1a2609add269`. The two proposals are independent. Each test applies the corresponding driver diff to a temporary copy, verifies the result against the proposed file, reverses the diff and compares the original and revised behavior.

From the root of this checkout, on Linux with Python 3.9+, Git, GCC and the address and undefined-behavior sanitizer runtimes installed, run whichever checks you want to review.

```sh
python3 -ISB devices/a5/tests/driver-replay/audio/replay.py .
python3 -ISB devices/a5/tests/driver-replay/graphics/replay.py .
python3 -ISB devices/a5/tests/driver-replay/graphics/rows.py .
```

No iPad, kernel build directory, external downloads or personal data are required. Review the code before running. The scripts require a writable temporary directory that allows test executables. They reject different input revisions. Do not run them with Python optimizations or disabled assertions.

| Check | Original | Revised |
| --- | --- | --- |
| Audio timer, persistent restart failure over 100 scheduled ticks | 100 failed restarts, one period notification, still scheduled | One failed restart, one XRUN, timer stopped |
| Failed transfer plus competing stop cases | 0 of 1,260 handled as expected | 1,260 of 1,260 handled as expected |
| 16 direct scanout to overlay transitions | 152 submissions | 16 submissions |
| Screenpad with 4,096-byte rows across four software orientations | 608 submissions | 64 submissions |

The audio fixture calls the transfer, timer and trigger code on a single simulated stream. It also checks 630 controls including successful restart and ring wrap, and 1,260 explicit fresh starts. Add `--linux /path/to/linux-6.12` to the audio command to use the matching Linux PCM error and state helpers. Hardware, time and lock boundaries are simulated. A competing stop is deliberately interleaved after the driver drops its lock.

The graphics fixtures use a 768 × 1,024 panel with one through 16 rectangles. The first tests clipping, movement, ownership, visibility and the fallback after submission or wait errors. The second uses Screenpad’s drawing and box conversion functions. It compares all RGB pixels against an independent calculation on opening and closing. All 128 comparisons must match, and deliberately substituting an incorrect stride must change the result in all four orientations.

Append `--arm /usr/bin/qemu-arm` to any command to use Cortex-A9 emulation and the ARM hard-float cross compiler with static libraries. These are function tests with simulated hardware. They cannot establish how often a transfer fails on an iPad or predict frame rate or energy use.
