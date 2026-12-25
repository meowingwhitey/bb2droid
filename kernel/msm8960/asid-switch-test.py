#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""The switch from one process to the next (arch/arm/mm/context.c, proc-v7-2level.S) of a built kernel under the
Unicorn emulator: does a process ever see a page of another one, or one that is no longer its own?

    python3 kernel/msm8960/asid-switch-test.py [-v] [out dir]     (needs the unicorn Python package)

The out dir is a build.sh result (its vmlinux and System.map are read); default out/q20_android_defconfig.

Every process has a number of 8 bits, its ASID, and the TLB keeps translations by that number. Two things have to hold:
  - the number (CONTEXTIDR) and the page tables (TTBR0) cannot change at the same moment, and the processor may look up
    a page of its own accord at any time. What it reads from the tables of one process while the number of the next one
    is set stays in the TLB as a page of the next one (patch 0158);
  - after 255 processes the numbers are used again. A process that a core is still running keeps its number, however
    often that happens, or what another thread of it unmaps stays mapped on that core (patch 0159). And each core forgets
    what its TLB and its branch predictor know by the old numbers. The processor tells the other core about the first
    where it can, about the second only when asked.

What this is: check_and_switch_context() and contextidr_notifier() as they are in vmlinux, with what they call, on two
cores that take turns. A model beside them follows each write to the two registers and each TLB operation, and has the
processor read every page it can reach after each write, which is the worst it may do. Checked at every step:
  1. no process's tables are read under the number of another one, or under number 0, whose entries nothing removes;
  2. a core finds only pages of the process it runs, and only as they are now;
  3. two processes never have the same number at the same time, and what a core's branch predictor has learned under a
     number is of the process that has it now;
  4. contextidr_notifier() puts the process ID beside the number and leaves the number alone.

What this is not: Krait, its TLB or its branch predictor, two cores at the same instant (the code holds a spinlock), or
switch_mm() around it. It says nothing about how often a phone runs into such a moment.
"""
import contextlib
import io
import multiprocessing
import os
import random
import struct
import sys

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_ARM, Uc, UcError
from unicorn.arm_const import (UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_SP, UC_CPU_ARM_CORTEX_A15)

HERE = os.path.dirname(os.path.abspath(__file__))
VERBOSE = '-v' in sys.argv[1:]
ARGS = [a for a in sys.argv[1:] if not a.startswith('-')]
OUT = ARGS[0] if ARGS else os.path.join(HERE, 'out', 'q20_android_defconfig')
PAGE = 0x1000
CORES = 2
WORK, WORK_SIZE = 0xD0000000, 0x1000000      # stacks, per-CPU areas, a task, mm_structs
STUB, RETURN = 0xCE000000, 0xCE000800
PGD = 0x40000000                             # tables, never read: only their addresses count
NUMBER = 0xFF
PID = 0x1234
CP15 = dict(ttbr0=(2, 0, 0), ttbr1=(2, 0, 1), contextidr=(13, 0, 1), percpu=(13, 0, 4))
fails = 0


def check(cond, text):
    global fails
    if VERBOSE or not cond:
        print('%s  %s' % ('ok  ' if cond else 'FAIL', text))
    fails += 0 if cond else 1


def symbols():
    out = {}
    for line in open(os.path.join(OUT, 'System.map')):
        address, _kind, name = line.split()
        out.setdefault(name, int(address, 16))
    return out


def sections(data):
    """The allocated sections of an ELF32 little-endian file in the kernel's address space: (address, size, bytes)."""
    if data[:6] != b'\x7fELF\x01\x01':
        raise SystemExit('%s is not a 32-bit little-endian ELF file' % os.path.join(OUT, 'vmlinux'))
    shoff, = struct.unpack_from('<I', data, 0x20)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x2e)
    out = []
    for i in range(shnum):
        _name, kind, flags, address, offset, size = struct.unpack_from('<IIIIII', data, shoff + i * shentsize)
        if flags & 2 and size and address >= 0xC0000000:            # SHF_ALLOC
            out.append((address, size, None if kind == 8 else data[offset:offset + size]))
    return out


class Process:
    def __init__(self, serial, at):
        self.serial, self.at, self.version, self.dead = serial, at, 0, False


class Machine:
    def __init__(self):
        self.sym = sym = symbols()
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_A15)
        secs = sections(open(os.path.join(OUT, 'vmlinux'), 'rb').read())
        low = min(s[0] for s in secs) & ~(PAGE - 1)
        high = (max(s[0] + s[1] for s in secs) + PAGE - 1) & ~(PAGE - 1)
        uc.mem_map(low, high - low)
        for address, _size, content in secs:
            if content is not None:
                uc.mem_write(address, content)
        uc.mem_map(WORK, WORK_SIZE)
        uc.mem_map(STUB, PAGE)
        self.next_free = WORK
        self.cycle = 0
        self.problems = {}                              # what went wrong: [how often, the first one]
        self.switches = self.walks = 0
        self.core = 0
        self.contextidr, self.ttbr0 = [0] * CORES, [0] * CORES
        self.runs = [None] * CORES
        self.tlb = [dict() for _ in range(CORES)]       # number -> {(process, how it was then)}
        self.branches = [dict() for _ in range(CORES)]  # number -> {process}
        self.by_tables = {}
        self.live = []

        # what the kernel's start would have set up
        self.w32(sym['nr_cpu_ids'], CORES)
        self.w32(self.r32(sym['cpu_possible_mask']), (1 << CORES) - 1)
        start, size = sym['__per_cpu_start'], sym['__per_cpu_end'] - sym['__per_cpu_start']
        self.stack, self.percpu = [], []
        for core in range(CORES):
            area = self.take(size)
            uc.mem_write(area, bytes(uc.mem_read(start, size)))
            self.percpu.append((area - start) & 0xFFFFFFFF)
            self.w32(sym['__per_cpu_offset'] + 4 * core, self.percpu[core])
            stack = self.take(0x2000, 0x2000)
            # thread_info: the core's number in every word. The code reads its number and the preemption count
            uc.mem_write(stack, struct.pack('<I', core) * 16)
            self.stack.append(stack + 0x2000 - 16)
        # processor._switch_mm, which setup_processor() copies
        table = sym['v7_processor_functions']
        for i in range(24):
            if self.r32(table + 4 * i) == sym['cpu_v7_switch_mm']:
                self.w32(sym['processor'] + 4 * i, sym['cpu_v7_switch_mm'])
        # where the fields of struct mm_struct are: context.id is what cpu_v7_switch_mm loads first
        for at in range(sym['cpu_v7_switch_mm'], sym['cpu_v7_switch_mm'] + 32, 4):
            word = self.r32(at)
            if word & 0xFFFFF000 == 0xE5911000:         # ldr r1, [r1, #n]
                self.id_at = word & 0xFFF
                break
        else:
            raise SystemExit('cpu_v7_switch_mm does not load mm->context.id as expected')
        init_mm = [self.r32(sym['init_mm'] + 4 * i) for i in range(64)]
        self.pgd_at = 4 * init_mm.index(sym['swapper_pg_dir'])
        self.seq = self.r32(sym['init_mm'] + self.id_at + 8)
        # a thread and its task for the notifier: every word is the pointer, or the process ID
        task = self.take(PAGE)
        uc.mem_write(task, struct.pack('<I', PID) * (PAGE // 4))
        self.thread = self.take(PAGE)
        uc.mem_write(self.thread, struct.pack('<I', task) * 16)

        # follow every access to coprocessor 15 in this code
        first, last = sym['check_and_switch_context'] - 0x600, sym['cpu_v7_switch_mm'] + 0x80
        self.hooked = 0
        for at in range(first, last, 4):
            word = self.r32(at)
            if word & 0x0F000F10 == 0x0E000F10:
                uc.hook_add(UC_HOOK_CODE, self.cp15, begin=at, end=at)
                self.hooked += 1
        uc.mem_write(STUB, b''.join(struct.pack('<I', 0xEE000F10 | CP15[name][0] << 16 | reg << 12 | CP15[name][1] |
                                                CP15[name][2] << 5)
                                    for reg, name in enumerate(('ttbr0', 'ttbr1', 'contextidr', 'percpu'))))
        self.swapper = 0x80004000 | 0x4A
        # virt_to_phys(), seen once
        self.offset = None

    def r32(self, a):
        return struct.unpack('<I', self.uc.mem_read(a, 4))[0]

    def w32(self, a, v):
        self.uc.mem_write(a, struct.pack('<I', v & 0xFFFFFFFF))

    def take(self, size, align=64):
        at = (self.next_free + align - 1) & ~(align - 1)
        self.next_free = at + size
        if self.next_free > WORK + WORK_SIZE:
            raise SystemExit('the test needs more memory')
        return at

    def problem(self, kind, *who):
        self.problems.setdefault(kind, [0, ', '.join(who)])[0] += 1

    # ---- the model ----
    def walk(self):
        """The processor may read any page of the tables it has, under the number it has."""
        core = self.core
        tables, number = self.ttbr0[core] & ~0x3FFF, self.contextidr[core] & NUMBER
        if tables in (0, self.swapper & ~0x3FFF):
            return                                      # nothing there for a user's address
        self.walks += 1
        if self.offset is None:
            return
        owner = self.by_tables.get(tables)
        if owner is None:
            self.problem('TTBR0 with tables that are nobody\'s', 'core %d' % core, '0x%08x' % self.ttbr0[core])
            return
        if number == 0:
            self.problem('tables of a process read under number 0', 'core %d' % core, 'process %d' % owner.serial)
        self.tlb[core].setdefault(number, set()).add((owner, owner.version))
        self.branches[core].setdefault(number, set()).add(owner)

    def cp15(self, uc, address, _size, _data):
        word = self.r32(address)
        reg = (word >> 16 & 15, word & 15, word >> 5 & 7)
        if word & 1 << 20:
            return                                      # mrc: the emulator has the values
        value = uc.reg_read([UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4][word >> 12 & 15]
                            if word >> 12 & 15 < 5 else UC_ARM_REG_R0 + (word >> 12 & 15))
        core = self.core
        if reg == CP15['ttbr0']:
            self.ttbr0[core] = value
            self.walk()
        elif reg == CP15['contextidr']:
            self.contextidr[core] = value
            self.walk()
        elif reg[0] == 8 and reg[2] == 0:               # the whole TLB: of all cores (c3), or of this one
            for tlb in self.tlb if reg[1] == 3 else [self.tlb[core]]:
                tlb.clear()
            self.walk()
        elif reg in ((7, 5, 6), (7, 1, 6)):             # the branch predictor: of this core, or of all
            for branches in self.branches if reg[1] == 1 else [self.branches[core]]:
                branches.clear()
            self.walk()
        elif reg[0] == 7:
            pass                                        # instruction cache, barriers
        else:
            self.problem('unexpected write to coprocessor 15', 'c%d,c%d,%d at 0x%08x' % (reg + (address,)))

    def call(self, core, function, *args):
        uc = self.uc
        self.core = core
        uc.reg_write(UC_ARM_REG_CPSR, 0x000001D3)       # SVC, interrupts masked
        for reg, value in ((UC_ARM_REG_R0, self.ttbr0[core]), (UC_ARM_REG_R1, self.swapper),
                           (UC_ARM_REG_R2, self.contextidr[core]), (UC_ARM_REG_R3, self.percpu[core])):
            uc.reg_write(reg, value)
        uc.emu_start(STUB, STUB + 16)
        for reg, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2), args):
            uc.reg_write(reg, value)
        uc.reg_write(UC_ARM_REG_SP, self.stack[core])
        uc.reg_write(UC_ARM_REG_LR, RETURN)
        try:
            uc.emu_start(self.sym[function], RETURN, count=200000)
        except UcError as e:
            raise SystemExit('FAIL  %s stopped at 0x%08x: %s' % (function, uc.reg_read(UC_ARM_REG_PC), e))
        if uc.reg_read(UC_ARM_REG_PC) != RETURN:
            raise SystemExit('FAIL  %s does not come back' % function)
        return uc.reg_read(UC_ARM_REG_R0)

    # ---- what a phone does ----
    def new(self):
        p = Process(len(self.by_tables) + 1, self.take(0x400))
        pgd = PGD + 0x4000 * p.serial
        self.uc.mem_write(p.at, bytes(0x400))
        self.w32(p.at + self.pgd_at, pgd)
        self.w32(p.at + self.id_at + 8, self.seq)
        self.live.append(p)
        self.by_tables[(pgd + (self.offset or 0)) & 0xFFFFFFFF] = p
        return p

    def number(self, p):
        return self.r32(p.at + self.id_at) & NUMBER

    def generation(self, p):
        return struct.unpack('<Q', self.uc.mem_read(p.at + self.id_at, 8))[0] >> 8

    def look(self):
        """Each core reads all it can, and must find what the process it runs has now."""
        for core, p in enumerate(self.runs):
            if p is None:
                continue
            self.core = core
            self.walk()
            for owner, version in self.tlb[core].get(self.contextidr[core] & NUMBER, ()):
                if owner is not p:
                    self.problem('a page of another process found', 'core %d' % core, 'process %d' % p.serial,
                                 'page of %d' % owner.serial)
                elif version != p.version:
                    self.problem('a page found that is no longer there', 'core %d' % core, 'process %d' % p.serial)
            for owner in self.branches[core].get(self.contextidr[core] & NUMBER, ()):
                if owner is not p:
                    self.problem('branches learned from another process', 'core %d' % core, 'process %d' % p.serial,
                                 'of %d' % owner.serial)
        a, b = self.runs
        if a and b and a is not b and (self.contextidr[0] ^ self.contextidr[1]) & NUMBER == 0:
            self.problem('two processes under the same number', 'processes %d and %d' % (a.serial, b.serial))

    def switch(self, core, p):
        self.switches += 1
        self.call(core, 'check_and_switch_context', p.at, 0)
        if self.offset is None:                         # the first one: where virt_to_phys() puts the tables
            self.offset = ((self.ttbr0[core] & ~0x3FFF) - (PGD + 0x4000 * p.serial)) & 0xFFFFFFFF
            self.by_tables = {(PGD + 0x4000 * q.serial + self.offset) & 0xFFFFFFFF: q for q in self.live}
        self.runs[core] = p
        if self.by_tables.get(self.ttbr0[core] & ~0x3FFF) is not p:
            self.problem('not the tables of the process', 'core %d' % core, 'process %d' % p.serial)
        if self.contextidr[core] & NUMBER != self.number(p) or not self.number(p):
            self.problem('not the number of the process', 'core %d' % core, 'process %d' % p.serial)
        number = self.contextidr[core]
        self.call(core, 'contextidr_notifier', 0, 2, self.thread)
        if self.contextidr[core] != PID << 8 | number & NUMBER:
            self.problem('contextidr_notifier changes the number', '0x%08x to 0x%08x' % (number, self.contextidr[core]))
        self.look()

    def forget(self, p):
        """flush_tlb_mm(), flush_tlb_range(): by the number the process has now, on both cores."""
        for tlb in self.tlb:
            tlb.pop(self.number(p), None)

    def change(self, p):
        """A thread of p unmaps or replaces a page."""
        p.version += 1
        self.forget(p)
        self.look()

    def exit(self, p):
        """p is gone: only for a process no core runs."""
        self.forget(p)
        p.dead = True
        self.live.remove(p)

    def verdict(self, what):
        check(not self.problems, '%s: %d switches%s' % (what, self.switches, ''.join(
            '\n        %s: %d times, first %s' % (kind, n, first) for kind, (n, first) in self.problems.items())))


def one_after_the_other():
    m = Machine()
    check(m.hooked >= 6, 'found the accesses to coprocessor 15 (%d)' % m.hooked)
    a, b, c = m.new(), m.new(), m.new()
    for p in (a, b, c, a, c, b, a):
        m.switch(0, p)
    m.verdict('three processes on one core')
    check(m.walks > 0, 'the model follows the registers')


def numbers_used_up():
    m = Machine()
    shell = m.new()
    m.switch(0, shell)
    m.switch(1, m.new())
    for _ in range(1100):
        child = m.new()
        m.switch(0, child)
        m.switch(0, shell)
        m.exit(child)
    check(m.generation(shell) >= 5, 'the numbers were used up %d times' % (m.generation(shell) - 1))
    m.verdict('1100 short processes started by one, with another on the second core')


def thread_that_stays():
    """Two threads of one process: one keeps its core while the numbers are used up again and again."""
    m = Machine()
    p, other = m.new(), m.new()
    m.switch(1, p)
    for turn in range(4):
        for _ in range(300):
            child = m.new()
            m.switch(0, child)
            m.switch(0, other)
            m.exit(child)
        m.switch(0, p)                                  # its second thread runs, and unmaps something
        m.change(p)
        m.switch(0, other)
    m.verdict('a thread that keeps its core while 1200 processes come and go on the other one')


def threads_that_start_processes():
    """The same, and the second thread is the one that starts them."""
    m = Machine()
    p = m.new()
    m.switch(1, p)
    m.switch(0, p)
    for _ in range(3):
        for _ in range(600):
            child = m.new()
            m.change(p)                                 # fork() takes the right to write from both
            m.switch(0, child)
            m.switch(0, p)
            m.exit(child)
        m.change(p)
    m.verdict('a thread that keeps its core while another of the same process starts 1800 processes')


def at_random(seed):
    m, rnd = Machine(), random.Random(seed)
    for _ in range(6):
        m.new()
    m.switch(0, m.live[0])
    m.switch(1, m.live[1])
    stay = 0
    for step in range(4000):
        if step % 700 == 0:
            stay = rnd.choice((0, 1, 1, 2))             # for a while core 0, core 1, or none keeps what it runs
        core = rnd.randrange(CORES)
        what = rnd.random()
        if what < 0.45:
            if core != stay:
                old = m.runs[core]
                m.switch(core, m.new())
                if len(m.live) > 12 and old not in m.runs:
                    m.exit(old)
        elif what < 0.85:
            p = rnd.choice(m.live)
            if core != stay and p is not m.runs[core]:
                m.switch(core, p)
        else:
            m.change(m.runs[core])
    m.verdict('at random, seed %d' % seed)


def run(item):
    """One scenario in a process of its own: what it printed, and how many checks failed."""
    global fails
    fails = 0
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        try:
            item[0](*item[1:])
        except SystemExit as e:
            print(e)
            fails += 1
    return out.getvalue(), fails


if __name__ == '__main__':
    items = [(one_after_the_other,), (numbers_used_up,), (thread_that_stays,), (threads_that_start_processes,)]
    items += [(at_random, seed) for seed in range(1, 7)]
    with multiprocessing.Pool(min(len(items), os.cpu_count() or 1)) as pool:
        for text, failed in pool.imap(run, items):
            sys.stdout.write(text)
            fails += failed
    print('asid-switch-test: %s' % ('PASS' if not fails else '%d FAILED' % fails))
    sys.exit(1 if fails else 0)
