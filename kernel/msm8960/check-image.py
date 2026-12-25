#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Static check of a built Q20 kernel before it is put on the phone (runs on the build host, no container needed).

    kernel/msm8960/check-image.py [OUT_NAME or path to out/<name>]    default q20_defconfig
    kernel/msm8960/check-image.py --android q20_android_defconfig     kernel built from q20_android_defconfig
    kernel/msm8960/check-image.py --android --test q20_android_test_defconfig
    kernel/msm8960/check-image.py --android --test --hardened q20_android_test_defconfig-hardened

--android runs the same checks and differs only in what q20_android_defconfig changes on purpose (see
"Android profile" below). The rules for IMEM, SDCC1 (eMMC), the charger, pm8921-core, the UART, the display
and the breadcrumb addresses stay the same. A kernel built from q20_android_defconfig fails without this
option, and a kernel built from the minimal configuration (q20_defconfig) fails with it. --test adds the
test aids of q20_android_test_defconfig (see "Test profile"). --hardened is for that configuration built
with the fragment hardened.config (see "Hardened test profile").

Only kernel.config, vmlinux, zImage and build-info.txt, which build.sh copies to out/<name>/, are read.
check-android-config.py checks what Android needs from the configuration; this script only asks "is it safe
to put this kernel on the phone".

Checks
  1. Config    required and forbidden symbols (is the code that uses IMEM, SDCC, the charger, the UART and
               the display off)
  2. IMEM      does vmlinux hold a constant pointing at 0x2A03F000 (physical address, static virtual
               address 0xFA00A000, PFN). If so, is the symbol holding it referenced from nowhere in the kernel
  3. Dead devices  is every platform_device with SDCC, USB or IMEM resources referenced from nowhere
  3c. SD, SSBI where the SDCC2-5 and PMIC arbiter SSBI addresses appear as resources. The minimal
               configuration must have none; --android must have exactly one SDCC4 resource and one SSBI
               resource, both from the board
  4. Symbols   mach-msm/restart.c (download-mode cookie), the PM8921 charger and the MMC core are absent
  5. Addresses the defaults of the breadcrumb page and ram_console match the layout of the preserved
               memory object bb2droid_trace and do not overlap a forbidden range (stock preserved memory objects,
               ramdump descriptor, IMEM), a reserved range or a Linux bank
  5b. Forbidden addresses  every constant in vmlinux that points at the top of RAM (0xBF1F6000-0xBFFFFFFF:
               reset_info, preserved memory, ring buffer, ramdump descriptor) is listed, and fails unless it
               is in the reviewed list (RAMTOP_OK). The only RAM the static I/O map (msm8960_io_desc) may
               map is SMEM
  6. zImage    header, zreladdr, the breadcrumb address block (tag, offset, address, complement, window),
               the five stage calls of the decompressor, the instructions with which the kernel entry
               takes the address from the decompressor, and its stage records
  6b. Emulation  the machine code that handles the breadcrumb address (q20_bc_mark, the entry and the
               handoff to the kernel in the decompressor; the relevant parts of stext,
               __create_page_tables and __mmap_switched in the kernel) is run in the small ARM interpreter
               of this script with several addresses (default, moved, both ends of the window, forbidden
               ranges, a damaged block) to see that nothing but the breadcrumb page is written. This is
               not a run on the phone or in QEMU
  7. Calls     every sensitive function (TZ, SMEM, RPM, clocks, regulators, GPIO, power collapse, ioremap,
               restart) reached by direct calls from initcalls and board callbacks is listed, and fails
               unless it is in the reviewed list (CALL_OK)
  8. I/O map   every static I/O virtual address (0xFA0xxxxx: timer, GIC, clocks, TLMM, RPM...) held as a
               constant by a function reached in item 7 is listed, and fails unless it is in the reviewed
               list (IOMAP_OK)

What "not referenced" means: no address inside that symbol appears in the kernel image (a) as an aligned
32-bit constant, (b) as a movw/movt pair or (c) as a b/bl target. Addresses computed at run time are not
caught. The kallsyms tables, __ksymtab and the exception and BUG tables do not count as references.

Android profile (--android)
  - Config: CONFIG_Q20_USB=y, CONFIG_Q20_STAY_AWAKE=y, CONFIG_INITRAMFS_SOURCE="" (the ramdisk comes
    through ATAG_INITRD2)
  - The roots of item 7 gain every function of the USB drivers (msm_otg, ci13xxx, android gadget) and of
    board-q20-usb.c and board-q20-awake.c. Devices are registered, so "probe is never called" does not hold
    for USB. Every sensitive function reached from there needs a reason in CALL_OK_ANDROID
  - Item 3b: the HS-USB core address (0x12500000) appears only in the two board resources and in devices
    that are not registered
  - The MMC core, the SDCC driver and SSBI are not forbidden here. Only SDCC1 (eMMC) is (in the Android
    profiles SDCC1 is accepted in board-q20-emmc.c alone, and only when its write fence is in the image):
    CONFIG_MMC_MSM_SDC1_SUPPORT=n, no resource with the SDCC1 address (0x12400000) may be referenced
    (item 3), and neither may msm_add_sdcc() or the msm_device_sdc* table. The board registers one SD
    controller, SDCC4 in board-q20-wifi.c, and one SSBI slave, the TFT watchdog in board-q20-tft.c
    (item 3c). pm8921-core and the PMIC charger, regulator, GPIO and IRQ drivers stay forbidden
    (items 1 and 4)
  - The roots of item 7 also gain SSBI, the GPIO chip, SDCC, bcmdhd, cfg80211 and the functions of
    board-q20-tft.c, board-q20-tlmm.c and board-q20-wifi.c. Item 8 also consults IOMAP_OK_ANDROID
  - The Classic's drivers (microSD on SDCC3, display, keyboard/touch/trackpad, second core, GPU, clock
    measurement, battery and thermal, vibrator, sensors, Bluetooth UART): their configuration rules, the
    symbols that must be present (PRESENT_DRIVERS), the SDCC3 resource of item 3c, and their roots and
    reviewed calls and I/O map entries for items 7 and 8 (DRIVER_*, applied by apply_driver_notes())
  - Test aids must be off: CONFIG_DEVMEM, CONFIG_Q20_INPUT_LOG (no /proc/q20_input_trace symbols),
    CONFIG_Q20_TMPFS_USER_XATTR; CONFIG_SECURITY_DMESG_RESTRICT=y
  - The Adreno 225 microcode symbols must be present unless CONFIG_EXTRA_FIRMWARE is empty (a build with
    the fragment no-gpu-firmware.config), which is reported as WARN: such a kernel cannot start the GPU
  - The microcode a225p5_pm4.fw must not be built in, in any profile: no licence allows passing it on.
    kgsl asks the file system for it when the chip id says patch level 5
  - The default profile (no option) stays strict: MMC and SSBI must be absent from both the configuration
    and the symbols

Test profile (--android --test, default target q20_android_test_defconfig)
  - Same as the Android profile except for the test aids: CONFIG_INITRAMFS_SOURCE must be the test
    initramfs (/src/q20-initramfs-test/initramfs.list), CONFIG_DEVMEM=y (busybox devmem in the shell),
    CONFIG_Q20_INPUT_LOG=y (with the /proc/q20_input_trace symbols), CONFIG_Q20_TMPFS_USER_XATTR=y
  - The busybox and init sha256 of the initramfs recorded in build-info.txt must match
    initramfs/test/busybox.source and initramfs/test/init
  - Hardened test profile (--android --test --hardened, default target q20_android_test_defconfig-hardened):
    the test profile for a kernel built with the fragment hardened.config. Every driver of the test
    configuration and every check of it stays; what differs is what the fragment closes: CONFIG_DEVMEM and
    CONFIG_Q20_INPUT_LOG must be off (no /proc/q20_input_trace symbols; q20_devmem_ok then has no caller,
    because there is no /dev/mem to keep out of the modem), CONFIG_SECURITY_DMESG_RESTRICT,
    CONFIG_STRICT_MEMORY_RWX and CONFIG_SYN_COOKIES must be on, CONFIG_KALLSYMS_ALL and CONFIG_MAGIC_SYSRQ off,
    and both mmap minimum addresses 32768. No initramfs is built in (CONFIG_INITRAMFS_SOURCE=""; since
    patch 0153 the drivers do not depend on the test initramfs): build-info.txt must name no busybox and
    no /init, and what vmlinux holds between __initramfs_start and __initramfs_size must be the kernel's
    own empty list (under 1 KiB), not a ramdisk with a shell. A kernel built without the fragment fails
    with --hardened, and a hardened kernel fails without it
  - CONFIG_Q20_IDLE=y (patch 0092, board-q20-idle.c): its functions are roots of item 7, the SAW2 and TLMM
    addresses they hold are reviewed in item 8 (read only), and the hlt counter of the idle loop is changed
    only by the reviewed functions (item 7d). q20_android_defconfig must not have it
  - CONFIG_Q20_TORCH=y and CONFIG_Q20_GSBI8_I2C=y (patches 0096-0099 and 0106, board-q20-gsbi8.c and board-q20-torch.c): their
    functions are roots of item 7, the GSBI8 clock and TLMM 36/37 accesses are reviewed in item 8, and items 7 and 8b
    check the chip side: i2c_transfer is called by q20_torch_rd() and q20_torch_wr() alone, the one SSBI write is
    q20_torch_lvs4_off() (LVS4 off), called by the panic notifier alone, the 0x4A client and the two functions are static to
    board-q20-torch.c, and the write table of q20_torch_wr() and the set-up sequence hold exactly the reviewed (register, value)
    pairs (BB10's values, 0x0E = 0x80: no chip timer; never 0x04/0x05, never a FLASH_MODE bit of 0x08).
    q20_android_defconfig must not have them
  - u_serial.c (patch 0105, both profiles): gs_flush_buffer present, so a hangup of ttyGS* discards the output a drain
    waiter could hold the hangup up for
  - CONFIG_Q20_CHARGE=y and CONFIG_Q20_STANDBY=y (patches 0107-0110): the charge supervisor writes the PMIC only through
    q20k_wr() (0x205 IBAT_MAX codes 4/17, 0x213 0x34/0x37, 0x216 bit 7, refused otherwise), called by q20k_start(), q20k_stop()
    and q20k_set_ibat() alone; the standby
    parts are called by board-q20-standby.c alone, the GPU core clock's clk_ops carry q20_sb_gpu_prepare and
    q20_sb_gpu_unprepare (the fabric rests only while the GPU sleeps), and the GFX3D branch gating is absent.
    q20_android_defconfig must not have them
  - CONFIG_Q20_MODEM=y (patches 0116-0117, board-q20-modem.c): its q20_mdm_ functions are roots; item 8 reviews its one
    I/O write (bit 3 of the APCS IPC register, q20_mdm_kick alone); item 7 checks that memcpy_toio is called by
    q20_mdm_fifo_put alone, that q20_mdm_write checks every message with q20_mdm_qmi_check and that nothing of it
    reaches PIL, subsystem restart, SMSM or smd.c; item 8g compares q20_mdm_allowed (the QMI messages a client may
    send) with the reviewed list. Patch 0118 (board-q20-bamdmux.c, q20_modem=data): its q20_bd_ functions are roots too,
    item 7 checks that q20_bd_w (the one A2 BAM writer) is called by board-q20-bamdmux.c alone and that nothing of it
    reaches SMSM writes, PIL or bam_dmux.c, item 8h compares q20_bd_wr_ok (the BAM registers q20_bd_w accepts: pipes 4
    and 5, the EE 0 source mask, IRQ_CLR) with the reviewed list; patch 0131 (rmnet1 on DMUX channel 1) shares those
    pipes and leaves that list as it is. Patch 0123 reads the modem's failure records in SMEM
    (q20_bd_smem_text, item 8 SHARED_RAM row, read only, without smem_get_entry). MSM_SMD_PKT, MSM_RMNET, MSM_BAM_DMUX and
    MSM_RMNET_BAM must be off with it. q20_android_defconfig must not have it
  - CONFIG_Q20_CAMERA_PROBE=y (patch 0100, board-q20-camera.c): its functions are roots of item 7, its TLMM, clock, MMCC,
    RPM and IPC accesses are reviewed in item 8, item 7 checks that i2c_transfer is called by q20_cam_i2c_read() alone and
    that nothing of it writes over SSBI, and item 8c reads its tables from vmlinux: the TLMM pins it may write (22, 25, 1,
    4, 5 with their GPIO_CFG values), the RPM requests it may send (L16 and L12 with BB10's open and closed words only),
    the I2C reads it may make (sensor IDs, DRV201 STATUS); no q20_cam_ function holds a register address of TLMM 2, 3 or
    91, and no function outside board-q20-camera.c holds one of TLMM 1, 4, 5, 22 or 25. With CONFIG_Q20_CAMERA_CAPTURE=y
    (patches 0111-0113, board-q20-camera-capture.c) its q20_cap_ functions are roots too, their clock controller, PLL8
    status and RPM reads are reviewed in item 8, item 7 checks that i2c_transfer is called by q20_cap_i2c_write() and
    q20_cap_i2c_read() alone and that nothing of it writes the PMIC, and item 8c compares q20_cap_rt (the runtime
    registers and ranges it may write) with the reviewed list and checks that no q20_cap_ function holds a TLMM or
    PMIC arbiter address. q20_android_defconfig must not
    have it
  - CONFIG_Q20_CPUFREQ_MUX=y and CONFIG_Q20_SCREENOFF=y (patches 0102-0104, board-q20-cpufreq.c and board-q20-screenoff.c): their
    functions are roots of item 7, and item 8d checks: set_l2_indirect_reg is called by q20_cf_cpmr_set() alone among the
    board files (and by the reviewed stock callers), whose table holds the two core L2CPMR addresses 0x4501/0x5501 only;
    the registers board-q20-cpufreq.c reads are the reviewed table (AUX_CLK_SEL, HFPLL MODE/L, SAW2 VCTL, PLL8 status and
    vote), used by q20_cf_peek() alone, which stores nothing but to the stack (no voltage, PLL or mux register write);
    no q20_cf_ or q20_so_ function holds a static I/O address; board-q20-screenoff.c calls no SSBI, I2C, ioremap or L2
    accessor (no PMIC, regulator or RPM write), its hooks are called by the polling functions of the reviewed drivers,
    and none by a watchdog pet. q20_android_defconfig must not have them, and there the hooks of mach/q20_screenoff.h are
    macros that leave those drivers as they were
  - Giving only --android for a test configuration kernel, or --test for a q20_android_defconfig kernel,
    fails in items 1 and 4

Exit code: 1 if anything failed.
"""
import bisect
import hashlib
import importlib.util
import io
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True      # leave no __pycache__ when make-atags.py is loaded as a module

# ---------------------------------------------------------------- output

fails = 0
warns = 0
ANDROID = False     # --android
TEST = False        # --android --test: q20_android_test_defconfig (built-in test initramfs)
HARDENED = False    # --android --test --hardened: the same built with the fragment hardened.config
TEST_INITRAMFS = '/src/q20-initramfs-test/initramfs.list'


def row(res, what, note=''):
    global fails, warns
    if res == 'FAIL':
        fails += 1
    elif res == 'WARN':
        warns += 1
    print('%-4s %-46s %s' % (res, what, note))


def section(title):
    print('\n== ' + title)


# ---------------------------------------------------------------- input

def read_kv(path):
    d = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if line.startswith('#') or '=' not in line:
                continue
            k, v = line.split('=', 1)
            d[k] = v
    return d


class Elf:
    """ELF32 little endian. Reads only the sections and the symbol table."""

    def __init__(self, path):
        with open(path, 'rb') as f:
            self.data = f.read()
        d = self.data
        if d[:6] != b'\x7fELF\x01\x01':
            raise SystemExit('%s: not ELF32 LE' % path)
        (shoff,) = struct.unpack_from('<I', d, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x2e)
        raw = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
        stroff = raw[shstrndx][4]
        self.sections = []
        for name, typ, flags, addr, off, size, link, _info, _align, entsize in raw:
            end = d.index(b'\0', stroff + name)
            self.sections.append(dict(name=d[stroff + name:end].decode(), type=typ, flags=flags,
                                      addr=addr, off=off, size=size, link=link, entsize=entsize))
        self.symbols = []      # (addr, size, name, type)
        self.mapping = []      # (addr, 'a'|'d'|'t')  ARM ELF mapping symbols
        for s in self.sections:
            if s['type'] != 2:     # SHT_SYMTAB
                continue
            so = self.sections[s['link']]['off']
            for i in range(s['size'] // 16):
                name, value, size, info, _other, shndx = struct.unpack_from('<IIIBBH', d, s['off'] + i * 16)
                if shndx == 0 or shndx >= 0xff00:
                    continue
                end = d.index(b'\0', so + name)
                nm = d[so + name:end].decode('ascii', 'replace')
                if nm[:2] in ('$a', '$d', '$t'):
                    self.mapping.append((value, nm[1]))
                    continue
                if not nm or nm.startswith('$'):
                    continue
                self.symbols.append((value, size, nm, info & 0xf))
        self.symbols.sort()
        self.mapping.sort()
        self._maddrs = [m[0] for m in self.mapping]
        self._addrs = [s[0] for s in self.symbols]
        self.by_name = {}
        for s in self.symbols:
            self.by_name.setdefault(s[2], []).append(s)

    def alloc_sections(self):
        # SHF_ALLOC with contents in the file (not NOBITS)
        return [s for s in self.sections if s['flags'] & 2 and s['type'] != 8 and s['size']]

    def kind_at(self, addr):
        """Whether an address in an executable section is an instruction ('a') or data ('d', literal pool). None without mapping symbols."""
        i = bisect.bisect_right(self._maddrs, addr) - 1
        return self.mapping[i][1] if i >= 0 else None

    def section_of(self, addr):
        for s in self.sections:
            if s['flags'] & 2 and s['addr'] <= addr < s['addr'] + s['size']:
                return s
        return None

    def symbol_at(self, addr):
        """The symbol containing addr as (address, size, name). Prefers a symbol with a known size, else the one just before."""
        i = bisect.bisect_right(self._addrs, addr) - 1
        j = i
        while j >= 0 and addr - self.symbols[j][0] < 0x10000:
            a, sz, nm, _t = self.symbols[j]
            if sz and a <= addr < a + sz:
                return a, sz, nm
            j -= 1
        if i >= 0:
            a, sz, nm, _t = self.symbols[i]
            return a, sz, nm
        return addr, 0, '?'


# Places that do not count as references
SKIP_SECTIONS = re.compile(r'^(__ksymtab|__kcrctab|__ex_table|__bug_table|\.ARM\.(unwind|exidx|extab)|\.notes|\.note)')
SKIP_SYMBOLS = {'kallsyms_addresses', 'kallsyms_names', 'kallsyms_token_table', 'kallsyms_token_index',
                'kallsyms_markers', 'kallsyms_num_syms'}


class Image:
    """Index of constants in vmlinux: aligned words, movw/movt pairs, branch targets."""

    def __init__(self, elf, interesting):
        self.elf = elf
        self.words = {}     # value -> [locations]
        self.pairs = {}     # value -> [movt locations]
        self.branches = {}  # target -> [instruction locations]
        self.unpaired = {}  # upper 16 bits of a movt without a partner -> [locations]
        d = elf.data
        for s in elf.alloc_sections():
            if SKIP_SECTIONS.match(s['name']):
                continue
            n = s['size'] // 4
            vals = struct.unpack_from('<%dI' % n, d, s['off'])
            base = s['addr']
            execu = bool(s['flags'] & 4)
            last_lo = {}
            # In executable sections the mapping symbols ($a/$d) separate instructions from literal pools.
            m_i = bisect.bisect_right(elf._maddrs, base) - 1 if execu else -1
            kind = elf.mapping[m_i][1] if m_i >= 0 else 'a'
            nxt = elf._maddrs[m_i + 1] if execu and m_i + 1 < len(elf._maddrs) else 1 << 33
            for i, v in enumerate(vals):
                loc = base + 4 * i
                if execu:
                    while loc >= nxt:
                        m_i += 1
                        kind = elf.mapping[m_i][1]
                        nxt = elf._maddrs[m_i + 1] if m_i + 1 < len(elf._maddrs) else 1 << 33
                    if kind == 'a':
                        self._insn(i, loc, v, last_lo, interesting)
                        continue
                if interesting(v):
                    self.words.setdefault(v, []).append(loc)

    def _insn(self, i, loc, v, last_lo, interesting):
        if (v >> 28) == 0xf:
            return
        op = v & 0x0ff00000
        rd = (v >> 12) & 0xf
        imm16 = ((v >> 4) & 0xf000) | (v & 0xfff)
        if op == 0x03000000:                                # movw rd, #imm16
            last_lo[rd] = (i, imm16)
        elif (v & 0x0fef0000) == 0x03a00000:                # mov rd, #imm8 ror 2n
            rot = ((v >> 8) & 0xf) * 2
            imm = v & 0xff
            val = ((imm >> rot) | (imm << (32 - rot))) & 0xffffffff if rot else imm
            last_lo[rd] = (i, val)
            if interesting(val):
                self.pairs.setdefault(val, []).append(loc)
        elif op == 0x03400000:                              # movt rd, #imm16
            lw = last_lo.get(rd)
            if lw and i - lw[0] <= 16:
                val = (imm16 << 16) | (lw[1] & 0xffff)
                if interesting(val):
                    self.pairs.setdefault(val, []).append(loc)
            else:
                # The instruction that set the lower half was not found: keep only the upper 16 bits.
                self.unpaired.setdefault(imm16, []).append(loc)
        elif (v & 0x0e000000) == 0x0a000000:                # b / bl
            off = v & 0x00ffffff
            if off & 0x800000:
                off -= 0x1000000
            tgt = (loc + 8 + (off << 2)) & 0xffffffff
            if interesting(tgt):
                self.branches.setdefault(tgt, []).append(loc)

    def refs_to_range(self, lo, hi, kinds=('word', 'pair', 'branch')):
        """List of places pointing at an address in [lo, hi): (location, kind, value)"""
        out = []
        for kind, table in (('word', self.words), ('pair', self.pairs), ('branch', self.branches)):
            if kind not in kinds:
                continue
            for v in table:
                if lo <= v < hi:
                    out.extend((loc, kind, v) for loc in table[v])
        return out


def load_make_atags():
    spec = importlib.util.spec_from_file_location('make_atags', os.path.join(HERE, 'make-atags.py'))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


# ---------------------------------------------------------------- 1. configuration

CONFIG_RULES = [
    # (symbol, expected, reason)   expected: 'y' | 'n' | ('re', regex) | ('min', integer)
    ('MACH_BB_CLASSIC', 'y', 'Q20 board file'),
    ('Q20_PHYS_OFFSET_HIGH', 'y', 'PHYS_OFFSET 0x90000000: the RAM below it (smem, modem, TZ) is not used'),
    ('Q20_FORCE_UP', 'y', 'CPU1 is not woken (no SCM call)'),
    ('Q20_NO_WFI', 'y', 'the idle loop does not execute WFI (does not rely on the SPM setup BB10 left)'),
    ('Q20_BREADCRUMB', 'y', 'boot breadcrumbs'),
    ('ANDROID_RAM_CONSOLE', 'y', 'log recovery'),
    ('ANDROID_PERSISTENT_RAM', 'y', 'log recovery'),
    ('HAVE_ARCH_PFN_VALID', 'y', 'path that maps a ram_console outside the banks with ioremap (patch 0001)'),
    ('BLK_DEV_INITRD', 'y', 'built-in initramfs'),
    ('INITRAMFS_SOURCE', ('re', r'^".+"$'), 'built-in initramfs (q20-init)'),
    ('PRINTK', 'y', ''),
    ('CMDLINE', ('re', r'^""$'), 'the command line comes from ATAG_CMDLINE only'),
    ('CMDLINE_FORCE', 'n', ''),
    ('PANIC_TIMEOUT', ('min', 1), 'after a panic q20_restart() lets the watchdog bite'),
    ('ARM_NR_BANKS', ('re', r'^8$'), 'bank count limit of make-atags.py'),
    ('VMSPLIT_3G', 'y', 'lowmem calculation of make-atags.py'),
    ('MSM_DLOAD_MODE', 'n', 'writes the download-mode cookie to IMEM 0x2A03F000'),
    ('MSM_NATIVE_RESTART', 'n', 'restart.c (PMIC, IMEM, PS_HOLD)'),
    ('MSM_CACHE_DUMP', 'n', 'registers dump buffers with IMEM/TZ'),
    ('MSM_MEMORY_DUMP', 'n', 'writes the dump table address to IMEM'),
    ('MSM_CACHE_ERP', 'n', ''),
    ('MSM_TZ_LOG', 'n', ''),
    ('QSEECOM', 'n', 'calls TZ apps'),
    ('MMC', 'n', 'the minimal configuration uses no SD controller. Only SDCC1 (eMMC) is forbidden as such, and --android allows SDCC4'),
    ('MMC_MSM', 'n', ''),
    ('PM8921_CHARGER', 'n', 'the charging limits have not been verified'),
    ('PM8921_BMS', 'n', ''),
    ('MFD_PM8921_CORE', 'n', 'nothing writes to the PMIC'),
    ('MFD_PM8XXX', 'n', ''),
    ('MSM_SSBI', 'n', 'PMIC bus'),
    ('FB', 'n', 'MDP and the panel are left alone'),
    ('MSM_SUBSYSTEM_RESTART', 'n', 'modem and LPASS restart'),
    ('MSM_PIL_MODEM', 'n', ''),
    ('MSM_PIL_QDSP6V4', 'n', ''),
    ('MSM_PIL_RIVA', 'n', ''),
    ('MSM_RPM_SMD', 'n', ''),
    ('WCNSS_CORE', 'n', ''),
    ('SERIAL_MSM', 'n', 'the UART pins stay as BB10 configured them'),
    ('SERIAL_MSM_HS', 'n', ''),
    ('SERIAL_MSM_HSL', 'n', ''),
    ('DEBUG_LL', 'n', 'writes to the UART directly'),
    ('EARLY_PRINTK', 'n', ''),
    ('WATCHDOG', 'n', 'only the board file handles WDT0'),
    ('MSM_WATCHDOG_V2', 'n', ''),
    ('Q20_USB', 'n', 'the minimal configuration registers no USB'),
    ('USE_OF', 'n', 'boots with ATAGs'),
    ('ARM_APPENDED_DTB', 'n', ''),
    ('AUTO_ZRELADDR', 'n', 'zreladdr is fixed'),
    ('ARM_PATCH_PHYS_VIRT', 'n', 'PHYS_OFFSET is fixed'),
    ('THUMB2_KERNEL', 'n', 'this script decodes ARM instructions only'),
    ('KEXEC', 'n', ''),
]


# Rules that change and rules that are added with --android.
CONFIG_RULES_ANDROID = {
    'INITRAMFS_SOURCE': (('re', r'^""$'), 'the /init of the minimal configuration is not built in. The Android ramdisk comes through ATAG_INITRD2'),
    'Q20_USB': ('y', 'USB device controller (board-q20-usb.c). RPM, clocks and PMIC are left alone'),
    # MMC itself is not forbidden. Only SDCC1 (eMMC) is, and the EXTRA rules below and item 3 cover that.
    'MMC': ('y', 'SDIO (Wi-Fi, SDCC4). Only SDCC1 (eMMC) is forbidden'),
    'MMC_MSM': ('y', 'SDCC host driver. The board registers one controller, SDCC4 (items 3 and 3c)'),
    'MSM_SSBI': ('y', 'PMIC arbiter SSBI. The only slave is the TFT watchdog driver (board-q20-tft.c, item 3c)'),
}
CONFIG_RULES_ANDROID_EXTRA = [
    ('Q20_STAY_AWAKE', 'y', 'never reaches msm_pm_enter() (SPM, RPM, TZ)'),
    ('USB_MSM_OTG', 'y', ''),
    ('USB_CI13XXX_MSM', 'y', ''),
    ('USB_G_ANDROID', 'y', ''),
    ('REGULATOR_DUMMY', 'n', 'the USB rails must be the regulators of board-q20-usb.c'),
    ('USB_EHCI_MSM', 'n', 'host mode (VBUS 5 V output) is not used'),
    ('USB_MSM_ACA', 'n', ''),
    ('MMC_MSM_SDC1_SUPPORT', 'n', 'SDCC1 = eMMC (BB10 storage). Never enabled in Linux'),
    ('MMC_MSM_SPS_SUPPORT', 'n', 'the SDCC4 device gets PIO resources only (no BAM, no DML)'),
    ('Q20_TFT_WDT', 'y', 'PMIC TFT watchdog (SSBI 0x2B1). The default q20_tft=leave writes nothing'),
    ('Q20_WIFI', 'y', 'SDCC4 + bcmdhd_wlan (board-q20-wifi.c)'),
    ('Q20_TLMM', 'y', 'GPIO chip, TLMM summary interrupt, gpiomux (board-q20-tlmm.c)'),
    ('Q20_TZ_WDT', 'y', 'TrustZone watchdog pet (board-q20-tzwdt.c). Sends nothing without q20_park= and the Q20Z block'),
    ('CRYPTO_SHA256', 'y', 'pet token = SHA-256(LE32(counter) || H). Uses sha256-generic (C implementation)'),
    ('BCMDHD', 'y', ''),
    ('BCMDHD_SW_OOB', 'y', 'software OOB as in BB10 (no -DHW_OOB)'),
    ('REGULATOR_PM8XXX', 'n', 'the PMIC regulators are left alone'),
    ('GPIO_PM8XXX', 'n', 'the PMIC GPIOs are left alone (32 kHz LPO candidates 41, 43, 44)'),
    ('PM8XXX_DEBUG', 'n', 'debugfs writes to arbitrary PMIC registers'),
]


def check_config(cfg):
    section('1. Configuration (kernel.config)' + (' [hardened test profile]' if HARDENED else ' [test profile]' if TEST
                                                  else ' [Android profile]' if ANDROID else ''))
    rules = CONFIG_RULES
    if ANDROID:
        over = dict(CONFIG_RULES_ANDROID)
        extra = list(CONFIG_RULES_ANDROID_EXTRA)
        # The Classic's drivers: both Android configurations have them.
        extra.append(('Q20_SD', 'y', 'microSD = SDCC3 (board-q20-sd.c). Registered only when the rails were handed over switched on. The PMIC is only read'))
        extra.append(('MMC_BLOCK', 'y', '/dev/mmcblk0 (read-only through the write-protect callback. Writable only with q20_sd=rw or rw-debug)'))
        # First picture. Only the fbdev core is enabled; FB_MSM (msm_fb, MDP4, mipi_dsi) stays off.
        over['FB'] = ('y', 'fbdev core (/dev/fb0). board-q20-display.c touches MDP and DSI only when q20_fb= is given (default off)')
        extra.append(('Q20_FB', 'y', 'first picture = MDP4 + DSI1 command mode (board-q20-display.c). Default q20_fb=off'))
        extra.append(('FB_MSM', 'n', 'the msm_fb, MDP4 and mipi_dsi drivers of the tree are not used (they call the clock framework and regulators)'))
        extra.append(('FRAMEBUFFER_CONSOLE', 'y', 'font (font_vga_8x16) and fbcon. With fbcon=map:9 on the command line no console attaches to the panel'))
        # Keyboard, touch screen, trackpad
        extra.append(('Q20_INPUT', 'y', 'keyboard (PM8922 keypad, polled over SSBI), touch (RMI4, GSBI11), trackpad (GSBI2). '
                                        'board-q20-input.c. Default q20_kbd=off q20_touch=off q20_tpad=off'))
        extra.append(('I2C_QUP', 'y', 'I2C master of the GSBIs (i2c-qup.c). board-q20-input.c registers the devices only when their switch is on'))
        extra.append(('KEYBOARD_PMIC8XXX', 'n', 'the pmic8xxx-keypad of the tree is not used (it needs pm8921-core)'))
        # Second core. platsmp-q20.c is built instead of platsmp.c (no SCM, SAW or ACC).
        over['Q20_FORCE_UP'] = ('n', 'platsmp-q20.c is what keeps CPU1 out of the present map. Without '
                                     'q20_smp=manual|boot on the command line CPU1 is not even in the possible map (default off). nosmp is honoured too')
        extra.append(('Q20_SMP', 'y', 'lets CPU1 out of the park stub of the loader (platsmp-q20.c, headsmp-q20.S). '
                                      'No TrustZone call (0x401), no SAW2 or Krait ACC write. Default q20_smp=off'))
        extra.append(('HOTPLUG_CPU', 'y', 'brought up late through /sys/devices/system/cpu/cpu1/online. platsmp-q20.c refuses to take it down'))
        # Adreno 225 bring-up and kgsl
        extra.append(('Q20_GPU', 'y', 'GPU bus and core clock (PLL8 128 MHz), power domain, reset, chip ID, GPU SMMU (board-q20-gpu.c). '
                                      'Default q20_gpu=off: no mapping, read or write, and kgsl is not initialised either. No RPM, TZ or PMIC write. '
                                      'Only with q20_gpu_mhz=192 (patch 0049, default 128) PLL8 1/2 = 192 MHz: VDD_DIG is read (patch 0052: the S3 word of the RPM status, request and ACK pages; '
                                      'with q20_rail_pmic=on the PM8922 S3 register over SSBI, read only) and the rate is refused without evidence of 1.05 V or more. '
                                      'Only with q20_gpu_mhz=200|228|266|320|400 (patch 0145) the rate comes from PLL2, which is then started (MODE alone) and kept running; '
                                      '320 and 400 need evidence of 1.15 V. Without such a value PLL2 is not written'))
        extra.append(('MSM_KGSL', 'y', 'kgsl and adreno. kgsl_core_init and kgsl_3d_init go ahead only with q20_gpu=kgsl|manual-kgsl'))
        extra.append(('MSM_KGSL_2D', 'n', 'z180 (the 2D core) is not used'))
        extra.append(('Q20_CLK_MEASURE', 'y', 'clock measurement (board-q20-clkmeas.c). Maps and creates /proc/q20_clk (root) only with q20_clkmeas=on or q20_mmfab= on the command line. '
                                              'A measurement writes only the debug multiplexer and the six counter registers, and restores them. With q20_mmfab=<kHz> it sends one RPM request, '
                                              'the multimedia fabric clock (patch 0041), which the display and the GPU need. No PLL or PMIC write'))
        # Patch 0050: gauge, charger state, TSENS, thermal protection. The other thermal drivers write to TSENS and the PMIC, so they stay off.
        extra.append(('Q20_BATT', 'y', '(patch 0050): board-q20-batt.c. Default q20_batt=off q20_thermal=off q20_chg=leave (no read, no write)'))
        extra.append(('THERMAL', 'y', '(patch 0050): /sys/class/thermal (only the zones of board-q20-batt.c are registered)'))
        extra.append(('THERMAL_TSENS8960', 'n', 'msm8960_tsens.c resets TSENS and writes thresholds. board-q20-batt.c only reads'))
        extra.append(('THERMAL_PM8XXX', 'n', 'pm8xxx-tm takes the PMIC over-temperature shutdown over into software (needs pm8921-core)'))
        extra.append(('THERMAL_MONITOR', 'n', 'msm_thermal throttles cpufreq and takes cores down (neither exists on this board)'))
        extra.append(('BATTERY_MAX17042', 'n', 'the max17042_battery of the tree writes to the gauge with the MAX17042 layout. board-q20-batt.c only reads'))
        extra.append(('KGSL_PER_PROCESS_PAGE_TABLE', 'y', 'only the code is built in. It is switched on by kgsl.perprocess=1 on the command line (patch 0037, default 0 = one table, one pool)'))
        # Patch 0051: SDC3 BAM and DML. The PIO-only rule of CONFIG_RULES_ANDROID_EXTRA is replaced.
        extra = [e for e in extra if e[0] != 'MMC_MSM_SPS_SUPPORT']
        extra.append(('MMC_MSM_SPS_SUPPORT', 'y', '(patch 0051): BAM/DML path of msm_sdcc. Used only when the device has dml_mem, bam_mem and bam_irq: '
                                                  'SDCC3 gets those resources only with q20_sd_dma=on (default PIO), SDCC4 (Wi-Fi) never does (PIO)'))
        extra.append(('SPS', 'y', '(patch 0051): SPS core. board-q20-sd.c registers the msm_sps device only with q20_sd_dma=on'))
        extra.append(('SPS_SUPPORT_BAMDMA', 'n', 'the BAM-DMA engine (0x12240000) is not used'))
        # Patches 0054, 0055: vibrator, sensor bus, chip detection, holster switch
        extra.append(('Q20_VIB', 'y', '(patch 0054): board-q20-vib.c. Default q20_vib=off (no read, no write). '
                                      'The only PMIC write is 0x04A, with the values 0x00 and 0xC8-0xF0 (2.5-3.0 V)'))
        # Patches 0142, 0143: notification LED
        extra.append(('Q20_LED', 'y', '(patch 0142): board-q20-led.c. Default q20_led=off (no read, no write); probe reads only. '
                                      'on: the PMIC writes are 0x143 = 3..5, 0x13F up to the colour\'s value at full, 0x140 = 0x40 and changes of '
                                      '0x13C bits 3:0, 0x13D bit 6, 0x14D bits 3:2, 0x12D bits 2:0, 0x130/0x144 bits 5:3 (q20l_wr refuses anything else). '
                                      'These register values lit the LED on a phone by hand, the value written while the bank ran; the driver\'s sequence as it is now is not run there yet'))
        extra.append(('LEDS_PM8XXX', 'n', 'the leds-pm8xxx of the tree needs pm8921-core. board-q20-led.c drives the RGB outputs itself'))
        extra.append(('PM8XXX_PWM', 'n', 'the pm8xxx-pwm of the tree needs pm8921-core. board-q20-led.c writes the LPG banks 3-5 itself'))
        extra.append(('PM8XXX_VIBRATOR', 'n', 'the pm8xxx-vibrator of the tree needs pm8921-core. board-q20-vib.c writes 0x04A only'))
        extra.append(('Q20_SENSORS', 'y', '(patches 0055, 0056): board-q20-sensors.c, board-q20-sensor-chips.c. Default q20_sensors=off (no read, no write). '
                                          'With probe: registers the GSBI12 I2C bus, reads the chip identification registers (two writes to 0x69 PWR_MGM only with wake), reads TLMM 58. '
                                          'With on: an I2C chip driver for each chip that matched (polled input, measures only while enabled). No TLMM, PMIC or regulator write'))
        # Patch 0057: Bluetooth UART (GSBI6 UARTDM) and BT_EN rfkill. SERIAL_MSM_HSL=n of the minimal profile changes.
        over['SERIAL_MSM_HSL'] = ('y', '(patch 0057): msm_serial_hs_lite. board-q20-bt.c registers one device, and only when q20_bt=on and GSBI6_CTRL is empty or '
                                       'UART (msm_serial_hsl.1 = /dev/ttyHSL1, GSBI6 UARTDM 0x16540000). With the default off nothing is registered')
        extra.append(('SERIAL_MSM_HSL_CONSOLE', 'n', '(patch 0057): the kernel console is not attached to the Bluetooth UART'))
        extra.append(('Q20_BT', 'y', '(patch 0057): board-q20-bt.c. Default q20_bt=off (no read, no write). With on: releases the GSBI6 reset, switches HCLK on briefly, '
                                     'configures TLMM 26-29 (func 2), 38 and 80, rfkill bcm4334 (blocked at boot). No PMIC, regulator or RPM write'))
        extra.append(('RFKILL', 'y', '(patch 0057): BT_EN switch as rfkill bcm4334 (registered blocked and persistent)'))
        extra.append(('RFKILL_INPUT', 'n', 'key presses do not change radio power'))
        extra.append(('BT', 'n', 'the kernel Bluetooth stack (hci_uart) is not used. The Android libbt-vendor speaks H4 over the tty'))
        # No sound card and nothing towards the audio DSP in the release configuration (patches 0065-0067). The test
        # configuration has the speaker card through the DSP BB10 left running (patches 0073-0077), off unless q20_audio=dsp or play.
        if TEST:
            extra.append(('SND_SOC', 'y', 'test (patches 0073-0077): ASoC for the speaker card of q20_audio=play only (SND_SOC_Q20_CLASSIC); '
                                          'no card device is registered without that switch value'))
            extra.append(('Q20_AUDIO_PLAY', 'y', 'test (patches 0073-0077): q20_audio=dsp adopts the shared-memory channel apr_audio_svc BB10 left open '
                                                 '(apr_tal_q20.c: no smd.c set-up, no SMSM, no other channel) and asks the DSP for its version; '
                                                 'q20_audio=play adds codec recognition with the satellite answered and the sound card. Amplifier: '
                                                 'off at boot, nothing switched until q20_audio_amp= gives its pin; then the card switches it '
                                                 'with the speaker path (patch 0089) and a test switch exists'))
            extra.append(('SND_SOC_Q20_CLASSIC', 'y', 'test (patch 0075): the speaker card (MultiMedia1 -> SLIMBUS_0_RX -> tabla_rx1), every gain at its '
                                                      'lowest when the card completes, no voice; the speaker widgets switch the amplifier '
                                                      'while a stream runs (patch 0089)'))
        else:
            extra.append(('SND_SOC', 'n', 'no ASoC sound card in the release configuration: sound through the codec is a test aid (CONFIG_Q20_AUDIO_PLAY)'))
            extra.append(('Q20_AUDIO_PLAY', 'n', 'playback through the audio DSP belongs to the test configuration only'))
        if TEST:
            extra.append(('SND_SOC_VOICE', 'y', 'test (patches 0125-0128): q6voice.c, msm-pcm-voice.c for the CS voice of the modem; nothing acts '
                                                'without q20_audio_voice=on (the transport refuses MVM, CVS and CVP, the card has no '
                                                'CS-Voice front end); with it only the listed commands (8i) and the AFE ports 0x4000/0x4001'))
        else:
            extra.append(('SND_SOC_VOICE', 'n', 'q6voice.c: voice through the DSP is a test aid of the test configuration '
                                                '(q20_audio_voice=on)'))
        extra.append(('SND_SOC_MSM8960', 'n', "the Sony machine driver (PMIC GPIO amplifiers, MBHC, AUX PCM GPIOs) does not fit the Classic"))
        extra.append(('MSM_PIL_QDSP6V4', 'n', 'no DSP firmware is ever loaded: the DSP is the one BB10 loaded'))
        extra.append(('MSM_ADSPRPC', 'n', 'ADSP RPC (adsprpc.c): its initcall creates an ION client before the board has an ION device (kernel panic at boot, phone, first speaker test kernel)'))
        extra.append(('MSM_AUDIO_QDSP6', 'n', 'not selected on the Classic (patch 0078): it would build the hardware codec devices and ADSP RPC, both ION users'))
        extra.append(('MSM_LPASS_8960', 'n', 'lpass-8960.c restarts the SoC when the audio DSP reports a fault. The DSP BB10 left running is not managed by Linux'))
        if TEST:
            extra.append(('Q20_AUDIO_PROBE', 'y', 'test (patches 0065-0067): board-q20-audio.c. Default q20_audio=off (no read, no write). state reads only; '
                                                  'probe writes the SLIMbus core clock (only when found off), the PLL4 vote (only when PLL4 is found stopped, '
                                                  'or with the word pll4vote also when it runs on another processor\'s vote, patch 0087), '
                                                  'the SLIMbus manager and PM GPIO 34 (0x171, bank select and bank 1 only)'))
            extra.append(('SLIMBUS', 'y', 'test: the SLIMbus core, for CONFIG_Q20_AUDIO_PROBE'))
            extra.append(('SLIMBUS_MSM_CTRL', 'y', 'test: the MSM SLIMbus manager driver. board-q20-audio.c registers its device only with q20_audio=probe (no BAM resource)'))
            extra.append(('WCD9310_CODEC', 'y', 'test: the wcd9xxx codec core driver (no ASoC codec driver). Its slave device is added only with q20_audio=probe'))
        else:
            extra.append(('Q20_AUDIO_PROBE', 'n', 'finding the codec over SLIMbus belongs to the test configuration only'))
            extra.append(('SLIMBUS', 'n', 'SLIMbus is used by the test configuration only (CONFIG_Q20_AUDIO_PROBE)'))
            extra.append(('WCD9310_CODEC', 'n', 'the codec core driver is used by the test configuration only (CONFIG_Q20_AUDIO_PROBE)'))
        # Patch 0092: WFI in the idle loop after the SPM check (board-q20-idle.c). Test configuration only until it was
        # tested on the phone; Q20_NO_WFI stays y in both (the idle loop spins unless q20_idle=wfi passes its check).
        if TEST:
            extra.append(('Q20_IDLE', 'y', 'test (patch 0092): board-q20-idle.c. Default q20_idle=spin (nothing read). survey reads the SAW2 registers '
                                           'of CPU0, CPU1 and L2 and the TLMM registers of GPIO 104 and the direct-connect slots; wfi also lowers the hlt '
                                           'counter (1 -> 0) when every SPM that could act on a WFI is off or starts at 03 0F and the L2 SPM is off. '
                                           'No SAW2, TLMM or PMIC write. Retention and power collapse are marked unsupported in pm-data.c'))
        else:
            extra.append(('Q20_IDLE', 'n', 'WFI in the idle loop after the SPM check (patch 0092) belongs to the test configuration until it was tested on the phone'))
        # Patches 0096-0099, 0106: the torch (MAX77387 at 0x4A on GSBI8). Test configuration only until it was tested on the phone.
        if TEST:
            extra.append(('Q20_TORCH', 'y', 'test (patches 0097-0099, 0106): board-q20-torch.c. Default q20_torch=off (no read, no write). on: LVS4 read over SSBI, '
                                            'GSBI8 registered after the checks of board-q20-gsbi8.c, chip registers read at boot; the chip is written only '
                                            'with BB10\'s values (0x0E = 0x80: no chip timer), at boot (0x08 off, 0x0E), a switch-on and an off (item 8b). '
                                            'One PMIC write, at a panic only: LVS4 off (q20_torch_lvs4_off). No TLMM, regulator or RPM write'))
            extra.append(('Q20_GSBI8_I2C', 'y', 'test (patch 0096): board-q20-gsbi8.c, selected by Q20_TORCH. Adapter 8 only after the pins, the QUP MD/NS '
                                                '(24 MHz), PLL8 and GSBI8_CTRL were found as expected. GSBI8_CTRL is never written (shared mode); no PLL8 vote'))
        else:
            extra.append(('Q20_TORCH', 'n', 'the torch (patches 0096-0099, 0106) belongs to the test configuration until it was tested on the phone'))
            extra.append(('Q20_GSBI8_I2C', 'n', 'the GSBI8 bus (patch 0096) is used by the torch of the test configuration only'))
        # Patch 0100: camera power and sensor ID probe (board-q20-camera.c). Test configuration only.
        if TEST:
            extra.append(('Q20_CAMERA_PROBE', 'y', 'test (patch 0100): board-q20-camera.c. Default q20_cam=off (no read, no write). on: GSBI4 registered '
                                                   'after the checks, camera pins, CAMCLK0/1, RPM words and PMIC bits of L12/L16 read; power only through '
                                                   '"echo probe rear|front" (TLMM 22/25/1/4/5, CAMCLK CC, RPM L16/L12 with BB10\'s words; item 8c)'))
        else:
            extra.append(('Q20_CAMERA_PROBE', 'n', 'the camera power and ID probe (patch 0100) belongs to the test configuration'))
        # Patches 0111-0113: camera capture (board-q20-camera-capture.c) and the V4L2 core. Test configuration only.
        if TEST:
            extra.append(('Q20_CAMERA_CAPTURE', 'y', 'test (patch 0112): board-q20-camera-capture.c. Default off (nothing runs). q20_cam=v4l2: two V4L2 '
                                                     'capture nodes and /proc/q20_cam_cap; power through q20_cam_hold (patch 0111); camera clocks, VFE '
                                                     'footswitch, CSIPHY/CSID/ISPIF/VFE and the VFE SMMU (items 7, 8, 8c)'))
            extra.append(('MEDIA_SUPPORT', 'y', 'test (patch 0113): the V4L2 core for the camera capture nodes'))
            extra.append(('VIDEO_V4L2', 'y', 'test (patch 0113)'))
            extra.append(('VIDEOBUF2_CORE', 'y', 'test (patch 0113): selected by Q20_CAMERA_CAPTURE'))
            extra.append(('RC_CORE', 'n', 'test (patch 0113): no remote-control or IR code with the media core'))
            extra.append(('VIDEO_CAPTURE_DRIVERS', 'n', 'test (patch 0113): no other capture driver (no msm_camera, no USB video, no VCAP)'))
            extra.append(('MSM_CAMERA', 'n', 'the vendor camera stack (it needs the user-space daemon and the clock, bus and IOMMU drivers)'))
        else:
            extra.append(('Q20_CAMERA_CAPTURE', 'n', 'camera capture (patches 0111-0113) belongs to the test configuration'))
            extra.append(('MEDIA_SUPPORT', 'n', 'the media core comes with the camera capture of the test configuration only'))
        # Patches 0102-0104: Krait clock switch by the multiplexer, slower polls while blanked. Test configuration only.
        if TEST:
            extra.append(('Q20_CPUFREQ_MUX', 'y', 'test (patch 0102): board-q20-cpufreq.c. Default q20_cpufreq=off. on: /proc/q20_cpufreq, cores left at 1512 MHz; '
                                                  '"echo 384|756|1512" writes each core\'s L2CPMR mux fields from that core (item 8d). No voltage, PLL, RPM or SPM write'))
            extra.append(('Q20_SCREENOFF', 'y', 'test (patch 0103): board-q20-screenoff.c. Default q20_screenoff=off. on: slower keypad, display, holster, USB, '
                                                'TSENS and gauge polls while the backlight is at 0; the watchdog pets unchanged; no hardware access (item 8d)'))
        else:
            extra.append(('Q20_CPUFREQ_MUX', 'n', 'the Krait clock switch (patch 0102) belongs to the test configuration'))
            extra.append(('Q20_SCREENOFF', 'n', 'the screen-off poll slow-down (patch 0103) belongs to the test configuration'))
        # Patches 0107-0109: charge supervisor, standby while blanked. Test configuration only.
        if TEST:
            extra.append(('Q20_CHARGE', 'y', 'test (patches 0107, 0110): the end of board-q20-batt.c. Default q20_charge=off. on (with '
                                             'q20_batt=on,rt,adc, q20_chg=leave): starts and stops a charge as BB10 does over its 6-53 C rows, '
                                             'PMIC 0x205 IBAT_MAX 425/1075 mA, 0x213 0x34/0x37 and 0x216 bit 7 only, off until reboot on any error (item 7)'))
            extra.append(('Q20_STANDBY', 'y', 'test (patches 0108, 0115): board-q20-standby.c and the ends of board-q20-display.c, -clkmeas.c. '
                                              'Default q20_standby=off. on: panel Display Off (28h/29h), MM fabric request 0 while the GPU '
                                              'sleeps and no camera is held, while blanked (items 7, 8e)'))
            extra.append(('Q20_GPU_RATE', 'y', 'test (patches 0146-0147): "echo rate <MHz> > /proc/q20_gpu" in board-q20-gpu.c and kgsl_q20_core_rate in '
                                               'kgsl_pwrctrl.c. Nothing happens until root writes it. Then gfx3d_clk goes to another row of q20_gpu_mhz= by '
                                               'programming the bank not in use and switching the glitch-free mux (set_rate_mnd_banked), under the gates of the boot: '
                                               'the VDD_DIG readings read again (no RPM request, no PMIC write) and PLL2 started as in patch 0145'))
            extra.append(('Q20_MODEM', 'y', 'test (patches 0116-0117): board-q20-modem.c. Default q20_modem=off (nothing). cntl: /dev/smdcntl0-9 '
                                            'adopt the ten QMUX control channels at their first open (SMEM fields of an open channel, our FIFO '
                                            'half, APCS IPC bit 3), QMI allow-list (item 8g)'))
            extra.append(('MSM_SMD_PKT', 'n', 'test (patch 0117): smd_pkt.c would load the modem through PIL when opened and uses the smdcntl names'))
            extra.append(('MSM_RMNET', 'n', 'test (patch 0117): msm_rmnet.c would load the modem through PIL when opened'))
            extra.append(('MSM_BAM_DMUX', 'n', 'test (patch 0118): bam_dmux.c would reset the whole A2 BAM; board-q20-bamdmux.c runs it as BB10 does'))
        else:
            extra.append(('Q20_MODEM', 'n', 'the QMUX control channels (patch 0116) belong to the test configuration'))
            extra.append(('Q20_GPU_RATE', 'n', 'the GPU clock rate switch without a boot (patch 0146) belongs to the test configuration'))
            extra.append(('Q20_CHARGE', 'n', 'the charge supervisor (patch 0107) belongs to the test configuration'))
            extra.append(('Q20_STANDBY', 'n', 'standby while blanked (patch 0108) belongs to the test configuration'))
        if TEST:
            over['INITRAMFS_SOURCE'] = (('re', '^"%s"$' % re.escape(TEST_INITRAMFS)),
                                        'test initramfs (busybox + initramfs/test/init)')
            if HARDENED:
                over['INITRAMFS_SOURCE'] = (('re', r'^""$'), 'hardened: no built-in initramfs (no busybox, no /init with a shell '
                                                             'on the USB serial port). The Android ramdisk comes through ATAG_INITRD2')
            if HARDENED:
                # What the fragment hardened.config changes in the test configuration.
                extra.append(('DEVMEM', 'n', 'hardened: no /dev/mem'))
                extra.append(('Q20_INPUT_LOG', 'n', 'hardened: no input event log (typed text, touch positions; the kernel log goes to the RAM console)'))
                extra.append(('SECURITY_DMESG_RESTRICT', 'y', 'hardened: the kernel log is for readers with CAP_SYSLOG only'))
                extra.append(('STRICT_MEMORY_RWX', 'y', 'hardened: kernel text read-only, data not executable (sections padded to 1 MiB; items 5 and 6 see the layout)'))
                extra.append(('KALLSYMS_ALL', 'n', 'hardened: no data symbols in /proc/kallsyms'))
                extra.append(('MAGIC_SYSRQ', 'n', 'hardened: no SysRq key and no /proc/sysrq-trigger'))
                extra.append(('SYN_COOKIES', 'y', 'hardened: SYN cookies (net.ipv4.tcp_syncookies)'))
                extra.append(('DEFAULT_MMAP_MIN_ADDR', ('re', '^32768$'), 'hardened: no mapping below 32768 from the start'))
                extra.append(('LSM_MMAP_MIN_ADDR', ('re', '^32768$'), 'hardened: SELinux asks for mmap_zero below 32768'))
            else:
                extra.append(('DEVMEM', 'y', 'test: registers are read from the shell with busybox devmem'))
                extra.append(('Q20_INPUT_LOG', 'y', 'test: input events in the kernel log and in /proc/q20_input_trace (patch 0061)'))
            extra.append(('Q20_TMPFS_USER_XATTR', 'y', 'test: user.* attributes on tmpfs, for /data on tmpfs (androidboot.q20.data=ram)'))
        else:
            # The test aids q20_android_defconfig leaves out (patch 0064).
            extra.append(('DEVMEM', 'n', '/dev/mem exists in the test configuration only'))
            extra.append(('Q20_INPUT_LOG', 'n', 'the input event log (typed text, touch positions; the kernel log goes to the RAM console) belongs to the test configuration only'))
            extra.append(('Q20_TMPFS_USER_XATTR', 'n', 'user.* attributes on tmpfs (kernel memory without a limit) belong to the test configuration only'))
            extra.append(('SECURITY_DMESG_RESTRICT', 'y', 'the kernel log is for readers with CAP_SYSLOG only'))
        rules = [(s, over[s][0], over[s][1]) if s in over else (s, w, y) for s, w, y in CONFIG_RULES] + extra
    for sym, want, why in rules:
        val = cfg.get('CONFIG_' + sym, 'n')
        if want in ('y', 'n'):
            ok = (val == want)
        elif want[0] == 're':
            ok = re.match(want[1], val) is not None
        else:
            ok = val.isdigit() and int(val) >= want[1]
        row('OK' if ok else 'FAIL', 'CONFIG_%s=%s' % (sym, val), why)
    for sym in ('Q20_WDT_DEFAULT_DEADMAN', 'Q20_WDT_MAX_SECONDS', 'Q20_BREADCRUMB_PHYS',
                'Q20_RAM_CONSOLE_PHYS', 'Q20_RAM_CONSOLE_SIZE', 'Q20_TRACE_WINDOW_START',
                'Q20_TRACE_WINDOW_END', 'MSM_WATCHDOG', 'MSM_SCM', 'SMP'):
        row('note', 'CONFIG_%s=%s' % (sym, cfg.get('CONFIG_' + sym, 'n')))


# ---------------------------------------------------------------- 2-4. vmlinux

IMEM_PHYS = (0x2A03F000, 0x2A040000)
IMEM_VIRT = (0xFA00A000, 0xFA00B000)     # MSM_IMEM_BASE, mach/msm_iomap.h line 69
IMEM_PFN = 0x0002A03F
SDCC1_PHYS = (0x12400000, 0x12402000)    # MSM_SDC1_BASE (devices-8960.c)
# Top of RAM: reset_info, preserved memory (stock objects + free space), ring buffer, ramdump descriptor.
# It is the gap between the Linux banks (0x90000000-0xBF0FFFFF, 0xC0000000-), so the only addresses the
# kernel has a reason to know are the two inside the trace window (breadcrumb page, ram_console).
RAMTOP = (0xBF1F6000, 0xC0000000)

# Present in the image but not registered by the Q20 board, so nothing may reference them.
# They may only reference each other within this list.
DEAD_OK = re.compile(
    r'^(msm_device_sdc[1-5]|resources_sdc[1-5]|msm_sdcc_devices|msm_add_sdcc'
    r'|msm8960_pc_cntr|msm8960_resources_pccntr|msm_device_tz_log|tzlog_resources'
    r'|msm_device_otg|resources_otg|msm_device_gadget_peripheral|resources_gadget_peripheral'
    r'|msm8960_device_otg|msm8960_device_gadget_peripheral|resources_hsusb'
    r'|msm_device_hsusb_host|resources_hsusb_host|msm_device_hsic_host|resources_hsic_host'
    r'|msm_fb_register_device'
    r'|msm8960_device_ssbi_pmic|resources_ssbi_pmic|msm_gpio_device'
    r')$')
# msm8960_device_*: the real names of the USB devices in this tree (devices-8960.c). q20_android_defconfig
# does not use them either; it registers the q20_usb_*_device of board-q20-usb.c.
DEAD_SEEDS = re.compile(r'^(msm_device_sdc[1-5]|msm_add_sdcc|msm_sdcc_devices|msm_device_otg'
                        r'|msm8960_device_otg|msm8960_device_gadget_peripheral'
                        r'|msm_device_gadget_peripheral|msm_device_hsusb_host|msm_device_hsic_host'
                        r'|msm_fb_register_device|msm8960_device_ssbi_pmic|msm_gpio_device)$')

# ABSENT entries skipped with --android (Wi-Fi uses the MMC core and the SDCC driver, the TFT watchdog uses SSBI).
ABSENT_NOT_ANDROID = ('MMC core and SDCC driver', 'SSBI (PMIC bus)')
# Checked with --android only.
ABSENT_ANDROID = [
    (r'^(pm8xxx_gpio_.*|pm8xxx_mpp_.*|pm8xxx_vreg_.*|pm8xxx_irq_.*|pm8xxx_debug_.*|pm8921_.*)$',
     'pm8921-core and the PMIC GPIO, regulator and IRQ drivers'),
    (r'^bcmsdh_enable_hw_oob_intr$', 'bcmdhd hardware OOB path (-DHW_OOB)'),
]
ABSENT = [
    (r'^(msm_restart|msm_set_restart_mode|set_dload_mode|dload_mode_addr|restart_reason|msm_restart_init'
     r'|msm_restart_prepare|download_mode|dload_set|in_panic)$', 'mach-msm/restart.c (download-mode cookie, IMEM)'),
    (r'^(msm_dump_table_register|msm_cache_dump_.*|msm_memory_dump_.*)$', 'IMEM dump table'),
    (r'^(pm8921_charger_.*|pm8921_chg_.*|pm_chg_.*|pm8921_bms_.*|pm8xxx_.*|pm8921_probe)$', 'PM8921 charger and PMIC core'),
    (r'^(mmc_add_host|mmc_alloc_host|mmc_rescan|msmsdcc_.*|mmc_blk_.*)$', 'MMC core and SDCC driver'),
    (r'^(ssbi_write|msm_ssbi_write|ssbi_.*)$', 'SSBI (PMIC bus)'),
    (r'^(msm_fb_probe|msm_fb_init|mdp_probe|mdp4_.*|mipi_dsi_.*)$', 'MDP and panel drivers'),
    (r'^(msm_serial_.*|msm_hsl_.*|msm_hs_.*probe)$', 'MSM UART drivers'),
]
# Android profiles (patch 0057): msm_serial_hs_lite (msm_hsl_*, msm_serial_hsl_*) is the Bluetooth UART and may be present.
# msm_serial.c and msm_serial_hs.c (DMA) must still be absent.
ABSENT_DRIVERS_NARROW = {
    'MSM UART drivers': (r'^(msm_serial_(?!hsl_).*|msm_hs_.*probe)$',
                         '(patch 0057): only msm_serial_hs_lite is present (board-q20-bt.c registers one GSBI6 UART with q20_bt=on). '
                         'msm_serial.c and msm_serial_hs.c: '),
}
PRESENT_ANDROID = ['q20_usb_init', 'q20_usb_xo_get', 'q20_usb_xo_mode_vote', 'q20_usb_register_vbus_sn',
                   'q20_stay_awake_init', 'q20_awake_pm_event', 'msm_otg_probe', 'ci13xxx_msm_probe', 'android_probe',
                   'q20_tft_init', 'q20_tft_probe', 'q20_tft_update', 'msm_ssbi_probe',
                   'q20_tlmm_init', 'q20_wifi_init', 'q20_sdc4_device', 'q20_pll8_enable', 'msmsdcc_probe',
                   'q20_sdc4_translate_vdd', 'dhd_module_init', 'dhd_enable_oob_intr',
                   'q20_tz_block_init', 'q20_tz_start', 'q20_tz_timer_fn', 'q20_tz_smc', 'sha256_generic_mod_init']
ABSENT_MINIMAL = ['q20_usb_init', 'q20_usb_register_vbus_sn', 'q20_stay_awake_init',
                 'q20_tft_init', 'q20_tft_probe', 'q20_tlmm_init', 'q20_wifi_init', 'q20_sdc4_device',
                 'q20_tz_block_init', 'q20_tz_start', 'q20_tz_smc']
# Physical addresses of the SD controllers and of the PMIC arbiter SSBI. Only SDCC1 is forbidden (SDCC1_PHYS above);
# for the others each holder is reported as a resource of a device the board registers or of one it does not (DEAD_OK).
SDCC_OTHER_PHYS = [('SDCC2', 0x12140000), ('SDCC3', 0x12180000), ('SDCC4', 0x121C0000), ('SDCC5', 0x12200000)]
SDCC_SPAN = 0x3000
SDCC4_OK = re.compile(r'^q20_sdc4_resources$')
# Android profiles: SDCC3, which board-q20-sd.c registers when the rails are on.
SDCC3_OK = re.compile(r'^q20_sdc3_resources$')
# Android profiles: SDCC1, which board-q20-emmc.c registers behind its write fence (CONFIG_Q20_EMMC, in the test
# configuration since patch 0156 and in q20_android_defconfig since 0157). Accepted only when the fence is in the
# image: the request filter (q20_emmc_request) and the hook that installs it before the card is looked at
# (q20_emmc_translate_vdd).
SDCC1_OK = re.compile(r'^q20_sdc1_resources$')
SDCC1_FENCE = ('q20_emmc_request', 'q20_emmc_translate_vdd')
PRESENT_DRIVERS = ['q20_secondary_entry', 'q20_smp_boot', 'q20_smp_release', 'q20_smp_drain_gic',
                   'q20_sd_init', 'q20_sd_setup', 'q20_sd_pll8_enable', 'q20_sd_wpswitch', 'q20_sdc3_device', 'mmc_blk_probe',
                   'q20_sd_translate_vdd', 'q20_sd_rail_get_voltage', 'q20_sd_dbg_request', 'q20_sd_dbg_set_ios',
                   # first picture
                   'q20_fb_init', 'q20_fb_setup', 'q20_fb_map', 'q20_fb_run', 'q20_fb_frame', 'q20_fb_step_dsi', 'q20_fb_step_mdp',
                   # keyboard, touch, trackpad
                   'q20_input_init', 'q20_kbd_setup', 'q20_touch_setup', 'q20_oj_setup', 'q20_kbd_work_fn', 'q20_kbd_read_rows',
                   'q20_touch_thread', 'q20_oj_thread', 'q20_in_pll8_enable', 'q20_in_i2c_read', 'qup_i2c_probe', 'qup_i2c_xfer',
                   # GPU bring-up and kgsl
                   'q20_gpu_init', 'q20_gpu_setup', 'q20_gpu_map', 'q20_gpu_step_core', 'q20_gpu_step_id', 'q20_gpu_step_smmu',
                   'q20_gpu_step_register', 'q20_gpu_kgsl_wanted', 'q20_gpu_abort_sync', 'kgsl_core_init', 'adreno_probe',
                   # clock measurement
                   'q20_clk_init', 'q20_clk_show',
                   # CPU clock and rail read-out, flip interval histogram, q20_gpu_mhz=
                   'q20_cpu_peek', 'q20_cpu_measure_locked', 'q20_fb_flip_hist_show', 'q20_gpu_rate_decide', 'q20_gpu_mhz_setup',
                   # patch 0145: the GPU's clock from PLL2, and the camera's side of that PLL
                   'q20_gpu_pll2_start', 'q20_gpu_pll2_camera', 'q20_gpu_rates',
                   # patch 0050: gauge, charger state, TSENS, thermal protection
                   'q20b_init', 'q20b_setup', 'q20t_setup', 'q20c_setup', 'q20b_work_fn', 'q20t_work_fn', 'q20t_read', 'q20g_read',
                   'q20b_pm_wr', 'q20c_masked_write', 'q20a_convert', 'q20b_gsbi3_resources', 'q20_pmic_irq_blk_lock',
                   # patch 0051: SDC3 BAM
                   'q20_sd_late', 'q20_sps_device', 'q20_sdc3_pio_device',
                   # patches 0054, 0055: vibrator, sensor bus, chip detection, holster switch
                   'q20v_init', 'q20v_setup', 'q20v_enable', 'q20v_timer_fn', 'q20v_check_fn', 'q20v_emergency_stop',
                   'q20v_restart', 'q20v_power_off', 'q20v_panic_event', 'q20v_reboot_event', 'q20v_arb_cmd',
                   # patch 0142: notification LED
                   'q20l_init', 'q20l_setup', 'q20l_wr', 'q20l_rmw', 'q20l_dump', 'q20l_program', 'q20l_apply_fn', 'q20l_blink_fn',
                   'q20l_reboot_event',
                   'q20s_init', 'q20s_setup', 'q20s_bus_up', 'q20s_probe', 'q20s_hall_init', 'q20s_hall_fn',
                   'q20s_pll8_enable', 'q20s_gsbi12_resources',
                   # patch 0056: sensor chip drivers (board-q20-sensor-chips.c), gyroscope detection
                   'q20s_bind_chips', 'q20s_chips_register', 'q20s_chips_add', 'q20s_chip_probe', 'q20s_work_fn',
                   'q20s_enable_store',
                   # patch 0057: Bluetooth UART and BT_EN rfkill (board-q20-bt.c), msm_serial_hs_lite
                   'q20bt_init', 'q20bt_setup', 'q20bt_set_block', 'q20bt_pll8_enable', 'q20bt_proc_show',
                   'q20bt_uart_resources', 'msm_serial_hsl_probe',
                   # patch 0058: GSBI protocol 4 on the BT port, GSBI6_CTRL and MR1 in /proc/q20_bt (only while open)
                   'msm_hsl_q20_gsbi', 'q20bt_proc_uart']
# The Adreno 225 microcode built in through CONFIG_EXTRA_FIRMWARE (gpu-fw.sha256).
GPU_FW_SYMBOLS = ['_fw_a225_pm4_fw_bin', '_fw_a225_pfp_fw_bin']
# Microcode that no kernel of this series may hold: a225p5_pm4.fw (patch level 5) has no licence that allows passing
# it on. kgsl asks the file system for it when the chip id says patch level 5.
GPU_FW_NEVER = ['_fw_a225p5_pm4_fw_bin']
# Test aids that only the test configuration builds (patch 0061: CONFIG_Q20_INPUT_LOG).
PRESENT_TEST_AIDS = ['q20_in_trace_show', 'q20_in_trace_open']
# Test aid of the test configuration (patch 0092, CONFIG_Q20_IDLE): WFI in the idle loop after the SPM check.
PRESENT_IDLE = ['q20_idle_setup', 'q20_idle_early', 'q20_idle_late', 'q20_idle_saw_base', 'q20_idle_read_saw', 'q20_idle_judge',
                'q20_idle_set', 'q20_idle_wfi_off', 'q20_idle_timer_fn', 'q20_idle_proc_show', 'q20_idle_proc_write']
# Test aid of the test configuration (patches 0096-0099, 0106, CONFIG_Q20_TORCH): the torch on GSBI8.
PRESENT_TORCH = ['q20_gsbi8_i2c_up', 'q20_gsbi8_pll8_enable', 'q20_gsbi8_config_gpio', 'q20_gsbi8_resources', 'q20_torch_setup',
                 'q20_torch_init', 'q20_torch_find', 'q20_torch_rd', 'q20_torch_wr', 'q20_torch_dark', 'q20_torch_work_fn',
                 'q20_torch_watch_fn', 'q20_torch_timer_fn', 'q20_torch_pm_event', 'q20_torch_reboot_event', 'q20_torch_panic_event',
                 'q20_torch_lvs4_off', 'q20_torch_allowed', 'q20_torch_setup_seq', 'q20_thermal_soc_level']
ABSENT_NO_TORCH = r'^(q20_torch_.*|q20_gsbi8_.*|q20_thermal_soc_level)$'
# Test aid of the test configuration (patch 0100, CONFIG_Q20_CAMERA_PROBE): camera power and sensor ID probe.
PRESENT_CAMERA = ['q20_cam_setup', 'q20_cam_init', 'q20_cam_bus_up', 'q20_cam_probe', 'q20_cam_rpm_send', 'q20_cam_i2c_read',
                  'q20_cam_pin_set', 'q20_cam_pin_cfg', 'q20_cam_emergency', 'q20_cam_pins', 'q20_cam_rails', 'q20_cam_reads',
                  'q20_cam_up_rear', 'q20_cam_up_front', 'q20_cam_down_rear', 'q20_cam_down_front']
ABSENT_NO_CAMERA = r'^q20_cam_.*$'
# Test aid of the test configuration (patches 0116-0117, CONFIG_Q20_MODEM): the QMUX control channels.
PRESENT_MODEM = ['q20_mdm_setup', 'q20_mdm_init', 'q20_mdm_open', 'q20_mdm_read', 'q20_mdm_write', 'q20_mdm_poll', 'q20_mdm_irq',
                 'q20_mdm_kick', 'q20_mdm_fifo_put', 'q20_mdm_qmi_check', 'q20_mdm_allowed', 'q20_mdm_panic_event',
                 'q20_mdm_reboot_event',
                 'q20_bd_early', 'q20_bd_prepare', 'q20_bd_attach', 'q20_bd_w', 'q20_bd_wr_ok', 'q20_bd_irq', 'q20_bd_xmit', 'q20_bd_ioctl', 'q20_bd_init',
                 'q20_bd_quiesce', 'q20_bd_proc_show', 'q20_bd_reboot_event', 'q20_bd_watch_fn', 'q20_bd_smp_fn', 'q20_bd_diag_fn',
                 'q20_a2_map_io', 'q20_devmem_ok']
ABSENT_NO_MODEM = r'^(q20_(mdm|bd|a2)_.*|q20_devmem_ok)$'
# Both Android configurations (patch 0158): a GPU that BB10 left at work finishes before Linux uses any memory.
PRESENT_HANDOFF = ['q20_gpu_quiet']
# Test aid of the test configuration (patches 0111-0113, CONFIG_Q20_CAMERA_CAPTURE): camera capture.
PRESENT_CAPTURE = ['q20_cam_hold', 'q20_cam_unhold', 'q20_cam_bus', 'q20_cap_setup', 'q20_cap_init', 'q20_cap_i2c_write',
                   'q20_cap_irq', 'q20_cap_rt', 'q20_cap_panic_event', 'q20_cap_s5k3h7_init',
                   'q20_cap_ov8835_init', 'q20_cap_a2030_init']
ABSENT_NO_CAPTURE = r'^(q20_cap_.*|q20_cam_hold|q20_cam_unhold|vb2_.*|video_register_device|v4l2_ctrl_handler_init)$'
# Test aids of the test configuration (patches 0102-0104): Krait clock switch, screen-off polls.
PRESENT_POWER = ['q20_cf_setup', 'q20_cf_init', 'q20_cf_peek', 'q20_cf_cpmr_get', 'q20_cf_cpmr_set', 'q20_cf_on_cpu', 'q20_cf_regs',
                 'q20_cf_cpmr', 'q20_so_setup', 'q20_so_init', 'q20_so_ms', 'q20_so_s', 'q20_so_matrix', 'q20_so_sides', 'q20_so_rotate',
                 'q20_so_fb_frame', 'q20_so_key', 'q20_so_screen', 'q20_so_polls']
ABSENT_NO_POWER = r'^(q20_cf_.*|q20_so_.*)$'
# Test aids of the test configuration (patches 0107-0109, CONFIG_Q20_CHARGE, CONFIG_Q20_STANDBY).
PRESENT_NIGHT4 = ['q20_charge_step', 'q20_charge_check', 'q20_charge_fast_poll', 'q20k_wr', 'q20k_start', 'q20k_stop', 'q20k_set_ibat',
                  'q20k_setup',
                  'q20_sb_screen', 'q20_sb_work_fn', 'q20_sb_setup', 'q20_sb_init', 'q20_fb_sb_panel', 'q20_clk_sb_mmfab',
                  'q20_clk_sb_mmfab_last', 'q20_sb_gpu_prepare', 'q20_sb_gpu_unprepare', 'q20_sb_rest_work_fn', 'q20_so_active',
                  'q20_sb_camera']
ABSENT_NO_NIGHT4 = r'^(q20k_.*|q20_charge_.*|q20_sb_.*|q20_fb_sb_.*|q20_clk_sb_.*|q20_gpu_sb_.*)$'
# Test aid of the test configuration (patches 0146-0147, CONFIG_Q20_GPU_RATE): the GPU clock rate switch without a boot.
PRESENT_GPU_RATE = ['q20_gpu_rate_switch', 'q20_gpu_rate_flip', 'q20_gpu_rpm_peek', 'q20_gpu_clk_core_enable_locked',
                    'kgsl_q20_core_rate']
ABSENT_NO_GPU_RATE = r'^(q20_gpu_rate_(switch|flip|show)|q20_gpu_rpm_peek|q20_gpu_vdd_now|q20_gpu_clk_core_enable_locked|q20_gpu_sw|' \
                     r'q20_gpu_cc_lock|kgsl_q20_core_rate)(\.(constprop|part|isra)\.\d+)*$'
# Test aid of the test configuration (patches 0065-0067: CONFIG_Q20_AUDIO_PROBE): the codec probe over SLIMbus.
PRESENT_AUDIO_PROBE = ['q20_au_init', 'q20_au_setup', 'q20_au_slim_clk_enable', 'q20_au_pm_write', 'msm_slim_probe',
                       'wcd9xxx_slim_probe']
# msm_slim_ctrl itself is a device of devices-8960.c that every MSM8960 kernel has and nothing registers.
ABSENT_NO_AUDIO_PROBE = r'^(q20_au_.*|msm_slim_(?!ctrl$).*|slim_add_numbered_controller|slim_register_board_info|wcd9xxx_.*' \
                        r'|q20_apr_.*|q20_snd_.*|apr_tal_.*|apr_register|q6asm_open_write|afe_port_start|adm_open|tabla_codec_probe' \
                        r'|voc_.*|voice_apr_register|q20_voc_.*|q20_audio_voice)$'
# Test aid of the test configuration (patches 0073-0077: CONFIG_Q20_AUDIO_PLAY): playback through the DSP BB10 left running.
PRESENT_AUDIO_PLAY = ['q20_apr_attach', 'q20_apr_kick', 'q20_apr_fifo_put', 'apr_tal_open', 'apr_tal_write', 'q20_snd_probe',
                      'q20_snd_gains_down', 'q20_au_osr_enable', 'q20_au_amp_drive', 'q20_au_amp_store', 'core_get_adsp_version',
                      'q20_asm_buf_get', 'q20_core_version_reply', 'q20_au_slim_write', 'q20_au_log_rx']
# Test aid of the test configuration (patches 0125-0128: CONFIG_SND_SOC_VOICE): the CS voice of the modem through the DSP, with
# q20_audio_voice=on only. q6voice.c with the Q20 port and call-type guard, the transport's list of voice commands (item 8i).
PRESENT_AUDIO_VOICE = ['voc_start_voice_call', 'q20_voc_start_ok', 'q20_apr_voice_ops', 'q20_audio_voice',
                       'q20_au_voice_setup']
# Never in the test configuration either: dsp_debug.c (writes the DSP's NMI), apr_tal.c (sets up smd.c channels),
# the PIL loaders of the DSP and lpass-8960.c (restarts the SoC on a DSP fault).
ABSENT_AUDIO_PLAY = ['dsp_open', 'dsp_write', 'apr_smd_probe', 'apr_tal_notify',
                     'pil_q6v4_init_image', 'pil_q6v4_boot', 'lpass_fatal_fn', 'msm8960_audrx_init',
                     # patches 0078-0080: no ADSP RPC, no hardware codec devices (ION users)
                     'fastrpc_device_init', 'audio_aio_open', 'aac_in_init', 'audio_mp3_init', 'audio_in_open']
# Must be absent from the Android configurations too: the trustzone power policy of kgsl (SCM calls).
ABSENT_DRIVERS = ['kgsl_pwrscale_policy_tz', 'tz_init', 'tz_idle', 'tz_sleep', 'z180_probe']
ABSENT_NO_DRIVERS = ['q20_secondary_entry', 'q20_smp_boot', 'q20_smp_release',
                     'q20_emmc_init', 'q20_emmc_request', 'q20_emmc_translate_vdd', 'q20_sdc1_resources', 'q20_sdc1_device',
                     'q20_sd_init', 'q20_sd_setup', 'q20_sd_pll8_enable', 'q20_sd_wpswitch', 'q20_sdc3_device', 'q20_sdc3_resources',
                     'q20_sd_translate_vdd', 'q20_sd_rail_get_voltage', 'q20_sd_dbg_request', 'q20_sd_dbg_set_ios',
                     'q20_fb_init', 'q20_fb_setup', 'q20_fb_map', 'q20_fb_run', 'q20_fb_frame', 'q20_fb_step_dsi', 'q20_fb_step_mdp',
                     'register_framebuffer', 'fb_open',
                     'q20_input_init', 'q20_kbd_setup', 'q20_touch_setup', 'q20_oj_setup', 'q20_kbd_work_fn', 'q20_kbd_read_rows',
                     'q20_touch_thread', 'q20_oj_thread', 'q20_in_pll8_enable', 'q20_in_i2c_read', 'qup_i2c_probe', 'qup_i2c_xfer',
                     'q20_in_gsbi11_resources', 'q20_in_gsbi2_resources',
                     'q20_gpu_init', 'q20_gpu_setup', 'q20_gpu_map', 'q20_gpu_step_core', 'q20_gpu_step_id', 'q20_gpu_step_smmu',
                     'q20_gpu_step_register', 'q20_gpu_kgsl_wanted', 'q20_gpu_abort_sync', 'kgsl_core_init', 'adreno_probe',
                     'q20_kgsl_3d0', 'q20_gpu_ion_device', '_fw_a225_pm4_fw_bin', '_fw_a225_pfp_fw_bin',
                     'q20_clk_init', 'q20_clk_show', 'q20_clk_list',
                     'q20_cpu_peek', 'q20_cpu_measure_locked', 'q20_cpu_dom', 'q20_fb_flip_hist_show', 'q20_fb_flip_edge',
                     'q20_gpu_rate_decide', 'q20_gpu_mhz_setup', 'q20_gpu_pll2_start', 'q20_gpu_pll2_camera', 'q20_gpu_rates',
                     'q20b_init', 'q20b_setup', 'q20t_setup', 'q20c_setup', 'q20b_work_fn', 'q20t_work_fn', 'q20t_read', 'q20g_read',
                     'q20b_pm_wr', 'q20c_masked_write', 'q20a_convert', 'q20b_gsbi3_resources', 'q20_pmic_irq_blk_lock',
                # patch 0051: SDC3 BAM
                'q20_sd_late', 'q20_sps_device', 'q20_sdc3_pio_device',
                # patches 0054, 0055: vibrator, sensor bus, chip detection, holster switch
                'q20v_init', 'q20v_setup', 'q20v_enable', 'q20v_timer_fn', 'q20v_check_fn', 'q20v_emergency_stop',
                'q20v_restart', 'q20v_power_off', 'q20v_panic_event', 'q20v_reboot_event', 'q20v_arb_cmd',
                # patch 0142: notification LED
                'q20l_init', 'q20l_setup', 'q20l_wr', 'q20l_rmw', 'q20l_dump', 'q20l_program', 'q20l_apply_fn', 'q20l_blink_fn',
                'q20l_reboot_event',
                'q20s_init', 'q20s_setup', 'q20s_bus_up', 'q20s_probe', 'q20s_hall_init', 'q20s_hall_fn',
                'q20s_pll8_enable', 'q20s_gsbi12_resources',
                # patch 0056: sensor chip drivers (board-q20-sensor-chips.c), gyroscope detection
                'q20s_bind_chips', 'q20s_chips_register', 'q20s_chips_add', 'q20s_chip_probe', 'q20s_work_fn',
                'q20s_enable_store',
                # patch 0057
                'q20bt_init', 'q20bt_setup', 'q20bt_set_block', 'q20bt_pll8_enable', 'q20bt_proc_show',
                'q20bt_uart_resources',
                # patch 0058
                'msm_hsl_q20_gsbi', 'q20bt_proc_uart']
SSBI_PMIC_PHYS = 0x00500000
SSBI_PMIC_OK = re.compile(r'^q20_tft_ssbi_resources$')
HSUSB1_PHYS = (0x12500000, 0x12501000)   # HS-USB core 1 (MSM8960_HSUSB_PHYS, devices-8960.c)
HSUSB1_OK = re.compile(r'^(q20_usb_otg_resources|q20_usb_udc_resources)$')
PRESENT = ['q20_init_machine', 'q20_wdt_timer_fn', 'q20_restart', 'q20_reserve', 'q20_map_io', 'q20_timer_init',
           'q20_die_event', 'q20_panic_event', 'msm_rpmrs_init', 'msm_bus_get_fabric_device']


def check_vmlinux(elf, cfg):
    kstart = elf.by_name['_text'][0][0]
    kend = elf.by_name['_end'][0][0]

    def interesting(v):
        return (kstart <= v < kend or IMEM_PHYS[0] <= v < IMEM_PHYS[1] or IMEM_VIRT[0] <= v < IMEM_VIRT[1]
                or v == IMEM_PFN or SDCC1_PHYS[0] <= v < SDCC1_PHYS[1] or HSUSB1_PHYS[0] <= v < HSUSB1_PHYS[1]
                or any(b <= v < b + SDCC_SPAN for _n, b in SDCC_OTHER_PHYS) or v == SSBI_PMIC_PHYS
                or IOMAP_RANGE[0] <= v < IOMAP_RANGE[1] or RAMTOP[0] <= v < RAMTOP[1])

    img = Image(elf, interesting)

    # The built-in initramfs (a compressed cpio) sits inside .init.data in the 3.4 ARM linker script (INIT_RAM_FS).
    # Its words are compressed data, not addresses, so they are reported under the section name '.init.ramfs'.
    # __initramfs_size is the address of the 8-byte datum holding the size (usr/initramfs_data.S).
    _irs, _ire = elf.by_name.get('__initramfs_start'), elf.by_name.get('__initramfs_size')
    ramfs = (_irs[0][0], _ire[0][0]) if _irs and _ire else (0, 0)

    def where(loc):
        s = elf.section_of(loc)
        a, _sz, nm = elf.symbol_at(loc)
        if ramfs[0] <= loc < ramfs[1]:
            return '__initramfs_start+0x%x (.init.ramfs)' % (loc - ramfs[0]), '__initramfs_start', '.init.ramfs'
        return '%s+0x%x (%s)' % (nm, loc - a, s['name'] if s else '?'), nm, (s['name'] if s else '?')

    def is_skipped(loc):
        _d, nm, _sec = where(loc)
        return nm in SKIP_SYMBOLS

    def climb(seed_syms, label):
        """Climb from the seed symbols towards whatever references them. A referrer outside DEAD_OK is a failure."""
        seen = set()
        todo = list(seed_syms)
        bad = []
        noise = []
        while todo:
            a, sz, nm = todo.pop()
            if (a, nm) in seen:
                continue
            seen.add((a, nm))
            size = sz or 4
            for loc, kind, v in img.refs_to_range(a, a + size):
                if a <= loc < a + size or is_skipped(loc):
                    continue
                desc, rnm, _sec = where(loc)
                ra, rsz, _ = elf.symbol_at(loc)
                if _sec == '.init.ramfs' and kind == 'word':
                    # Four bytes of the compressed initramfs can happen to equal an address inside a seed symbol
                    # (seen with msm_device_sdc2). Same rule as items 2, 3 and 3b: words there are compressed data,
                    # not addresses (no code, no relocation).
                    noise.append('%s range holds the value 0x%08x: %s' % (nm, v, desc))
                elif DEAD_OK.match(rnm):
                    todo.append((ra, rsz, rnm))
                else:
                    bad.append('%s <- %s [%s 0x%08x]' % (nm, desc, kind, v))
        names = sorted({n for _a, n in seen})
        for b in noise:
            row('note', label, b + ': initramfs data (compressed cpio, not an address)')
        if bad:
            for b in bad[:12]:
                row('FAIL', label, b)
            if len(bad) > 12:
                row('FAIL', label, '... and %d more' % (len(bad) - 12))
        else:
            row('OK', label, 'no reference: ' + ', '.join(names[:8]) + (' and %d more' % (len(names) - 8) if len(names) > 8 else ''))

    # ---- 0. Does the detection really work on this image (look for references known to exist)
    section('1b. Detection self-check (vmlinux)')
    row('note', 'mapping symbols ($a/$d)', '%d' % len(elf.mapping))
    if not elf.mapping:
        row('FAIL', 'mapping symbols', 'none: instructions and literal pools cannot be told apart (stripped vmlinux?)')

    def count(name, kind):
        if name not in elf.by_name:
            return -1
        a, sz, _n, _t = elf.by_name[name][0]
        return len([1 for _l, k, _v in img.refs_to_range(a, a + (sz or 4)) if k == kind])

    for name, kind, what in (('printk', 'branch', 'bl target'),
                             ('init_task', 'word', 'address constant (literal pool, data)'),
                             ('jiffies', 'pair', 'movw/movt pair')):
        n = count(name, kind)
        row('OK' if n > 0 else 'FAIL', 'references to %s found as %s' % (name, what), '%d place(s)' % n)

    # ---- 2. IMEM
    section('2. IMEM 0x2A03F000 (vmlinux)')
    hits = []
    for lo, hi, what in ((IMEM_PHYS[0], IMEM_PHYS[1], 'physical'), (IMEM_VIRT[0], IMEM_VIRT[1], 'static virtual'),
                         (IMEM_PFN, IMEM_PFN + 1, 'PFN')):
        for loc, kind, v in img.refs_to_range(lo, hi, kinds=('word', 'pair')):
            hits.append((loc, kind, v, what))
    # A movt whose lower half was not found: if its upper 16 bits equal those of IMEM a person has to look.
    for top, what in ((IMEM_PHYS[0] >> 16, 'physical (movt only)'), (IMEM_VIRT[0] >> 16, 'virtual (movt only)')):
        for loc in img.unpaired.get(top, []):
            hits.append((loc, 'movt', top << 16, what))
    seeds = []
    if not hits:
        row('OK', 'constants pointing at IMEM', 'none (physical 0x2A03Fxxx, virtual 0xFA00Axxx, PFN 0x2A03F)')
    for loc, kind, v, what in sorted(hits):
        desc, nm, sec = where(loc)
        a, sz, _ = elf.symbol_at(loc)
        if sec == '.init.ramfs':
            row('note', '0x%08x %s' % (v, what), desc + ': initramfs data (not code)')
        elif kind == 'word' and not (elf.section_of(loc)['flags'] & 4) and RAMTOP_NOISE.match(nm):
            # With enough symbols, four bytes of kallsyms_names (the byte string of compressed symbol names) can happen
            # to be a value in this range. Item 5b skips the same symbols for the same reason. Constants in executable sections never get here.
            row('note', '0x%08x %s' % (v, what), desc + ': bytes of the symbol name table or compressed data (not an address)')
        elif kind == 'movt':
            row('WARN', '0x%04xxxxx %s' % (v >> 16, what), desc + ': the instruction setting the lower 16 bits was not found (check by hand)')
        elif kind == 'word' and not (elf.section_of(loc)['flags'] & 4) and DEAD_OK.match(nm):
            row('note', '0x%08x %s' % (v, what), desc + ': resource of a device that is not registered')
            seeds.append((a, sz, nm))
        else:
            row('FAIL', '0x%08x %s' % (v, what), desc + ': code or unknown data points at IMEM')
    if seeds:
        climb(seeds, 'symbols holding IMEM resources')
    # No IMEM entry in the static I/O map of io.c: map_desc {virtual, pfn, length, type}
    n = 0
    for loc in img.words.get(IMEM_VIRT[0], []):
        off = loc - elf.section_of(loc)['addr'] + elf.section_of(loc)['off']
        if struct.unpack_from('<I', elf.data, off + 4)[0] == IMEM_PFN:
            n += 1
    row('OK' if n == 0 else 'FAIL', 'IMEM entries in the static I/O map', '%d (io.c msm8960_io_desc, patch 0008)' % n)

    # ---- 3. dead devices
    section('3. Devices that are not registered (SDCC, USB, MDP)')
    seeds = [(a, sz, nm) for a, sz, nm, _t in elf.symbols if DEAD_SEEDS.match(nm)]
    if seeds:
        climb(seeds, 'SDCC, USB and MDP devices and their registration functions')
    else:
        row('OK', 'SDCC and USB devices', 'the symbols do not exist')
    sd = [(loc, kind, v) for loc, kind, v in img.refs_to_range(SDCC1_PHYS[0], SDCC1_PHYS[1], kinds=('word', 'pair'))]
    fence = ANDROID and all(n in elf.by_name for n in SDCC1_FENCE)
    if fence:
        row('OK', 'SDCC1 write fence', '%s are in the image: board-q20-emmc.c filters every request of SDCC1 before the controller' % ', '.join(SDCC1_FENCE))
    for loc, kind, v in sd:
        desc, nm, _sec = where(loc)
        if _sec == '.init.ramfs' and kind == 'word':
            row('note', 'value 0x%08x in the SDCC1 range' % v, desc + ': initramfs data (compressed cpio, not an address)')
            continue
        if fence and SDCC1_OK.match(nm) and kind == 'word':
            row('OK', 'SDCC1 address 0x%08x' % v, desc + ': resource of the device that board-q20-emmc.c registers behind its write fence, with q20_emmc=on or rw')
            continue
        if fence and nm == 'q20_emmc_init' and v == SDCC1_PHYS[0]:
            row('OK', 'SDCC1 address 0x%08x' % v, desc + ': mapping with which q20_emmc_bus_alive() reads the controller once, right after the handoff. Read only')
            continue
        row('note' if DEAD_OK.match(nm) else 'FAIL', 'SDCC1 address 0x%08x' % v, desc)
    if not sd:
        row('OK', 'SDCC1 address 0x124000xx', 'no constant')

    # ---- 3b. holders of the HS-USB core address
    section('3b. HS-USB core 0x12500000 (vmlinux)')
    hs = img.refs_to_range(HSUSB1_PHYS[0], HSUSB1_PHYS[1], kinds=('word', 'pair'))
    live = 0
    for loc, kind, v in sorted(hs):
        desc, nm, sec = where(loc)
        if sec == '.init.ramfs' and kind == 'word':
            row('note', 'value 0x%08x in the HS-USB range' % v, desc + ': initramfs data (compressed cpio, not an address)')
        elif DEAD_OK.match(nm):
            row('note', 'HS-USB address 0x%08x' % v, desc + ': resource of a device that is not registered (item 3)')
        elif ANDROID and HSUSB1_OK.match(nm) and kind == 'word' and not (elf.section_of(loc)['flags'] & 4):
            live += (v == HSUSB1_PHYS[0])
            row('OK', 'HS-USB address 0x%08x' % v, desc + ': resource of a device that board-q20-usb.c registers')
        else:
            row('FAIL', 'HS-USB address 0x%08x' % v, desc + (': not reviewed' if ANDROID else ': the minimal configuration registers no USB'))
    if ANDROID:
        row('OK' if live == 2 else 'FAIL', 'HS-USB resources the board registers', '%d place(s) (must be one each for msm_otg and msm_hsusb)' % live)
    elif not hs:
        row('OK', 'HS-USB address', 'no constant')

    # ---- 3c. holders of the other SD controller addresses and of the PMIC SSBI address
    section('3c. SD controllers (SDCC2-5) and PMIC SSBI 0x00500000 (vmlinux)')
    live4 = live3 = 0
    for cname, base in SDCC_OTHER_PHYS:
        refs = sorted(img.refs_to_range(base, base + SDCC_SPAN, kinds=('word', 'pair')))
        if not refs:
            row('OK', '%s address 0x%08x' % (cname, base), 'no constant')
        for loc, kind, v in refs:
            desc, nm, _sec = where(loc)
            sec = elf.section_of(loc)
            if kind == 'word' and sec is not None and not sec['flags'] & 4:
                # A word in a data section counts only where it sits as start or end of a struct resource (the neighbouring word is within the same 64 KiB).
                o = loc - sec['addr'] + sec['off']
                near = [struct.unpack_from('<I', elf.data, o + d)[0] for d in (-4, 4)
                        if sec['off'] <= o + d < sec['off'] + sec['size'] - 3]
                if not any(abs(n - v) < 0x10000 for n in near):
                    row('note', 'value in the %s range: 0x%08x' % (cname, v), desc + ': not shaped like a resource (data that happens to match)')
                    continue
            if DEAD_OK.match(nm):
                row('note', '%s address 0x%08x' % (cname, v), desc + ': resource of a device that is not registered (item 3)')
            elif ANDROID and cname == 'SDCC4' and SDCC4_OK.match(nm) and kind == 'word':
                live4 += (v == base)
                row('OK', 'SDCC4 address 0x%08x' % v, desc + ': resource of the device that board-q20-wifi.c registers')
            elif ANDROID and cname == 'SDCC3' and SDCC3_OK.match(nm) and kind == 'word':
                live3 += (v == base)
                row('OK', 'SDCC3 address 0x%08x' % v, desc + ': resource of the device that board-q20-sd.c registers only when the rails are on')
            elif ANDROID and cname == 'SDCC4' and nm == 'q20_wifi_init' and v == base:
                row('OK', 'SDCC4 address 0x%08x' % v, desc + ': mapping with which q20_sdc4_bus_alive() of board-q20-wifi.c reads the controller state once, right after '
                    'the handoff, after seeing q20_wifi=on or debug and both SDC4 clocks running. Read only')
            elif ANDROID and cname == 'SDCC3' and nm == 'q20_sd_init' and v == base:
                row('OK', 'SDCC3 address 0x%08x' % v, desc + ': mapping with which board-q20-sd.c reads the controller after checking the rails and the bus clock '
                    '(the state right after the handoff, once, and the set_ios record of q20_sd=debug or rw-debug). Read only')
            elif ANDROID and cname == 'SDCC3' and SDCC3_OK.match(nm):
                row('FAIL', 'SDCC3 address 0x%08x' % v, desc + ': not in the reviewed list (only the resource words of q20_sdc3_resources and the mapping in q20_sd_init are)')
            elif ANDROID:
                row('note' if cname != 'SDCC4' else 'FAIL', '%s address 0x%08x' % (cname, v),
                    desc + ': not in the reviewed list (only SDCC1 is forbidden; the board registers SDCC4 and, with q20_sd=, SDCC3)')
            else:
                row('FAIL', '%s address 0x%08x' % (cname, v), desc + ': the minimal configuration registers no SD controller')
    if ANDROID:
        row('OK' if live4 == 1 else 'FAIL', 'SD controller resources the board registers', 'SDCC4 in %d place(s) (must be one)' % live4)
        row('OK' if live3 == 1 else 'FAIL', 'SD controller resources the board registers', 'SDCC3 in %d place(s) (must be one)' % live3)
    # PMIC arbiter: 0x00500000 is a common constant, so only words laid out as a resource (start, end = start + 0xfff) count.
    pm = []
    for loc, kind, v in sorted(img.refs_to_range(SSBI_PMIC_PHYS, SSBI_PMIC_PHYS + 1, kinds=('word',))):
        sec = elf.section_of(loc)
        if sec is None or sec['flags'] & 4:
            continue
        off = loc - sec['addr'] + sec['off']
        if struct.unpack_from('<I', elf.data, off + 4)[0] == SSBI_PMIC_PHYS + 0xfff:
            pm.append(loc)
    livep = 0
    for loc in pm:
        desc, nm, _sec = where(loc)
        if DEAD_OK.match(nm):
            row('note', 'PMIC SSBI resource', desc + ': resource of a device that is not registered (item 3)')
        elif ANDROID and SSBI_PMIC_OK.match(nm):
            livep += 1
            row('OK', 'PMIC SSBI resource', desc + ': the msm_ssbi device that board-q20-tft.c registers')
        else:
            row('FAIL', 'PMIC SSBI resource', desc + (': not reviewed' if ANDROID else ': the minimal configuration registers no PMIC bus'))
    if ANDROID:
        row('OK' if livep == 1 else 'FAIL', 'PMIC SSBI resources the board registers', '%d place(s) (must be one)' % livep)
    elif not pm:
        row('OK', 'PMIC SSBI resource', 'none')

    # ---- 4. symbols
    section('4. Symbols (vmlinux)')
    names = set(elf.by_name)
    found = [nm for nm in GPU_FW_NEVER if nm in names]
    row('OK' if not found else 'FAIL', 'GPU microcode a225p5_pm4.fw',
        'not built in' if not found else 'built in (%s): no licence allows passing it on; it comes from the file system' % found[0])
    if ANDROID:
        for nm in PRESENT_ANDROID + PRESENT_DRIVERS:
            row('OK' if nm in names else 'FAIL', nm, 'present' if nm in names else 'missing (not built from an Android configuration of this series)')
        found = [nm for nm in ABSENT_DRIVERS if nm in names]
        row('OK' if not found else 'FAIL', 'kgsl trustzone power policy, z180',
            'none' if not found else ', '.join(found) + ': must not be built with CONFIG_Q20_GPU')
        # The microcode is built in unless a fragment emptied CONFIG_EXTRA_FIRMWARE (no-gpu-firmware.config).
        if cfg.get('CONFIG_EXTRA_FIRMWARE', '""') != '""':
            for nm in GPU_FW_SYMBOLS:
                row('OK' if nm in names else 'FAIL', nm, 'present' if nm in names else 'missing (CONFIG_EXTRA_FIRMWARE names it)')
        else:
            row('WARN', 'GPU microcode', 'none built in (CONFIG_EXTRA_FIRMWARE is empty): the GPU cannot start. A build check, not a kernel for a phone')
        for nm in PRESENT_HANDOFF:
            row('OK' if nm in names else 'FAIL', nm, 'present' if nm in names else 'missing (patch 0158)')
        if TEST:
            if HARDENED:
                found = [nm for nm in PRESENT_TEST_AIDS if nm in names]
                row('OK' if not found else 'FAIL', 'input event trace (/proc/q20_input_trace)',
                    'none' if not found else ', '.join(found) + ': built without the fragment hardened.config (check without --hardened)')
            for nm in ([] if HARDENED else PRESENT_TEST_AIDS) + PRESENT_AUDIO_PROBE + PRESENT_AUDIO_PLAY + PRESENT_IDLE + PRESENT_TORCH + PRESENT_CAMERA + PRESENT_POWER \
                    + PRESENT_NIGHT4 + PRESENT_CAPTURE + PRESENT_MODEM + PRESENT_AUDIO_VOICE + PRESENT_GPU_RATE:
                row('OK' if nm in names else 'FAIL', nm, 'present' if nm in names else 'missing (not the test configuration)')
            found = [nm for nm in ABSENT_AUDIO_PLAY if nm in names]
            row('OK' if not found else 'FAIL', 'no DSP NMI, no smd.c APR transport, no DSP loader, no lpass-8960.c, no ADSP RPC, no codec devices',
                'none' if not found else ', '.join(found) + ': must not be built (patches 0073-0077)')
        else:
            found = [nm for nm in PRESENT_TEST_AIDS if nm in names]
            row('OK' if not found else 'FAIL', 'input event trace (/proc/q20_input_trace)',
                'none' if not found else ', '.join(found) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_AUDIO_PROBE, n))
            row('OK' if not found else 'FAIL', 'codec probe over SLIMbus (board-q20-audio.c, SLIMbus, wcd9xxx)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if n.startswith('q20_idle_'))
            row('OK' if not found else 'FAIL', 'WFI after the SPM check (board-q20-idle.c, patch 0092)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_TORCH, n))
            row('OK' if not found else 'FAIL', 'torch on GSBI8 (board-q20-gsbi8.c, board-q20-torch.c, patches 0096-0099, 0106)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_CAMERA, n))
            row('OK' if not found else 'FAIL', 'camera power and ID probe (board-q20-camera.c, patch 0100)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_MODEM, n))
            row('OK' if not found else 'FAIL', 'QMUX control channels (board-q20-modem.c, patches 0116-0117)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_CAPTURE, n))
            row('OK' if not found else 'FAIL', 'camera capture and the V4L2 core (board-q20-camera-capture.c, patches 0111-0113)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_POWER, n))
            row('OK' if not found else 'FAIL', 'Krait clock switch, screen-off polls (board-q20-cpufreq.c, board-q20-screenoff.c, patches 0102-0104)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_NIGHT4, n))
            row('OK' if not found else 'FAIL', 'charge supervisor, standby while blanked (patches 0107-0109)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
            found = sorted(n for n in names if re.match(ABSENT_NO_GPU_RATE, n))
            row('OK' if not found else 'FAIL', 'GPU clock rate switch without a boot (patches 0146-0147)',
                'none' if not found else ', '.join(found[:6]) + ': a test aid of the test configuration is present (check with --android --test)')
    else:
        found = [nm for nm in ABSENT_MINIMAL + ABSENT_NO_DRIVERS if nm in names]
        row('OK' if not found else 'FAIL', 'board-q20-usb.c, board-q20-awake.c',
            'none' if not found else ', '.join(found) + ': code of q20_android_defconfig is present (check with --android)')
    for pat, what in ABSENT + (ABSENT_ANDROID if ANDROID else []):
        if ANDROID and what in ABSENT_NOT_ANDROID:
            row('note', what, 'not forbidden in the Android profile (Wi-Fi = SDCC4, microSD = SDCC3, the PMIC registers of the board files = SSBI). Items 3 and 3c look at SDCC1 and the device resources')
            continue
        note = ''
        if ANDROID and what in ABSENT_DRIVERS_NARROW:
            pat, note = ABSENT_DRIVERS_NARROW[what]
        found = sorted(n for n in names if re.match(pat, n))
        row('OK' if not found else 'FAIL', what, note + ('none' if not found else ', '.join(found[:6])))
    for nm in PRESENT:
        row('OK' if nm in names else 'FAIL', nm, 'present' if nm in names else 'missing (is a patch missing?)')
    if any(nm not in names for nm in ('msm_rpmrs_init', 'msm_cpu_pwrctl_init', 'iommu_init', 'msm_mpm_init', 'msm_iommu_init',
                                      '__machine_arch_type')):
        row('FAIL', 'functions changed by patch 0008', 'not checked: symbols missing')
        return img
    # There is only one machine type, so machine_is_bb_classic() is true at compile time (mach-types.h).
    # The early returns of patch 0008 are therefore checked by the shape of the code.
    mat = [loc for loc, _k, _v in img.refs_to_range(elf.by_name['__machine_arch_type'][0][0],
                                                    elf.by_name['__machine_arch_type'][0][0] + 4)]
    row('note', 'readers of __machine_arch_type', '%d place(s) (0 means machine_is_*() is constant)' % len(mat))

    def body(fn):
        a, sz, _nm, _t = elf.by_name[fn][0]
        sec = elf.section_of(a)
        off = a - sec['addr'] + sec['off']
        return a, struct.unpack_from('<%dI' % (sz // 4), elf.data, off)

    a, insns = body('msm_rpmrs_init')
    bugs = [i for i, v in enumerate(insns) if v == 0xe7f001f2 and elf.kind_at(a + 4 * i) == 'a']
    row('OK' if not bugs else 'FAIL', 'no BUG instruction in msm_rpmrs_init()',
        '%d words, 0xe7f001f2 occurs %d times' % (len(insns), len(bugs)))
    for fn in ('msm_cpu_pwrctl_init', 'iommu_init', 'msm_mpm_init', 'msm_iommu_init'):
        a, insns = body(fn)
        # mov r0, #0 (or mvn r0, #18) ; bx lr
        ok = len(insns) <= 4 and 0xe12fff1e in insns and not any((v & 0x0f000000) == 0x0b000000 for v in insns)
        row('OK' if ok else 'FAIL', fn + '() returns without doing anything', '%d words' % len(insns))
    return img


# ---------------------------------------------------------------- 7. call graph

SENSITIVE = re.compile(
    r'^(scm_call.*|__scm_call.*|scm_set_boot_addr|q20_tz_smc'            # TrustZone
    r'|smem_alloc2?|smem_find|smem_get_entry|_?remote_spin_.*'            # SMEM, inter-processor locks
    r'|msm_rpm_(set|clear|get).*|msm_rpmrs_(set|clear).*|msm_spm_.*'      # RPM, SPM
    r'|msm_mpm_(set|clear|enter_sleep|exit_sleep).*'
    r'|clk_(enable|disable|set_rate|prepare.*|unprepare)|msm_clock_init|acpuclk_set_rate'
    r'|regulator_(enable|disable|set_voltage.*)|rpm_vreg_.*set.*'
    r'|msm_gpiomux_.*|gpio_tlmm_config|gpio_request.*|gpio_direction.*|__gpio_set_value'
    r'|msm_pm_power_collapse.*|msm_pm_spm_power_collapse|msm_pm_retention'
    r'|cpu_up|_cpu_up|boot_secondary'
    r'|pet_watchdog|msm_xo_.*|msm_dmov_.*|msm_bus_scale_client_update_request'
    r'|__arm_ioremap.*|ioremap_page_range'
    r'|kernel_restart|machine_restart|emergency_restart)$')

# (sensitive function, caller) -> why that call is harmless in the minimal configuration. Line numbers refer to the base kernel tree.
CALL_OK = {
    ('smem_alloc', 'socinfo_init'): 'only reads SMEM. During map_io spinlocks_initialized=0, so no lock is taken either (smd.c 2421-2449)',
    ('_remote_spin_lock_init', 'msm_smd_init'): 'only ioremaps the SFPB mutex area (remote_spinlock.c 37-53)',
    ('__arm_ioremap', 'msm_pm_setup_saved_state'): 'there is no pool, so allocate_contiguous_ebi_nomap() gives 0 -> -ENOMEM comes first (pm-8x60.c 1286-)',
    ('clk_disable', 'clock_late_init'): 'handoff_list is empty (no clock table is registered, clock.c 566-571)',
    ('clk_unprepare', 'clock_late_init'): 'handoff_list is empty (clock.c 566-571)',
    ('clk_set_rate', 'scm_pas_init'): 'clk_get_sys("scm") fails -> not called (scm-pas.c 197-203)',
    ('emergency_restart', 'panic'): 'arm_pm_restart = q20_restart -> watchdog bite',
    ('machine_restart', 'kernel_restart'): 'arm_pm_restart = q20_restart -> watchdog bite',
    ('pet_watchdog', 'touch_nmi_watchdog'): 'returns at once when msm_wdt_base is NULL (patch 0008)',
    ('ioremap_page_range', '__dma_alloc_remap'): 'virtual address layout of the DMA pool inside the Linux banks',
    ('cpu_up', 'smp_init'): 'setup_max_cpus=0 -> the loop ends at once (kernel/smp.c)',
    ('msm_pm_power_collapse', 'msm_pm_idle_enter'): 'conditional: by default only WFI is allowed (pm-data.c), and without rpmrs levels lowest_limits is NULL. With Q20_NO_WFI the idle path is not taken at all',
    ('msm_pm_spm_power_collapse', 'msm_pm_idle_enter'): 'conditional: only WFI is allowed (pm-data.c), no rpmrs levels',
    ('msm_pm_retention', 'msm_pm_idle_enter'): 'conditional: only WFI is allowed (pm-data.c), no rpmrs levels',
    ('acpuclk_set_rate', 'set_cpu_freq'): 'there is no frequency table, so msm_cpufreq_init() returns -ENODEV first (cpufreq.c 257-259). acpuclk_data is NULL too (acpuclock.c 30-31)',
    ('kernel_restart', 'sys_reboot'): 'reboot() of q20-init -> machine_restart -> q20_restart -> watchdog bite',
    ('msm_pm_power_collapse', 'msm_pm_cpu_enter_lowpower'): 'cpu_die() runs only when the CPU is offline (process.c 292). CPU0 is never taken down and CPU1 is never brought up',
    ('msm_pm_power_collapse_standalone', 'msm_pm_cpu_enter_lowpower'): 'cpu_die() runs only when the CPU is offline (process.c 292)',
    ('msm_pm_retention', 'msm_pm_cpu_enter_lowpower'): 'cpu_die() runs only when the CPU is offline (process.c 292)',
    ('msm_spm_set_low_power_mode', 'msm_platform_secondary_init'): 'only when the second CPU comes up. setup_max_cpus=0',
    ('__arm_ioremap', 'persistent_ram_buffer_map'): 'when ram_console is outside the banks (patch 0001)',
    ('__arm_ioremap', 'persistent_ram_init_ringbuffer'): 'when ram_console is outside the banks (patch 0001)',
    ('__arm_ioremap', '__persistent_ram_init'): 'when ram_console is outside the banks (patch 0001)',
}
# --android: what is called through function pointers because the USB devices are registered (probe, interrupts,
# work, PM, sysfs) and the USB and wakelock code of the board. Selected by name. Every sensitive function reached
# by direct calls from these is listed.
CG_ROOTS_ANDROID = re.compile(
    r'^(msm_otg_.*|msm_chg_.*|msm_pmic_id_.*|msm_id_status_w|msm_ta_.*|otg_.*|msm_hsusb_.*'
    r'|ci13xxx_.*|udc_.*|ep_.*|isr_.*|usb_gadget_.*|android_.*|composite_.*|functionfs_.*|ffs_.*|adb_.*|acm_.*|rndis_.*|mtp_.*'
    r'|.*_function_(init|cleanup|bind_config|unbind_config|ctrlrequest|enable|disable)'
    r'|q20_usb_.*|q20_awake_.*|q20_stay_awake_init'
    # TFT watchdog (SSBI), GPIO chip, SDCC4, bcmdhd, cfg80211
    r'|q20_tft_.*|msm_ssbi_.*|q20_tlmm_.*|q20_wifi_.*|q20_wlan_.*|q20_pll8_.*|q20_sdc4_.*'
    # microSD = SDCC3
    r'|q20_sd_.*|q20_sdc3_.*'
    # first picture
    r'|q20_fb_.*'
    # keyboard, touch, trackpad and the GSBI I2C master
    r'|q20_input_.*|q20_in_.*|q20_kbd_.*|q20_touch_.*|q20_rmi_.*|q20_oj_.*|qup_i2c_.*|i2c_qup_.*'
    r'|msm_gpio_.*|msm_summary_irq_handler|rcg_clk_.*|branch_clk_.*|set_rate_mnd'
    r'|msmsdcc_.*|mmc_.*|sdio_.*|process_sdio_.*'
    r'|dhd_.*|dhdsdio_.*|dhdcdc_.*|bcmsdh_.*|sdioh_.*|wl_.*|wldev_.*|wifi_.*|si_.*|ai_.*|osl_.*|bcm_.*|net_os_.*'
    r'|cfg80211_.*|nl80211_.*|wiphy_.*|regulatory_.*'
    # TrustZone watchdog pet (the timer callback and sysfs are called through function pointers)
    r'|q20_tz_.*)$')
# Line numbers in the reasons refer to drivers/usb/otg/msm_otg.c, drivers/usb/gadget/ci13xxx_msm.c,
# drivers/regulator/core.c and arch/arm/mach-msm/clock-dummy.c of the base kernel tree.
_CLK_WHY = ('the four clocks msm_otg gets (core_clk, iface_clk, alt_core_clk, phy_clk) are all dummy_clk '
            '(board-q20-usb.c q20_usb_clocks). clock-dummy.c has no enable or prepare, and set_rate and reset only return 0. '
            'No clock table is registered, so no other clock can be reached')
_RAIL_WHY = ('HSUSB_3p3, HSUSB_1p8 and HSUSB_VDDCX are regulators of board-q20-usb.c. They only remember the requested value and send '
             'nothing to the RPM or the PMIC (q20_usb_rail_ops)')
_HOST_WHY = ('host mode only. The board has mode=USB_PERIPHERAL, so msm_otg_set_host() returns -ENODEV (lines 1436-1439) '
             'and no vbus_otg regulator is taken either (returns at lines 1405-1408)')
CALL_OK_ANDROID = {
    ('__arm_ioremap', 'msm_otg_probe'): 'one page of the HS-USB core 0x12500000 (resource given by the board, item 3b)',
    ('__arm_ioremap', 'ci13xxx_msm_probe'): 'one page of the HS-USB core 0x12500000 (resource given by the board, item 3b)',
    ('gpio_request', 'ci13xxx_msm_probe'): 'only with an IORESOURCE_IO "USB_RESUME" resource (ci13xxx_msm.c lines 189-191). The board gives MEM and IRQ only',
    ('gpio_direction_input', 'ci13xxx_msm_probe'): 'only with an IORESOURCE_IO "USB_RESUME" resource (ci13xxx_msm.c lines 189-191)',
    ('msm_bus_scale_client_update_request', 'msm_otg_bus_write'): 'bus_perf_client is 0 (the board gives no bus_scale_table, line 3533)',
    ('msm_bus_scale_client_update_request', 'msm_otg_start_peripheral'): 'bus_perf_client is 0 (lines 1521, 1533)',
    ('msm_bus_scale_client_update_request', 'msm_bus_scale_unregister_client'): 'not called when bus_perf_client is 0 (msm_otg_remove line 4157)',
    ('msm_mpm_set_pin_wake', 'msm_otg_suspend'): 'only with OTG_PHY_CONTROL and mpm_otgsessvld_int (lines 950-952). The board uses OTG_PMIC_CONTROL and has no MPM pin',
    ('msm_mpm_set_pin_wake', 'msm_otg_resume'): 'only with OTG_PHY_CONTROL and mpm_otgsessvld_int (lines 1055-1057)',
    ('regulator_enable', 'msm_hsusb_mhl_switch_enable'): 'returns at once when pdata->mhl_enable is 0 (line 289)',
    ('regulator_disable', 'msm_hsusb_mhl_switch_enable'): 'returns at once when pdata->mhl_enable is 0 (line 289)',
    ('regulator_enable', 'msm_hsusb_vbus_power'): _HOST_WHY,
    ('regulator_disable', 'msm_hsusb_vbus_power'): _HOST_WHY,
    ('regulator_set_voltage', 'msm_otg_start_host'): _HOST_WHY,
    ('regulator_enable', 'regulator_register'): 'only for a regulator given a supply_regulator (core.c lines 3341-3364). None of the three board rails has one',
}
for _fn in ('msm_otg_probe', 'msm_otg_remove', 'msm_otg_reset', 'msm_otg_suspend', 'msm_otg_resume'):
    for _c in ('clk_enable', 'clk_disable', 'clk_prepare', 'clk_unprepare', 'clk_set_rate'):
        CALL_OK_ANDROID[(_c, _fn)] = _CLK_WHY
# TFT watchdog (SSBI) and Wi-Fi (SDCC4 + bcmdhd). Line numbers in the reasons refer to drivers/platform/msm/ssbi.c,
# drivers/mmc/host/msm_sdcc.c, drivers/net/wireless/bcmdhd/*.c and arch/arm/mach-msm/clock*.c of the tree with every patch applied.
_SDC4_CLK_WHY = ('msm_sdcc.4 gets only the two clocks of board-q20-wifi.c: core_clk = q20_sdc4_clk (SDC4_APPS_CLK_MD/NS, SDC4_RESET), '
                 'iface_clk = q20_sdc4_p_clk (SDC4_HCLK_CTL). There is no bus_clk (clk_get fails at line 5782 -> skipped). '
                 'The parent is q20_pll8_clk (only sets BB_PLL_ENA_SC0 bit 8). No clock table is registered, so no other clock can be reached')
_SI_BUS_WHY = ('REG_MAP happens only for SI_BUS (an on-chip bus). dhd_sdio.c passes SDIO_BUS to si_attach() (lines 539, 7205). '
               'On SDIO the chip registers are read with CMD52/53')
_VREG_WHY = ('SDCC4 has plat->vreg_data NULL, so no regulator call is reached (msm_sdcc.c: msmsdcc_vreg_init line 2388 gives 0, '
             'msmsdcc_setup_vreg line 2512 returns -EINVAL, lines 2572 and 2645 are skipped). That -EINVAL, however, makes set_ios leave MCI_POWER at 0 and '
             'every request is then rejected (seen on the phone with SDCC3). So the board supplies translate_vdd (q20_sdc4_translate_vdd, returns 0 only) so that '
             'msmsdcc_setup_pwr does not call setup_vreg (lines 2918-2920)')
_NOHOST_WHY = 'called only by other host drivers (mmci, omap_hsmmc, tmio and so on). msm_sdcc.c and bcmdhd have no such call'
# TrustZone watchdog pet (board-q20-tzwdt.c, q20-tz-smc.S). Item 7b looks at the places of the smc instruction separately.
# board-q20-display.c. Not called with q20_fb=off (the default).
CALL_OK_ANDROID[('__arm_ioremap', 'q20_fb_map')] = (
    'first picture (Q20_FB): MMCC 0x04000000, DSI1 0x04700000, MDP 0x05100000, MMSS SFPB 0x05700000, MDP SMMU 0x07500000 and 0x07600000, '
    'TLMM 0x00801000 (slots of GPIO 0 and 97), GCC 0x00903000 (PLL8 vote and status). Nothing is mapped with q20_fb=off. '
    'SDCC1, IMEM, the PMIC arbiter and the trace window are not among them')
CALL_OK_ANDROID.update({
    ('q20_tz_smc', 'q20_tz_timer_fn'): ('one pet of the stock TZ watchdog (CPU0 timer). The command is just the 0x44 bytes of the stock SCM buffer, and it is '
                                        'called only after the Q20Z block, the SHA-256 self-test and the buffer read-back all passed. scm_call() is not used'),
    ('__arm_ioremap', 'q20_tz_block_init'): ('two pages: the park page of q20_park= (inside the trace window, only when outside the banks) and the tzbuf page of the Q20Z block '
                                             '(inside the low sysram window of QNX, only when outside the banks). Checked at run time by q20_tz_outside_ram and q20_tz_buf_ok'),
})
CALL_OK_ANDROID.update({
    ('__arm_ioremap', 'msm_ssbi_probe'): 'one page of the PMIC arbiter 0x00500000 (resource given by board-q20-tft.c, item 3c)',
    ('_remote_spin_lock_init', 'msm_ssbi_probe'): 'only with pdata->rsl_id (ssbi.c lines 381-382). The board gives none',
    ('__arm_ioremap', 'msmsdcc_probe'): '0x800 bytes of SDCC4 0x121C0000 (core_mem given by the board, item 3c). There are no BAM or DML resources, so that ioremap is not reached',
    ('__arm_ioremap', 'q20_wifi_init'): ('0x800 bytes of SDCC4 0x121C0000 (same range as q20_sdc4_resources). Only with q20_wifi=on or debug and after seeing both the AHB branch and '
                                         'the card clock branch of SDC4 running: q20_sdc4_bus_alive() reads MCI_POWER, MCI_CLK, '
                                         'MCI_STATUS and MCI_VERSION as they are right after the handoff and unmaps at once. Read only'),
    ('__arm_ioremap', 'si_kattach'): 'has no caller (for cores built into a SoC)',
    ('__arm_ioremap', 'ai_coreaddrspaceX'): 'has no caller (si_coreaddrspaceX() is only declared)',
    ('__arm_ioremap', 'si_doattach'): 'with bustype SDIO_BUS or SPI_BUS sii->curmap is used (siutils.c lines 346-347). ' + _SI_BUS_WHY,
    ('__arm_ioremap', 'ai_scan'): _SI_BUS_WHY + ' (aiutils.c lines 132-135)',
    ('__arm_ioremap', 'ai_setcoreidx'): _SI_BUS_WHY + ' (aiutils.c lines 361-372)',
    ('__arm_ioremap', 'ai_corereg'): _SI_BUS_WHY + ' (aiutils.c lines 664-671)',
    ('__arm_ioremap', 'sb_corereg'): _SI_BUS_WHY + ' (sbutils.c lines 388-394)',
    ('__arm_ioremap', '_sb_setcoreidx'): _SI_BUS_WHY + ' (sbutils.c lines 623-628)',
    ('__gpio_set_value', 'q20_wlan_power'): 'WL_REG_ON = TLMM 79 (board-q20-wifi.c). The one pin q20_wifi_init() requested',
    ('gpio_request', 'q20_wifi_init'): 'TLMM 79 (WL_REG_ON) and 42 (host wake)',
    ('gpio_direction_output', 'q20_wifi_init'): 'TLMM 79 (WL_REG_ON) to 0',
    ('gpio_direction_input', 'q20_wifi_init'): 'TLMM 42 (host wake)',
    ('msm_gpiomux_init', 'q20_tlmm_init'): 'only allocates the gpiomux table. Without an installed setting no pin is written (gpiomux.c)',
    ('msm_gpiomux_install', 'q20_wifi_init'): 'q20_wifi_gpiomux: TLMM 79, 42 and 83-88 only (stock values: func 2, 4 mA)',
    ('msm_gpiomux_get', 'msm_gpio_request'): 'requested pins only. A pin without an installed setting is not rewritten (gpiomux.c msm_gpiomux_get)',
    ('msm_gpiomux_put', 'msm_gpio_free'): 'requested pins only (79, 42, 83-88)',
    ('gpio_request', 'msmsdcc_setup_pins'): 'GPIO table of pin_data = TLMM 83-88 (q20_sdc4_gpio, msm_sdcc.c lines 2796-2812)',
    ('gpio_request', 'msmsdcc_slot_status'): 'not reached when plat->status exists (lines 4353-4357). The board gives q20_wlan_status',
    ('gpio_direction_input', 'msmsdcc_slot_status'): 'not reached when plat->status exists (lines 4353-4357)',
    ('gpio_request', 'msmsdcc_get_ro'): 'only with a valid wpswitch_gpio (line 3448). The board gives none (-ENOENT at lines 6003-6004)',
    ('gpio_direction_input', 'msmsdcc_get_ro'): 'only with a valid wpswitch_gpio (line 3448)',
    ('gpio_request_one', 'mmc_cd_gpio_request'): _NOHOST_WHY,
    ('regulator_enable', 'mmc_regulator_set_ocr'): _NOHOST_WHY,
    ('regulator_disable', 'mmc_regulator_set_ocr'): _NOHOST_WHY,
    ('regulator_set_voltage', 'mmc_regulator_set_ocr'): _NOHOST_WHY,
    ('regulator_enable', 'msmsdcc_setup_vreg'): _VREG_WHY,
    ('regulator_disable', 'msmsdcc_setup_vreg'): _VREG_WHY,
    ('regulator_set_voltage', 'msmsdcc_setup_vreg'): _VREG_WHY,
    ('regulator_set_voltage', 'msmsdcc_set_vdd_io_vol'): _VREG_WHY,
    ('regulator_enable', 'wifi_set_power'): 'wifi_regulator is taken only without platform_data (wl_android.c lines 1253-1258). The board gives platform_data -> NULL',
    ('regulator_disable', 'wifi_set_power'): 'wifi_regulator is taken only without platform_data (wl_android.c lines 1253-1258) -> NULL',
    ('msm_bus_scale_client_update_request', 'msmsdcc_msm_bus_cancel_work_and_set_vote'): 'returns at once when client_handle is 0 (line 3141). The board gives no msm_bus_voting_data',
    ('msm_bus_scale_client_update_request', 'msmsdcc_msm_bus_work'): 'returns at once when client_handle is 0 (line 3112)',
    ('msm_dmov_enqueue_cmd_ext', 'msmsdcc_start_data'): 'only with is_dma_mode() (lines 1318-1338). The board gives no DMA or BAM resource (line 5735) -> PIO',
    ('msm_dmov_flush', 'msmsdcc_irq'): 'only with is_dma_mode() (lines 1788-1789). PIO',
    ('msm_dmov_flush', 'msmsdcc_req_tout_timer_hdlr'): 'only with is_dma_mode() (lines 5123-5124). PIO',
    ('msm_mpm_set_pin_type', 'msmsdcc_set_ios'): 'returns at once when plat->mpm_sdiowakeup_int is 0 (lines 2885-2888). The board gives none',
    ('msm_mpm_set_pin_wake', 'msmsdcc_set_ios'): 'returns at once when plat->mpm_sdiowakeup_int is 0 (lines 2885-2888)',
    ('clk_set_rate', 'msmsdcc_notify_load'): 'returns at once without bus_clk (lines 4283-4284)',
})
for _fn in ('msmsdcc_probe', 'msmsdcc_set_ios', 'msmsdcc_remove', 'msmsdcc_runtime_suspend', 'msmsdcc_runtime_resume',
            'msmsdcc_setup_clocks', 'msmsdcc_enable', 'msmsdcc_disable', 'msmsdcc_pm_resume', 'msmsdcc_pm_suspend'):
    for _c in ('clk_enable', 'clk_disable', 'clk_prepare', 'clk_unprepare', 'clk_set_rate'):
        CALL_OK_ANDROID[(_c, _fn)] = _SDC4_CLK_WHY
for _c in ('clk_enable', 'clk_disable', 'clk_prepare', 'clk_unprepare'):
    CALL_OK_ANDROID[(_c, 'rcg_clk_set_rate')] = ('changing the source of a running rcg enables the new source and disables the old one (clock-local.c). The only registered rcg is q20_sdc4_clk and '
                                                 'every source in its frequency table is q20_pll8_clk (which has no disable operation: the vote is never withdrawn)')
for _fn in ('msm_otg_probe', 'msm_otg_remove', 'msm_hsusb_ldo_enable', 'msm_hsusb_ldo_init', 'msm_hsusb_config_vddcx'):
    for _c in ('regulator_enable', 'regulator_disable', 'regulator_set_voltage'):
        CALL_OK_ANDROID[(_c, _fn)] = _RAIL_WHY
CG_ROOTS = ['start_kernel', 'kernel_init', 'init_post', 'q20_map_io', 'q20_reserve', 'q20_init_irq',
            'q20_timer_init', 'msm_timer_init', 'q20_init_machine', 'q20_init_early', 'q20_wdt_timer_fn',
            'q20_restart', 'q20_power_off', 'q20_die_event', 'q20_panic_event', 'gic_handle_irq',
            'msm_cpuidle_enter', 'msm_cpufreq_init', 'ram_console_driver_probe', 'persistent_ram_init_ringbuffer',
            'sys_reboot', 'panic', 'do_exit']


def check_callgraph(elf):
    """Follow only direct calls (bl, tail b) from initcalls and board callbacks and list every place that reaches a sensitive function.

    Calls through function pointers (driver probe, timers, work queues) are not followed. The premise is that
    probe is never called when no device is registered, and item 3 backs that premise.
    """
    section('7. Sensitive functions reached by direct calls from the init path (vmlinux)')
    funcs = sorted((a, sz, nm) for a, sz, nm, t in elf.symbols if t == 2 and sz)
    faddr = [f[0] for f in funcs]
    start = {a: nm for a, _sz, nm in funcs}

    def func_at(loc):
        i = bisect.bisect_right(faddr, loc) - 1
        if i >= 0 and funcs[i][0] <= loc < funcs[i][0] + funcs[i][1]:
            return funcs[i][0]
        return None

    edges = {}
    d = elf.data
    for s in elf.alloc_sections():
        if not s['flags'] & 4:
            continue
        vals = struct.unpack_from('<%dI' % (s['size'] // 4), d, s['off'])
        for i, v in enumerate(vals):
            if (v & 0x0e000000) != 0x0a000000 or (v >> 28) == 0xf:
                continue
            loc = s['addr'] + 4 * i
            if elf.kind_at(loc) != 'a':
                continue
            f = func_at(loc)
            if f is None:
                continue
            off = v & 0xffffff
            if off & 0x800000:
                off -= 0x1000000
            tgt = (loc + 8 + (off << 2)) & 0xffffffff
            if tgt in start and tgt != f:
                edges.setdefault(f, set()).add(tgt)

    roots = set()
    lo, hi = elf.by_name['__initcall_start'][0][0], elf.by_name['__initcall_end'][0][0]
    sec = elf.section_of(lo)
    for a in range(lo, hi, 4):
        v = struct.unpack_from('<I', d, a - sec['addr'] + sec['off'])[0]
        if v in start:
            roots.add(v)
    n_init = len(roots)
    initcalls = set(roots)
    for nm in CG_ROOTS:
        for a, _sz, _n, t in elf.by_name.get(nm, []):
            if t == 2:
                roots.add(a)
    if ANDROID:
        extra = {a for a, _sz, nm in funcs if CG_ROOTS_ANDROID.match(nm)} - roots
        row('note', 'Android profile roots', 'adds %d functions of the USB drivers and the board USB code' % len(extra))
        roots |= extra
        # Did mach/q20_usb_shim.h get into msm_otg.o: the CXO vote and the VBUS notifier registration must go to board functions.
        by = {nm: a for a, _sz, nm in funcs}
        probe = edges.get(by.get('msm_otg_probe'), set())
        for want in ('q20_usb_xo_get', 'q20_usb_xo_mode_vote', 'q20_usb_register_vbus_sn'):
            row('OK' if by.get(want) in probe else 'FAIL', 'msm_otg_probe -> ' + want,
                'q20_usb_shim.h was applied to msm_otg.o' if by.get(want) in probe else 'no direct call (the shim is missing)')
        xo = sorted(start[f] for f, ts in edges.items() if any(start[t].startswith('msm_xo_') for t in ts)
                    and re.match(r'^(msm_otg_|msm_hsusb_|msm_chg_|ci13xxx_|android_)', start[f]))
        row('OK' if not xo else 'FAIL', 'msm_xo_* calls of the USB drivers', 'none' if not xo else ', '.join(xo))
    prev = {r: None for r in roots}
    todo = list(roots)
    while todo:
        f = todo.pop()
        if SENSITIVE.match(start[f]):
            continue                      # do not follow into a sensitive function
        for t in edges.get(f, ()):
            if t not in prev:
                prev[t] = f
                todo.append(t)
    row('note', '%d roots (%d initcalls), %d functions reached' % (len(roots), n_init, len(prev)), '%d functions, %d direct calls'
        % (len(funcs), sum(len(e) for e in edges.values())))

    def path(f):
        out = []
        while f is not None and len(out) < 6:
            out.append(start[f])
            f = prev[f]
        return ' <- '.join(out)

    sites = []
    for f in prev:
        if SENSITIVE.match(start[f]):
            continue
        for t in edges.get(f, ()):
            if SENSITIVE.match(start[t]):
                sites.append((start[t], start[f], f))
    for callee, caller, f in sorted(sites):
        key = (callee.split('.')[0], caller.split('.')[0])
        why = CALL_OK.get(key) or (CALL_OK_ANDROID.get(key) if ANDROID else None)
        if why:
            row('note', '%s <- %s' % (callee, caller), why)
        else:
            row('FAIL', '%s <- %s' % (callee, path(f)), 'call not reviewed')
    if not any(1 for c, _cl, _f in sites if c.startswith('smem_')):
        row('FAIL', 'smem_alloc <- socinfo_init', 'a known call was not found (the detection does not work)')
    if TEST:
        # board-q20-audio.c writes the PMIC through one function, which refuses every register but 0x171 (PM GPIO 34).
        w = [f for f, nm in start.items() if nm == 'msm_ssbi_write']
        callers = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in w) and start[f].startswith('q20_au_'))
        row('OK' if callers == ['q20_au_pm_write'] else 'FAIL', 'PMIC writes of board-q20-audio.c',
            'msm_ssbi_write is called by %s (must be q20_au_pm_write alone: 0x171, or the q20_audio_amp=pm: GPIO; bank select or bank 1)'
            % (', '.join(callers) or 'nothing'))
        # apr_tal_q20.c writes the DSP's FIFO through one function, and the IPC register through one (item 8, APCS_GCC).
        w = [f for f, nm in start.items() if nm == '_memcpy_toio']
        callers = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in w) and re.match(r'^(q20_apr_|apr_)', start[f]))
        row('OK' if callers == ['q20_apr_fifo_put'] else 'FAIL', 'FIFO writes of apr_tal_q20.c',
            'memcpy_toio is called by %s (must be q20_apr_fifo_put alone: our half of the apr_audio_svc FIFO, between our head and the DSP\'s tail)'
            % (', '.join(callers) or 'nothing'))
        # q20_audio=dsp/play judge the DSP by the counted version reply (patch 0081), not by the u32 core_get_adsp_version()
        # returns (the build id or -ENODEV in one value; the Classic's DSP answers 0xbb000111, which looks negative).
        rep_fn = [f for f, nm in start.items() if nm == 'q20_core_version_reply']
        users = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in rep_fn))
        board = [u for u in users if u.startswith('q20_au_')]
        row('OK' if board else 'FAIL', 'DSP answer judged by its version reply',
            'q20_core_version_reply is called by %s (must include the board step of q20_audio=dsp/play)' % (', '.join(users) or 'nothing'))
        # board-q20-audio.c writes the SLIMbus manager itself through one function (patches 0082, 0084): FRM_WAKEUP = 1, COMP_CFG = 0 with
        # rebootbus, FRM_INT_EN = 0 and INTF_INT_EN = 0, and the two interrupt clear registers; it refuses the rest.
        def callers_of(name):
            fs = [f for f, nm in start.items() if nm == name]
            return fs, sorted(start[f] for f, ts in edges.items() if any(x in ts for x in fs))
        sw, users = callers_of('q20_au_slim_write')
        _q, quiet_users = callers_of('q20_au_slim_quiet')
        ok_users = bool(sw) and bool(users) and all(re.match(r'^q20_au_(init|slim_quiet)$', u.split('.')[0]) for u in users) \
            and all(u.split('.')[0] == 'q20_au_init' for u in quiet_users)
        row('OK' if ok_users else 'FAIL', 'SLIMbus manager writes of board-q20-audio.c',
            'q20_au_slim_write (FRM_WAKEUP = 1, COMP_CFG = 0 with rebootbus, FRM_INT_EN/INTF_INT_EN = 0, the interrupt clear registers; '
            'refuses the rest) is called by %s; q20_au_slim_quiet by %s (must be q20_au_init and q20_au_slim_quiet, and q20_au_init)'
            % (', '.join(users) or 'nothing', ', '.join(quiet_users) or 'nothing'))
        # slim-msm-ctrl.c (patch 0083): the storm guard of the interrupt handler.
        row('OK' if 'msm_slim_q20_irq_storm' in elf.by_name else 'FAIL',
            'SLIMbus interrupt storm guard', 'msm_slim_q20_irq_storm present (the handler masks what it does not service and disables a storming interrupt)')
        # slim-msm-ctrl.c and board-q20-audio.c (patch 0086): the message log of the word slimlog, read only and rate limited.
        row('OK' if all(s in elf.by_name for s in ('msm_slim_q20_log', 'msm_slim_q20_clk_state', 'q20_au_clk_read')) else 'FAIL',
            'SLIMbus message log (slimlog)', 'msm_slim_q20_log, msm_slim_q20_clk_state and q20_au_clk_read present (q20_audio word slimlog: '
            'every manager message, the timeout dump and the clock state; reads only)')
        # slim-msm-ctrl.c and board-q20-audio.c (patch 0088): the DSP's satellite served at the address it kept (words adoptsat, satcap).
        row('OK' if all(s in elf.by_name for s in ('msm_slim_q20_adopt_sat', 'msm_slim_q20_sat_cap')) else 'FAIL',
            'SLIMbus satellite adoption (adoptsat)', 'msm_slim_q20_adopt_sat and msm_slim_q20_sat_cap present (q20_audio=play words adoptsat, satcap: '
            'one satellite served at the logical address of its first request; SLIMbus messages only)')
        # board-q20-audio.c and q20-classic.c (patch 0089): the speaker amplifier pin is written by q20_au_amp_drive alone (output
        # value only, TLMM row of item 8 or q20_au_pm_write for a PM GPIO), which only q20_au_amp_set calls; the switching
        # functions are the board's amplifier functions, and the card's hold (q20_audio_amp_dapm) comes from the card alone.
        _d, drive_users = callers_of('q20_au_amp_drive')
        _s, set_users = callers_of('q20_au_amp_set')
        _h, hold_users = callers_of('q20_audio_amp_dapm')
        ok_amp = [u.split('.')[0] for u in drive_users] == ['q20_au_amp_set'] and bool(set_users) \
            and all(re.match(r'^(q20_au_amp_[a-z_]+|q20_audio_amp_dapm|q20_au_init)$', u.split('.')[0]) for u in set_users) \
            and bool(hold_users) and all(u.split('.')[0].startswith('q20_snd_') for u in hold_users)
        row('OK' if ok_amp else 'FAIL', 'speaker amplifier switching',
            'q20_au_amp_drive is called by %s (must be q20_au_amp_set alone), q20_au_amp_set by %s (the amplifier functions; q20_au_init holds the inlined q20_au_amp_init, which switches off a pin found on), '
            'q20_audio_amp_dapm by %s (the card: speaker widget event, back-end prepare/shutdown, removal)'
            % (', '.join(drive_users) or 'nothing', ', '.join(set_users) or 'nothing', ', '.join(hold_users) or 'nothing'))
        # msm-pcm-q6.c (patch 0090): the playback copy that takes every frame and the pointer that counts what was played.
        row('OK' if 'q20_pcm_playback_copy' in elf.by_name else 'FAIL', 'playback copy of the speaker card',
            'q20_pcm_playback_copy present (every frame copied, buffer lengths kept, the pointer moved by what the DSP played)')
        # msm-pcm-q6.c (patches 0138, 0139): the capture copy that fills every frame it is asked for.
        row('OK' if 'q20_pcm_capture_copy' in elf.by_name else 'FAIL', 'capture copy of the speaker card',
            'q20_pcm_capture_copy present (every frame filled, a DSP buffer given back only when read out, lengths kept within the buffer)')
        kick = [f for f, nm in start.items() if nm == 'q20_apr_kick']
        callers = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in kick))
        row('OK' if callers and all(re.match(r'^(q20_apr_.*|apr_tal_write)$', c) for c in callers) else 'FAIL', 'IPC interrupt to the DSP',
            'q20_apr_kick (APCS IPC bit 15 only) is called by %s (must be apr_tal_q20.c alone)' % (', '.join(callers) or 'nothing'))
    if TEST:
        # board-q20-torch.c (patch 0097) reads and writes the MAX77387 through two functions; q20_torch_wr() refuses every
        # (register, value) pair that is not in q20_torch_allowed, whose content item 8b checks.
        it = [f for f, nm in start.items() if nm == 'i2c_transfer']
        callers = sorted(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in it)
                         and re.match(r'^q20_(torch|gsbi8)_', start[f]))
        row('OK' if callers == ['q20_torch_rd', 'q20_torch_wr'] else 'FAIL', 'I2C transfers of board-q20-torch.c',
            'i2c_transfer is called by %s (must be q20_torch_rd and q20_torch_wr alone: one register read, one checked register write)'
            % (', '.join(callers) or 'nothing'))
        # Patch 0106: one PMIC write, LVS4 off at a panic (q20_torch_lvs4_off, PMIC 0x066 with VS_ENABLE cleared).
        w = [f for f, nm in start.items() if nm == 'msm_ssbi_write']
        callers = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in w) and re.match(r'^q20_(torch|gsbi8)_', start[f]))
        lo = [f for f, nm in start.items() if nm == 'q20_torch_lvs4_off']
        lo_users = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in lo))
        row('OK' if callers == ['q20_torch_lvs4_off'] and lo_users == ['q20_torch_panic_event'] else 'FAIL', 'PMIC writes of the torch',
            'msm_ssbi_write is called by %s (must be q20_torch_lvs4_off alone: PMIC 0x066, LVS4, with VS_ENABLE cleared), '
            'q20_torch_lvs4_off by %s (must be q20_torch_panic_event alone)'
            % (', '.join(callers) or 'nothing', ', '.join(lo_users) or 'nothing'))
        # board-q20-camera.c (patch 0100) reads the sensors through one function, which sends the register pointer of one entry of
        # q20_cam_reads (item 8c) and reads; it writes no sensor register and nothing over SSBI.
        it = [f for f, nm in start.items() if nm == 'i2c_transfer']
        callers = sorted(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in it) and start[f].startswith('q20_cam_'))
        row('OK' if callers == ['q20_cam_i2c_read'] else 'FAIL', 'I2C transfers of board-q20-camera.c',
            'i2c_transfer is called by %s (must be q20_cam_i2c_read alone: a register pointer of q20_cam_reads, then a read)'
            % (', '.join(callers) or 'nothing'))
        w = [f for f, nm in start.items() if nm == 'msm_ssbi_write']
        callers = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in w) and start[f].startswith('q20_cam_'))
        row('OK' if not callers else 'FAIL', 'PMIC writes of the camera probe',
            'none (the PMIC model and the L12/L16 control registers 0x0C4/0x0CC are read with msm_ssbi_read only)' if not callers
            else 'msm_ssbi_write is called by %s' % ', '.join(callers))
        # board-q20-camera-capture.c (patches 0111-0113): every sensor and DRV201 write goes through q20_cap_i2c_write, which accepts
        # only entries of BB10's tables and, at runtime, the registers and ranges of q20_cap_rt (item 8c); reads through q20_cap_i2c_read.
        if any(nm.startswith('q20_cap_') for nm in start.values()):
            callers = sorted(set(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in it)
                                 and start[f].startswith('q20_cap_')))
            row('OK' if callers == ['q20_cap_i2c_read', 'q20_cap_i2c_write'] else 'FAIL', 'I2C transfers of board-q20-camera-capture.c',
                'i2c_transfer is called by %s (must be q20_cap_i2c_read and q20_cap_i2c_write alone: checks of BB10\'s tables and q20_cap_rt)'
                % (', '.join(callers) or 'nothing'))
            callers = sorted(start[f] for f, ts in edges.items() if any(x in ts for x in w) and start[f].startswith('q20_cap_'))
            row('OK' if not callers else 'FAIL', 'PMIC writes of the camera capture',
                'none (power is board-q20-camera.c\'s q20_cam_hold)' if not callers else 'msm_ssbi_write is called by %s' % ', '.join(callers))
        check_power_calls(start, edges)
        check_night4_calls(start, edges)
        check_modem_calls(start, edges)
    if ANDROID:
        check_handoff_calls(start, edges)
        check_led_calls(start, edges)
        # u_serial.c (patch 0105): the hangup of ttyGS* discards what the host has not taken (flush_buffer), and
        # gs_chars_in_buffer() reports nothing while the tty is hung up, so a shell in tcsetattr(TCSADRAIN) cannot hold it up.
        row('OK' if 'gs_flush_buffer' in elf.by_name or 'gs_tty_ops' not in elf.by_name else 'FAIL', 'ttyGS hangup with output pending',
            'gs_flush_buffer present (patch 0105)' if 'gs_flush_buffer' in elf.by_name
            else 'no u_serial in this image' if 'gs_tty_ops' not in elf.by_name else 'gs_flush_buffer missing: a hangup of ttyGS* can wait for ever')
    check_smc(elf, funcs, func_at, start, edges, prev)
    check_hlt(start, edges)
    if ANDROID:
        check_initcalls(start, edges, initcalls)
    return set(prev), func_at, start


# ---------------------------------------------------------------- 7d. who changes the hlt counter of the idle loop

# The idle loop executes WFI only while the hlt counter (arch/arm/kernel/process.c) is 0; CONFIG_Q20_NO_WFI makes it 1 in
# q20_init_early(). caller -> reason. "hlt" on the command line sets it at parse time (hlt_setup, no call).
HLT_CALLERS_OK = {
    'disable_hlt': {
        'q20_init_early': 'CONFIG_Q20_NO_WFI: the idle loop spins (board-q20.c)',
        'set_nohalt': 'debugfs file nohlt (mach-msm/nohlt.c, CONFIG_DEBUG_FS, root only, debugfs must be mounted): writing 1',
    },
    'enable_hlt': {
        'set_nohalt': 'debugfs file nohlt (mach-msm/nohlt.c): writing 0 lets the idle loop execute WFI without any check of the SPMs',
    },
}
# Test profile only (patch 0092, board-q20-idle.c): q20_idle_wfi_on() is inlined into q20_idle_set().
HLT_CALLERS_OK_TEST = {
    'disable_hlt': {'q20_idle_wfi_off': 'test (patch 0092): echo spin, or a CPU that missed an IPI round; only after this file lowered it'},
    'enable_hlt': {'q20_idle_set': 'test (patch 0092): only after q20_idle_judge() passed on SAW2 values read just before, and only from 1 to 0',
                   'q20_idle_wfi_on': 'test (patch 0092): called by q20_idle_set() alone, after q20_idle_judge() passed; only from 1 to 0'},
}


def check_hlt(start, edges):
    section('7d. Callers of enable_hlt() and disable_hlt() (vmlinux)')
    for callee in ('disable_hlt', 'enable_hlt'):
        tgt = [f for f, nm in start.items() if nm == callee]
        if not tgt:
            row('FAIL', callee, 'not found (the detection does not work)')
            continue
        ok = dict(HLT_CALLERS_OK[callee])
        if TEST:
            ok.update(HLT_CALLERS_OK_TEST[callee])
        callers = sorted(start[f] for f, ts in edges.items() if any(t in ts for t in tgt))
        for c in callers:
            why = ok.get(c.split('.')[0])
            row('note' if why else 'FAIL', '%s <- %s' % (callee, c), why or 'caller not reviewed')
        if not callers:
            row('note', callee, 'no caller')


# ---------------------------------------------------------------- 7c. initcalls that need what the board does not register

# Built-in initcalls that must not be in an Android kernel: they run at every boot, whatever the command line says, and
# use something the Classic board does not register at that time. fastrpc_device_init (drivers/char/adsprpc.c, CONFIG_MSM_ADSPRPC)
# creates an ION client although there is no ION device yet (board-q20-gpu.c registers ion-msm later, from its delayed
# chain, and not at all with the GPU off): a NULL dereference 0.78 s into the boot, seen on the phone with
# the first speaker test kernel (CONFIG_SND_SOC made ARCH_MSM8960 select MSM_AUDIO_QDSP6, and ADSPRPC defaults to m = y).
INITCALL_DENY = {
    'fastrpc_device_init': 'ADSP RPC driver: creates an ION client at boot, before the board has an ION device',
}
# Functions an initcall must not reach by direct calls: ION clients (no ION device during the initcalls on this board).
INITCALL_DENY_REACH = re.compile(r'^(msm_ion_client_create|ion_client_create)$')
# Callers of msm_ion_client_create / ion_client_create allowed in the test profile (none of them runs at boot; with
# CONFIG_Q20_AUDIO_PLAY msm_ion_client_create refuses with -ENODEV while there is no ION device, patch 0079).
ION_CALLERS_OK_TEST = {
    'acdb_ioctl': 'qdsp6v2/audio_acdb.c AUDIO_REGISTER_PMEM (root or the audio group); gets -ENODEV and returns an error',
    'register_memory': 'qdsp6v2/audio_acdb.c, from acdb_ioctl; gets -ENODEV and returns an error',
}


def check_initcalls(start, edges, initcalls):
    section('7c. Built-in initcalls and what they reach (deny list: ION clients, ADSP RPC)')
    names = {start[f]: f for f in initcalls}
    for nm, why in sorted(INITCALL_DENY.items()):
        row('OK' if nm not in names else 'FAIL', 'initcall ' + nm, 'not built in' if nm not in names else why)
    bad = []
    for f in sorted(initcalls, key=lambda x: start[x]):
        seen, todo = {f}, [f]
        while todo:
            g = todo.pop()
            for t in edges.get(g, ()):
                if t in seen:
                    continue
                seen.add(t)
                if INITCALL_DENY_REACH.match(start[t]):
                    bad.append((start[f], start[t]))
                else:
                    todo.append(t)
    row('OK' if not bad else 'FAIL', '%d initcalls: none reaches an ION client by direct calls' % len(initcalls),
        'none' if not bad else ', '.join('%s -> %s' % b for b in bad[:8]))
    if TEST:
        ion = [f for f, nm in start.items() if INITCALL_DENY_REACH.match(nm)]
        callers = sorted({start[f] for f, ts in edges.items() if any(x in ts for x in ion)
                          and not INITCALL_DENY_REACH.match(start[f])})
        audio = [c for c in callers if re.match(r'^(acdb_|register_memory|q6asm_|q6adm_|adm_|afe_|rtac_|msm_pcm_|msm_compr_|'
                                                r'msm_dai_|msm_routing_|apr_|q20_apr_|q20_snd_|q20_au_|q20_asm_|audio_|aac_|amr|evrc_|qcelp_)', c)]
        for c in audio:
            why = ION_CALLERS_OK_TEST.get(c.split('.')[0])
            row('note' if why else 'FAIL', 'ION client <- ' + c, why or 'an audio function creates an ION client: the board has no ION device early and no audio heap at all')


# ---------------------------------------------------------------- 7b. smc instructions

# function holding an smc instruction -> reason. arch/arm/mach-msm/scm.c of the base kernel tree (the SCM calls of the kernel) and the watchdog pet routine.
SMC_OK = {
    '__scm_call': 'scm.c smc(): body of scm_call(). Calls reached from the init path are listed in item 7',
    'scm_call': 'where smc() of scm.c is inlined',
    'scm_call_common': 'where smc() of scm.c is inlined (common body of scm_call and scm_call_noalloc)',
    'scm_call_atomic1': 'scm.c: SCM call with register arguments',
    'scm_call_atomic2': 'scm.c: SCM call with register arguments',
    'scm_call_atomic3': 'scm.c: SCM call with register arguments',
    'scm_call_atomic4_3': 'scm.c: SCM call with register arguments',
    'scm_get_version': 'scm.c: SCM version query',
}
SMC_OK_ANDROID = {
    'q20_tz_smc': 'smc of the stock TZ watchdog pet (q20-tz-smc.S). Same instruction sequence as payload_smc of the payload',
}
# Machine code of q20_tz_smc (ARM): tz-proto-test.py compares the source with the payload; here the linked result is checked.
Q20_TZ_SMC_WORDS = [
    0xe92d5ff0, 0xe1a04001, 0xe1a05002, 0xe3a06000, 0xe1a02000, 0xe3a00001, 0xe1a0100d, 0xee070fd5, 0xf57ff06f,
    0xe2866001, 0xe1600070, 0xe3300001, 0x1a000001, 0xe1560004, 0x3afffff9, 0xee070fd5, 0xe5856000, 0xe8bd5ff0,
    0xe1a0f00e,
]


def check_smc(elf, funcs, func_at, start, edges, prev):
    section('7b. Places with an smc instruction (vmlinux)')
    d = elf.data
    where_ = {}
    for s in elf.alloc_sections():
        if not s['flags'] & 4:
            continue
        vals = struct.unpack_from('<%dI' % (s['size'] // 4), d, s['off'])
        for i, v in enumerate(vals):
            if (v & 0x0ff000f0) != 0x01600070 or (v >> 28) == 0xf:
                continue
            loc = s['addr'] + 4 * i
            if elf.kind_at(loc) != 'a':
                continue
            f = func_at(loc)
            where_.setdefault(start[f] if f is not None else '(outside any function 0x%08x)' % loc, []).append(loc)
    for nm, locs in sorted(where_.items()):
        why = SMC_OK.get(nm.split('.')[0]) or (SMC_OK_ANDROID.get(nm) if ANDROID else None)
        row('note' if why else 'FAIL', 'smc <- %s' % nm, '%d place(s). %s' % (len(locs), why or 'smc instruction not reviewed'))
    if not where_:
        row('FAIL', 'smc instruction', 'none found (the detection does not work)')
    tz = [(a, sz) for a, sz, nm in funcs if nm == 'q20_tz_smc']
    if not ANDROID:
        row('OK' if not tz else 'FAIL', 'q20_tz_smc', 'none' if not tz else 'the TZ pet routine is present in a kernel of the minimal configuration')
        return
    if len(tz) != 1:
        row('FAIL', 'q20_tz_smc', '%d symbols' % len(tz))
        return
    a, sz = tz[0]
    sec = elf.section_of(a)
    words = list(struct.unpack_from('<%dI' % (sz // 4), d, a - sec['addr'] + sec['off']))
    row('OK' if words == Q20_TZ_SMC_WORDS else 'FAIL', 'q20_tz_smc machine code',
        '%d words equal the expected sequence (one smc, two BPIALL, r4-r12 and lr preserved)' % len(words) if words == Q20_TZ_SMC_WORDS
        else 'differs from the expected: ' + ' '.join('%08x' % w for w in words[:24]))
    callers = sorted(start[f] for f, ts in edges.items() if a in ts)
    row('OK' if callers == ['q20_tz_timer_fn'] else 'FAIL', 'callers of q20_tz_smc',
        ', '.join(callers) or 'none' + ' (must be the timer callback alone)')
    scm = sorted(start[f] for f, ts in edges.items() if start[f].startswith('q20_tz_')
                 and any(re.match(r'^(scm_call.*|__scm_call.*)$', start[t]) for t in ts))
    row('OK' if not scm else 'FAIL', 'scm_call() calls in board-q20-tzwdt.c', 'none' if not scm else ', '.join(scm))


# ---------------------------------------------------------------- 8. static I/O map

# The static virtual addresses of mach/msm_iomap.h lines 60-98 that msm8960_io_desc of io.c really maps.
IOMAP_RANGE = (0xFA000000, 0xFAA00000)
IOMAP = [
    (0xFA000000, 'TMR'), (0xFA001000, 'TMR0'), (0xFA002000, 'QGIC_DIST'), (0xFA003000, 'QGIC_CPU'),
    (0xFA004000, 'TCSR'), (0xFA006000, 'APCS_GCC'), (0xFA007000, 'SAW_L2'), (0xFA008000, 'SAW0'),
    (0xFA009000, 'SAW1'), (0xFA00A000, 'IMEM'), (0xFA00B000, 'ACC0'), (0xFA00C000, 'ACC1'),
    (0xFA00D000, 'ACC2'), (0xFA00E000, 'ACC3'), (0xFA00F000, '?'), (0xFA010000, 'CLK_CTL'),
    (0xFA014000, 'MMSS_CLK_CTL'), (0xFA015000, 'LPASS_CLK_CTL'), (0xFA016000, 'HFPLL'), (0xFA017000, 'TLMM'),
    (0xFA01B000, '?'), (0xFA300000, 'SHARED_RAM'), (0xFA500000, '?'), (0xFA600000, 'SIC_NON_SECURE'),
    (0xFA700000, 'QFPROM'), (0xFA701000, 'L2CC'), (0xFA702000, 'APCS_GLB'), (0xFA703000, 'SAW2'),
    (0xFA704000, 'SAW3'), (0xFA705000, '?'), (0xFA800000, 'HDMI'), (0xFA801000, 'RPM'),
    (0xFA802000, 'RPM_MPM'), (0xFA803000, '?'),
    # test (patch 0119): q20_a2_map_io's static mappings of the A2 BAM and of QNX's pipe 5 descriptor FIFO
    (0xFA880000, 'A2_BAM'), (0xFA882000, '?'), (0xFA884000, 'A2_FIFO'), (0xFA888000, 'GPU'),   # GPU: q20_gpu_quiet (patch 0158)
    (0xFA88A000, '?'),
]
# (region, function name regex) -> reason. For a function reached from the init path that holds an address of that region as a constant.
IOMAP_OK = [
    ('TMR0', r'^q20_', 'AP watchdog timer (WDT0): only the board file writes it'),
    ('TMR', r'^(msm_timer_init|msm_read_timer_count|msm_timer_|msm_sched_clock|msm_read_current_timer|msm_local_timer|msm_.*clock.*|read_current_timer|__timer_.*)', 'GPT and DGT (Linux takes them over)'),
    ('TMR0', r'^(msm_timer_init|msm_read_timer_count|msm_timer_|msm_sched_clock|msm_read_current_timer|msm_local_timer|read_current_timer)', 'GPT and DGT registers in the TMR0 block'),
    ('QGIC_DIST', r'^(q20_init_irq|gic_.*)', 'GIC'),
    ('QGIC_CPU', r'^(q20_init_irq|gic_.*)', 'GIC'),
    ('SHARED_RAM', r'^(socinfo_init|smem_.*|smd_.*|smsm_.*)', 'reads SMEM'),
    ('QFPROM', r'^(socinfo_.*)', 'reads QFPROM'),
    ('RPM_MPM', r'^msm_timer_get_sclk_ticks$', 'only reads the MPM sleep clock counter (timer.c 413-430)'),
    ('QGIC_DIST', r'^msm_pm_power_collapse$', 'power collapse path. The minimal configuration allows WFI only (item 7)'),
    ('QGIC_CPU', r'^msm_pm_spm_power_collapse$', 'power collapse path. The minimal configuration allows WFI only (item 7)'),
]


# Accepted with --android only. In the minimal configuration these functions must not be on the init path, so they are not in the list above.
IOMAP_OK_ANDROID = [
    ('TLMM', r'^__msm_gpio_(get_inout|set_inout|set_config_direction|get_intr_cfg_enable|set_intr_cfg_enable'
             r'|set_intr_cfg_type|get_intr_status|set_intr_status|set_polarity)$',
     'gpio-msm-v2.c: only GPIO_IN_OUT, GPIO_INTR_CFG and GPIO_INTR_STATUS of the pins requested through the gpiolib and irq callbacks (79, 42, 83-88)'),
    ('TLMM', r'^__msm_gpio_install_direct_irq$', 'has no caller (no driver in the build uses msm_gpio_install_direct_irq())'),
    ('TLMM', r'^q20_tlmm_init$', 'reads GPIO_INTR_CFG and, where the summary interrupt towards apps is enabled, clears bit 0 only (board-q20-tlmm.c)'),
    ('CLK_CTL', r'^q20_pll8_enable$', 'only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^q20_wifi_init$', 'q20_sdc4_bus_alive(): switches SDC4_HCLK_CTL bit 4 on and restores the previous value. Everything else is read'),
    # Wi-Fi (patch 0033): record of the state at handoff, /proc/q20_wifi, q20_wifi=debug. All of it runs only with q20_wifi=on or debug.
    ('CLK_CTL', r'^q20_wifi_read_regs$', 'read only: SDC4_HCLK_CTL, MD, NS, RESET, CLK_HALT_DFAB_STATE, BB_PLL_ENA_SC0, BB_PLL8_STATUS '
                                         '(once right after the handoff and whenever /proc/q20_wifi is read. Not called with q20_wifi=off)'),
    ('CLK_CTL', r'^q20_wifi_dbg_set_ios$', 'only with q20_wifi=debug, read only: SDC4_HCLK_CTL, SDC4_APPS_CLK_NS, CLK_HALT_DFAB_STATE. The controller is not read'),
    ('TLMM', r'^q20_wifi_read_regs$', 'read only: GPIO_CFG and GPIO_IN_OUT of TLMM 79, 42 and 83-88, GPIO_INTR_CFG of 42, direct-connect slot 6 '
                                      '(once right after the handoff and whenever /proc/q20_wifi is read. Not called with q20_wifi=off)'),
    ('TLMM', r'^q20_wifi_init$', 'read only: after lowering WL_REG_ON, GPIO_IN_OUT of TLMM 79 is read once for the log. Writes go through gpiolib and gpiomux (item 7)'),
    # board-q20-sd.c. q20_defconfig does not have this function (item 4).
    ('CLK_CTL', r'^q20_sd_pll8_enable$', 'only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^q20_sd_(init|bus_alive)$', 'only when L6 and L7 are on: q20_sd_bus_alive() switches SDC3_HCLK_CTL bit 4 on and restores the previous value. Everything else is read'),
    ('TLMM', r'^q20_sd_init$', 'only when L6 and L7 are on: the stock I/O value 0x1edb to SDC3_HDRV_PULL_CTL (0x20A4). No other TLMM register is written'),
    # board-q20-emmc.c. q20_defconfig does not have these functions (item 4).
    ('CLK_CTL', r'^q20_emmc_pll8_enable$', 'only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^q20_emmc_(init|bus_alive)$', 'only with q20_emmc=on or rw and L5 on: q20_emmc_bus_alive() switches SDC1_HCLK_CTL bit 4 on and restores the previous value. Everything else is read'),
    ('TLMM', r'^q20_emmc_(init|bus_alive)$', 'read only: SDC1_HDRV_PULL_CTL (0x20A0) for the log. The pads are left as BB10 set them'),
    # board-q20-input.c. q20_defconfig does not have these functions (item 4).
    ('CLK_CTL', r'^q20_in_pll8_enable$', 'only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^(q20_in_bus_up|q20_input_init)$',
     'only when q20_touch= or q20_tpad= is on: q20_in_bus_up() reads HCLK_CTL, QUP MD/NS, RESET, CLK_HALT_CFPB_STATEA/C and the '
     'PLL8 vote/status of GSBI11 (touch) and GSBI2 (trackpad) for the log, and switches HCLK_CTL bit 4 on and restores the previous value (only while it checks that the bus clock runs and reads GSBI_CTRL)'),
    ('TLMM', r'^(q20_in_bus_up|q20_input_init|q20_in_attn_irq)$',
     'only when a switch is on. Read: GPIO_CFG and GPIO_IN_OUT (40, 41, 67, 89, 12, 13, 7, 11, 18), DIR_CONN_INTR_CFG_SU slots 4 and 8. '
     'Write: with q20_touch=...,reset the output latch of TLMM 89 (low 20 ms -> high); with q20_tpad=wake and the chip found off, the output latches of TLMM 11 (0) and 18 (1). '
     'GPIO_CFG (function, direction, pull) and the interrupt settings are not written'),
    ('TLMM', r'^(q20_touch_.*|q20_oj_.*)$',
     'read only: GPIO_IN_OUT bit 0 of the attention lines TLMM 67 (touch) and 7 (trackpad) (the chip is read only while the line is low), the levels of 11 and 18 for sysfs info'),
    ('CLK_CTL', r'^q20_sd_dbg_set_ios$', 'only with q20_sd=debug or rw-debug, read only: SDC3_HCLK_CTL, CLK_HALT_DFAB_STATE (the controller is read only after seeing the bus clock run), SDC3_APPS_CLK_NS'),
    # At map_io (patch 0158): the GPU BB10 left at work
    ('MMSS_CLK_CTL', r'^q20_gpu_quiet$', 'read only: GFX3D_CC, GFX3D_GFS_CTL, the halt and reset registers'),
    ('GPU', r'^q20_gpu_quiet$', 'only with the domain, the core clock and the interface clock on and no reset asserted: reads RBBM_STATUS. One '
                                'write, only when the GPU does not get idle by itself: CP_ME_CNTL b28 (micro engine halt)'),
]


def check_iomap(img, elf, reach, func_at, start):
    section('8. Static I/O addresses held by functions on the init path (vmlinux)')
    bases = [b for b, _n in IOMAP]
    seen = {}
    for table in (img.words, img.pairs):
        for v, locs in table.items():
            if not (IOMAP_RANGE[0] <= v < IOMAP_RANGE[1]):
                continue
            region = IOMAP[bisect.bisect_right(bases, v) - 1][1]
            for loc in locs:
                f = func_at(loc)
                if f is None or f not in reach:
                    continue
                seen.setdefault((region, start[f]), set()).add(v)
    for (region, fn), vals in sorted(seen.items()):
        why = None
        for r, pat, reason in IOMAP_OK + (IOMAP_OK_ANDROID if ANDROID else []):
            if r == region and re.match(pat, fn):
                why = reason
                break
        vs = ', '.join('0x%08x' % v for v in sorted(vals)[:4])
        row('note' if why else 'FAIL', '%s <- %s' % (region, fn), (why or 'register access not reviewed') + ' [' + vs + ']')
    if not seen:
        row('FAIL', 'static I/O addresses', 'none found (the detection does not work)')


# ---------------------------------------------------------------- 5b. forbidden addresses

# Places in executable sections (movw/movt and mov constants of instructions, literal pools) holding a value in the RAMTOP range.
# (value predicate, function name regex, reason). Anything not listed here fails.
def _win_edge(v, ma):
    lo, hi = ma.Q20_PMEM_FREE
    return v in (lo, lo - 1, hi, hi - 1)


RAMTOP_OK = [
    (lambda v, ma: v == 0xBFE00000, r'^(flush_all_zero_pkmaps|mem_init|paging_init|kmap_high.*|kunmap_high.*|pkmap_.*)$',
     'PKMAP_BASE (virtual address PAGE_OFFSET - 2 MiB, pgtable/highmem.h). Not a physical address'),
    (_win_edge, r'^q20_', 'compared with the edges of the trace window (run-time check, board-q20.c)'),
    (lambda v, ma: v in (0xBFB79CEF, 0xBFF39CF2, 0xBFFB9CFB, 0xBFFB9CFC), r'^binder_thread_write$',
     'negated binder command numbers (_IOW(\'c\', n, ...)): addends for the range comparison of a switch'),
    (lambda v, ma: v == 0xBFDFFFFF, r'^netdev_increment_features$', 'netdev feature bit mask'),
    (lambda v, ma: True, r'^K256$', 'SHA-256 constant table (data inside .text)'),
    (lambda v, ma: v == 0xBF800000, r'^a2xx_drawctxt_create$',
     '-1.0f. A floating-point constant put into the GPU command stream (adreno_a2xx.c lines 789, 1024). Not an address'),
    (lambda v, ma: v == 0xBF597FC7, r'^sha256_transform$', 'SHA-256 round constant K[23] (crypto/sha256_generic.c, built for CRYPTO_SHA256). Not an address'),
    (lambda v, ma: v == 0xBFD2D26D, r'^AES_Te$',
     '(patch 0144) a word of the AES encryption table of arch/arm/crypto/aes-armv4.S, built for CRYPTO_AES_ARM (data inside .text). Not an address'),
    (lambda v, ma: v == 0xBF6D7AEB, r'^AES_Td$',
     '(patch 0144) a word of the AES decryption table of arch/arm/crypto/aes-armv4.S, built for CRYPTO_AES_ARM (data inside .text). Not an address'),
    (lambda v, ma: v == 0xBFFB9E9C, r'^acdb_ioctl$',
     'test (patch 0074, qdsp6v2/audio_acdb.c): a negated audio ioctl number, the addend for the range comparison of its switch. Not an address'),
]
# Places in data sections whose values are coincidence altogether (compressed data, symbol name table). They are not examined.
RAMTOP_NOISE = re.compile(r'^(kallsyms_.*|kernel_config_data)$')


def check_ramtop(img, elf, cfg, ma):
    section('5b. Constants pointing at the top of RAM (0x%08x-0x%08x) (vmlinux)' % (RAMTOP[0], RAMTOP[1] - 1))
    if 'CONFIG_Q20_BREADCRUMB_PHYS' not in cfg or 'CONFIG_Q20_RAM_CONSOLE_PHYS' not in cfg:
        row('FAIL', 'forbidden addresses', 'no Q20 settings in the configuration')
        return
    bc = int(cfg['CONFIG_Q20_BREADCRUMB_PHYS'], 0)
    rc = int(cfg['CONFIG_Q20_RAM_CONSOLE_PHYS'], 0)
    forbidden = [(a, b, n) for a, b, n in ma.Q20_FORBIDDEN if a >= RAMTOP[0]]

    def zone(v):
        for a, b, n in forbidden:
            if a <= v < b:
                return 'forbidden range (%s)' % n
        if ma.Q20_PMEM_FREE[0] <= v < ma.Q20_PMEM_FREE[1]:
            return 'trace window'
        return 'reserved range'

    ir = elf.by_name.get('__initramfs_start'), elf.by_name.get('__initramfs_size')
    ramfs = (ir[0][0][0], ir[0][0][0] + 0x100000) if ir[0] else (0, 0)
    if ir[0] and ir[1]:
        # __initramfs_size is the address of the 8-byte datum holding the size (usr/initramfs_data.S).
        ramfs = (ir[0][0][0], ir[1][0][0] + 8)
    code, data_aligned, noise = [], [], {}
    seen_default = {'q20_bc_phys_addr': False, 'q20_ramcon_phys': False}
    for v, locs in img.words.items():
        if not (RAMTOP[0] <= v < RAMTOP[1]):
            continue
        for loc in locs:
            sec = elf.section_of(loc)
            _a, _sz, nm = elf.symbol_at(loc)
            if sec['flags'] & 4:
                code.append((loc, v, nm, 'literal'))
            elif RAMTOP_NOISE.match(nm) or ramfs[0] <= loc < ramfs[1]:
                noise['(compressed data, name table)'] = noise.get('(compressed data, name table)', 0) + 1
            elif v & 0xfff:
                noise[nm] = noise.get(nm, 0) + 1
            else:
                data_aligned.append((loc, v, nm, sec['name']))
    for v, locs in img.pairs.items():
        if RAMTOP[0] <= v < RAMTOP[1]:
            for loc in locs:
                code.append((loc, v, elf.symbol_at(loc)[2], 'movw/movt'))
    for top, locs in img.unpaired.items():
        if (RAMTOP[0] >> 16) <= top <= ((RAMTOP[1] - 1) >> 16):
            for loc in locs:
                row('WARN', '0x%04xxxxx (movt only)' % top, '%s+?: the instruction setting the lower 16 bits was not found (check by hand)'
                    % elf.symbol_at(loc)[2])

    # Data: a 4 KiB aligned value may be an address. Only the two defaults may be there.
    for loc, v, nm, sec in sorted(data_aligned):
        if nm == 'q20_bc_phys_addr' and v == bc:
            seen_default[nm] = True
            row('OK', '0x%08x %s (%s)' % (v, nm, sec), 'breadcrumb page default, ' + zone(v))
        elif nm == 'q20_ramcon_phys' and v == rc:
            seen_default[nm] = True
            row('OK', '0x%08x %s (%s)' % (v, nm, sec), 'ram_console default, ' + zone(v))
        else:
            row('FAIL', '0x%08x %s (%s)' % (v, nm, sec), 'data constant not reviewed, ' + zone(v))
    for nm, what in (('q20_bc_phys_addr', 'breadcrumb page'), ('q20_ramcon_phys', 'ram_console')):
        if not seen_default[nm]:
            row('FAIL', nm, 'the %s default was not found in the data (the detection does not work or the variable changed)' % what)
    # Code: whatever the value, it must be in the reviewed list.
    for loc, v, nm, kind in sorted(code, key=lambda t: (t[1], t[2], t[0])):
        why = None
        for pred, pat, reason in RAMTOP_OK:
            if re.match(pat, nm) and pred(v, ma):
                why = reason
                break
        row('note' if why else 'FAIL', '0x%08x <- %s (%s)' % (v, nm, kind), why or ('code constant not reviewed, ' + zone(v)))
    row('note', 'unaligned data words (taken as coincidence)',
        ', '.join('%s %d' % kv for kv in sorted(noise.items())) or 'none')

    # Static I/O map: map_desc {virtual, pfn, length, type}. The only entry mapping RAM (0x80000000 and above) must be SMEM.
    sym = elf.by_name.get('msm8960_io_desc')
    if not sym or not sym[0][1]:
        row('FAIL', 'msm8960_io_desc', 'symbol missing: the static I/O map was not checked')
    else:
        a, sz = sym[0][0], sym[0][1]
        sec = elf.section_of(a)
        ents = struct.unpack_from('<%dI' % (sz // 4), elf.data, a - sec['addr'] + sec['off'])
        bad, ram = [], []
        for i in range(0, len(ents) - 3, 4):
            virt, pfn, length, _type = ents[i:i + 4]
            p0, p1 = pfn << 12, (pfn << 12) + length
            if not length:
                continue
            for f0, f1, n in ma.Q20_FORBIDDEN:
                if p0 < f1 and f0 < p1:
                    bad.append('0x%08x+0x%x -> 0x%08x (%s)' % (p0, length, virt, n))
            if p1 > 0x80000000:
                ram.append((p0, length, virt))
        row('OK' if not bad else 'FAIL', 'forbidden ranges in the static I/O map', ', '.join(bad) or 'none (%d entries)' % (len(ents) // 4))
        smem_only = len(ram) <= 1 and all(p0 == 0x80000000 and virt == 0xFA300000 for p0, _l, virt in ram)
        row('OK' if smem_only else 'FAIL', 'RAM mapped by the static I/O map',
            (', '.join('0x%08x+0x%x -> 0x%08x' % t for t in ram) + (' (SMEM, read only: item 7)' if smem_only else ''))
            if ram else 'none at build time. The pfn of the SMEM entry is filled in at run time from msm_shared_ram_phys (io.c lines 53-54; the board sets it to 0x80000000)')
    sym = elf.by_name.get('q20_bc_io_desc')
    if sym:
        a = sym[0][0]
        sec = elf.section_of(a)
        virt, pfn, length, _t = struct.unpack_from('<4I', elf.data, a - sec['addr'] + sec['off'])
        row('OK' if (virt, pfn) == (0, 0) and length == 0x1000 else 'FAIL', 'q20_bc_io_desc',
            'the address is empty (at run time q20_map_breadcrumb() checks the window and fills in one page only)'
            if (virt, pfn) == (0, 0) else 'virtual 0x%08x pfn 0x%x: an address fixed at build time is left' % (virt, pfn))
    else:
        row('FAIL', 'q20_bc_io_desc', 'symbol missing')


# ---------------------------------------------------------------- 5. addresses

def check_addresses(cfg, info, ma):
    section('5. Trace area addresses (with the default ATAG_MEM)')
    po = int(info.get('phys_offset', '0'), 0)
    row('OK' if po == 0x90000000 else 'FAIL', 'PHYS_OFFSET 0x%08x' % po, 'above smem, modem, TZ and efs (0x80000000-0x8fdfffff)')
    if 'CONFIG_Q20_BREADCRUMB_PHYS' not in cfg or 'CONFIG_Q20_RAM_CONSOLE_PHYS' not in cfg:
        row('FAIL', 'breadcrumb and ram_console addresses', 'not in the configuration (not a Q20 kernel)')
        return po, 0, None
    kend = int(info['sym__end'], 0) - 0xc0000000 + po
    bc = int(cfg['CONFIG_Q20_BREADCRUMB_PHYS'], 0)
    rc = (int(cfg['CONFIG_Q20_RAM_CONSOLE_PHYS'], 0), int(cfg['CONFIG_Q20_RAM_CONSOLE_SIZE'], 0))
    banks = ma.auto_banks(po)
    blob = ma.encode(banks, 'nosmp')
    opt = dict(phys_offset=po, kernel_end=kend, load_addr=po + 0x100, breadcrumb=bc, ramcon_default=rc, zimage=None)
    errs, wrn, s = ma.check(blob, opt)
    row('note', 'banks', ', '.join('0x%08x+%dM' % (st, sz >> 20) for st, sz in banks))
    row('note', 'kernel', '0x%08x-0x%08x' % (po + 0x8000, kend - 1))
    row('note', 'breadcrumb', '0x%08x-0x%08x' % (bc, bc + 0xfff))
    row('note', 'ram_console', '0x%08x-0x%08x' % (rc[0], rc[0] + rc[1] - 1))
    for e in errs:
        row('FAIL', 'address check', e)
    for w in wrn:
        row('WARN', 'address check', w)
    if not errs:
        row('OK', 'no overlap with reserved ranges, banks or the kernel', 'make-atags.py check()')
    zone = [n for a, b, _k, n in ma.Q20_RAM_MAP if a <= bc < b] + [n for a, b, _k, n in ma.Q20_RAM_MAP if a <= rc[0] < b]
    row('note', 'ranges they are in', ' / '.join(zone))
    # Trace window: is the limit the kernel checks at run time (CONFIG) the free space of preserved memory the tools know.
    win = (int(cfg.get('CONFIG_Q20_TRACE_WINDOW_START', '0'), 0), int(cfg.get('CONFIG_Q20_TRACE_WINDOW_END', '0'), 0))
    row('OK' if win == ma.Q20_PMEM_FREE else 'FAIL', 'trace window 0x%08x-0x%08x' % (win[0], win[1] - 1),
        'must equal the free space of preserved memory: 0x%08x-0x%08x'
        % (ma.Q20_PMEM_FREE[0], ma.Q20_PMEM_FREE[1] - 1))
    # Object bb2droid_trace (physical 0xBFEFB000, 0x80000): memory whose contents were seen to survive a reboot on the phone.
    lay = ma.trace_object_layout(ma.TRACE_OBJ_DEFAULT)
    row('OK' if bc == lay['crumb'] else 'FAIL', 'breadcrumb default is +0x%x of object bb2droid_trace' % ma.TRACE_OBJ_CRUMB[0],
        '0x%08x (expected 0x%08x)' % (bc, lay['crumb']))
    row('OK' if rc == lay['ramcon'] else 'FAIL', 'ram_console default is +0x%x of object bb2droid_trace' % ma.TRACE_OBJ_RAMCON[0],
        '0x%x@0x%08x (expected 0x%x@0x%08x)' % (rc[1], rc[0], lay['ramcon'][1], lay['ramcon'][0]))
    hit = []
    for label, st, sz in (('breadcrumb', bc, 0x1000), ('ram_console', rc[0], rc[1])):
        for f0, f1, name in ma.Q20_FORBIDDEN:
            if st < f1 and f0 < st + sz:
                hit.append('%s overlaps %s' % (label, name))
        for o0, osz in (lay['loader'], lay['payload_log']):
            if st < o0 + osz and o0 < st + sz:
                hit.append('%s overlaps the loader/payload area 0x%08x' % (label, o0))
    row('OK' if not hit else 'FAIL', 'no overlap with forbidden ranges or the loader area', '; '.join(hit) or
        ', '.join('%s 0x%08x-0x%08x' % (n, a, b - 1) for a, b, n in ma.Q20_FORBIDDEN))
    return po, kend, bc


# ---------------------------------------------------------------- 6. zImage

def movw_movt_values(blob, start, end):
    """Extract the values of movw/movt pairs, in order, from the ARM instructions in the byte range [start, end)."""
    out = []
    last = {}
    for off in range(start, min(end, len(blob) - 3), 4):
        (v,) = struct.unpack_from('<I', blob, off)
        op = v & 0x0ff00000
        if (v >> 28) == 0xf:
            continue
        imm = ((v >> 4) & 0xf000) | (v & 0xfff)
        rd = (v >> 12) & 0xf
        if op == 0x03000000:
            last[rd] = imm
        elif op == 0x03400000 and rd in last:
            out.append((off, (imm << 16) | last.pop(rd)))
    return out


def check_zimage(path, info, cfg, elf, po, bc, ma):
    section('6. zImage')
    if bc is None:
        row('FAIL', 'breadcrumb instructions', 'not checked: the address is unknown')
        bc = -1
    with open(path, 'rb') as f:
        z = f.read()
    magic, zstart, zend = struct.unpack_from('<III', z, 0x24)
    row('OK' if magic == 0x016f2818 else 'FAIL', 'header magic 0x%08x' % magic, 'offset 0x24')
    row('OK' if zstart == 0 and zend == len(z) else 'FAIL', 'start 0x%x end 0x%x' % (zstart, zend), 'file size %d' % len(z))
    nops = all(struct.unpack_from('<I', z, i)[0] == 0xe1a00000 for i in range(0, 0x20, 4))
    row('OK' if nops else 'FAIL', 'first 8 words are nop', 'the entry point is load address +0')
    zrel = int(info.get('zsym_zreladdr', '0'), 0)
    row('OK' if zrel == po + 0x8000 else 'FAIL', 'zreladdr 0x%08x' % zrel, 'PHYS_OFFSET + 0x8000')
    import hashlib
    sha = hashlib.sha256(z).hexdigest()
    row('OK' if sha == info.get('zImage_sha256') else 'FAIL', 'sha256', sha)

    # Breadcrumb address block: two words the loader may rewrite just before loading (mach/q20_breadcrumb.h).
    try:
        blk = ma.zimage_crumb_block(z)
    except ma.AtagError as e:
        row('FAIL', 'breadcrumb address block', str(e))
        return
    zparam = int(info.get('zsym_q20_bc_param', '0'), 0)
    zmark = int(info.get('zsym_q20_bc_mark', '0'), 0)
    zrestart = int(info.get('zsym_restart', '0'), 0)
    row('OK' if blk['offset'] == zparam else 'FAIL', 'block offset zImage+0x%x' % blk['offset'],
        'tag at +0x30, offset at +0x34. Linker symbol q20_bc_param = 0x%x' % zparam)
    row('OK' if blk['addr'] == bc and blk['default'] == bc else 'FAIL', 'block address 0x%08x, build default 0x%08x'
        % (blk['addr'], blk['default']), 'must equal CONFIG_Q20_BREADCRUMB_PHYS (look at a rewritten copy with patch-crumb-addr.py show)')
    row('OK' if blk['intact'] else 'FAIL', 'block complement 0x%08x' % blk['inv'], '~address')
    win = (int(cfg.get('CONFIG_Q20_TRACE_WINDOW_START', '0'), 0), int(cfg.get('CONFIG_Q20_TRACE_WINDOW_END', '0'), 0))
    row('OK' if blk['window'] == win else 'FAIL', 'window the decompressor accepts',
        '0x%08x-0x%08x' % (blk['window'][0], blk['window'][1] - 1) if blk['window'] else 'instructions not found')
    row('OK' if zrestart and zrestart < zmark < blk['offset'] else 'FAIL', 'the record routine and the block are after restart',
        'restart 0x%x < q20_bc_mark 0x%x < block 0x%x (they move along when the decompressor relocates itself)' % (zrestart, zmark, blk['offset']))

    def word(off):
        return struct.unpack_from('<I', z, off)[0]

    # Body of q20_bc_mark: the only instructions writing memory must be str r3,[r1] and str r3,[r1,r0,lsl #2].
    body = [word(o) for o in range(zmark, blk['offset'], 4)] if zmark else []
    stores = [v for v in body if (v & 0x0c100000) == 0x04000000 and (v >> 28) != 0xf]     # str/strb
    multi = [v for v in body if (v & 0x0e100000) == 0x08000000]                            # stm
    row('OK' if stores == [0xe5813000, 0xe7813100] and not multi else 'FAIL', 'store instructions of q20_bc_mark',
        ', '.join('0x%08x' % v for v in stores + multi) + ' (str r3,[r1] / str r3,[r1,r0,lsl #2])')
    loads = [zmark + 4 * i + 8 + (v & 0xfff) for i, v in enumerate(body) if (v & 0xfffff000) == 0xe59f1000]
    row('OK' if loads == [blk['offset'] + 4] else 'FAIL', 'address word q20_bc_mark reads',
        ', '.join('zImage+0x%x' % o for o in loads) + ' (block +4)')

    # Stage calls of the decompressor: mov r0, #stage ; bl q20_bc_mark
    stages = {}
    for off in range(0, min(blk['offset'], 0x1000) - 4, 4):
        v, nx = word(off), word(off + 4)
        if (v & 0xffffff00) == 0xe3a00000 and (nx & 0xff000000) == 0xeb000000:
            rel = nx & 0xffffff
            if rel & 0x800000:
                rel -= 0x1000000
            if off + 4 + 8 + (rel << 2) == zmark:
                stages.setdefault(v & 0xff, off)
    for st in (1, 2, 3, 4, 5):
        if st in stages:
            row('OK', 'decompressor breadcrumb 0x%02x' % st, 'zImage+0x%x' % stages[st])
        else:
            row('FAIL', 'decompressor breadcrumb 0x%02x' % st, 'mov r0,#stage; bl q20_bc_mark not found')
    if 1 in stages:
        # distance from the entry (offset 0) to stage 0x01
        row('OK' if stages[1] < 0x100 else 'WARN', 'distance to 0x01', '%d bytes' % stages[1])
    if 2 in stages:
        row('OK' if stages[2] < zrestart else 'FAIL', '0x01 and 0x02 come before restart',
            '0x%x < 0x%x (they run once only, in the copy before relocation)' % (stages[2], zrestart))
    if 5 in stages:
        nxt = [word(stages[5] + 8), word(stages[5] + 12)]
        row('OK' if nxt == [0xe1a03001, 0xe1e05003] else 'FAIL', 'values passed to the kernel',
            'mov r3, r1 ; mvn r5, r3 (r3 = page address or 0, r5 = ~r3)')

    # Kernel: stext (MMU off) takes r3/r5, stores into q20_bc_phys_addr and leaves 0x10 and 0x11.
    d = elf.data
    st = elf.by_name['stext'][0][0]
    sec = elf.section_of(st)
    base = st - sec['addr'] + sec['off']
    head = [struct.unpack_from('<I', d, base + 4 * i)[0] for i in range(16)]
    seq = [0xe1e06005, 0xe1360003, 0x05843000, 0xe5944000]     # mvn r6,r5; teq r6,r3; streq r3,[r4]; ldr r4,[r4]
    pos = [i for i in range(len(head) - 3) if head[i:i + 4] == seq]
    row('OK' if pos else 'FAIL', 'the kernel takes the address from the decompressor',
        'stext+0x%x: mvn r6,r5; teq r6,r3; streq r3,[r4]; ldr r4,[r4]' % (4 * pos[0]) if pos else 'instructions not found')
    vals = movw_movt_values(d, base, base + 0x400)
    found = {}
    for off, v in vals:
        if (v & 0xffff0000) == 0x51320000:
            found.setdefault(v & 0x3ff, off - base)
    for stg in (0x10, 0x11):
        row('OK' if stg in found else 'FAIL', 'kernel breadcrumb 0x%02x (physical address, MMU off)' % stg,
            'stext+0x%x' % found[stg] if stg in found else 'instruction not found')
    ms = elf.by_name.get('__mmap_switched')
    if ms:
        base = ms[0][0] - elf.section_of(ms[0][0])['addr'] + elf.section_of(ms[0][0])['off']
        vals = [v for _o, v in movw_movt_values(d, base, base + 0x40)]
        ok = 0xFE800000 in vals and 0x51320012 in vals
        row('OK' if ok else 'FAIL', 'kernel breadcrumb 0x12 (virtual 0xFE800000 + offset of the page within its section)', '__mmap_switched')
    # q20_bc_phys_addr: stext writes it before the BSS is cleared, so it must be in .data, and its initial value is the build default.
    sym = elf.by_name.get('q20_bc_phys_addr')
    if not sym:
        row('FAIL', 'q20_bc_phys_addr', 'symbol missing')
    else:
        a = sym[0][0]
        sec = elf.section_of(a)
        in_data = sec is not None and sec['type'] != 8 and elf.by_name['_sdata'][0][0] <= a < elf.by_name['_edata'][0][0]
        val = struct.unpack_from('<I', d, a - sec['addr'] + sec['off'])[0] if in_data else None
        row('OK' if in_data and val == bc else 'FAIL', 'q20_bc_phys_addr',
            '%s, initial value %s' % (sec['name'] if sec else '?', '0x%08x' % val if val is not None else 'none (BSS)'))


# ---------------------------------------------------------------- 6b. emulation

class Arm:
    """An ARM interpreter that knows just what the breadcrumb code uses. An unknown instruction stops it with an exception."""

    class Stop(Exception):
        pass

    def __init__(self, read):
        self.r = [0] * 16
        self.n = self.z = self.c = self.v = 0
        self.read_mem = read          # address -> word, None when there is none
        self.writes = {}              # address -> value (in the order written)
        self.steps = 0

    def load(self, addr):
        if addr & 3:
            raise Arm.Stop('unaligned read 0x%08x' % addr)
        if addr in self.writes:
            return self.writes[addr]
        v = self.read_mem(addr)
        if v is None:
            raise Arm.Stop('reads an unknown place 0x%08x' % addr)
        return v

    def cond(self, cc):
        n, z, c, v = self.n, self.z, self.c, self.v
        t = [z, not z, c, not c, n, not n, v, not v, c and not z, (not c) or z,
             n == v, n != v, (not z) and n == v, z or n != v, True][cc]
        return bool(t)

    def shift(self, val, typ, amt, carry):
        if amt == 0:
            return val, carry
        if typ == 0:
            return (val << amt) & 0xffffffff, (val >> (32 - amt)) & 1
        if typ == 1:
            return val >> amt, (val >> (amt - 1)) & 1
        raise Arm.Stop('unknown shift %d' % typ)

    def step(self):
        pc = self.r[15]
        i = self.load(pc)
        self.steps += 1
        nxt = (pc + 4) & 0xffffffff
        self.r[15] = (pc + 8) & 0xffffffff          # the pc the instruction sees
        cc = i >> 28
        if cc == 0xf:
            raise Arm.Stop('unconditional extension instruction 0x%08x' % i)
        if not self.cond(cc):
            self.r[15] = nxt
            return
        rn, rd, rm = (i >> 16) & 15, (i >> 12) & 15, i & 15
        top = (i >> 20) & 0xff
        if (i & 0x0e000000) == 0x0a000000:                           # b, bl
            off = i & 0xffffff
            if off & 0x800000:
                off -= 0x1000000
            if i & 0x01000000:
                self.r[14] = nxt
            self.r[15] = (pc + 8 + (off << 2)) & 0xffffffff
            return
        if top == 0x30 or top == 0x34:                               # movw, movt
            imm = ((i >> 4) & 0xf000) | (i & 0xfff)
            self.r[rd] = imm if top == 0x30 else (self.r[rd] & 0xffff) | (imm << 16)
        elif (i & 0x0fbf0fff) == 0x010f0000:                         # mrs rd, cpsr
            self.r[rd] = 0x000001d3
        elif (i & 0x0db0f000) == 0x0120f000:                         # msr cpsr, ...
            pass
        elif (i & 0x0fe00070) == 0x07e00050:                         # ubfx
            lsb, width = (i >> 7) & 31, ((i >> 16) & 31) + 1
            self.r[rd] = (self.r[rm] >> lsb) & ((1 << width) - 1)
        elif (i & 0x0c000000) == 0x04000000:                         # ldr, str (word, pre-indexed, no write-back)
            if (i & 0x01600000) != 0x01000000:
                raise Arm.Stop('unknown ldr/str form 0x%08x' % i)
            if i & 0x02000000:
                off, _c = self.shift(self.r[rm], (i >> 5) & 3, (i >> 7) & 31, 0)
            else:
                off = i & 0xfff
            addr = (self.r[rn] + (off if i & 0x00800000 else -off)) & 0xffffffff
            if i & 0x00100000:
                self.r[rd] = self.load(addr)
            else:
                if addr & 3:
                    raise Arm.Stop('unaligned write 0x%08x' % addr)
                self.writes[addr] = self.r[rd]
        elif (i & 0x0c000000) == 0x00000000:                         # data processing
            op, sbit = (i >> 21) & 15, (i >> 20) & 1
            carry = self.c
            if i & 0x02000000:
                rot = ((i >> 8) & 15) * 2
                b = ((i & 0xff) >> rot | (i & 0xff) << (32 - rot)) & 0xffffffff if rot else i & 0xff
                if rot:
                    carry = b >> 31
            else:
                if i & 0x10:
                    raise Arm.Stop('register-specified shift 0x%08x' % i)
                b, carry = self.shift(self.r[rm], (i >> 5) & 3, (i >> 7) & 31, carry)
            a = self.r[rn]
            if op in (0, 8):
                res = a & b
            elif op in (1, 9):
                res = a ^ b
            elif op in (2, 10):
                res = a + (b ^ 0xffffffff) + 1
                carry = res >> 32
            elif op == 4:
                res = a + b
                carry = res >> 32
            elif op == 12:
                res = a | b
            elif op == 13:
                res = b
            elif op == 14:
                res = a & ~b
            elif op == 15:
                res = b ^ 0xffffffff
            else:
                raise Arm.Stop('unknown operation %d (0x%08x)' % (op, i))
            res &= 0xffffffff
            if sbit:
                self.n, self.z, self.c = res >> 31, int(res == 0), int(bool(carry))
            if op not in (8, 9, 10, 11):
                self.r[rd] = res
                if rd == 15:
                    return
        else:
            raise Arm.Stop('unknown instruction 0x%08x (pc 0x%08x)' % (i, pc))
        self.r[15] = nxt

    def run(self, pc, until, limit=400):
        """From pc until it reaches until (a set of addresses)."""
        self.r[15] = pc
        while self.r[15] not in until:
            if self.steps >= limit:
                raise Arm.Stop('more than %d instructions (pc 0x%08x)' % (limit, self.r[15]))
            self.step()


def check_emulation(zpath, info, cfg, elf, ma):
    section('6b. Emulation of the breadcrumb machine code (interpreter of this script. Not the phone, not QEMU)')
    with open(zpath, 'rb') as f:
        z = f.read()
    try:
        blk = ma.zimage_crumb_block(z)
    except ma.AtagError as e:
        row('FAIL', 'emulation', str(e))
        return
    zmark = int(info.get('zsym_q20_bc_mark', '0'), 0)
    bc = int(cfg['CONFIG_Q20_BREADCRUMB_PHYS'], 0)
    lo, hi = ma.Q20_PMEM_FREE
    LOAD = 0x92000000
    SENT = 0xdead0000
    KERNEL = 0x90008000

    def zmem(addr_word, inv_word):
        def read(a):
            o = a - LOAD
            if o == blk['offset'] + 4:
                return addr_word
            if o == blk['offset'] + 8:
                return inv_word
            if 0 <= o <= len(z) - 4:
                return struct.unpack_from('<I', z, o)[0]
            return None
        return read

    cases = [   # (name, address in the block, complement in the block, must it be accepted)
        ('default', bc, bc ^ 0xffffffff, True),
        ('moved object (+0x10000)', bc + 0x10000, (bc + 0x10000) ^ 0xffffffff, True),
        ('first page of the window', lo, lo ^ 0xffffffff, True),
        ('last page of the window', hi - 0x1000, (hi - 0x1000) ^ 0xffffffff, True),
        ('just before the window (last page of the stock objects)', lo - 0x1000, (lo - 0x1000) ^ 0xffffffff, False),
        ('just after the window (ring buffer)', hi, hi ^ 0xffffffff, False),
        ('address 0xBFD00000 (core_dump)', 0xbfd00000, 0xbfd00000 ^ 0xffffffff, False),
        ('preserved memory TOC', 0xbf1f7000, 0xbf1f7000 ^ 0xffffffff, False),
        ('ramdump descriptor', 0xbffff000, 0xbffff000 ^ 0xffffffff, False),
        ('IMEM', 0x2a03f000, 0x2a03f000 ^ 0xffffffff, False),
        ('Linux bank 0x90000000', 0x90000000, 0x90000000 ^ 0xffffffff, False),
        ('0', 0, 0xffffffff, False),
        ('not 4 KiB aligned', bc + 4, (bc + 4) ^ 0xffffffff, False),
        ('complement mismatch (one bit)', bc, bc ^ 0xfffffffe, False),
        ('address in place of the complement', bc, bc, False),
    ]
    bad = []
    try:
        for name, addr, inv, accept in cases:
            for stage in (0x01, 0x05):
                m = Arm(zmem(addr, inv))
                m.r[0], m.r[14] = stage, SENT
                m.r[4], m.r[7], m.r[8] = KERNEL, 4960, 0x90000100
                m.run(LOAD + zmark, {SENT}, limit=40)
                want = {addr: 0x51320000 | stage, addr + 4 * stage: 0x51320000 | stage} if accept else {}
                if m.writes != want or m.r[1] != (addr if accept else 0):
                    bad.append('%s stage 0x%02x: r1=0x%08x, written %s' % (
                        name, stage, m.r[1], ', '.join('0x%08x' % a for a in m.writes) or 'nothing'))
                if (m.r[4], m.r[7], m.r[8]) != (KERNEL, 4960, 0x90000100):
                    bad.append('%s: r4, r7 or r8 was changed' % name)
        row('OK' if not bad else 'FAIL', 'q20_bc_mark: %d addresses x 2 stages' % len(cases),
            '; '.join(bad[:4]) or 'the %d accepted write only word[0] and word[stage] of the page, the %d rejected write nothing and give r1=0'
            % (sum(1 for c in cases if c[3]), sum(1 for c in cases if not c[3])))

        # Entry: from zImage+0 until the first stage call returns. r1 and r2 must have been moved to r7 and r8.
        m = Arm(zmem(bc, bc ^ 0xffffffff))
        m.r[0], m.r[1], m.r[2] = 0, 4960, 0x90000100
        ret = None
        for off in range(0x38, 0x100, 4):
            v = struct.unpack_from('<I', z, off)[0]
            if (v & 0xff000000) == 0xeb000000 and off + 8 + ((v & 0xffffff) << 2) == zmark:
                ret = off + 4
                break
        m.run(LOAD, {LOAD + ret}, limit=60)
        okay = m.writes == {bc: 0x51320001, bc + 4: 0x51320001} and (m.r[7], m.r[8]) == (4960, 0x90000100)
        row('OK' if okay else 'FAIL', 'decompressor entry -> stage 0x01',
            'after %d instructions 0x51320001 at 0x%08x, r7=%d r8=0x%08x' % (m.steps, bc, m.r[7], m.r[8]))

        # Handoff to the kernel: from the mov r0 of stage 0x05 to mov pc, r4.
        s5 = None
        for off in range(0x38, blk['offset'] - 4, 4):
            v, nx = struct.unpack_from('<II', z, off)
            if v == 0xe3a00005 and (nx & 0xff000000) == 0xeb000000 and off + 12 + ((nx & 0xffffff) << 2) == zmark:
                s5 = off
        handed = {}
        bad = []
        for name, addr, inv, accept in cases:
            m = Arm(zmem(addr, inv))
            m.r[4], m.r[7], m.r[8] = KERNEL, 4960, 0x90000100
            m.run(LOAD + s5, {KERNEL}, limit=40)
            page = addr if accept else 0
            if (m.r[0], m.r[1], m.r[2], m.r[3], m.r[5]) != (0, 4960, 0x90000100, page, page ^ 0xffffffff):
                bad.append('%s: r0-r3,r5 = %s' % (name, ' '.join('0x%x' % m.r[k] for k in (0, 1, 2, 3, 5))))
            handed[name] = (m.r[3], m.r[5])
        row('OK' if not bad else 'FAIL', 'decompressor -> kernel: r0=0 r1=4960 r2=ATAG, r3=page r5=~r3',
            '; '.join(bad[:3]) or 'all %d (a rejected address gives r3=0, r5=0xffffffff)' % len(cases))
    except Arm.Stop as e:
        row('FAIL', 'decompressor emulation', str(e))
        return

    # ---- Kernel: run at the virtual addresses as linked (the entry code is pc-relative, so the arithmetic is the same at the physical address).
    def kread(a):
        sec = elf.section_of(a)
        if sec is None or sec['type'] == 8:
            return None
        return struct.unpack_from('<I', elf.data, a - sec['addr'] + sec['off'])[0]

    var = elf.by_name['q20_bc_phys_addr'][0][0]
    stext = elf.by_name['stext'][0][0]
    cpt = elf.by_name['__create_page_tables'][0][0]
    msw = elf.by_name['__mmap_switched'][0][0]

    def find(start, end, pred):
        for a in range(start, end, 4):
            if pred(kread(a), a):
                return a
        raise Arm.Stop('expected instruction not found in the kernel (0x%08x-)' % start)

    try:
        mrc = find(stext, stext + 0x80, lambda v, a: (v & 0x0f100f10) == 0x0e100f10)            # mrc: stop here
        after_cpt = find(stext, stext + 0x100, lambda v, a: (v & 0xff000000) == 0xeb000000
                         and (a + 8 + (((v & 0xffffff) ^ 0x800000) - 0x800000) * 4) & 0xffffffff == cpt) + 4
        ldr_sp = find(after_cpt, after_cpt + 0x40, lambda v, a: (v & 0xfffff000) == 0xe59fd000)  # ldr sp, =...
        slot = find(cpt, cpt + 0x200, lambda v, a: v == 0xe3030fa0)                            # movw r0, #0x3fa0
        sect0 = find(slot - 0x20, slot, lambda v, a: (v & 0x0fbff000) == 0x020f0000)           # adr r0, q20_bc_ref
        ret = find(slot, slot + 0x20, lambda v, a: v == 0xe1a0f00e)                            # mov pc, lr
        adr = find(msw, msw + 0x60, lambda v, a: (v & 0xfffff000) == 0xe28f3000)               # adr r3, __mmap_switched_data
        PGD, PROC, FLAGS = 0x90004000, 0x00010000, 0x00000c02
        kcases = [   # (name, r3, r5, expected q20_bc_phys_addr)
            ('decompressor passes the default', bc, bc ^ 0xffffffff, bc),
            ('decompressor passes a moved value', bc + 0x10000, (bc + 0x10000) ^ 0xffffffff, bc + 0x10000),
            ('last page of the window', hi - 0x1000, (hi - 0x1000) ^ 0xffffffff, hi - 0x1000),
            ('decompressor passes "no page"', 0, 0xffffffff, 0),
            ('another loader (garbage in r3, r5)', 0x12345678, 0x9abcdef0, bc),
            ('another loader (r3 = r5 = 0)', 0, 0, bc),
        ]
        bad = []
        for name, r3, r5, want in kcases:
            mem = {}

            def read(a, mem=mem):
                if a == PROC + 12:
                    return FLAGS
                return kread(a)
            # start of stext
            m = Arm(read)
            m.r[1], m.r[2], m.r[3], m.r[5] = 4960, 0x90000100, r3, r5
            m.run(stext, {mrc}, limit=40)
            exp = {}
            if want != bc or (r3 ^ r5) == 0xffffffff:
                exp[var] = want
            if want:
                exp.update({want: 0x51320010, want + 0x40: 0x51320010})
            if m.writes != exp or (m.r[0], m.r[1], m.r[2]) != (0, 4960, 0x90000100):
                bad.append('%s stext: written %s' % (name, ', '.join('0x%08x' % a for a in m.writes) or 'nothing'))
            varval = m.writes.get(var, bc)
            # 0x11
            m2 = Arm(lambda a, v=varval: v if a == var else kread(a))
            m2.r[4] = PGD
            m2.run(after_cpt, {ldr_sp}, limit=20)
            exp = {want: 0x51320011, want + 0x44: 0x51320011} if want else {}
            if m2.writes != exp or m2.r[4] != PGD:
                bad.append('%s 0x11: written %s' % (name, ', '.join('0x%08x' % a for a in m2.writes) or 'nothing'))
            # section mapping in __create_page_tables
            m3 = Arm(lambda a, v=varval: v if a == var else (FLAGS if a == PROC + 12 else kread(a)))
            m3.r[4], m3.r[10], m3.r[14] = PGD, PROC, SENT
            m3.run(sect0, {SENT}, limit=20)
            exp = {PGD + 0x3fa0: (want & 0xfff00000) | FLAGS} if want else {}
            if m3.writes != exp or m3.r[4] != PGD:
                bad.append('%s section: %s' % (name, ', '.join('0x%08x=0x%08x' % kv for kv in m3.writes.items()) or 'nothing'))
            # __mmap_switched (MMU on): virtual 0xFE800000 + offset within the section
            m4 = Arm(lambda a, v=varval: v if a == var else kread(a))
            m4.r[0], m4.r[1], m4.r[2], m4.r[9] = 0x10c5387d, 4960, 0x90000100, 0x511f04d4
            m4.run(msw, {adr}, limit=20)
            virt = 0xFE800000 + (want & 0x000ff000)
            exp = {virt: 0x51320012, virt + 0x48: 0x51320012} if want else {}
            if m4.writes != exp or (m4.r[0], m4.r[1], m4.r[2], m4.r[9]) != (0x10c5387d, 4960, 0x90000100, 0x511f04d4):
                bad.append('%s 0x12: written %s' % (name, ', '.join('0x%08x' % a for a in m4.writes) or 'nothing'))
        row('OK' if not bad else 'FAIL', 'kernel stext, 0x11, section mapping, 0x12: %d cases' % len(kcases),
            '; '.join(bad[:4]) or 'writes only the variable q20_bc_phys_addr, word[0] and word[stage] of that page and slot 0xFE8 of the page table. '
            'With "no page" it writes to no page and creates no mapping')
    except Arm.Stop as e:
        row('FAIL', 'kernel emulation', str(e))


# ---------------------------------------------------------------- main

def check_test_initramfs(info):
    """Test profile: is the initramfs built into the kernel the one in the repository (according to build-info.txt)."""
    section('1b. Test initramfs')
    want_bb = None
    for line in io.open(os.path.join(HERE, 'initramfs', 'test', 'busybox.source'), encoding='utf-8'):
        if line.startswith('BUSYBOX_BIN_SHA256='):
            want_bb = line.strip().split('=', 1)[1]
    want_init = hashlib.sha256(open(os.path.join(HERE, 'initramfs', 'test', 'init'), 'rb').read()).hexdigest()
    for key, want, what in (('test_initramfs_busybox_sha256', want_bb, 'busybox (initramfs/test/busybox.source)'),
                            ('test_initramfs_init_sha256', want_init, '/init (initramfs/test/init)')):
        got = info.get(key)
        row('OK' if got and got == want else 'FAIL', what, 'build-info %s, repository %s' % (got, want))


def check_no_builtin_initramfs(info, elf):
    """Hardened test profile: nothing of the test initramfs is in the kernel."""
    section('1b. No built-in initramfs')
    named = sorted(key for key in info if key.startswith('test_initramfs_'))
    row('OK' if not named else 'FAIL', 'build-info.txt names no file of the test initramfs',
        'none' if not named else ', '.join(named))
    start, size = elf.by_name.get('__initramfs_start'), elf.by_name.get('__initramfs_size')
    if not start or not size:
        row('FAIL', 'size of the built-in initramfs', '__initramfs_start or __initramfs_size is not in vmlinux')
        return
    # __initramfs_size is the address of the datum that follows the compressed list (usr/initramfs_data.S).
    held = size[0][0] - start[0][0]
    row('OK' if 0 < held < 1024 else 'FAIL', 'size of the built-in initramfs',
        '%d bytes between __initramfs_start and __initramfs_size (the kernel\'s own list, /dev, /dev/console and /root, is about 512 bytes; '
        'the test initramfs with busybox is several hundred KiB)' % held)


# Android profiles: the same driver functions are also called for SDCC3 (board-q20-sd.c). That case is appended to the reason.
_SD3_CLK_NOTE = (' [msm_sdcc.3 gets q20_sdc3_clk (SDC3_APPS_CLK_MD/NS, SDC3_RESET) and q20_sdc3_p_clk '
                 '(SDC3_HCLK_CTL) of board-q20-sd.c the same way. The parent is q20_sd_pll8_clk (only sets the vote). Registered only with q20_sd=on, debug, rw or rw-debug and with L6 and L7 on]')
DRIVER_NOTES = {
    ('__arm_ioremap', 'msmsdcc_probe'): ' [also 0x800 bytes of SDCC3 0x12180000 (q20_sdc3_resources, item 3c)]',
    ('gpio_request', 'msmsdcc_setup_pins'): ' [SDCC3 has pin_data NULL and returns at once (line 2867). Its pads are dedicated pads]',
    ('gpio_request', 'msmsdcc_slot_status'): ' [SDCC3 has neither status nor status_gpio and does not get here (-ENOENT at lines 6001-6002; lines 4353, 6006)]',
    ('gpio_direction_input', 'msmsdcc_slot_status'): ' [SDCC3 has neither status nor status_gpio and does not get here]',
    ('gpio_request', 'msmsdcc_get_ro'): ' [SDCC3 has plat->wpswitch (q20_sd_wpswitch: 0 only with q20_sd=rw or rw-debug, otherwise 1) and does not take the GPIO path (line 3446)]',
    ('gpio_direction_input', 'msmsdcc_get_ro'): ' [SDCC3 has plat->wpswitch and does not get here]',
}


# Calls of the Classic's drivers, which only the Android configurations build (board-q20-sd.c and the files below).
# Clocks and GPIOs of i2c-qup (qup_i2c.11 = touch, qup_i2c.2 = trackpad). Line numbers refer to drivers/i2c/busses/i2c-qup.c of the base kernel tree.
_IN_CLK_WHY = ('qup_i2c.11 and qup_i2c.2 get only the four clocks of board-q20-input.c: core_clk = q20_in_gsbiN_qup_clk (GSBIn_QUP_APPS_MD/NS, GSBIn_RESET; '
               'the table has a single rate, 24 MHz (PLL8/4, M/N 1/4), the setting BB10 left), iface_clk = q20_in_gsbiN_p_clk (GSBIn_HCLK_CTL bit 4). '
               'The parent is q20_in_pll8_clk (only sets the vote). The devices are registered only when q20_touch= or q20_tpad= is on and the check of q20_in_bus_up() passed. '
               'Without transfers runtime PM switches both clocks off after 1 second (same as the idle state under BB10). '
               '[patch 0050: qup_i2c.3 (gauge) gets q20b_gsbi3_qup_clk and q20b_gsbi3_p_clk of board-q20-batt.c. The same single-row 24 MHz table, '
               'parent q20b_pll8_clk (vote only). Registered only with q20_batt=on and after the same check in q20b_bus_up() passed] '
               '[patch 0055: qup_i2c.12 (sensors) gets q20s_gsbi12_qup_clk (GSBI12 QUP MD/NS 0x2B28, 0x2B2C, RESET 0x2B3C) and '
               'q20s_gsbi12_p_clk (HCLK_CTL 0x2B20 bit 4) of board-q20-sensors.c. The same single-row 24 MHz table, parent q20s_pll8_clk (vote only). Registered only with q20_sensors=probe and '
               'after q20s_bus_up() passed the same check and also saw MD/NS hold the 24 MHz values BB10 left (0x000100fb, 0x00fc005b). '
               'BB10 keeps the clocks of this bus off while idle, so enable only sets the M/N, root and branch enable bits]')
_IN_GPIO_WHY = ('the board gives the qup_i2c devices no IORESOURCE_IO (i2c_clk, i2c_sda), so every i2c_gpios entry is -1 (lines 1251-1256), '
                'and it supplies msm_i2c_config_gpio (q20_in_i2c_config_gpio: does nothing), so qup_i2c_recover_bus_busy() returns on its first line (lines 699-700). '
                'The pins keep the GSBI function BB10 left them in')
DRIVER_CALL_OK = {
    ('__arm_ioremap', 'q20b_init'): ('(patch 0050): with q20_batt=on q20b_bus_up() reads 4 bytes (GSBI_CTRL) of GSBI3 0x16200000 once, '
                                     'after seeing the pins on function 1 and the AHB branch running, and unmaps at once (no write). Only with q20_thermal=...,fuse '
                                     'q20t_fuse_read() maps one page of QFPROM 0x00700000, reads ten bytes at 0x404-0x408 and 0x414-0x418 and unmaps at once. '
                                     'Linux reads the fuses for the first time on this board there, so an abort is a panic during boot (hence the default is q20_tsens_cal= on the command line)'),
    ('emergency_restart', 'q20t_act'): ('(patch 0050): only with q20_thermal=on and after two consecutive readings of the SoC at 110 C or more (100 C estimated without calibration) or the battery at 75 C or more. '
                                       'arm_pm_restart = q20_restart -> watchdog bite (back to BB10)'),
    ('__arm_ioremap', 'q20_clk_init'): ('clock measurement: only with q20_clkmeas=on on the command line. GCC 0x00900000 (0x4000), MMCC 0x04000000 (0x1000), '
                                        'RPM page 0x00108000 (the whole 0x1000 since patch 0052, read only: regulator words of the status, request and ACK pages. Nothing is written to the control page). It writes the six registers CLK_TEST, PDM_CLK_NS, RINGOSC_NS, '
                                        'RINGOSC_TCXO_CTL, DBG_CFG_REG_HS and LS, and restores them after measuring (header of board-q20-clkmeas.c). '
                                        'Only with q20_mmfab=manual|<kHz> on the command line it maps the whole RPM page (0x1000) and APCS IPC 0x02011000 (0x10) and writes a single MM_FABRIC_CLK request '
                                        '(request page +29, REQ_SEL_0..2, REQ_CTX_0, IPC bit 2, clearing ACK) (patch 0041)'),
    ('__arm_ioremap', 'q20_gpu_map'): ('GPU bring-up: only when q20_gpu= is not off. MMCC 0x04000000 (0x1000), GCC 0x00903000 (0x1000: BB_PLL8_STATUS, '
                                       'BB_PLL_ENA_SC0), GPU 0x04300000 (0x2000), GPU SMMU 0x07C00000 (0x100000). The only writes are those in the per-step list in the header of board-q20-gpu.c, '
                                       'and /proc/q20_gpu keeps the value before and after each write. GPU and SMMU accesses are made with external aborts caught. '
                                       'MAXI_EN5 and PLL2\'s L, M, N, CONFIG and STATUS are only read. PLL2\'s MODE (MMCC +0x31C) is written only with '
                                       'q20_gpu_mhz=200|228|266|320|400 on the command line (patch 0145, q20_gpu_pll2_start, from the core step): found with b3:0 clear and L/M/N 29/17/27 '
                                       '(BB10\'s, 800 MHz), then b2 (out of reset), 10 us, b1 (bypass off), 60 us, the lock bit of STATUS held 50 us within 5 ms, b0 (output on), the lock once more, '
                                       'as sr_pll_clk_enable() and as the camera code has started it on the phone (patch 0122); without the lock MODE goes back to the value found and '
                                       'the GPU runs at 192 MHz from PLL8. It is never stopped afterwards (the GPU\'s clock is never gated). The camera code (test configuration) asks '
                                       'q20_gpu_pll2_camera before it touches PLL2 and leaves a PLL2 started here alone. '
                                       'GPU SMMU writes: SCTLR of a context with translation on (the M bit off), and since patch 0148, only for a context whose FSR reads non-zero '
                                       '(a fault BB10 left; an access stalled in the SMMU keeps the GPU busy), FSR written back to itself and RESUME (+0x820) = 1 (terminate, no retry), '
                                       'the two writes of msm_iommu_fault_handler(), at most 4 times a look. After such a fault, or when RBBM_STATUS is not 0x110, the gfx3d core '
                                       'reset (SW_RESET_CORE b12) is pulsed once more as in the reset step, and the step fails when the GPU does not read idle within 50 ms. '
                                       'A handoff without a fault and with an idle GPU gets one more read of RBBM_STATUS and no new write'),
    ('__arm_ioremap', 'q20_cpu_peek'): ('(patch 0048): only with q20_clkmeas=on and after cpu was written to /proc/q20_clk. Maps one page, reads one word and '
                                        'unmaps at once. It reads only the AUX source selection of the ACC 0x02088014, 0x02098014, 0x02011028, '
                                        'ID, STS0, STS1 and VCTL of SAW2 0x02089000 and 0x02099000, and the PTE fuse word 0x007000C0 (QFPROM). No write. Linux reads the SAW2, ACC and fuse '
                                        'addresses for the first time on this board there, so an abort is an oops (under Android a panic and restart through panic_on_oops=1 of init.rc). If an XPU blocks them '
                                        'the phone may reboot (no persistent state is touched. Not on the boot path). It is noinline and therefore found under this name'),
    ('__arm_ioremap', 'q20_cpu_measure_locked'): ('(patch 0048): only under the same condition as above (echo cpu). 0x40 bytes of APCS GCC 0x02011000. It writes '
                                                  'GCC_APCS_CLK_DIAG alone (+0x1C, the debug multiplexer of the CPU clocks: TEST_CPUL2 of clock-8960.c) and restores the previous value '
                                                  'after measuring. The remaining writes go to the measurement registers of the GCC mapped by q20_clk_init (CLK_TEST, PDM_CLK_NS, RINGOSC_NS, '
                                                  'RINGOSC_TCXO_CTL) and are restored too. No HFPLL, mux, SAW, PMIC or RPM request write'),
    ('__arm_ioremap', 'q20_gpu_rate_decide'): ('(patches 0049, 0052, 0145): once only, with q20_gpu_mhz=192 or more on the command line and when the core step of the GPU runs. Maps one RPM page, '
                                               '0x00108000, reads the status word 0x0010808C, the request word 0x001087E4 and the ACK word 0x00108BE4 of PM8921 S3 (VDD_DIG) '
                                               'and unmaps at once (mach/q20_rails.h). No write (no RPM request is sent). With q20_rail_pmic=on on the command line it only reads seven PM8922 registers '
                                               'over SSBI (0x0E8, S3 0x1E0, S8 0x1F8, S5 0x025, S6 0x036, L23 0x0DA, L24 0x0DC. No bank select write either) and '
                                               'maps one page of SAW2 0x02089000, reads VCTL alone and unmaps at once (an address echo cpu has already read on the phone). '
                                               'Without any evidence of 1.05-1.3 V, or with a single value saying it is lower, 192 MHz is refused and 128 MHz stays. '
                                               'The PLL2 rates of patch 0145 pass the same gate, 320 and 400 MHz with 1.15 V in place of 1.05 V; a rate that fails it is refused and the highest '
                                               'lower rate whose voltage is shown runs. No rate makes it send a request or write a regulator. '
                                               'By default (no q20_gpu_mhz, or 128) nothing is mapped'),
    ('__arm_ioremap', 'q20_gpu_rpm_peek'): ('test (patch 0146, CONFIG_Q20_GPU_RATE): maps one RPM page, 0x00108000, reads four words and unmaps at once: the status, '
                                            'request and ACK words of PM8921 S3 (0x0010808C, 0x001087E4, 0x00108BE4: what q20_gpu_rate_decide reads at boot) and the '
                                            'status word of the multimedia fabric clock (0x00108034, kHz). No write, no RPM request. Called when root writes '
                                            '"rate <MHz>" to /proc/q20_gpu for a row that needs a voltage, and when /proc/q20_gpu is read (its "bus:" line)'),
    ('__arm_ioremap', 'q20_gpu_vdd_now'): ('test (patch 0146, CONFIG_Q20_GPU_RATE): the PMIC half of q20_gpu_rate_decide again, for a rate switch without a boot: '
                                           'only with q20_rail_pmic=on, after the seven PM8922 registers were read over SSBI (no write, no bank select), maps one page of '
                                           'SAW2 0x02089000, reads VCTL alone and unmaps at once. The readings gate the switch as they gate the boot: a row whose '
                                           'voltage is not shown is refused and nothing is written'),
    ('__arm_ioremap', 'platform_smp_prepare_cpus'): ('second core: one page, the park page of q20_park= (CPU1 becomes possible only when it is inside the trace window and outside the banks: '
                                                     'smp_init_cpus -> q20_smp_park_ok). The only writes are the release word (+0x208) and the trace block (+0x800, 0x40 bytes)'),
    ('__arm_ioremap', 'qup_i2c_probe'): ('q20_in_gsbi11_resources and q20_in_gsbi2_resources: 0x1000 bytes of QUP 0x12460000 and 0x16180000 and '
                                         '4 bytes of GSBI 0x12440000 and 0x16100000 (the first transfer writes the I2C protocol 0x20 to GSBI_CTRL, line 791). '
                                         'Only a bus on which q20_in_bus_up() saw GSBI_CTRL empty or already I2C is registered. '
                                         '[patch 0050: q20b_gsbi3_resources = 0x1000 bytes of QUP 0x16280000 and 4 bytes of GSBI3 0x16200000. '
                                         'Only with q20_batt=on and after q20b_bus_up() passed the same check] '
                                         '[patch 0055: q20s_gsbi12_resources = 0x1000 bytes of QUP 0x124A0000 and 4 bytes of GSBI12 0x12480000. '
                                         'Only with q20_sensors=probe and after q20s_bus_up() passed the same check]'),
    ('clk_disable', 'qup_i2c_probe'): _IN_CLK_WHY,
    ('clk_disable', 'qup_i2c_pwr_mgmt'): _IN_CLK_WHY,
    ('clk_enable', 'qup_i2c_probe'): _IN_CLK_WHY,
    ('clk_enable', 'qup_i2c_pwr_mgmt'): _IN_CLK_WHY,
    ('clk_prepare', 'qup_i2c_probe'): _IN_CLK_WHY,
    ('clk_prepare', 'qup_i2c_pwr_mgmt'): _IN_CLK_WHY,
    ('clk_set_rate', 'qup_i2c_probe'): _IN_CLK_WHY,
    ('clk_unprepare', 'qup_i2c_probe'): _IN_CLK_WHY,
    ('clk_unprepare', 'qup_i2c_pwr_mgmt'): _IN_CLK_WHY,
    ('gpio_direction_input', 'qup_i2c_recover_bus_busy'): _IN_GPIO_WHY,
    ('gpio_direction_output', 'qup_i2c_recover_bus_busy'): _IN_GPIO_WHY,
    ('msm_gpiomux_write', 'qup_i2c_recover_bus_busy'): _IN_GPIO_WHY,
    ('gpio_request', 'i2c_qup_pm_resume_runtime'): _IN_GPIO_WHY,
    ('__arm_ioremap', 'q20v_init'): ('(patch 0054): only with q20_vib=on, a PM8922 as PMIC (0x0E8 = 0x0A) and bits 2:0 of 0x04A at 0. '
                                     'One page of the PMIC arbiter 0x00500000 (the same place board-q20-tft.c gives msm_ssbi). Only the emergency stop writes through it: '
                                     'the panic notifier and the arm_pm_restart and pm_power_off wrappers (q20v_emergency_stop) see the arbiter idle and then '
                                     'issue just two commands to PA_CMD, 0x00004A00 (write 0x00 to 0x04A) and 0x01004A00 (read 0x04A). Every other path uses msm_ssbi'),
    ('__arm_ioremap', 'q20s_bus_up'): ('(patch 0055): with q20_sensors=probe 4 bytes (GSBI_CTRL) of GSBI12 0x12480000 are read once, after seeing the pins on function 1, '
                                       'MD/NS at the 24 MHz of BB10 and the AHB branch running, and unmapped at once (no write)'),
    ('__arm_ioremap', 'q20_in_bus_up'): ('4 bytes (GSBI_CTRL) of GSBI11 0x12440000 or GSBI2 0x16100000. Read once and unmapped at once, only when q20_touch= or q20_tpad= is on and after seeing the pins on '
                                         'the GSBI function and the AHB branch running (to see that the protocol is I2C). No write'),
    ('__arm_ioremap', 'q20_emmc_init'): ('0x800 bytes of SDCC1 0x12400000 (same range as q20_sdc1_resources). Only with q20_emmc=on or rw, L5 on and the SDC1 bus '
                                         'clock running: q20_emmc_bus_alive() reads MCI_POWER, MCI_CLK, MCI_STATUS and MCI_VERSION as they are right after the handoff and '
                                         'unmaps at once. No write'),
    ('__arm_ioremap', 'q20_sd_init'): ('0x800 bytes of SDCC3 0x12180000 (same range as q20_sdc3_resources). Only when L6 and L7 are on and after seeing the SDC3 bus clock '
                                       'running: q20_sd_bus_alive() reads MCI_POWER, MCI_CLK, MCI_STATUS, MCI_VERSION and MCI_TEST_INPUT as they are right after the handoff '
                                       'and unmaps at once. With q20_sd=debug or rw-debug one more mapping is made for q20_sd_dbg_set_ios() to read. Both are read only. '
                                       '[patch 0051] only with q20_sd_dma=on and both SDC3 clocks running, q20_sd_bam_as_found() maps DML 0x12180800 (0x100) and '
                                       'BAM 0x12182000 (0x2000), reads CONFIG, STATUS, PIPE_ID, CTRL, REVISION, NUM_PIPES, IRQ_EN, TRUST and CTRL and DESC_FIFO_ADDR '
                                       'of pipes 1 and 2, and unmaps at once. No write'),
    ('__arm_ioremap', 'msmsdcc_sps_init'): ('(patch 0051): bam_mem 0x12182000 (0x2000) of SDCC3. Only when the device has that resource = only with q20_sd_dma=on and '
                                            'after the checks of q20_sd_bam_setup() (BAM REVISION 2-0x2f and 3 or more pipes as read at the handoff, msm_sps bound) passed. '
                                            'SDCC4 has no BAM resource and does not get here'),
    ('__arm_ioremap', 'msmsdcc_dml_init'): ('(patch 0051): dml_mem 0x12180800 (0x1800) of SDCC3. Same condition as msmsdcc_sps_init. '
                                            'Writes DML_SW_RESET, CONFIG, the pipe sizes and PIPE_ID (msm_sdcc_dml.c)'),
    ('__arm_ioremap', 'sps_register_bam_device'): ('(patch 0051): maps only when the caller gave no virtual address (sps.c). msmsdcc_sps_init passes '
                                                   'the BAM mapping it made itself, so this path is not taken. Same condition as msmsdcc_sps_init. '
                                                   'The BAM-DMA engine is not in the build (SPS_SUPPORT_BAMDMA=n)'),
}


# Patches 0057, 0058: Bluetooth UART (board-q20-bt.c) and msm_serial_hs_lite. Line numbers refer to
# drivers/tty/serial/msm_serial_hs_lite.c of the tree with every patch up to 0058 applied.
_BT_CLK_WHY = ('(patch 0057): msm_serial_hsl.1 gets only the two clocks of board-q20-bt.c (the clkdev table is bound to this device name alone): '
               'core_clk = q20bt_uart_clk (GSBI6_UART_APPS_MD/NS 0x2A70, 0x2A74, reset 0x2A7C bit 0; the table is the GSBI UART table of clock-8960.c with '
               '0 Hz and 1.8432-64 MHz, the source is q20bt_pll8_clk (only sets the vote), 0 Hz has source 0), iface_clk = q20bt_p_clk (GSBI6_HCLK_CTL 0x2A60 bit 4). '
               'Opening the tty gives 7.3728 MHz (msm_hsl_power line 1100), above 460800 baud 16 x baud (only rates in the table, otherwise it falls back to 115200: '
               'msm_hsl_q20_clock lines 864-874), closing it switches off and sets 0 Hz (set_uart_clk_zero, lines 1107-1110: MD and NS go back to the 0 BB10 left). '
               'Above 32 MHz (2 Mbaud) VDD_DIG NOMINAL is needed, but there is no RPM client, so it runs at the level BB10 left (same condition as SDC4 at 48 MHz). '
               'loopback_enable is called from debugfs (root) only (line 251). The device is registered only with q20_bt=on and GSBI6_CTRL empty or UART')
_BT_PIN_WHY = ('(patch 0057): only with q20_bt=on and after q20bt_check_gsbi() passed (q20bt_pins_up is inlined into q20bt_init). '
               'msm_gpiomux_install puts TLMM 26-29 on func 2, no pull, 2 mA (the GSBI6 UART setting BB10 uses) and 38 (BT_WAKE) and 80 (BT_EN) on '
               'GPIO output with pull-down. msm_gpiomux_get (26-29) only counts that setting as active. gpio_request and gpio_direction_output put '
               '80 Low (chip reset) and 38 High (Low with wake=low). The two pins go to the Bluetooth core of the BCM4334 only, as under BB10. '
               'WL_REG_ON (79) and host wake (42) of Wi-Fi and HOST_WAKE (15) are left alone')
DRIVER_CALL_OK.update({
    ('__arm_ioremap', 'q20bt_init'): ('(patches 0057, 0058): only with q20_bt=on. q20bt_check_gsbi() (inlined) reads 4 bytes (GSBI_CTRL) of GSBI6 0x16500000 once, '
                                      'after switching HCLK_CTL bit 4 on briefly and seeing halt bit 19 clear (no write). '
                                      'If the protocol is not 0 (none), 4 (UART) or 6 (I2C+UART) it unmaps and registers no UART. If it passes, the mapping stays (0058) and '
                                      'q20bt_proc_uart reads it again only while the tty is open (port mutex, pm_state 0, halt bit 19 clear)'),
    ('gpio_request', 'q20bt_init'): _BT_PIN_WHY,
    ('gpio_direction_output', 'q20bt_init'): _BT_PIN_WHY,
    ('msm_gpiomux_install', 'q20bt_init'): _BT_PIN_WHY,
    ('msm_gpiomux_get', 'q20bt_init'): _BT_PIN_WHY,
    ('__gpio_set_value', 'q20bt_set_block'): ('(patch 0057): only through set_block of rfkill bcm4334 (user space writing /dev/rfkill or the rfkill state. '
                                             'Under Android only the bluetooth group may write). Unblock raises BT_WAKE (38) and, after seeing that BT_EN (80) was Low for '
                                             '50 ms or more, sets it High. Block sets BT_EN Low. The rfkill is registered blocked and persistent, and only with q20_bt=on'),
    ('__arm_ioremap', 'msm_hsl_request_port'): ('(patch 0057): the one device registered is msm_serial_hsl.1 of board-q20-bt.c (q20_bt=on). '
                                                'uartdm_resource = one page (0x1000) of GSBI6 UARTDM 0x16540000, gsbi_resource = 4 bytes of GSBI6 0x16500000 '
                                                '(q20bt_uart_resources). GSBI_CTRL is written only by msm_hsl_q20_gsbi (lines 715-735), in config_port (line 1067, with pclk on) and '
                                                'in startup (line 757, after uart_open switched the clocks on with msm_hsl_power(0)): this port is '
                                                'gsbi_4wire_uart and gets protocol 4 (0x40), other ports get 0x60 as in the driver (0058). '
                                                'The board registers it only when GSBI_CTRL is 0, 4 or 6'),
    ('gpio_request', 'msm_hsl_startup'): ('(patch 0057): only with pdata->config_gpio (line 768). q20bt_uart_pdata of board-q20-bt.c has '
                                          'config_gpio = 0, so this is not reached. The board sets the pins up through gpiomux'),
})
for _fn in ('clk_en', 'msm_hsl_config_port', 'msm_serial_hsl_probe'):
    for _c in ('clk_enable', 'clk_disable', 'clk_prepare', 'clk_unprepare'):
        DRIVER_CALL_OK[(_c, _fn)] = _BT_CLK_WHY
for _fn in ('msm_hsl_power', 'msm_hsl_set_termios', 'msm_hsl_loopback_enable_set', 'msm_hsl_loopback_enable_get'):
    DRIVER_CALL_OK[('clk_set_rate', _fn)] = _BT_CLK_WHY

# Second core. cpu_up() is called through sysfs (a function pointer), so what is below it is added as roots.
# In the minimal profile the same names belong to platsmp.c (which calls scm_set_boot_addr) and are not made roots: there
# CPU1 is not in the present map and they are never called.
DRIVER_ROOTS_SMP = r'|q20_smp_.*|boot_secondary|platform_secondary_init|platform_smp_prepare_cpus|smp_init_cpus'
# The write handler of /proc/q20_clk and the GPU steps are called through function pointers (proc file
# operations, step table, delayed work) and are not reached by direct calls from an initcall. They are made roots by name so that item 7 sees the ioremap calls below them.
DRIVER_ROOTS_PERF = r'|q20_clk_.*|q20_cpu_.*|q20_gpu_.*'
# Patch 0050: board-q20-batt.c. The work (delayed work), the proc write and the power_supply and thermal
# callbacks are called through function pointers. They are made roots by name to see the register accesses and sensitive calls below them.
DRIVER_ROOTS_BATT = r'|q20b_.*|q20t_.*|q20g_.*|q20p_.*|q20a_.*|q20c_.*'
# Patches 0054, 0055: board-q20-vib.c and board-q20-sensors.c. timed_output, hrtimer, work, notifiers, the
# arm_pm_restart and pm_power_off wrappers, proc and the clock operations are called through function pointers. Made roots by name.
DRIVER_ROOTS_VIB_SENSORS = r'|q20v_.*|q20s_.*'
# Patch 0142: board-q20-led.c. The LED class callback, the sysfs files, the two works and the reboot notifier are called through
# function pointers. Made roots by name.
DRIVER_ROOTS_LED = r'|q20l_.*'
# Patch 0057: board-q20-bt.c (rfkill set_block, clock operations, proc) and msm_serial_hs_lite (probe, the tty
# operations and runtime PM are called through function pointers). Made roots by name to see the clock, GPIO and ioremap calls and the register accesses below them.
DRIVER_ROOTS_BT = r'|q20bt_.*|msm_hsl_.*|msm_serial_hsl_.*'
_SMP_WHY = ('second core: platsmp-q20.c. With q20_smp=manual platform_smp_prepare_cpus() lowers setup_max_cpus to 1 and the loop ends at once; '
            'only with q20_smp=boot is CPU1 brought up here. With q20_smp=off (the default) or nosmp CPU1 is not in the possible/present maps. '
            'boot_secondary() uses no TrustZone, SAW or ACC and writes only the release word of the park page')
DRIVER_CALL_OVERRIDE = {
    ('cpu_up', 'smp_init'): _SMP_WHY,
    ('msm_spm_set_low_power_mode', 'msm_platform_secondary_init'):
        'second core: the first call on each CPU only marks warm_boot and initialises the completion and returns (hotplug.c 164-168). A second call '
        'happens only when CPU1 is taken down and brought up again, and platsmp-q20.c refuses CPU_DOWN_PREPARE',
}
DRIVER_IOMAP_OK = [
    ('CLK_CTL', r'^q20b_pll8_enable$', '(patch 0050): only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^(q20b_init|q20b_bus_up)$', '(patch 0050), only with q20_batt=on: switches GSBI3 HCLK_CTL bit 4 on briefly and restores the value it '
     'found (in order to read GSBI_CTRL). GSBI3 QUP MD/NS, RESET, CLK_HALT_CFPB_STATEA, BB_PLL_ENA_SC0 and BB_PLL8_STATUS are read. '
     'When q20_thermal is not off, TSENS 0x3620-0x3640 is read only (nothing is written to TSENS)'),
    ('CLK_CTL', r'^q20t_(read|init|work_fn)$', '(patch 0050), only when q20_thermal is not off: TSENS_CNTL, S0-S4_STATUS and INT_STATUS, read only'),
    ('TLMM', r'^(q20b_init|q20b_bus_up)$', '(patch 0050), only with q20_batt=on: GPIO_CFG and GPIO_IN_OUT of TLMM 16 and 17 (gauge SDA, SCL), read only'),
    ('CLK_CTL', r'^q20s_pll8_enable$', '(patch 0055): only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^(q20s_init|q20s_bus_up)$', '(patch 0055), only with q20_sensors=probe: switches GSBI12 HCLK_CTL (0x2B20) bit 4 on briefly and restores the value it '
     'found (in order to read GSBI_CTRL). GSBI12 QUP MD/NS, RESET, CLK_HALT_CFPB_STATEC, BB_PLL_ENA_SC0 and BB_PLL8_STATUS are read'),
    ('TLMM', r'^(q20s_init|q20s_bus_up)$', '(patch 0055), only with q20_sensors=probe: GPIO_CFG and GPIO_IN_OUT of TLMM 44 and 45 (sensor bus SDA, SCL), read only'),
    ('TLMM', r'^(q20s_init|q20s_hall_.*)$', '(patch 0055), only with q20_sensors=probe and without nohall: GPIO_CFG of TLMM 58 (holster PROX_SW_N) '
     'once and GPIO_IN_OUT bit 0 every 200 ms, read only'),
    ('CLK_CTL', r'^q20bt_pll8_enable$', '(patch 0057): only sets BB_PLL_ENA_SC0 bit 8 (the PLL8 vote of apps). BB_PLL8_STATUS is read'),
    ('CLK_CTL', r'^q20bt_init$', '(patch 0057), only with q20_bt=on: q20bt_snapshot() reads GSBI6 HCLK_CTL, UART MD/NS, RESET, CLK_HALT_CFPB_STATEB, '
     'BB_PLL_ENA_SC0 and BB_PLL8_STATUS. q20bt_check_gsbi() clears GSBI6_RESET (0x2A7C) bit 0 if it is set and switches HCLK_CTL (0x2A60) bit 4 on '
     'briefly and restores the value it found (in order to read GSBI_CTRL)'),
    ('CLK_CTL', r'^(q20bt_proc_show|q20bt_proc_uart)$', '(patches 0057, 0058): reading /proc/q20_bt (root 0400). GSBI6 UART MD/NS, HCLK_CTL and CLK_HALT_CFPB_STATEB, read only'),
    ('TLMM', r'^(q20bt_init|q20bt_proc_show|q20bt_proc_uart)$', '(patches 0057, 0058), only with q20_bt=on: GPIO_CFG and GPIO_IN_OUT of TLMM 26-29, 15, 38 and 80, read only '
     '(the pin settings are written through gpiomux and gpiolib, item 7)'),
    ('TLMM', r'^q20bt_set_block$', '(patch 0057): on rfkill unblock, GPIO_IN_OUT bit 0 of TLMM 28 (chip RTS = our CTS) and 15 (HOST_WAKE), read only'),
    ('QGIC_CPU', r'^(platform_secondary_init|q20_smp_drain_gic)$', 'second core: on the GIC CPU interface of CPU1 itself, reads GICC_IAR and writes it back to GICC_EOIR to '
                                               'discard interrupts left from the time under QNX (q20_smp_drain_gic, with interrupts masked). That of CPU0 is not touched (banked registers)'),
    ('QGIC_DIST', r'^(platform_secondary_init|q20_smp_drain_gic)$', 'second core: one write of 0xffff0000 to GICD_ICPENDR0 (clears the banked pending PPI bits of CPU1). SPIs are not touched'),
]

# Test profile only (patches 0065-0067, CONFIG_Q20_AUDIO_PROBE): the codec probe over SLIMbus. The probes of the SLIMbus
# controller and of the wcd9xxx core, the controller's interrupt, its receive thread, runtime PM and bus operations,
# the satellite work, the codec's interrupt thread and debugfs files and the clock operations of board-q20-audio.c are
# called through function pointers; they are made roots by name so that item 7 lists the sensitive calls below them.
AUDIO_ROOTS = (r'|q20_au_.*|msm_slim_.*|msm_sat_.*|slim_sat_.*|msm_xfer_msg|msm_set_laddr|msm_clk_pause_wakeup|msm_config_port'
               r'|msm_get_msg_buf|addr_to_sat|wcd9xxx_.*|codec_debug_.*|slim_.*')
# Line numbers refer to drivers/slimbus/slim-msm-ctrl.c and drivers/mfd/wcd9xxx-core.c of the tree with every patch applied.
_AU_RCLK_WHY = ('msm_slim_ctrl.1 gets one clock, core_clk = q20_au_slim_clk of board-q20-audio.c (the clkdev table is bound to this device name alone). '
                'iface_clk has no lookup, so hclk is NULL (line 2094) and every hclk call returns at once. q20_au_slim_clk has no prepare, disable or '
                'unprepare operation; its enable writes only when the SLIMbus core clock was found off, and only with q20_audio=probe '
                '(see the LPASS_CLK_CTL and CLK_CTL entries of item 8). board-q20-audio.c enables it before it registers the controller, so the count '
                'never returns to 0: the clock-pause path (line 925) and system suspend do not switch it off. The rate is set as 24.576 MHz '
                '(clk_set_rate returns before calling the operation, line 2144)')
_AU_SUPPLY_WHY = ('the board gives the codec no regulator names (q20_au_tabla1x_pdata, q20_au_tabla2x_pdata), so num_of_supplies is 0 (line 541) '
                  'and every loop over the supplies runs zero times (lines 557, 577, 587, 605, 607). The rails stay as BB10 left them')
_AU_RESET_WHY = ('reset_gpio is 0 in the board data (line 1142), so wcd9xxx_reset() does nothing (line 290). The I2C path (line 781) has no device: '
                 'no "tabla top level" I2C device is registered. The codec reset is done by q20_au_codec_reset() over SSBI (PM GPIO 34, bank 1 only)')
AUDIO_CALL_OK = {
    ('__arm_ioremap', 'msm_slim_probe'): ('8 KiB of the SLIMbus manager 0x28080000 (slimbus_physical of q20_au_slim_resources, line 2038). The BAM '
                                          'ioremap (line 2044) and the slew register ioremap of the inlined msm_slim_prg_slew (line 1964) are not '
                                          'reached: the board gives neither resource'),
    ('__arm_ioremap', 'q20_au_log_manager'): ('4 KiB of the SLIMbus manager 0x28080000, read only (configuration, status and interrupt status words), '
                                              'only while LCC_SLIMBUS_STATUS bit 0 shows the core clock running, unmapped at once'),
    ('__arm_ioremap', 'q20_au_log_rx'): ('(patch 0082) 4 KiB of the SLIMbus manager 0x28080000, read only: MGR_INT_STAT and, when it shows a received '
                                         'message waiting, the ten MGR_RX_MSG words (reading does not consume it). Only while the core clock runs'),
    ('__arm_ioremap', 'q20_au_slim_write'): ('(patch 0082) 4 KiB of the SLIMbus manager 0x28080000 for one write: FRM_WAKEUP (0x41C) = 1 (the framer out of '
                                             'clock pause, as msm_clk_pause_wakeup), or COMP_CFG (0x000) = 0 with the word rebootbus only; every other '
                                             'register or value is refused. Only with q20_audio=probe or play and while the core clock runs'),
    ('gpio_request', 'wcd9xxx_reset'): _AU_RESET_WHY,
    ('gpio_direction_output', 'wcd9xxx_reset'): _AU_RESET_WHY,
    ('regulator_set_voltage', 'wcd9xxx_enable_supplies'): _AU_SUPPLY_WHY,
    ('regulator_set_voltage', 'wcd9xxx_disable_supplies'): _AU_SUPPLY_WHY,
    ('regulator_disable', 'regulator_bulk_enable'): _AU_SUPPLY_WHY + ' (regulator_bulk_enable is called with 0 consumers)',
    ('regulator_disable', 'regulator_bulk_disable'): _AU_SUPPLY_WHY + ' (regulator_bulk_disable is called with 0 consumers)',
    ('regulator_enable', 'regulator_bulk_disable'): _AU_SUPPLY_WHY + ' (regulator_bulk_disable is called with 0 consumers)',
    ('clk_prepare', 'q20_au_init'): 'q20_au_slim_clk only (clk_prepare_enable): see ' + _AU_RCLK_WHY,
    ('clk_enable', 'q20_au_init'): 'q20_au_slim_clk only (clk_prepare_enable): see ' + _AU_RCLK_WHY,
    ('clk_unprepare', 'q20_au_init'): 'q20_au_slim_clk only, when its enable failed (clk_prepare_enable). It has no unprepare operation',
}
for _fn in ('msm_slim_probe', 'msm_slim_suspend', 'msm_slim_resume', 'msm_xfer_msg', 'msm_clk_pause_wakeup'):
    for _c in ('clk_enable', 'clk_disable', 'clk_prepare', 'clk_unprepare', 'clk_set_rate'):
        AUDIO_CALL_OK[(_c, _fn)] = _AU_RCLK_WHY
# Patches 0073-0077 (CONFIG_Q20_AUDIO_PLAY). Line numbers refer to sound/soc/msm/msm-dai-q6.c of the tree with every patch applied.
_AU_MCLK_WHY = ('q20-classic.c gets one clock, osr_clk of msm-dai-q6.16384 = q20_au_osr_clk of board-q20-audio.c (clkdev table bound to that '
                'device name alone, registered only with q20_audio=play). Its enable switches only the codec speaker OSR branch (LCC NS 0x6C bit 21) '
                'and only when BB10 left the clock set up for 12.288 MHz; its disable clears that bit; set_rate accepts 12.288 MHz only; '
                'prepare and unprepare are not implemented (item 8, LPASS_CLK_CTL)')
_AU_AUXPCM_WHY = ('AUX PCM DAIs only (msm-dai-q6.2 and .3). The board registers msm-dai-q6.16384 alone (SLIMBUS_0_RX), so these DAI '
                  'operations never run; their clock would come from pdata the board does not give')
for _c in ('clk_enable', 'clk_disable', 'clk_prepare', 'clk_unprepare', 'clk_set_rate'):
    AUDIO_CALL_OK[(_c, 'q20_snd_mclk_event')] = _AU_MCLK_WHY
    for _fn in ('msm_dai_q6_auxpcm_prepare', 'msm_dai_q6_sec_auxpcm_prepare', 'msm_dai_q6_auxpcm_shutdown', 'msm_dai_q6_sec_auxpcm_shutdown'):
        AUDIO_CALL_OK[(_c, _fn)] = _AU_AUXPCM_WHY
AUDIO_CALL_OK[('smem_get_entry', 'q20_apr_attach')] = (
    'test (patch 0074), q20_audio=dsp or play: reads the SMEM table of contents for items 13 (channel table), 14 + cid and 338 + cid of '
    'apr_audio_svc. smd.c is never set up on this board, so spinlocks_initialized is 0 and no remote spinlock is taken (smd.c smem_get_entry)')
# Patches 0073-0077 (CONFIG_Q20_AUDIO_PLAY): the APR transport (interrupt, callbacks), the APR core and q6 clients, the
# ASoC platform, DAI and routing drivers, the codec driver and the card, the amplifier switch: called through pointers.
AUDIO_PLAY_ROOTS = (r'|q20_apr_.*|q20_snd_.*|apr_.*|core_.*|q6asm_.*|q6adm_.*|adm_.*|afe_.*|q6afe_.*|msm_pcm_.*|msm_routing_.*'
                    r'|msm_dai_q6_.*|msm_dai_fe_.*|msm_compr_.*|msm_lowlatency_.*|msm_multi_ch_.*|msm_afe_.*|msm_lpa_.*|tabla_.*|voc_.*'
                    r'|acdb_.*|rtac_.*|q6audio_.*|audio_.*|aac_in_.*|amrnb_in_.*|amrwb_in_.*|evrc_in_.*|qcelp_in_.*')
AUDIO_IOMAP_OK = [
    ('LPASS_CLK_CTL', r'^q20_au_(log_clocks|log_manager|pll4_khz|pll4_lmn_khz|slim_want|slim_clk_runs|init)$',
     'test (patch 0066), only with q20_audio=state or probe, read only: PLL4 MODE, L, M, N and STATUS, the SLIMbus core clock NS, MD and '
     'STATUS, the codec speaker and microphone clocks NS, MD and STATUS, AHBEX'),
    ('LPASS_CLK_CTL', r'^q20_au_slim_clk_enable$',
     'test (patches 0066, 0076): reads PLL4 L/M/N/STATUS and the SLIMbus clock NS, MD, STATUS. Writes only LCC_SLIMBUS_NS (0xCC) and LCC_SLIMBUS_MD (0xD0), '
     'only with q20_audio=probe or play and only when the clock was found off: the branch bit alone when BB10 left it set up for 24.576 MHz with '
     'the root on, else the set_rate_mnd and __rcg_clk_enable_reg order of clock-local.c, for 24.576 MHz'),
    ('CLK_CTL', r'^q20_au_log_clocks$', 'test (patch 0066), read only: BB_PLL_ENA_SC0 and SLIMBUS_XO_SRC_CLK_CTL'),
    ('CLK_CTL', r'^q20_au_slim_clk_enable$',
     'test (patch 0066): BB_PLL_ENA_SC0 bit 4 (the applications vote for PLL4), set only when PLL4 was found not running and its L/M/N give its '
     'plan, cleared again if PLL4 does not start. Nothing else of the global clock controller is written'),
    ('TLMM', r'^q20_au_(log_pins|init)$', 'test (patch 0066), read only: GPIO_CFG and GPIO_IN_OUT of TLMM 59-62 and the SLIMbus pad slew register (0x207C)'),
    ('LPASS_CLK_CTL', r'^q20_au_(log_rx|slim_write)$', 'test (patch 0082), read only: LCC_SLIMBUS_STATUS (is the core clock running before the manager is touched)'),
    # Patches 0073-0077
    ('CLK_CTL', r'^q20_au_pll4_on$',
     'test (patch 0076): BB_PLL_ENA_SC0 bit 4 (the applications vote for PLL4), set only when PLL4 was found not running and its L/M/N give its '
     'plan, cleared again if PLL4 does not start (the code of patch 0066, moved); with the q20_audio word pll4vote (patch 0087) also set when '
     'PLL4 was found running on another processor\'s vote, and then read back. Never cleared after PLL4 ran. Nothing else of the global clock '
     'controller is written'),
    # Patch 0086
    ('LPASS_CLK_CTL', r'^q20_au_clk_read$',
     'test (patch 0086), q20_audio word slimlog only (called through msm_slim_q20_clk_state by slim-msm-ctrl.c), read only: PLL4 MODE and '
     'STATUS, the SLIMbus core clock NS and STATUS'),
    ('CLK_CTL', r'^q20_au_clk_read$', 'test (patch 0086), q20_audio word slimlog only, read only: BB_PLL_ENA_SC0 (the applications vote for PLL4)'),
    ('LPASS_CLK_CTL', r'^q20_au_pll4_on$', 'test (patch 0076), read only: PLL4 L, M, N and STATUS'),
    ('LPASS_CLK_CTL', r'^q20_au_osr_enable$',
     'test (patch 0076), q20_audio=play: reads the codec speaker clock NS, MD, STATUS and PLL4 L; writes only LCC_CODEC_I2S_SPKR_NS bit 21 (the OSR '
     'branch), only when NS and MD are set up for 12.288 MHz with the root on as BB10 leaves them; cleared again if the clock does not run'),
    ('LPASS_CLK_CTL', r'^q20_au_osr_disable$', 'test (patch 0076): clears LCC_CODEC_I2S_SPKR_NS bit 21 (the OSR branch) after a stream'),
    ('APCS_GCC', r'^q20_apr_kick$', 'test (patch 0074): writes bit 15 of the APCS IPC register (+0x8), the applications-to-LPASS SMD interrupt of '
                                    'devices-8960.c. No other bit; bits 3 and 4 (modem) are never written'),
    ('TLMM', r'^(q20_au_amp_check|q20_au_amp_init|q20_au_amp_store)$',
     'test (patch 0076), q20_audio=play with q20_audio_amp=tlmm:<n> only, read only: GPIO_CFG and GPIO_IN_OUT of that pin'),
    ('TLMM', r'^q20_au_amp_drive$',
     'test (patch 0076), q20_audio=play with q20_audio_amp=tlmm:<n> only, after the pin was seen to be a GPIO output: GPIO_IN_OUT bit 1 (the output '
     'value) of that pin. GPIO_CFG is never written'),
]


# Test profile only (patch 0092, CONFIG_Q20_IDLE): the proc file, the IPI round timer, the IPI handler and the GPIO sampler of
# board-q20-idle.c are called through function pointers; they are made roots by name so that items 7 and 8 see what they reach.
IDLE_ROOTS = r'|q20_idle_.*'
IDLE_IOMAP_OK = [
    ('SAW0', r'^q20_idle_saw_base$', 'test (patch 0092), only with q20_idle=survey or wfi: returns the static mapping of the SAW2 of CPU0 (0x02089000). '
                                     'q20_idle_read_saw() loads ID to PMIC_DATA_1 (+0x04-+0x2C, SPM_CTL at +0x20) and the 32 words of sequence memory '
                                     '(+0x80-+0xFC). No store: the SPM is left as BB10 left it'),
    ('SAW1', r'^q20_idle_saw_base$', 'test (patch 0092): the same for the SAW2 of CPU1 (0x02099000), read only'),
    ('SAW_L2', r'^q20_idle_saw_base$', 'test (patch 0092): the same for the SAW2 of the L2 (0x02012000), read only. Linux reads this block for the '
                                       'first time on this board here, at early_initcall with q20_idle=survey or wfi (an abort is a panic at boot and a '
                                       'watchdog restart into BB10)'),
    ('TLMM', r'^q20_idle_.*$', 'test (patch 0092), only with q20_idle=survey or wfi, read only: GPIO_CFG, GPIO_IN_OUT, GPIO_INTR_CFG, GPIO_INTR_STATUS '
                               'and GPIO_INTR_CFG_SU of GPIO 104 (or the GPIO given to "echo gpio n", GPIO_IN_OUT and GPIO_INTR_STATUS only) and the ten '
                               'DIR_CONN_INTR_CFG_SU slots (+0x700-+0x724)'),
]
# The reasons of item 7 that say the idle path is never taken: in the test profile it is taken after q20_idle=wfi or echo wfi.
_IDLE_PC_WHY = (' [test (patch 0092): with q20_idle=wfi the idle path runs. board-q20-idle.c marks retention and both power collapse modes '
                'unsupported (idle_supported = suspend_supported = 0) for every CPU at early_initcall, so msm_pm_idle_prepare() never allows them]')


def apply_idle_notes():
    """Test profile: roots and I/O map entries of board-q20-idle.c."""
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + IDLE_ROOTS + ')$')
    IOMAP_OK_ANDROID.extend(IDLE_IOMAP_OK)
    for key in (('msm_pm_power_collapse', 'msm_pm_idle_enter'), ('msm_pm_spm_power_collapse', 'msm_pm_idle_enter'),
                ('msm_pm_retention', 'msm_pm_idle_enter')):
        if key not in CALL_OK:
            raise SystemExit('IDLE: no such entry %r' % (key,))
        CALL_OK[key] += _IDLE_PC_WHY


# Patches 0096-0099, 0106 (test profile): board-q20-gsbi8.c and board-q20-torch.c. The LED class callbacks, the work items, the
# hrtimer, the notifiers, proc and the clock operations are called through function pointers; made roots by name.
TORCH_ROOTS = r'|q20_torch_.*|q20_gsbi8_.*'
TORCH_IOMAP_OK = [
    ('CLK_CTL', r'^q20_gsbi8_i2c_up$', 'test (patch 0096), only with q20_torch=on and LVS4 on: reads GSBI8 HCLK_CTL (0x2AA0), QUP MD/NS (0x2AA8, 0x2AAC), '
     'RESET (0x2ABC), CLK_HALT_CFPB_STATEB, BB_PLL_ENA_SC0 and BB_PLL8_STATUS; switches HCLK_CTL bit 4 on briefly and restores the value it found '
     '(in order to read GSBI8_CTRL)'),
    ('CLK_CTL', r'^q20_gsbi8_pll8_enable$', 'test (patch 0096): reads BB_PLL8_STATUS (and BB_PLL_ENA_SC0 for its log line). No write: unlike the other '
     'buses this parent clock does not set the PLL8 vote, it refuses to start when PLL8 does not run'),
    ('TLMM', r'^q20_gsbi8_i2c_up$', 'test (patch 0096), only with q20_torch=on and LVS4 on: GPIO_CFG and GPIO_IN_OUT of TLMM 36 and 37 (GSBI8 SDA, SCL), '
     'read only. TLMM 3 (FLASHEN) and 91 are not accessed'),
]
TORCH_CALL_OK = {
    ('__arm_ioremap', 'q20_gsbi8_i2c_up'): ('test (patch 0096): with q20_torch=on and LVS4 on, 4 bytes (GSBI8_CTRL) of GSBI8 0x1A000000 are read once, after seeing '
                                            'the pins on function 1, the QUP MD/NS at the 24 MHz values, PLL8 running and the AHB branch running, and unmapped '
                                            'at once. Nothing writes GSBI8_CTRL: i2c-qup runs in shared mode'),
}
_TORCH_CLK_NOTE = (' [test, patch 0096: qup_i2c.8 (torch) gets q20_gsbi8_qup_clk (GSBI8 QUP MD/NS 0x2AA8, 0x2AAC, RESET 0x2ABC) and q20_gsbi8_p_clk '
                   '(HCLK_CTL 0x2AA0 bit 4) of board-q20-gsbi8.c. The same single-row 24 MHz table; its parent q20_gsbi8_pll8_clk writes nothing (it only '
                   'checks that PLL8 runs). Registered only with q20_torch=on, LVS4 on and after q20_gsbi8_i2c_up() saw MD/NS hold the 24 MHz values]')
_TORCH_GPIO_NOTE = (' [test, patch 0096: qup_i2c.8 gets no IORESOURCE_IO either, and its msm_i2c_config_gpio is q20_gsbi8_config_gpio (does nothing)]')
# What q20_torch_wr() may write: (register, value). BB10's libmax77387.so values (flashLed_open, enable, disable) without 0x04/0x05,
# 0x0E = 0x80 included (torch timer disabled, MAX77387 datasheet 19-6282 Rev 0, Table 16; patch 0106 went back to it from 0x7C).
TORCH_WRITES = [(0x08, 0xC0), (0x08, 0xF8), (0x06, 0x00), (0x06, 0xB2), (0x07, 0x00), (0x0A, 0x00), (0x0B, 0x00), (0x0C, 0x00),
                (0x10, 0x5F), (0x11, 0x01), (0x09, 0xC6), (0x0D, 0xCF), (0x0E, 0x80)]
# BB10's flashLed_open order without 0x04/0x05.
TORCH_SETUP = [(0x08, 0xC0), (0x06, 0x00), (0x07, 0x00), (0x0A, 0x00), (0x0B, 0x00), (0x0C, 0x00), (0x10, 0x5F), (0x11, 0x01),
               (0x09, 0xC6), (0x0D, 0xCF), (0x0E, 0x80)]


def apply_torch_notes():
    """Test profile: roots, reviewed calls and I/O map entries of board-q20-gsbi8.c and board-q20-torch.c."""
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + TORCH_ROOTS + ')$')
    IOMAP_OK_ANDROID.extend(TORCH_IOMAP_OK)
    for key, why in TORCH_CALL_OK.items():
        if key in CALL_OK_ANDROID:
            raise SystemExit('TORCH_CALL_OK: entry exists already %r' % (key,))
        CALL_OK_ANDROID[key] = why
    for key, why in list(CALL_OK_ANDROID.items()):
        if why is _IN_CLK_WHY:
            CALL_OK_ANDROID[key] = why + _TORCH_CLK_NOTE
        elif why is _IN_GPIO_WHY:
            CALL_OK_ANDROID[key] = why + _TORCH_GPIO_NOTE
        elif key[1] == 'rcg_clk_set_rate':
            CALL_OK_ANDROID[key] = why + (' [test, patch 0096: q20_gsbi8_qup_clk of board-q20-gsbi8.c is an rcg too. Its table has 24 MHz alone and the '
                                          'only source is q20_gsbi8_pll8_clk, so there is no source to change]')
    key = ('__arm_ioremap', 'qup_i2c_probe')
    if key not in CALL_OK_ANDROID:
        raise SystemExit('TORCH: no such entry %r' % (key,))
    CALL_OK_ANDROID[key] += (' [test, patch 0096: q20_gsbi8_resources = 0x1000 bytes of QUP 0x1A080000 and no GSBI resource (use_gsbi_shared_mode: '
                             'GSBI8_CTRL is neither mapped nor written by i2c-qup). Only with q20_torch=on and after q20_gsbi8_i2c_up() passed its check]')


def check_torch(elf):
    """Test profile: the MAX77387 side of board-q20-torch.c, from the tables in vmlinux."""
    section('8b. Torch: what board-q20-torch.c may write to the MAX77387 at 0x4A (vmlinux, test profile)')

    def pairs(name):
        if name not in elf.by_name:
            return None
        a, sz, _nm, _t = elf.by_name[name][0]
        sec = elf.section_of(a)
        if sec is None or sec['type'] == 8 or sz % 2:
            return None
        b = elf.data[a - sec['addr'] + sec['off']:a - sec['addr'] + sec['off'] + sz]
        return [(b[i], b[i + 1]) for i in range(0, sz, 2)]

    def fmt(ps):
        return ', '.join('%02x=%02x' % p for p in ps)

    w = pairs('q20_torch_allowed')
    bad = [p for p in (w or []) if p[0] in (0x04, 0x05) or (p[0] == 0x08 and p[1] & 0x07)]
    row('OK' if w is not None and sorted(w) == sorted(TORCH_WRITES) and not bad else 'FAIL', 'q20_torch_allowed (the writes q20_torch_wr lets through)',
        ('%s: BB10\'s values (0x0E = 0x80: no chip timer)' % fmt(w)) if w is not None and sorted(w) == sorted(TORCH_WRITES) and not bad
        else 'not found' if w is None else '%s, reviewed: %s%s' % (fmt(w), fmt(TORCH_WRITES),
                                                                  ('; FORBIDDEN: ' + fmt(bad)) if bad else ''))
    seq = pairs('q20_torch_setup_seq')
    row('OK' if seq == TORCH_SETUP else 'FAIL', 'q20_torch_setup_seq (set-up before the first switch-on)',
        ('%s: BB10\'s flashLed_open order without 0x04/0x05' % fmt(seq)) if seq == TORCH_SETUP
        else 'not found' if seq is None else '%s, reviewed: %s' % (fmt(seq), fmt(TORCH_SETUP)))


# Patch 0100 (test profile): board-q20-camera.c. The proc file, the notifiers, the backstop hrtimer and the clock operations are
# called through function pointers; made roots by name.
CAM_ROOTS = r'|q20_cam_.*|q20_cap_.*'
_CAM_STEP = r'^(q20_cam_run|q20_cam_act|q20_cam_mclk_switch|q20_cam_probe)$'    # the step code, wherever gcc inlines it
CAM_IOMAP_OK = [
    ('CLK_CTL', r'^q20_cam_bus_up$', 'test (patch 0100), only with q20_cam=on: reads GSBI4 HCLK_CTL (0x2A20), QUP MD/NS (0x2A28, 0x2A2C), RESET (0x2A3C), '
     'CLK_HALT_CFPB_STATEB, BB_PLL_ENA_SC0 and BB_PLL8_STATUS; switches HCLK_CTL bit 4 on briefly and restores the value it found (in order to read '
     'GSBI4_CTRL)'),
    ('CLK_CTL', r'^q20_cam_pll8_enable$', 'test (patch 0100): reads BB_PLL8_STATUS (and BB_PLL_ENA_SC0 for its log line). No write: the parent clock of '
     'GSBI4 refuses to start when PLL8 does not run'),
    ('CLK_CTL', r'^q20_cam_snapshot$', 'test (patch 0100), only with q20_cam=on: BB_PLL8_STATUS (the MCLK source), read only'),
    ('TLMM', r'^q20_cam_bus_up$', 'test (patch 0100), only with q20_cam=on: GPIO_CFG and GPIO_IN_OUT of TLMM 20 and 21 (GSBI4 SDA, SCL), read only'),
    ('TLMM', r'^q20_cam_snapshot$', 'test (patch 0100), only with q20_cam=on: GPIO_CFG and GPIO_IN_OUT of TLMM 22, 25, 1, 4, 5 (q20_cam_pins, item 8c) '
     'and of 20, 21, read only'),
    ('TLMM', _CAM_STEP, 'test (patch 0100), only after "echo probe rear|front": GPIO_CFG and GPIO_IN_OUT of the q20_cam_pins, read for the step log. '
     'The writes go through q20_cam_pin_set and q20_cam_pin_cfg'),
    ('TLMM', r'^q20_cam_pin_set$', 'test (patch 0100), only during a probe: GPIO_IN_OUT bit 1 (output value) of TLMM 22, 25 or 1 by index into q20_cam_pins '
     '(other indexes are refused). GPIO_CFG is not written here'),
    ('TLMM', r'^q20_cam_pin_cfg$', 'test (patch 0100), only during a probe: GPIO_CFG of TLMM 25, 1, 4 or 5 by index into q20_cam_pins, only with the '
     'table\'s value (item 8c) or the value read at the start of the probe (every other value is refused). TLMM 22\'s GPIO_CFG is never written'),
    ('TLMM', r'^q20_cam_emergency$', 'test (patch 0100): from the backstop hrtimer (3 s after the first power step) or the panic notifier, only while a '
     'probe has the camera powered: GPIO_IN_OUT = 0 of TLMM 25 and 1 (when driven) and 22. No GPIO_CFG write'),
    ('MMSS_CLK_CTL', r'^q20_cam_snapshot$', 'test (patch 0100), only with q20_cam=on: CAMCLK0/1 CC, MD, NS (0x140-0x15C) and DBG_BUS_VEC_I (0x1E8), read only'),
    ('MMSS_CLK_CTL', _CAM_STEP, 'test (patch 0100), only after "echo probe rear|front": CAMCLK1_CC (rear) or CAMCLK0_CC (front) bits 5, 2, 0 (M/N, '
     'root, branch) set in that order, only after MD and NS were read and found at BB10\'s 16 MHz (0x1F9, 0xFA00C002); cleared in the reverse order at '
     'the power-down. MD, NS and DBG_BUS_VEC_I are read only'),
    ('MMSS_CLK_CTL', r'^q20_cam_emergency$', 'test (patch 0100): backstop timer or panic during a probe: clears bits 5, 2, 0 of a running CAMCLK0/1_CC'),
    ('RPM', r'^q20_cam_snapshot$', 'test (patch 0100), only with q20_cam=on: the RPM version, the request and acknowledge words of L12_0/1 and L16_0/1 '
     '(0x00108600 / 0x00108A00 + 4 x 155, 156, 163, 164) and ACK_CTX_0, read only. Patch 0111: also status word 27 (multimedia fabric '
     'ports halted) and the request and acknowledge words 88/89 (their halt value and mask), read only'),
    ('RPM', r'^(q20_cam_proc_show|q20_cam_vfe_port_unhalt|q20_cam_port_restore|q20_cam_panic_event)$', 'test (patch 0111), capture only: status '
     'word 27 (0x0010806C, multimedia fabric ports halted; VFE = bit 7) and request words 88/89 read for the decision and the log; '
     'q20_cam_panic_event reads ACK_CTX_0 before the polled halt request. The writes are q20_cam_rpm_send\'s'),
    ('RPM', r'^q20_cam_rpm_send$', 'test (patch 0100), only after "echo probe rear|front" and only when everything was found as BB10 leaves it closed: '
     'the two request words of one entry of q20_cam_rails (L16 163/164 or L12 155/156, BB10\'s open or closed words, item 8c), REQ_SEL_0..2 (that '
     'regulator\'s selector alone), REQ_CTX_0 = 1 (active set); after the answer ACK_SEL_0..2 and ACK_CTX_0 = 0 as rpm.c. Refused while ACK_CTX_0 is not 0. '
     'No answer in 500 ms, or one that is not this request\'s: no RPM request until the next boot. A new kind of RPM request (regulators): '
     'the maintainer approves the probe line before it is used. Patch 0111, capture only (approved 2026-12-09): ids 88/89 of q20_cam_port_vfe '
     '(selector 26), 0x00000000 0x00000080 to un-halt the VFE port only when status word 27 has bit 7 set while a capture gets no '
     'interrupt, 0x00000080 0x00000080 to halt it again at the power-down or from the panic notifier (polled); a bad answer stops all RPM requests'),
    ('APCS_GCC', r'^q20_cam_rpm_send$', 'test (patch 0100): 4 (bit 2, the RPM interrupt of msm8960_rpm_data) to the APCS IPC register (+0x8) after each '
     'request, as board-q20-clkmeas.c does for the multimedia fabric. No other bit'),
    ('ACC1', r'^(q20_cam_judge|q20_cam_run|q20_cam_act|q20_cam_probe)$', 'not an address: 0xFA00C002 is the CAMCLK NS value BB10 leaves (PLL8 / 4, '
     'M/N 1/6 = 16 MHz), compared with what CAMCLK0/1_NS hold. Nothing at ACC1 is accessed'),
    # Patches 0111-0113 (test profile): board-q20-camera-capture.c, only with q20_cam=v4l2 and only while a camera
    # is set up for capture (STREAMON, or a command to /proc/q20_cam_cap). fe_on is inlined where it is called.
    ('CLK_CTL', r'^(q20_cap_fe_on|q20_cap_proc_write|q20_cap_clocks_report)$', 'test (patch 0112): BB_PLL8_STATUS (0x3158) read before the '
     'camera clocks start (refused when PLL8 is not active), and by "echo clocks" and "echo fe". No write'),
    ('MMSS_CLK_CTL', r'^q20_cap_init$', 'test (patch 0112), only with q20_cam=v4l2: MM_PLL1 (PLL2) MODE, L, M, N, CONFIG (0x31C-0x32C) read '
     'once at boot, the values a pll2 start must find again; TEST_CTL (0x330) and STATUS (0x334) read for the boot line (patch 0122). '
     'No write'),
    ('MMSS_CLK_CTL', r'^q20_cap_panic_event$', 'test (patch 0112): at a panic during a capture, MM_PLL1 MODE (0x31C) bits 3:0 cleared, only when '
     'this file started PLL2 (BB10\'s L/M/N/CONFIG left untouched)'),
    ('MMSS_CLK_CTL', r'^(q20_cap_fe_on|q20_cap_fe_off|q20_cap_proc_write)$', 'test (patch 0112): the camera clocks, after finding them off as BB10 '
     'leaves them closed: AHB_EN b7/b13/b15 (csi_p, vfe_p, smmu_p), MAXI_EN b18 (vfe_axi); CSI0 (0x040-0x048) or CSI1 (0x010, 0x024, 0x028) '
     'CC/MD/NS and the CSIPHY timer (0x160-0x168) at 85.33 MHz from PLL8 (q20_cam=v4l2,pll2: BB10\'s 177.78 MHz); for the front CSI0 as well '
     '(CC/MD/NS, no PHY branch) at the same rate while the pix/rdi muxes point at CSID1, as BB10 runs it with the front viewfinder (both inputs '
     'of a glitch-free mux must run when it switches, clock-8960.c pix_rdi_clk_set_rate); VFE CC/MD/NS (0x104-0x10C) at 153.6/76.8 MHz '
     '(pll2: BB10\'s 228.57/76.8); MISC_CC b25/b26 and b12/b13 (csi_pix and csi_rdi: CSID select and branch) and MISC_CC3 b2/b6/b10 '
     '(csi_rdi1, csi_rdi2, csi_pix1, selects 0), the five ISPIF clocks of msm_ispif.c for 8960 (BB10 with a camera open: MISC_CC3 0x444); '
     'the VFE footswitch GFS_CTL (0x198) with SW_RESET AXI b9, AHB b0, CORE b15 and VFE_CC2 b31 as footswitch-8x60.c; MM_PLL1 MODE (0x31C) '
     'only with pll2 (q20_cap_pll2_on below). Every register is written back to the value found when the stream ends (the muxes switch '
     'back while both CSI clocks still run). "echo clocks" only reads; "echo smmu" switches vfe_axi and smmu_p on to read the VFE SMMU and '
     'back'),
    ('MMSS_CLK_CTL', r'^q20_cap_pll2_(on|start|off|check)(\.(constprop|part|isra)\.\d+)*$', 'test (patch 0112): PLL2 = MM_PLL1, only with '
     'q20_cam=v4l2,pll2 (and "echo pll2", which starts and stops it with nothing switched to it): L/M/N/CONFIG (0x320-0x32C) read and '
     'compared with 29/17/27 and the CONFIG found at boot, MODE (0x31C) found 0 (nothing else uses PLL2; it has no vote register); MODE '
     'b2 (out of reset), 10 us, b1 (bypass off), 60 us, as the 8960 tree\'s sr_pll_clk_enable() (patch 0122; "var pll2legacy 1": b1, 10 us, '
     'b2, 50 us, the earlier order), then STATUS (0x334) b0 or b16 (lock; the phone sets b0) held 50 us within at most 5 ms: seen -> '
     '10 us, b0 (output on); not seen -> MODE back to the value found (the stream runs on PLL8). Stop: MODE bits 3:0 cleared. TEST_CTL '
     '(0x330) only read, for the log. BB10\'s L/M/N/CONFIG never written. Since patch 0145 board-q20-gpu.c is asked first '
     '(q20_gpu_pll2_camera): a PLL2 it keeps running for the GPU\'s clock (q20_gpu_mhz=200 and above) is only read (MODE, STATUS, L/M/N) and used, '
     'neither started nor stopped here'),
    ('MMSS_CLK_CTL', r'^(q20_cap_ready|q20_cap_clocks_report)$', 'test (patch 0112): reads only. q20_cap_ready: before the VFE, its SMMU, a '
     'CSID, a CSIPHY or the ISPIF is touched (start, stop, the VFE interrupt, the panic notifier), the halt vectors B/E/F/I (0x1CC, 0x1D8, '
     '0x1DC, 0x1E8), SW_RESET AXI/AHB/CORE (0x208-0x210), GFS_CTL (0x198) and MISC_CC/MISC_CC3 show that its clocks run and its resets are '
     'released. q20_cap_clocks_report: "echo clocks" and "echo fe" print the camera clock registers'),
    ('RPM', r'^(q20_cap_proc_write|q20_cap_clocks_report)$', 'test (patch 0112): "echo clocks" and "echo fe" read status word 27 and the '
     'request and acknowledge words 88/89 (the multimedia fabric\'s port halt value and mask); no RPM word is written'),

]
CAM_CALL_OK = {
    ('__arm_ioremap', 'q20_cam_bus_up'): ('test (patch 0100): with q20_cam=on, 4 bytes (GSBI4_CTRL) of GSBI4 0x16300000 are read once, after seeing the '
                                          'pins on function 1, the QUP MD/NS at the 24 MHz values, PLL8 running and the AHB branch running, and '
                                          'unmapped at once. Nothing writes GSBI4_CTRL: i2c-qup runs in shared mode'),
    ('__arm_ioremap', 'q20_cap_init'): ('test (patch 0112), only with q20_cam=v4l2: the VFE 0x04500000 (4 KiB), ISPIF 0x04800800, CSID0/1 '
                                        '0x04800000/0x04800400 and CSIPHY0/1 0x04800C00/0x04801000 (1 KiB each), the VFE SMMU 0x07900000 (1 MiB); '
                                        'touched only while their clocks run (q20_cap_fe_on)'),
}
_CAM_CLK_NOTE = (' [test, patch 0100: qup_i2c.4 (camera sensors) gets q20_cam_gsbi4_qup_clk (GSBI4 QUP MD/NS 0x2A28, 0x2A2C, RESET 0x2A3C) and '
                 'q20_cam_gsbi4_p_clk (HCLK_CTL 0x2A20 bit 4) of board-q20-camera.c. The same single-row 24 MHz table; its parent q20_cam_pll8_clk '
                 'writes nothing (it only checks that PLL8 runs). Registered only with q20_cam=on and after q20_cam_bus_up() saw MD/NS hold the 24 MHz values]')
_CAM_GPIO_NOTE = (' [test, patch 0100: qup_i2c.4 gets no IORESOURCE_IO either, and its msm_i2c_config_gpio is q20_cam_config_gpio (does nothing)]')
# What board-q20-camera.c may write, by table (item 8c). Pins: (TLMM pin, GPIO_CFG while in use; 0xFFFF = GPIO_CFG never written).
CAM_PINS = [(22, 0xFFFF), (25, 0x200), (1, 0x200), (4, 0x248), (5, 0x244)]
CAM_PINS_NEVER = (2, 3, 91)      # SPARK_RST_N (headset chip), MAX77387 strobe, MAX77387 second input
# Rails: (selector, id_0, id_1, open word 0, open word 1, closed word 0, closed word 1, PMIC control register). BB10's words
# from the camera finder (request = acknowledge in every sample).
CAM_RAILS = [(53, 163, 164, 0x00AB1B28, 0x0010012C, 0x00800000, 0x00100000, 0x0CC),     # L16 2.825 V
             (49, 155, 156, 0x009312D0, 0x00000000, 0x00800000, 0x00000000, 0x0C4)]     # L12 1.25 V
# I2C reads: (7-bit address, register, pointer bytes, bytes read, wait in us before the read).
# Patch 0111: the VFE port on the multimedia fabric (selector 26, ids 88/89): un-halt words (value, mask) and halt words, PMIC none.
CAM_PORT_VFE = [(26, 88, 89, 0x00000000, 0x00000080, 0x00000080, 0x00000080, 0)]
CAM_READS = [(0x10, 0x0000, 2, 2, 0), (0x10, 0x300A, 2, 1, 350), (0x10, 0x300B, 2, 1, 0), (0x0E, 0x05, 1, 1, 0),
             (0x36, 0x3000, 2, 2, 0)]


# Patches 0116-0117 (test profile): board-q20-modem.c. The device operations, the interrupt handler, the proc file and the
# notifiers are called through pointers; made roots by name.
MODEM_ROOTS = r'|q20_mdm_.*|q20_bd_.*|q20_a2_.*|q20_devmem_ok'
MODEM_IOMAP_OK = [
    ('A2_BAM', r'^q20_a2_map_io$', 'test (patch 0119), q20_modem= other than off, only with the modem\'s SMSM word showing the A2 powered, '
                                   'read only: REVISION, pipe 5 P_CTRL, P_DESC_FIFO_ADDR, P_FIFO_SIZES, P_SW_OFSTS, P_EVNT_REG and pipe 4 '
                                   'P_FIFO_SIZES, P_SW_OFSTS, P_EVNT_REG (static mapping 0xFA880000 of 0x124C2000). No write'),
    ('A2_FIFO', r'^q20_a2_map_io$', 'test (patch 0119): QNX\'s pipe 5 descriptor FIFO (static mapping 0xFA884000), read only: the address '
                                    'and size words of the outstanding descriptors. No buffer content is read; nothing is written'),
    ('SHARED_RAM', r'^q20_bd_smem_text(\..*)?$', 'test (patch 0123), q20_modem=data or dataearly, read only: the SMEM table of contents '
                                                 'entries of items 421 (SSR reason), 6 (DIAG error message) and 408 (error crash log) and at '
                                                 'most 200 bytes of each item, without smem_get_entry() (no SFPB mutex), at late_initcall and '
                                                 '100 ms and 2 s after a stop of the data path. Nothing is written'),
    ('APCS_GCC', r'^q20_mdm_kick$', 'test (patch 0116), q20_modem=cntl or data, after a channel was adopted at an open of /dev/smdcntlN: writes '
                                    'bit 3 of the APCS IPC register (+0x8), the applications-to-modem SMD interrupt of devices-8960.c. No other '
                                    'bit (4 = SMSM, 15 = LPASS are not written here)'),
]
MODEM_CALL_OK = {
    ('smem_get_entry', 'q20_mdm_init'): ('test (patch 0116), q20_modem=cntl or data: reads the SMEM table of contents for items 13 (channel '
                                         'table), 14 + cid and 338 + cid of the ten QMUX control channels and 85 (SMSM states, shown read only). '
                                         'smd.c\'s channels are never set up on this board, but msm_smd_init() (module_init) sets '
                                         'spinlocks_initialized, so these late_initcall reads take and release SFPB hardware mutex 3 '
                                         '(q20_mdm_find, inlined)'),
    ('smem_get_entry', 'q20_mdm_find'): ('test (patch 0116): as for q20_mdm_init, when q20_mdm_find is not inlined'),
    ('smem_get_entry', 'q20_a2_map_io'): ('test (patch 0119), q20_modem= other than off, in q20_map_io after the SMEM mapping: reads the '
                                          'SMEM table of contents for item 85 (SMSM states), read only'),
    ('smem_get_entry', 'q20_bd_prepare'): ('test (patch 0118), q20_modem=data: reads the SMEM table of contents for item 85 (SMSM states); the '
                                         'words are only read (applications and modem A2 power bits). Once at boot: before msm_smd_init() '
                                         'with dataearly (no lock), after it with data (SFPB mutex 3 taken and released); never after a stop'),
    ('__arm_ioremap', 'q20_bd_prepare'): ('test (patch 0118), q20_modem=data (late_initcall) or dataearly (arch_initcall): maps 0x2000 bytes of '
                                        'the A2 BAM at 0x124C2000; nothing is read before q20_bd_attach checked the modem\'s SMSM word (bam_dmux.c A2_PHYS_BASE/A2_PHYS_SIZE). Written only through q20_bd_w, whose '
                                        'register list item 8h checks'),
}
# The A2 BAM registers q20_bd_w accepts (offsets from 0x124C2000; drivers/platform/msm/sps/bam.c legacy layout): pipe 4 and pipe 5
# P_CTRL, P_RST, P_IRQ_CLR, P_IRQ_EN, P_EVNT_REG, P_DESC_FIFO_ADDR, P_FIFO_SIZES, P_EVNT_GEN_TRSHLD; IRQ_SRCS_MSK_EE(0); IRQ_CLR.
MODEM_BAM_WRITES = sorted([0x200, 0x204, 0x214, 0x218, 0x1118, 0x111C, 0x1120, 0x1128,
                           0x280, 0x284, 0x294, 0x298, 0x1158, 0x115C, 0x1160, 0x1168, 0x1804, 0xF98])
# Never: the global CTRL (reset, enable), other pipes, the BAM-wide IRQ_EN, trust and configuration registers.
MODEM_BAM_FORBIDDEN = [0xF80, 0xF88, 0xF9C, 0xFF0, 0xFFC] + [128 * n + o for n in range(4) for o in (0x0, 0x4, 0x18)]
# The QMI requests board-q20-modem.c lets a client send: (service, message). Public QMI message IDs (libqmi's data files).
# Patches 0120 and 0129: exactly what qmi-query and the RIL send (tools/modem-sim/qmi-query.c, devices/classic/android/device/modem/ril).
MODEM_QMI_ALLOWED = sorted(
    [(0x00, m) for m in (0x21, 0x22, 0x23, 0x27)]
    + [(0x01, m) for m in (0x20, 0x21, 0x22, 0x2A, 0x2B, 0x2D, 0x44, 0x49, 0x4D)]
    + [(0x1A, 0x21)]
    + [(0x02, m) for m in (0x20, 0x23, 0x25, 0x2D)]
    + [(0x03, m) for m in (0x20, 0x24, 0x34, 0x4D, 0x4F)]
    + [(0x0B, m) for m in (0x20, 0x21, 0x24, 0x2F)])
# (q20_mdm_allowed_opt, not checked here, adds WMS and VOICE messages behind q20_modem_allow=wms/voice, and NAS 0x33 with
# the mode preference until the next power cycle only behind q20_modem_allow=mode: patches 0124 and 0130. Patch 0132 adds
# UIM 0x34 authenticate behind q20_modem_allow=ims, with the SIM application TLV (USIM or a slot-1 application by AID) and
# the authentication data TLV only, the 3G (0x03) or IMS AKA (0x0B) context and the RAND/AUTN challenge; values checked in
# q20_mdm_qmi_check. Patch 0133: q20_mdm_qmi_check refuses any request with a TLV type twice, for every service and
# message, before these lists are looked at; not visible in the tables this item reads. Patch 0134 adds, behind ims too,
# WDS 0x27 create profile with exactly profile type 3GPP (0x01 = 0) and persistent 0x8F = 0 (a non-persistent profile,
# dropped at the modem's next start), and WDS 0x28 modify profile (0x01 3GPP index; 0x11 PDP type, 0x14 APN, 0x1F P-CSCF
# via PCO, 0x22 IM CN flag only) and 0x29 delete profile (0x01 only), both only for an index the same open file obtained
# from a create answer: q20_mdm_rx_prof, under rx_lock; forgotten at the close.)
# Never allowed, whatever the review says: voice, SMS, CAT, PBM, LOC, SAR, QoS, AT, CSVT services; DMS set operating mode
# (includes reset) and PIN operations; NAS scan/register/attach/selection writes; UIM writes, PIN, power; WDS profile writes
# in the base list. UIM 0x34 authenticate and WDS 0x27, 0x28, 0x29 are in the optional table only, never in the base list.
MODEM_QMI_FORBIDDEN_SVC = (0x04, 0x05, 0x08, 0x09, 0x0A, 0x0C, 0x10, 0x11, 0x1D)
MODEM_QMI_FORBIDDEN = [(0x02, m) for m in (0x27, 0x28, 0x29, 0x2A, 0x2E, 0x3A)] + [(0x03, m) for m in (0x21, 0x22, 0x23, 0x2A, 0x33)] \
    + [(0x0B, m) for m in (0x22, 0x23, 0x25, 0x26, 0x27, 0x28, 0x30, 0x31, 0x34)] + [(0x01, m) for m in (0x27, 0x28, 0x29)] \
    + [(0x00, 0x20), (0x00, 0x26), (0x1A, 0x20), (0x01, 0xA2), (0x01, 0x00), (0x02, 0x00), (0x03, 0x00), (0x0B, 0x00)]


def apply_modem_notes():
    """Test profile: roots, reviewed calls and I/O map entries of board-q20-modem.c."""
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + MODEM_ROOTS + ')$')
    IOMAP_OK_ANDROID.extend(MODEM_IOMAP_OK)
    for key, why in MODEM_CALL_OK.items():
        if key in CALL_OK_ANDROID:
            raise SystemExit('MODEM_CALL_OK: entry exists already %r' % (key,))
        CALL_OK_ANDROID[key] = why


def check_modem_calls(start, edges):
    """Test profile, item 7 part: who writes the modem's SMD FIFO, checks the QMI messages, and what board-q20-modem.c never reaches."""
    if not any(nm.startswith('q20_mdm_') for nm in start.values()):
        return

    def callers_of(name):
        fs = [f for f, nm in start.items() if nm.split('.')[0] == name]
        return sorted(set(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in fs)))

    w = [c for c in callers_of('_memcpy_toio') if c.startswith('q20_mdm_')]
    row('OK' if w == ['q20_mdm_fifo_put'] else 'FAIL', 'FIFO writes of board-q20-modem.c',
        '_memcpy_toio is called by %s (must be q20_mdm_fifo_put alone: our half of a QMUX channel\'s FIFO, between our head and the '
        'modem\'s tail)' % (', '.join(w) or 'nothing'))
    k = callers_of('q20_mdm_kick')
    row('OK' if k and all(c.startswith('q20_mdm_') for c in k) else 'FAIL', 'SMD interrupt to the modem',
        'q20_mdm_kick (APCS IPC bit 3 only) is called by %s (must be board-q20-modem.c alone)' % (', '.join(k) or 'nothing'))
    q = callers_of('q20_mdm_qmi_check')
    t = callers_of('q20_mdm_tx')
    row('OK' if q == ['q20_mdm_write'] and (not t or set(t) <= {'q20_mdm_write', 'q20_mdm_release', 'q20_mdm_release_cids'}) else 'FAIL',
        'QMI allow-list on the write path',
        'q20_mdm_qmi_check is called by %s, q20_mdm_tx by %s (q20_mdm_write checks every packet a client writes before it is queued; '
        'the only other sender is the last close, which releases the file\'s own client IDs with CTL 0x23 (patch 0120); q20_mdm_tx may '
        'be inlined)' % (', '.join(q) or 'nothing', ', '.join(t) or 'nothing (inlined)'))
    # Nothing of board-q20-modem.c may reach PIL, subsystem restart, SMSM writes or smd.c's own channel code.
    bad_re = re.compile(r'^(pil_get|pil_put|subsystem_restart.*|subsys_.*|smsm_change_state|smsm_init|smd_(open|named_open_on_edge|close|'
                        r'write.*|read.*|core_init)|msm_smd_.*|smd_pkt_.*|rmnet_.*|msm_bam_dmux_.*|bam_init|sps_.*)$')
    seen, todo, bad = set(), [f for f, nm in start.items() if nm.startswith('q20_mdm_') or nm.startswith('q20_bd_')], []
    while todo:
        f = todo.pop()
        if f in seen:
            continue
        seen.add(f)
        for t2 in edges.get(f, ()):
            nm = start.get(t2, '')
            if bad_re.match(nm.split('.')[0]):
                bad.append('%s -> %s' % (start[f], nm))
            elif t2 not in seen:
                todo.append(t2)
    dm = callers_of('q20_devmem_ok')
    no_devmem = HARDENED and not dm and 'mmap_mem' not in start.values()
    row('OK' if not any(nm.startswith('q20_mdm_') for nm in start.values()) or no_devmem
        or (dm and set(dm) <= {'read_mem', 'write_mem', 'mmap_mem'} and 'mmap_mem' in dm) else 'FAIL',
        '/dev/mem keeps out of the modem (patch 0120)',
        'no /dev/mem in this kernel (CONFIG_DEVMEM is off: no mmap_mem, q20_devmem_ok has no caller)' if no_devmem else
        'q20_devmem_ok is called by %s (must be read_mem/write_mem through page_is_allowed and mmap_mem through range_is_allowed: '
        'with q20_modem= other than off, shared memory, the APCS IPC page and the A2 BAM are refused)' % (', '.join(dm) or 'nothing'))
    a2 = callers_of('q20_a2_map_io')
    mr = [c for c in callers_of('memblock_reserve') if c.startswith('q20_a2_') or c.startswith('q20_bd_') or c.startswith('q20_mdm_')]
    row('OK' if not any(nm.startswith('q20_bd_') for nm in start.values()) or (a2 == ['q20_map_io'] and mr == ['q20_a2_map_io']) else 'FAIL',
        'reservation of QNX\'s posted downlink buffers (patch 0119)',
        'q20_a2_map_io is called by %s (must be q20_map_io, before bootmem takes over); memblock_reserve by %s of the modem files '
        '(must be q20_a2_map_io alone); it writes no BAM register (q20_bd_w row)' % (', '.join(a2) or 'nothing', ', '.join(mr) or 'nothing'))
    w = callers_of('q20_bd_w')
    row('OK' if not any(nm.startswith('q20_bd_') for nm in start.values()) or (w and all(c.startswith('q20_bd_') for c in w)) else 'FAIL',
        'A2 BAM writes', 'q20_bd_w (the only writer of the A2 BAM, registers of item 8h) is called by %s (must be board-q20-bamdmux.c '
        'alone)' % (', '.join(w) or 'nothing'))
    row('OK' if not bad else 'FAIL', 'board-q20-modem.c reaches no PIL, restart, SMSM write or smd.c channel code',
        'none of pil_get, subsystem_restart, smsm_change_state, smd_open/write/read, smd_pkt_, rmnet_, bam_dmux, sps_ is reachable '
        'from a q20_mdm_ or q20_bd_ function' if not bad else ', '.join(sorted(set(bad))[:6]))


def check_modem(elf):
    """Test profile, item 8g: the QMI requests q20_mdm_write lets through (q20_mdm_allowed in vmlinux)."""
    if 'q20_mdm_allowed' not in elf.by_name:
        return
    section('8g. Modem: the QMI requests a client of /dev/smdcntlN may send (vmlinux, test profile)')
    a, sz, _nm, _t = elf.by_name['q20_mdm_allowed'][0]
    sec = elf.section_of(a)
    got = None
    if sec is not None and sec['type'] != 8 and sz % 4 == 0:
        b = elf.data[a - sec['addr'] + sec['off']:a - sec['addr'] + sec['off'] + sz]
        got = sorted((b[i], struct.unpack_from('<H', b, i + 2)[0]) for i in range(0, sz, 4))
    forb = [p for p in (got or []) if p[0] in MODEM_QMI_FORBIDDEN_SVC or p in MODEM_QMI_FORBIDDEN]
    ok = got == MODEM_QMI_ALLOWED and not forb
    row('OK' if ok else 'FAIL', 'q20_mdm_allowed (service, message)',
        ('%d entries, exactly what qmi-query and the RIL send: CTL 0x21-0x23, 0x27; WDS start/stop network and reads; WDA data format read; '
         'DMS/NAS/UIM reads. No reset, data format write, binding, voice, SMS, operating mode, SIM PIN or profile write' % len(got)) if ok
        else 'not found or not 4-byte entries' if got is None
        else 'differs from the reviewed list: extra %s, missing %s%s' % (
            sorted(set(got) - set(MODEM_QMI_ALLOWED)), sorted(set(MODEM_QMI_ALLOWED) - set(got)),
            ('; FORBIDDEN: %s' % forb) if forb else ''))


def check_modem_bam(elf):
    """Test profile, item 8h: the A2 BAM registers q20_bd_w accepts (q20_bd_wr_ok in vmlinux)."""
    if 'q20_bd_wr_ok' not in elf.by_name:
        return
    section('8h. Modem: the A2 BAM registers board-q20-bamdmux.c may write (vmlinux, test profile)')
    a, sz, _nm, _t = elf.by_name['q20_bd_wr_ok'][0]
    sec = elf.section_of(a)
    got = None
    if sec is not None and sec['type'] != 8 and sz % 2 == 0:
        b = elf.data[a - sec['addr'] + sec['off']:a - sec['addr'] + sec['off'] + sz]
        got = sorted(struct.unpack_from('<H', b, i)[0] for i in range(0, sz, 2))
    forb = [o for o in (got or []) if o in MODEM_BAM_FORBIDDEN]
    ok = got == MODEM_BAM_WRITES and not forb
    row('OK' if ok else 'FAIL', 'q20_bd_wr_ok (A2 BAM offsets)',
        ('%d registers: pipes 4 and 5 (control, reset, interrupt enable and clear, FIFO address and size, threshold, event), '
         'the EE 0 source mask, IRQ_CLR; no global CTRL, no other pipe' % len(got)) if ok
        else 'not found' if got is None
        else 'differs: extra %s, missing %s%s' % (['0x%x' % o for o in sorted(set(got) - set(MODEM_BAM_WRITES))],
                                                 ['0x%x' % o for o in sorted(set(MODEM_BAM_WRITES) - set(got))],
                                                 ('; FORBIDDEN: %s' % ['0x%x' % o for o in forb]) if forb else ''))


# Patch 0125 (q20_audio_voice=on): the DSP voice commands apr_tal_q20.c lets through, as q20_apr_voice_ops[] holds them:
# (APR service, port check, opcode). Port check 1 = CVP create full control, 2 = CVP set device: the AFE ports in the payload
# must be TX 0x4001 and RX 0x4000. MVM 9, CVS 10, CVP 11 (APR_SVC_ADSP_*).
VOICE_APR_ALLOWED = sorted([
    (9, 0, 0x000110FF), (9, 0, 0x0001123E), (9, 0, 0x0001123F), (9, 0, 0x00011190), (9, 0, 0x00011191), (9, 0, 0x00011192),
    (9, 0, 0x00011196), (9, 0, 0x00011243),
    (10, 0, 0x00011140), (10, 0, 0x00011022), (10, 0, 0x00011103),
    (11, 1, 0x000100C3), (11, 2, 0x000100C4), (11, 0, 0x000100C6), (11, 0, 0x000110E1), (11, 0, 0x000110EE),
    (11, 0, 0x000110EF), (11, 0, 0x0001003C)])
# Never (sound/soc/msm/qdsp6/q6voice.h, rtac.c): full control of MVM or CVS (VoIP, 0x110FE, 0x110F7), attach or detach a stream
# (0x1123C/D), map or unmap memory (0x11025/6), CVS and CVP calibration and the volume table (0x11279/A, 0x11275-8), set device
# v2 with an external echo reference (0x112C6), in-call record and music (0x11236-9), dual control (0x11327), network and
# timing (0x1119C, 0x111E0), media type and DTX (0x11186, 0x1101D), VoIP decoder packets (0x11016), RTAC parameters (0x11006/7).
VOICE_APR_FORBIDDEN = {0x000110FE, 0x000110F7, 0x0001123C, 0x0001123D, 0x00011025, 0x00011026, 0x00011279, 0x0001127A,
                       0x00011275, 0x00011276, 0x00011277, 0x00011278, 0x000112C6, 0x00011236, 0x00011237, 0x00011238,
                       0x00011239, 0x00011327, 0x0001119C, 0x000111E0, 0x00011186, 0x0001101D, 0x00011016, 0x00011006,
                       0x00011007}


def check_voice(elf):
    """Test profile, item 8i: the DSP voice commands apr_tal_q20.c lets through with q20_audio_voice=on (q20_apr_voice_ops)."""
    if 'q20_apr_voice_ops' not in elf.by_name:
        return
    section('8i. Voice: the commands of a CS call the APR transport lets through to MVM, CVS and CVP (vmlinux, test profile)')
    a, sz, _nm, _t = elf.by_name['q20_apr_voice_ops'][0]
    sec = elf.section_of(a)
    got = None
    if sec is not None and sec['type'] != 8 and sz % 8 == 0:
        b = elf.data[a - sec['addr'] + sec['off']:a - sec['addr'] + sec['off'] + sz]
        got = sorted((b[i], b[i + 1], struct.unpack_from('<I', b, i + 4)[0]) for i in range(0, sz, 8))
    forb = [e for e in (got or []) if e[2] in VOICE_APR_FORBIDDEN or e[0] not in (9, 10, 11)
            or (e[2] in (0x000100C3, 0x000100C4)) != (e[1] != 0)]
    ok = got == VOICE_APR_ALLOWED and not forb
    row('OK' if ok else 'FAIL', 'q20_apr_voice_ops (service, port check, opcode)',
        ('%d commands: MVM passive control, attach/detach vocproc, start/standby/stop, TTY, wide voice; CVS passive control, mute, '
         'UI property; CVP create full control and set device (both with the AFE ports checked), enable, disable, RX volume index, '
         'mute, destroy. No VoIP, no calibration memory, no stream attach, no modem' % len(got)) if ok
        else 'not found or not 8-byte entries' if got is None
        else 'differs from the reviewed list: extra %s, missing %s%s' % (
            ['(%d, %d, 0x%08x)' % e for e in sorted(set(got) - set(VOICE_APR_ALLOWED))],
            ['(%d, %d, 0x%08x)' % e for e in sorted(set(VOICE_APR_ALLOWED) - set(got))],
            ('; FORBIDDEN: %s' % ['(%d, %d, 0x%08x)' % e for e in forb]) if forb else ''))


def apply_camera_notes():
    """Test profile: roots, reviewed calls and I/O map entries of board-q20-camera.c."""
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + CAM_ROOTS + ')$')
    IOMAP_OK_ANDROID.extend(CAM_IOMAP_OK)
    for key, why in CAM_CALL_OK.items():
        if key in CALL_OK_ANDROID:
            raise SystemExit('CAM_CALL_OK: entry exists already %r' % (key,))
        CALL_OK_ANDROID[key] = why
    for key, why in list(CALL_OK_ANDROID.items()):
        if why.startswith(_IN_CLK_WHY):
            CALL_OK_ANDROID[key] = why + _CAM_CLK_NOTE
        elif why.startswith(_IN_GPIO_WHY):
            CALL_OK_ANDROID[key] = why + _CAM_GPIO_NOTE
        elif key[1] == 'rcg_clk_set_rate':
            CALL_OK_ANDROID[key] = why + (' [test, patch 0100: q20_cam_gsbi4_qup_clk of board-q20-camera.c is an rcg too. Its table has 24 MHz alone '
                                          'and the only source is q20_cam_pll8_clk, so there is no source to change]')
    key = ('__arm_ioremap', 'qup_i2c_probe')
    if key not in CALL_OK_ANDROID:
        raise SystemExit('CAMERA: no such entry %r' % (key,))
    CALL_OK_ANDROID[key] += (' [test, patch 0100: q20_cam_i2c_resources = 0x1000 bytes of QUP 0x16380000 and no GSBI resource (use_gsbi_shared_mode: '
                             'GSBI4_CTRL is neither mapped nor written by i2c-qup). Only with q20_cam=on and after q20_cam_bus_up() passed its check]')


def check_camera(elf, img):
    """Test profile: what board-q20-camera.c may write, from its tables in vmlinux, and who holds the camera pins' TLMM addresses."""
    section('8c. Camera probe: the pins, RPM requests and I2C reads of board-q20-camera.c (vmlinux, test profile)')

    def table(name, fmt):
        if name not in elf.by_name:
            return None
        a, sz, _nm, _t = elf.by_name[name][0]
        sec = elf.section_of(a)
        n = struct.calcsize(fmt)
        if sec is None or sec['type'] == 8 or not sz or sz % n:
            return None
        off = a - sec['addr'] + sec['off']
        return [struct.unpack_from(fmt, elf.data, off + i) for i in range(0, sz, n)]

    pins = table('q20_cam_pins', '<HH')
    bad = [p for p in (pins or []) if p[0] in CAM_PINS_NEVER]
    row('OK' if pins == CAM_PINS and not bad else 'FAIL', 'q20_cam_pins (the TLMM pins it may write)',
        ('TLMM %s; GPIO_CFG while in use %s (TLMM 22: output value only)' % (', '.join(str(p[0]) for p in pins),
                                                                         ', '.join('-' if p[1] == 0xFFFF else '0x%03x' % p[1] for p in pins)))
        if pins == CAM_PINS and not bad else 'not found' if pins is None else
        '%r, reviewed %r%s' % (pins, CAM_PINS, ('; FORBIDDEN: TLMM ' + ', '.join(str(p[0]) for p in bad)) if bad else ''))
    rails = table('q20_cam_rails', '<8I')
    row('OK' if rails == CAM_RAILS else 'FAIL', 'q20_cam_rails (the rail requests)',
        'L16 (selector 53, ids 163/164: 0x00ab1b28 0x0010012c on, 0x00800000 0x00100000 off) and L12 (selector 49, ids 155/156: '
        '0x009312d0 0x00000000 on, 0x00800000 0x00000000 off): BB10\'s words' if rails == CAM_RAILS
        else 'not found' if rails is None else '%s, reviewed %s' % (
            ['(%d, %d, %d, %08x, %08x, %08x, %08x, %03x)' % r for r in rails],
            ['(%d, %d, %d, %08x, %08x, %08x, %08x, %03x)' % r for r in CAM_RAILS]))
    port = table('q20_cam_port_vfe', '<8I')
    if port is not None or 'q20_cam_vfe_port_unhalt' in elf.by_name:
        row('OK' if port == CAM_PORT_VFE else 'FAIL', 'q20_cam_port_vfe (the VFE port request, capture only)',
            'selector 26, ids 88/89 (MMSS_FABRIC_CFG_HALT value/mask): 0x00000000 0x00000080 un-halts bit 7 (MSM_BUS_MASTER_PORT_VFE), '
            '0x00000080 0x00000080 halts it again' if port == CAM_PORT_VFE else 'not found' if port is None
            else '%r, reviewed %r' % (port, CAM_PORT_VFE))
    reads = table('q20_cam_reads', '<5H')
    row('OK' if reads == CAM_READS else 'FAIL', 'q20_cam_reads (the only I2C transfers)',
        'register pointer + read: 0x10 0x0000 (S5K3H7 ID), 0x10 0x300a/0x300b (OV8835 ID), 0x0e 0x05 (DRV201 STATUS), 0x36 0x3000 (A2030 ID)'
        if reads == CAM_READS else 'not found' if reads is None else '%r, reviewed %r' % (reads, CAM_READS))

    # TLMM register addresses (GPIO_CFG, GPIO_IN_OUT, GPIO_INTR_CFG, GPIO_INTR_STATUS at 0x1000 + 0x10 n; GPIO_INTR_CFG_SU at
    # 0x400 + 4 n) held as constants, by holder.
    def tlmm_addrs(n):
        return set(range(0xFA018000 + 0x10 * n, 0xFA018010 + 0x10 * n)) | {0xFA017400 + 4 * n}

    def holders(addrs):
        out = {}
        for tab in (img.words, img.pairs):
            for v in addrs:
                for loc in tab.get(v, ()):
                    out.setdefault(elf.symbol_at(loc)[2], set()).add(v)
        return out

    never = set()
    for n in CAM_PINS_NEVER:
        never |= tlmm_addrs(n)
    h = {k: v for k, v in holders(never).items() if k.startswith('q20_cam_')}
    row('OK' if not h else 'FAIL', 'TLMM 2, 3, 91 in board-q20-camera.c',
        'no q20_cam_ function or table holds a register address of these pins' if not h else
        ', '.join('%s [%s]' % (k, ', '.join('0x%08x' % x for x in sorted(v))) for k, v in sorted(h.items())))
    mine = set()
    for n, _cfg in CAM_PINS:
        mine |= tlmm_addrs(n)
    h = holders(mine)
    other = {k: v for k, v in h.items() if not k.startswith('q20_cam_')}
    row('OK' if not other else 'FAIL', 'TLMM 1, 4, 5, 22, 25 outside board-q20-camera.c',
        ('no other function holds a register address of these pins as a constant (held by: %s; gpiolib and gpiomux requests are item 7)'
         % (', '.join(sorted(h)) or 'none: board-q20-camera.c computes them from q20_cam_pins')) if not other else
        ', '.join('%s [%s]' % (k, ', '.join('0x%08x' % x for x in sorted(v))) for k, v in sorted(other.items())))


# Patch 0112 (test profile): the registers and ranges board-q20-camera-capture.c may write at runtime besides BB10's tables
# (sensor kind 1 S5K3H7, 2 OV8835, 3 A2030, 0 the DRV201 of either rear module; kind 1 8-bit, 2 16-bit, 3 DRV201; 7-bit address).
CAP_RT = [(1, 1, 0x10, 0x0104, 0x00, 0x01), (1, 1, 0x10, 0x0340, 0x01, 0x30), (1, 1, 0x10, 0x0341, 0x00, 0xff),
          (1, 1, 0x10, 0x0202, 0x00, 0x30), (1, 1, 0x10, 0x0203, 0x00, 0xff), (1, 1, 0x10, 0x0204, 0x00, 0x02),
          (1, 1, 0x10, 0x0205, 0x00, 0xff),
          (2, 1, 0x10, 0x3208, 0x00, 0x00), (2, 1, 0x10, 0x3208, 0x10, 0x10), (2, 1, 0x10, 0x3208, 0xa0, 0xa0),
          (2, 1, 0x10, 0x380e, 0x00, 0x7f), (2, 1, 0x10, 0x380f, 0x00, 0xff), (2, 1, 0x10, 0x3500, 0x00, 0x07),
          (2, 1, 0x10, 0x3501, 0x00, 0xff), (2, 1, 0x10, 0x3502, 0x00, 0xf0), (2, 1, 0x10, 0x350b, 0x10, 0xf0),
          (3, 1, 0x36, 0x0104, 0x00, 0x01), (3, 2, 0x36, 0x0202, 1, 8300), (3, 2, 0x36, 0x305e, 0x102e, 0x103f),
          (3, 2, 0x36, 0x305e, 0x10a0, 0x10fe), (3, 2, 0x36, 0x305e, 0x11bf, 0x11f3),
          (0, 3, 0x0e, 0x03, 0x00, 0x02), (0, 3, 0x0e, 0x04, 0x00, 0xff)]


def check_capture(elf, img):
    """Test profile: the runtime write table of board-q20-camera-capture.c and the addresses its functions hold."""
    section('8c2. Camera capture: runtime sensor writes and addresses of board-q20-camera-capture.c (vmlinux, test profile)')
    if 'q20_cap_rt' not in elf.by_name:
        row('FAIL', 'q20_cap_rt', 'not found (CONFIG_Q20_CAMERA_CAPTURE=y expected)')
        return
    a, sz, _nm, _t = elf.by_name['q20_cap_rt'][0]
    sec = elf.section_of(a)
    off = a - sec['addr'] + sec['off']
    rt = [struct.unpack_from('<BBBxHHH', elf.data, off + i) for i in range(0, sz, 10)] if sz and not sz % 10 else None
    row('OK' if rt == CAP_RT else 'FAIL', 'q20_cap_rt (runtime registers and BB10\'s ranges)',
        'S5K3H7 0x0104, 0x0340/1 (frame length), 0x0202/3 (lines), 0x0204/5 (gain 0x20..0x200); OV8835 0x3208 group 0, 0x380e/f, 0x3500-2 '
        '(lines x 16), 0x350b 0x10..0xf0; A2030 0x0104, 0x0202 1..8300, 0x305e in BB10\'s three gain bands; DRV201 0x03/0x04 (0..744)'
        if rt == CAP_RT else 'not found' if rt is None else '%r, reviewed %r' % (rt, CAP_RT))

    def holders(addrs):
        out = {}
        for tab in (img.words, img.pairs):
            for v in addrs:
                for loc in tab.get(v, ()):
                    nm = elf.symbol_at(loc)[2]
                    if nm.startswith('q20_cap_'):
                        out.setdefault(nm, set()).add(v)
        return out
    tlmm = set(range(0xFA017400, 0xFA017400 + 4 * 152)) | set(range(0xFA018000, 0xFA018000 + 0x10 * 152))
    h = holders(tlmm)
    row('OK' if not h else 'FAIL', 'TLMM in board-q20-camera-capture.c',
        'no q20_cap_ function or table holds a TLMM register address (the pins are board-q20-camera.c\'s)' if not h else
        ', '.join('%s [%s]' % (k, ', '.join('0x%08x' % x for x in sorted(v)[:4])) for k, v in sorted(h.items())))


# Patches 0102-0104 (test profile): board-q20-cpufreq.c and board-q20-screenoff.c. The proc files, the IPI function, the reboot notifier
# and the hooks (called from the drivers' work functions) are made roots by name.
POWER_ROOTS = r'|q20_cf_.*|q20_so_.*'
# Stock callers of set_l2_indirect_reg that may be in the image: name -> what it writes.
_ACPU_WHY = ('acpuclock-krait.c, reached only from acpuclk_krait_init() in the probe of acpuclk-8960, whose device '
             'msm8960_device_acpuclk the Q20 board never registers (item 8d checks it is referenced from nowhere)')
L2_WRITERS_OK = {'set_pri_clk_src': _ACPU_WHY, 'set_sec_clk_src': _ACPU_WHY, 'init_clock_sources': _ACPU_WHY,
                 'hfpll_init': _ACPU_WHY, 'set_speed': _ACPU_WHY}
# board-q20-cpufreq.c, what it reads (q20_cf_regs, static I/O map) and the L2 indirect registers it writes (q20_cf_cpmr).
CF_REGS = [(0xFA00B014, 'ACC0 AUX_CLK_SEL 0x02088014'), (0xFA00C014, 'ACC1 AUX_CLK_SEL 0x02098014'),
           (0xFA016200, 'HFPLL0 MODE 0x00903200'), (0xFA016208, 'HFPLL0 L 0x00903208'),
           (0xFA016300, 'HFPLL1 MODE 0x00903300'), (0xFA016308, 'HFPLL1 L 0x00903308'),
           (0xFA016400, 'HFPLL L2 MODE 0x00903400'), (0xFA016408, 'HFPLL L2 L 0x00903408'),
           (0xFA008014, 'SAW2 cpu0 VCTL 0x02089014'), (0xFA009014, 'SAW2 cpu1 VCTL 0x02099014'),
           (0xFA013158, 'BB_PLL8_STATUS 0x00903158'), (0xFA0134C0, 'BB_PLL_ENA_SC0 0x009034C0')]
CF_CPMR = [0x4501, 0x5501]
# The hooks of mach/q20_screenoff.h and the driver functions that must call them.
SO_HOOK_CALLERS = {
    'q20_so_ms': ['q20_kbd_work_fn', 'q20_fb_refresh_fn', 'q20s_hall_fn', 'q20_uw_work_fn', 'q20t_work_fn'],
    'q20_so_s': ['q20b_work_fn'],
    'q20_so_matrix': ['q20_kbd_work_fn'], 'q20_so_sides': ['q20_kbd_work_fn'], 'q20_so_key': ['q20_kbd_work_fn'],
    'q20_so_rotate': ['q20_kbd_poll_sides|q20_kbd_work_fn'], 'q20_so_fb_frame': ['q20_fb_refresh_fn'], 'q20_so_screen': ['q20_bl_work_fn'],
}
SO_FORBIDDEN_CALLS = ('msm_ssbi_write', 'msm_ssbi_read', 'i2c_transfer', 'set_l2_indirect_reg', '__arm_ioremap', 'regulator_enable',
                      'regulator_disable', 'regulator_set_voltage', 'msm_rpm_set_noirq', 'msm_rpmrs_set')
PETS = r'^(q20_wdt_.*|q20_tft_.*|q20_tz_.*)$'


def apply_power_notes():
    """Test profile: roots of board-q20-cpufreq.c and board-q20-screenoff.c (no reviewed call or I/O entry: they need none)."""
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + POWER_ROOTS + ')$')


def check_power_calls(start, edges):
    """Test profile, item 7 part: who writes L2CPMR, what the screen-off code calls, who calls its hooks."""
    def callers_of(name):
        fs = [f for f, nm in start.items() if nm == name]
        return sorted(start[f] for f, ts in edges.items() if any(x in ts for x in fs))

    w = callers_of('set_l2_indirect_reg')
    board = [c for c in w if c.startswith('q20_')]
    other = [c for c in w if not c.startswith('q20_') and c not in L2_WRITERS_OK]
    row('OK' if board == ['q20_cf_cpmr_set'] and not other else 'FAIL', 'L2 indirect writes (set_l2_indirect_reg)',
        'board: %s (must be q20_cf_cpmr_set alone: a core\'s L2CPMR, table of item 8d); stock: %s%s'
        % (', '.join(board) or 'nothing', ', '.join('%s (%s)' % (c, L2_WRITERS_OK[c]) for c in w if c in L2_WRITERS_OK) or 'none',
           ('; NOT REVIEWED: ' + ', '.join(other)) if other else ''))
    bad = []
    for name in SO_FORBIDDEN_CALLS:
        bad += ['%s <- %s' % (name, c) for c in callers_of(name) if c.startswith('q20_so_')]
    row('OK' if not bad else 'FAIL', 'hardware calls of board-q20-screenoff.c',
        'none (no SSBI, I2C, ioremap, L2 accessor, regulator or RPM call: it only changes intervals)' if not bad else ', '.join(bad))
    missing, pets = [], []
    for hook, want in sorted(SO_HOOK_CALLERS.items()):
        got = [c.split('.')[0] for c in callers_of(hook)]
        missing += ['%s <- %s' % (hook, x) for x in want if not any(g in x.split('|') for g in got)]
        pets += ['%s <- %s' % (hook, c) for c in got if re.match(PETS, c)]
    row('OK' if not missing else 'FAIL', 'screen-off hooks in the polling drivers',
        'keypad (q20_kbd_work_fn, q20_kbd_poll_sides), display (q20_fb_refresh_fn), holster (q20s_hall_fn), USB watch (q20_uw_work_fn), '
        'gauge (q20b_work_fn), TSENS (q20t_work_fn), backlight (q20_bl_work_fn) call their hooks' if not missing
        else 'not called: ' + ', '.join(missing))
    row('OK' if not pets else 'FAIL', 'watchdog pets and the screen-off hooks',
        'no AP, PMIC or TrustZone watchdog function calls a q20_so_ hook' if not pets else ', '.join(pets))


LED_FORBIDDEN_CALLS = ('i2c_transfer', 'set_l2_indirect_reg', '__arm_ioremap', 'regulator_enable', 'regulator_disable',
                       'regulator_set_voltage', 'msm_rpm_set', 'msm_rpm_set_noirq', 'gpio_tlmm_config', 'clk_enable', 'clk_set_rate')


def check_handoff_calls(start, edges):
    """Android profile, item 7 part: a GPU that BB10 left at work is dealt with at map_io (patch 0158)."""
    fs = [f for f, nm in start.items() if nm.split('.')[0] == 'q20_gpu_quiet']
    c = sorted(set(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in fs)))
    row('OK' if c == ['q20_map_io'] else 'FAIL', 'q20_gpu_quiet, before the page allocator has given anything out',
        'called by %s (must be q20_map_io alone)' % (', '.join(c) or 'nothing'))


def check_led_calls(start, edges):
    """Android profiles, item 7 part: the PMIC accesses of the notification LED (board-q20-led.c, patch 0142)."""
    def callers_of(name):
        # gcc's .part/.isra/.constprop copies count as the function
        fs = [f for f, nm in start.items() if nm.split('.')[0] == name]
        return sorted(set(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in fs)))

    if not any(nm.split('.')[0] == 'q20l_init' for nm in start.values()):
        row('FAIL', 'PMIC writes of board-q20-led.c', 'q20l_init is not in this image')
        return
    w = [c for c in callers_of('msm_ssbi_write') if c.startswith('q20l_')]
    k = [c for c in callers_of('q20l_wr') if c != 'q20l_wr']
    k_ok = ('q20l_rmw', 'q20l_select', 'q20l_gate', 'q20l_setup_bank', 'q20l_set_value')
    r = [c for c in callers_of('msm_ssbi_read') if c.startswith('q20l_')]
    row('OK' if w == ['q20l_wr'] and k and all(c in k_ok for c in k) and r == ['q20l_rd'] else 'FAIL', 'PMIC writes of board-q20-led.c',
        'msm_ssbi_write is called by %s (must be q20l_wr alone: 0x143 = 3..5, 0x13F up to the value at full of the bank selected, 0x140 = 0x40, '
        'changes of 0x13C bits 3:0, 0x13D bit 6, 0x14D bits 3:2, 0x12D bits 2:0, 0x130/0x144 bits 5:3, refused otherwise); q20l_wr by %s '
        '(the read-change-write, the bank select, the bank set-up and the PWM value); msm_ssbi_read by %s (must be q20l_rd alone)'
        % (', '.join(w) or 'nothing', ', '.join(k) or 'nothing', ', '.join(r) or 'nothing'))
    bad = sorted('%s <- %s' % (name, c) for name in LED_FORBIDDEN_CALLS for c in callers_of(name) if c.startswith('q20l_'))
    row('OK' if not bad else 'FAIL', 'other hardware calls of board-q20-led.c',
        'none (no I2C, ioremap, L2 accessor, regulator, RPM, TLMM or clock call: SSBI through q20l_rd and q20l_wr only)' if not bad
        else ', '.join(bad))


def check_night4_calls(start, edges):
    """Test profile, item 7 part: the PMIC writes of the charge supervisor, who calls the standby parts and the hooks."""
    def callers_of(name):
        # gcc's .part/.isra/.constprop copies count as the function
        fs = [f for f, nm in start.items() if nm.split('.')[0] == name]
        return sorted(set(start[f].split('.')[0] for f, ts in edges.items() if any(x in ts for x in fs)))

    w = [c for c in callers_of('msm_ssbi_write') if re.match(r'^(q20b_|q20k_|q20_charge_)', c)]
    k = callers_of('q20k_wr')
    row('OK' if w == ['q20b_pm_wr', 'q20k_wr'] and k and all(c in ('q20k_start', 'q20k_stop', 'q20k_set_ibat') for c in k) else 'FAIL',
        'PMIC writes of board-q20-batt.c with the charge supervisor',
        'msm_ssbi_write is called by %s (must be q20b_pm_wr and q20k_wr: 0x205 IBAT_MAX codes 4/17, 0x213 0x34/0x37, 0x216 bit 7, '
        'refused otherwise); q20k_wr by %s (must be q20k_start, q20k_stop, q20k_set_ibat)' % (', '.join(w) or 'nothing', ', '.join(k) or 'nothing'))
    hooks = {
        'q20_charge_step': r'^q20b_', 'q20_charge_check': r'^q20b_', 'q20_charge_fast_poll': r'^q20_so_',
        'q20_sb_screen': r'^q20_(so|sb)_', 'q20_fb_sb_panel': r'^q20_sb_', 'q20_clk_sb_mmfab': r'^q20_sb_',
        'q20_clk_sb_mmfab_last': r'^q20_sb_', 'q20_sb_camera': r'^q20_cap_',
    }
    bad = []
    for name, pat in sorted(hooks.items()):
        got = [c for c in callers_of(name) if c != name]
        if not got or any(not re.match(pat, c) for c in got):
            bad.append('%s <- %s' % (name, ', '.join(got) or 'nothing'))
    # reached only through q20_gpu_core_clk_ops (item 8e): clk_prepare()/clk_unprepare() of kgsl's core_clk
    for name in ('q20_sb_gpu_prepare', 'q20_sb_gpu_unprepare'):
        got = [c for c in callers_of(name) if c != name]
        if got:
            bad.append('%s <- %s (only through the clock ops)' % (name, ', '.join(got)))
    row('OK' if not bad else 'FAIL', 'callers of the charge and standby hooks',
        'q20_charge_step/check by the battery poll and init, q20_charge_fast_poll by the screen-off pick, q20_sb_screen by the '
        'screen-off state change, q20_sb_camera by the capture driver (patch 0115), q20_sb_gpu_prepare/unprepare through the '
        'GPU core clock ops only, the panel and fabric parts by board-q20-standby.c alone' if not bad else 'unexpected: ' + '; '.join(bad))
    r = callers_of('q20_rpm_mmfab')
    row('OK' if r and all(c in ('q20_clk_init', 'q20_clk_write', 'q20_clk_proc_write', 'q20_clk_sb_mmfab') or c.startswith('q20_clk_') for c in r)
        else 'FAIL', 'MM fabric requests (q20_rpm_mmfab, patch 0041)',
        'called by %s (board-q20-clkmeas.c: boot, echo mmfab, and the standby part)' % (', '.join(r) or 'nothing'))


def check_night4(elf):
    """Test profile, item 8e: the core clock's clk_ops of board-q20-gpu.c carry the standby prepare and unprepare (the
    multimedia fabric rests only while kgsl has the GPU asleep), and the GFX3D branch gating of the first patch 0108 is gone
    (the phone hung the GPU with it and with the fabric rested under a running GPU)."""
    section('8e. Standby: the GPU core clock ops (vmlinux, test profile)')
    gone = [n for n in ('q20_gpu_sb_core_disable', 'q20_gpu_sb_gate') if n in elf.by_name]
    row('OK' if not gone else 'FAIL', 'GFX3D branch gating (first q20_standby gpu part)',
        'absent: kgsl\'s clk_disable leaves the branch as it is' if not gone else 'present: ' + ', '.join(gone))
    need = ('q20_gpu_core_clk_ops', 'q20_sb_gpu_prepare', 'q20_sb_gpu_unprepare')
    if any(n not in elf.by_name for n in need):
        row('FAIL', 'GPU core clock prepare/unprepare (q20_standby mmfab)',
            'not found: ' + ', '.join(n for n in need if n not in elf.by_name))
        return
    a, sz, _nm, _t = elf.by_name['q20_gpu_core_clk_ops'][0]
    sec = elf.section_of(a)
    data = elf.data[a - sec['addr'] + sec['off']:a - sec['addr'] + sec['off'] + sz] if sec and sec['type'] != 8 else b''
    words = [struct.unpack('<I', data[i:i + 4])[0] for i in range(0, len(data) - 3, 4)]
    fns = [elf.by_name[n][0][0] for n in need[1:]]
    ok = all(f in words for f in fns)
    row('OK' if ok else 'FAIL', 'GPU core clock prepare/unprepare (q20_standby mmfab)',
        'q20_gpu_core_clk_ops holds q20_sb_gpu_prepare (0x%08x) and q20_sb_gpu_unprepare (0x%08x): a GPU wake brings the '
        'resting fabric back before kgsl\'s clk_prepare() returns (item 8e)' % tuple(fns)
        if ok else 'q20_gpu_core_clk_ops does not point at q20_sb_gpu_prepare and q20_sb_gpu_unprepare')


def check_cap_v4l2_name(elf):
    """Test profile, item 8e: q20_cap_init() names its v4l2_device before registering it (no driver is bound to the
    platform device, so v4l2_device_register() would print dev->driver->name: the night5 boot oops)."""
    if 'q20_cap_init' not in elf.by_name:
        return
    a, sz, _nm, _t = elf.by_name['q20_cap_init'][0]
    sec = elf.section_of(a)
    names = {v[0][0]: k for k, v in elf.by_name.items()}
    order = []
    if sec is not None and sec['type'] != 8:
        for i in range(0, sz, 4):
            v = struct.unpack_from('<I', elf.data, a - sec['addr'] + sec['off'] + i)[0]
            if (v & 0x0f000000) != 0x0b000000 or (v >> 28) == 0xf:
                continue
            off = v & 0xffffff
            if off & 0x800000:
                off -= 0x1000000
            tgt = (a + i + 8 + (off << 2)) & 0xffffffff
            nm = names.get(tgt, '')
            if nm in ('strlcpy', 'strncpy', 'strcpy', 'v4l2_device_register'):
                order.append(nm)
    reg = order.index('v4l2_device_register') if 'v4l2_device_register' in order else -1
    named = reg > 0 and any(x != 'v4l2_device_register' for x in order[:reg])
    row('OK' if named else 'FAIL', 'camera capture: v4l2_device name before v4l2_device_register',
        'q20_cap_init copies a name (%s) before it calls v4l2_device_register' % order[reg - 1] if named
        else 'q20_cap_init calls: %s (a string copy must come before v4l2_device_register)' % (', '.join(order) or 'neither'))


def check_power(elf, img):
    """Test profile, item 8d: the tables of board-q20-cpufreq.c, its only register reader, and no I/O address in either file."""
    section('8d. Krait clock switch and screen-off polls (vmlinux, test profile)')

    def table(name, fmt):
        if name not in elf.by_name:
            return None
        a, sz, _nm, _t = elf.by_name[name][0]
        sec = elf.section_of(a)
        n = struct.calcsize(fmt)
        if sec is None or sec['type'] == 8 or not sz or sz % n:
            return None
        off = a - sec['addr'] + sec['off']
        return [struct.unpack_from(fmt, elf.data, off + i)[0] for i in range(0, sz, n)]

    cpmr = table('q20_cf_cpmr', '<I')
    row('OK' if cpmr == CF_CPMR else 'FAIL', 'q20_cf_cpmr (the L2 indirect registers it writes)',
        'L2CPMR of core 0 (0x4501) and core 1 (0x5501); never the L2\'s 0x0500' if cpmr == CF_CPMR
        else 'not found' if cpmr is None else '%s, reviewed %s' % (['0x%04x' % x for x in cpmr], ['0x%04x' % x for x in CF_CPMR]))
    regs = table('q20_cf_regs', '<I')
    want = [v for v, _n in CF_REGS]
    row('OK' if regs == want else 'FAIL', 'q20_cf_regs (the registers it reads)',
        ', '.join(n for _v, n in CF_REGS) if regs == want
        else 'not found' if regs is None else '%s, reviewed %s' % (['0x%08x' % x for x in regs], ['0x%08x' % x for x in want]))
    # The table's only user, and that user's machine code: loads, no store but to the stack.
    users = set()
    if 'q20_cf_regs' in elf.by_name:
        a, sz, _nm, _t = elf.by_name['q20_cf_regs'][0]
        for loc, _kind, _v in img.refs_to_range(a, a + sz):
            users.add(elf.symbol_at(loc)[2])
    users -= SKIP_SYMBOLS
    row('OK' if users == {'q20_cf_peek'} else 'FAIL', 'users of q20_cf_regs (own section .rodata.q20_cf_regs)',
        (', '.join(sorted(users)) or 'none') + ' (must be q20_cf_peek alone)')
    dev = elf.by_name.get('msm8960_device_acpuclk')
    refs = []
    if dev:
        a, sz, _nm, _t = dev[0]
        refs = sorted({elf.symbol_at(loc)[2] for loc, _k, _v in img.refs_to_range(a, a + (sz or 4))} - SKIP_SYMBOLS)
    row('OK' if not refs else 'FAIL', 'msm8960_device_acpuclk',
        ('referenced from nowhere: acpuclock-krait.c (the stock L2CPMR, HFPLL and voltage writer) is never probed' if dev
         else 'not in the image: acpuclock-krait.c is never probed') if not refs else 'referenced by ' + ', '.join(refs))
    stores = []
    if 'q20_cf_peek' in elf.by_name:
        a, sz, _nm, _t = elf.by_name['q20_cf_peek'][0]
        sec = elf.section_of(a)
        words = struct.unpack_from('<%dI' % (sz // 4), elf.data, a - sec['addr'] + sec['off'])
        for i, v in enumerate(words):
            if elf.kind_at(a + 4 * i) != 'a' or (v >> 28) == 0xf:
                continue
            base = (v >> 16) & 0xf
            if (v & 0x0c000000) == 0x04000000 and not v & (1 << 20) and base != 13:      # STR/STRB
                stores.append('0x%08x' % (a + 4 * i))
            elif (v & 0x0e000000) == 0x08000000 and not v & (1 << 20) and base != 13:    # STM
                stores.append('0x%08x' % (a + 4 * i))
            elif (v & 0x0e000090) == 0x00000090 and (v & 0x60) and not v & (1 << 20) and base != 13:  # STRH/STRD
                stores.append('0x%08x' % (a + 4 * i))
    row('OK' if 'q20_cf_peek' in elf.by_name and not stores else 'FAIL', 'q20_cf_peek stores nothing',
        'no store instruction except to the stack: the AUX, HFPLL, SAW2 and PLL8 registers are only read' if not stores
        else 'stores at ' + ', '.join(stores))
    held = {}
    for tab in (img.words, img.pairs):
        for v, locs in tab.items():
            if not (IOMAP_RANGE[0] <= v < IOMAP_RANGE[1]):
                continue
            for loc in locs:
                nm = elf.symbol_at(loc)[2]
                if re.match(r'^(q20_cf_|q20_so_)', nm) and nm != 'q20_cf_regs':
                    held.setdefault(nm, set()).add(v)
    row('OK' if not held else 'FAIL', 'static I/O addresses in board-q20-cpufreq.c and board-q20-screenoff.c',
        'none held by a function (the cpufreq file reads through q20_cf_regs; the screen-off file touches no hardware)' if not held
        else ', '.join('%s [%s]' % (k, ', '.join('0x%08x' % x for x in sorted(v))) for k, v in sorted(held.items())))


def apply_audio_notes():
    """Test profile: roots, reviewed calls and I/O map entries of the codec probe over SLIMbus."""
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + AUDIO_ROOTS + AUDIO_PLAY_ROOTS + ')$')
    IOMAP_OK_ANDROID.extend(AUDIO_IOMAP_OK)
    for key, why in AUDIO_CALL_OK.items():
        if key in CALL_OK_ANDROID:
            raise SystemExit('AUDIO_CALL_OK: entry exists already %r' % (key,))
        CALL_OK_ANDROID[key] = why


def apply_driver_notes():
    global CG_ROOTS_ANDROID
    assert CG_ROOTS_ANDROID.pattern.endswith(')$')
    CG_ROOTS_ANDROID = re.compile(CG_ROOTS_ANDROID.pattern[:-2] + DRIVER_ROOTS_SMP + DRIVER_ROOTS_PERF + DRIVER_ROOTS_BATT
                                  + DRIVER_ROOTS_VIB_SENSORS + DRIVER_ROOTS_BT + DRIVER_ROOTS_LED + ')$')
    for key, why in DRIVER_CALL_OVERRIDE.items():
        if key not in CALL_OK:
            raise SystemExit('DRIVER_CALL_OVERRIDE: no such entry %r' % (key,))
        CALL_OK[key] = why
    IOMAP_OK_ANDROID.extend(DRIVER_IOMAP_OK)
    for key, why in DRIVER_CALL_OK.items():
        if key in CALL_OK_ANDROID:
            raise SystemExit('DRIVER_CALL_OK: entry exists already %r' % (key,))
        CALL_OK_ANDROID[key] = why
    for key, why in list(CALL_OK_ANDROID.items()):
        if why is _SDC4_CLK_WHY or key[1] == 'rcg_clk_set_rate':
            CALL_OK_ANDROID[key] = why + _SD3_CLK_NOTE
            if key[1] == 'rcg_clk_set_rate':
                CALL_OK_ANDROID[key] += (' [q20_in_gsbi11_qup_clk and q20_in_gsbi2_qup_clk of board-q20-input.c are rcgs too. Their table has 24 MHz alone and '
                                         'the only source is q20_in_pll8_clk, so there is no source to change]')
                CALL_OK_ANDROID[key] += (' [patch 0057: q20bt_uart_clk of board-q20-bt.c is an rcg too. Its sources are q20bt_pll8_clk (no disable operation) and '
                                         'q20bt_gnd_clk of the 0 Hz entry (no operations), and 0 Hz is selected only after the tty was closed and the clock switched off]')
        elif why is _VREG_WHY:
            CALL_OK_ANDROID[key] = why + (
                ' [SDCC3 also supplies translate_vdd (q20_sd_translate_vdd, returns 0 only). Its vreg_data has no card supply entry and '
                'a single pad supply entry (sdc_vdd_io = q20_sd_l7_vdd_io of board-q20-sd.c). That regulator only remembers whether it is on and the voltage read from the L7 control '
                'register at boot, and sends nothing to the PMIC or the RPM (q20_sd_rail_ops). It has no set_voltage or list_voltage, so '
                'set_voltage_sup=0 and regulator_set_voltage is not called, and it is always_on, so regulator_disable is not called either. '
                'regulator_enable is called once, from msmsdcc_vreg_reset in probe (q20_sd_rail_enable: a flag only)]')
    for key, note in DRIVER_NOTES.items():
        if key not in CALL_OK_ANDROID:
            raise SystemExit('DRIVER_NOTES: entry without a review reason %r' % (key,))
        CALL_OK_ANDROID[key] += note


def main():
    global ANDROID, TEST, HARDENED
    args = sys.argv[1:]
    if '--android' in args:
        ANDROID = True
        args.remove('--android')
    if '--test' in args:
        if not ANDROID:
            raise SystemExit('--test is used together with --android')
        TEST = True
        args.remove('--test')
    if '--hardened' in args:
        if not TEST:
            raise SystemExit('--hardened is used together with --android --test')
        HARDENED = True
        args.remove('--hardened')
    if ANDROID:
        apply_driver_notes()
    if TEST:
        apply_audio_notes()
        apply_idle_notes()
        apply_torch_notes()
        apply_camera_notes()
        apply_power_notes()
        apply_modem_notes()
    arg = args[0] if args else ('q20_android_test_defconfig-hardened' if HARDENED else 'q20_android_test_defconfig' if TEST else
                                'q20_android_defconfig' if ANDROID else 'q20_defconfig')
    if arg in ('-h', '--help'):
        print(__doc__)
        return 0
    out = arg if os.path.isdir(arg) else os.path.join(HERE, 'out', arg)
    need = ['kernel.config', 'vmlinux', 'zImage', 'build-info.txt']
    for n in need:
        if not os.path.exists(os.path.join(out, n)):
            raise SystemExit('%s is missing: run build.sh first' % os.path.join(out, n))
    cfg = read_kv(os.path.join(out, 'kernel.config'))
    info = read_kv(os.path.join(out, 'build-info.txt'))
    print('# Q20 static check, %s: %s' % ('test configuration with hardened.config (--android --test --hardened)' if HARDENED else
                                         'test configuration (--android --test)' if TEST else
                                         'q20_android_defconfig (--android)' if ANDROID else 'minimal configuration', out))
    print('# tree_state=%s zImage_sha256=%s' % (info.get('tree_state'), info.get('zImage_sha256')))
    ma = load_make_atags()
    elf = Elf(os.path.join(out, 'vmlinux'))
    check_config(cfg)
    if HARDENED:
        check_no_builtin_initramfs(info, elf)
    elif TEST:
        check_test_initramfs(info)
    img = check_vmlinux(elf, cfg)
    reach, func_at, start = check_callgraph(elf)
    check_iomap(img, elf, reach, func_at, start)
    if TEST:
        check_torch(elf)
        check_camera(elf, img)
        if 'q20_cap_rt' in elf.by_name or cfg.get('CONFIG_Q20_CAMERA_CAPTURE') == 'y':
            check_capture(elf, img)
        check_power(elf, img)
        check_night4(elf)
        check_cap_v4l2_name(elf)
        check_modem(elf)
        check_modem_bam(elf)
        check_voice(elf)
    po, _kend, bc = check_addresses(cfg, info, ma)
    check_ramtop(img, elf, cfg, ma)
    check_zimage(os.path.join(out, 'zImage'), info, cfg, elf, po, bc, ma)
    if bc is not None and 'q20_bc_phys_addr' in elf.by_name:
        check_emulation(os.path.join(out, 'zImage'), info, cfg, elf, ma)
    else:
        section('6b. Emulation of the breadcrumb machine code')
        row('FAIL', 'emulation', 'not a Q20 breadcrumb kernel')
    print('\nResult: %d FAIL, %d WARN' % (fails, warns))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
