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
| `q20_android_defconfig` | The kernel Android runs on. The board, what Android 12L needs from the kernel, and every Classic driver of the series: USB gadget, PMIC and TrustZone watchdogs, Wi-Fi, microSD, the eMMC behind a write fence (off unless `q20_emmc=` is given, see below), display, keyboard, touch screen and trackpad, second core, GPU, battery and thermal, vibrator, notification LED (off unless `q20_led=` says otherwise, see below), sensors, Bluetooth UART. No built-in initramfs: the Android ramdisk comes from the boot bundle as `ATAG_INITRD2`. No test aids (below), and the kernel log is for readers with `CAP_SYSLOG` only. The boot configurations in `devices/classic/boot` are written for it, and `bb10/loader/make-boot-bundle.sh` takes it by default. It builds the Adreno 225 microcode into the kernel (see "GPU microcode"). |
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
| `CONFIG_Q20_GPU_RATE` | off | `echo rate <MHz> > /proc/q20_gpu`: the GPU's clock rate changed without a boot, see "GPU clock rate without a boot" |
| `CONFIG_Q20_AUDIO_PROBE` (with `CONFIG_SLIMBUS`, `CONFIG_SLIMBUS_MSM_CTRL`, `CONFIG_WCD9310_CODEC`) | off | finding the WCD9310 codec over SLIMbus, see below |
| `CONFIG_Q20_AUDIO_PLAY` (with `CONFIG_SND_SOC`, `CONFIG_SND_SOC_Q20_CLASSIC`) | off | speaker playback through the audio DSP BB10 left running, see below |
| `CONFIG_Q20_IDLE` | off | WFI in the idle loop after a check of the SPMs (`q20_idle=`), see below. One phone has booted with `q20_idle=wfi` (`hardened.json`, 2026-12-18); what it changes was not measured |
| `CONFIG_Q20_TORCH` (with `CONFIG_Q20_GSBI8_I2C`) | off | the torch through the MAX77387 on GSBI8 (`q20_torch=`), see below. Patch 0106 (no chip timer, LVS4 off at a panic) is not run on a phone yet |
| `CONFIG_Q20_CAMERA_PROBE` | off | camera power and sensor ID probe on GSBI4 (`q20_cam=`), see below. Not run on a phone yet |
| `CONFIG_Q20_CAMERA_CAPTURE` | off | camera capture: V4L2 nodes and a one-frame test node (`q20_cam=v4l2`), see below. Run on a phone: preview and stills through the camera HAL |
| `CONFIG_Q20_CPUFREQ_MUX` | off | Krait clock switch between 1512 MHz (HFPLL), 756 MHz (HFPLL/2) and 384 MHz (PLL8) by the clock multiplexer alone (`q20_cpufreq=`), see below. Not run on a phone yet |
| `CONFIG_Q20_SCREENOFF` | off | slower polls while the screen is blanked (`q20_screenoff=`), see below. Not run on a phone yet |
| `CONFIG_Q20_CHARGE` | off | starts and stops charging the way BB10 does, over its 6-53 C rows (`q20_charge=`), see below. One phone has booted with `q20_charge=on` (`hardened.json`, 2026-12-18); a charge started or stopped by it was not recorded |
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

Through the copy callback (`read`/`write` on the PCM device, not `mmap`) the card moves every
frame a call asks for, from as many DSP buffers as that needs: playback since patch 0090,
capture since patches 0138 and 0139. A capture buffer goes back to the DSP only once all of its
data was read; a partly read one is kept for the next call.

### WFI in the idle loop (test configuration; booted on a phone, effect not measured)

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
PMIC enable bits of L12/L16 clear, no RPM answer waiting). For the RPM words the acknowledge word
decides, since it is what the RPM has applied: a request word that reads 0 beside a closed
acknowledge word counts as closed (patch 0152; BB10 handed one boot over with L16_0 that way, and
every power-up of that boot was refused). A request is written whole before the RPM is told and
every power-down writes the closed words, so nothing depends on what the request word held. The
first time, the log has one line `q20: cam: RPM request word 0 beside BB10's closed acknowledge
word, taken as closed: ...` with the words of both rails. It is also refused less than 1 s after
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

### Camera capture (test configuration)

`CONFIG_Q20_CAMERA_CAPTURE` (`arch/arm/mach-msm/board-q20-camera-capture.c`, patches 0111-0113)
takes raw 10-bit Bayer frames from the rear camera (S5K3H7 or OV8835, picked by the ID read at
power-up) and the front A2030 through CSIPHY, CSID, ISPIF RDI0 and a VFE32 write master into
memory. It brings in the V4L2 core and videobuf2 and nothing else of `drivers/media`.

| `q20_cam=` | What happens |
|---|---|
| `on` | the probe above alone |
| `v4l2` | the probe, and at boot two V4L2 capture nodes (cards `q20-rear`, `q20-front`) and `/proc/q20_cam_cap`, `/proc/q20_cam_frame` (root); nothing powered. Clocks from PLL8 only: CSI and CSIPHY timer 85.33 MHz, VFE 153.6 MHz (rear) / 76.8 MHz (front) |
| `v4l2,pll2` | the same with BB10's clock rates (CSI 177.78 MHz, rear VFE 228.57 MHz; the development line's choice). PLL2 is started for a stream while a camera is held, only when found off and with the L/M/N/CONFIG found at boot (BB10's: 29/17/27), MODE alone written; stopped with the stream, on an error, at reboot and at a panic. It starts in the order the 8960 tree uses for it (`sr_pll_clk_enable()`, patch 0122): out of reset, 10 us, bypass off, 60 us; its output goes on only once its lock bit (STATUS b0 on the phone; b16 is accepted too) holds for 50 us, at most 5 ms later; otherwise it goes back off and the stream runs on PLL8. `echo var pll2legacy 1` gives the earlier order (bypass off first) for a comparison; the `PLL2 started` line names the order used, how often the lock bit came, and TEST_CTL (read only). With a GPU clock rate from PLL2 (`q20_gpu_mhz=200` and above, patch 0145) the GPU code has started PLL2 and keeps it running: a stream then checks that it runs locked with BB10's L/M/N, uses it, and neither starts nor stops it. The same for a PLL2 that nobody in this kernel started and that runs all the same (patch 0152, not run on a phone yet): BB10 hands it over running when its GPU was busy at the handoff, and before the patch every stream of such a boot fell back to PLL8 and delivered no frame at 1640x926. The line is `PLL2 found running, not started by this kernel ...: used as it is` |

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
allocations run at once; it changes the release kernel. Freed blocks are kept for 10 s (at most 6)
and given to the next allocation of the same size, so that a HAL that starts the same stream again
and again takes its buffers from the CMA area once (patch 0152; the kernel ran on a phone, five
open and close cycles of the camera app without an `alloc_contig_range` failure, but such a loop
has not occurred again): on the
phone a loop of ten such starts a second ended with the Normal zone's free counter at 0 while its
free lists held 563 MB. Where the count is lost in `mm/` is not known. A stall watchdog (no frame for 1 s, or 8 bus overflows in a row),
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

The `dev` flavour of the Android image keeps a clock across boots (not run on a phone yet):
`persist.vendor.q20.cpu_mhz=<384|756|1512>`, set by root or by the app "Q20 Tuner", is written by
`q20-boot.sh cpu-rate` (service `q20-cpu-rate`) once the boot has completed and when the property
changes. The guard is the one of the GPU rate below: the mark
`persist.vendor.q20.cpu_mhz_trying` before the write, cleared after 120 seconds; a helper that
finds the mark at its start clears the request. An empty request writes 1512 MHz at once. The
helper publishes the cores' clock (`vendor.q20.tuner.cpu_mhz`) and `ok`, `locked` or `none` for
the switch (`vendor.q20.tuner.cpu_state`), because the file is for root only. This switch is all
the kernel offers for the CPU: no governor, no minimum or maximum frequency.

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

### Charging the way BB10 does (test configuration; booted on a phone, effect not recorded)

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

### The eMMC behind a write fence (both Android configurations)

For an installation of Android on the internal storage, where the system, vendor and userdata
images are plain files in BB10's own data partition (user0) and BB10 stays as it is.
`CONFIG_Q20_EMMC` (patch 0155, `board-q20-emmc.c`; on in the test configuration since 0156 and in
`q20_android_defconfig` since 0157) registers SDCC1 on the rails BB10 left on and puts a fence in
front of the controller. It does not trust the block layer, the file systems or the ioctls: every
request of that host is checked before it reaches the controller.

| `q20_emmc=` | What happens |
|---|---|
| `off` (default) | nothing is read or registered |
| `on` | SDCC1 registered (PIO, 8 bit), the fence in place, and the block device read-only (the slot reports write protection) |
| `rw` | as `on`, and the block device writable; writes still go through the fence |

The fence (`q20_emmc_request`):
- **passes** reads, status and stop, the commands of card initialisation, the bus tests, and
  CMD23 without the packed flag;
- **passes CMD6** only as "write byte" to fields that a reset forgets (bus width, timing, power
  class, HPI, erase group definition, cache, power-off notification), and to the partition
  configuration only with the user area selected, so the boot areas and RPMB can never be
  selected;
- **passes writes** (CMD24, CMD25) only for a block-addressed card, after the allow table is
  sealed, and only when every sector lies inside user0 (hard-coded from the phone's partition
  table, see [docs/research/emmc.md](../../docs/research/emmc.md)) and inside one entry of the
  table;
- **refuses everything else**, erase and write protection included, with `-EPERM` before the
  controller, and counts it.

It goes into the host's operations at the first `set_ios()`, before the core looks at the card.
At the same moment the capabilities that would make the MMC core write persistent card fields on
its own (BKOPS_EN, sanitize, packed commands, power-off notification, cache) and erase are taken
out. L5, the card supply, is read over SSBI and must be on; nothing is written to the PMIC, and the
pads stay as BB10 set them.

The allow table is `/proc/q20_emmc` (root only): lines `allow <first sector> <sectors>` in
absolute eMMC sectors, then `seal`. An entry outside user0 is refused, and after `seal` nothing
can be added or removed until the next boot. Reading the file shows the mode, the table and the
refused requests. The installation's ramdisk writes the extents of the userdata image there and
seals the table before Android starts; system and vendor stay read-only.

`check-image.py` still fails on any SDCC1 address unless the fence's functions are in the image,
and then accepts it only in the device's resources and in the one read-only mapping that reads the
controller once after the handoff.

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

### GPU core clock (`q20_gpu_mhz=`; the PLL2 rates not run on a phone yet)

The GPU's core clock has one fixed rate while the phone is on; kgsl has no power levels to move
between. `board-q20-gpu.c` (both Android configurations) takes it from the command line:

| `q20_gpu_mhz=` | Source | VDD_DIG the kernel wants to see | State |
|---|---|---|---|
| none or `128` | PLL8 x 1/3 | any | ran on a phone |
| `192` | PLL8 x 1/2 | 1.05 V | ran on a phone; the boot configurations' value |
| `200` | PLL2 x 1/4 | 1.05 V | compiled only. The rate BB10 left in the clock's registers |
| `228` | PLL2 x 2/7 (228.571 MHz) | 1.05 V | compiled only |
| `266` | PLL2 x 1/3 (266.667 MHz) | 1.05 V | compiled only. BB10's other rate |
| `320` | PLL2 x 2/5 | 1.15 V | compiled only |
| `400` | PLL2 x 1/2 | 1.15 V | compiled only. The top rate of the vendor kernel for this SoC |

The PLL2 rows and their M/N values are those of `clk_tbl_gfx3d_8960` in `clock-8960.c`, and the
voltages are that file's limits for the clock (128 MHz at the low corner of VDD_DIG, 300 MHz at
1.05 V, 400 MHz at 1.15 V). `make-atags.py` refuses any other value; the kernel would ignore it
and run 128 MHz.

**Voltage.** The kernel asks nobody for the rail. It reads what BB10 left: the applications
processor's last request for PM8921 S3 in the RPM's message RAM and its acknowledgement, and with
`q20_rail_pmic=on` the regulator's register in the PMIC. On the phone these say 1.15 V. A rate is
taken only when a reading shows the voltage of its row and none contradicts it; otherwise the
highest lower row whose voltage is shown runs, and the log and `/proc/q20_gpu` say why. No RPM
request is sent and no regulator is written, so a phone whose rail reads lower cannot have the
higher rates; that would take a request to the RPM for S3, which this series does not make.

**PLL2.** It is off after the handoff and keeps BB10's settings (L 29, M 17, N 27: 800 MHz). For
a PLL2 rate the core step of the bring-up starts it once, writing its MODE register alone in the
order the vendor code uses (out of reset, bypass off, wait for the lock, output on), and only
when it is found off with those settings. This is the start the camera code has used on a phone.
It then stays on: the GPU's clock is never gated. If PLL2 is in use, has other settings or does
not lock, its MODE goes back as found and the GPU runs at 192 MHz from PLL8. The camera's `pll2`
clock plan (test configuration) is the other user of PLL2: it uses a PLL2 the GPU code keeps
running as it is, and neither starts nor stops it.

**Power and heat.** The clock runs at the chosen rate also while the GPU has nothing to draw and
while the screen is blanked, and PLL2 with it, so a higher rate costs power all the time. Nothing
gates the clock: an earlier attempt to stop it while blanked hung the GPU (see "Standby while
blanked"). `q20_thermal=on` restarts the phone on over-temperature as before.

`/proc/q20_gpu` (root) shows the outcome, and the `gfx3d` line of `/proc/q20_clk` measures the
clock:

    rate: q20_gpu_mhz=400, gfx3d_clk is programmed for 400000000 Hz (PLL2 x 1/2 = 400 MHz; as asked); PLL2 started here and kept running; needs VDD_DIG 1150000 uV; VDD_DIG <the readings>; refused: nothing
    pll2: started here (...): locked and held 50 us after <n> us; kept running; MODE 0x7 L 29 M 17 N 27 CONFIG <value> STATUS <value> (running, locked); camera streams on it: 0

A refused rate reads `(<the row that runs>; the rate asked for REFUSED)` with the reason after
`refused:`. A first try on a phone goes up one row at a time (200, 266, 320, 400) and looks for
drawing errors, a GPU that stops (`kgsl` lines in the log) and the temperature; a phone that
hangs restarts into BB10 through its watchdogs, and the boot bundle with the earlier value starts
Android again.

### GPU clock rate without a boot (test configuration, not run on a phone yet)

`CONFIG_Q20_GPU_RATE` (patches 0146-0147; a test aid, absent from the release configuration,
where the rate stays the boot's) lets root try the rows of the table above in one boot:

    echo rate 266 > /proc/q20_gpu

The same rows and the same two gates as at boot apply: the voltage readings are taken again and
must show the row's voltage, and PLL2 is started at the first PLL2 rate, as described above, and
never stopped. A refused write returns an error and changes nothing; `/proc/q20_gpu` says why.

**The sequence** is the vendor kernel's for this clock (`set_rate_mnd_banked()`,
`arch/arm/mach-msm/clock-local.c` lines 113-188; gfx3d is a banked clock, `bmnd_info_gfx3d` in
`clock-8960.c`). The clock has two sets of divider fields and a glitch-free multiplexer between
them. Only the set that is not in use is written: its counter is held in reset, its source, N and
M/D fields and mode are written, the counter is enabled and released, the three registers are
read back, and then the one bank-select bit of `GFX3D_CC` is flipped. The vendor code's comment
at lines 179-183 says the multiplexer needs six cycles of the slower bank's clock to change over
without a glitch (it waits 1 us; this code 10 us). The running bank is never written. Afterwards
the clock's halt bit is read: if the clock stopped, or the select bit did not take, the select is
flipped back to the bank that ran before and the write fails with `-EIO`. Then the old bank's
counter is switched off, as the vendor code does.

**Locking.** A second write while one is in flight is refused (`-EBUSY`), as is a write while
the bring-up runs. The change itself runs inside kgsl (`kgsl_q20_core_rate()` in
`kgsl_pwrctrl.c`) under the GPU device's mutex, which every kgsl power transition holds, and
under a spinlock shared with the clock's enable callback, the only other writer of `GFX3D_CC`.
Under the same mutex kgsl's record of the rate (`pwrlevels[0].gpu_freq`, what `gpuclk` and
`max_gpuclk` in sysfs print) is set to the new rate. kgsl's time-outs are wall-clock constants
and do not depend on the rate. The GPU is not idled first: the vendor's 8960 board data does not
ask for that (`idle_needed` is not set), which is what the glitch-free multiplexer is for. kgsl
never gates this clock on this board: the clock's operations have no `disable`.

**What can go wrong.** The multiplexer waits for an edge of both clocks, so a bank whose source
is not running would hang it: both sources are checked before and the halt bit after. A rate
above what the core voltage carries gives drawing errors or a GPU that stops; the gate reads the
rail again but nothing raises it. A PLL2 that does not lock at its first start leaves the rate as
it was. Heat rises with the rate. None of this has run on a phone.

`/proc/q20_gpu` gains:

    switch: bank=1 hz=266666666 done=1 same=0 refused=0 failed=0 busy=0 last_mhz=266 last_rc=0 last: <what the last write did>
    bank0: idle, source PLL8, ...
    bank1: in use, source PLL2, ...
    bus: stock_khz=166000 fabric_khz=222000 (enough): ...

**The GPU's memory bus.** The vendor board data votes for the multimedia fabric with each GPU
rate (`grp3d_*_vectors` in `devices-8960.c`: 1000, 2048, 2656 and 3968 MB/s for 128, 200, 300
and 400 MHz); over the fabric's 16-byte gateway that is a fabric clock request of 62.5, 128, 166
and 248 MHz. This kernel has no bus driver; every request for the fabric's clock goes through
`board-q20-clkmeas.c` (the boot's `q20_mmfab=76800`, the standby's rest and wake, the camera). On
the phone the RPM answers the 76.8 MHz request with 222 MHz, measured and in its status word. So
the fabric already runs above the stock request of every rate up to 266 MHz, and below it only
for 320 and 400 MHz, which fall under the stock 400 MHz level (248 MHz). The standby lowers the fabric only while the screen is blanked and the GPU
sleeps, and restores it before the GPU's clock is prepared again, so it does not drop while the
GPU draws. The rate switch therefore sends no request: one above 177.78 MHz is refused by that
file's limit, and which steps the RPM has above 222 MHz is not known. The `bus:` line shows the
stock request for the running rate next to the RPM's status word, so that a sweep shows whether
the two top rates are short of bus. `tools/perf`'s `gpu-rates` measurement runs the sweep.

**GPU clock rate kept across boots** (`dev` flavour of the Android image, not run on a phone
yet). The boot bundle fixes the rate of the boot (`q20_gpu_mhz=`), and one bundle is on the phone
at a time. To try a higher rate over several boots without another bundle, the `dev` image has a
property:

    setprop persist.vendor.q20.gpu_mhz 266      # root; "" takes the request back

`q20-boot.sh gpu-rate` (service `q20-gpu-rate` of `init.classic.rc`) runs once
`sys.boot_completed` is 1 and when the property changes after that, and writes `rate <MHz>` to
`/proc/q20_gpu`. A rate that hangs the phone would otherwise be written again at every boot, so:

1. Before the write the helper sets `persist.vendor.q20.gpu_mhz_trying` to the rate and reads it
   back. init keeps both properties in `/data/property`.
2. It writes the rate; the `switch:` line must then show the clock at that rate. If not, the
   request and the mark are cleared.
3. For 120 seconds it looks every ten seconds. At the end the clock must still run at the rate,
   and kgsl must have taken no snapshot of a hung GPU (`snapshot/timestamp` of the kgsl device
   unchanged). A snapshot ends the try at once: the rate from before is written back and the
   request cleared.
4. Only then the mark is cleared. The request stays, and the next boot goes through the same
   steps.

A helper that finds the mark when it starts concludes that the try before did not reach step 4:
it clears the request and the mark, writes nothing and logs one line. The phone then stays at the
boot's rate until the property is set again. A restart or power-off on purpose within the 120
seconds has the same effect. Every outcome is one `q20-gpu-rate:` line in the kernel log. With a
kernel that has no rate switch (the release configuration) the helper logs that and sets and
writes nothing; the `standard` image does not start it at all.

What the guard does not see: a rate that draws wrongly without a hang, and heat. Look at the
screen and at `/proc/q20_batt` before leaving a rate set; `tools/perf`'s `gpu-rates` measures
both and sets the property itself with `PERF_GPU_KEEP=<MHz>`. `/data` in RAM
(`androidboot.q20.data=ram`) keeps no property across a boot, so there the request lasts one
boot and the guard has nothing to protect.

The request is one of 192, 200, 228, 266, 320 and 400; the helper clears any other value without
a write. An empty request puts the clock back on the rate of the boot at once (the `rate:` line
names it), without a try. The `dev` image's app "Q20 Tuner"
(`devices/classic/android/device/tunerapp`) shows the state and sets the property without root.

**Looked at in kgsl and not changed** (candidates, each with the measurement that decides it):
the idle timer of 80 ms after which kgsl puts the GPU to sleep (first-frame latency against idle
current); the empty page-table command kgsl sends before every submission on this GPU
(`kgsl_setstate` with no flags: frame time and `gpubusy` with and without, then a soak); memory
pages allocated, zeroed and flushed per allocation without a pool (an allocation trace during
app start); the bus fraction `io_fraction` (unused without a bus driver).

### GPU busy at the handoff (both Android configurations, not run on a phone yet)

BB10 normally stops the GPU's clock before the handoff. Once a phone was handed over with the
GPU drawing: `GFX3D_CC 0x80ff08a5` (branch on) in the `found:` line, `FSR 0x4000000a` in context
0 of the GPU's SMMU (a fault with the access stalled: QNX's driver, like `msm_iommu.c`, makes a
faulting access wait until `RESUME` is written) and `RBBM_STATUS 0x80050110` instead of the idle
`0x110`, through the core reset. kgsl waited 20 s for an idle GPU at the first open of
`/dev/kgsl-3d0`, went into its hang handling and locked up in the snapshot; the panic took the
phone back to BB10. Patches 0148 to 0150:

- **The smmu step** (0148) ends what BB10 left. For a context whose `FSR` is not 0 it writes
  `FSR` back to itself and 1 to `RESUME` (terminate, no retry; the two writes of
  `msm_iommu_fault_handler()`), before it switches translation off. After such a fault, or when
  `RBBM_STATUS` is not `0x110`, it pulses the core reset once more and reads `RBBM_STATUS` for up
  to 50 ms. A GPU that is still busy fails the step: the chain stops, `kgsl-3d0` is not
  registered, and the boot goes on without a GPU (Android then gets no picture, since
  surfaceflinger cannot start; the serial console and `/proc/q20_gpu` work). A handoff with an idle GPU and no fault gets one more read.
- **kgsl's first start** (0149) reads `RBBM_STATUS` for up to 200 ms and fails the open with
  `-EBUSY` when the GPU is not idle, instead of the 20 s wait and the hang handling. Later starts
  are unchanged.
- **The snapshot** (0150) took the process list's head for a process when no process matched,
  and its memory for a lock: the lock-up. It now writes an empty section.

Lines to look for (`q20: gpu:` in the kernel log):

| Line | Meaning |
|---|---|
| `smmu: the GPU is idle (RBBM_STATUS 0x00000110), no context had a fault` | the usual handoff; nothing new was written |
| `smmu: gfx3d ctx 0 has a fault BB10 left: FSR 0x… (an access is STALLED) FAR … FSYNR0 … FSYNR1 … ACTLR …: cleared and terminated 1 time(s), FSR now 0x00000000` | the fault was found and ended |
| `smmu: the GPU BB10 left busy is idle: RBBM_STATUS 0x… -> 0x00000110 … after a second core reset, …` | recovered; kgsl is registered |
| `smmu: the GPU BB10 left busy does not get idle: RBBM_STATUS … FSR found … now … SCTLR … GFX3D_CC …: kgsl-3d0 is not registered` | not recovered; the chain stops with `-EBUSY` |
| `kgsl kgsl-3d0: \|adreno_start\| q20: the GPU is busy before its first start (RBBM_STATUS 0x…, idle is 0x110): the open fails` | the second line (0149) |

`/proc/q20_gpu` has the same in its `smmu:` line (`fsr_found`, `fsr_now`, `faults_cleared`,
`rbbm_status`, `reset_again`) and the writes in its write list.

**Not known**: whether the terminated access and the second reset bring the GPU back to `0x110`.
The state came up once in 17 recorded kernel logs and nothing here makes it at will. If the
"does not get idle" line appears, its register values say what to try next (a soft reset through
`RBBM_SOFT_RESET`, the reset of the GPU's bus port).

### From one process to the next (both Android configurations, patches 0158 and 0159)

Two mistakes in `arch/arm/mm/context.c` and `proc-v7-2level.S` that this source tree had before the
project began. Every process has a number of 8 bits, its ASID, and the TLB keeps translations by
that number.

- **0158.** A switch set the number of the next process while `TTBR0` still had the tables of the
  last one. The processor looks up pages on its own account at any time, and what it read in that
  moment stayed as a page of the next process. The tree had one half of each of two methods. Now
  `TTBR0` goes to the tables of `TTBR1` first, which have no user pages.
- **0159.** After 255 processes the numbers are used again. A process that a core is still running
  keeps its number, but only once: at the second time it could get another one while a thread on the
  other core went on with the old number and no longer heard what its process unmapped. Now it keeps
  the number until that core has switched. Each core also empties its branch predictor when it
  empties its TLB.

The code follows Linux: "ARM: Use TTBR1 instead of reserved context ID" (`3c5f7e7b4a03`), "ARM:
7661/1: mm: perform explicit branch predictor maintenance when required" (`89c7e4b8bbb3`) and "ARM:
8465/1: mm: keep reserved ASIDs in sync with mm after multiple rollovers" (`40ee068ec09b`), all by
Will Deacon, and "ARM: 7767/1: let the ASID allocator handle suspended animation" (`ae120d9edfe9`) by
Marc Zyngier.

`asid-switch-test.py` runs this code of a built kernel and finds both in a kernel of the series up to
0157. On a phone neither could be made to happen (2026-12-25, with the same two patches in the fork
giannoccarol/bb2droid and Android 11; not run with 12L yet). With the old order, also with the moment
between the two writes made longer, processes with different pages at the same addresses gave each
other the core 5.7 million times, and none found a page of another one. And a thread saw all 456
changes that its process made to a page it was reading, with 50 to 600 new processes before each
change; in 164 of them it had its core to itself. They are corrected because they are wrong, not
because a fault was traced to them.

### Notification LED (both Android configurations; seen on a phone with `q20_led=on`)

The red, green and blue LED above the screen hang off the RGB outputs of the PM8922, each fed by
one bank of the PMIC's light pulse generator (LPG). `CONFIG_Q20_LED`
(`arch/arm/mach-msm/board-q20-led.c`, patches 0142-0143) is off unless the command line says so.
`devices/classic/boot/hardened.json` and `default.json` have `q20_led=on`; `development.json` has
not, because its command line has no room left under the 1024-byte limit.

| `q20_led=` | What happens |
|---|---|
| `off` (default) | nothing is read or written |
| `probe` | read only: the PMIC model, 0x12D, 0x12E, 0x130, 0x143, 0x144, 0x14D and 0x13C-0x142 of whichever bank is selected, logged at boot (lines starting `q20: led: probe:`) and again on every read of `/sys/devices/platform/q20-led/regs` (root). No LED devices |
| `on` | the same lines, then the LED class devices `red`, `green` and `blue` (0-255), the names `lights.msm8960` writes to, and that HAL's group files on their parent device (`/sys/class/leds/red/device/` = `/sys/devices/platform/q20-led/`): `lock`, `blink`, `grpfreq` (the blink period in 50 ms) and `grppwm` (the lit part of the period, 0-255). Refused unless the PMIC is a PM8922 and 0x12D has only bits 2:0. Gate bits found set at the handoff are cleared; nothing else is written until a light is asked for |

Where the register use comes from:

| Fact | Source |
|---|---|
| LPG bank 5 is red, 4 green, 3 blue; 0x12D gates the outputs with bit 2 red, bit 1 green, bit 0 blue | BB10's LED driver for this board, its PM8922 branch run on a computer against a made-up SSBI bus |
| Setting a bank up: 0x143 = bank, 0x13C bits 3:0 cleared, 0x14D bits 3:2 set, 0x13D bit 6 set, 0x140 = `6A`, 0x13F = 0, the bank's bit of 0x130 and 0x144 set. A light: 0x13C bits 3:2, 0x13F = the PWM value, the gate bit | the same run |
| BB10's driver writes bit 2 of 0x13C (PWM on) first and 0x13F after it. It treats the PWM value as 8 bits on this PMIC, up to `FF`; 0x14D bits 3:2 seem to choose that (an inference) | read from its code |
| BB10's PWM value of a colour at full: red `DC`, green `50`, blue `B4` | BB10's LED configuration for this board |
| 0x13C-0x142 are the LPG controls of the bank 0x143 selects, 0x130/0x144 the bank enables, 0x12D/0x12E `RGB_CNTL1/2`; 0x140 bits 6:5 choose the clock (1 = 1 kHz, 2 = 32 kHz, 3 = 19.2 MHz), bits 4:3 the pre-divider, bits 2:0 the exponent; 0x141 bit 0 set means a PWM value of 9 bits, clear 6 bits, in those drivers | `pm8xxx-pwm.c` and `leds-pm8xxx.c` of the base tree, which drive the same PMIC family |
| 0x12D = `00` and 0x12E = `06` under BB10 with the LED dark | read on a phone |
| Under Linux the LED stays dark with a bank on the 19.2 MHz clock (0x140 = `6A`): in BB10's set-up above, and in the state BB10 itself had lit it in (table mode, 0x13C-0x142 = `de 06 c5 dc 6a 42 64`, gates `07`) | seen on one phone, 2026-12-20, with the raw register files below, every register read back |
| BB10's set-up with only 0x140 changed to `40` (32 kHz, pre-divider bits 0, exponent 0) lights the LED at once: bank 5 with 0x13C-0x142 = `dc 46 c5 3f 40 40 64` and 0x12D = `04` is red | the same phone and day |
| 0x141 bit 0 is clear on every boot (`40` after BB10 had the LED dark, `42` after it had it lit). By `pm8xxx-pwm.c` that is a value of 6 bits; BB10's code treats it as 8 bits, and `FF` written to 0x13F was accepted and lit. The period of the PWM is not established. 0x12E stayed `06` and blue lit with it, so 0x12E needs no write | the same phone and day |
| With all three banks on 0x140 = `40`, red/green/blue: the low 6 bits of BB10's values (`1C`/`10`/`34`) looked plain blue, `36`/`14`/`2C` light purple, `36`/`26`/`26` close to white; red alone at `3F` is clearly visible | the same phone and day, judged by eye |
| The value must be written while the bank runs. On a boot where BB10 handed over with its LED off (banks as found `d8 4x cx 00 6a 40 64`, 0x14D `0c` in each bank), the driver as it was then (0x13F = the value first, 0x13C bits 3:2 after it) left the bank at `dc 46 c5 36 40 40 64` with its gate set, and the LED was dark. Clearing and setting the bank's bit of 0x130 and 0x144 did not light it. One more write of 0x13F while 0x13C held `dc` lit it at once: with `FF`, and with the very `36` that was there already, nothing else changed. The same for green and blue | the same phone and day, the lights service stopped, every register read back |
| On another boot, where BB10 handed over with its LED blinking (banks as found `da 0x cx 00 6a 42 64`, gates `07`), the driver as it was then lit the LED: blue steady for the camera, green blinking for a notification. Why there and not on the other boot is not explained | the same phone and day |
| 0x216 (charger block; bits 5:4 choose the supply of the LED) reads `18` under Linux, BB10's setting (`01` = VPH_PWR): no write is needed, and the driver does not touch it | the same phone and day |

So after the handoff the 19.2 MHz clock does not reach the LPG. That is what was seen; the reason
is not established, and 0x140 = `20` (1 kHz) was not tried in a valid state. The driver therefore
sets a bank up as BB10 does except 0x140 = `40`, and its values at full are red `36`, green `26`,
blue `26`: the ones that looked close to white, not a known fraction of the PWM period. Android's 1-255 scales linearly onto 1 to the colour's value at full, rounded up, so no
brightness above 0 gives the value 0. What the driver writes:

| Step | Writes, in this order |
|---|---|
| A bank's set-up, once before its first light, whatever BB10 left in it (BB10 hands a bank it had lit over running in table mode) | its gate bit of 0x12D cleared; 0x143 = bank; 0x13C bits 3:0 cleared; 0x14D bits 3:2 set; 0x13D bit 6 set; 0x140 = `40`; 0x13F = 0; the bank's bit of 0x130 and of 0x144 set |
| A light, and every change of its value | 0x143 = bank; 0x13C bits 3:2 set and bits 1:0 clear (PWM and output on, no ramp; written when it does not hold that already); then 0x13F = the value, written every time; then the gate bit of 0x12D |
| Dark | the gate bit cleared; 0x13F = 0; 0x13C bits 3:0 cleared |
| A turn of the blink | the gate bits of 0x12D alone. The banks keep running with their values while the gates are closed, so no value is written again |

Seen on one phone with this sequence (2026-12-20, the hardened configuration, through Android's
lights HAL): blue while the camera was in use and dark when the camera closed; red, green, blue and
white from the LED screen of the hardware test app; and the same on a boot where BB10 handed over
with its LED off, the case the earlier order left dark. A green blink for a notification with the
screen off was seen once, on an earlier build of this driver.

Not confirmed on a phone:

- That the LED goes dark at a restart (step 5 below).
- That a running bank keeps its value while its gate is closed and opened again. The blink relies
  on it.
- The period of the PWM, and so which fraction of full brightness the values at full are.
- What 0x14D is, and whether the light needs its bits 3:2 or the bank enables.
- BB10's LED after a restart into BB10. The driver leaves 0x140 = `40` in the banks it used.
  BB10's driver writes 0x140 = `6A` itself when it sets a bank up (the run on a computer above),
  so BB10's LED should work again; this has not been checked on a phone.
- 0x141 is not written. The bank that lit had `40`; a light with the `42` BB10 leaves after a lit
  LED was not recorded.

Every PMIC write goes through one function that lets through only: 0x143 = 3, 4 or 5; 0x13F up to
the value at full of the bank selected; 0x140 = `40`; changes of 0x13C bits
3:0, 0x13D bit 6, 0x14D bits 3:2, 0x12D bits 2:0 and 0x130/0x144 bits 5:3. No regulator, charger
or boot area; LPG banks 0-2 and the keyboard light's block (0x270-0x27F) are not touched. Blinking is done by the gate bits
on a timer, all lit colours together. The lights go off at reboot, halt and power off; at a panic
or a hang a lit LED stays lit. `/sys/devices/platform/q20-led/state` shows what was asked for, what
was written and the counters without touching the bus.

For finding out by experiment what lights the LED, patch 0154 adds `CONFIG_Q20_LED_RAW`. It is for
debugging only and never part of a release: no configuration sets it, `check-android-config.py`
fails a release or hardened kernel that has it, and `check-image.py` fails every kernel that has it
(`PMIC writes of board-q20-led.c`: a second function calls `msm_ssbi_write`), which is expected for
such a build. A kernel with it has two more files for root in
`/sys/devices/platform/q20-led`:

| File | What it does |
|---|---|
| `raw` (0600) | `echo "ADDR VALUE" > raw` (hex) writes one register without the filter above, with `q20_led=on` only. Refused (`EPERM`) unless the address is 0x12D, 0x12E, 0x130, 0x13C-0x146, 0x14D or 0x216. Of 0x216 only bits 5:4 change: `echo "216 VAL" > raw` writes `(old & ~0x30) \| (VAL & 0x30)`. `echo ADDR > raw` chooses the register `cat raw` returns as `0xADDR 0xVAL`: any PMIC address 0x000-0x3FF, since a read changes nothing |
| `dump` (0400) | 0x12D, 0x12E, 0x130, 0x143, 0x144, 0x145-0x147, 0x216, 0x10C and 0x112-0x118, one per line, then a line for each of banks 3, 4 and 5 with 0x13C-0x142 and that bank's 0x14D. With `q20_led=on` it selects each bank through 0x143 and writes back the selection it found; with `q20_led=probe` it writes nothing and shows the bank that is selected |

0x145 and 0x146 are `LPG_LUT_CFG0/1` of `pm8xxx-pwm.c`: the lookup table of the LPG's ramp mode, one
table of 64 values for all eight banks. An entry is stored by writing bits 7:0 of the value to
0x145, then bit 8 of the value (in bit 7) and the index (bits 5:0) to 0x146. 0x147 is `LPG_TEST`
and is only read. After a raw write the driver forgets the bank selected, the gates and every
colour's set-up, so the next light sets its bank up from the start; a blinking light keeps writing
the gates, so switch the lights off before an experiment. To build such a kernel, put the line
`CONFIG_Q20_LED_RAW=y` in a file under `kernel/msm8960/out/work/` and build with

    CONFIG_FRAGMENT=out/work/led-raw.config OUT_NAME=q20_android_test_defconfig-ledraw \
        kernel/msm8960/build.sh q20_android_test_defconfig

Used on one phone (2026-12-20, `q20_led=on`) for the findings in the table above.

To try the driver on a phone, with a test kernel and a `dev` image (root shell), one step at a time:

1. Boot with `q20_led=probe` added to the command line of a copy of
   `devices/classic/boot/development.json` (`BB2DROID_BUNDLE_CONFIG` names the copy when the boot
   bundle is made; a new kernel or command line reaches the phone as a new boot bundle, installed
   from BB10). Expect three
   lines `q20: led: probe:` in the kernel log: the PMIC model `0x0a`; 0x12D `0x00` when BB10 left
   the LED dark (a bit of 2:0 set if it was lit) and 0x12E (`0x06` when read under BB10); the bank
   enables, the bank select and 0x14D; seven bytes for 0x13C-0x142; then `nothing written, no LED
   devices`. A model other than `0x0a`, a read failure or 0x12D with a bit above bit 2 means stop:
   `on` would refuse too. Keep the lines; they are the first reading of these registers under
   Linux.
2. Boot with `q20_led=on`. Expect the same lines and `q20: led: /sys/class/leds/red, green, blue
   on LPG banks 5, 4, 3 ...`. The LED must stay dark.
3. `echo 255 > /sys/class/leds/red/brightness`: the log shows `q20: led: red: bank 5 as found ...`
   once, and the LED should light red. `cat /sys/devices/platform/q20-led/state` must show
   `errors=0 refused=0`, `value=54` for red and `gates=4`. `echo 0` switches it off. Repeat with
   `green` (`value=38`, `gates=2`) and `blue` (`value=38`, `gates=1`), then all three at 255,
   which should look close to white, and red at 255, then 128, then 1 without a 0 between
   (`value=54`, `28`, `1`): the light must dim at each step. A colour that lights the wrong LED,
   or none, or a value that does not show, is the finding: note it with the `state` and `regs`
   output.
4. Blink: `echo 255 > /sys/class/leds/green/brightness`, then in `/sys/devices/platform/q20-led`
   `echo 40 > grpfreq; echo 64 > grppwm; echo 1 > blink` gives 0.5 s lit every 2 s; `echo 0 >
   blink` makes it steady again.
5. Restart into BB10 with a colour lit: the LED must go dark at the restart, and BB10's own LED
   must still work afterwards (the driver leaves 0x140 = `40` in the banks it used; see "Not
   confirmed" above).

Android's side: `init.classic.rc` gives user `system` the three `brightness` files and
`/sys/class/leds/red/device/{lock,grpfreq,grppwm,blink}`, and the lights HAL of the device tree
(`devices/classic/android/device/lights`, or `lights.msm8960` with `Q20_LIGHTS_HAL := caf`) writes
them in the order `lock` 1, the colours, `grpfreq` and `grppwm` for a blinking light, `blink`,
`lock` 0. The same can be watched from Android with the LED
screen of the hardware test app (steady colours set at once; a notification light that blinks
with the screen off) and with the camera or the sound recorder open (blue, magenta); `logcat -s lights.q20` shows a node the HAL could not
write. Seen on one phone (2026-12-20): the test app's red, green, blue and white, and blue with the
camera open. Not seen: magenta with the microphone in use. Steps 1 to 5 above have not been gone
through one by one on a phone with the driver as it is now.

A defconfig of the base tree (for example `blue_mint_defconfig`) builds the
unpatched base commit, which is useful for checking the toolchain.

### Trackpad: arrow keys or a pointer (both Android configurations)

Patch 0151 gives the trackpad (`q20_tpad=on`, `arch/arm/mach-msm/board-q20-input.c`) two modes, after the
keyboard driver of the Zinwa Q25, which carries the same keyboard and trackpad part. No new command-line
switch and no new configuration option.

| Mode | What leaves the kernel |
|---|---|
| `keys` (default) | The motion is added up per axis. When the sum on one axis is more than the threshold (26 counts), one press and release of `KEY_UP`, `KEY_DOWN`, `KEY_LEFT` or `KEY_RIGHT` leaves on the input device `q20-trackpad-keys`, and both sums start again at 0 (also after 300 ms without motion). One key per report of the sensor at most. Nothing leaves on the pointer device |
| `mouse` | `REL_X` and `REL_Y` on `BlackBerry Classic Trackpad`, as before the patch. While the special key `click` has its default action, the click leaves as `BTN_LEFT` of that device, and as `BTN_RIGHT` with Alt held, instead of key 352 of the keypad |

26 is the Q25 driver's number. There a controller of the keyboard part sits between the sensor and the
driver; what it does to the counts is not known, and neither is the resolution BB10 leaves the Classic's
sensor at. So the threshold is a starting point, to be set on a phone.

Seen on a phone on 2026-12-18: the device `q20-trackpad-keys` registers, and `mode` and `threshold` take
the values written to them at boot and afterwards. How far a finger moves for one key has not been
measured; the keys were exercised by injecting key events. Mouse mode, `flick` and `guard_ms` have not
been tried with a finger.

Files of `/sys/devices/platform/q20-trackpad/` (root only to write):

| File | Values |
|---|---|
| `mode` | `keys` or `mouse`; takes effect with the next report. At boot: the word `keys` or `mouse` of `q20_tpad=` |
| `threshold` | 4 to 255, default 26. At boot: the word `thr<n>` of `q20_tpad=` (`q20_tpad=on,thr40`) |
| `flick` | `<n> [<ms>]`, default `0 70` (off). In keys mode, n (2 to 10) steps up or down, each at most ms (20 to 500) after the one before, send one `KEY_PAGEUP` or `KEY_PAGEDOWN` in place of the n-th step; the rest of that run is dropped and the next page key waits 350 ms. Steps to the side are never changed |
| `guard_ms` | 0 (off) to 1000, default 150. A contact that starts in the bottom 15 % of the touch screen at most that long after the trackpad sent a key or a motion report is not reported, to its end: a thumb on the trackpad brushes the lower edge of the screen |
| `info` | a third line with the mode, the threshold and the counters (steps, page keys, touches held back) |

On the Android side the device tree has a key layout and a device configuration for `q20-trackpad-keys`,
`cursor.mode = pointer` for the pointer device, and `/vendor/bin/q20-keys.sh trackpad`, which writes the four
files from the properties `persist.q20.trackpad.*`.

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
(`q20_android_defconfig`, and the test configuration built with
`hardened.config`) is refused without a ramdisk, since it would find no
`/init`.
`patch-crumb-addr.py` moves the breadcrumb page address inside a built
`zImage` without a rebuild, for when the preserved-memory object is not at
its usual address. The bundle script in `bb10/loader` runs both.

### The hardened fragment

`hardened.config` is a configuration fragment for `q20_android_test_defconfig`, for a phone in
daily use that needs the hardware only the test configuration drives:

    CONFIG_FRAGMENT=hardened.config OUT_NAME=q20_android_test_defconfig-hardened \
        kernel/msm8960/build.sh q20_android_test_defconfig

| Option | Value | What it closes |
|---|---|---|
| `CONFIG_DEVMEM` | off | `/dev/mem`. The register reads of the diagnostic tools that use busybox `devmem` (`tools/modem-probe`, `tools/audio-probe`) no longer work with this kernel |
| `CONFIG_Q20_INPUT_LOG` | off | key, touch and trackpad events in the kernel log, the RAM console and `/proc/q20_input_trace` |
| `CONFIG_SECURITY_DMESG_RESTRICT` | on | the kernel log for readers without `CAP_SYSLOG` |
| `CONFIG_STRICT_MEMORY_RWX` | on | one writable and executable mapping of all low memory: kernel text becomes read-only, data not executable. The sections are padded to 1 MiB (`_stext` moves from `0xc0008200` to `0xc0100000`, the uncompressed image grows by about 3.3 MiB, the zImage by 5 kB) |
| `CONFIG_KALLSYMS_ALL` | off | data symbols in `/proc/kallsyms` |
| `CONFIG_MAGIC_SYSRQ` | off | the SysRq key and `/proc/sysrq-trigger` |
| `CONFIG_SYN_COOKIES` | on | (adds SYN cookies) |
| `CONFIG_DEFAULT_MMAP_MIN_ADDR`, `CONFIG_LSM_MMAP_MIN_ADDR` | 32768 | mappings below 32768 before init sets the sysctl |
| `CONFIG_INITRAMFS_SOURCE` | `""` | the test initramfs inside the kernel: busybox and an `/init` that opens a root shell on the USB serial port when no Android ramdisk comes with the kernel. The zImage shrinks by about 0.8 MiB |

Every `Q20_*` driver of the test configuration stays. Until patch 0153 the drivers depended on
`CONFIG_INITRAMFS_SOURCE` being the test list (`arch/arm/mach-msm/Kconfig` of the series), which
kept the initramfs in every kernel that has sound, camera, torch, modem and charging; they now
also accept an empty value. Such a kernel has no `/init` of its own: the boot bundle must carry
the Android ramdisk (`make-atags.py` refuses a bundle without one), and a ramdisk the kernel
cannot unpack ends in a kernel panic instead of a shell. `build-info.txt` of such a build names
no file of the test initramfs, and `check-image.py --hardened` fails when vmlinux holds more
than the kernel's own empty list. `devices/classic/boot/hardened.json` still carries
`q20init.usb=off`: this kernel ignores the word, and a test kernel built without the fragment
opens no shell with it. `CONFIG_SECURITY_SELINUX_DEVELOP` stays on (whether SELinux enforces is
the command line's choice, and `androidboot.selinux=permissive` of the other boot configurations
needs it), and so do `CONFIG_IKCONFIG_PROC` and `CONFIG_DIAG_CHAR` (its node is root 0600).
One phone has booted the fragment as it was before it emptied `CONFIG_INITRAMFS_SOURCE`
(2026-12-18), and a kernel without the built-in initramfs, to the Android launcher (2026-12-19).

One phone has booted a kernel built with this fragment to the Android launcher (2026-12-18),
with Wi-Fi, the mobile network and the camera working; `/proc/config.gz` showed the fragment's
options. The kernel built without `CONFIG_STRICT_MEMORY_RWX` was not needed and has not run. `CONFIG_STRICT_MEMORY_RWX` is the option of the list that changes how the
kernel maps itself before it can print; the msm8960 configurations of this source tree have it
on (`msm8960_defconfig`). Should a phone return to BB10 without a kernel line in the RAM
console, build the fragment without that line. `check-android-config.py --test --hardened` and
`check-image.py --android --test --hardened` check a kernel built with the fragment (they report
a kernel without `CONFIG_STRICT_MEMORY_RWX` as one failure).

## Checks

None of these needs the phone.

| Command | What it verifies |
|---|---|
| `python3 make-atags.py selftest` | the built-in RAM map against `devices/classic/hardware/memory-map.csv`, encode/decode round trips, and that bad lists are refused |
| `python3 patch-crumb-addr.py selftest` | finding and rewriting the address block on synthetic images, and every refusal |
| `python3 check-android-config.py [--test [--hardened]] [out name]` | a built `kernel.config`/`System.map` has what Android 12L and the Classic's hardware require, the parts that must stay off (eMMC host, PMIC core and charger, download-mode cookie, …) are off, and the test aids are off. Written for `q20_android_defconfig` (the default); `--test` (default `q20_android_test_defconfig`) lists the test aids instead of failing on them |
| `python3 check-image.py [--android [--test [--hardened]]] [out name]` | static safety check of a built kernel before it goes on a phone: forbidden symbols and addresses are unreferenced, the breadcrumb and RAM-console addresses stay inside their window, the breadcrumb machine code writes nowhere else (emulated), and every sensitive call reachable from the board code is on a reviewed list. No option for `q20_defconfig`, `--android` for `q20_android_defconfig`, `--android --test` for `q20_android_test_defconfig` |
| `python3 tz-proto-test.py` | the data formats of the TrustZone watchdog pet driver agree with the payload and the loader (`bb10/payload`, `bb10/loader`); needs a host C compiler |
| `python3 smp-entry-test.py [out dir]` | the second core's entry code of a built Android-configuration kernel (default `out/q20_android_defconfig`), run under the Unicorn emulator (needs the `unicorn` Python package) |
| `python3 asid-switch-test.py [-v] [out dir]` | the switch from one process to the next in a built kernel (default `out/q20_android_defconfig`), run under the Unicorn emulator beside a model of the TLB and the branch predictor, in which the processor looks up every page it may after each register write: no process finds a page of another one, or one that is gone, also after its number has been used again. A kernel without patches 0158 and 0159 fails it (needs the `unicorn` Python package) |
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
| `hardened.config` | configuration fragment that closes the debugging doors of `q20_android_test_defconfig` ("The hardened fragment") |
| `check-*.py`, `*-test.py`, `tz-proto-test.c`, `series_files.py` | the checks above |
