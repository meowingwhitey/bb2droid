#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Check the final configuration of a kernel built for Android (runs on the host, no Docker needed).

    kernel/msm8960/check-android-config.py [OUT_NAME or path to out/<name>]    default q20_android_defconfig
    kernel/msm8960/check-android-config.py --test [OUT_NAME or path]           default q20_android_test_defconfig

Reads only kernel.config (the final .config) and System.map that build.sh leaves in out/<name>/.
It checks three things.

  A. Does this build contain what Android 12L (LineageOS 19.1) needs from a 3.4 kernel?
     The table below lists each requirement with the reason for it.
       required    = without it init, zygote, servicemanager or lmkd dies (a failure gives exit code 1)
       recommended = without it some function is missing but the system still boots (a failure does
                     not affect the exit code)
     Features that have no configuration symbol (system call backports and the like) are checked
     through their symbols in System.map.
  B. Are the forbidden items off: eMMC (SDCC1), code that writes to IMEM (download mode cookie, dump
     table), the PM8921 charger, PMIC core and regulators, what enabling USB could drag in (host
     mode, the CXO vote that calls the RPM), and the GPU microcode a225p5_pm4.fw built in (no licence
     allows passing it on).
     The MMC core and the SDCC host driver themselves are not forbidden (Wi-Fi uses SDCC4, the microSD
     slot SDCC3). Only SDCC1 is forbidden: CONFIG_MMC_MSM_SDC1_SUPPORT must be off, and the only SD
     controller devices must be the board's q20_sdc4_device and q20_sdc3_device. That no resource
     carrying the SDCC1 address (0x12400000) is referenced anywhere is checked on vmlinux by item 3 of
     check-image.py --android.
     SSBI (the PMIC bus) is not forbidden either (the TFT watchdog uses 0x2B1, and the microSD, input,
     battery and vibrator code read or write their few registers through it). pm8921-core and the
     drivers below it stay forbidden.
  C. Are the test aids of q20_android_test_defconfig off: the built-in initramfs (its /init opens a
     root shell on the USB serial port), /dev/mem, the input event log, user.* attributes on tmpfs, the
     codec probe over SLIMbus, WFI after the SPM check (q20_idle=), the torch on GSBI8 (q20_torch=), the
     camera power and ID probe (q20_cam=), the Krait clock switch (q20_cpufreq=), slower polls while
     blanked (q20_screenoff=); and
     is the kernel log restricted. With --test these items are only listed, as the differences the
     test configuration has on purpose.

The static check of whether the kernel is safe to put on the phone (addresses, call graph, zImage) is
check-image.py --android. Both must pass.
This script looks only at build outputs. It is not a result from the phone or from QEMU.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

fails = 0
soft = 0

REQ = 'required'
REC = 'recommended'
FORBID = 'forbidden'
NOTE = '%-11s %-7s ' % ('note', '')


def row(grade, res, what, note=''):
    global fails, soft
    if res != 'OK':
        if grade in (REQ, FORBID):
            fails += 1
        else:
            soft += 1
    print('%-11s %-7s %-46s %s' % (grade, res, what, note))


def read_config(path):
    d = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            m = re.match(r'^(CONFIG_[A-Za-z0-9_]+)=(.*)$', line.rstrip('\n'))
            if m:
                d[m.group(1)] = m.group(2)
    return d


def read_symbols(path):
    syms = set()
    with open(path, encoding='ascii', errors='replace') as f:
        for line in f:
            p = line.split()
            if len(p) == 3:
                syms.add(p[2])
    return syms


# ---------------------------------------------------------------- A. Requirements
# (grade, kind, name, expected, description)
#   kind 'cfg': expected is 'y' | 'n' | a regular expression (matched against the whole value)
#   kind 'sym': the symbol must be present in System.map (expected is not used)
REQUIRED = [
    ('## binder'),
    (REQ, 'cfg', 'ANDROID_BINDER_IPC', 'y', 'servicemanager, hwservicemanager, vndservicemanager'),
    (REQ, 'cfg', 'ANDROID_BINDER_DEVICES', r'^"binder,hwbinder,vndbinder"$', 'the three devices (3.4 has no binderfs)'),
    (REQ, 'cfg', 'ANDROID_BINDER_IPC_32BIT', 'n', '64-bit interface (protocol 8). Pairs with BoardConfig TARGET_USES_64_BIT_BINDER'),
    (REQ, 'sym', 'binder_alloc_mmap_handler', None, 'binder with the separate binder_alloc (4.x backport)'),
    (REQ, 'cfg', 'ASHMEM', 'y', '/dev/ashmem (libcutils, ART)'),
    ('## items whose absence makes init die with LOG(FATAL)'),
    (REQ, 'sym', 'mmap_rnd_bits', None, 'vm.mmap_rnd_bits (init security.cpp)'),
    (REQ, 'cfg', 'ARCH_MMAP_RND_BITS_MAX', r'^(1[6-9]|[2-9][0-9])$', 'init writes 16 on arm'),
    (REQ, 'sym', 'kptr_restrict', None, 'kernel.kptr_restrict (init security.cpp)'),
    (REQ, 'cfg', 'SECURITY_SELINUX', 'y', 'failing to load the policy is FATAL'),
    (REQ, 'cfg', 'DEFAULT_SECURITY', r'^"selinux"$', ''),
    (REQ, 'cfg', 'AUDIT', 'y', 'required by SELinux'),
    (REQ, 'cfg', 'SECURITY_SELINUX_POLICYDB_VERSION_MAX', 'n', 'do not lower the policy version limit of 30'),
    (REQ, 'cfg', 'NAMESPACES', 'y', 'mount namespace (mount_namespace.cpp)'),
    (REQ, 'sym', 'mntns_operations', None, '/proc/<pid>/ns/mnt'),
    (REQ, 'sym', 'sys_setns', None, ''),
    (REQ, 'cfg', 'BLK_DEV_INITRD', 'y', 'ramdisk'),
    (REQ, 'cfg', 'RD_GZIP', 'y', 'gzip ramdisk (BoardConfig default)'),
    (REQ, 'cfg', 'TMPFS', 'y', '/dev, /mnt, /apex'),
    (REQ, 'cfg', 'PROC_FS', 'y', ''),
    (REQ, 'cfg', 'SYSFS', 'y', ''),
    (REQ, 'cfg', 'EPOLL', 'y', ''),
    (REQ, 'cfg', 'SIGNALFD', 'y', 'SIGCHLD handling in init'),
    (REQ, 'cfg', 'TIMERFD', 'y', ''),
    (REQ, 'cfg', 'EVENTFD', 'y', ''),
    (REQ, 'cfg', 'INOTIFY_USER', 'y', ''),
    (REQ, 'cfg', 'FUTEX', 'y', ''),
    (REQ, 'cfg', 'UNIX', 'y', 'property service, sockets'),
    ('## zygote, bionic'),
    (REQ, 'cfg', 'SECCOMP', 'y', ''),
    (REQ, 'cfg', 'SECCOMP_FILTER', 'y', 'a failing bionic install_filter is FATAL (applied when SELinux is enforcing)'),
    (REQ, 'sym', 'sys_seccomp', None, 'seccomp(2) + TSYNC'),
    (REQ, 'cfg', 'OABI_COMPAT', 'n', 'when on, SECCOMP_FILTER cannot be used on ARM'),
    (REQ, 'cfg', 'AEABI', 'y', ''),
    (REQ, 'cfg', 'VFP', 'y', ''),
    (REQ, 'cfg', 'NEON', 'y', 'armeabi-v7a + NEON build'),
    (REQ, 'cfg', 'SWP_EMULATE', 'y', 'the old swp instruction on ARMv7 SMP cores'),
    (REC, 'sym', 'sys_memfd_create', None, 'memfd (ART and libcutils use it when present, ashmem otherwise)'),
    (REC, 'sym', 'sys_getrandom', None, 'without it bionic falls back to /dev/urandom'),
    ('## lmkd (critical service)'),
    (REQ, 'cfg', 'ANDROID_LOW_MEMORY_KILLER', 'y', 'there is no PSI, so the minfree interface of the in-kernel LMK must exist'),
    (REC, 'cfg', 'MEMCG', 'y', 'vmpressure path'),
    ('## cgroup'),
    (REQ, 'cfg', 'CGROUPS', 'y', ''),
    (REC, 'cfg', 'CGROUP_SCHED', 'y', 'cpuctl'),
    (REC, 'cfg', 'FAIR_GROUP_SCHED', 'y', 'cpu.shares'),
    (REC, 'cfg', 'CGROUP_FREEZER', 'y', ''),
    (REC, 'cfg', 'CGROUP_CPUACCT', 'y', ''),
    (REC, 'cfg', 'RT_GROUP_SCHED', 'n', 'when on, SCHED_FIFO in cpuctl child groups gets EPERM (audio, SurfaceFlinger)'),
    ('## file systems'),
    (REQ, 'cfg', 'EXT4_FS', 'y', 'system, vendor, userdata'),
    (REQ, 'cfg', 'EXT4_FS_SECURITY', 'y', 'SELinux labels'),
    (REQ, 'cfg', 'FUSE_FS', 'y', 'Android 11+ /storage/emulated'),
    (REC, 'cfg', 'F2FS_FS', 'y', 'when userdata is f2fs'),
    (REC, 'cfg', 'F2FS_FS_SECURITY', 'y', ''),
    (REC, 'cfg', 'QUOTA', 'y', 'installd statistics'),
    (REC, 'cfg', 'ZRAM', 'y', ''),
    (REC, 'cfg', 'BLK_DEV_LOOP', 'y', 'APEX (when not flattened), adb remount'),
    (REC, 'cfg', 'BLK_DEV_DM', 'y', ''),
    ('## network (the paths of a kernel without eBPF)'),
    (REQ, 'cfg', 'INET', 'y', ''),
    (REQ, 'cfg', 'IPV6', 'y', ''),
    (REC, 'cfg', 'NETFILTER_XT_MATCH_QTAGUID', 'y', 'traffic accounting instead of eBPF'),
    (REC, 'cfg', 'NETFILTER_XT_MATCH_QUOTA2', 'y', ''),
    (REC, 'cfg', 'NETFILTER_XT_TARGET_IDLETIMER', 'y', ''),
    (REC, 'cfg', 'INET_DIAG_DESTROY', 'y', 'SOCK_DESTROY'),
    (REC, 'cfg', 'IP_MULTIPLE_TABLES', 'y', 'policy routing'),
    (REC, 'cfg', 'IPV6_MULTIPLE_TABLES', 'y', ''),
    (REC, 'cfg', 'TUN', 'y', 'VPN'),
    ('## framework'),
    (REC, 'cfg', 'ION', 'y', 'gralloc'),
    (REC, 'cfg', 'SW_SYNC', 'y', ''),
    (REC, 'cfg', 'UID_CPUTIME', 'y', '/proc/uid_cputime (battery statistics). Depends on PROFILING'),
    (REC, 'cfg', 'PM_WAKELOCKS', 'y', '/sys/power/wake_lock'),
    (REC, 'cfg', 'PM_AUTOSLEEP', 'y', ''),
    (REC, 'cfg', 'INPUT_EVDEV', 'y', ''),
    (REC, 'cfg', 'INPUT_UINPUT', 'y', ''),
    (REC, 'cfg', 'IKCONFIG_PROC', 'y', '/proc/config.gz (tells on the phone which configuration the kernel has)'),
    ('## USB (adb)'),
    (REC, 'cfg', 'USB_G_ANDROID', 'y', 'android gadget (sysfs). 3.4 has no configfs gadget'),
    (REC, 'sym', 'ffs_function_init', None, 'FunctionFS of the android gadget (adb)'),
    (REC, 'sym', 'acm_function_bind_config', None, 'CDC ACM'),
    (REC, 'sym', 'rndis_function_init', None, 'RNDIS'),
    (REC, 'cfg', 'Q20_USB', 'y', 'HS-USB device registration (board-q20-usb.c)'),
    (REC, 'cfg', 'Q20_STAY_AWAKE', 'y', 'blocks entry into suspend (board-q20-awake.c)'),
    ('## PMIC TFT watchdog'),
    (REC, 'cfg', 'MSM_SSBI', 'y', 'PMIC arbiter SSBI. The only slave is q20-tft-wdt'),
    (REC, 'cfg', 'Q20_TFT_WDT', 'y', 'SSBI 0x2B1 (board-q20-tft.c). With the default q20_tft=leave it writes nothing'),
    (REC, 'sym', 'q20_tft_probe', None, ''),
    ('## TrustZone watchdog pet'),
    (REC, 'cfg', 'Q20_TZ_WDT', 'y', 'pets the TZ watchdog in place of the stock bide (board-q20-tzwdt.c). Sends only with q20_park= and a Q20Z block'),
    (REC, 'cfg', 'CRYPTO_SHA256', 'y', 'SHA-256 of the pet token (sha256-generic)'),
    (REC, 'sym', 'q20_tz_smc', None, ''),
    ('## Wi-Fi: BCM4334, SDCC4'),
    (REC, 'cfg', 'MMC', 'y', 'SDIO'),
    (REC, 'cfg', 'MMC_MSM', 'y', 'SDCC host driver. The only controller registered is SDCC4'),
    (REC, 'cfg', 'MMC_CLKGATE', 'y', 'msm_sdcc.c calls mmc_host_may_gate_card() unconditionally'),
    (REC, 'cfg', 'CFG80211', 'y', 'wificond, wpa_supplicant (nl80211)'),
    (REC, 'cfg', 'BCMDHD', 'y', 'built in (not a module): the sysfs name is /sys/module/bcmdhd'),
    (REC, 'cfg', 'BCMDHD_SW_OOB', 'y', 'software OOB, the same as the stock NVRAM (sd_gpout=4, sd_oobonly=1)'),
    (REC, 'cfg', 'DHD_USE_SCHED_SCAN', 'n', 'the stock firmware has no pno'),
    (REC, 'cfg', 'Q20_WIFI', 'y', 'SDCC4 + bcmdhd_wlan registration (board-q20-wifi.c)'),
    (REC, 'cfg', 'Q20_TLMM', 'y', 'GPIO chip, TLMM summary interrupt, gpiomux (board-q20-tlmm.c)'),
    (REC, 'sym', 'q20_wifi_init', None, ''),
    (REC, 'sym', 'dhd_module_init', None, ''),
    (REC, 'sym', 'dhd_enable_oob_intr', None, 'software OOB path'),
    ('## the Classic: Android runs from the microSD card, on the panel, with the keyboard and touch screen'),
    (REQ, 'cfg', 'Q20_SD', 'y', 'microSD on SDCC3 (board-q20-sd.c): system, vendor and data are on the card'),
    (REQ, 'cfg', 'MMC_BLOCK', 'y', '/dev/block/mmcblk0'),
    (REQ, 'sym', 'q20_sdc3_device', None, ''),
    (REC, 'cfg', 'MMC_MSM_SPS_SUPPORT', 'y', 'BAM/DML transfers of the microSD (q20_sd_dma=on)'),
    (REC, 'cfg', 'SPS', 'y', ''),
    (REQ, 'cfg', 'FB', 'y', '/dev/graphics/fb0'),
    (REQ, 'cfg', 'Q20_FB', 'y', 'the panel as BB10 left it (board-q20-display.c, q20_fb=takeover)'),
    (REQ, 'cfg', 'Q20_INPUT', 'y', 'keyboard, touch screen, trackpad, backlights (board-q20-input.c)'),
    (REQ, 'cfg', 'I2C_QUP', 'y', 'the I2C buses of the touch screen, trackpad, gauge and sensors'),
    (REC, 'cfg', 'Q20_SMP', 'y', 'the second core (platsmp-q20.c, q20_smp=boot)'),
    (REC, 'cfg', 'Q20_GPU', 'y', 'Adreno 225 (board-q20-gpu.c, q20_gpu=kgsl). Without it only androidboot.q20.gfx=sw works'),
    (REC, 'cfg', 'MSM_KGSL', 'y', '/dev/kgsl-3d0 for the Adreno user-space driver'),
    (REC, 'cfg', 'EXTRA_FIRMWARE', r'^".*a225_pm4\.fw.*"$', 'the GPU microcode is built in (the Android images do not carry it)'),
    (REC, 'cfg', 'Q20_CLK_MEASURE', 'y', 'q20_mmfab=: the multimedia fabric clock the display and the GPU need'),
    (REC, 'cfg', 'Q20_BATT', 'y', 'battery gauge, charger state, thermal shutdown (board-q20-batt.c)'),
    (REC, 'cfg', 'Q20_VIB', 'y', 'vibrator (board-q20-vib.c)'),
    (REC, 'cfg', 'Q20_SENSORS', 'y', 'accelerometer, gyroscope, magnetometer, light, proximity, holster (board-q20-sensors.c)'),
    (REC, 'cfg', 'Q20_BT', 'y', 'Bluetooth UART and BT_EN rfkill (board-q20-bt.c)'),
    (REC, 'cfg', 'Q20_USB_WATCH', 'y', 'plugs the USB device in again after a bus suspend without end (board-q20-usbwatch.c)'),
    ('## recommended security values (android-base)'),
    (REC, 'cfg', 'DEVKMEM', 'n', '/dev/kmem'),
    (REC, 'cfg', 'SECURITY_SELINUX_DISABLE', 'n', ''),
    (REC, 'cfg', 'SECURITY_SELINUX_BOOTPARAM', 'n', ''),
    (REC, 'cfg', 'CC_STACKPROTECTOR', 'y', ''),
]

# ---------------------------------------------------------------- B. Forbidden items
FORBIDDEN_CFG = [
    ('MMC_MSM_SDC1_SUPPORT', 'SDCC1 = eMMC (BB10 storage). Never enabled in Linux. Q20_WIFI does not build together with it either'),
    ('MMC_MSM_SDC1_8_BIT_SUPPORT', ''),
    ('MSM_DLOAD_MODE', 'writes the download mode magic to IMEM 0x2A03F000'),
    ('MSM_NATIVE_RESTART', 'restart.c: IMEM, PMIC, PS_HOLD'),
    ('MSM_MEMORY_DUMP', 'writes the dump table address to IMEM'),
    ('MSM_CACHE_DUMP', 'registers a dump buffer in IMEM/TZ'),
    ('MSM_CACHE_ERP', ''),
    ('MSM_TZ_LOG', 'TZ log area in IMEM'),
    ('PM8921_CHARGER', 'the charging setup is not changed'),
    ('PM8921_BMS', ''),
    ('PM8XXX_CCADC', ''),
    ('MFD_PM8921_CORE', 'the PMIC core and the drivers below it (charger, regulators, GPIO, IRQ) are not used. The only SSBI slave is q20-tft-wdt'),
    ('MFD_PM8XXX', ''),
    ('REGULATOR_PM8XXX', 'the PMIC regulators are not touched'),
    ('GPIO_PM8XXX', 'the PMIC GPIOs (including the 32 kHz LPO candidates 41, 43, 44) are not touched'),
    ('GPIO_PM8XXX_MPP', ''),
    ('PM8XXX_DEBUG', 'arbitrary PMIC register writes through debugfs'),
    ('REGULATOR_DUMMY', 'the USB rails must not resolve to something that is not a regulator of the board'),
    ('USB_EHCI_MSM', 'host mode (VBUS 5 V output)'),
    ('USB_EHCI_MSM_HSIC', ''),
    ('USB_MSM_ACA', ''),
    ('USB_OTG', 'OTG role switching'),
    ('KEXEC', ''),
    ('SND_SOC_MSM8960', 'the Sony machine driver (PMIC GPIO amplifiers, headset detection, AUX PCM GPIOs) does not fit the Classic'),
    ('MSM_PIL_QDSP6V4', 'loading audio DSP firmware: the DSP is the one BB10 loaded'),
]
# ---------------------------------------------------------------- C. Test aids
# (name, value in q20_android_defconfig, value in q20_android_test_defconfig, reason)
TEST_AIDS = [
    ('INITRAMFS_SOURCE', '""', '"/src/q20-initramfs-test/initramfs.list"',
     'built-in busybox initramfs: without an Android ramdisk its /init opens a root shell on the USB serial port'),
    ('DEVMEM', 'n', 'y', '/dev/mem'),
    ('Q20_INPUT_LOG', 'n', 'y', 'input events (typed text, touch positions) in the kernel log, the RAM console and /proc/q20_input_trace'),
    ('Q20_TMPFS_USER_XATTR', 'n', 'y', 'user.* attributes on tmpfs, kept in kernel memory without a limit (androidboot.q20.data=ram)'),
    ('SECURITY_DMESG_RESTRICT', 'y', 'n', 'the kernel log only for readers with CAP_SYSLOG'),
    ('Q20_AUDIO_PROBE', 'n', 'y', 'finding the WCD9310 codec over SLIMbus (q20_audio=, board-q20-audio.c): with q20_audio=probe it writes the '
                                  'SLIMbus core clock, the PLL4 vote, the SLIMbus manager and PM GPIO 34'),
    ('SLIMBUS', 'n', 'y', 'the SLIMbus core, for CONFIG_Q20_AUDIO_PROBE only'),
    ('WCD9310_CODEC', 'n', 'y', 'the wcd9xxx codec core driver, for CONFIG_Q20_AUDIO_PROBE only'),
    ('SND_SOC', 'n', 'y', 'ASoC, for the speaker card of CONFIG_Q20_AUDIO_PLAY only (no ASoC sound card in the release configuration)'),
    ('Q20_AUDIO_PLAY', 'n', 'y', 'playback through the audio DSP BB10 left running (q20_audio=dsp or play): writes the shared-memory channel '
                                 'apr_audio_svc and the APCS IPC bit 15, the codec OSR clock branch, the codec through the sound card; '
                                 'the speaker amplifier only through its own switch, which refuses until its pin is given'),
    ('SND_SOC_Q20_CLASSIC', 'n', 'y', 'the speaker card of CONFIG_Q20_AUDIO_PLAY'),
    ('SND_SOC_VOICE', 'n', 'y', 'q6voice.c and msm-pcm-voice.c, the CS voice of the modem through the audio DSP (patches 0125-0128): '
                                'nothing acts without q20_audio_voice=on; with it the APR transport lets the listed MVM, CVS and CVP '
                                'commands through, q6voice.c refuses every AFE port but 0x4000 and 0x4001, and the card gets the '
                                'CS-Voice front end. No VoIP, no calibration memory, nothing to the modem'),
    ('Q20_IDLE', 'n', 'y', 'WFI in the idle loop after the SPM check (q20_idle=, board-q20-idle.c, patch 0092): survey reads SAW2 of both cores and '
                           'the L2 and TLMM GPIO 104; wfi lowers the hlt counter only when the SPMs are off or in clock gating. Not run on a phone yet'),
    ('Q20_TORCH', 'n', 'y', 'the torch (q20_torch=, board-q20-torch.c, patches 0097-0099, 0106): with q20_torch=on, LED class device "torch" for the '
                            'MAX77387 at 0x4A on GSBI8, written with BB10\'s values only (101.6 mA; 0x0E = 0x80, no chip timer), off by the software '
                            'limit, the checks, suspend, reboot and power off; LVS4 read over SSBI and switched off at a panic. Patch 0106 is not run on a phone yet'),
    ('Q20_GSBI8_I2C', 'n', 'y', 'the GSBI8 I2C bus (board-q20-gsbi8.c, patch 0096), selected by Q20_TORCH: registered only for the torch, after its '
                                'pins, clock and GSBI8_CTRL were found as BB10 left them. The NFC controller on that bus gets no driver'),
    ('Q20_CAMERA_PROBE', 'n', 'y', 'the camera power and sensor ID probe (q20_cam=, board-q20-camera.c, patch 0100): with q20_cam=on, GSBI4 as I2C '
                                   'adapter 4 and /proc/q20_cam; "echo probe rear|front" powers one camera as BB10 does (TLMM 22, 25, 1, 4, 5, '
                                   'CAMCLK0/1, RPM requests for L16 and L12 with BB10\'s words), reads the sensor ID and powers down. Not run on a phone yet'),
    ('Q20_CAMERA_CAPTURE', 'n', 'y', 'camera capture (q20_cam=v4l2, board-q20-camera-capture.c, patches 0111-0113): two V4L2 capture nodes '
                                     '(q20-rear, q20-front) with raw 10-bit Bayer frames through CSIPHY, CSID, ISPIF RDI0 and the VFE; sensor writes '
                                     'only from BB10\'s tables and runtime ranges; /proc/q20_cam_cap grabs single frames. Not run on a phone yet'),
    ('MEDIA_SUPPORT', 'n', 'y', 'the V4L2 core and videobuf2 for the camera capture nodes (patch 0113); nothing else of drivers/media'),
    ('Q20_CPUFREQ_MUX', 'n', 'y', 'the Krait clock switch (q20_cpufreq=, board-q20-cpufreq.c, patch 0102): with q20_cpufreq=on, "echo 384|756|1512" '
                                  'to /proc/q20_cpufreq moves every core between PLL8, HFPLL/2 and the HFPLL with its L2CPMR mux fields alone '
                                  '(no voltage, PLL, RPM or SPM write). Not run on a phone yet'),
    ('Q20_SCREENOFF', 'n', 'y', 'slower polls while the backlight is at 0 (q20_screenoff=, board-q20-screenoff.c, patch 0103): keypad 40 ms with '
                                'the matrix every 200 ms, no display refresh frame, holster 500 ms, USB watch and TSENS 10 s, gauge 60 s; '
                                'the watchdog pets unchanged. Not run on a phone yet'),
    ('Q20_CHARGE', 'n', 'y', 'the charge supervisor (q20_charge=, end of board-q20-batt.c, patches 0107, 0110): with q20_charge=on, starts '
                             'and stops a charge as BB10 does (PMIC 0x205 IBAT_MAX 425/1075 mA, 0x213 4340/4280 mV, 0x216 bit 7 only), '
                             'BB10\'s 6-53 C rows, software end of charge, 480 min timeout, off until reboot on any error. Not run on a phone yet'),
    ('Q20_STANDBY', 'n', 'y', 'standby while blanked (q20_standby=, board-q20-standby.c, patches 0108, 0115): panel Display Off, MM fabric '
                              'request 0 while the GPU sleeps and no camera is held; each part switchable. This form not run on a phone yet'),
    ('BCMDHD_FW_PATH', '"/mnt/vendor/q20-firmware/bcmdhd_sta.bin"', '"/vendor/etc/wifi/bcmdhd_sta.bin"',
     'default Wi-Fi firmware path, the same as WIFI_DRIVER_FW_PATH_STA in the device tree: the tmpfs that '
     '"q20-boot.sh firmware-import" fills with the checked files from the card. The test configuration keeps the '
     'vendor-image path, where the Wi-Fi diagnostics ramdisk (tools/wifi-diagnostics/mk-wifi-initrd.py) puts them'),
    ('BCMDHD_NVRAM_PATH', '"/mnt/vendor/q20-firmware/nvram_net.txt"', '"/vendor/etc/wifi/nvram_net.txt"',
     'default Wi-Fi calibration (NVRAM) path; as BCMDHD_FW_PATH'),
]

# Symbols that must not be in System.map (regular expressions): checks whether the code came in even
# though the configuration is off.
FORBIDDEN_SYM = [
    (r'^(msm_restart|set_dload_mode|dload_mode_addr|msm_set_restart_mode|msm_restart_init)$', 'restart.c (download mode cookie)'),
    (r'^(msm_dump_table_register|msm_cache_dump_.*|msm_memory_dump_.*)$', 'IMEM dump table'),
    (r'^(pm8921_charger_.*|pm8921_chg_.*|pm_chg_.*|pm8921_bms_.*|pm8921_probe|pm8xxx_gpio_.*|pm8xxx_mpp_.*'
     r'|pm8xxx_vreg_.*|pm8xxx_irq_.*|pm8xxx_debug_.*)$', 'PM8921 charger, PMIC core, regulators, GPIO'),
    (r'^(bcmsdh_enable_hw_oob_intr)$', 'bcmdhd hardware OOB path (-DHW_OOB)'),
    (r'^(ehci_msm_.*|msm_hsic_.*)$', 'USB host drivers'),
    (r'^_fw_a225p5_pm4_fw_bin$', 'a225p5_pm4.fw built in: no licence allows passing it on (kgsl asks the file system for it '
                                 'when the chip id says patch level 5)'),
    (r'^(dsp_open|dsp_write|apr_smd_probe|apr_tal_notify)$',
     'dsp_debug.c (writes the DSP\'s NMI) or apr_tal.c (sets up smd.c channels, the modem\'s included)'),
]
# Forbidden in the release configuration only: the test configuration has them (patches 0125-0128, q20_audio_voice=on).
FORBIDDEN_SYM_RELEASE = [
    (r'^(voc_start_voice_call|voice_apr_register|q20_voc_start_ok|q20_apr_voice_ops|q20_audio_voice)$',
     'q6voice.c (voice through the audio DSP) or the voice gate of the APR transport'),
]


def main():
    args = sys.argv[1:]
    test = '--test' in args
    if test:
        args.remove('--test')
    arg = args[0] if args else ('q20_android_test_defconfig' if test else 'q20_android_defconfig')
    if arg in ('-h', '--help'):
        print(__doc__)
        return 0
    out = arg if os.path.isdir(arg) else os.path.join(HERE, 'out', arg)
    for n in ('kernel.config', 'System.map'):
        if not os.path.exists(os.path.join(out, n)):
            raise SystemExit('%s is missing: run build.sh first' % os.path.join(out, n))
    cfg = read_config(os.path.join(out, 'kernel.config'))
    syms = read_symbols(os.path.join(out, 'System.map'))
    info = {}
    bi = os.path.join(out, 'build-info.txt')
    if os.path.exists(bi):
        for line in open(bi, encoding='utf-8'):
            if '=' in line:
                k, v = line.rstrip('\n').split('=', 1)
                info[k] = v
    print('# Android kernel configuration check: %s' % out)
    print('# defconfig=%s tree_state=%s zImage_sha256=%s' % (info.get('defconfig'), info.get('tree_state'),
                                                             info.get('zImage_sha256')))
    print('# %d configuration symbols, %d symbols' % (len(cfg), len(syms)))
    if cfg.get('CONFIG_MACH_BB_CLASSIC') != 'y':
        row(REQ, 'FAIL', 'CONFIG_MACH_BB_CLASSIC', 'not a Q20 kernel')

    print('\n== A. Android 12L requirements')
    for item in REQUIRED:
        if isinstance(item, str):
            print(item)
            continue
        grade, kind, name, want, note = item
        if kind == 'sym':
            row(grade, 'OK' if name in syms else 'missing', 'symbol ' + name, note)
            continue
        val = cfg.get('CONFIG_' + name, 'n')
        if want in ('y', 'n'):
            ok = (val == want)
        else:
            ok = re.match(want, val) is not None
        row(grade, 'OK' if ok else ('missing' if want == 'y' else 'differs'), 'CONFIG_%s=%s' % (name, val), note)

    print('\n== B. Forbidden items')
    for name, note in FORBIDDEN_CFG:
        val = cfg.get('CONFIG_' + name, 'n')
        row(FORBID, 'OK' if val == 'n' else 'enabled', 'CONFIG_%s=%s' % (name, val), note)
    for pat, note in FORBIDDEN_SYM + ([] if test else FORBIDDEN_SYM_RELEASE):
        found = sorted(s for s in syms if re.match(pat, s))
        row(FORBID, 'OK' if not found else 'present', note, 'no symbol' if not found else ', '.join(found[:6]))
    # CXO vote: msm_xo.c is built in because other drivers need it (MSM_XO=y), but USB must not call it.
    # Whether it does is checked by the call graph of check-image.py --android. Here only the presence
    # of the replacement functions is checked.
    if cfg.get('CONFIG_Q20_USB') == 'y':
        for s in ('q20_usb_xo_get', 'q20_usb_xo_mode_vote', 'q20_usb_register_vbus_sn'):
            row(FORBID, 'OK' if s in syms else 'missing', 'symbol ' + s,
                'the board takes the CXO vote and VBUS notification of msm_otg (instead of the RPM and PMIC)')

    # SD controllers: only SDCC1 is forbidden. The board registers q20_sdc4_device (Wi-Fi) and
    # q20_sdc3_device (microSD) and nothing else.
    if cfg.get('CONFIG_MMC_MSM') == 'y':
        row(FORBID, 'OK' if 'q20_sdc4_device' in syms else 'missing', 'symbol q20_sdc4_device',
            'the SD controller devices are SDCC4 in board-q20-wifi.c and SDCC3 in board-q20-sd.c (msm_add_sdcc() is not used)')
        row(FORBID, 'OK' if cfg.get('CONFIG_Q20_WIFI') == 'y' else 'missing', 'CONFIG_MMC_MSM together with Q20_WIFI',
            'SDCC4 (Wi-Fi) and SDCC3 (microSD, Q20_SD) are the only reasons to enable the SDCC driver')
        for name in ('MMC_MSM_SDC2_SUPPORT', 'MMC_MSM_SDC3_SUPPORT', 'MMC_MSM_SDC4_SUPPORT', 'MMC_MSM_SDC5_SUPPORT'):
            print(NOTE + 'CONFIG_%s=%s  (used by board files only; the Q20 board does not read it. '
                  'SDC3 = microSD is not registered through this symbol)'
                  % (name, cfg.get('CONFIG_' + name, 'n')))
    # SSBI: the TFT driver must be its only slave.
    if cfg.get('CONFIG_MSM_SSBI') == 'y':
        row(FORBID, 'OK' if cfg.get('CONFIG_Q20_TFT_WDT') == 'y' else 'missing', 'CONFIG_MSM_SSBI together with Q20_TFT_WDT',
            'the TFT watchdog (0x2B1) is the only reason to enable SSBI')

    print('\n== C. Test aids' + (' (--test: the differences of the test configuration, listed only)' if test else ''))
    for name, release, testval, note in TEST_AIDS:
        val = cfg.get('CONFIG_' + name, 'n')
        if test:
            print(NOTE + 'CONFIG_%s=%s  (q20_android_defconfig: %s; %s)' % (name, val, release, note))
        else:
            row(FORBID if release != 'y' else REQ, 'OK' if val == release else 'differs', 'CONFIG_%s=%s' % (name, val), note)

    print('\n== Note: current values')
    for name in ('Q20_WDT_MAX_SECONDS', 'Q20_WDT_DEFAULT_DEADMAN', 'Q20_FORCE_UP', 'Q20_NO_WFI', 'INITRAMFS_SOURCE',
                 'CMDLINE', 'CPUSETS', 'BLK_CGROUP', 'PERF_EVENTS', 'STRICT_MEMORY_RWX', 'DEVTMPFS', 'PROFILING',
                 'SECURITY_SELINUX_DEVELOP', 'ARCH_MMAP_RND_BITS', 'HZ', 'SMP', 'NR_CPUS', 'FB', 'USB_GADGET_VBUS_DRAW'):
        print(NOTE + 'CONFIG_%s=%s' % (name, cfg.get('CONFIG_' + name, 'n')))

    print('\nResult: %d required/forbidden failures, %d recommended items not met' % (fails, soft))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
