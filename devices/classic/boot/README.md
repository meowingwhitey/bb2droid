<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# Boot configuration for the BlackBerry Classic

A boot configuration is the input from which `kernel/msm8960/make-atags.py` makes the boot
parameters (the ATAG list: memory banks, kernel command line, ramdisk location) that the
payload hands to the Linux kernel after the handoff. There are two:

| File | What it is |
|---|---|
| `default.json` | The configuration the tools use unless told otherwise. No shell on the USB port |
| `development.json` | The same with `androidboot.q20.usb=acm` added: Android offers a root shell on the USB port **without any authentication**. For a phone that is only used for development |

The two files differ in that one switch and in nothing else. Both are written for the kernel
built from `q20_android_defconfig` (`kernel/msm8960`): every switch in them is read by that
kernel. The test configuration `q20_android_test_defconfig` reads them all too. Both are JSON and
therefore carry no licence header; they are covered by the repository's Apache-2.0 licence.

> **Warning: `development.json`.** A phone booted with it gives a root shell to whoever
> connects a USB cable, also before `/data` is mounted and while the screen is locked. Do
> not use it on a phone that carries personal data or leaves your desk.

## Keys

| Key | Meaning |
|---|---|
| `load_addr` | Physical address at which the loader places the boot parameters (`0x90000100`) |
| `zimage` | Physical address at which the kernel image is loaded (`0x92000000`). Used for overlap checks only |
| `trace_object` | Physical address of the preserved-memory object the loader reserves. The tool derives the `q20_ramcon=` value on the command line from it |
| `cmdline` | Kernel command line, see below |

The kernel that is going to be booted is not named in the file. Give it on the command
line, so that the tool can check the boot parameters against that very kernel (end of the
unpacked kernel, address of the early-trace page compiled into the image, RAM console
defaults):

```sh
K=kernel/msm8960/out/<name>        # output folder of the kernel build
kernel/msm8960/make-atags.py build -c devices/classic/boot/default.json \
    --build-info $K/build-info.txt --kernel-config $K/kernel.config --zimage-file $K/zImage \
    [--initrd <address> --initrd-file <ramdisk>] \
    -o atags.bin --dump atags.txt
```

Without `--zimage-file` (or a size in `--zimage <address>,<size>`) the tool stops, because
it cannot check the kernel's load range. The three kernel files only feed the checks; the
bytes of the boot parameters depend on the keys above alone. With `--kernel-config` the tool
also stops when a switch of the command line needs a kernel option that the kernel does not
have, and names it (for example `q20_sd=rw: the kernel has no CONFIG_Q20_SD`): such a kernel
would ignore the switch, and Android, whose partitions are on the microSD card, would not
start.

The command line contains nothing that identifies a particular phone: no serial number,
no MAC address, no IMEI. `androidboot.serialno=Q20LINEAGE` is a fixed placeholder, and
every address is a property of the model's memory map. The address of the parked core's
stub (`q20_park=`) differs from boot to boot and is appended when the boot bundle is made;
it is not in these files.

## Choosing a configuration

`bb10/loader/make-boot-bundle.sh` reads `default.json`; `BB2DROID_BUNDLE_CONFIG=<file>`
names another. The serial tools (`tools/serial`, and `watch.sh`, `serial-cmd.sh` and
`serial-push.sh` of `tools/host-run`) talk to the USB root shell, so they need a bundle made
from `development.json` and a `dev` image.

What `default.json` does on the USB port: the action in `init.classic.usb.rc` that sets up
the serial gadget and starts the shell is tied to `androidboot.q20.usb=acm` and does not
run; the shell service stays disabled and its watcher is not started. The port is then
handled by the ordinary Android USB rules (adb or MTP as the system's USB setting says).

What `default.json` does not do:

- It does not make the phone a locked-down device. The other switches of the table below
  are the same in both files: SELinux is permissive, `/data` is unencrypted. With the test
  kernel the first input events are also logged (`CONFIG_Q20_INPUT_LOG`); the kernel of
  `q20_android_defconfig` has no such log.
- `androidboot.verifiedbootstate=orange` stays, and with it init accepts the properties of
  a debug ramdisk. The ramdisk `android/ramdisk/mk-q20-ramdisk.py` makes by default is the
  plain ramdisk; `--debug` makes the debug ramdisk of the dev flavour, which turns on adb
  without authorisation.
- It has no effect when no Android ramdisk is in the bundle and the kernel is the test
  configuration (`q20_android_test_defconfig`): the `/init` built into that kernel opens a
  shell on the USB serial port by itself unless the command line has `q20init.usb=off`.

The image decides part of what a switch may do. A `standard` image
(`devices/classic/android/flavours.json`) ignores `androidboot.q20.usb=acm` and
`androidboot.q20.logkmsg=1`: the USB root shell and the logcat copy start only in a `dev`
image. `tools/release/assemble.py` refuses a `standard` release whose command line has either
of them, a `debug` word in `q20_touch=` or `q20_tpad=`, or `q20_wdt_max=0`. `default.json` still
has `androidboot.q20.logkmsg=1` and `q20_wdt_max=0`, so a `standard` release needs a boot
configuration with those changed; none has been written yet.

`default.json` has not been run on a phone yet, and neither has the kernel of
`q20_android_defconfig` with the Classic's drivers. Every recorded boot used the test kernel and
the command line of `development.json` with three more words: `q20_touch=on,debug`,
`q20_tpad=on,debug` and `q20_clkmeas=on`. The two `debug` words only log input events, which
only the test kernel can do; `q20_clkmeas=on` has no effect next to `q20_mmfab=`, which makes
the same `/proc` file.

## Kernel command-line switches

Switches named `q20_*`, `board_q20_*` and `kgsl.*` are read by the kernel
(`kernel/msm8960/patches`); `androidboot.X=Y` becomes the Android property `ro.boot.X` and
is acted on by init (`devices/classic/android/device/rootdir/etc/init.classic*.rc`). Every
`q20_*` feature is off when its switch is absent, unless noted.

### Switches that weaken security, safety or privacy

| Switch | What it does | What it weakens |
|---|---|---|
| `androidboot.q20.usb=acm` (only in `development.json`) | The USB port becomes a serial port (CDC ACM) instead of adb/MTP, and init runs a shell on it as root, restarted whenever it exits. `dev` images only; a `standard` image ignores the switch | **Root shell without any authentication** for whoever connects a USB cable, also before `/data` is mounted and while the screen is locked |
| `androidboot.selinux=permissive` | SELinux logs denials and blocks nothing (honoured on userdebug builds) | Mandatory access control is off |
| `androidboot.verifiedbootstate=orange` | Reports the device as unlocked. Nothing verifies the images on this phone. Init then also accepts the debug properties of a debug ramdisk (`android/ramdisk/mk-q20-ramdisk.py`) | No verified boot; enables the debug ramdisk's weakenings |
| `androidboot.q20.data=sd` | `/data` is partition 4 of the microSD card (formatted on first use when its first 4 KiB are zero). `ram` would use a tmpfs | User data is **not encrypted**, on a removable card |
| `q20_sd=rw` | Registers the microSD slot and allows writes. Accepted: `off`, `on` (read-only), `debug`, `rw`, `rw-debug` | The whole card is writable from Linux, including the first partition that BB10 uses |
| `q20_wdt_max=0` | The kernel pets the AP watchdog without a time limit. With a number N the pets stop after N seconds and the watchdog returns the phone to BB10 | A hung Android whose kernel timers still run is never reset; only a kernel that stops entirely is |
| `q20_kbd=full` | Keyboard, power key and side keys. Accepted: `off`, `ro`, `on`, `full` | With the test kernel only (`CONFIG_Q20_INPUT_LOG`): the first key events after boot are printed to the kernel log (which lands in the preserved RAM console); may include a passcode |
| `q20_touch=on` | Touch screen. A further word `debug` (not in these files) prints the coordinates of the first contacts; only the test kernel has that log, and `make-atags.py` refuses the word for another kernel | With the test kernel: the first touch reports in the kernel log, and with `debug` touch coordinates (possibly lock-screen input) |
| `q20_tpad=on` | Optical trackpad. `debug` (not in these files) prints the first motion reports, test kernel only | Minor, test kernel only: relative movement in the kernel log |
| `androidboot.q20.logkmsg=1` | A root service copies selected logcat lines (boot progress, runtime errors, fatal messages) into the kernel log. `dev` images only; a `standard` image ignores the switch | App crash traces end up in the kernel log and the RAM console; one more long-running root process |
| `ignore_loglevel` | Standard kernel switch: every kernel message reaches the consoles | Nothing by itself; makes the lines above more complete |
| `q20_charge=on` (test kernel only) | Linux starts and stops charging with BB10's register values (see "Charging") | Charging is supervised by Linux code instead of BB10's battery manager: the end of charge, the temperature rows (and their 425 mA current) and the timeout are software. The PM8922's hardware limits as BB10 left them (4.35 V, at most 1075 mA, its battery temperature comparators, its 8 h timer) still apply |

For a phone in daily use, start from `default.json` with the kernel of
`q20_android_defconfig`, and at least drop `androidboot.q20.logkmsg` and set `q20_wdt_max` to a
finite value together with `androidboot.q20.wdtguard=1`. SELinux enforcing, encryption of
`/data` and verified boot are not available in this port yet.

### Handoff, watchdogs and logging

| Switch | What it does |
|---|---|
| `q20_smp=boot` | Releases the parked core (the second CPU core) from its stub during kernel start-up. Accepted: `off`, `manual`, `boot`. Needs `q20_park=`, which is appended when the boot bundle is made |
| `q20_tz=pet` | The kernel keeps petting the TrustZone watchdog that BB10 used to feed; TrustZone resets the phone about ten minutes after the last pet and this watchdog cannot be turned off. Default `pet`; `off` leaves it alone |
| `q20_wdt=takeover` | The kernel reprograms the AP watchdog and pets it from a timer. `deadman` would never pet it, so the phone returns to BB10 when it expires |
| `q20_tft=pet` | Pets the PMIC watchdog, which would otherwise reset the phone under a minute after the handoff. Accepted: `leave`, `pet`, `off`, `none` |
| `q20_ramcon=0x40000@0xBFF3B000` | Size and physical address of the persistent kernel log (RAM console) in preserved memory. It survives a reset and can be read from BB10. `make-atags.py` rewrites this value from `trace_object` |
| `androidboot.q20.wdtguard=` | Not in `development.json` (default `1`): starts a service that reboots cleanly shortly before the `q20_wdt_max` deadline. With `q20_wdt_max=0` there is no deadline and it has nothing to do |

### Storage and connectivity

| Switch | What it does |
|---|---|
| `q20_sd_dma=on` | microSD transfers use the controller's DMA path, falling back to programmed I/O on failure |
| `q20_wifi=on` | Powers and registers the Wi-Fi chip (SDIO). Accepted: `off`, `on`, `debug` |
| `q20_bt=on` | Registers the Bluetooth UART and its rfkill switch |

`q20_bt=on` is required by every image that has the Bluetooth HAL (the default):
`tools/release/assemble.py` refuses a release whose images carry `ro.vendor.q20.bluetooth=1` (or
the HAL in the build record) while the last `q20_bt=` word of the command line is not
`on`/`on,…`.

### Display and graphics

| Switch | What it does |
|---|---|
| `q20_fb=takeover` | Takes over the panel as BB10 left it (no panel reset), draws the boot picture and creates the framebuffer device. Accepted: `off`, `takeover`, `reinit`, `snap`, `manual` |
| `fbcon=map:9` | Standard kernel switch: maps the text console to a framebuffer that does not exist, so that it never draws over the screen |
| `q20_gpu=kgsl` | Brings up the Adreno 225 and registers the kgsl and ION devices. Accepted: `off`, `probe`, `kgsl`, `manual` |
| `q20_gpu_mhz=192` | GPU core clock of 192 MHz instead of 128 MHz, only when the core voltage reads high enough |
| `kgsl.mmutype=gpummu` | The GPU uses its own MMU instead of the IOMMU |
| `kgsl.perprocess=1` | One GPU page table per process instead of one shared by all (stronger isolation) |
| `board_q20_display.flip=4` | Reserves four scan-out buffers so that the composer can page-flip instead of copying |
| `q20_mmfab=76800` | Requests 76.8 MHz for the multimedia bus clock at boot; without it the display and the GPU reach memory through a bus at 3.375 MHz. It also makes the root-only `/proc/q20_clk`, with which clocks can be measured (`q20_clkmeas=on` makes that file alone) |
| `q20_bl=on` | Display backlight control |
| `androidboot.q20.gfx=adreno` | Renderer: `sw` (software, the default), `sw-ion`, or `adreno` (GPU; needs the driver described in `devices/classic/android/graphics`). Use `sw` with an image built without that driver |
| `androidboot.q20.fps=60` | Refresh rate the graphics HAL reports (10 to 60) |
| `androidboot.q20.headless=1` | boot without the display services (absent or `0`: with them; the development line leaves it out) |
| `androidboot.q20.bootanim=1` | Shows the boot animation |

### Audio (test kernel only)

| Switch | What it does |
|---|---|
| `q20_audio=state` | Logs the audio clocks, the codec's pins and rails and PM GPIO 18 and 34, and the SLIMbus manager's registers while its clock runs. Reads only. Needs `CONFIG_Q20_AUDIO_PROBE` (test configuration) |
| `q20_audio=probe` | The same, then brings up the SLIMbus manager, resets the codec through PM GPIO 34 (`,noreset` leaves it) and lets the codec core driver read the WCD9310's ID. No sound card |
| `q20_audio=play` | Speaker playback through the audio DSP BB10 left running: adopts its shared-memory channel, wakes the SLIMbus, resets and binds the codec and registers the sound card `q20-classic-snd` with every gain at its lowest. Needs `CONFIG_Q20_AUDIO_PLAY` (test configuration) |
| `,pll4vote` | With `play`: holds the applications processor's vote for PLL4, the SLIMbus clock's source. Without it the bus stops when the DSP goes idle and codec access times out |
| `,rebootbus` | With `play`: switches the SLIMbus component off before the controller's probe, so the framer boots the bus anew and the codec enumerates again |
| `,adoptsat` | With `play`: serves the DSP's SLIMbus satellite at the logical address BB10 gave it (it never reports present again); without it the DSP cannot start its output port |
| `,slimlog` | With `play`: logs every SLIMbus manager message and the PLL4 state. For debugging only |
| `q20_audio_amp=pm:18` | The speaker amplifier's enable, PM8921 GPIO 18 (active high). The card switches it with the speaker path (on after the line-out amplifiers, off before them); `/sys/kernel/q20_audio/amp` switches it by hand for tests. Without it nothing switches the amplifier and the speaker stays silent |
| `q20_audio_voice=on` | The voice of circuit-switched calls through the audio DSP (default off): the DSP's voice services take the commands of such a call, through the card's two AFE ports alone, and the card gets PCM device 3 (`CS-Voice`). Needs `q20_audio=play` and `CONFIG_SND_SOC_VOICE` (test configuration). The `standard` flavour refuses the word |

`development.json` carries `q20_audio=play,pll4vote,rebootbus,adoptsat q20_audio_amp=pm:18 q20_audio_voice=on`,
so a `dev` image's test kernel brings up the speaker at boot and opens the voice front end; `default.json` has no audio switch, and the release
kernel has none of these options. On the phone, with those words, the speaker plays at 16 and 48 kHz
without a pop (44.1 kHz still underruns). `dev` images carry the CAF audio HAL for this card
(`Q20_AUDIO_HAL=caf`, `devices/classic/android/device/audio/`), which opens it at 48 kHz only;
`standard` images keep the stub HAL (issue #63).
[`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md),
"Finding the audio codec", says what the kernel reads and writes.

### CPU idle (test kernel only)

`development.json` carries `q20_idle=wfi`; `default.json` has no idle word, and without one the idle
loop spins as before. The words need `CONFIG_Q20_IDLE` (test configuration); `make-atags.py` refuses
`survey` and `wfi` for another kernel. On the phone, `wfi` has run with the development command line:
the cores were idle about 90 % of the time, the phone ran cooler, and the AP, PMIC and TrustZone
watchdogs were all served as before.

| Switch | What it does |
|---|---|
| `q20_idle=spin` | The default: nothing is read and the idle loop spins (both cores stay busy at the clock BB10 left) |
| `q20_idle=survey` | Early in the boot, reads and logs the power controllers (SAW2: SPM state and sequence memory) of both cores and the L2, and the TLMM registers of GPIO 104 and of the direct-connect slots. Reads only; the idle loop keeps spinning. Creates `/proc/q20_idle` |
| `q20_idle=wfi` | The same, then lets the idle loop wait for interrupts (WFI). It refuses, and the loop keeps spinning, unless each core's SPM is off or starts at the clock-gating sequence and the L2's SPM is off |

`/proc/q20_idle` (root) shows WFI entries per CPU, the AP watchdog's pet count and the registers;
`echo wfi`, `echo spin` switch at run time and `echo gpio` samples GPIO 104 for 10 s. A finite
`q20_wdt_max` is advised when trying a kernel with new idle code. `hlt` on the command line still turns WFI on without
any check. [`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md), "WFI in the idle loop",
says what the kernel reads and writes.

### Torch (test kernel only)

`development.json` carries `q20_torch=on`; `default.json` does not. The word needs `CONFIG_Q20_TORCH`
(test configuration); `make-atags.py` refuses `on` for another kernel. On the phone the torch has run
(patches 0096-0099): the LED lit at the brightness of BB10's torch and switched on and off cleanly, but
it went dark after about 22 s, when the chip's one-shot timer ended the event; the re-trigger of patch
0099 did not restart that timer. Patch 0106 (not run on a phone yet) keeps BB10's setting, no chip
timer, so the torch stays on until `limit_s` or an off, and switches the chip's supply (LVS4) off at a
kernel panic. A `dev` image switches the torch from the flashlight tile of
Quick Settings through its camera HAL (`devices/classic/android/device/camera/`).

| Switch | What it does |
|---|---|
| `q20_torch=off` | The default: nothing is read or written |
| `q20_torch=on` | Brings up the GSBI8 I2C bus (only when it is found as BB10 left it) and offers the torch as `/sys/class/leds/torch`: 101.6 mA, BB10's level, off by itself after `limit_s` seconds (at most 300), on suspend, reboot and power off, and through LVS4 at a kernel panic. A hang without a panic leaves it on until the phone resets. Reads only until the first switch-on. Needs `q20_batt=on` and `q20_thermal=ro` or `on`: without their readings every switch-on is refused |

`/proc/q20_torch` (root) shows the state and the chip's registers.
[`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md), "Torch through the MAX77387",
says what the kernel reads and writes.

### Camera power and ID probe (test kernel only)

The word needs `CONFIG_Q20_CAMERA_PROBE` (test configuration); `make-atags.py` refuses `on` for another
kernel. Not run on a phone yet. At boot it powers nothing; a camera is powered only by a root write to
`/proc/q20_cam`, for well under a second, and powered down again.

| Switch | What it does |
|---|---|
| `q20_cam=off` | The default: nothing is read or written |
| `q20_cam=on` | Brings up the camera I2C bus (GSBI4, only when it is found as BB10 left it), reads the camera pins, camera clocks and the state of the camera rails, and creates `/proc/q20_cam`. `echo probe rear` or `echo probe front` to that file powers one camera in BB10's order (1.8 V switch, RPM requests for L16 and, rear, L12 with BB10's values, 16 MHz clock, reset), reads the sensor's ID and powers it down; refused unless everything is found as BB10 leaves it with the cameras closed |

`cat /proc/q20_cam` shows the last probe with every step, and the state at boot.
[`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md), "Camera power and sensor ID probe",
says what the kernel reads and writes.

| `q20_cam=v4l2` | Everything of `on`, plus camera capture: two V4L2 capture nodes (`q20-rear`, `q20-front`) for the camera HAL and the test node `/proc/q20_cam_cap`. Needs `CONFIG_Q20_CAMERA_CAPTURE` (`make-atags.py` refuses it for another kernel). Nothing is powered at boot; the first open of the rear node powers the rear camera for about 20 ms to read which sensor is fitted |
| `q20_cam=v4l2,pll2` | The same with BB10's clock rates, which need PLL2 (started for a stream while a camera is held, with BB10's values found at boot, and stopped after it; PLL8 alone when PLL2 is found in use). The development line's choice |

Still pictures at full resolution need more contiguous memory than the default 16 MiB CMA area:
`cma=64M` on the command line. [`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md),
"Camera capture", says what the kernel reads and writes.

### CPU clock and screen-off polls (test kernel only)

The words need `CONFIG_Q20_CPUFREQ_MUX` and `CONFIG_Q20_SCREENOFF` (test configuration);
`make-atags.py` refuses `on` for another kernel. Not run on a phone yet. `development.json` carries
`q20_cpufreq=on q20_screenoff=on` (and `q20_cam=on`, above): they only prepare at boot; the clock
switch and the camera power-up happen only when written to their `/proc` files.

| Switch | What it does |
|---|---|
| `q20_cpufreq=off`, `q20_screenoff=off` | The defaults: nothing is read, written or changed |
| `q20_cpufreq=on` | Creates `/proc/q20_cpufreq`; the cores stay at 1512 MHz. `echo 384`, `756` or `1512` to that file moves both cores to that clock by their clock multiplexers alone (no voltage change), after checking that the clock sources are as BB10 left them |
| `q20_screenoff=on` | While the screen is off (backlight 0): the keypad, display refresh, holster, USB watch, temperature and battery polls run less often; the power key is still read every 40 ms and wakes the screen as before. `/proc/q20_screenoff` shows the state |
| `q20_standby=mmfab` (or `panel`, `on` for both, comma separated) | Needs `q20_screenoff=on` and `CONFIG_Q20_STANDBY`. While the screen is off: `mmfab` sets the multimedia bus request of `q20_mmfab=` to 0 while the GPU sleeps and no camera is held, and restores it before the GPU wakes, before a camera powers up and when the screen comes on; `panel` sends Display Off and, when the screen comes on, one frame and Display On. The development line has `mmfab` only. A part that fails switches itself off; `echo mmfab=off > /proc/q20_standby` does it by hand, `echo panel=on` switches the panel part on for a test. The `gpu` part of the first version is gone (it hung the GPU on the phone): a value that names it is refused |

[`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md), "Krait clock switch", "Slower
polls while the screen is blanked" and "Standby while blanked", say what the kernel reads and
writes.

### Modem (test kernel only)

| Switch | Meaning |
|---|---|
| `q20_modem=data` (or `off`, `cntl`, `dataearly`) | Needs `CONFIG_Q20_MODEM`. `cntl`: `/dev/smdcntl0-9`, the QMUX control channels BB10 left open, adopted at their first open; only QMI requests of the kernel's allow-list pass (no voice, SMS, operating mode, SIM PIN or profile writes, except what `q20_modem_allow=` adds). `data`: and `rmnet0` on the A2 BAM-DMUX channel BB10's packet data call uses, taken over at its first `up`, and `rmnet1` on channel 1 for a second call started on `/dev/smdcntl1` (its downlink arrives on `rmnet0`); `dataearly` takes it over during boot. `cat /proc/q20_modem` shows the channels, the A2 state and counters. With any value but `off`, `/dev/mem` refuses the modem's shared memory, its interrupt register page and the A2 BAM (tools that read them need `q20_modem=off`). The development line has `data` |
| `q20_modem_allow=wms,voice` (or `off`, the default; words `wms`, `voice`, `mode`, `ims`, comma-separated) | Needs a `q20_modem=` other than `off`. Adds messages to the kernel's QMI allow-list: `wms` the RIL's SMS messages, `voice` its call control (`ril-dev.prop` switches both on in the RIL), `mode` NAS set system selection preference (the mode preference only, until the modem's next power cycle) and DMS set operating mode (low power or online only), for radio tests with `qmi-query mode` and `radio`. The modem keeps neither `mode` setting after its next start. `ims` UIM authenticate, USIM and IMS AKA contexts only, and a non-persistent IMS profile (WDS create profile with persistent = 0 only; modify, with the PDP type, APN, P-CSCF request via PCO and IM CN flag only, and delete only for a profile the same open file created; the modem drops it at its next start, and its stored profiles are never changed), for IMS registration tests with `qmi-query data -I` and `ims-reg`. A request that repeats a TLV type is always refused. The development line does not carry the word |

### Charging (test kernel only)

| Switch | What it does |
|---|---|
| `q20_charge=off` | The default: Linux starts no charge. After a replug below full the phone says "Not charging" (BB10 left the charger switched off) |
| `q20_charge=on` | Needs `q20_batt=on,rt,adc` (in place of `on,rt`), `q20_chg=leave` and `CONFIG_Q20_CHARGE`. Starts a charge with USB in, the battery at 6-53 C and the cell below 4.29 V (3.94 V above 42 C), and stops it at the end of charge, outside that range, after 8 hours or on any error (then until reboot), with BB10's register values only: 1075 mA at 18-42 C, 425 mA below and above (BB10's own rows; back to 1075 mA at every stop), and BB10's two start/stop writes. `cat /proc/q20_charge` shows the state; `echo stop > /proc/q20_charge` stops it until reboot |

[`kernel/msm8960/README.md`](../../../kernel/msm8960/README.md), "Charging the way BB10 does",
lists the conditions and the writes.

### Input, sensors, power

| Switch | What it does |
|---|---|
| `q20_kbl=auto` | Keyboard backlight: on with a key press or screen-on, off a few seconds later. Accepted: `off`, `auto`, `hal` |
| `q20_vib=on` | Vibrator |
| `q20_sensors=on` | Accelerometer, gyroscope, magnetometer, light and proximity sensors, holster switch. Accepted: `off`, `probe`, `on` |
| `q20_batt=on,rt` | Battery gauge and charger status (read-only), with a shutdown request when the cell stays below its low-voltage limit; `rt` adds the charger's live status |
| `q20_thermal=on` | Shutdown and emergency restart on over-temperature of the SoC or the battery |
| `q20_rail_pmic=on` | Reads one PMIC regulator setting, used for the 192 MHz GPU clock check |
| `androidboot.q20.pwrkey=sleep` | The power key turns the screen off and locks; without it the key only wakes the screen |
| `androidboot.q20.stayon=0` | Normal screen time-out. Without the switch a `dev` image keeps the screen on while powered (`1`) and a `standard` image leaves the user's setting alone (`keep`) |

### Android identity and set-up

| Switch | What it does |
|---|---|
| `androidboot.hardware=classic` | Selects `init.classic.rc`, `fstab.classic` and the HAL variants |
| `androidboot.serialno=Q20LINEAGE` | A fixed placeholder serial number (also the USB serial string), the same on every phone |
| `androidboot.q20.suw=run` | Lets the set-up wizard run. Without the switch a `dev` image skips it (`skip` marks the device as provisioned) and a `standard` image runs it |

The descriptions were written from the code that parses each switch. `ignore_loglevel`,
`fbcon=` and the default of `kgsl.mmutype` are standard kernel behaviour and were not
re-read.
