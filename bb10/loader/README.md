<!--
SPDX-License-Identifier: Apache-2.0
Copyright The bb2droid Authors
-->

# Handoff loader (`handoff-loader`)

`handoff-loader` is the BB10 program that performs the handoff: it runs as root under QNX, stops QNX on
both CPU cores and passes the CPU to the payload (`bb10/payload`), which then starts the Linux
kernel. It also contains the smaller tests that lead up to that step, each of which returns to
QNX.

## How it fits the handoff

1. BB10 boots normally. `pmem-object` (`bb10/preserved-memory`) reserves two objects in memory that
   survives the handoff: `bb2droid_trace` (trace words, text log, the kernel's breadcrumb page and
   `ram_console`) and `bb2droid_park` (one page for the parked core).
2. On the host, `make-boot-bundle.sh` builds a boot bundle: the payload blob, a zImage, the ATAG list
   and optionally a ramdisk in one file.
3. On the phone, `handoff-loader handoff --blob <bundle> --pmem-base <hex> --park-base <hex>`:
   - checks the blob header, the segments and every address against this boot's reservations
     (`loader-handoff.h`; the checks are pure functions shared with the host tests);
   - copies a trampoline, the blob and the segment sources into one contiguous buffer of its own
     and builds a full level-1 translation table with an identity section for the trampoline
     (`loader-table.h`);
   - with `--tzwdt-state <file>` (written by `tzwdt-state export`, `bb10/tz-watchdog-state`) places this
     boot's TrustZone watchdog state where the payload or the kernel needs it to keep petting the
     TrustZone watchdog;
   - waits until the GPU's core clock has been off for 40 ms, at most 3 s, then goes on in any case: BB10
     may still be drawing the boot chooser's last words, and a GPU handed over in the middle of a frame
     goes on reading commands and page tables in memory that is the new kernel's by then. One clock
     register is read, nothing is written, and the line `LOADER handoff gpu:` says what was seen. The
     kernel lets a GPU that comes over running all the same finish (kernel patch 0158);
   - pets the AP watchdog once, masks interrupts, sends CPU1 to the park stub in the park page
     (MMU and data cache off; the parked core stays there until the kernel writes an entry address
     into the stub's release word), and on CPU0 switches the table, turns the data cache and the
     MMU off and jumps to the payload.
4. The payload copies the segments to their destinations and enters the kernel.

`--check` runs every check and the copy without masking anything. `--dry` is a rehearsal: the real
masked code runs, including the park of CPU1 and MMU off on CPU0, but it turns everything back on
and returns to QNX.

A real run can still come back before the point of no return. The one seen on a phone (twice,
2026-12-19 and 2026-12-20, both with the version before this one) is `LOADER RESULT rc=3 HANDOFF-ABORTED-CPU1-NOT-PARKED`: CPU0 had masked interrupts and
written GO, the loader's second thread, which waits on CPU1 with interrupts enabled, did not park
within the 50 ms CPU0 polls for it, and CPU0 backed out. Nothing was switched, the H of the
Q20Z block was cleared again, both threads returned and BB10 went on. The likely cause is that the
thread had lost CPU1 at that moment and nothing gave the core back to it while CPU0 was masked;
neither thread asks for a priority. The boot chooser launches again after this result
([`bb10/boot-chooser/README.md`](../boot-chooser/README.md)). For the next time it happens the
loader prints, after such a return:

- the heartbeat of the waiting thread (the turns left of its wait, which it stores on every turn)
  as CPU0 read it right after masking and when its poll ended: the same number twice means the
  thread did not run at all in between;
- that thread's status as QNX has it (state, priority, policy, last core), read with
  `DCMD_PROC_TIDSTATUS` on `/proc/self/as` right after the return, before anything else;
- how long the poll took by the timer, whose wraps the poll now counts (the timer of this phone
  wraps every 21 ms, so the difference of two samples said nothing about a 50 ms poll);
- a note that the words of the table switch, the trampoline and the park stub were never written
  on this way out, in place of the zeros the earlier version printed as if they had been read.

Every run also prints the scheduling policy and priority the loader was started with.
`--prio <11..20>` makes both threads `SCHED_FIFO` at that level around the masked section: the
waiting thread before it reports READY, the other before the last look and the `ENTER` line; each
gets its own scheduling back when its section returns. The range lies above the priority QNX
threads start with (10) and below 21, the default of the event threads of QNX's drivers, which
therefore still preempt a thread that spins at that level. Without the option nothing is changed.
*On one phone (2026-12-20) this version passed the steps `info`, `dry`, `mmucycle1` and
`dry-mmucycle` of `loader-stage.sh` and then rehearsals and three handoffs through the boot chooser
(two releases), with the scheduling line printed (`policy=RR priority=10`). A return with
`HANDOFF-ABORTED-CPU1-NOT-PARKED` and `--prio` have run in host tests only: the lines printed after
such a return and the boot chooser's repeat of the launch are not seen on a phone.*

The other commands (`info`, `irqoff`, `rally`, `cache`, `flush`, `ttbr`, `mmucycle`) exercise one
piece of that sequence each and return; `handoff-loader` without arguments prints the usage, and the
header of `handoff-loader.c` describes them. Exit codes: 0 pass, 1 usage, 2 preparation failed (nothing
masked), 3 refused by a check, 4 the section ran and a result is wrong, 5 fatal signal. The last
output line is always `LOADER RESULT rc=<n> <VERDICT>`. Before each masked section an `ENTER` line
is written to standard output and to the synchronous log (`-l <file>`); the `BACK` line after it
exists only if the section returned.

Every instruction that runs with interrupts masked is in `loader-crit.S` /
`loader-crit-body.inc`. The loader never writes flash, boot areas or calibration data; its
writable physical mappings are limited by one policy function (`ow_rw_target_ok`) to the AP
watchdog register block and pages of this boot's two preserved-memory objects.

## Files

| File | Purpose |
|---|---|
| `handoff-loader.c` | the program: argument parsing, preparation, checks, logging |
| `loader-crit.S`, `loader-crit-body.inc`, `loader-crit.h` | the masked sections and their argument block |
| `loader-handoff.h` | checks of blob, segments, ATAG list, park page, TrustZone state |
| `loader-table.h` | level-1 translation table helpers |
| `build.sh`, `static-checks.py` | build and static checks of the linked image |
| `pack-bundle.py` | joins a blob and its segment files into a boot bundle; `show`, `split`, `selftest` |
| `make-boot-bundle.sh` | makes a complete boot bundle from a kernel build and a boot configuration |
| `hosttest/` | host tests (no phone needed) |
| `push.sh`, `push-blob.sh` | developer tools: upload the loader / a bundle to a phone |
| `loader-stage.sh`, `loader-logs.sh` | developer tools that run on the phone: step runner with prerequisites, log collection |

`handoff-loader.c` includes `../common/toolio.h` (logging and read-only physical mapping helpers).

## Build

```
bb10/loader/build.sh
```

Inputs, all outside the repository under the git-ignored `local/` folder (override with the
variable in brackets):

- Android NDK r23c in `local/android-ndk-r23c` (`BB2DROID_NDK_BIN`: its LLVM `bin` folder)
- BB10 NDK target sysroot (`usr/include`, `armle-v7/lib`) in `local/bb10-sysroot` (`BB2DROID_BB10_SYSROOT`)
- Docker image `bb2droid-bb10-build` with the ARM binutils (`BB2DROID_BB10_IMAGE`) (built once with `docker build -t bb2droid-bb10-build bb10/common`)
- optional: the phone's stock `libc.so.3` in `local/stock/libc.so.3` (`BB2DROID_STOCK_LIBC`). When
  present, the build checks with `bb10/common/qnxsyms.py` that every imported symbol exists in
  it; when absent, that check is skipped with a notice.

Output: `out/handoff-loader` and `out/handoff-loader.sha256`. Intermediates, listings and the summary of the static checks
(`handoff-loader.checks.txt`) go to `out/work/` (`BB2DROID_LOADER_WORK`).

The executable is linked with the project's own start-up code ([`bb10/common`](../common/README.md)), and the build fails if its link map shows anything taken from the BB10 SDK other than the reference to `libc.so.3`.

The build fails unless the static checks of `build.sh` and `static-checks.py` pass. They read the disassembly of the linked image and
check, among other things: the import list against an allow list; that privileged writes exist
only inside the masked sections, and that those sections make no calls, hold no literal words and
use the stack only at entry and exit; that the `--dry` copy of the code differs from the real one
only in having every privileged write replaced by `nop`; that the image has no `smc`, no
floating-point instruction and no reference to the download-mode cookie; that physical memory is
mapped from exactly four call sites with the expected protection constants; and that there is one
device register write (the AP watchdog pet).

## Test

```
bb10/payload/build.sh        # the tests make blobs from the payload templates
bb10/loader/build.sh
BB2DROID_EMU_PYTHON=<python with the unicorn package> bb10/loader/hosttest/run.sh
```

1. `tabletest.c` — native unit tests of the table helpers and of every check in `loader-handoff.h`.
2. `emu.py` — the masked sections of the built image under the Unicorn CPU emulator.
3. `handofftest.py` — the handoff sequence under Unicorn, chained into a real payload blob.
4. `flow.sh` — `handoff-loader.c` compiled natively against `hosttest/shim` (a stand-in for QNX and for
   the masked sections) and run through every command and failure path; also `pack-bundle.py selftest`.
5. `bundle-test.sh` — `make-boot-bundle.sh` with made-up kernel builds and the real boot configurations:
   which kernel and configuration it takes by default, an explicit choice, and that it stops on a
   command line the kernel has no code for. It needs only `bb10/payload/out/payload.bin` and Python 3,
   and can be run on its own.

The tests need a C compiler, Python 3 and Unicorn (tested with 2.1.4). They say nothing about QNX
or the phone. A copy of the output goes to `out/work/hosttest-output.txt`.

## Making a boot bundle

```
sh bb10/loader/make-boot-bundle.sh <pmem-base> [run id]
```

Defaults: the kernel from `kernel/msm8960/out/q20_android_defconfig` (the configuration that runs
Android; `BB2DROID_BUNDLE_KERNEL=<build output folder>` names another, for example
`kernel/msm8960/out/q20_android_test_defconfig`), the boot configuration
`devices/classic/boot/default.json` (`BB2DROID_BUNDLE_CONFIG=devices/classic/boot/development.json` selects
the development configuration, which opens a root shell on USB without authentication). The script
passes the kernel's `kernel.config` to `make-atags.py`, which stops when the command line asks for
something the kernel has no code for and names the option, for example
`q20_sd=rw: the kernel has no CONFIG_Q20_SD`; the error lines are printed before `BUNDLE FAIL`.
A ramdisk is added with `BB2DROID_BUNDLE_RAMDISK=<file>` and the park page address with
`BB2DROID_BUNDLE_PARK=<hex>`; see the header of the script. The bundle depends on the
addresses `pmem-object reserve` printed in the current boot of the phone.

## Running on a phone by hand

The boot chooser (`bb10/boot-chooser`) does all of this on the phone. The scripts here are for
development. They need `BB2DROID_SSH`: your own command that runs its argument in a root shell on the
phone (there is no default).

```
BB2DROID_SSH=<command> sh bb10/loader/push.sh
$BB2DROID_SSH 'sh -s prep <sum:size>' < bb10/loader/loader-stage.sh
$BB2DROID_SSH 'sh -s list'            < bb10/loader/loader-stage.sh
```

`loader-stage.sh` runs one step per call, records each result on the phone and refuses a step whose
prerequisites have not passed with the same executable; the real handoff additionally requires a
rehearsal that passed in the same boot with the same files. Its header lists the steps and what to
do when one hangs.

A handoff that goes wrong can hang the phone until a watchdog resets it or the power key is held
for 15 seconds. The loader itself writes nothing to persistent storage except its log files.
