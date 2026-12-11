<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->
# Kernel (MSM8960, Linux 3.4)

The Linux kernel the loader hands the CPU to. It is not a fork kept in this
repository but a recipe:

- **Base**: `LineageOS/android_kernel_sony_msm8x60`, commit
  `e52cfeafb72d86941552af50afeb21407fb96778` (branch `lineage-18.1`, Linux
  3.4.113), an MSM8960 kernel that already carries the Android back-ports
  LineageOS needs.
- **Series**: `patches/*.patch`, applied in order with `git am`. It adds the
  BlackBerry Classic board (a machine that starts from the state BB10 left the
  hardware in: no boot loader has set up clocks, rails or pins for Linux),
  its drivers, and the three configurations below. The kernel is GPL-2.0, and
  so is each patch.

The handoff enters the kernel the way a boot loader would: the payload jumps
to the zImage with a boot parameter (ATAG) list that `make-atags.py` builds
from a boot configuration (`devices/classic/boot/default.json`, or `development.json` next to it).

## Configurations

| defconfig | What it is for |
|---|---|
| `q20_defconfig` | The minimal configuration. Only what is needed to prove a handoff: the board, the watchdogs, the RAM console and breadcrumbs, and a built-in first-stage `/init` (`initramfs/q20-init.c`) that logs that user space was reached and then restarts into BB10. No USB, storage, display or radio. |
| `q20_android_defconfig` | The kernel Android runs on. The board, what Android 12L needs from the kernel, and every Classic driver of the series: USB gadget, PMIC and TrustZone watchdogs, Wi-Fi, microSD, display, keyboard, touch screen and trackpad, second core, GPU, battery and thermal, vibrator, sensors, Bluetooth UART. No built-in initramfs: the Android ramdisk comes from the boot bundle as `ATAG_INITRD2`. No test aids (below), and the kernel log is for readers with `CAP_SYSLOG` only. The boot configurations in `devices/classic/boot` are written for it, and `bb10/loader/make-boot-bundle.sh` takes it by default. It builds the Adreno 225 microcode into the kernel (see "GPU microcode"). |
| `q20_android_test_defconfig` | For development: `q20_android_defconfig` plus the test aids below. A ramdisk passed by the loader is unpacked over the built-in one. |

The two Android configurations have the same driver options with the same values (apart from the default Wi-Fi file paths below). The test
configuration adds what helps bring hardware up and must not be in a kernel for daily use:

| Option | `q20_android_defconfig` | `q20_android_test_defconfig` |
|---|---|---|
| `CONFIG_INITRAMFS_SOURCE` | empty | the busybox initramfs of `initramfs/test/`: its `/init` reports to the kernel log and, when no Android ramdisk is given, opens a root shell on the USB serial gadget (`q20init.usb`, default `acm`). That `/init` restarts into BB10 20 seconds after it started unless the command line has `q20init.hold=<seconds>` or `q20init.halt` (never restart from there); runs longer than that, such as the audio and modem probes, need one of them. The other switches are listed at the top of `initramfs/test/init` |
| `CONFIG_DEVMEM` | off | `/dev/mem` (`busybox devmem` in that shell) |
| `CONFIG_Q20_INPUT_LOG` | off | the first key, touch and trackpad events in the kernel log (and so in the RAM console), the `debug` words of `q20_touch=` and `q20_tpad=`, and `/proc/q20_input_trace` |
| `CONFIG_Q20_TMPFS_USER_XATTR` | off | `user.*` attributes on tmpfs, for `/data` on tmpfs (`androidboot.q20.data=ram`) |
| `CONFIG_SECURITY_DMESG_RESTRICT` | on | off |
| `CONFIG_Q20_AUDIO_PROBE` (with `CONFIG_SLIMBUS`, `CONFIG_SLIMBUS_MSM_CTRL`, `CONFIG_WCD9310_CODEC`) | off | finding the WCD9310 codec over SLIMbus, see below |
| `CONFIG_Q20_AUDIO_PLAY` (with `CONFIG_SND_SOC`, `CONFIG_SND_SOC_Q20_CLASSIC`) | off | speaker playback through the audio DSP BB10 left running, see below |
| `CONFIG_Q20_IDLE` | off | WFI in the idle loop after a check of the SPMs (`q20_idle=`), see below. Not run on a phone yet |
| `CONFIG_Q20_TORCH` (with `CONFIG_Q20_GSBI8_I2C`) | off | the torch through the MAX77387 on GSBI8 (`q20_torch=`), see below. Patch 0106 (no chip timer, LVS4 off at a panic) is not run on a phone yet |
| `CONFIG_Q20_CAMERA_PROBE` | off | camera power and sensor ID probe on GSBI4 (`q20_cam=`), see below. Not run on a phone yet |
| `CONFIG_Q20_CAMERA_CAPTURE` | off | camera capture: V4L2 nodes and a one-frame test node (`q20_cam=v4l2`), see below. Not run on a phone yet |
| `CONFIG_Q20_CPUFREQ_MUX` | off | Krait clock switch between 1512 MHz (HFPLL), 756 MHz (HFPLL/2) and 384 MHz (PLL8) by the clock multiplexer alone (`q20_cpufreq=`), see below. Not run on a phone yet |
| `CONFIG_Q20_SCREENOFF` | off | slower polls while the screen is blanked (`q20_screenoff=`), see below. Not run on a phone yet |
| `CONFIG_Q20_CHARGE` | off | starts and stops charging the way BB10 does, over its 6-53 C rows (`q20_charge=`), see below. Not run on a phone yet |
| `CONFIG_Q20_STANDBY` | off | panel Display Off and multimedia fabric at rest while blanked (`q20_standby=`), see below. This form not run on a phone yet |
| `CONFIG_Q20_MODEM` | off | the modem's QMUX control channels as `/dev/smdcntl0-9` and packet data over the A2 BAM-DMUX as `rmnet0` and `rmnet1` (`q20_modem=`), see below; `MSM_SMD_PKT` and `MSM_RMNET` off. Run on a phone with the RIL: SIM, registration, mobile data, SMS and calls |
| `CONFIG_BCMDHD_FW_PATH`, `CONFIG_BCMDHD_NVRAM_PATH` | `/mnt/vendor/q20-firmware/…`: the tmpfs Android fills at boot with the checked Wi-Fi files from the card's firmware area | `/vendor/etc/wifi/…`, where the Wi-Fi diagnostics ramdisk (`tools/wifi-diagnostics`) puts them |

### Finding the audio codec (test configuration)

`CONFIG_Q20_AUDIO_PROBE` (`arch/arm/mach-msm/board-q20-audio.c`) is the first step towards
sound: it only finds the WCD9310 codec over SLIMbus and reads its identification. By itself it
registers no sound card, never writes a speaker amplifier pin and does not address the audio
DSP (no shared memory, RPM request or firmware). It is off unless the command line says so:

| `q20_audio=` | What happens |
|---|---|
| `off` (default) | nothing is read or written |
| `state` | read only: the audio clocks, TLMM 59-62, the codec rails and PM GPIO 18 and 34 as found, and the SLIMbus manager's registers while its clock runs; logged as `q20: audio:` lines |
| `probe[,noreset]` | `state`, then: the SLIMbus core clock (left alone when it runs at 24.576 MHz; switched on when it is off, or set up but with its branch off as BB10 leaves it when quiet), the SLIMbus manager (without its BAM, without answering the DSP's satellite protocol), a 20 ms codec reset through PM GPIO 34 (not with `noreset`), and the codec core driver reads the codec's ID and version |

The register values the file relies on and which of them are assumptions are listed at its
top. `tools/audio-probe` has the read-only scripts that go with it, for BB10 and for the
Linux test shell.

### Speaker playback through the audio DSP (test configuration)

`CONFIG_Q20_AUDIO_PLAY` adds two `q20_audio=` values. BB10 loads the audio DSP and leaves it
running through the handoff; nothing here loads, stops or restarts it, and nothing is sent to
the modem.

| `q20_audio=` | What happens |
|---|---|
| `dsp` | `state`, then `arch/arm/mach-msm/qdsp6v2/apr_tal_q20.c` adopts the shared-memory channel `apr_audio_svc` that BB10 left open to the DSP (it writes only that channel's FIFO, the head, tail and flag fields `smd.c` writes for an open channel, and bit 15 of the APCS IPC register; `smd.c` is not set up and SMSM is not written), drops what the DSP had written for QNX, and asks the DSP's core service for its version. Nothing else |
| `play[,noreset]` | `dsp`, then `probe` with the SLIMbus manager answering the DSP's satellite protocol, then the sound card (`sound/soc/msm/q20-classic.c`): PCM device 0 (MultiMedia1) through the DSP to SLIMBUS_0_RX and the codec's `tabla_rx1`; every gain control is set to its lowest value when the card completes |

Only packets for the DSP's CORE, AFE, ASM and ADM services leave the transport; voice services
and the modem are refused. The codec master clock (12.288 MHz) is switched on only while a
stream runs, and only when BB10 left it set up for that rate.

Voice of circuit-switched calls (patches 0125-0128; on the phone a call has audio): the test
configuration builds the voice driver (`CONFIG_SND_SOC_VOICE`), but it acts only with
`q20_audio_voice=on` next to `q20_audio=play` (default off; `make-atags.py` refuses the word
for a kernel without the option and without `q20_audio=play`). With it the transport also lets
through the commands of such a call to the DSP's voice services MVM, CVS and CVP, and nothing
else of them: passive control of the modem's MVM and CVS, the vocproc of CVP, start, standby
and stop, mute, volume index, TTY, wide voice and user interface properties. The two vocproc
commands that name AFE ports go out only with the card's ports 0x4000 (SLIMBUS_0_RX) and 0x4001
(SLIMBUS_0_TX), and `q6voice.c` refuses every other port, VoIP, VoLTE, the external echo
reference and in-call music and recording before anything is sent. `check-image.py --android
--test` reads the list from the image (item 8i). The card then has a fourth PCM device, 3
(`CS-Voice`, hostless): open its playback and capture after setting `SLIM_0_RX_Voice Mixer
CSVoice` and `Voice_Tx Mixer SLIM_0_TX_Voice`; the codec's controls choose the earpiece (`RX1
MIX1 INP1` RX1, `DAC1 Switch`, `EAR PA Gain`, `RX1 Digital Volume`) or the speaker. Nothing is
sent to the modem; the modem's own voice manager in the DSP is joined as a passive client.

The speaker amplifier is not switched by the card. `/sys/kernel/q20_audio/amp` (root only)
switches it: `echo on` for `amp_ms` milliseconds (default 1000, at most 10000), after which it
goes off by itself, `echo off` at once. Its pin is not known yet, so it is a parameter:
`q20_audio_amp=tlmm:<n>[,low]` or `q20_audio_amp=pm:<n>[,low]`, from the amplifier finder of
`tools/audio-probe`. Without it the switch refuses. It also refuses until one stream has run
through the codec since boot (the digital path ran with the amplifier off) and unless the pin
is a GPIO output as BB10 left it; it writes only the pin's output value.

### WFI in the idle loop (test configuration, not run on a phone yet)

Every configuration has `CONFIG_Q20_NO_WFI`: the idle loop spins, so both cores stay busy at the
clock BB10 left. On this SoC a WFI also starts whatever sequence the core's power controller
(the SPM in its SAW2 block) is programmed for, and the L2's SPM may start its own; nothing in
Linux programs them, so they are as BB10 left them. `CONFIG_Q20_IDLE`
(`arch/arm/mach-msm/board-q20-idle.c`, patch 0092) reads them before it lets the loop execute WFI:

| `q20_idle=` | What happens |
|---|---|
| `spin` (default) | nothing is read; the loop spins |
| `survey` | read only, early in the boot (before CPU1 is released and before the GPIO chip is set up): SAW2 of CPU0 (`0x02089000`), CPU1 (`0x02099000`) and the L2 (`0x02012000`), registers +0x04-+0x2C (SPM_CTL at +0x20) and the sequence memory +0x80-+0xFC; TLMM GPIO 104 (the PMIC interrupt line of the reference design) and the ten direct-connect slots; logged as `q20: idle:` lines. The loop keeps spinning |
| `wfi` | `survey`, then WFI through the stock cpuidle path of `pm-8x60.c` (`msm_arch_idle`), but only if the SPM of each possible core is off or starts at the clock-gating sequence `03 0F` and the L2's SPM is off. Otherwise it refuses with the three dumps in the log and the loop keeps spinning |

Nothing is written to a SAW2, the TLMM or the PMIC: only the hlt counter of the idle loop
changes, from 1 to 0 and back (so `hlt` on the command line and the debugfs file `nohlt`, which
both turn WFI on without any check, are left alone). With the option built in, retention and both
power collapse modes are marked unsupported in the sleep-mode table at every boot.

`/proc/q20_idle` (root only; with `survey` or `wfi`) shows WFI entries and time per CPU
(cpuidle state 0), the AP watchdog's pet count and the registers as found at boot and now;
`echo wfi` checks again and switches WFI on, `echo spin` switches it off, `echo gpio [n]` samples a
GPIO (default 104) every 20 ms for 10 s. While WFI is on, each other CPU gets an IPI every 10 s; a
CPU that misses a round is logged and WFI goes off again.

### Torch through the MAX77387 (test configuration)

The Classic's flash and torch LED driver is a Maxim MAX77387 at 0x4A on the I2C bus of GSBI8,
which also carries the NFC controller. BB10 switches its torch over I2C only.
`CONFIG_Q20_TORCH` (`arch/arm/mach-msm/board-q20-torch.c`, patches 0096-0099 and 0106; the bus is
`board-q20-gsbi8.c`) is off unless the command line says so:

| `q20_torch=` | What happens |
|---|---|
| `off` (default) | nothing is read or written |
| `on` | at boot: LVS4 (PMIC 0x066, the chip's supply) read over SSBI; GSBI8 registered as I2C adapter 8 at 400 kHz once TLMM 36/37 are on function 1, its QUP clock holds the 24 MHz BB10 programs, PLL8 runs and GSBI8_CTRL carries I2C (GSBI8_CTRL is never written and PLL8 is not voted for); the chip's registers 0x00-0x0E, 0x10 and 0x11 read and logged. Then the LED class device `torch`. Written at boot only: 0x08 = `C0` when a trigger was left set at the handoff, and 0x0E = `80` when it holds another value (a kernel with patch 0097 leaves `7C`) |

The chip is written through one function that lets through BB10's values only: 0x08 `C0`/`F8`,
0x06 `00`/`B2` (code 25, 101.6 mA, BB10's 100 mA; every brightness above 0 gives this level),
0x07 and 0x0A-0x0C `00`, 0x10 `5F`, 0x11 `01`, 0x09 `C6`, 0x0D `CF`, 0x0E `80` (torch timer
disabled, as BB10). The flash current registers 0x04/0x05 and the flash trigger bits of 0x08 are
never written; no pin, regulator or RPM request is touched. Patches 0097-0099 used the chip's
one-shot timer (0x0E `7C`, 22.5 s) with a re-trigger every 10 s; on the phone the re-trigger never
saw STATUS2 DONE and did not restart the timer, so the chip ended every torch after 22.5 s. Patch
0106 went back to BB10's `80`: nothing in the chip ends a torch, so every way out of Linux switches
it off. STATUS1/2 are read every second while lit; every 10 s the switch-on conditions are checked
again and 0x08/0x06 read back. At a panic, where I2C cannot be used, the panic notifier switches
LVS4 off over SSBI (PMIC 0x066 with bit 7 cleared, the only PMIC write; done only if the torch may
be on and the other CPU has stopped): LVS4 is the chip's VDD, and without it the chip shuts down
and resets every register. Not covered: an emergency restart without a panic and a hang.

Switching on is refused with LVS4 off, the battery at 5 % or less, overheating or at 45 C or more,
the SoC at the warm level, CHIP_ID1 not 0x91, a flash current register not 0, a chip fault, or
without the readings of `q20_batt=on` and `q20_thermal=ro|on`. The torch goes off after `limit_s`
seconds (`/sys/class/leds/torch/limit_s`, 1-300, default 300; a lower value acts at once), on
suspend, reboot, halt and power off, and on a fault or a failed check while lit; an off that does
not read back is written again every second, then every 10 s. `/proc/q20_torch` (root only) shows
the state, the bus and chip registers and the counters; `echo read` reads the registers again.

### Camera power and sensor ID probe (test configuration, not run on a phone yet)

`CONFIG_Q20_CAMERA_PROBE` (`arch/arm/mach-msm/board-q20-camera.c`, patches 0100-0101) is the first
step towards the cameras: it powers one camera the way BB10 does, reads the sensor's identification
over I2C and powers it down again. It sets up no CSI receiver, VFE or V4L2 device.

| `q20_cam=` | What happens |
|---|---|
| `off` (default) | nothing is read or written |
| `on` | at boot, nothing powered: GSBI4 registered as I2C adapter 4 at 100 kHz once TLMM 20/21 are on function 1, its QUP clock holds BB10's 24 MHz, PLL8 runs and GSBI4_CTRL carries I2C (never written; no PLL8 vote); the camera pins (TLMM 1, 4, 5, 20, 21, 22, 25), CAMCLK0/1, the RPM request and acknowledge words of L12/L16 and their PMIC enable bits read and logged; `/proc/q20_cam` (root only) |

Power is applied only by `echo probe rear > /proc/q20_cam` or `echo probe front > /proc/q20_cam`.
The power tables follow BB10's camera platform and sensor libraries:

| Camera | Power-up | ID read | Power-down |
|---|---|---|---|
| rear (S5K3H7 or OV8835 at 0x10, TI DRV201 lens driver at 0x0E) | TLMM 1 and 25 low; TLMM 22 (CAM_1V8_EN) high; RPM L16 (2.825 V) and L12 (1.25 V); CAMCLK1 at 16 MHz on TLMM 4 function 2; TLMM 25 high; 5 ms | S5K3H7: 16-bit register 0x0000 = 0x3087 (or 0x0032); OV8835, 350 us later: 0x300A/0x300B = 0x88/0x30; then the DRV201's STATUS (0x05; it has no ID register), logged only | 50 us; TLMM 25 low; L12, L16 off; CAMCLK1 off; TLMM 22 low; the reset pins back as found |
| front (A2030 = Aptina MT9D015 at 0x36) | TLMM 25 and 1 low, 1 ms; TLMM 22 high; RPM L16; CAMCLK0 at 16 MHz on TLMM 5 function 1; TLMM 1 high 1 ms, low 2 ms, high 5 ms | 16-bit register 0x3000 = 0x1501 | TLMM 1 low, 5 ms; L16 off; CAMCLK0 off; TLMM 22 low; the reset pins back as found |

The one deliberate difference from BB10 is the 5 ms after the rear reset release for both rear
sensors (BB10 waits only for the OV8835). The RPM words are BB10's: L16_0/1 `0x00AB1B28`
`0x0010012C` and L12_0/1 `0x009312D0` `0` while a camera runs, `0x00800000` `0x00100000` and
`0x00800000` `0` closed. One regulator per request, polled for the answer as `q20_mmfab=` does,
and then the PMIC enable bit is read until it follows (at most 20 ms). CAMCLK MD/NS must already
hold BB10's 16 MHz values (`0x1F9`, `0xFA00C002`); only the M/N, root and branch bits of CC are
written. The I2C side is one function that sends a register pointer from a fixed table and reads;
no sensor or DRV201 register is written.

A probe is refused unless everything is found as BB10 leaves it with the cameras closed (TLMM 22 an
output at 0, the reset and MCLK pins inputs, CAMCLK0/1 off, PLL8 running, the closed RPM words, the
PMIC enable bits of L12/L16 clear, no RPM answer waiting). It is also refused less than 1 s after
the last probe, during reboot or suspend, and until the next boot after an RPM request got no
answer or another request's answer (a rail may then stay on until that boot) or after a switch-on
was rejected. No step and no read
starts later than 2 s after the first power step, an hrtimer at 3 s and the panic notifier switch the
reset pins, the MCLK and TLMM 22 off, and the first failed step ends the power-up. TLMM 2, 3 and 91
are never accessed. `cat /proc/q20_cam` shows the state as found at boot and at the last read, the
last probe with every step and its time, the tables and the counters; `echo read` reads the state
again (no write). The tables `q20_cam_up_rear`, `q20_cam_up_front`, `q20_cam_down_rear` and
`q20_cam_down_front` at the top of the file are where order and delays change; `check-image.py`
checks the pin, RPM and I2C tables (item 8c).

### Camera capture (test configuration, not run on a phone yet)

`CONFIG_Q20_CAMERA_CAPTURE` (`arch/arm/mach-msm/board-q20-camera-capture.c`, patches 0111-0113)
takes raw 10-bit Bayer frames from the rear camera (S5K3H7 or OV8835, picked by the ID read at
power-up) and the front A2030 through CSIPHY, CSID, ISPIF RDI0 and a VFE32 write master into
memory. It brings in the V4L2 core and videobuf2 and nothing else of `drivers/media`.

| `q20_cam=` | What happens |
|---|---|
| `on` | the probe above alone |
| `v4l2` | the probe, and at boot two V4L2 capture nodes (cards `q20-rear`, `q20-front`) and `/proc/q20_cam_cap`, `/proc/q20_cam_frame` (root); nothing powered. Clocks from PLL8 only: CSI and CSIPHY timer 85.33 MHz, VFE 153.6 MHz (rear) / 76.8 MHz (front) |
| `v4l2,pll2` | the same with BB10's clock rates (CSI 177.78 MHz, rear VFE 228.57 MHz; the development line's choice). PLL2 is started for a stream while a camera is held, only when found off and with the L/M/N/CONFIG found at boot (BB10's: 29/17/27), MODE alone written; stopped with the stream, on an error, at reboot and at a panic. It starts in the order the 8960 tree uses for it (`sr_pll_clk_enable()`, patch 0122): out of reset, 10 us, bypass off, 60 us; its output goes on only once its lock bit (STATUS b0 on the phone; b16 is accepted too) holds for 50 us, at most 5 ms later; otherwise it goes back off and the stream runs on PLL8. `echo var pll2legacy 1` gives the earlier order (bypass off first) for a comparison; the `PLL2 started` line names the order used, how often the lock bit came, and TEST_CTL (read only) |

Power comes from patch 0100's tables through `q20_cam_hold()`; this file writes nothing in the
TLMM, the RPM or the PMIC. Sensor writes go through `q20_cap_i2c_write()` alone, which accepts the
registers and values of BB10's tables of the fitted sensor (init, modes, stream on/off, colour bars)
and, at runtime, only the exposure, gain and lens registers BB10 writes at runtime, inside BB10's
ranges (`q20_cap_rt`, checked by `check-image.py` item 8c2). The SoC side: the camera clocks (found
off as BB10 leaves them, written back as found afterwards), the VFE footswitch as
`footswitch-8x60.c` does it, CSIPHY and CSID with BB10's register values, ISPIF and the VFE as the
vendor VFE32 code sets up an RDI0 dump, and SCTLR.M of the VFE SMMU's context banks when found on.
The five ISPIF clocks run as `msm_ispif.c` enables them for 8960, and for the front camera CSI0 runs
beside CSI1 while the pix/rdi muxes point at CSID1 (both inputs of these muxes must run when they
switch; BB10 does the same). Before the VFE, its SMMU, a CSID, a CSIPHY or the ISPIF is touched (also
from the interrupt handler, the stop path and the panic notifier), the halt and reset bits of the
clock controller must show it clocked and out of reset; otherwise it is left alone. The VFE interrupt
is pinned to CPU0, and every hardware step of a start or stop is logged unthrottled as
`q20: cap: step N cpuM: ...` (the RAM console names the last step before a hang).
`echo var <name> 0|1` selects variants of the VFE and ISPIF set-up and of the PLL2 start order, for
the next start (`cat /proc/q20_cam_cap` lists them); with `var dump 1` (the default) `grab` and `rx`
add the VFE, ISPIF, CSID and SMMU registers, read 300 ms after the start, to the report. The
default path is BB10's viewfinder path (ISPIF PIX0 into the CAMIF, raw output), for V4L2 and the
test node: its frames are QCOM-packed, 6 pixels per 64-bit word, lines padded to 16 bytes (V4L2
fourccs `QB10`, `QG10`, `Qg10`, `QR10`; `raw2png.py --packing qcom10`). `echo path rdi0|rdi1` gives
MIPI RAW10 instead; no RDI path has delivered a frame on the phone yet.
The multimedia fabric needs `q20_mmfab=`. When the first start of a power-up gets no VFE interrupt
and RPM status word 27 shows the VFE port halted, board-q20-camera.c sends one RPM request (ids
88/89: `0x00000000 0x00000080`) to un-halt it, checks the answer as for the rails, and halts the port
again (`0x00000080 0x00000080`) at the power-down; BB10's camera finder read that word 0 in every
phase, so normally nothing is sent.

Buffers come from the default CMA area (`cma=`; 16 MiB unless the command line asks for more),
cached, at most 40 MiB together. Patch 0114 (in both configurations) removes the extra unlock of
`cma_mutex` after the allocation loop of `dma_alloc_from_contiguous()`, which let two CMA
allocations run at once; it changes the release kernel. A stall watchdog (no frame for 1 s, or 8 bus overflows in a row),
an interrupt limit, close, suspend, reboot and the panic notifier stop the receiver and power down.
The HAL contract is in the notes (`camera-v4l2-interface.md`); the test node:

    echo clocks > /proc/q20_cam_cap; cat /proc/q20_cam_cap         read only
    echo smmu > /proc/q20_cam_cap                                  VFE SMMU state (two clocks on and off)
    echo init front > /proc/q20_cam_cap                            power, tables, read back, power down
    echo grab front bars > /proc/q20_cam_cap                       one colour-bar frame
    echo grab rear [bars] [full] > /proc/q20_cam_cap               1640x926, or 3280x2464 with full
    echo stream front 5 > /proc/q20_cam_cap                        5 s into one buffer, frame rate
    echo order rear GRBG > /proc/q20_cam_cap                       Bayer order the node reports
    echo csid df8|df10|bb10|auto > /proc/q20_cam_cap               CSID CID 0 decode (auto: 8-bit RDI, 10-bit pix)
    echo pll2 > /proc/q20_cam_cap                                  PLL2 started and stopped (lock check)
    echo fe front [pll8] > /proc/q20_cam_cap                       front end on and off, no receiver
    echo rx front [bars] [pll8] > /proc/q20_cam_cap                1 s of receiver, no write master
    echo rdi 734|6fc|auto > /proc/q20_cam_cap                      VFE register for RDI0's configuration
    echo grab front bars pll8 > /proc/q20_cam_cap                  pll8: this command on PLL8 alone
    echo var ispifctrl 0|1 > /proc/q20_cam_cap                     a variant of the VFE/ISPIF set-up (cat lists them)
    echo dump > /proc/q20_cam_cap                                  register dump of a running stream (read only)
    echo path rdi0|rdi1|pix > /proc/q20_cam_cap                    ISPIF interface and VFE input (pix: the default)
    echo ispif > /proc/q20_cam_cap                                 ISPIF 0x000-0x2FF of a running stream (read only)
    echo wmdump > /proc/q20_cam_cap                                write master 0 and CAMIF registers (read only)

The last frame is read from `/proc/q20_cam_frame`; `tools/camera-probe/pull-frame.sh` copies it to
the host and `tools/camera-probe/raw2png.py` makes a PNG.

### Krait clock switch (test configuration, not run on a phone yet)

`CONFIG_Q20_CPUFREQ_MUX` (`arch/arm/mach-msm/board-q20-cpufreq.c`, patch 0102) moves both cores
between the clock BB10 left (1512 MHz on each core's HFPLL) and PLL8 (384 MHz), or HFPLL/2
(756 MHz), with each core's clock multiplexer alone. No cpufreq driver is registered.

| `q20_cpufreq=` | What happens |
|---|---|
| `off` (default) | nothing is read or written |
| `on` | at boot: each core's L2CPMR, AUX_CLK_SEL, HFPLL and SAW2 VCTL read and logged; `/proc/q20_cpufreq` (root only). The cores stay at 1512 MHz |

`echo 384`, `echo 756` or `echo 1512 > /proc/q20_cpufreq` switches every online core, each from
itself (`smp_call_function_single`), with the writes of `acpuclock-krait.c`'s
`set_sec_clk_src()` and `set_pri_clk_src()` to its L2CPMR (L2 indirect `0x4501`, `0x5501`): once
per core the secondary mux to AUX (`AUX_CLK_SEL` is already 3, PLL8) with SECCLKAGD around it,
then the primary mux (0 PLL8, 1 HFPLL, 2 HFPLL/2); 1512 and 756 MHz pass through 384 MHz. Every
write is read back; a field that differs puts the core back on the HFPLL and no switch is made
until the next boot. Before every switch, read only: AUX_CLK_SEL 3 and HFPLL MODE 7, L `0x38` on
both cores, SAW2 VCTL `0xa4` (1150 mV) or more, and PLL8 running before a move onto it. No
voltage, HFPLL, L2, RPM, SPM or PLL vote is written: in this phone's fast PVS column 384 MHz needs
850 mV and 756 MHz 975 mV, so the core runs above its table voltage, and BB10 itself parks a core
on PLL8 at its present voltage on every clock change. `udelay`, `sched_clock` and the clock
events run from the TMR block (DGT, GPT), not from the CPU clock, so the watchdog pets and the
idle loop keep their times. `cat` shows each core's mux state and clock, the checks, the switch
counts, the time at each clock and the last switches; a reboot puts the cores back on 1512 MHz.
`echo cpu > /proc/q20_clk` measures the real core clocks independently.

### Slower polls while the screen is blanked (test configuration, not run on a phone yet)

`CONFIG_Q20_SCREENOFF` (`arch/arm/mach-msm/board-q20-screenoff.c`, patch 0103) lengthens the
board drivers' polls while the panel backlight is at 0, the screen-off signal the kernel already
gets (Android's lights HAL writes `lcd-backlight`; q20fb has no `fb_blank`, and none is added: no
panel command, no rail).

| `q20_screenoff=` | What happens |
|---|---|
| `off` (default) | every poll as before |
| `on` | while blanked: keypad work every 40 ms (20 ms) with the key matrix every 200 ms and the power, volume and mute keys every 40 ms (as before; the power key reaches Linux only through this poll), no PMIC block rotation; no display refresh frame, the timer looking every 2 s (1 s); holster switch 500 ms (200 ms); USB watch and TSENS 10 s (2 s); fuel gauge 60 s (10 s). Normal again when the backlight leaves 0, and for 5 s after a key or side key event. `/proc/q20_screenoff` (root only) |

The AP, PMIC and TrustZone watchdog pets are not changed, and nothing in the file touches hardware.
The drivers call the hooks of `mach/q20_screenoff.h` on the lines that held the intervals; without
the option the hooks are macros that give back the old expressions and the header declares
nothing, so those drivers compile to the same code and the release kernel stays byte for byte the
same. `cat /proc/q20_screenoff` shows the state, the intervals, the blank/unblank cycles and the
polls counted per hook with the screen on and blanked; `echo blank` and `echo unblank` test it
without Android.

### Charging the way BB10 does (test configuration, not run on a phone yet)

BB10 hands over after its own software end of charge, with CHG_EN (PMIC 0x216 bit 7) 0 and
VBATDET (0x213) at 4280 mV, and restarts a charge only from software; Linux has no PM8922
charger driver, so after a replug the phone does not charge. `CONFIG_Q20_CHARGE` (patch 0107, a
block at the end of `board-q20-batt.c`; patch 0110 the 425 mA rows) adds a supervisor that runs
after every battery poll.

| `q20_charge=` | What happens |
|---|---|
| `off` (default) | nothing |
| `on` | needs `q20_batt=on,rt,adc` and `q20_chg=leave`. Start: IBAT_MAX of BB10's row, VBATDET `0x37` (4340 mV), then CHG_EN 1, when USB is present, the cell is below the row's VDD_MAX - 60 mV (4290 mV; 3940 mV at 42-53 C) or VBATDET_LOW on two polls, the battery is in one of BB10's rows (6-18 C 425 mA, 18-42 C 1075 mA, 42-53 C 425 mA) and its ID is the Classic's. Stop: CHG_EN 0, VBATDET `0x34` (4280 mV), then IBAT_MAX back to the value found at the handoff, at the stock software end of charge (10 mA < AvgCurrent < 125 mA at VDD_MAX - 50 mV or more, twice), CHGDONE, 4000 mV in the 42-53 C row, USB removed, outside 6-53 C, SoC hot, after 480 min (until USB is removed) |

These are the only writes (`q20k_wr()` refuses the rest): IBAT_MAX takes code 4 (425 mA) or 17
(1075 mA, BB10's 18-42 C value and what it leaves at the handoff; required at boot). VDD_MAX is
not written, so BB10's 4000 mV in the 42-53 C row is kept in software. The other limits BB10 left
(VDD_MAX 4350 mV, the SAFE limits, input 500 mA, timers) must read the same at every poll, and
IBAT_MAX what this file last wrote. Any error (a failed or refused read or write, a register that
does not read back, a limit register changing, CHG_EN changed by someone else, CHGFAIL, the cell
above 4360 mV, gauge or temperature lost, a bad ID, or no FASTCHG/TRKLCHG and no current 120 s
after CHG_EN) switches charging off until reboot (IBAT_MAX back to the handoff value); so does
`echo stop > /proc/q20_charge`. Reboot, halt and power off switch it off first. While charging or with USB present the gauge poll keeps 10 s with the screen blanked.
`/proc/q20_charge` (root only) shows the state, the reasons, the limits as found and the counters.

### Standby while blanked (test configuration, this form not run on a phone yet)

`CONFIG_Q20_STANDBY` (patch 0108: `board-q20-standby.c`, and parts at the ends of
`board-q20-display.c` and `board-q20-clkmeas.c`; patch 0115: the camera) acts on the blank signal
of `q20_screenoff=on`, one switch per part:

| `q20_standby=` | What happens while the backlight is at 0 |
|---|---|
| `off` (default) | nothing |
| `panel` | Display Off (28h); back with one frame and Display On (29h), the reinit chain's order, through the display's DSI command path under its lock. No Sleep In or Out, no LM3585, rail, DSI PLL or lane change |
| `mmfab` | the multimedia fabric request of `q20_mmfab=` (patch 0041) to 0 kHz while the GPU sleeps and no camera is held; back to the last value before the GPU wakes, before a camera powers up, and on the unblank |
| `on` | both; `panel,mmfab` works too |

The first phone test of patch 0108 had Sleep In/Out in the panel part, a third part `gpu` (the
GFX3D core clock branch off while kgsl had the clock disabled) and a fabric that rested whatever the
GPU was doing. The panel showed full-screen noise at every wake, and after about eight quick
blank/unblank cycles the GPU hung (kgsl fault tolerance, "Device start failed", a BUG). Sleep In/Out
and the `gpu` part are gone; `make-atags.py` refuses `q20_standby=` with `gpu`, which the kernel
would ignore whole. kgsl has no msm_bus table on this board, so `q20_mmfab=` is the GPU's only vote
for the fabric, and Android draws before the backlight comes back: the GPU core clock's prepare and
unprepare ops (`Q20_SB_GPU_CORE_OPS` on the `.get_rate` line of `board-q20-gpu.c`) tell standby
when kgsl wakes the GPU from sleep or slumber and when it goes there. A GPU wake while the fabric
rests brings it back before `clk_prepare()` returns; the fabric rests a second after the GPU sleeps
(or a held camera is released) if still blanked.

The work runs on its own high-priority workqueue, the last request wins, and every part is timed;
`q20: standby: awake in N us` gives the unblank's cost before the first picture. A part that fails
is undone where it can be and switched off until reboot. `/proc/q20_standby` (root only): state,
times, counters, the GPU and camera state; `echo blank|unblank` acts like the screen-off signal,
`echo panel=off` (or `mmfab=off`) wakes that part and switches it off, `echo panel=on` (or
`mmfab=on`) switches it on without another boot. In the files the release builds, the parts sit
inside `#ifdef CONFIG_Q20_STANDBY` at the end; `board-q20-gpu.c` has an include in place of a blank
line and an empty macro on its `.get_rate` line, so the release kernel stays byte for byte the same.

### Modem control channels and packet data (test configuration)

BB10 leaves the modem running with its QMUX control channels and its A2 BAM-DMUX open; the modem
keeps BB10's packet data call on DMUX channel 0 (`DATA5_CNTL`). `CONFIG_Q20_MODEM` (patches
0116-0118) adopts both the way BB10 runs them, without `smd.c`, `smd_pkt.c`, `bam_dmux.c`, SMSM
writes or PIL:

| `q20_modem=` | What happens |
|---|---|
| `off` (default) | nothing |
| `cntl` | `board-q20-modem.c`: `/dev/smdcntl0-9` = `DATA5_CNTL`-`DATA9_CNTL`, `DATA12_CNTL`-`DATA16_CNTL` and `/proc/q20_modem` (root, read only). The first open of a device adopts its channel as 0074 adopts the DSP's: the fields `smd.c` writes for an open channel, our FIFO half, APCS IPC bit 3; `INT_A9_M2A_0`. Stale packets the modem queued for BB10 are dropped. Every write must be one QMUX message with a QMI request of the allow-list (CTL; WDS start/stop network and reads; WDA data format; DMS, NAS, UIM queries); voice, SMS, operating mode, SIM PIN and profile writes are refused, except what `q20_modem_allow=` adds (below) |
| `data` | `cntl`, and `board-q20-bamdmux.c`: `rmnet0` on DMUX channel 0 and `rmnet1` on DMUX channel 1 (patch 0131). At the first `up` of either, after read-only checks (modem SMSM `0x2` set and `0x40` clear, applications `0x2` set, the BAM revision and pipes 4/5 as BB10 sets them up), QNX's pipes 4 and 5 are switched off and set up again with Linux's own FIFOs and 32 receive buffers, and the BAM interrupt (SPI 209) is taken. No SMSM write, no global BAM reset, no other pipe; every BAM write goes through `q20_bd_w()` and its register list. `up` sends no OPEN (the modem holds channel 0 open from BB10); OPEN (command 4) goes only in reply to the modem's own OPEN, as BB10 does; `down` only stops the queue (BB10 never sends CLOSE). `rmnet0` starts in Ethernet mode; `RMNET_IOCTL_SET_LLP_IP` and `RMNET_IOCTL_SET_QOS_ENABLE` (msm_rmnet_bam.c semantics) give raw IP with the 6-byte QoS header on uplink; uplink frames are padded to a multiple of 4 bytes with `pad_len` set, as `msm_bam_dmux_write()` frames them |
| `dataearly` | `data`, with the BAM taken over at arch_initcall, so the A2 stops writing into the buffers QNX had posted (now Linux memory) a few seconds after the handoff instead of at the first `up`, and the takeover is minutes apart from the first uplink frame |

Patch 0119 reserves, at boot and read only, the downlink buffers QNX left posted on pipe 5 and its
descriptor FIFO (`q20_a2_map_io()` in `q20_map_io()`, before the page allocator runs); the takeover
is refused unless that succeeded. Patch 0120 cuts the QMI allow-list to what qmi-query and the RIL
send, restricts the TLVs of the requests that change state, ties client IDs to the open file that
obtained them (the kernel releases leftovers at the last close), reads every ring index once, keeps
`/dev/mem` out of shared memory, the APCS IPC page and the A2 BAM while `q20_modem` is not `off`,
and makes the rmnet SET ioctls need CAP_NET_ADMIN. Patch 0121 reads a packet from the modem that is
longer than the FIFO half in pieces, as `smd.c` does (the modem answered the RIL with a 1030-byte
QMUX message on a channel with 1024-byte halves): the part in the FIFO is read, the tail moved and
the modem interrupted so that it writes the rest. A packet of up to 2048 bytes is queued for the
reader once complete; one of up to 65535 bytes is read and dropped (the `long` column of
`/proc/q20_modem`).

Patch 0123 follows the first data attempt on the phone: the modem went into reset
(its SMSM word gained `0x40`) within 181 ms of the first `up`, after the pipe set-up, an OPEN and
the first uplink frame had all gone out within about 1 ms. It stops sending OPEN on `up`, pads
uplink frames as `bam_dmux.c` does (they were not padded), and adds read-only diagnostics:

- the modem's own failure records in SMEM (item 421 SSR reason, 6 DIAG error message, 408 error
  crash log), read at boot as a baseline and 100 ms and 2 s after a stop. They are read by walking
  the SMEM table of contents, not through `smem_get_entry()`: once `msm_smd_init()` (a
  `module_init`) has run, that takes SFPB hardware mutex 3 and spins with interrupts off, and a
  stopped modem may hold it. Nothing in SMEM is written;
- an event ring of the last 128 events (takeover steps, `up`/`down`, OPEN, uplink frames with their
  length, IP version and protocol, interrupts, downlink frames, SMSM changes, the stop) with the
  printk clock, in `/proc/q20_modem` (`a2 ev` lines) and in the log 100 ms after a stop;
- a 1 ms sampler of the modem's SMSM word for 10 s after the takeover and after each `up`, which
  stops the data path at once when `0x2` drops or `0x40` comes;
- a stop message that says which of the two it was and gives both SMSM words.

Patch 0124 adds the RIL's SMS and call control messages to the allow-list, each with the TLVs it
may and must carry, behind the boot word `q20_modem_allow=` (`wms`, `voice`, comma-separated;
default `off`). Patch 0129 adds three NAS reads for qmi-query: get system selection preference
(0x0034), get system information (0x004D) and get signal information (0x004F); they change
nothing. Patch 0130 adds the word `mode`, for radio tests: NAS set system selection preference
with the mode preference (GSM, UMTS and LTE bits only) and the change duration 0x00 (until the
next power cycle) and nothing else, and DMS set operating mode to low power or online only. The
modem keeps neither after its next start and writes neither to its settings; a permanent
preference, band, roaming, network selection, offline, reset and shutdown stay refused.
`/proc/q20_modem` prints the words in effect.

Patch 0131 adds `rmnet1` on DMUX channel 1, the data channel of `DATA6_CNTL` (`/dev/smdcntl1`):
`msm_rmnet_bam.c` gives `rmnetN` DMUX channel N, and `smd_pkt.c` and `msm_rmnet.c` pair it with
the control channel of the same index, so a packet data call a WDS client starts on
`DATA6_CNTL` (an IMS call, for example) is carried on channel 1. `rmnet1` works as `rmnet0` does,
with its own mode, QoS header, carrier, OPEN state and counters (a `dmux: rmnet1` line in
`/proc/q20_modem`): no OPEN on `up`, OPEN (command 4) only in reply to the modem's OPEN for
channel 1, never CLOSE; the channel counts as open until the modem closes it. Both interfaces
share pipes 4 and 5 and the uplink buffers; the BAM registers written stay the same. Channel 0
works as before. Patch 0132 adds the word `ims`: UIM authenticate (0x0034) with the SIM
application TLV (the USIM, or an application on slot 1 named by its AID such as the ISIM) and
the authentication data TLV only, the 3G security (USIM AKA) or IMS AKA context only, and the
RAND/AUTN challenge of TS 31.102. No PIN, no file write, no GBA, no GSM algorithm run. Patch 0133
refuses any request in which a TLV type comes twice, for every service and message (CTL too),
before the allow-lists are looked at: the value checks read the first copy, and a second copy
(a permanent change duration after an allowed one, say) could otherwise reach the modem.
qmi-query and the RIL never repeat a TLV. Patch 0134 adds to the word `ims` a non-persistent
IMS profile, made as stock BB10 makes the profile of its IMS PDN so that the network gives the
P-CSCF by PCO: WDS create profile (0x0027) with exactly the profile type 3GPP (TLV 0x01 = 0) and
persistent = 0 (TLV 0x8F), both required; the index of a successful answer then belongs to the
open file that sent the request (read from the answers, as client IDs are). WDS modify profile
(0x0028) and delete profile (0x0029) pass only for an index the file owns: modify with the PDP
type (0x11), the APN name (0x14), the P-CSCF address request via PCO (0x1F) and the IM CN flag
(0x22) only, no authentication, user name, password, QoS or TFT; delete with TLV 0x01 only. A
file owns at most four. At the close the indexes are forgotten and nothing is sent (the modem
drops non-persistent profiles at its next start). The modem's persistent profiles, the internet
APN's among them, can never be named. `/proc/q20_modem` counts the profiles owned, made and
deleted per channel.

Fail-safe: a channel that leaves the OPENED state or loses its framing (a packet header with a
length of 0 or above 65535) is stopped until the next boot; the BAM is never touched once the
modem's SMSM word loses `0x2` or gains `0x40`; a BAM or pipe error switches pipes 4 and 5 off
and stops the data path. At a panic only the interrupts are disabled; at a restart pipes 4 and 5
are switched off. The file headers of `board-q20-modem.c` and `board-q20-bamdmux.c` give the
device semantics, the QMI allow-list and every register written.

### CPU clock survey (`/proc/q20_clk`, read only)

No CPU frequency driver runs: both Kraits and the L2 stay at the clock BB10 left. The file of
`board-q20-clkmeas.c` (`CONFIG_Q20_CLK_MEASURE`, both Android configurations; present with
`q20_clkmeas=on` or `q20_mmfab=`) has a read-only survey of it: `echo cpu > /proc/q20_clk` reads the
HFPLL mode, L, M, N and status of both cores and the L2, the L2CPMR multiplexer words (primary and
secondary source), the AUX source selects, SAW2 ID, status and VCTL of both cores (the core
voltages), the PTE fuse word (speed bin and PVS) and `loops_per_jiffy`, and measures krait0,
krait1 and l2 with the clock counter; with `q20_rail_pmic=on` it also reads the PM8922 S3, S5, S6,
S8, L23 and L24 registers over SSBI. `cat /proc/q20_clk` shows the results after the clock table.
The measurement writes only the debug multiplexer and counter registers (CLK_TEST, PDM_CLK_NS,
RINGOSC_NS, RINGOSC_TCXO_CTL, GCC_APCS_CLK_DIAG), each saved first and put back; no PLL, mux,
SAW2, PMIC or RPM write.

A defconfig of the base tree (for example `blue_mint_defconfig`) builds the
unpatched base commit, which is useful for checking the toolchain.

## Build

Linux 3.4 needs GCC 4.9, and a kernel tree needs a case-sensitive file
system. Docker provides both: the image `bb2droid-kernel-build` (Ubuntu 16.04
with `gcc-4.9-arm-linux-gnueabi`, from `Dockerfile`; `BB2DROID_KERNEL_IMAGE`
names another) and a named volume (`bb2droid-kernel-src` unless
`BB2DROID_KERNEL_VOLUME` says otherwise) that holds the source and the
build directories. `build.sh` creates either when missing. The first run
needs the network (the base commit, and the busybox package for the test
configuration).

    kernel/msm8960/build.sh q20_defconfig
    kernel/msm8960/build.sh q20_android_defconfig
    kernel/msm8960/build.sh q20_android_test_defconfig

`build.sh <defconfig> [make targets]`:

1. fetches the base commit into `/src/kernel` of the volume (shallow);
2. applies `patches/*.patch` when the defconfig name starts with `q20`
   (`PATCHES=0|1` forces it), and remembers the tree state so that an
   unchanged tree is not checked out again;
3. prepares what the configurations refer to by in-container path: the
   first-stage `/init` in `/src/q20-initramfs`, the test initramfs in
   `/src/q20-initramfs-test`, the GPU microcode in `/src/q20-gpu-fw`;
4. builds in `/src/build/<OUT_NAME>` and copies `zImage`, `Image`, `vmlinux`,
   `System.map`, `kernel.config`, `build-info.txt` and `build.log` to
   `out/<OUT_NAME>/` (not committed).

Environment: `JOBS`, `LOG`, `CLEAN=1`, `PATCHES`, `CONFIG_FRAGMENT`,
`OUT_NAME`, `KERNEL_REPO`, `KERNEL_COMMIT`, `BB2DROID_KERNEL_VOLUME`,
`BB2DROID_KERNEL_IMAGE`, `GPU_FW_DIR`; the head of `build.sh` explains each.

### Reproducible output

The same base commit, series, configuration and inputs give the same
`zImage`, byte for byte:

- the builder identity in the kernel banner is fixed by the build script
  (`KBUILD_BUILD_USER=bb2droid`, `KBUILD_BUILD_HOST=build`), and so is the
  build number (`KBUILD_BUILD_VERSION=1`);
- the build time (`KBUILD_BUILD_TIMESTAMP`) is the commit time of the base
  commit, not the time of the build or of `git am`;
- files that go into a built-in initramfs or are built in as firmware get
  that same time as their modification time;
- the compiler is the distribution's GCC 4.9.3 package, the busybox of the
  test initramfs is a distribution package pinned by sha256
  (`initramfs/test/busybox.source`), and the microcode is pinned by sha256
  (`gpu-fw.sha256`).

`build-info.txt` records the base commit, a hash of the applied series, the
sha256 of the `zImage`, and the symbol addresses the loader side uses.

## Inputs

| Input | Where it comes from |
|---|---|
| Base kernel | fetched by `build.sh` from `KERNEL_REPO` at `KERNEL_COMMIT` |
| Patch series | `patches/` |
| Toolchain | the Docker image built from `Dockerfile` |
| busybox (test configuration only) | downloaded by the build, checked against `initramfs/test/busybox.source` |
| Adreno 225 microcode (both Android configurations) | supplied by you in `local/gpu-firmware`, see below |

### GPU microcode

The GPU's driver (kgsl) loads two microcode files into the Adreno 225 at the
first open of `/dev/kgsl-3d0`, with `request_firmware()`, under the names the
chip id selects. The Classic is an MSM8960 v3: its GPU reads patch level 5,
and the board code gives kgsl chip id 2.2.0.6 instead
(`board_q20_gpu.chipid`), for which kgsl asks for `a225_pm4.fw` and
`a225_pfp.fw`.

Both Android configurations build these two files into the kernel
(`CONFIG_EXTRA_FIRMWARE`). They are not part of this repository. Put them in
`local/gpu-firmware` at the repository root (or point `GPU_FW_DIR` at another
folder) and check them:

    kernel/msm8960/check-gpu-fw.sh

The script only compares the files with `gpu-fw.sha256`; it copies and
downloads nothing. A build of that configuration stops with an error that
names the folder when the folder is missing, when a file is missing, or when
a hash differs. `q20_defconfig` does not use the folder.

| File | Where to get it |
|---|---|
| `a225_pm4.fw` | The linux-firmware repository, `qcom/a225_pm4.fw`. That file has the sha256 listed in `gpu-fw.sha256`. Redistributable under linux-firmware's Qualcomm licence; this repository carries the texts as `LICENSES/LICENSE.qcom` and `LICENSES/NOTICE.qcom`. |
| `a225_pfp.fw` | The linux-firmware repository, `qcom/a225_pfp.fw`. Same remarks. |

A third file, `a225p5_pm4.fw`, is the PM4 microcode for chips of patch level 5
(MSM8960 v2). No licence that allows passing it on is known, so no kernel of
this series builds it in, and `check-image.py` and `check-android-config.py`
fail a kernel that has it. Nothing distributes it: when the chip id says patch
level 5 (`board_q20_gpu.chipid=0x02020005` on the command line, a test aid;
`0` makes kgsl read the chip's own value, which is patch level 5 on the
Classic), kgsl asks the file system for it. Under Android, ueventd serves it
from `/mnt/vendor/q20-firmware` (`firmware_directories` in the device tree's
`ueventd.classic.rc`), where `q20-boot.sh firmware-import` puts the phone's own
BB10 copy (`/usr/lib/graphics/msm8960/pm4_microcode_a225_v2.fw`, the same
bytes) after the installer has copied it into the card's firmware area and
Android has checked it against `/vendor/etc/q20-firmware.txt`.

A microcode file that cannot be had fails that open of `/dev/kgsl-3d0` with
the loader's error, not the kernel (patch 0070; upstream kgsl calls `BUG()`,
a panic under Android). The kernel log then shows
`Reading pm4 microcode failed <name>` and `no GPU microcode: the open fails`;
a successful read shows one `microcode: pm4 ... pfp ...` line with the names,
sizes and versions.

For a build check on a machine without the files, the configuration fragment
`no-gpu-firmware.config` empties `CONFIG_EXTRA_FIRMWARE`:

    CONFIG_FRAGMENT=no-gpu-firmware.config OUT_NAME=q20_android_defconfig-no-gpu-firmware \
        kernel/msm8960/build.sh q20_android_defconfig

The GPU code is compiled as usual, but such a kernel cannot start the GPU;
`check-image.py --android` reports that as a warning. It is not a kernel for a
phone.

A kernel image of either Android configuration has `a225_pm4.fw` and
`a225_pfp.fw` built in. The repository never contains the files or such an
image. Release kernels contain these two files, and any image with them inside
is accompanied by the texts of `LICENSES/LICENSE.qcom` and
`LICENSES/NOTICE.qcom` (`tools/release/assemble.py` puts both into the release
folder).

## Boot parameters

`make-atags.py` builds and checks the ATAG list (memory banks, command line,
ramdisk position) for a given kernel build:

    python3 kernel/msm8960/make-atags.py build -c <boot configuration.json> \
        --build-info out/<name>/build-info.txt --kernel-config out/<name>/kernel.config \
        --zimage-file out/<name>/zImage -o atags.bin --dump atags.txt
    python3 kernel/msm8960/make-atags.py parse atags.bin

It refuses lists the kernel or the handoff could not live with, such as
banks that overlap memory that must survive (preserved memory, the RAM
console, the park page of the parked core) or a ramdisk on top of the kernel.
With `--kernel-config` it also refuses a command-line switch whose code the
kernel does not have, and names the option: `q20_sd=rw` needs `CONFIG_Q20_SD`,
the `debug` word of `q20_touch=` needs `CONFIG_Q20_INPUT_LOG`. The table of
switches and options is `SWITCH_OPTIONS` in the script; a `q20_*` switch it
does not know gives a warning. A kernel without a built-in initramfs
(`q20_android_defconfig`) is refused without a ramdisk, since it would find no
`/init`.
`patch-crumb-addr.py` moves the breadcrumb page address inside a built
`zImage` without a rebuild, for when the preserved-memory object is not at
its usual address. The bundle script in `bb10/loader` runs both.

## Checks

None of these needs the phone.

| Command | What it verifies |
|---|---|
| `python3 make-atags.py selftest` | the built-in RAM map against `devices/classic/hardware/memory-map.csv`, encode/decode round trips, and that bad lists are refused |
| `python3 patch-crumb-addr.py selftest` | finding and rewriting the address block on synthetic images, and every refusal |
| `python3 check-android-config.py [--test] [out name]` | a built `kernel.config`/`System.map` has what Android 12L and the Classic's hardware require, the parts that must stay off (eMMC host, PMIC core and charger, download-mode cookie, …) are off, and the test aids are off. Written for `q20_android_defconfig` (the default); `--test` (default `q20_android_test_defconfig`) lists the test aids instead of failing on them |
| `python3 check-image.py [--android [--test]] [out name]` | static safety check of a built kernel before it goes on a phone: forbidden symbols and addresses are unreferenced, the breadcrumb and RAM-console addresses stay inside their window, the breadcrumb machine code writes nowhere else (emulated), and every sensitive call reachable from the board code is on a reviewed list. No option for `q20_defconfig`, `--android` for `q20_android_defconfig`, `--android --test` for `q20_android_test_defconfig` |
| `python3 tz-proto-test.py` | the data formats of the TrustZone watchdog pet driver agree with the payload and the loader (`bb10/payload`, `bb10/loader`); needs a host C compiler |
| `python3 smp-entry-test.py [out dir]` | the second core's entry code of a built Android-configuration kernel (default `out/q20_android_defconfig`), run under the Unicorn emulator (needs the `unicorn` Python package) |
| `tools/ci/kernel-series.sh` (from the repository root) | the series applies to the base commit and gives the tree recorded in `series.tree`; needs git and, the first time, the network |
| `initramfs/test/sim-init.py` | the `/init` of the test initramfs, run with the real busybox inside the build image against fake sysfs files; the command is at the top of the file |

`series.tree` holds the git tree id of the base commit with the whole series applied. When
the series changes, refresh it in the same commit:
`tools/ci/kernel-series.sh --print > kernel/msm8960/series.tree`.

`tz-proto-test.py` and `smp-entry-test.py` read kernel files that exist only
in the series; `series_files.py` rebuilds them from `patches/` into
`out/work/`.

## Files

| File | |
|---|---|
| `build.sh`, `container-build.sh`, `Dockerfile` | the build (host side, in-container side, image) |
| `patches/` | the series |
| `series.tree` | git tree id the series gives on the base commit |
| `initramfs/q20-init.c`, `initramfs/initramfs.list.in` | first-stage `/init` of `q20_defconfig` (no libc) and its file list |
| `initramfs/test/` | `/init` of the test configuration, its file list, the busybox pin, the simulation |
| `gpu-fw.sha256`, `check-gpu-fw.sh` | microcode hashes and the verifier |
| `make-atags.py`, `patch-crumb-addr.py` | boot parameter list; breadcrumb address in a built image |
| `no-gpu-firmware.config` | configuration fragment for a build check without the GPU microcode |
| `check-*.py`, `*-test.py`, `tz-proto-test.c`, `series_files.py` | the checks above |
