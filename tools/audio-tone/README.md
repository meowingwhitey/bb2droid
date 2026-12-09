<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# audio-tone

A developer tool for bringing up audio, published as it is and not supported. Nothing in the
handoff or in Android depends on it.

`audio-tone` is one small static program for 32-bit ARM Linux that plays a short, quiet sine
tone on an ALSA PCM device, records from one and prints the levels of what it captured, and
lists, reads and sets ALSA controls. The shells used while
audio is brought up have no player and no mixer: the root shell of the test kernel has a
static busybox 1.22, and the Android development shell has toybox; neither has `aplay`,
`tinyplay` or `tinymix`. `audio-tone` needs nothing on the phone: no C library, no alsa-lib,
no tinyalsa. It talks to `/dev/snd/pcmC<card>D<device>p`, `/dev/snd/pcmC<card>D<device>c` and
`/dev/snd/controlC<card>` with the raw ioctls of the Linux 3.4 sound interface.

Status: checked on a computer (host build, simulated sound card, the ARM binary's generator
under emulation). `play` and `ctl` have been run on the phone with the test kernel's sound card;
`record` has not yet been run against the phone's ALSA driver.

| File | Purpose |
|---|---|
| `audio-tone.c` | The program. Built for the phone by `build.sh`; with `-DAUDIO_TONE_HOST` it builds for a computer |
| `build.sh` | ARM build with the Android NDK r23c, twice, compared byte for byte |
| `hosttest/run.sh` | Host test: no phone, no Docker |
| `hosttest/check.py` | The checks `run.sh` runs (Python 3, standard library) |
| `hosttest/fake-alsa.c` | A simulated sound card for the host test. Never copied to a phone |

## Commands

```
audio-tone play [-c card] [-d device] [-f hz] [-a dbfs] [-t ms] [-r rate] [-n channels]
audio-tone gen  [-f hz] [-a dbfs] [-t ms] [-r rate] [-n channels]  > tone.raw
audio-tone record [-c card] [-d device] [-r rate] [-n channels] [-t ms] [-o file.wav]
audio-tone info [-c card] [-d device]
audio-tone ctl list [-c card]
audio-tone ctl get  [-c card] <name|#numid>
audio-tone ctl set  [-c card] <name|#numid> <value>[,<value>...]
```

Defaults: card 0, device 0, 1000 Hz, -30 dBFS, 200 ms, 48000 Hz, 2 channels; `record` has 2000
ms and 1 channel. Options take their value as the next argument or attached (`-a -20`, `-a-20`);
values are decimal integers, except the file name of `-o`.

- `play` opens the playback device, prints the protocol version and the PCM information, asks
  the driver what it allows for the rate and channels (`hw_refine`), sets interleaved S16_LE
  with a 20 ms period and 4 periods if the driver allows that and otherwise lets the driver
  choose (`hw_params_try`), prints what the driver accepted (`hw_params`, `sw_params`), writes
  the tone and waits until the driver has played it (`drain`, `status`).
- `gen` writes the samples `play` would write, raw S16_LE interleaved, to standard output and
  nothing else; its messages go to standard error. For checking the tone on a computer, and
  for checking the binary on the phone: `audio-tone gen | sha256sum` must print the value of
  `GEN_DEFAULT_SHA256` in `hosttest/check.py`.
- `record` captures from the capture device for the given time and prints the levels of what it
  captured, per 100 ms block and for the whole capture, so that a run tells silence, noise and a
  signal apart without anyone listening; with `-o` it also writes the samples to a WAV file. See
  [record](#record) below.
- `info` reads the card information and every PCM device and stream through the control device
  (no PCM device is opened), then the playback and the capture stream of the selected device
  (`no_stream` for one it lacks; `not_found` when it has neither).
- `ctl list` prints one line per control: numid, interface, name, index, type, access, count,
  and min/max/step for integers or the item names for enumerated controls.
- `ctl get` prints the values (for enumerated controls also the item names).
- `ctl set` takes integers, booleans (`0`, `1`, `on`, `off`) and enumerated items by number or by
  exact item name. One value sets every value of the control; otherwise give one value per
  value, separated by commas. It prints the values before and after.

A control is named exactly as `ctl list` prints it (quote it in the shell) or by `#numid`. A
name shared by several controls is refused; use the numid.

Output is one item per line, `AUDIOTONE <what> key=value ...`; names are quoted with `'`, and a
quote, backslash or non-printable byte in a name is printed as `\xNN`. The last line is
`AUDIOTONE RESULT rc=<n> <word>`, and the exit status is `n`:

| rc | words | meaning |
|---|---|---|
| 0 | `ok` | done |
| 2 | `usage`, `refused`, `ambiguous` | bad arguments, a value outside the limits, an output file `record` may not write, a name shared by several controls; nothing was opened or written |
| 3 | `open_failed`, `not_found` | no such device, control or stream, or `record` could not create its output file; `EBUSY` means another program has the device |
| 4 | `ioctl_failed`, `not_supported`, `bad_state`, `write_failed` | the driver refused an ioctl (the line before names it and its errno), or writing the output failed |
| 5 | `underrun`, `overrun` | `play`: the driver ran out of samples; `record`: the driver's buffer filled before it was read (`EPIPE` for both); the stream was stopped |
| 6 | `timeout` | the driver did not take, play or deliver the samples in time; the stream was stopped |
| 7 | `readback_differs` | `ctl set` wrote, but the control reads back something else |

## record

`record` opens `/dev/snd/pcmC<card>D<device>c` as `play` opens the playback device
(non-blocking; a device in use fails at once with `EBUSY`), prints the protocol version, the PCM
information and what the driver allows (`hw_refine`), and sets interleaved S16_LE.

The capture side of the DSP's PCM driver (`msm-pcm-q6`) opens the DSP's read stream in every
`HW_PARAMS` call and is left without it when that call fails, so a second `HW_PARAMS` on the same
open device is not safe. `record` therefore makes every choice with `HW_REFINE` and calls
`HW_PARAMS` once. The DSP also wants 2, 4, 8 or 16 periods of 320 to 4096 bytes, in steps of 32
bytes. Attempt 1 is a 20 ms period and 4 periods, fitted to what the driver and the DSP allow;
when the driver refuses that pair, attempt 2 refines the DSP's ranges, fixes the period nearest
20 ms, refines, fixes the period count nearest 4 and refines once more (one `hw_refine_try` line
per attempt). If `HW_PARAMS` then fails, `record` reports it and stops (rc 4 `not_supported`);
it does not try again on that device.

It then prepares the stream, opens the output file (with `-o`), starts the stream with an
explicit `START` and reads one period per `READI_FRAMES` call: the DSP's driver copies capture
data one period at a time and mishandled other sizes before kernel patch 0116, so reading one
period also works on older kernels. A read that returns less
than it asked for is followed by one for the rest of that period (counted as `short_reads`).
When no period is ready (`EAGAIN`) it sleeps 5 ms. It reads whole periods and keeps the first
rate × ms / 1000 frames. When it has them, or at an error, it prints the stream state, stops the
stream (`DROP`), and prints the levels of what it kept and finishes the file: also after an
overrun or a timeout. The program has one static buffer of one period (at most 4096 bytes) and
writes each period to the file as it comes; the capture is never held in memory.

Output, from the simulated card of the host test (`record -n 2 -t 300`; the card's first channel
is a 1 kHz tone with a DC offset, loud in the second 100 ms, with three clipped samples in the
first; its second channel is silent):

```
AUDIOTONE request card=0 device=0 rate=48000 channels=2 ms=300 format=S16_LE frames=14400 out='/data/local/tmp/mic.wav'
AUDIOTONE hw_refine_try attempt=1 period_frames=960 periods=4 result=ok
AUDIOTONE start ok
AUDIOTONE block i=0 start_ms=0 frames=4800 rms_dbfs=-31.6,-inf peak=32768,0
AUDIOTONE block i=1 start_ms=100 frames=4800 rms_dbfs=-15.3,-inf peak=8300,0
AUDIOTONE block i=2 start_ms=200 frames=4800 rms_dbfs=-41.3,-inf peak=700,0
AUDIOTONE read frames_read=14400 frames_kept=14400 of=14400 period_frames=960 reads=15 short_reads=0 waits=7 first_data_ms=0 elapsed_ms=48
AUDIOTONE status state=RUNNING hw_ptr=14400 appl_ptr=14400 avail=0 delay=0
AUDIOTONE level ch=0 frames=14400 peak=32768 peak_dbfs=0.0 rms_dbfs=-19.9 rms_raw_dbfs=-19.9 dc=302.3 clipped=3 min=-32768 max=32767 verdict=clipping
AUDIOTONE level ch=1 frames=14400 peak=0 peak_dbfs=-inf rms_dbfs=-inf rms_raw_dbfs=-inf dc=0.0 clipped=0 min=0 max=0 verdict=zero
AUDIOTONE wav path='/data/local/tmp/mic.wav' frames=14400 bytes=57644 header=ok
AUDIOTONE RESULT rc=0 ok
```

(the `open`, `pcm_version`, `pcm_info`, `hw_refine`, `hw_params`, `sw_params`, `prepare` and
`wav_open` lines are as for `play`.)

- `block`: one line per 100 ms, block k being frames rate × k / 10 up to rate × (k + 1) / 10 (the
  last block may be shorter), with the channels separated by commas: the RMS with the block's own
  mean removed, and the peak. A tap or a word near the microphone shows as a few loud blocks among
  quiet ones.
- `read`: frames read and kept, the period, the number of reads, short reads and 5 ms waits, the
  time from `START` to the first data (`-1`: none) and the time of the whole capture.
- `level`, one line per channel, over the whole capture: `peak` (the largest absolute sample;
  32768 for -32768) and `peak_dbfs`; `rms_dbfs`, the RMS with the mean removed, and
  `rms_raw_dbfs`, the RMS of the samples as they are; `dc`, the mean in LSB; `clipped`, the samples
  at -32768 or 32767; `min` and `max`.
- `verdict`: `zero` every sample is 0; `constant` every sample has the same other value;
  `clipping` some sample is at -32768 or 32767; `signal` anything else; `none` nothing was
  captured. Checked in that order. `signal` does not tell noise from sound, let alone speech:
  compare the levels and the blocks of a quiet run with those of a run with a sound.

0 dBFS is a peak, or an RMS, of 32767. Levels are printed with one decimal; `-inf` means no
energy at all (all samples 0, or for `rms_dbfs` all samples equal). They are computed with
integers only: the exact sums of the samples and of their squares (128-bit products where they
need it) and a fixed-point log2 with 20 fractional bits, so a printed level is within 0.05 dB
(the rounding to one decimal) plus less than 0.001 dB of the exact value; `dc` is rounded to a
tenth of an LSB.

The output file is a PCM WAV file with the standard 44-byte header (RIFF/WAVE, a `fmt` chunk for
16-bit PCM, a `data` chunk). The header is written first for the requested length and rewritten
at the end for the frames written, so its sizes are right also when the capture ended early (a
killed program leaves the requested length in it). The file is created with mode 0644, or
emptied if it exists, and only after the driver has accepted the parameters: a refused or failed
setup leaves no file. Without `-o` nothing is written.

## Safety limits

The program refuses, before it opens anything:

- a frequency outside 20..8000 Hz, or not below half the sample rate;
- a level above -6 dBFS or below -60 dBFS (0 dBFS is a peak of 32767);
- a duration outside 10..3000 ms (`record`: 10..10000 ms);
- a sample rate outside 8000..48000 Hz, or other than 1 or 2 channels;
- a card above 31 or a device above 63;
- for `record`, an output file whose name starts with `/dev/`, `/proc/` or `/sys/`, or that
  exists and is not a regular file (a device, a folder, a FIFO, or a symbolic link to one of
  those), or that cannot be checked. The file is checked with `stat` before anything is opened,
  and the open file is checked again before anything is written to it (should it have changed in
  between, the result is rc 2 `refused` after the device was opened, and nothing is written).

Every tone fades in and out over 5 ms (raised cosine), so it starts and ends at 0 without a
click. The level is the digital level only: what comes out of the speaker also depends on the
codec and amplifier gains, so set those low before the first tone.

`play` never waits without a limit: the device is opened non-blocking (a device in use fails at
once with `EBUSY`), writing gives up after the tone's length plus two buffers plus 2 s, draining
after one buffer plus the tone's length plus 2 s, and on any error the stream is stopped
(`DROP`) before the device is closed. `record` likewise gives up reading after the requested
length plus two buffers plus 2 s from `START`, and stops the stream before it closes the device
whenever `HW_PARAMS` has succeeded.

`ctl set` refuses values outside the control's min..max (and integers that are not min plus a
multiple of a non-zero step), item numbers past the last item, controls that are not writable,
and byte and IEC958 controls. The 3.4 kernel does not check the range of most controls itself.

## Build

```sh
bash tools/audio-tone/build.sh
```

Needs the Android NDK r23c in `local/android-ndk-r23c` (git-ignored; `BB2DROID_NDK_BIN` names
another clang bin folder). No Docker. The compiler is the NDK's clang with
`--target=armv7a-none-linux-gnueabi -march=armv7-a -mthumb -mfloat-abi=soft -mfpu=none -Oz
-ffreestanding -fno-builtin -nostdlib -nostdinc`, the linker its `ld.lld` with `-static
--build-id=none --gc-sections --strip-all`. The program brings its own `_start`, system calls,
`memset`/`memcpy` and 32-bit division helpers, and divides 64-bit values by shifting and
subtracting; the tone generator is integer-only (a 257-point quarter-wave table, a 32-bit phase
accumulator, a level table per dB), and so are `record`'s levels (exact sums, 128-bit products,
a fixed-point log2).

The script builds twice, from the source where it is and from a copy in another folder, and fails
unless both give the same bytes. It also fails if the result is not a static 32-bit ARM
executable, has a program interpreter or a dynamic section, contains a floating-point, NEON or
divide instruction, or contains a path of the build machine. Output: `out/audio-tone` (about
23 KB) and `out/audio-tone.sha256`; the disassembly and readelf output are in `out/work/`.

The structure sizes and ioctl numbers of the 3.4 interface (`include/sound/asound.h`, PCM
protocol 2.0.10, control protocol 2.0.7) are checked at compile time for the ARM build:
`snd_pcm_info` 288 bytes, `snd_pcm_hw_params` 604, `snd_pcm_sw_params` 104, `snd_pcm_status`
108, `snd_xferi` 12, `snd_ctl_card_info` 376, `snd_ctl_elem_id` 64, `snd_ctl_elem_list` 72,
`snd_ctl_elem_info` 272, `snd_ctl_elem_value` 712.

## Testing

```sh
sh tools/audio-tone/hosttest/run.sh
```

Needs a C compiler (`cc`, or `CC`) and Python 3 on the computer; no phone and no Docker. When
the NDK is present it runs `build.sh` first. Last line `HOSTTEST pass=<n> fail=0`. Output goes
to `out/work/hosttest/`. It checks:

- `gen`: the byte count (rate × ms / 1000 × channels × 2), equal channels, every sample within
  1 LSB of the ideal tone, the peak within 1 LSB of the requested level, the frequency by zero
  crossings within 1 %, fades that start and end at 0 and rise and fall monotonically, the
  same bytes on a second run, and the sha256 of the default tone;
- refusals: out-of-range and malformed arguments give rc 2 and write nothing; `play` refuses
  before it opens anything;
- `play`, `record`, `info` and `ctl` against a folder without devices and against plain files;
- `play`, `info` and `ctl` against the simulated card of `fake-alsa.c`: `play` writes exactly
  the frames `gen` writes; the fallback when the driver refuses the period; underrun; timeout;
  a busy device; listing, reading and setting controls; refused values write nothing;
- `record` against the simulated card, which delivers a known signal (a tone with a DC offset,
  louder every third 100 ms, three clipped samples, a silent second channel): mono and stereo at
  48000, 44100 and 8000 Hz; the WAV file is valid (header sizes, a second reading with Python's
  `wave` module) and holds exactly the frames the card delivered; every `level` and `block` value
  against the value computed in Python from the same samples (dB within 0.06); the verdicts; one
  period per read, and the rest of a period after a short read; `HW_PARAMS` exactly once, with a
  period count and size the DSP takes (the card fails a second call); the refined fallback when
  the driver refuses the first choice; a refused `HW_PARAMS` that is not retried; overrun and
  timeout, with the levels and a valid file of what was read; a busy device; an existing file
  replaced; no file without `-o`; refused arguments and output files (under `/dev`, `/proc`,
  `/sys`, a folder, a FIFO, a link to `/dev/null`) open nothing and write nothing;
- the ARM binary: 32-bit ARM, static, no interpreter, no dynamic section, the recorded sha256,
  no build path inside. On a computer with `qemu-arm`, its `gen` output is compared with the
  host build's.

Limit: the ALSA ioctls are exercised only against the simulated card, which follows the 3.4
interface as written in the header, not the phone's driver.

## Copying it to the phone

Android development shell (USB serial root shell; toybox has `base64` and `md5sum`):

```sh
tools/host-run/serial-push.sh tools/audio-tone/out/audio-tone /data/local/tmp/audio-tone
tools/host-run/serial-cmd.sh -c 'chmod 755 /data/local/tmp/audio-tone'
```

Busybox root shell of the test kernel: paste the file as base64 in pieces of 900 characters into
a writable folder such as `/tmp`, then decode it. Whether this busybox build has the `base64`
applet has not been checked; run `busybox base64 --help` first. On the computer:

```sh
base64 < tools/audio-tone/out/audio-tone | tr -d '\n' | fold -w 900 |
    sed "s|.*|echo -n '&' >> /tmp/audio-tone.b64|" > tools/audio-tone/out/paste.txt
```

Paste the lines of `out/paste.txt` into the shell, then:

```sh
base64 -d /tmp/audio-tone.b64 > /tmp/audio-tone && chmod 755 /tmp/audio-tone && sha256sum /tmp/audio-tone
```

and compare the sum with `out/audio-tone.sha256`.

## Examples

```sh
audio-tone info                              # card, PCM devices, both streams of device 0
audio-tone ctl list > /data/local/tmp/ctl.txt
audio-tone ctl get '#12'
audio-tone ctl set '<routing control from ctl list>' 1
audio-tone play                              # 1 kHz, -30 dBFS, 200 ms on card 0 device 0
audio-tone play -d 1 -f 440 -a -40 -t 500 -r 48000 -n 2
audio-tone gen -f 440 -t 100 | sha256sum
audio-tone record                            # 2 s, mono, 48 kHz from card 0 device 0, levels only
audio-tone record -t 3000 -o /data/local/tmp/mic.wav
audio-tone record -n 2 -r 16000 -t 5000 -o /tmp/mic.wav
```

Typical first failures: `open_failed` with `EBUSY` (Android's audio server holds the device:
stop it first), `not_supported` (the front end does not take that rate or channel count; the
`hw_supported` line shows what it takes), `timeout` with the stream state `RUNNING` and `hw_ptr`
not moving (the DSP or the path behind the front end is not running).

For `record`, run it once in quiet and once while tapping near the microphone or speaking: the
loud blocks should show only in the second run. `verdict=zero` on every channel means that the
front end received digital silence only: look at the codec's input path and at the DSP's mixer
controls. `timeout` with `first_data_ms=-1` means that the DSP delivered nothing at all.
