#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host check of what the kernel does with a GPU BB10 left at work (patch 0158).

    gpu-quiet-test.py            run every item; exit status 1 if one fails
    gpu-quiet-test.py -v         also print the items that pass

q20_gpu_quiet() of board-q20-gpu.c (taken from the patch series, see series_files.py) is compiled as it is with the
host's cc against stand-ins for the kernel's helpers.  A small model answers its register reads.  Nothing here touches
or describes a device.

  1. A GPU that is stopped (clock branch off, clock halted, domain off or clamped, core in reset) is not read and
     nothing is written.
  2. One that is idle, or gets idle by itself, is only read.
  3. One that does not get idle has its micro engine halted, once, and is read until nothing but the command
     processor is busy; one that never gets there ends the wait at the bound.
  4. With the interface clock off, or its reset on, no register of the GPU is read.
  5. In no case is a reset or clock register written: a core reset with reads on their way blocks the fabric.
"""
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(HERE, 'out', 'work', 'gpu-quiet-test')
VERBOSE = '-v' in sys.argv[1:]

sys.dont_write_bytecode = True
sys.path.insert(0, HERE)
from series_files import extract        # noqa: E402

MSM = os.path.join(extract(['arch/arm/mach-msm/board-q20-gpu.c'], os.path.join(WORK, 'kernel')), 'arch', 'arm', 'mach-msm')

fails = []
count = 0


def ok(cond, what):
    global count
    count += 1
    if not cond:
        fails.append(what)
        print('FAIL', what)
    elif VERBOSE:
        print('ok  ', what)


def text(name):
    with open(os.path.join(MSM, name), encoding='utf-8') as f:
        return f.read()


def defines(src, names):
    """The #define lines of these names, as they stand in the source."""
    out = []
    for name in names:
        m = re.search(r'(?m)^#define[ \t]+%s(?:\([^)]*\))?[ \t].*$' % re.escape(name), src)
        if not m:
            raise SystemExit('no #define of %s' % name)
        out.append(m.group(0))
    return '\n'.join(out)


def between(src, first, last):
    i = src.index(first)
    return src[i:src.index(last, i)]


GPU = text('board-q20-gpu.c')
gpu_code = between(GPU, 'static struct {\n\tu32 cc, gfs, status0, status;', '/* ---- step: found ---')

STUBS = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t u32;
#define __init
#define __initdata
#define __iomem
#define BIT(n) (1u << (n))
#define MT_DEVICE 0
#define SZ_4K 0x1000
#define __phys_to_pfn(p) ((unsigned long)(p) >> 12)
struct map_desc { unsigned long virtual, pfn, length; unsigned int type; };
#define MSM_MMSS_CLK_CTL_BASE ((void *)0x10000000ul)
#define machine_is_bb_classic() 1
#define mb() do { } while (0)
#define pr_info(...) printf(__VA_ARGS__)
static unsigned long mapped[4], mapped_len[4]; static int nmapped;
static void iotable_init(struct map_desc *d, int n)
{
	(void)n; mapped[nmapped] = d->virtual; mapped_len[nmapped++] = d->length;
	printf("map 0x%lx <- 0x%lx\n", d->virtual, d->pfn << 12);
}
static u32 reg_read(unsigned long a);
static void reg_write(u32 v, unsigned long a);
static void check(unsigned long a)
{
	int i;
	if (a < 0x30000000ul)
		return;
	for (i = 0; i < nmapped; i++)
		if (a >= mapped[i] && a < mapped[i] + mapped_len[i])
			return;
	printf("UNMAPPED 0x%lx\n", a);
	exit(9);
}
#define readl_relaxed(p) (check((unsigned long)(p)), reg_read((unsigned long)(p)))
#define writel_relaxed(v, p) (check((unsigned long)(p)), reg_write((v), (unsigned long)(p)))
'''

GPU_NAMES = ['Q20_GPU_PHYS', 'Q20_GPU_MAP', 'MM_GFX3D_CC', 'MM_GFX3D_GFS_CTL', 'MM_VEC_A', 'MM_VEC_F',
             'MM_SW_RESET_AHB', 'MM_SW_RESET_CORE', 'HALT_A_GFX3D', 'HALT_F_GFX3D_P', 'RST_AHB_GFX3D',
             'RST_CORE_GFX3D', 'GFS_ENABLE', 'GFS_CLAMP', 'CC_BRANCH', 'A2_RBBM_STATUS', 'A2_RBBM_STATUS_IDLE',
             'A2_RBBM_STATUS_WORK', 'A2_CP_ME_CNTL', 'A2_CP_ME_HALT', 'Q20_GPU_QUIET_VIRT', 'Q20_GPU_QUIET_READS']

# busy: reads until the GPU is idle by itself (-1: never); drain: reads after the halt until only the command
# processor is busy (-1: never)
GPU_MODEL = r'''
static u32 cc, gfs, va, vf, ra, rc; static long busy, drain; static bool halted; static unsigned long reads;
static u32 reg_read(unsigned long a)
{
	if (a >= 0x30000000ul) {
		if (a != Q20_GPU_QUIET_VIRT + A2_RBBM_STATUS) { printf("GPU READ 0x%lx\n", a); return 0; }
		reads++;
		if (halted)
			return drain >= 0 && drain-- <= 0 ? 0x80010110 : 0x80050110;
		if (busy >= 0 && busy-- <= 0)
			return A2_RBBM_STATUS_IDLE;
		return 0x80050110;
	}
	switch (a - 0x10000000ul) {
	case MM_GFX3D_CC: return cc;
	case MM_GFX3D_GFS_CTL: return gfs;
	case MM_VEC_A: return va;
	case MM_VEC_F: return vf;
	case MM_SW_RESET_AHB: return ra;
	case MM_SW_RESET_CORE: return rc;
	}
	printf("READ 0x%lx\n", a);
	return 0;
}
static void reg_write(u32 v, unsigned long a)
{
	if (a == Q20_GPU_QUIET_VIRT + A2_CP_ME_CNTL) {
		printf("halt 0x%x\n", v);
		halted = v == 0x10000000;
	} else {
		printf("WRITE 0x%lx 0x%x\n", a, v);
	}
}
int main(int argc, char **argv)
{
	cc = strtoul(argv[1], 0, 0); gfs = strtoul(argv[2], 0, 0); va = strtoul(argv[3], 0, 0); vf = strtoul(argv[4], 0, 0);
	ra = strtoul(argv[5], 0, 0); rc = strtoul(argv[6], 0, 0); busy = atol(argv[7]); drain = atol(argv[8]);
	(void)argc;
	q20_gpu_quiet();
	printf("reads %lu counted %u word %s\n", reads, q20_gpu_handoff.reads, q20_gpu_handoff_word());
	return 0;
}
'''


def build(name, parts):
    src, exe = os.path.join(WORK, name + '.c'), os.path.join(WORK, name)
    with open(src, 'w', encoding='utf-8') as f:
        f.write('\n'.join(parts))
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu99', '-Wall', '-Wno-unused-function', '-O1', '-o', exe, src],
                   check=True)
    return exe


def run(exe, *args):
    done = subprocess.run([exe] + [str(a) for a in args], stdout=subprocess.PIPE, universal_newlines=True, check=False)
    return done.returncode, done.stdout


gpu = build('gpu', [STUBS, defines(GPU, GPU_NAMES), gpu_code, GPU_MODEL])
BOUND = int(re.search(r'#define\s+Q20_GPU_QUIET_READS\s+(\d+)', GPU).group(1))

# clock controller words of recorded handoffs: a GPU at work, and a stopped one
ON = dict(cc=0x80ff08a5, gfs=0x31f, va=0x1f7b0c63, vf=0x1591f6e0, ra=0x4087, rc=0x28244)


def hold(busy=-1, drain=-1, **change):
    v = dict(ON, **change)
    code, out = run(gpu, v['cc'], v['gfs'], v['va'], v['vf'], v['ra'], v['rc'], busy, drain)
    ok(code == 0 and 'WRITE' not in out and 'UNMAPPED' not in out and 'READ' not in out.replace('reads', ''),
       'gpu %s: no other register is touched: %s' % (change or 'on', out.replace('\n', ' | ')))
    m = re.search(r'reads (\d+) counted (\d+) word (.*)', out)
    return out, int(m.group(1)), int(m.group(2)), m.group(3)


# 1. stopped
for what, change in (('clock branch off (recorded)', dict(cc=0x80ff0880, gfs=0x3f, rc=0x2f244)),
                     ('clock branch off', dict(cc=ON['cc'] & ~1)), ('clock halted', dict(va=ON['va'] | 1 << 4)),
                     ('domain off', dict(gfs=ON['gfs'] & ~(1 << 8))), ('domain clamped', dict(gfs=ON['gfs'] | 1 << 5)),
                     ('core in reset', dict(rc=ON['rc'] | 1 << 12))):
    out, reads, _, _ = hold(**change)
    ok(reads == 0 and 'map' not in out and 'halt 0x' not in out and 'the GPU is stopped' in out,
       'gpu, %s: neither read nor written' % what)

# 2. idle, or idle by itself
for busy in (0, 1, 7, 5000, BOUND):
    out, reads, counted, word = hold(busy=busy)
    ok(word == 'idle' and reads == busy + 1 and counted == busy and 'halt 0x' not in out,
       'gpu, idle after %d reads: only read (%d, %s)' % (busy, reads, word))

# 3. the halt
for drain in (0, 1, 300, BOUND - 1):
    out, reads, counted, word = hold(drain=drain)
    ok(out.count('halt 0x10000000') == 1 and word == 'drained' and counted == BOUND + drain + 1,
       'gpu, drained %d reads after the halt (%d, %s)' % (drain, counted, word))
out, reads, counted, word = hold()
ok(out.count('halt 0x10000000') == 1 and word == 'NOT idle' and counted == 2 * BOUND,
   'gpu, never idle: the wait ends (%d, %s)' % (counted, word))

# 4. no interface clock
for what, change in (('interface clock off', dict(vf=ON['vf'] | 1 << 4)), ('interface in reset', dict(ra=ON['ra'] | 1 << 10))):
    out, reads, _, word = hold(**change)
    ok(reads == 0 and 'map' not in out and 'halt 0x' not in out and word == 'not read', 'gpu, %s: not read' % what)

# 5. the source has no write to the clock controller there
ok(not re.search(r'writel\w*\([^;]*\bmm\b', gpu_code), 'gpu: no write to the clock and reset controller in the source')

print('%d checks, %d failed' % (count, len(fails)))
sys.exit(1 if fails else 0)
