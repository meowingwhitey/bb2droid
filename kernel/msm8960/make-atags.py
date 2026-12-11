#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Build and read the ATAG list for the Q20 handoff boot (Linux 3.4, ARM).

    make-atags.py build  [-c config.json] [options...] -o atags.bin [--dump atags.txt]
    make-atags.py parse  atags.bin
    make-atags.py selftest

The configuration file is JSON whose keys are the option names below with '-' written as '_'
(the boot configurations of the Classic are devices/classic/boot/default.json and
development.json). Relative file
paths in it are resolved against the folder of that file.

build options (each overrides the entry of the same name in the configuration file):
    --mem SIZE@START       An ATAG_MEM bank. May be given several times. With none, the banks are
                           computed from the built-in Q20 RAM map (sysram at or above PHYS_OFFSET,
                           aligned to 1 MiB).
    --exclude START-END    A range not to give to Linux when the banks are computed (END is exclusive).
    --cmdline STRING       ATAG_CMDLINE.
    --initrd START[,SIZE]  ATAG_INITRD2 (only when an external initramfs is placed in RAM separately).
                           START is 4 KiB aligned. Without SIZE, the size of --initrd-file is used.
    --initrd-file FILE     The ramdisk that will really be loaded (gzip cpio). Its size is taken from
                           here (an error if it differs from the size in --initrd), and its sha256 and
                           the segment to give the loader (destination:file) are written to the dump.
                           This tool only makes the tag. Placing the file at that address is the job
                           of the loader's segment.
    --load-addr ADDR       Physical address where the loader puts this list (default PHYS_OFFSET+0x100).
                           Used only for the checks.
    --phys-offset ADDR     The kernel's PHYS_OFFSET (default 0x90000000).
    --kernel-end ADDR      Physical end address of the decompressed kernel (the value computed from
                           sym__end in build-info.txt).
    --build-info FILE      out/<name>/build-info.txt. phys_offset and kernel-end are read from it.
    --kernel-config FILE   out/<name>/kernel.config. The default breadcrumb and ram_console addresses
                           are read from it and checked, and so is every switch of the command line:
                           one whose code the kernel does not have (q20_sd=rw without CONFIG_Q20_SD)
                           is an error that names the option (SWITCH_OPTIONS). A kernel without a
                           built-in initramfs needs a ramdisk (--initrd) or root= on the command line.
    --zimage ADDR[,SIZE]   Load range of the zImage. Used only for the overlap checks. Without SIZE,
                           the size of --zimage-file is used.
    --zimage-file FILE     The zImage that will really be loaded. Its breadcrumb address block is read
                           and compared with this list: both must point at the same object (give the
                           copy fixed by patch-crumb-addr.py).
    --trace-object ADDR    Real physical address of the object bb2droid_trace that the loader reserved in
                           preserved memory (default 0xBFEFB000). q20_ramcon= on the command line is
                           replaced by (or, if absent, appended as) +0x40000 of that object, and the
                           breadcrumb page is checked to be at +0x1000.
    --core-empty           Write ATAG_CORE without data (size 2). The default is size 5.

Basis of the format (Sony 3.4.113 kernel, commit e52cfeaf):
    arch/arm/include/asm/setup.h lines 21-46, 75-84, 122-127, 180-181 (tag numbers and structures)
    arch/arm/kernel/head-common.S lines 46-68 __vet_atags (r2 alignment, first tag ATAG_CORE, size 5 or 2)
    arch/arm/kernel/setup.c lines 528-573 arm_add_memory, lines 673-690, 746-761, 786-793
    arch/arm/mm/init.c lines 74-81 parse_tag_initrd2, lines 475-492 (discarded when outside the banks or
                       overlapping a reserved region), free_initrd_mem (gives it back page by page)
    arch/arm/boot/compressed/head.S lines 228-230, vmlinux.lds.in lines 61-66 (the decompressor uses a
                       4 KiB stack and a 64 KiB malloc area after the zImage's _end: zsym__end in
                       build-info.txt)

All numbers are little-endian 32-bit. Values are hexadecimal with a 0x prefix or decimal; sizes may
carry a K/M/G suffix.
"""
import argparse
import hashlib
import json
import os
import re
import struct
import sys

ATAG_NONE = 0x00000000
ATAG_CORE = 0x54410001
ATAG_MEM = 0x54410002
ATAG_INITRD2 = 0x54420005
ATAG_CMDLINE = 0x54410009
TAG_NAMES = {
    ATAG_NONE: 'ATAG_NONE', ATAG_CORE: 'ATAG_CORE', ATAG_MEM: 'ATAG_MEM',
    ATAG_INITRD2: 'ATAG_INITRD2', ATAG_CMDLINE: 'ATAG_CMDLINE',
    0x54410003: 'ATAG_VIDEOTEXT', 0x54410004: 'ATAG_RAMDISK', 0x54410005: 'ATAG_INITRD',
    0x54410006: 'ATAG_SERIAL', 0x54410007: 'ATAG_REVISION', 0x54410008: 'ATAG_VIDEOLFB',
}

PAGE = 0x1000
MIB = 0x100000
COMMAND_LINE_SIZE = 1024      # arch/arm/include/asm/setup.h line 19
NR_BANKS = 8                  # CONFIG_ARM_NR_BANKS
BOOT_PARAMS_SIZE = 1536       # arch/arm/kernel/atags.c line 30 (the /proc/atags copy)
MACH_TYPE_BB_CLASSIC = 4960   # patches/0006, arch/arm/tools/mach-types
VMALLOC_END = 0xff000000      # arch/arm/include/asm/pgtable.h
VMALLOC_RESERVE = (240 << 20) + (8 << 20)   # mmu.c line 971: 240 MiB + VMALLOC_OFFSET
PAGE_OFFSET = 0xc0000000

# Physical RAM map of the Q20 (SQC100-1). Source: devices/classic/hardware/memory-map.csv
# (the BB10 address-space listing read on the device).
# kind: sysram = ordinary QNX RAM (Linux may use it after the handoff)
#       keep   = never given to Linux (other processors, TrustZone, boot ROM data)
#       trace  = the range BB10 preserves across a reset. Not part of any Linux bank;
#                only the breadcrumb page and ram_console may live here
Q20_RAM_MAP = [
    (0x80000000, 0x80200000, 'keep',   'smem'),
    (0x80200000, 0x8029eac4, 'keep',   'bootrom/QNX handoff records'),
    (0x8029eac4, 0x81cc5000, 'keep',   'QNX startup + imagefs'),
    (0x81cc5000, 0x86433000, 'sysram', 'sysram'),
    (0x86433000, 0x88400000, 'keep',   'unnamed hole'),
    (0x88400000, 0x8d400000, 'keep',   'q6_memory_hole (modem SW)'),
    (0x8d400000, 0x8da00000, 'keep',   'q6_fw'),
    (0x8da00000, 0x8ec00000, 'keep',   'lpass'),
    (0x8ec00000, 0x8f700000, 'sysram', 'sysram'),
    (0x8f700000, 0x8f800000, 'keep',   'tz'),
    (0x8f800000, 0x8fb00000, 'sysram', 'sysram'),
    (0x8fb00000, 0x8fe00000, 'keep',   'efs'),
    (0x8fe00000, 0xbf1f6000, 'sysram', 'sysram'),
    (0xbf1f6000, 0xbf1f7000, 'keep',   'reset_info'),
    (0xbf1f7000, 0xbfff7000, 'trace',  'preservedmem'),
    (0xbfff7000, 0xbffff000, 'keep',   'inactive_ringbuffer, ringbuffer'),
    (0xbffff000, 0xc0000000, 'keep',   'ramdump'),
    (0xc0000000, 0x100000000, 'sysram', 'sysram'),
]

# Inside preservedmem (0xBF1F7000-0xBFFF6FFF), as `pmem-object list` shows it on the device.
# The CSV does not have this boundary, so it is kept apart from the map.
#   STOCK  The TOC page and the five stock objects (slogger2_preserved, slogger, CPU_DLL,
#          sanity_reset, core_dump). Their stock owners erase them on the next BB10 boot.
#          Linux does not write here.
#   FREE   The free space after them. The loader reserves bb2droid_trace here. It must equal the kernel's
#          CONFIG_Q20_TRACE_WINDOW_START/END (check-image.py compares them).
Q20_PMEM_STOCK = (0xbf1f7000, 0xbfefb000)
Q20_PMEM_FREE = (0xbfefb000, 0xbfff7000)

# Places Linux must not write to (outside the banks). A trace region that overlaps one is an error.
Q20_FORBIDDEN = [
    (Q20_PMEM_STOCK[0], Q20_PMEM_STOCK[1], 'preserved-memory TOC and stock objects'),
    (0xbffff000, 0xc0000000, 'ramdump descriptor'),
    (0x2a03f000, 0x2a040000, 'IMEM'),
]

# Layout inside the object bb2droid_trace (offset from the start of the object, size). The kernel uses only
# CRUMB and RAMCON.
TRACE_OBJ_DEFAULT = 0xbfefb000        # when only the five stock objects precede it (the same after reserving again)
TRACE_OBJ_SIZE = 0x80000
TRACE_OBJ_LOADER = (0x00000, 0x1000)       # traces of the loader and the payload
TRACE_OBJ_CRUMB = (0x01000, 0x1000)        # kernel breadcrumb page
TRACE_OBJ_PAYLOAD_LOG = (0x02000, 0x3e000)  # ASCII log of the payload
TRACE_OBJ_RAMCON = (0x40000, 0x40000)      # ram_console

# The breadcrumb address block inside the zImage (mach/q20_breadcrumb.h, compressed/head.S)
ZIMAGE_MAGIC = 0x016f2818         # zImage+0x24
Q20_BC_ZTAG = 0x42303251          # zImage+0x30 "Q20B"
Q20_BC_PARAM_MAGIC = 0x50303251   # block+0 "Q20P"


class AtagError(Exception):
    pass


def parse_num(s):
    """0x hexadecimal, decimal, K/M/G suffix (same as the kernel's memparse)."""
    if isinstance(s, int):
        return s
    m = re.fullmatch(r'\s*(0[xX][0-9a-fA-F]+|\d+)\s*([kKmMgG]?)\s*', str(s))
    if not m:
        raise AtagError('not a number: %r' % (s,))
    v = int(m.group(1), 0)
    return v << {'': 0, 'k': 10, 'm': 20, 'g': 30}[m.group(2).lower()]


def parse_size_at(s):
    """'SIZE@START' -> (start, size)"""
    if '@' not in s:
        raise AtagError("not of the form 'SIZE@START': %r" % (s,))
    size, start = s.split('@', 1)
    return parse_num(start), parse_num(size)


def parse_range(s):
    """'START-END' or 'SIZE@START' -> (start, end). The end is exclusive."""
    if '@' in s:
        start, size = parse_size_at(s)
        return start, start + size
    if '-' not in s:
        raise AtagError("not of the form 'START-END': %r" % (s,))
    a, b = s.split('-', 1)
    return parse_num(a), parse_num(b)


def overlap(a0, a1, b0, b1):
    return a0 < b1 and b0 < a1


def trace_object_layout(obj):
    """Object address -> layout dict. AtagError unless the object lies wholly inside the free space."""
    if obj % PAGE:
        raise AtagError('object address 0x%08x is not 4 KiB aligned' % obj)
    if not (Q20_PMEM_FREE[0] <= obj and obj + TRACE_OBJ_SIZE <= Q20_PMEM_FREE[1]):
        raise AtagError('object 0x%08x-0x%08x does not lie inside the preserved-memory free space 0x%08x-0x%08x'
                        % (obj, obj + TRACE_OBJ_SIZE - 1, Q20_PMEM_FREE[0], Q20_PMEM_FREE[1] - 1))
    return {
        'object': obj,
        'loader': (obj + TRACE_OBJ_LOADER[0], TRACE_OBJ_LOADER[1]),
        'crumb': obj + TRACE_OBJ_CRUMB[0],
        'payload_log': (obj + TRACE_OBJ_PAYLOAD_LOG[0], TRACE_OBJ_PAYLOAD_LOG[1]),
        'ramcon': (obj + TRACE_OBJ_RAMCON[0], TRACE_OBJ_RAMCON[1]),
    }


def crumb_addr_errors(addr):
    """Reasons why addr cannot be the kernel breadcrumb page (empty list if none). Same as the kernel's run-time check."""
    errs = []
    if addr % PAGE:
        errs.append('0x%08x: not 4 KiB aligned' % addr)
    for f0, f1, name in Q20_FORBIDDEN:
        if overlap(addr, addr + PAGE, f0, f1):
            errs.append('0x%08x: inside the forbidden region %s (0x%08x-0x%08x)' % (addr, name, f0, f1 - 1))
    if not (Q20_PMEM_FREE[0] <= addr and addr + PAGE <= Q20_PMEM_FREE[1]):
        errs.append('0x%08x: outside the trace window 0x%08x-0x%08x (the decompressor writes no breadcrumbs)'
                    % (addr, Q20_PMEM_FREE[0], Q20_PMEM_FREE[1] - 1))
    return errs


def zimage_crumb_block(z):
    """Read the breadcrumb address block from the bytes of a zImage.

    Returns dict(offset, addr, inv, default, intact, window). AtagError if it is not a Q20 zImage.
    intact: whether inv is the complement of addr (if not, the decompressor writes no breadcrumbs).
    """
    if len(z) < 0x40:
        raise AtagError('zImage is too short')
    magic, _start, end, tag, off = struct.unpack_from('<5I', z, 0x24)
    if magic != ZIMAGE_MAGIC:
        raise AtagError('not the zImage magic (+0x24 = 0x%08x)' % magic)
    if tag != Q20_BC_ZTAG:
        raise AtagError('no Q20 breadcrumb tag (+0x30 = 0x%08x). The build predates the breadcrumb address '
                        'block or has CONFIG_Q20_BREADCRUMB off' % tag)
    if end != len(z):
        raise AtagError('zImage size %d differs from the end in its header 0x%x (truncated, or something is appended)' % (len(z), end))
    if off % 4 or off < 0x38 or off + 16 > len(z):
        raise AtagError('block offset 0x%x is not plausible' % off)
    pm, addr, inv, default = struct.unpack_from('<4I', z, off)
    if pm != Q20_BC_PARAM_MAGIC:
        raise AtagError('not the magic at block +0x%x (0x%08x)' % (off, pm))
    return dict(offset=off, addr=addr, inv=inv, default=default, intact=(addr ^ inv) == 0xffffffff,
                window=zimage_crumb_window(z, off))


def zimage_crumb_window(z, off):
    """The window (start, end) in which the decompressor's q20_bc_mark accepts an address.

    Read from the movw/movt pairs in the code just before the block. None if the instructions are not
    found. This is the criterion really applied at run time (CONFIG_Q20_TRACE_WINDOW_START/END).
    """
    vals = []
    last = {}
    for o in range(max(0x38, off - 0x80), off, 4):
        (v,) = struct.unpack_from('<I', z, o)
        if (v >> 28) != 0xe:
            continue
        op, rd = v & 0x0ff00000, (v >> 12) & 0xf
        imm = ((v >> 4) & 0xf000) | (v & 0xfff)
        if op == 0x03000000:
            last[rd] = imm
        elif op == 0x03400000 and rd in last:
            vals.append((imm << 16) | last.pop(rd))
    if len(vals) == 2 and vals[0] < vals[1]:
        return (vals[0], vals[1])
    return None


# ---------------------------------------------------------------- build

def encode(banks, cmdline=None, initrd=None, core_empty=False):
    """banks: [(start, size)], initrd: (start, size) or None. Returns bytes."""
    out = []
    if core_empty:
        out.append(struct.pack('<II', 2, ATAG_CORE))
    else:
        # flags=0, pagesize=4096, rootdev=0 (setup.c lines 673-681: read only when the size is > 2)
        out.append(struct.pack('<IIIII', 5, ATAG_CORE, 0, PAGE, 0))
    for start, size in banks:
        out.append(struct.pack('<IIII', 4, ATAG_MEM, size, start))     # tag_mem32 {size, start}
    if initrd:
        out.append(struct.pack('<IIII', 4, ATAG_INITRD2, initrd[0], initrd[1]))  # {start, size}
    if cmdline is not None:
        raw = cmdline.encode('ascii') + b'\0'
        raw += b'\0' * (-len(raw) % 4)
        out.append(struct.pack('<II', 2 + len(raw) // 4, ATAG_CMDLINE) + raw)
    out.append(struct.pack('<II', 0, ATAG_NONE))
    return b''.join(out)


def auto_banks(phys_offset, excludes=(), align=MIB):
    """The sysram parts of the built-in map at or above PHYS_OFFSET, minus excludes, aligned to align."""
    banks = []
    for start, end, kind, _name in Q20_RAM_MAP:
        if kind != 'sysram':
            continue
        pieces = [(max(start, phys_offset), end)]
        for e0, e1 in excludes:
            nxt = []
            for p0, p1 in pieces:
                if not overlap(p0, p1, e0, e1):
                    nxt.append((p0, p1))
                    continue
                if p0 < e0:
                    nxt.append((p0, e0))
                if e1 < p1:
                    nxt.append((e1, p1))
            pieces = nxt
        for p0, p1 in pieces:
            p0 = (p0 + align - 1) // align * align
            p1 = p1 // align * align
            if p1 > p0:
                banks.append((p0, p1 - p0))
    return banks


# ---------------------------------------------------------------- read

def decode(blob):
    """[(offset, tag, size in words, field dict)]. Walks the list the way the kernel's parse_tags does."""
    tags = []
    off = 0
    while True:
        if off + 8 > len(blob):
            raise AtagError('offset 0x%x: truncated header (no ATAG_NONE)' % off)
        size, tag = struct.unpack_from('<II', blob, off)
        if size == 0:
            tags.append((off, tag, 0, {}))
            if tag != ATAG_NONE:
                raise AtagError('offset 0x%x: size 0 but the tag is 0x%08x' % (off, tag))
            return tags
        if size < 2 or off + size * 4 > len(blob):
            raise AtagError('offset 0x%x: a size of %d words does not fit' % (off, size))
        body = blob[off + 8: off + size * 4]
        f = {}
        if tag == ATAG_CORE:
            if size == 5:
                f['flags'], f['pagesize'], f['rootdev'] = struct.unpack('<III', body)
            elif size != 2:
                raise AtagError('ATAG_CORE size must be 5 or 2 (__vet_atags): %d' % size)
        elif tag == ATAG_MEM:
            if size != 4:
                raise AtagError('ATAG_MEM size must be 4: %d' % size)
            f['size'], f['start'] = struct.unpack('<II', body)
        elif tag == ATAG_INITRD2:
            if size != 4:
                raise AtagError('ATAG_INITRD2 size must be 4: %d' % size)
            f['start'], f['size'] = struct.unpack('<II', body)
        elif tag == ATAG_CMDLINE:
            nul = body.find(b'\0')
            if nul < 0:
                raise AtagError('ATAG_CMDLINE has no NUL')
            f['cmdline'] = body[:nul].decode('ascii')
        else:
            f['raw'] = body.hex()
        tags.append((off, tag, size, f))
        off += size * 4


def summarize(tags):
    """decode result -> dict(banks, cmdline, initrd, core)."""
    r = {'banks': [], 'cmdline': None, 'initrd': None, 'core': None, 'unknown': []}
    for _off, tag, size, f in tags:
        if tag == ATAG_CORE:
            r['core'] = dict(f, size=size)
        elif tag == ATAG_MEM:
            r['banks'].append((f['start'], f['size']))
        elif tag == ATAG_INITRD2:
            r['initrd'] = (f['start'], f['size'])
        elif tag == ATAG_CMDLINE:
            r['cmdline'] = f['cmdline']       # the kernel uses the last one (strlcpy overwrites)
        elif tag != ATAG_NONE:
            r['unknown'].append(tag)
    return r


def kernel_view_of_banks(banks):
    """What arm_add_memory (setup.c lines 528-573) accepts: start rounded up, size rounded down, cut at 4 GiB."""
    out = []
    for start, size in banks:
        size -= start & (PAGE - 1)
        start = (start + PAGE - 1) & ~(PAGE - 1)
        if start + size > 0xffffffff + 1 or (start + size) & 0xffffffff < start:
            size = 0xffffffff - start
        size &= ~(PAGE - 1)
        if size:
            out.append((start, size))
    return out


# ---------------------------------------------------------------- check
# Command-line switches and the kernel options that read them. The kernel ignores a switch whose
# code is not built in, so a boot with it lacks what the switch asks for: q20_sd=rw without
# CONFIG_Q20_SD finds no microSD card, and Android, whose partitions are on the card, does not start.
# With --kernel-config such a switch is an error that names the option.
#   switch: (options, one of which must be y; values that ask for nothing and need no option)
SWITCH_OPTIONS = {
    'q20_smp': (('Q20_SMP',), ('off',)),
    'q20_tz': (('Q20_TZ_WDT',), ('off',)),
    'q20_tz_period': (('Q20_TZ_WDT',), ()),
    'q20_tft': (('Q20_TFT_WDT',), ('leave',)),
    'q20_wifi': (('Q20_WIFI',), ('off',)),
    'q20_wlan_irq': (('Q20_WIFI',), ()),
    'q20_sd': (('Q20_SD',), ('off',)),
    'q20_sd_dma': (('Q20_SD',), ('off',)),
    'q20_sd_hz': (('Q20_SD',), ()),
    'q20_fb': (('Q20_FB',), ('off',)),
    'q20_kbd': (('Q20_INPUT',), ('off',)),
    'q20_keys': (('Q20_INPUT',), ()),
    'q20_special': (('Q20_INPUT',), ()),
    'q20_kbd_cycle': (('Q20_INPUT',), ()),
    'q20_i2c_hz': (('Q20_INPUT',), ()),
    'q20_touch': (('Q20_INPUT',), ('off',)),
    'q20_tpad': (('Q20_INPUT',), ('off',)),
    'q20_bl': (('Q20_INPUT',), ('off',)),
    'q20_kbl': (('Q20_INPUT',), ('off',)),
    'q20_kbl_secs': (('Q20_INPUT',), ()),
    'q20_gpu': (('Q20_GPU',), ('off',)),
    'q20_gpu_mhz': (('Q20_GPU',), ('128',)),
    'q20_rail_pmic': (('Q20_GPU', 'Q20_CLK_MEASURE'), ('off',)),
    'q20_clkmeas': (('Q20_CLK_MEASURE',), ('off',)),
    'q20_mmfab': (('Q20_CLK_MEASURE',), ()),
    'q20_usb': (('Q20_USB',), ('off',)),
    'q20_usb_replug': (('Q20_USB_WATCH',), ('off',)),
    'q20_suspend': (('Q20_STAY_AWAKE',), ('allow',)),
    'q20_batt': (('Q20_BATT',), ('off',)),
    'q20_thermal': (('Q20_BATT',), ('off',)),
    'q20_tsens_cal': (('Q20_BATT',), ()),
    'q20_chg': (('Q20_BATT',), ('leave',)),
    'q20_vib': (('Q20_VIB',), ('off',)),
    'q20_sensors': (('Q20_SENSORS',), ('off',)),
    'q20_bt': (('Q20_BT',), ('off',)),
    'q20_audio': (('Q20_AUDIO_PROBE',), ('off',)),
    'q20_audio_amp': (('Q20_AUDIO_PLAY',), ()),
    'q20_audio_voice': (('Q20_AUDIO_PLAY',), ('off',)),
    'q20_idle': (('Q20_IDLE',), ('spin',)),
    'q20_torch': (('Q20_TORCH',), ('off',)),
    'q20_cam': (('Q20_CAMERA_PROBE',), ('off',)),
    'q20_cpufreq': (('Q20_CPUFREQ_MUX',), ('off',)),
    'q20_screenoff': (('Q20_SCREENOFF',), ('off',)),
    'q20_charge': (('Q20_CHARGE',), ('off',)),
    'q20_standby': (('Q20_STANDBY',), ('off',)),
    'q20_modem': (('Q20_MODEM',), ('off',)),
    'kgsl.perprocess': (('KGSL_PER_PROCESS_PAGE_TABLE',), ('0',)),
}
# Switches named by a prefix (module parameters): prefix -> options.
SWITCH_PREFIX_OPTIONS = {'board_q20_display.': ('Q20_FB',), 'kgsl.': ('MSM_KGSL',)}
# Read by board-q20.c, which every Q20 kernel has, or addresses the tools put on the command line.
SWITCH_ALWAYS = ('q20_wdt', 'q20_wdt_max', 'q20_ramcon', 'q20_park')
# One value, or one word of a comma-separated value, that needs an option of its own:
#   (switch, value or word, option, what the option does)
SWITCH_VALUE_OPTIONS = [
    ('q20_touch', 'debug', 'Q20_INPUT_LOG', 'the input event log of the test configuration'),
    ('q20_tpad', 'debug', 'Q20_INPUT_LOG', 'the input event log of the test configuration'),
    ('androidboot.q20.data', 'ram', 'Q20_TMPFS_USER_XATTR', 'user.* attributes on tmpfs, without which Android cannot keep /data on tmpfs'),
    ('androidboot.q20.gfx', 'adreno', 'MSM_KGSL', 'the kgsl device the Adreno driver opens'),
    ('q20_audio', 'dsp', 'Q20_AUDIO_PLAY', 'playback through the audio DSP of the test configuration (adopting its channel)'),
    ('q20_audio', 'play', 'Q20_AUDIO_PLAY', 'playback through the audio DSP of the test configuration (the speaker card)'),
    ('q20_audio_voice', 'on', 'SND_SOC_VOICE', 'the voice driver of the test configuration (q6voice.c, the CS-Voice front end)'),
    ('q20_cam', 'v4l2', 'Q20_CAMERA_CAPTURE', 'camera capture and the V4L2 nodes of the test configuration'),
]


def switch_option_check(words, kcfg):
    """(errors, warnings) for switches of the command line that the kernel configuration kcfg (CONFIG_* -> value) has no code for."""
    errs, warns = [], []

    def have(opt):
        return kcfg.get('CONFIG_' + opt) == 'y'

    for w in words:
        key, _eq, val = w.partition('=')
        if key in SWITCH_OPTIONS:
            opts, inert = SWITCH_OPTIONS[key]
            if val not in inert and not any(have(o) for o in opts):
                errs.append('%s: the kernel has no %s and ignores this switch (build the kernel with it, as q20_android_defconfig is, '
                            'or remove the switch)' % (w, ' or '.join('CONFIG_' + o for o in opts)))
        else:
            pre = [p for p in SWITCH_PREFIX_OPTIONS if key.startswith(p)]
            if pre:
                opts = SWITCH_PREFIX_OPTIONS[pre[0]]
                if not any(have(o) for o in opts):
                    errs.append('%s: the kernel has no %s and ignores this switch' % (w, ' or '.join('CONFIG_' + o for o in opts)))
            elif (key.startswith('q20_') or key.startswith('board_q20_')) and key not in SWITCH_ALWAYS:
                warns.append('%s: make-atags.py does not know which kernel option reads this switch (add it to SWITCH_OPTIONS)' % w)
        for name, want, opt, what in SWITCH_VALUE_OPTIONS:
            if key == name and want in val.split(',') and not have(opt):
                errs.append('%s: %s needs CONFIG_%s (%s), which the kernel does not have' % (w, want, opt, what))
    return errs, warns


def check(blob, opt):
    """(list of errors, list of warnings, summary)"""
    errs, warns = [], []
    tags = decode(blob)
    s = summarize(tags)
    po = opt['phys_offset']
    kend = opt['kernel_end']
    load = opt['load_addr']

    if tags[0][1] != ATAG_CORE:
        errs.append('the first tag is not ATAG_CORE (__vet_atags sets r2 to 0)')
    if s['unknown']:
        warns.append('tags the kernel does not know: ' + ', '.join('0x%08x' % t for t in s['unknown']))
    if not s['banks']:
        errs.append('no ATAG_MEM')

    banks = s['banks']
    for start, size in banks:
        if start % PAGE or size % PAGE or size == 0:
            errs.append('bank 0x%08x+0x%x: not 4 KiB aligned, or size 0' % (start, size))
        if start < po:
            errs.append('bank 0x%08x: below PHYS_OFFSET 0x%08x (3.4 does not filter out such a bank)'
                        % (start, po))
        if start + size > 1 << 32:
            errs.append('bank 0x%08x+0x%x: goes past 4 GiB' % (start, size))
        for m0, m1, kind, name in Q20_RAM_MAP:
            if kind != 'sysram' and overlap(start, start + size, m0, m1):
                errs.append('bank 0x%08x-0x%08x overlaps the reserved region %s (0x%08x-0x%08x)'
                            % (start, start + size - 1, name, m0, m1 - 1))
    srt = sorted(banks)
    if srt != banks:
        warns.append('banks are not in address order (the kernel sorts them, but address order is safer)')
    for (a, asz), (b, _bsz) in zip(srt, srt[1:]):
        if a + asz > b:
            errs.append('banks 0x%08x and 0x%08x overlap' % (a, b))
    if banks and srt[0][0] != po:
        errs.append('the lowest bank does not start at PHYS_OFFSET 0x%08x (0x%08x)' % (po, srt[0][0]))
    if not any(st <= po + 0x4000 and kend <= st + sz for st, sz in banks):
        errs.append('kernel 0x%08x-0x%08x does not lie inside one bank' % (po + 0x4000, kend - 1))

    # The kernel splits a bank that straddles the lowmem limit in two (mmu.c sanity_check_meminfo).
    lowmem_end = po + (VMALLOC_END - VMALLOC_RESERVE - PAGE_OFFSET)
    nsplit = sum(1 for st, sz in banks if st < lowmem_end < st + sz)
    if len(banks) + nsplit > NR_BANKS:
        errs.append('%d banks (+%d split at the lowmem limit) exceed NR_BANKS=%d'
                    % (len(banks), nsplit, NR_BANKS))
    s['lowmem_end'] = lowmem_end
    s['kernel_banks'] = kernel_view_of_banks(banks)

    # command line
    cl = s['cmdline']
    if cl is None:
        warns.append('no ATAG_CMDLINE (CONFIG_CMDLINE="" so the kernel boots with an empty command line)')
        cl = ''
    if len(cl) + 1 > COMMAND_LINE_SIZE:
        errs.append('command line of %d bytes: cut at COMMAND_LINE_SIZE %d' % (len(cl), COMMAND_LINE_SIZE))
    words = cl.split()
    if any(w.startswith('mem=') for w in words):
        warns.append('mem= on the command line replaces all ATAG_MEM (setup.c early_mem)')
    s['ramcon'] = opt.get('ramcon_default')
    for w in words:
        if w.startswith('q20_ramcon='):
            v = w.split('=', 1)[1]
            try:
                if parse_num(v.split('@')[0]) == 0:
                    s['ramcon'] = None
                else:
                    st, sz = parse_size_at(v)
                    s['ramcon'] = (st, sz)
            except AtagError as e:
                errs.append('q20_ramcon: %s' % e)
        if w.startswith('q20_wdt=') and w.split('=', 1)[1] not in ('takeover', 'deadman'):
            errs.append('q20_wdt must be takeover or deadman: %s' % w)
        if w.startswith('q20_wdt_max='):
            try:
                parse_num(w.split('=', 1)[1])
            except AtagError as e:
                errs.append('q20_wdt_max: %s' % e)
        # TrustZone watchdog pet (board-q20-tzwdt.c)
        if w.startswith('q20_tz=') and w.split('=', 1)[1] not in ('pet', 'off'):
            errs.append('q20_tz must be pet or off: %s' % w)
        if w.startswith('q20_sd=') and w.split('=', 1)[1] not in ('on', 'off', 'debug', 'rw', 'rw-debug'):
            errs.append('q20_sd must be one of on, off, debug, rw, rw-debug: %s' % w)
        # board-q20-display.c: off, manual, snap, takeover, reinit, or step names joined with +.
        # The step logo draws the handoff picture. takeover and reinit draw it; takeover,bars and
        # reinit,bars draw the colour bars instead.
        if w.startswith('q20_fb='):
            _v = w.split('=', 1)[1]
            _steps = ('snap', 'clk', 'smmu', 'smmu-ro', 'dsi', 'mdp', 'mdp-reset', 'bars', 'logo', 'frame', 'rddpm', 'id',
                      'window', 'reset', 'panel-init', 'sleepout', 'dispon', 'fb', 'auto', 'noauto')
            if (_v not in ('off', 'manual', 'takeover', 'reinit', 'takeover,bars', 'reinit,bars')
                    and not (_v and all(x in _steps for x in _v.split('+')))):
                errs.append('q20_fb must be off, manual, takeover, reinit, takeover,bars, reinit,bars or step names '
                            'joined with +: %s' % w)
        # board-q20-gpu.c: off, probe, kgsl, manual, manual-kgsl, or step names joined with +.
        if w.startswith('q20_gpu='):
            _v = w.split('=', 1)[1]
            _gsteps = ('found', 'bus', 'core', 'power', 'reset', 'id', 'smmu', 'register')
            if _v not in ('off', 'probe', 'kgsl', 'manual', 'manual-kgsl') and not (_v and all(x in _gsteps for x in _v.split('+'))):
                errs.append('q20_gpu must be off, probe, kgsl, manual, manual-kgsl or step names joined with +: %s' % w)
        # The graphics path switch of init.classic.rc. With any other value no action of the rc matches:
        # Android comes up as with sw, but the per-path properties (ro.config.avoid_gfx_accel,
        # ro.zygote.disable_gl_preload) are not set.
        if w.startswith('androidboot.q20.gfx=') and w.split('=', 1)[1] not in ('sw', 'sw-ion', 'adreno'):
            errs.append('androidboot.q20.gfx must be one of sw, sw-ion, adreno: %s' % w)
        # GPU core clock: 128 (default, PLL8 1/3) or 192 (PLL8 1/2; the kernel accepts it only when
        # VDD_DIG is 1.05 V or higher).
        if w.startswith('q20_gpu_mhz=') and w.split('=', 1)[1] not in ('128', '192'):
            errs.append('q20_gpu_mhz must be 128 or 192 (200 and 266, which need PLL2, are not accepted): %s' % w)
        # board-q20-batt.c. The charge limits (4350 mV, 1250 mA, 6-53 degrees C) are kernel constants;
        # nothing on the command line changes them. When q20_chg is guard or stock, adc is required
        # below (after the loop).
        if w.startswith('q20_batt='):
            _v = w.split('=', 1)[1].split(',')
            if (_v[0] not in ('off', 'on') or (_v[0] == 'off' and len(_v) > 1)
                    or not all(x in ('rt', 'adc', 'debug')
                               or (x.startswith('poll=') and x[5:].isdigit() and 2 <= int(x[5:]) <= 120)
                               for x in _v[1:])):
                errs.append('q20_batt must be off or on[,rt][,adc][,debug][,poll=2..120]: %s' % w)
        if w.startswith('q20_thermal='):
            _v = w.split('=', 1)[1].split(',')
            if _v[0] not in ('off', 'ro', 'on') or not all(x == 'fuse' for x in _v[1:]):
                errs.append('q20_thermal must be off, ro or on (only ,fuse may follow): %s' % w)
        if w.startswith('q20_tsens_cal='):
            _v = w.split('=', 1)[1].split(',')
            try:
                _ok = len(_v) == 5 and all(1 <= int(x, 0) <= 254 for x in _v)
            except ValueError:
                _ok = False
            if not _ok:
                errs.append('q20_tsens_cal must be five bytes of 1..254 joined with commas: %s' % w)
        if w.startswith('q20_chg=') and w.split('=', 1)[1] not in ('leave', 'guard', 'stock'):
            errs.append('q20_chg must be one of leave, guard, stock: %s' % w)
        # board-q20-vib.c. Only voltages in the BB10 range (2.5-3.0 V).
        if w.startswith('q20_vib='):
            _v = w.split('=', 1)[1].split(',')
            if (_v[0] not in ('off', 'on') or (_v[0] == 'off' and len(_v) > 1)
                    or not all(x.startswith('mv=') and x[3:].isdigit() and 2500 <= int(x[3:]) <= 3000
                               for x in _v[1:])):
                errs.append('q20_vib must be off or on[,mv=2500..3000]: %s' % w)
        # board-q20-sensors.c, board-q20-sensor-chips.c.
        if w.startswith('q20_sensors='):
            _v = w.split('=', 1)[1].split(',')

            def _axes_ok(m):
                _l = m.replace('-', '').replace('+', '')
                return len(_l) == 3 and sorted(_l) == ['x', 'y', 'z']

            def _word_ok(x, mode):
                if x == 'nohall' or (x.startswith('hz=') and x[3:].isdigit() and 10000 <= int(x[3:]) <= 400000):
                    return True
                if mode == 'probe':
                    return x == 'wake'
                return (x in ('noaccel', 'nogyro', 'nomag', 'nolight')
                        or (x[:3] in ('ax=', 'gx=', 'mx=') and _axes_ok(x[3:]))
                        or (x.startswith('psn=') and x[4:].isdigit() and 1 <= int(x[4:]) <= 4095)
                        or (x.startswith('psf=') and x[4:].isdigit() and 0 <= int(x[4:]) <= 4094))
            _psn = [int(x[4:]) for x in _v[1:] if x.startswith('psn=') and x[4:].isdigit()]
            _psf = [int(x[4:]) for x in _v[1:] if x.startswith('psf=') and x[4:].isdigit()]
            if (_v[0] not in ('off', 'probe', 'on') or (_v[0] == 'off' and len(_v) > 1)
                    or not all(_word_ok(x, _v[0]) for x in _v[1:])
                    or (_psn and _psf and _psf[-1] >= _psn[-1]) or bool(_psn) != bool(_psf)):
                errs.append('q20_sensors must be off, probe[,hz=10000..400000][,nohall][,wake] or '
                            'on[,hz=..][,nohall][,noaccel][,nogyro][,nomag][,nolight][,ax=|gx=|mx=<such as -yx-z>]'
                            '[,psn=<1..4095>,psf=<below psn>]: %s' % w)
        if w.startswith('kgsl.mmutype=') and w.split('=', 1)[1] != 'gpummu':
            errs.append('kgsl.mmutype must be gpummu (this board has no IOMMU driver): %s' % w)
        if w.startswith('q20_tz_period='):
            v = w.split('=', 1)[1]
            if not v.isdigit() or not 10 <= int(v) <= 480:
                errs.append('q20_tz_period must be 10..480 (seconds, decimal): %s' % w)
        if w.startswith('q20_park='):
            try:
                s['park'] = parse_num(w.split('=', 1)[1])      # the kernel uses the last one
            except AtagError as e:
                errs.append('q20_park: %s' % e)
    # Charge control only while the battery temperature (adc) is read. The kernel refuses too, but this
    # stops it before a boot bundle is made.
    _chg = [w.split('=', 1)[1] for w in words if w.startswith('q20_chg=')]
    _batt = [w.split('=', 1)[1].split(',') for w in words if w.startswith('q20_batt=')]
    if _chg and _chg[-1] in ('guard', 'stock'):
        if not _batt or _batt[-1][0] != 'on' or 'adc' not in _batt[-1]:
            errs.append('q20_chg=%s needs q20_batt=on,...,adc (no charge control without the battery temperature)' % _chg[-1])
        elif _chg[-1] == 'stock' and 'rt' not in _batt[-1]:
            errs.append('q20_chg=stock needs q20_batt=on,rt,adc (no stock charge control without the charger status bits)')
        else:
            warns.append('q20_chg=%s: writes charger registers (0x204 bit 1%s). Use it only after the read-only values have been checked on the device'
                         % (_chg[-1], ', 0x205, 0x220' if _chg[-1] == 'stock' else ''))
    # q20_charge=on (patch 0107): the supervisor needs the charger status bits and the battery temperature, and is the
    # only charge controller.
    _chgon = [w.split('=', 1)[1] for w in words if w.startswith('q20_charge=')]
    if _chgon and _chgon[-1] not in ('on', 'off'):
        errs.append('q20_charge must be on or off: q20_charge=%s' % _chgon[-1])
    elif _chgon and _chgon[-1] == 'on':
        if not _batt or _batt[-1][0] != 'on' or 'rt' not in _batt[-1] or 'adc' not in _batt[-1]:
            errs.append('q20_charge=on needs q20_batt=on,rt,adc (the charger status bits and the battery temperature)')
        elif _chg and _chg[-1] != 'leave':
            errs.append('q20_charge=on needs q20_chg=leave (one charge controller), not q20_chg=%s' % _chg[-1])
        else:
            warns.append("q20_charge=on: writes PMIC 0x216 bit 7, 0x213 and 0x205 (BB10's start and stop of a charge, its 425/1075 mA). Watch the first charge")
    # q20_standby= (patches 0108, 0115): its parts, and the blank signal of q20_screenoff=on.  The first patch 0108 had a
    # third part, gpu (the GFX3D branch off while kgsl idles); it is gone, and the kernel ignores a value that names it.
    _sb = [w.split('=', 1)[1] for w in words if w.startswith('q20_standby=')]
    if _sb and _sb[-1] != 'off':
        _parts = ['panel', 'mmfab'] if _sb[-1] == 'on' else _sb[-1].split(',')
        if 'gpu' in _parts:
            errs.append('q20_standby=%s: the gpu part is gone (the phone hung the GPU with it); the kernel would ignore the whole '
                        'value. Use panel, mmfab or both' % _sb[-1])
        elif not _parts or any(x not in ('panel', 'mmfab') for x in _parts):
            errs.append('q20_standby must be off, on, or a list of panel,mmfab: q20_standby=%s' % _sb[-1])
        else:
            _so = [w.split('=', 1)[1] for w in words if w.startswith('q20_screenoff=')]
            if not _so or _so[-1] != 'on':
                errs.append('q20_standby=%s needs q20_screenoff=on (the blank signal)' % _sb[-1])
            if 'mmfab' in _parts and not any(w.startswith('q20_mmfab=') for w in words):
                warns.append('q20_standby with mmfab: without q20_mmfab= there is no fabric request to release; that part switches itself off')
    # q20_modem= (patches 0116, 0118): off, cntl (the QMUX control channels as /dev/smdcntl0-9), data (and the packet data path,
    # the A2 BAM taken over at the first "up" of rmnet0) or dataearly (taken over at arch_initcall).
    _md = [w.split('=', 1)[1] for w in words if w.startswith('q20_modem=')]
    if _md and _md[-1] not in ('off', 'cntl', 'data', 'dataearly'):
        errs.append('q20_modem must be off, cntl, data or dataearly: q20_modem=%s' % _md[-1])
    # q20_audio_voice= (patches 0125-0128): on or off; on acts only together with q20_audio=play (the sound card), the kernel
    # takes the last word of each.
    _vo = [w.split('=', 1)[1] for w in words if w.startswith('q20_audio_voice=')]
    if _vo and _vo[-1] not in ('on', 'off'):
        errs.append('q20_audio_voice must be on or off: q20_audio_voice=%s' % _vo[-1])
    elif _vo and _vo[-1] == 'on':
        _au = [w.split('=', 1)[1] for w in words if w.startswith('q20_audio=')]
        if not _au or _au[-1].split(',')[0] != 'play':
            errs.append('q20_audio_voice=on needs q20_audio=play (the sound card with the CS-Voice front end): %s'
                        % ('q20_audio=' + _au[-1] if _au else 'no q20_audio='))
    if opt.get('kernel_cfg') is not None:
        e, w = switch_option_check(words, opt['kernel_cfg'])
        errs.extend(e)
        warns.extend(w)
        # q20_android_defconfig builds in no initramfs: its /init is the Android ramdisk's.
        if not opt['kernel_cfg'].get('CONFIG_INITRAMFS_SOURCE') and s['initrd'] is None \
                and not any(w.startswith('root=') for w in words):
            errs.append('the kernel has no built-in initramfs (CONFIG_INITRAMFS_SOURCE is empty) and the list has no ramdisk '
                        '(ATAG_INITRD2): the kernel would find no /init and stop. Give the Android ramdisk (--initrd-file; '
                        'BB2DROID_BUNDLE_RAMDISK for make-boot-bundle.sh)')
    s['breadcrumb'] = opt.get('breadcrumb')
    tzw = [w for w in words if w.startswith('q20_tz=')]
    s['tz_off'] = bool(tzw) and tzw[-1] == 'q20_tz=off'
    if opt.get('tz_wdt') and not s['tz_off'] and s.get('park') is None:
        warns.append('the kernel has CONFIG_Q20_TZ_WDT but the command line has no q20_park=: the TrustZone '
                     'watchdog is not petted (reset about 580 s after the last stock pet)')

    def check_trace_region(label, st, sz):
        if st % PAGE or sz % PAGE:
            errs.append('%s 0x%08x+0x%x: not 4 KiB aligned' % (label, st, sz))
        inside = [b for b in banks if b[0] <= st and st + sz <= b[0] + b[1]]
        touching = [b for b in banks if overlap(st, st + sz, b[0], b[0] + b[1])]
        if touching and not inside:
            errs.append('%s 0x%08x+0x%x straddles a bank boundary' % (label, st, sz))
        if inside:
            warns.append('%s 0x%08x is inside a Linux bank (after a reset BB10 may reuse that RAM)'
                         % (label, st))
            if overlap(st, st + sz, po, kend):
                errs.append('%s 0x%08x+0x%x overlaps the kernel 0x%08x-0x%08x' % (label, st, sz, po, kend - 1))
        for f0, f1, name in Q20_FORBIDDEN:
            if overlap(st, st + sz, f0, f1):
                errs.append('%s 0x%08x+0x%x overlaps the forbidden region %s (0x%08x-0x%08x)'
                            % (label, st, sz, name, f0, f1 - 1))
        for m0, m1, kind, name in Q20_RAM_MAP:
            if kind == 'keep' and overlap(st, st + sz, m0, m1):
                errs.append('%s 0x%08x+0x%x overlaps the reserved region %s (0x%08x-0x%08x)'
                            % (label, st, sz, name, m0, m1 - 1))
        if not any(m0 <= st and st + sz <= m1 for m0, m1, _k, _n in Q20_RAM_MAP):
            errs.append('%s 0x%08x+0x%x does not lie inside one region of the RAM map' % (label, st, sz))
        # Same condition as the kernel's run-time checks (board-q20.c q20_ramcon_allowed, q20_map_breadcrumb):
        # inside a bank, or inside the preserved-memory free space (the trace window).
        in_window = Q20_PMEM_FREE[0] <= st and st + sz <= Q20_PMEM_FREE[1]
        if not inside and not in_window and not touching:
            errs.append('%s 0x%08x+0x%x is neither inside the trace window 0x%08x-0x%08x nor inside a bank (the kernel refuses it)'
                        % (label, st, sz, Q20_PMEM_FREE[0], Q20_PMEM_FREE[1] - 1))
        return in_window

    rc_win = bc_win = False
    if s['ramcon']:
        rc_win = check_trace_region('ram_console', *s['ramcon'])
    if s['breadcrumb'] is not None:
        bc_win = check_trace_region('breadcrumb', s['breadcrumb'], PAGE)
        if any(overlap(s['breadcrumb'], s['breadcrumb'] + PAGE, b[0], b[0] + b[1]) for b in banks):
            errs.append('breadcrumb page 0x%08x is inside a Linux bank (q20_breadcrumb.h: it must be outside ATAG_MEM)'
                        % s['breadcrumb'])
        if s['ramcon'] and overlap(s['breadcrumb'], s['breadcrumb'] + PAGE,
                                   s['ramcon'][0], s['ramcon'][0] + s['ramcon'][1]):
            errs.append('the breadcrumb page and ram_console overlap')

    # q20_park= (the park page of the parked core; the Q20Z block is at +0x400). Same condition as the
    # kernel's run-time check (board-q20-tzwdt.c q20_tz_block_init): 4 KiB aligned, inside the trace window,
    # outside the banks. It must also not overlap the other pages the kernel uses.
    if s.get('park') is not None:
        pk = s['park']
        if pk % PAGE:
            errs.append('q20_park 0x%08x: not 4 KiB aligned (the kernel refuses it)' % pk)
        if not (Q20_PMEM_FREE[0] <= pk and pk + PAGE <= Q20_PMEM_FREE[1]):
            errs.append('q20_park 0x%08x is not inside the trace window 0x%08x-0x%08x (the kernel refuses it)'
                        % (pk, Q20_PMEM_FREE[0], Q20_PMEM_FREE[1] - 1))
        if any(overlap(pk, pk + PAGE, b[0], b[0] + b[1]) for b in banks):
            errs.append('q20_park 0x%08x is inside a Linux bank (the kernel refuses it)' % pk)
        if s['ramcon'] and overlap(pk, pk + PAGE, s['ramcon'][0], s['ramcon'][0] + s['ramcon'][1]):
            errs.append('q20_park 0x%08x overlaps ram_console' % pk)
        if s['breadcrumb'] is not None and overlap(pk, pk + PAGE, s['breadcrumb'], s['breadcrumb'] + PAGE):
            errs.append('q20_park 0x%08x overlaps the breadcrumb page' % pk)
        to = opt.get('trace_object')
        if to is not None and overlap(pk, pk + PAGE, to, to + TRACE_OBJ_SIZE):
            errs.append('q20_park 0x%08x is inside the trace object 0x%08x-0x%08x' % (pk, to, to + TRACE_OBJ_SIZE - 1))

    # Does it agree with the layout of the object bb2droid_trace? Without --trace-object the object address is
    # computed back from the breadcrumb page.
    s['object'] = None
    obj = opt.get('trace_object')
    explicit = obj is not None
    if obj is None and bc_win:
        obj = s['breadcrumb'] - TRACE_OBJ_CRUMB[0]
    if obj is not None:
        say = errs
        try:
            lay = trace_object_layout(obj)
        except AtagError as e:
            say.append('trace object: %s' % e)
            lay = None
        if lay:
            s['object'] = lay
            if s['breadcrumb'] is not None and s['breadcrumb'] != lay['crumb']:
                say.append('breadcrumb page 0x%08x is not at object 0x%08x +0x%x (0x%08x)'
                           % (s['breadcrumb'], obj, TRACE_OBJ_CRUMB[0], lay['crumb']))
            if s['ramcon'] and (rc_win or explicit) and s['ramcon'] != lay['ramcon']:
                say.append('ram_console 0x%x@0x%08x differs from the layout of the object 0x%08x (0x%x@0x%08x)'
                           % (s['ramcon'][1], s['ramcon'][0], obj, lay['ramcon'][1], lay['ramcon'][0]))

    # Does the zImage that will really be loaded point at the same breadcrumb page?
    zb = opt.get('zimage_block')
    s['zimage_block'] = zb
    if zb:
        if not zb['intact']:
            errs.append('the breadcrumb block of the zImage is corrupt (address 0x%08x, complement 0x%08x). The decompressor writes no breadcrumbs'
                        % (zb['addr'], zb['inv']))
        elif s['breadcrumb'] is not None and zb['addr'] != s['breadcrumb']:
            errs.append('the breadcrumb address 0x%08x of the zImage differs from the 0x%08x this list assumes '
                        '(make them agree with patch-crumb-addr.py set)' % (zb['addr'], s['breadcrumb']))
        elif crumb_addr_errors(zb['addr']):
            errs.extend('breadcrumb address of the zImage ' + e for e in crumb_addr_errors(zb['addr']))

    # the place of the ATAG list itself
    end = load + len(blob)
    if load % 4:
        errs.append('ATAG address 0x%08x is not 4-byte aligned (__vet_atags)' % load)
    if not any(st <= load and end <= st + sz for st, sz in banks[:1] if st == po) and banks:
        if not (po <= load and end <= srt[0][0] + srt[0][1]):
            errs.append('ATAG 0x%08x-0x%08x is not inside the first bank (it is read through phys_to_virt)' % (load, end - 1))
    if load - po >= lowmem_end - po:
        errs.append('the ATAG address is outside lowmem')
    if overlap(load, end, po + 0x4000, kend):
        errs.append('ATAG 0x%08x-0x%08x overlaps the page tables and kernel 0x%08x-0x%08x'
                    % (load, end - 1, po + 0x4000, kend - 1))
    if len(blob) > BOOT_PARAMS_SIZE:
        warns.append('ATAG of %d bytes exceeds %d (only the /proc/atags copy is cut)' % (len(blob), BOOT_PARAMS_SIZE))
    z = opt.get('zimage')
    if z:
        z0, z1 = z[0], z[0] + z[1]
        if overlap(load, end, z0, z1):
            errs.append('the ATAG list and the zImage load range overlap')
        if not any(st <= z0 and z1 <= st + sz for st, sz in banks):
            errs.append('zImage 0x%08x-0x%08x does not lie inside one bank' % (z0, z1 - 1))
        if z0 < kend:
            warns.append('zImage 0x%08x is below the end of the decompressed kernel 0x%08x (the decompressor relocates itself)' % (z0, kend))
    if s['initrd']:
        i0, i1 = s['initrd'][0], s['initrd'][0] + s['initrd'][1]
        if not any(st <= i0 and i1 <= st + sz for st, sz in banks):
            errs.append('initrd 0x%08x-0x%08x does not lie inside one bank (init.c line 475 discards it)' % (i0, i1 - 1))
        if overlap(i0, i1, po, kend):
            errs.append('the initrd overlaps the kernel')
        if overlap(i0, i1, load, end) or (z and overlap(i0, i1, z[0], z[0] + z[1])):
            errs.append('the initrd overlaps the ATAG list or the zImage')
        zw = opt.get('zimage_work')
        if zw and not (z and overlap(i0, i1, z[0], z[0] + z[1])) and overlap(i0, i1, zw[0], zw[0] + zw[1]):
            errs.append('initrd 0x%08x-0x%08x overlaps the work area of the decompressor (bss, stack and malloc after the zImage, up to 0x%08x)'
                        % (i0, i1 - 1, zw[0] + zw[1] - 1))
        if i0 >= lowmem_end or i1 > lowmem_end:
            errs.append('the initrd is outside lowmem (the kernel reads it through phys_to_virt)')
        if i0 % 0x1000:
            errs.append('initrd start 0x%08x is not 4 KiB aligned (free_initrd_mem gives it back page by page)' % i0)
        if s['initrd'][1] == 0:
            errs.append('the initrd size is 0')
    return errs, warns, s


def dump_text(blob, opt, errs, warns, s):
    L = []
    L.append('# Q20 ATAG list (make-atags.py)')
    L.append('size %d bytes, sha256 %s' % (len(blob), hashlib.sha256(blob).hexdigest()))
    L.append('physical load address 0x%08x (r2), end 0x%08x' % (opt['load_addr'], opt['load_addr'] + len(blob) - 1))
    L.append('r0 = 0, r1 = %d (0x%x, MACH_TYPE_BB_CLASSIC), r2 = 0x%08x'
             % (MACH_TYPE_BB_CLASSIC, MACH_TYPE_BB_CLASSIC, opt['load_addr']))
    L.append('PHYS_OFFSET 0x%08x, kernel end 0x%08x, lowmem end (estimate) 0x%08x'
             % (opt['phys_offset'], opt['kernel_end'], s['lowmem_end']))
    L.append('')
    L.append('## Tags')
    for off, tag, size, f in decode(blob):
        name = TAG_NAMES.get(tag, '0x%08x' % tag)
        if tag == ATAG_MEM:
            d = 'start 0x%08x size 0x%08x (%.2f MiB, end 0x%08x)' % (
                f['start'], f['size'], f['size'] / MIB, f['start'] + f['size'] - 1)
        elif tag == ATAG_INITRD2:
            d = 'start 0x%08x size 0x%x' % (f['start'], f['size'])
        elif tag == ATAG_CMDLINE:
            d = '"%s" (%d bytes)' % (f['cmdline'], len(f['cmdline']))
        elif tag == ATAG_CORE and f:
            d = 'flags 0x%x pagesize %d rootdev 0x%x' % (f['flags'], f['pagesize'], f['rootdev'])
        else:
            d = f.get('raw', '')
        L.append('+0x%03x  %-13s %2d words  %s' % (off, name, size, d))
    L.append('')
    L.append('## Banks the kernel will accept (after arm_add_memory)')
    total = 0
    for st, sz in s['kernel_banks']:
        L.append('0x%08x-0x%08x  %8.2f MiB' % (st, st + sz - 1, sz / MIB))
        total += sz
    L.append('total %.2f MiB' % (total / MIB))
    L.append('')
    L.append('## Trace regions')
    if s.get('object'):
        o = s['object']
        L.append('object bb2droid_trace: 0x%08x-0x%08x%s' % (o['object'], o['object'] + TRACE_OBJ_SIZE - 1,
                 '' if o['object'] == TRACE_OBJ_DEFAULT else '  (differs from the default 0x%08x: the zImage must be fixed too)' % TRACE_OBJ_DEFAULT))
    if s.get('zimage_block'):
        zb = s['zimage_block']
        L.append('breadcrumb block of the zImage: +0x%x, address 0x%08x, build default 0x%08x'
                 % (zb['offset'], zb['addr'], zb['default']))
    L.append('breadcrumb page: %s' % ('0x%08x (4 KiB)' % s['breadcrumb'] if s['breadcrumb'] is not None else 'not checked (no --kernel-config)'))
    L.append('ram_console: %s' % ('0x%08x-0x%08x (%d KiB)' % (s['ramcon'][0], s['ramcon'][0] + s['ramcon'][1] - 1, s['ramcon'][1] // 1024) if s['ramcon'] else 'none, or not checked'))
    if s.get('park') is not None:
        L.append('park page of the parked core (q20_park): 0x%08x (4 KiB). Q20Z block 0x%08x-0x%08x. Must equal --park-base of the loader%s'
                 % (s['park'], s['park'] + 0x400, s['park'] + 0x47f, ' (q20_tz=off: the kernel does not pet and only clears the H slot of the block)' if s.get('tz_off') else ''))
    if s['initrd']:
        L.append('')
        L.append('## Ramdisk (ATAG_INITRD2)')
        L.append('place: 0x%08x-0x%08x (%d bytes)' % (s['initrd'][0], s['initrd'][0] + s['initrd'][1] - 1, s['initrd'][1]))
        f = opt.get('initrd_file')
        if f:
            L.append('file: %s' % f['path'])
            L.append('sha256: %s%s' % (f['sha256'], '' if f['gzip'] else '  (no gzip header: check RD_* in the kernel configuration)'))
            L.append('loader segment: --seg 0x%08x:%s  (add this file to the boot bundle in the same order)' % (s['initrd'][0], f['path']))
        else:
            L.append('file: not given (--initrd-file). The loader must place a segment of the same address and size')
        zw = opt.get('zimage_work')
        if zw:
            L.append('end of the decompressor work area: 0x%08x' % (zw[0] + zw[1] - 1))
    L.append('')
    L.append('## Checks')
    for e in errs:
        L.append('error: ' + e)
    for w in warns:
        L.append('warning: ' + w)
    if not errs and not warns:
        L.append('no problems')
    L.append('')
    L.append('## Hex')
    for i in range(0, len(blob), 16):
        chunk = blob[i:i + 16]
        L.append('%04x  %-47s  %s' % (i, ' '.join('%02x' % c for c in chunk),
                                      ''.join(chr(c) if 32 <= c < 127 else '.' for c in chunk)))
    return '\n'.join(L) + '\n'


# ---------------------------------------------------------------- commands

def read_kv(path):
    d = {}
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.strip()
            if '=' in line and not line.startswith('#'):
                k, v = line.split('=', 1)
                d[k] = v.strip('"')
    return d


def options_from(args, cfg):
    def pick(name, default=None):
        v = getattr(args, name, None)
        if v is None or v == []:
            v = cfg.get(name, default)
        return v

    opt = {}
    phys_offset = pick('phys_offset')
    kernel_end = pick('kernel_end')
    bi = pick('build_info')
    if bi:
        kv = read_kv(bi)
        if phys_offset is None and 'phys_offset' in kv:
            phys_offset = kv['phys_offset']
        if kernel_end is None and 'sym__end' in kv:
            po = parse_num(phys_offset if phys_offset is not None else '0x90000000')
            kernel_end = parse_num(kv['sym__end']) - PAGE_OFFSET + po
    opt['phys_offset'] = parse_num(phys_offset) if phys_offset is not None else 0x90000000
    # Without evidence, assume a generous 32 MiB.
    opt['kernel_end'] = parse_num(kernel_end) if kernel_end is not None else opt['phys_offset'] + 32 * MIB
    load = pick('load_addr')
    opt['load_addr'] = parse_num(load) if load is not None else opt['phys_offset'] + 0x100
    kc = pick('kernel_config')
    opt['breadcrumb'] = None
    opt['ramcon_default'] = None
    opt['tz_wdt'] = False
    opt['kernel_cfg'] = None
    if kc:
        kv = read_kv(kc)
        opt['kernel_cfg'] = kv
        opt['tz_wdt'] = kv.get('CONFIG_Q20_TZ_WDT') == 'y'
        if kv.get('CONFIG_Q20_BREADCRUMB') == 'y':
            opt['breadcrumb'] = parse_num(kv['CONFIG_Q20_BREADCRUMB_PHYS'])
        if 'CONFIG_Q20_RAM_CONSOLE_PHYS' in kv:
            opt['ramcon_default'] = (parse_num(kv['CONFIG_Q20_RAM_CONSOLE_PHYS']),
                                     parse_num(kv['CONFIG_Q20_RAM_CONSOLE_SIZE']))
    bc = pick('breadcrumb')
    if bc is not None:
        opt['breadcrumb'] = parse_num(bc)
    to = pick('trace_object')
    opt['trace_object'] = None
    if to is not None:
        opt['trace_object'] = parse_num(to)
        crumb = trace_object_layout(opt['trace_object'])['crumb']
        if bc is not None and parse_num(bc) != crumb:
            raise AtagError('--breadcrumb 0x%08x and --trace-object 0x%08x (+0x%x = 0x%08x) disagree'
                            % (parse_num(bc), opt['trace_object'], TRACE_OBJ_CRUMB[0], crumb))
        opt['breadcrumb'] = crumb
    zf = pick('zimage_file')
    zsize = None
    opt['zimage_block'] = None
    if zf:
        with open(zf, 'rb') as f:
            zblob = f.read()
        zsize = len(zblob)
        opt['zimage_block'] = zimage_crumb_block(zblob)
    z = pick('zimage')
    opt['zimage'] = None
    if z:
        parts = z.split(',', 1) if isinstance(z, str) else list(z)
        if len(parts) == 1:
            if zsize is None:
                raise AtagError('--zimage has no size (give ADDR,SIZE or add --zimage-file)')
            parts.append(zsize)
        opt['zimage'] = (parse_num(parts[0]), parse_num(parts[1]))
    # What the decompressor uses after the zImage: bss (up to _end) + 4 KiB stack + 64 KiB malloc.
    opt['zimage_work'] = None
    if opt['zimage']:
        zend = opt['zimage'][1]
        if bi and 'zsym__end' in read_kv(bi):
            zend = max(zend, parse_num(read_kv(bi)['zsym__end']))
        else:
            zend += 0x10000         # without _end, allow a generous 64 KiB for bss
        opt['zimage_work'] = (opt['zimage'][0], ((zend + 7) & ~7) + 0x1000 + 0x10000)
    return opt, pick


def set_ramcon(cmdline, ramcon):
    """Replace the q20_ramcon= word of the command line with (start, size). Append it if absent."""
    tok = 'q20_ramcon=0x%x@0x%08X' % (ramcon[1], ramcon[0])
    words = (cmdline or '').split()
    if any(w.startswith('q20_ramcon=') for w in words):
        words = [tok if w.startswith('q20_ramcon=') else w for w in words]
    else:
        words.append(tok)
    return ' '.join(words)


def cmd_build(args):
    cfg = {}
    if args.config:
        with open(args.config, encoding='utf-8') as f:
            cfg = json.load(f)
        base = os.path.dirname(os.path.abspath(args.config))
        for k in ('build_info', 'kernel_config', 'zimage_file', 'initrd_file'):
            if cfg.get(k) and not os.path.isabs(cfg[k]):
                cfg[k] = os.path.join(base, cfg[k])
    opt, pick = options_from(args, cfg)
    mem = pick('mem', [])
    if mem:
        banks = [parse_size_at(m) for m in mem]
    else:
        ex = [parse_range(e) for e in pick('exclude', [])]
        banks = auto_banks(opt['phys_offset'], ex)
    cmdline = pick('cmdline')
    if opt['trace_object'] is not None:
        cmdline = set_ramcon(cmdline, trace_object_layout(opt['trace_object'])['ramcon'])
    initrd = pick('initrd')
    ifile = pick('initrd_file')
    opt['initrd_file'] = None
    if ifile and not initrd:
        raise AtagError('--initrd-file needs an address to place it at (--initrd START)')
    if initrd:
        parts = [p.strip() for p in initrd.split(',')] if isinstance(initrd, str) else list(initrd)
        if len(parts) not in (1, 2):
            raise AtagError('--initrd is "START" or "START,SIZE": %r' % (initrd,))
        if ifile:
            with open(ifile, 'rb') as f:
                idata = f.read()
            if len(parts) == 2 and parse_num(parts[1]) != len(idata):
                raise AtagError('size %s in --initrd differs from the size of %s, %d' % (parts[1], ifile, len(idata)))
            parts = [parts[0], len(idata)]
            opt['initrd_file'] = {'path': ifile, 'size': len(idata), 'sha256': hashlib.sha256(idata).hexdigest(),
                                  'gzip': idata[:2] == b'\x1f\x8b'}
        elif len(parts) == 1:
            raise AtagError('--initrd has no size (give START,SIZE or add --initrd-file)')
        initrd = (parse_num(parts[0]), parse_num(parts[1]))
    for st, sz in banks:
        if st > 0xffffffff or sz > 0xffffffff:
            raise AtagError('bank 0x%x+0x%x: does not fit in 32 bits' % (st, sz))
    blob = encode(banks, cmdline, initrd, core_empty=bool(pick('core_empty', False)))
    errs, warns, s = check(blob, opt)
    text = dump_text(blob, opt, errs, warns, s)
    if args.dump:
        with open(args.dump, 'w', encoding='utf-8') as f:
            f.write(text)
    if not args.quiet:
        sys.stdout.write(text)
    if errs and not args.force:
        sys.stderr.write('%s not written because of errors (force with --force).\n' % args.output)
        return 1
    with open(args.output, 'wb') as f:
        f.write(blob)
    return 0


def cmd_parse(args):
    with open(args.file, 'rb') as f:
        blob = f.read()
    # Ignore trailing garbage: look only as far as ATAG_NONE.
    tags = decode(blob)
    blob = blob[:tags[-1][0] + 8]
    opt, _ = options_from(args, {})
    errs, warns, s = check(blob, opt)
    sys.stdout.write(dump_text(blob, opt, errs, warns, s))
    return 1 if errs else 0


def cmd_selftest(_args):
    n = 0

    def ok(cond, what):
        nonlocal n
        n += 1
        if not cond:
            raise SystemExit('selftest failed: ' + what)

    # 1. Built-in map: covers 0x80000000-0xffffffff without gaps or overlaps.
    ok(Q20_RAM_MAP[0][0] == 0x80000000 and Q20_RAM_MAP[-1][1] == 1 << 32, 'map range')
    for (a0, a1, _k, _n), (b0, _b1, _k2, _n2) in zip(Q20_RAM_MAP, Q20_RAM_MAP[1:]):
        ok(a0 < a1 == b0, 'map continuity 0x%x' % a1)
    # 2. Same boundaries as devices/classic/hardware/memory-map.csv of the repository (only if the file is there).
    csv_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'devices', 'classic', 'hardware',
                            'memory-map.csv')
    if os.path.exists(csv_path):
        import csv
        with open(csv_path, encoding='utf-8') as f:
            rows = list(csv.DictReader(f))
        edges = {parse_num(r['start']) for r in rows} | {parse_num(r['end']) + 1 for r in rows}
        for a0, a1, _k, name in Q20_RAM_MAP:
            ok(a0 in edges and a1 in edges, 'boundary not in the CSV: %s 0x%x-0x%x' % (name, a0, a1))
        for r in rows:
            st, en = parse_num(r['start']), parse_num(r['end']) + 1
            kinds = {k for a0, a1, k, _n in Q20_RAM_MAP if overlap(st, en, a0, a1)}
            is_sysram = r['name'].startswith('sysram')
            ok((kinds == {'sysram'}) == is_sysram, 'kind differs from the CSV: %s' % r['name'])
    # 3. Computed banks: 753M@0x90000000, 1024M@0xc0000000.
    b = auto_banks(0x90000000)
    ok(b == [(0x90000000, 753 * MIB), (0xc0000000, 1024 * MIB)], 'computed banks %r' % (b,))
    b2 = auto_banks(0x90000000, [(0xa0000000, 0xa0100000)])
    ok(b2 == [(0x90000000, 0x10000000), (0xa0100000, 0x1f000000), (0xc0000000, 1024 * MIB)], 'excluded range %r' % (b2,))
    ok(auto_banks(0x80200000)[0] == (0x81d00000, 0x4700000), 'first bank with PHYS_OFFSET 0x80200000')
    # 4. Round trip: build -> read -> same values.
    cases = [
        (b, 'nosmp q20_wdt=deadman q20init.hold=20', None, False),
        (b2, '', (0x94000000, 0x123456), False),
        ([(0x90000000, 0x1000)], None, None, True),
        (b, 'x' * 1023, None, False),
        (b, 'abc', None, False), (b, 'abcd', None, False), (b, 'abcde', None, True),
    ]
    for banks, cl, ird, ce in cases:
        blob = encode(banks, cl, ird, ce)
        ok(len(blob) % 4 == 0, 'word alignment')
        s = summarize(decode(blob))
        ok(s['banks'] == banks and s['cmdline'] == cl and s['initrd'] == ird, 'round trip %r' % (cl,))
        ok((s['core']['size'] == 2) == ce, 'CORE size')
        ok(encode(s['banks'], s['cmdline'], s['initrd'], s['core']['size'] == 2) == blob, 're-encoding')
        size0, tag0 = struct.unpack_from('<II', blob, 0)
        ok(tag0 == ATAG_CORE and size0 in (5, 2), '__vet_atags condition')
    # 5. Known bytes (computed by hand).
    blob = encode([(0x90000000, 0x2f100000)], 'ab', None, False)
    want = struct.pack('<15I', 5, 0x54410001, 0, 4096, 0, 4, 0x54410002, 0x2f100000, 0x90000000,
                       3, 0x54410009, 0x00006261, 0, 0, 0)[:-4]
    ok(blob == want, 'reference bytes')
    # 6. What the checks must catch.
    base = dict(phys_offset=0x90000000, kernel_end=0x90900000, load_addr=0x90000100,
                breadcrumb=0xbfefc000, ramcon_default=(0xbff3b000, 0x40000), zimage=(0x92000000, 0x2b0000))

    def errs_of(banks, cl='nosmp', ird=None, **kw):
        return check(encode(banks, cl, ird), dict(base, **kw))[0]

    ok(errs_of(b) == [], 'error in a good configuration: %r' % errs_of(b))
    ok(check(encode(b, 'nosmp'), base)[1] == [], 'warning in a good configuration: %r' % (check(encode(b, 'nosmp'), base)[1],))
    ok(errs_of([(0x90000000, 0x30000000)]), 'bank overlapping preservedmem')
    ok(errs_of([(0x8fe00000, 0x200000)] + b), 'bank below PHYS_OFFSET')
    ok(errs_of([(0x8d400000, 0x100000)] + b), 'q6_fw bank')
    ok(errs_of(b, 'q20_ramcon=256K@0x8f700000'), 'ram_console on tz')
    ok(errs_of(b, 'q20_ramcon=256K@0xbfff0000'), 'ram_console on ringbuffer')
    ok(errs_of(b, 'q20_ramcon=0x40000@0xbfefc000'), 'ram_console overlapping the breadcrumb page')
    ok(errs_of(b, 'q20_ramcon=256K@0xbf1c0000'), 'ram_console straddling the reset_info/preservedmem boundary')
    ok(errs_of(b, 'q20_ramcon=256K@0xbf180000'), 'ram_console in sysram outside the banks (the kernel refuses it)')
    # Forbidden regions: stock objects (the addresses used before the move to the free space lie here), ramdump descriptor, IMEM
    ok(errs_of(b, 'q20_ramcon=0x40000@0xbfd40000'), 'ram_console inside the stock object core_dump (old address)')
    ok(errs_of(b, breadcrumb=0xbfd00000), 'breadcrumb inside the stock object core_dump (old address)')
    ok(errs_of(b, breadcrumb=0xbf1f7000), 'breadcrumb on the preservedmem TOC')
    ok(errs_of(b, breadcrumb=0xbfefa000), 'breadcrumb on the last page of the stock objects')
    ok(errs_of(b, 'q20_ramcon=4K@0xbffff000'), 'ram_console on the ramdump descriptor')
    ok(errs_of(b, breadcrumb=0xbffff000), 'breadcrumb on the ramdump descriptor')
    ok(errs_of(b, 'q20_ramcon=4K@0x2a03f000'), 'ram_console on IMEM')
    ok(errs_of(b, breadcrumb=0x2a03f000), 'breadcrumb on IMEM')
    # Layout of the object bb2droid_trace
    lay = trace_object_layout(TRACE_OBJ_DEFAULT)
    ok(lay['crumb'] == 0xbfefc000 and lay['ramcon'] == (0xbff3b000, 0x40000), 'default layout %r' % (lay,))
    ok(lay['loader'] == (0xbfefb000, 0x1000) and lay['payload_log'] == (0xbfefd000, 0x3e000), 'default layout %r' % (lay,))
    ok(lay['loader'][0] + lay['loader'][1] == lay['crumb'] and lay['crumb'] + PAGE == lay['payload_log'][0]
       and sum(lay['payload_log']) == lay['ramcon'][0] and sum(lay['ramcon']) == TRACE_OBJ_DEFAULT + TRACE_OBJ_SIZE,
       'the layout does not fill the object without gaps or overlaps')
    ok(Q20_PMEM_STOCK[1] == Q20_PMEM_FREE[0], 'end of the stock objects and start of the free space')
    pm = [(a0, a1) for a0, a1, _k, n in Q20_RAM_MAP if n == 'preservedmem'][0]
    ok(pm == (Q20_PMEM_STOCK[0], Q20_PMEM_FREE[1]), 'preservedmem boundaries')
    ok([(a0, a1) for a0, a1, _k, n in Q20_RAM_MAP if n == 'ramdump'][0] == Q20_FORBIDDEN[1][:2], 'ramdump boundaries')
    for bad in (0xbfefb800, 0xbfefa000, 0xbff78000, 0xbfff7000, 0xbfd00000):
        try:
            trace_object_layout(bad)
            ok(False, 'accepted the bad object address 0x%x' % bad)
        except AtagError:
            ok(True, '')
    ok(trace_object_layout(0xbff77000)['ramcon'] == (0xbffb7000, 0x40000), 'object at the end of the free space')
    ok(crumb_addr_errors(0xbfefc000) == [] and crumb_addr_errors(0xbfff6000) == [], 'breadcrumb inside the window')
    for bad in (0xbfefc004, 0xbfefa000, 0xbfd00000, 0xbf1f7000, 0xbfff7000, 0xbffff000, 0x2a03f000, 0x90000000, 0):
        ok(crumb_addr_errors(bad), 'accepted the bad breadcrumb address 0x%x' % bad)
    moved = 0xbff0b000
    mcl = set_ramcon('nosmp q20_ramcon=0x40000@0xBFF3B000 q20init.hold=20', trace_object_layout(moved)['ramcon'])
    ok(mcl == 'nosmp q20_ramcon=0x40000@0xBFF4B000 q20init.hold=20', 'set_ramcon replace %r' % mcl)
    ok(set_ramcon('nosmp', (0xbff3b000, 0x40000)) == 'nosmp q20_ramcon=0x40000@0xBFF3B000', 'set_ramcon append')
    ok(errs_of(b, mcl, breadcrumb=0xbff0c000, trace_object=moved) == [], 'good configuration with a moved object: %r'
       % errs_of(b, mcl, breadcrumb=0xbff0c000, trace_object=moved))
    ok(errs_of(b, mcl, breadcrumb=0xbff0c000) == [], 'moved object (address computed back)')
    ok(errs_of(b, 'nosmp', breadcrumb=0xbff0c000, trace_object=moved), 'object moved but ram_console at the default')
    ok(errs_of(b, mcl), 'object at the default but only ram_console moved')
    ok(errs_of(b, mcl, breadcrumb=0xbfefc000, trace_object=moved), 'object moved but breadcrumb at the default')
    ok(errs_of(b, breadcrumb=0xbfefb000), 'breadcrumb pointing at the loader page (object +0)')
    # breadcrumb block of the zImage
    def fake_zimage(addr, inv=None, off=0x220, size=0x400):
        z = bytearray(size)
        struct.pack_into('<5I', z, 0x24, ZIMAGE_MAGIC, 0, size, Q20_BC_ZTAG, off)
        struct.pack_into('<4I', z, off, Q20_BC_PARAM_MAGIC, addr, (addr ^ 0xffffffff) if inv is None else inv, 0xbfefc000)
        return bytes(z)

    zb = zimage_crumb_block(fake_zimage(0xbfefc000))
    ok(zb == dict(offset=0x220, addr=0xbfefc000, inv=0x40103fff, default=0xbfefc000, intact=True, window=None),
       'block read %r' % (zb,))
    zw = bytearray(fake_zimage(0xbfefc000))
    struct.pack_into('<4I', zw, 0x200, 0xe30b3000, 0xe34b3fef, 0xe3073000, 0xe34b3fff)   # two movw/movt r3 pairs
    ok(zimage_crumb_block(bytes(zw))['window'] == Q20_PMEM_FREE, 'decompressor window read')
    ok(errs_of(b, zimage_block=zb) == [], 'zImage and list at the same address')
    ok(errs_of(b, zimage_block=zimage_crumb_block(fake_zimage(0xbff0c000))), 'zImage and list at different addresses')
    ok(errs_of(b, zimage_block=zimage_crumb_block(fake_zimage(0xbfefc000, inv=0))), 'corrupt block')
    for bad in (fake_zimage(0xbfefc000)[:0x30], fake_zimage(0xbfefc000) + b'\0' * 4,
                fake_zimage(0xbfefc000).replace(struct.pack('<I', 0x220), struct.pack('<I', 0x3fc)),
                fake_zimage(0xbfefc000).replace(b'Q20P', b'Q20X'),
                fake_zimage(0xbfefc000).replace(b'Q20B', b'\0\0\0\0')):
        try:
            zimage_crumb_block(bad)
            ok(False, 'accepted a bad zImage')
        except AtagError:
            ok(True, '')
    ok(errs_of(b, 'q20_ramcon=1M@0xbf000000') == [], 'ram_console inside a bank is only a warning')
    ok(errs_of(b, 'q20_ramcon=0') == [], 'q20_ramcon=0')
    ok(errs_of(b, breadcrumb=0xa0000000), 'breadcrumb inside a bank')
    ok(errs_of(b, load_addr=0x90008000), 'ATAG on the kernel')
    ok(errs_of(b, load_addr=0x90000102), 'unaligned ATAG')
    ok(errs_of(b, 'x' * 1024), 'long command line')
    ok(errs_of(b, 'q20_wdt=off'), 'bad q20_wdt')
    # q20_park, q20_tz
    tz = dict(trace_object=0xbfefb000)
    ok(errs_of(b, 'nosmp q20_park=0xBFF7B000 q20_tz=pet', **tz) == [], 'good q20_park: %r' % errs_of(b, 'q20_park=0xBFF7B000', **tz))
    ok(errs_of(b, 'q20_park=0xBFF7B100', **tz), 'unaligned q20_park')
    ok(errs_of(b, 'q20_park=0xBFF3B000', **tz), 'q20_park inside ram_console')
    ok(errs_of(b, 'q20_park=0xBFEFC000', **tz), 'q20_park equal to the breadcrumb page')
    ok(errs_of(b, 'q20_park=0xBFF00000', **tz), 'q20_park inside the trace object')
    ok(errs_of(b, 'q20_park=0xBFFF7000', **tz), 'q20_park outside the trace window')
    ok(errs_of(b, 'q20_park=0xA0000000', **tz), 'q20_park inside a bank')
    ok(errs_of(b, 'q20_park=zz', **tz), 'non-numeric q20_park')
    ok(errs_of(b, 'q20_tz=on'), 'bad q20_tz')
    ok(errs_of(b, 'q20_sd=1'), 'bad q20_sd')
    ok(errs_of(b, 'nosmp q20_sd=on') == [] and errs_of(b, 'nosmp q20_sd=off') == [], 'good q20_sd')
    ok(errs_of(b, 'nosmp q20_sd=debug') == [] and errs_of(b, 'nosmp q20_sd=Debug'), 'q20_sd=debug')
    ok(errs_of(b, 'nosmp q20_sd=rw') == [] and errs_of(b, 'nosmp q20_sd=rw-debug') == [], 'q20_sd=rw, rw-debug')
    ok(errs_of(b, 'nosmp q20_sd=RW') and errs_of(b, 'nosmp q20_sd=rw,debug') and errs_of(b, 'nosmp q20_sd=write'), 'bad q20_sd (rw variants)')
    ok(errs_of(b, 'nosmp q20_fb=takeover') == [] and errs_of(b, 'nosmp q20_fb=off') == [] and errs_of(b, 'nosmp q20_fb=reinit') == []
       and errs_of(b, 'nosmp q20_fb=manual') == [] and errs_of(b, 'nosmp q20_fb=snap') == []
       and errs_of(b, 'nosmp q20_fb=clk+smmu-ro+dsi+frame') == [], 'good q20_fb')
    ok(errs_of(b, 'nosmp q20_fb=on') and errs_of(b, 'nosmp q20_fb=') and errs_of(b, 'nosmp q20_fb=clk+bogus'), 'bad q20_fb')
    ok(errs_of(b, 'nosmp q20_fb=takeover,bars') == [] and errs_of(b, 'nosmp q20_fb=reinit,bars') == []
       and errs_of(b, 'nosmp q20_fb=clk+smmu+dsi+mdp+logo+frame+rddpm+fb') == [], 'q20_fb picture (logo) and colour bars (,bars)')
    ok(errs_of(b, 'nosmp q20_fb=takeover,logo') and errs_of(b, 'nosmp q20_fb=bars,takeover')
       and errs_of(b, 'nosmp q20_fb=takeover+bars'), 'bad q20_fb (,bars variants)')
    ok(errs_of(b, 'nosmp q20_gpu=off') == [] and errs_of(b, 'nosmp q20_gpu=probe') == [] and errs_of(b, 'nosmp q20_gpu=kgsl') == []
       and errs_of(b, 'nosmp q20_gpu=manual') == [] and errs_of(b, 'nosmp q20_gpu=manual-kgsl') == []
       and errs_of(b, 'nosmp q20_gpu=found+bus+core') == [] and errs_of(b, 'nosmp q20_gpu=kgsl kgsl.mmutype=gpummu') == [], 'good q20_gpu')
    ok(errs_of(b, 'nosmp q20_gpu=on') and errs_of(b, 'nosmp q20_gpu=') and errs_of(b, 'nosmp q20_gpu=found+pll2')
       and errs_of(b, 'nosmp kgsl.mmutype=iommu'), 'bad q20_gpu or kgsl.mmutype')
    ok(errs_of(b, 'nosmp androidboot.q20.gfx=sw') == [] and errs_of(b, 'nosmp androidboot.q20.gfx=sw-ion') == []
       and errs_of(b, 'nosmp androidboot.q20.gfx=adreno') == [], 'good androidboot.q20.gfx')
    ok(errs_of(b, 'nosmp androidboot.q20.gfx=gpu') and errs_of(b, 'nosmp androidboot.q20.gfx=') and errs_of(b, 'nosmp androidboot.q20.gfx=Adreno'),
       'bad androidboot.q20.gfx')
    ok(errs_of(b, 'nosmp q20_gpu=kgsl q20_gpu_mhz=128') == [] and errs_of(b, 'nosmp q20_gpu=kgsl q20_gpu_mhz=192') == [], 'good q20_gpu_mhz')
    ok(errs_of(b, 'nosmp q20_gpu_mhz=200') and errs_of(b, 'nosmp q20_gpu_mhz=') and errs_of(b, 'nosmp q20_gpu_mhz=192000000')
       and errs_of(b, 'nosmp q20_gpu_mhz=266'), 'bad q20_gpu_mhz')
    # board-q20-batt.c
    ok(errs_of(b, 'nosmp q20_batt=on') == [] and errs_of(b, 'nosmp q20_batt=on,rt,adc') == []
       and errs_of(b, 'nosmp q20_batt=on,rt,debug,poll=30') == [] and errs_of(b, 'nosmp q20_batt=off') == [], 'good q20_batt')
    ok(errs_of(b, 'nosmp q20_batt=ro') and errs_of(b, 'nosmp q20_batt=on,write') and errs_of(b, 'nosmp q20_batt=off,rt')
       and errs_of(b, 'nosmp q20_batt=on,poll=1') and errs_of(b, 'nosmp q20_batt='), 'bad q20_batt')
    ok(errs_of(b, 'nosmp q20_thermal=on') == [] and errs_of(b, 'nosmp q20_thermal=ro,fuse') == []
       and errs_of(b, 'nosmp q20_thermal=off') == [], 'good q20_thermal')
    ok(errs_of(b, 'nosmp q20_thermal=yes') and errs_of(b, 'nosmp q20_thermal=on,enable'), 'bad q20_thermal')
    ok(errs_of(b, 'nosmp q20_tsens_cal=0x80,0x7f,0x81,128,127') == [], 'good q20_tsens_cal')
    ok(errs_of(b, 'nosmp q20_tsens_cal=1,2,3,4') and errs_of(b, 'nosmp q20_tsens_cal=0,1,2,3,4')
       and errs_of(b, 'nosmp q20_tsens_cal=0xff,1,2,3,4') and errs_of(b, 'nosmp q20_tsens_cal=a,b,c,d,e'), 'bad q20_tsens_cal')
    ok(errs_of(b, 'nosmp q20_chg=leave') == [] and errs_of(b, 'nosmp q20_batt=on,rt,adc q20_chg=guard') == []
       and errs_of(b, 'nosmp q20_batt=on,rt,adc q20_chg=stock') == [], 'good q20_chg')
    ok(errs_of(b, 'nosmp q20_chg=guard') and errs_of(b, 'nosmp q20_batt=on,rt q20_chg=stock')
       and errs_of(b, 'nosmp q20_batt=on,adc q20_chg=stock')
       and errs_of(b, 'nosmp q20_batt=on,adc q20_batt=off q20_chg=guard') and errs_of(b, 'nosmp q20_chg=on'),
       'q20_chg without adc, or bad q20_chg')
    ok(any('q20_chg' in w for w in check(encode(b, 'nosmp q20_batt=on,adc q20_chg=guard'), base)[1]), 'q20_chg leaves a warning')
    ok(errs_of(b, 'nosmp q20_vib=on') == [] and errs_of(b, 'nosmp q20_vib=on,mv=2500') == []
       and errs_of(b, 'nosmp q20_vib=on,mv=3000') == [] and errs_of(b, 'nosmp q20_vib=off') == [], 'good q20_vib')
    ok(errs_of(b, 'nosmp q20_vib=on,mv=3100') and errs_of(b, 'nosmp q20_vib=on,mv=2400') and errs_of(b, 'nosmp q20_vib=yes')
       and errs_of(b, 'nosmp q20_vib=off,mv=2800') and errs_of(b, 'nosmp q20_vib='), 'bad q20_vib (above 3.0 V and so on)')
    ok(errs_of(b, 'nosmp q20_sensors=probe') == [] and errs_of(b, 'nosmp q20_sensors=probe,hz=400000,nohall') == []
       and errs_of(b, 'nosmp q20_sensors=off') == [], 'good q20_sensors')
    ok(errs_of(b, 'nosmp q20_sensors=probe,hz=1000000')
       and errs_of(b, 'nosmp q20_sensors=probe,write') and errs_of(b, 'nosmp q20_sensors=off,nohall'), 'bad q20_sensors')
    ok(errs_of(b, 'nosmp q20_sensors=on') == [] and errs_of(b, 'nosmp q20_sensors=probe,wake') == []
       and errs_of(b, 'nosmp q20_sensors=on,hz=400000,nogyro,ax=-yx-z,gx=xyz,mx=+x-y-z,psn=300,psf=220') == [],
       'good q20_sensors (on, wake)')
    ok(errs_of(b, 'nosmp q20_sensors=on,wake') and errs_of(b, 'nosmp q20_sensors=probe,nogyro')
       and errs_of(b, 'nosmp q20_sensors=on,ax=xxy') and errs_of(b, 'nosmp q20_sensors=on,psn=5000,psf=1')
       and errs_of(b, 'nosmp q20_sensors=on,psn=200,psf=300') and errs_of(b, 'nosmp q20_sensors=on,psn=300'),
       'bad q20_sensors (on mode)')
    ok(errs_of(b, 'q20_tz_period=5') and errs_of(b, 'q20_tz_period=481') and errs_of(b, 'q20_tz_period=0x20'), 'q20_tz_period out of range')
    ok(errs_of(b, 'q20_tz_period=60 q20_tz=off') == [], 'good q20_tz_period')
    ok(any('q20_park' in w for w in check(encode(b, 'nosmp'), dict(base, tz_wdt=True))[1]), 'warning when the TrustZone watchdog driver is there but q20_park is not')
    ok(not any('q20_park' in w for w in check(encode(b, 'nosmp q20_tz=off'), dict(base, tz_wdt=True))[1]), 'no warning with q20_tz=off')
    ok(not any('q20_park' in w for w in check(encode(b, 'q20_park=0xBFF7B000'), dict(base, tz_wdt=True, **tz))[1]), 'no warning when q20_park is there')
    ok(errs_of(b, ird=(0xbf200000, 0x1000)), 'initrd outside the banks')
    zi = dict(zimage=(0x92000000, 0x300000), zimage_work=(0x92000000, 0x311000))
    ok(errs_of(b, ird=(0x93000000, 0x150000), **zi) == [], 'good initrd: %r' % errs_of(b, ird=(0x93000000, 0x150000), **zi))
    ok(errs_of(b, ird=(0x93000100, 0x150000), **zi), 'initrd not page aligned')
    ok(errs_of(b, ird=(0x92200000, 0x1000), **zi), 'initrd overlapping the zImage')
    ok(errs_of(b, ird=(0x92300000, 0x1000), zimage=(0x92000000, 0x2ff000), zimage_work=(0x92000000, 0x311000)),
       'initrd overlapping the decompressor work area (after the zImage file)')
    ok(errs_of(b, ird=(0x90800000, 0x1000), **zi), 'initrd overlapping the kernel')
    ok(errs_of(b, ird=(0x93000000, 0), **zi), 'initrd of size 0')
    ok(errs_of([(0x90000000 + i * 0x200000, 0x100000) for i in range(9)]), 'nine banks')
    ok(errs_of(b, zimage=(0xbf000000, 0x200000)), 'zImage past the end of a bank')
    # Switches against the kernel configuration
    every = {'CONFIG_' + o: 'y' for opts, _inert in SWITCH_OPTIONS.values() for o in opts}

    def kc(*opts):
        """A kernel configuration with the test initramfs built in and the options given."""
        d = {'CONFIG_INITRAMFS_SOURCE': '/src/q20-initramfs-test/initramfs.list'}
        d.update(('CONFIG_' + o, 'y') for o in opts)
        return d
    every.update({'CONFIG_' + o: 'y' for opts in SWITCH_PREFIX_OPTIONS.values() for o in opts})
    every.update({'CONFIG_' + o: 'y' for _s, _v, o, _w in SWITCH_VALUE_OPTIONS})
    e = errs_of(b, 'q20_sd=rw', kernel_cfg=kc())
    ok(len(e) == 1 and 'CONFIG_Q20_SD' in e[0], 'q20_sd=rw without CONFIG_Q20_SD: %r' % (e,))
    ok(errs_of(b, 'q20_sd=rw', kernel_cfg=kc('Q20_SD')) == [], 'q20_sd=rw with CONFIG_Q20_SD')
    ok(errs_of(b, 'q20_sd=off q20_tft=leave q20_gpu_mhz=128 kgsl.perprocess=0', kernel_cfg=kc()) == [], 'inert values need no option')
    ok(errs_of(b, 'q20_sd=rw') == [], 'no kernel configuration, no switch check')
    e = errs_of(b, 'q20_touch=on,debug', kernel_cfg=kc('Q20_INPUT'))
    ok(len(e) == 1 and 'CONFIG_Q20_INPUT_LOG' in e[0], 'debug word without the input event log: %r' % (e,))
    ok(errs_of(b, 'q20_touch=on', kernel_cfg=kc('Q20_INPUT')) == [], 'q20_touch=on with CONFIG_Q20_INPUT')
    ok(errs_of(b, 'q20_rail_pmic=on', kernel_cfg=kc('Q20_CLK_MEASURE')) == [], 'a switch two options read')
    e = errs_of(b, 'q20_audio=probe', kernel_cfg=kc())
    ok(len(e) == 1 and 'CONFIG_Q20_AUDIO_PROBE' in e[0], 'q20_audio=probe without CONFIG_Q20_AUDIO_PROBE: %r' % (e,))
    ok(errs_of(b, 'q20_audio=probe,noreset', kernel_cfg=kc('Q20_AUDIO_PROBE')) == [] and
       errs_of(b, 'q20_audio=off', kernel_cfg=kc()) == [], 'q20_audio=probe with the option, q20_audio=off without it')
    e = errs_of(b, 'q20_audio=play q20_audio_amp=tlmm:57', kernel_cfg=kc('Q20_AUDIO_PROBE'))
    ok(len(e) == 2 and all('CONFIG_Q20_AUDIO_PLAY' in x for x in e), 'q20_audio=play and q20_audio_amp= without CONFIG_Q20_AUDIO_PLAY: %r' % (e,))
    ok(errs_of(b, 'q20_audio=dsp q20_audio_amp=pm:18,low', kernel_cfg=kc('Q20_AUDIO_PROBE', 'Q20_AUDIO_PLAY')) == [],
       'q20_audio=dsp and q20_audio_amp= with CONFIG_Q20_AUDIO_PLAY')
    _play = kc('Q20_AUDIO_PROBE', 'Q20_AUDIO_PLAY')
    ok(errs_of(b, 'q20_audio=play,pll4vote q20_audio_voice=on', kernel_cfg=kc('Q20_AUDIO_PROBE', 'Q20_AUDIO_PLAY', 'SND_SOC_VOICE')) == [],
       'q20_audio_voice=on with q20_audio=play and CONFIG_SND_SOC_VOICE')
    e = errs_of(b, 'q20_audio=play q20_audio_voice=on', kernel_cfg=_play)
    ok(len(e) == 1 and 'CONFIG_SND_SOC_VOICE' in e[0], 'q20_audio_voice=on without CONFIG_SND_SOC_VOICE: %r' % (e,))
    e = errs_of(b, 'q20_audio=off q20_audio_voice=on', kernel_cfg=kc())
    ok(len(e) == 3 and any('needs q20_audio=play' in x for x in e) and any('CONFIG_Q20_AUDIO_PLAY' in x for x in e)
       and any('CONFIG_SND_SOC_VOICE' in x for x in e), 'q20_audio_voice=on on a release kernel: %r' % (e,))
    e = errs_of(b, 'q20_audio=dsp q20_audio_voice=on', kernel_cfg=kc('Q20_AUDIO_PROBE', 'Q20_AUDIO_PLAY', 'SND_SOC_VOICE'))
    ok(len(e) == 1 and 'needs q20_audio=play' in e[0], 'q20_audio_voice=on with q20_audio=dsp: %r' % (e,))
    e = errs_of(b, 'q20_audio=play q20_audio_voice=yes', kernel_cfg=kc('Q20_AUDIO_PROBE', 'Q20_AUDIO_PLAY', 'SND_SOC_VOICE'))
    ok(len(e) == 1 and 'on or off' in e[0], 'q20_audio_voice=yes: %r' % (e,))
    ok(errs_of(b, 'q20_audio_voice=off', kernel_cfg=kc()) == [], 'q20_audio_voice=off needs nothing')
    e = errs_of(b, 'q20_idle=wfi', kernel_cfg=kc())
    ok(len(e) == 1 and 'CONFIG_Q20_IDLE' in e[0], 'q20_idle=wfi without CONFIG_Q20_IDLE: %r' % (e,))
    ok(errs_of(b, 'q20_idle=survey', kernel_cfg=kc('Q20_IDLE')) == [] and errs_of(b, 'q20_idle=spin', kernel_cfg=kc()) == [],
       'q20_idle=survey with the option, q20_idle=spin without it')
    e = errs_of(b, 'q20_torch=on', kernel_cfg=kc())
    ok(len(e) == 1 and 'CONFIG_Q20_TORCH' in e[0], 'q20_torch=on without CONFIG_Q20_TORCH: %r' % (e,))
    ok(errs_of(b, 'q20_torch=on', kernel_cfg=kc('Q20_TORCH')) == [] and errs_of(b, 'q20_torch=off', kernel_cfg=kc()) == [],
       'q20_torch=on with the option, q20_torch=off without it')
    e = errs_of(b, 'q20_cam=on', kernel_cfg=kc())
    ok(len(e) == 1 and 'CONFIG_Q20_CAMERA_PROBE' in e[0], 'q20_cam=on without CONFIG_Q20_CAMERA_PROBE: %r' % (e,))
    ok(errs_of(b, 'q20_cam=on', kernel_cfg=kc('Q20_CAMERA_PROBE')) == [] and errs_of(b, 'q20_cam=off', kernel_cfg=kc()) == [],
       'q20_cam=on with the option, q20_cam=off without it')
    e = errs_of(b, 'q20_cam=v4l2,pll2', kernel_cfg=kc('Q20_CAMERA_PROBE'))
    ok(len(e) == 1 and 'CONFIG_Q20_CAMERA_CAPTURE' in e[0], 'q20_cam=v4l2,pll2 without CONFIG_Q20_CAMERA_CAPTURE: %r' % (e,))
    ok(errs_of(b, 'q20_cam=v4l2', kernel_cfg=kc('Q20_CAMERA_PROBE', 'Q20_CAMERA_CAPTURE')) == [],
       'q20_cam=v4l2 with both camera options')
    e = errs_of(b, 'q20_cpufreq=on q20_screenoff=on', kernel_cfg=kc())
    ok(len(e) == 2 and any('CONFIG_Q20_CPUFREQ_MUX' in x for x in e) and any('CONFIG_Q20_SCREENOFF' in x for x in e),
       'q20_cpufreq=on and q20_screenoff=on without their options: %r' % (e,))
    ok(errs_of(b, 'q20_cpufreq=on q20_screenoff=on', kernel_cfg=kc('Q20_CPUFREQ_MUX', 'Q20_SCREENOFF')) == [] and
       errs_of(b, 'q20_cpufreq=off q20_screenoff=off', kernel_cfg=kc()) == [],
       'q20_cpufreq=on and q20_screenoff=on with the options, off without them')
    e = errs_of(b, 'q20_batt=on,rt,adc q20_charge=on q20_screenoff=on q20_standby=on', kernel_cfg=kc('Q20_BATT', 'Q20_SCREENOFF'))
    ok(len(e) == 2 and any('CONFIG_Q20_CHARGE' in x for x in e) and any('CONFIG_Q20_STANDBY' in x for x in e),
       'q20_charge=on and q20_standby=on without their options: %r' % (e,))
    ok(errs_of(b, 'q20_batt=on,rt,adc q20_charge=on q20_screenoff=on q20_standby=panel,mmfab',
               kernel_cfg=kc('Q20_BATT', 'Q20_SCREENOFF', 'Q20_CHARGE', 'Q20_STANDBY')) == [] and
       errs_of(b, 'q20_charge=off q20_standby=off', kernel_cfg=kc()) == [],
       'q20_charge=on and q20_standby= with the options, off without them')
    ok(errs_of(b, 'q20_batt=on,rt q20_charge=on') and errs_of(b, 'q20_batt=on,adc q20_charge=on')
       and errs_of(b, 'q20_batt=on,rt,adc q20_chg=stock q20_charge=on') and errs_of(b, 'q20_charge=yes')
       and errs_of(b, 'q20_batt=on,rt,adc q20_chg=leave q20_charge=on') == [],
       'q20_charge=on without rt or adc, with q20_chg=stock, a bad value; with q20_chg=leave')
    ok(errs_of(b, 'q20_standby=on') and errs_of(b, 'q20_screenoff=on q20_standby=panel,fan')
       and errs_of(b, 'q20_screenoff=on q20_standby=') and errs_of(b, 'q20_screenoff=on q20_standby=on') == [],
       'q20_standby without q20_screenoff=on or with an unknown part')
    ok(errs_of(b, 'q20_modem=cntl', kernel_cfg=kc('Q20_MODEM')) == [] and errs_of(b, 'q20_modem=data', kernel_cfg=kc('Q20_MODEM')) == []
       and errs_of(b, 'q20_modem=off', kernel_cfg=kc()) == [] and errs_of(b, 'q20_modem=cntl', kernel_cfg=kc())
       and errs_of(b, 'q20_modem=dataearly', kernel_cfg=kc('Q20_MODEM')) == []
       and errs_of(b, 'q20_modem=on', kernel_cfg=kc('Q20_MODEM')), 'q20_modem: off, cntl, data, dataearly; needs CONFIG_Q20_MODEM; other values refused')
    ok(any('gpu part is gone' in x for x in errs_of(b, 'q20_screenoff=on q20_standby=mmfab,gpu'))
       and errs_of(b, 'q20_screenoff=on q20_standby=gpu'), 'q20_standby naming the removed gpu part')
    ok(any('mmfab' in w for w in check(encode(b, 'q20_screenoff=on q20_standby=mmfab'), base)[1]), 'q20_standby=mmfab without q20_mmfab= warns')
    ok(errs_of(b, 'board_q20_display.flip=4', kernel_cfg=kc()) and errs_of(b, 'kgsl.mmutype=gpummu', kernel_cfg=kc()),
       'module parameters without their driver')
    ok(errs_of(b, 'androidboot.q20.data=ram', kernel_cfg=kc()) and errs_of(b, 'androidboot.q20.data=sd', kernel_cfg=kc()) == [],
       'androidboot.q20.data=ram needs user.* attributes on tmpfs')
    ok(errs_of(b, 'androidboot.q20.gfx=adreno', kernel_cfg=kc()) and errs_of(b, 'androidboot.q20.gfx=sw', kernel_cfg=kc()) == [],
       'androidboot.q20.gfx=adreno needs kgsl')
    ok(errs_of(b, 'q20_wdt=takeover q20_wdt_max=0 nosmp ignore_loglevel', kernel_cfg=kc()) == [], 'switches of every Q20 kernel')
    ok(any('q20_frobnicate' in w for w in check(encode(b, 'q20_frobnicate=1'), dict(base, kernel_cfg=kc()))[1]),
       'warning for a switch the table does not know')
    release = {'CONFIG_INITRAMFS_SOURCE': '', 'CONFIG_Q20_SD': 'y'}
    e = errs_of(b, 'q20_sd=rw', kernel_cfg=release)
    ok(len(e) == 1 and 'no built-in initramfs' in e[0], 'kernel without an initramfs and no ramdisk: %r' % (e,))
    ok(errs_of(b, 'q20_sd=rw', ird=(0x93000000, 0x150000), kernel_cfg=release, zimage=(0x92000000, 0x300000),
               zimage_work=(0x92000000, 0x311000)) == [], 'kernel without an initramfs, with the ramdisk')
    ok(errs_of(b, 'q20_sd=rw root=/dev/mmcblk0p2', kernel_cfg=release) == [], 'kernel without an initramfs, root= on the command line')
    boot = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'devices', 'classic', 'boot')
    for name in ('default.json', 'development.json'):
        if os.path.exists(os.path.join(boot, name)):
            with open(os.path.join(boot, name), encoding='utf-8') as f:
                words = json.load(f)['cmdline'].split()
            e, w = switch_option_check(words, every)
            ok(e == [] and w == [], '%s: switches the table does not know: %r %r' % (name, e, w))
            ok(not any(x in ('q20_touch', 'q20_tpad') and 'debug' in v.split(',') for x, _q, v in (y.partition('=') for y in words)),
               '%s asks for the input event log, which q20_android_defconfig does not have' % name)
    # 7. The kernel's handling of 4 GiB: the last bank loses one page.
    kb = kernel_view_of_banks(b)
    ok(kb[1] == (0xc0000000, 0x3ffff000), '4 GiB bank %r' % (kb,))
    print('selftest passed: %d items' % n)
    return 0


def main():
    ap = argparse.ArgumentParser(description='Build and read the Q20 ATAG list', formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__)
    sub = ap.add_subparsers(dest='cmd', required=True)

    def common(p):
        p.add_argument('--load-addr', dest='load_addr')
        p.add_argument('--phys-offset', dest='phys_offset')
        p.add_argument('--kernel-end', dest='kernel_end')
        p.add_argument('--build-info', dest='build_info')
        p.add_argument('--kernel-config', dest='kernel_config')
        p.add_argument('--breadcrumb')
        p.add_argument('--zimage')
        p.add_argument('--zimage-file', dest='zimage_file')
        p.add_argument('--trace-object', dest='trace_object')

    b = sub.add_parser('build')
    b.add_argument('-c', '--config')
    b.add_argument('--mem', action='append', default=[])
    b.add_argument('--exclude', action='append', default=[])
    b.add_argument('--cmdline')
    b.add_argument('--initrd')
    b.add_argument('--initrd-file', dest='initrd_file')
    b.add_argument('--core-empty', dest='core_empty', action='store_true', default=None)
    b.add_argument('-o', '--output', required=True)
    b.add_argument('--dump')
    b.add_argument('--force', action='store_true')
    b.add_argument('-q', '--quiet', action='store_true')
    common(b)
    b.set_defaults(func=cmd_build)

    p = sub.add_parser('parse')
    p.add_argument('file')
    common(p)
    p.set_defaults(func=cmd_parse)

    s = sub.add_parser('selftest')
    s.set_defaults(func=cmd_selftest)

    args = ap.parse_args()
    try:
        return args.func(args)
    except AtagError as e:
        sys.stderr.write('error: %s\n' % e)
        return 2


if __name__ == '__main__':
    sys.exit(main())
