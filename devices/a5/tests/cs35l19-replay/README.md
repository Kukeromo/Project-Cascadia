# iPad mini 1 speaker volume replay

This is an offline comparison for the two CS35L19 amplifiers on P105. It runs the A5 button code, mixer callbacks and selected Linux 6.12 audio functions against two simulated register banks. It has no device or sound dependencies.

## Why check these paths?

1. In [Linux 6.12](https://github.com/torvalds/linux/blob/v6.12/sound/soc/soc-component.c#L736-L775), a failed register read can reach the [signed mixer getter](https://github.com/torvalds/linux/blob/v6.12/sound/soc/soc-ops.c#L396-L421) as an unsigned error code. With a minimum of 0x34 and a mask of 0xff, a single -EIO becomes 199. The getter reports success. [The mini's Volume Down handler](https://github.com/rzxvx/Project-Cascadia/blob/b2f8658411c838b1bffae8cd6cda1a2609add269/devices/a5/tools/p105-keys.c#L553-L585) rounds 199 down to 196 and writes it to both channels, even when the previous level was only 108. A range check on the button side cannot distinguish 199 from a valid reading.
2. In [PR 187](https://github.com/rzxvx/Project-Cascadia/pull/187), a failed save can leave an older DIG_VOL in sleep_vol. Linux [continues suspend and resume regardless of the component callback results](https://github.com/torvalds/linux/blob/v6.12/sound/soc/soc-component.c#L378-L390). If the restore write fails, the next playback can inherit the reset level.

## Run

Use Python 3.9+, Git and GCC with its undefined behavior sanitizer on Linux. The runner accepts partial source trees. All files must match their upstream bytes.

- Cascadia main at [b2f8658](https://github.com/rzxvx/Project-Cascadia/tree/b2f8658411c838b1bffae8cd6cda1a2609add269) supplies `devices/a5/tools/p105-keys.c` and `devices/a5/patches/files/sound/soc/codecs/cs35l19.c`.
- [Linux v6.12](https://github.com/torvalds/linux/tree/v6.12) supplies `include/sound/soc.h`, `sound/soc/soc-component.c` and `sound/soc/soc-ops.c`.
- For the optional sleep comparison supply the [PR 187 codec file](https://github.com/rzxvx/Project-Cascadia/blob/a2b700370d5d0a48a737838cb44c5c203403f6a8/devices/a5/patches/files/sound/soc/codecs/cs35l19.c) at a2b7003 as a file or in a separate checkout.

```sh
python3 -ISB replay.py /path/to/Cascadia /path/to/linux
python3 -ISB replay.py /path/to/Cascadia /path/to/linux --pr187 /path/to/pr187/cs35l19.c
```

The runner checks SHA-256 hashes, applies and reverses the changes on temporary copies, and compiles extracted functions into a standalone test. The main and PR variants are alternatives. The PR restore experiment goes on top of its checked getter. No checkout is modified.

## Expected results

| Injected failure | Original | Proposed change |
| --- | --- | --- |
| Single failed left read on Down at 108 | Both controls set to 196 | Both stay at 108 with zero requests |
| Five error codes, two button directions, two failed-read output behaviors | 20 of 20 issue writes | Zero of 20 |
| First save fails and leaves output untouched | 204 | 0 |
| Previous snapshot 212, current level 108, failed save | 212 | 0 |
| Failed restore, communication recovers by playback | 204 | 108 |

Numbers above are mixer indices, not percentages. Level 0 is the minimum gain of −102 dB. Level 204 is 0 dB. The printed −777 is the test's untouched output sentinel.

- [Main getter](read-main.patch) and [PR getter](read-187.patch) return register errors before decoding and reject out-of-range levels. The latter retains the PR's lock. Each version is exercised over all 256 register bytes and 34 normal button steps.
- [PR restore experiment](restore-187.patch) retries a failed save or restore once. A failed save uses the minimum for that channel. A failed restore keeps the intended level pending for the next power-up before amplifier enable. A successful new control write supersedes the pending value. The test covers 256 register bytes × 3 read failure counts × 3 write failure counts × 2 failed-read output behaviors, plus repeated sleep, two independent channels, failed replay and explicit volume changes.

The model substitutes I/O, clocks, delays, locks and the control transport. It checks lock balance without concurrent threads. The reset value comes from the PR's driver comment. These tests establish software behavior under injected failures. They cannot establish field frequency, electrical behavior or sound quality. No kernel was loaded and no physical suspend test was performed.
