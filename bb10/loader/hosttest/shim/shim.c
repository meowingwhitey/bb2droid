/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * shim.c — host (macOS) stand-in for QNX and for the masked sections, used by hosttest/flow.sh to
 * run handoff-loader.c natively. It tests the C flow only: argument parsing, preparation order, the T1
 * thread life cycle, table construction against a fake physical address space, verdicts and exit
 * codes. The functions named crit_*_real/_dry here are C models of loader-crit.S, NOT the
 * assembly (emu.py runs the real machine code). A model that would crash on the device
 * (a table that does not map what the section needs) prints "MODEL FAULT" and aborts.
 *
 * Environment switches (each selects one failure path):
 *   BB2DROID_FAKE_CPU1_OFFLINE  a thread pinned to core 1 never runs
 *   BB2DROID_FAKE_CPU1_STUCK0   a thread pinned to core 1 keeps reporting core 0
 *   BB2DROID_FAKE_NOPRIV        ThreadCtl(IO_PRIV) returns 0 but the mode stays USR
 *   BB2DROID_FAKE_CTLFAIL       ThreadCtl fails with EPERM
 *   BB2DROID_FAKE_NOMLOCK       mlockall fails with EPERM
 *   BB2DROID_FAKE_TIMER         "periodic" (DGT clears on match) or "dead" (no counter advances)
 *   BB2DROID_FAKE_SLOT          "conflict" or "identity": what the kernel table holds at the slot of
 *                          the megabyte of the first buffer; "allconflict": page tables in every
 *                          kernel slot from 0x800 to 0xfdf
 *   BB2DROID_FAKE_PHYS          which physical runs the fake allocator hands out (lowest first, like
 *                          the device): "device" (the map read on the phone: the kernel table
 *                          is full from slot 0x81c to 0x90b), "low8" (the first eight buffers
 *                          land below 0x90c00000), "fragmented" (no run above 4 MiB),
 *                          "exhausted" (40 MiB in all, every megabyte taken)
 *   BB2DROID_FAKE_SHORTRUN      mem_offset64 reports at most 2 MiB as contiguous
 *   BB2DROID_FAKE_MAXALLOC      hex: anonymous mappings above this size fail with ENOMEM
 *   BB2DROID_FAKE_LIVE_REPORT   print at exit how many anonymous buffers are still mapped
 *   BB2DROID_FAKE_NOFMASK       the F bit cannot be changed (what the device does)
 *   BB2DROID_FAKE_TTBCR, BB2DROID_FAKE_PRRR   hex overrides
 *   BB2DROID_FAKE_NOEXEC        PROT_EXEC anonymous mappings fail
 *   BB2DROID_FAKE_PMEM          the preservedmem table of contents `handoff` reads: "none" (no bb2droid_trace
 *                          entry), "moved" (bb2droid_trace one megabyte lower), "badsum" (entry checksum
 *                          wrong). Default: the device's five stock objects, then bb2droid_trace at
 *                          0xbfefb000, 0x80000 bytes
 *   BB2DROID_FAKE_T1_SLOW       handoff: CPU1 never reports PARKED
 *   BB2DROID_FAKE_T1_AWAY       handoff: T1 does not run from READY until T0 has given up (what a phone
 *                          did once): its heartbeat stands still, it never sees GO, and its thread
 *                          status says READY at the priority it has
 *   BB2DROID_FAKE_SCHED         "eperm": pthread_setschedparam fails with EPERM; "noget":
 *                          pthread_getschedparam fails with ESRCH (3) and writes nothing, so
 *                          the loader prints the policy it started from, 0: "?" with QNX's
 *                          policy numbers, which shim.h sets
 *   BB2DROID_FAKE_RWFAIL        writable physical mappings fail with EPERM ("kernel": only that of the
 *                          Linux kernel's breadcrumb page)
 *   BB2DROID_FAKE_RING          "bad": the kernel ring half at 0xbfffb000 does not start with its magic
 *   BB2DROID_FAKE_PMEM_REPORT   print at exit what the trace word page and the KPSS block hold
 *   BB2DROID_FAKE_TABLE_FLIP    every msync() rewrites entries 0xff0..0xff7 of the kernel table (what
 *                          the device's kernel does to its message window during system calls)
 *   BB2DROID_FAKE_KERNEL_PAGE   "stale": the kernel's breadcrumb page starts with old words
 *
 *   BB2DROID_FAKE_BIDE          the fake bide process behind /proc/1957923/as: "gone" (no
 *                          such process), "noread" (the read fails)
 *   BB2DROID_FAKE_BIDE_COUNTER  its counter word (hex, default 1a4); BB2DROID_FAKE_BIDE_COUNTER2: the value
 *                          from the second read on (a stock pet between the two looks)
 *   BB2DROID_FAKE_MONO_BASE     the clock at process start in ns; BB2DROID_FAKE_MONO_LATE: seconds the clock
 *                          jumps ahead before the second look
 *   BB2DROID_FAKE_TZBUF         the stock SCM buffer page 0x81ed0000: "other" (not the answer of a stock
 *                          pet), "nomap" (cannot be mapped)
 *   BB2DROID_FAKE_TZ_DUMP       file that gets the token table the section model found behind the blob
 *   BB2DROID_FAKE_Q20Z_DUMP     file that gets the 0x80 bytes at park page + 0x400 as the
 *                          section model found them (the Q20Z block of a kernel bundle, or zeros)
 *
 *   BB2DROID_FAKE_PARK          the "bb2droid_park" entry of the table of contents: "none", "moved" (one page
 *                          higher than the default 0xbff7b000), "small" (0x800 bytes), "badsum",
 *                          "outside" (at 0xbfe00000, not in the free tail), "onobject" (inside bb2droid_trace)
 *   BB2DROID_FAKE_T1_NOSTUB     handoff: CPU1 gets CMD_PARK but its marker never appears in the park page
 *   BB2DROID_FAKE_T1_NOBACK     handoff: CPU1 reaches the stub and never leaves it (with BB2DROID_FAKE_T1_NOSTUB:
 *                          it never shows its marker and never comes back either)
 *   BB2DROID_FAKE_T1_BADTT      handoff: CPU1 finds another TTBR0 than expected
 *   BB2DROID_FAKE_RWFAIL=park   only the writable mapping of the park page fails
 *   BB2DROID_FAKE_GPU           handoff: the GPU's clock runs for so many ms after the loader looks for the first
 *                          time, "always", or "nomap" (the register cannot be mapped). Default: stopped
 * `handoff` without --dry does not return on the device. Here the model of the section prints
 * "SHIM JUMP ..." lines (what the trampoline would have jumped to and in which state), writes
 * the payload's first stage word and leaves with _exit(0).
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <devctl.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/syspage.h>

#undef clock_gettime /* this file reads the real host clock */
#undef open          /* and the host's files */
#undef read
#undef close
#include <stdarg.h>

#include "../../loader-crit.h"
#include "../../loader-handoff.h"
#include "../../loader-table.h"

#define TMR_PA 0x0208A000u
#define PROC_PA 0x81CC8000u
#define KERN_PA 0x80258000u
#define L2_PA 0x81D00000u
#define ARENA_PA 0x90901000u /* deliberately not 16 KiB aligned */
#define ARENA_LEN 0x14000000u /* host memory behind every anonymous buffer: never reused */
#define TTBR0_VALUE (PROC_PA | 0x2Bu)
#define TTBR1_VALUE (KERN_PA | 0x2Bu)
#define SCTLR_VALUE 0x10C5787Du
#define PAGE 0x1000u

static uint32_t timer_page[PAGE / 4] __attribute__((aligned(4096)));
static uint32_t proc_l1[4096] __attribute__((aligned(4096))); /* 16 KiB so that TTBCR.N = 0 can be faked */
static uint32_t kern_l1[4096] __attribute__((aligned(4096)));
static uint32_t l2_page[PAGE / 4] __attribute__((aligned(4096)));
static uint32_t kern_l2_page[PAGE / 4] __attribute__((aligned(4096))); /* BB2DROID_FAKE_PHYS layouts */
#define KERN_L2_PA 0x80248000u
static unsigned char toc_page[PAGE] __attribute__((aligned(4096))); /* preservedmem table of contents */
#define PMEM_OBJECT_PA 0xBFEFB000u
static uint32_t pmem_object_pa = PMEM_OBJECT_PA;
#define PARK_OBJECT_PA 0xBFF7B000u
static uint32_t park_object_pa = PARK_OBJECT_PA;
static unsigned char arena[ARENA_LEN] __attribute__((aligned(4096)));
static uint32_t arena_used;
/* Fake physical memory: free runs handed out lowest first, and one record per anonymous buffer. */
struct run {
    uint32_t pa, len;
};
struct seg {
    uint32_t offset, len, pa;
    int live;
};
static struct run phys[8];
static unsigned phys_count;
static struct seg segs[96];
static unsigned seg_count;

static void phys_add(uint32_t pa, uint32_t len)
{
    phys[phys_count].pa = pa;
    phys[phys_count++].len = len;
}

static unsigned live_segs(void)
{
    unsigned i, n = 0;

    for (i = 0; i < seg_count; i++)
        n += segs[i].live ? 1u : 0u;
    return n;
}

/* The TrustZone pet: a fake bide process (its counter word behind /proc/<pid>/as)
 * and the page of the stock SCM buffer (read-only for the loader). */
#define BIDE_PID 1957923u
#define BIDE_COUNTER_VA 0x0806AF74u
#define BIDE_COUNTER 0x000001A4u
#define TZBUF_PA 0x81ED0000u
static uint32_t tzbuf_page[PAGE / 4] __attribute__((aligned(4096)));
static int as_fd = -1;
static off64_t as_at = -1;
static unsigned as_reads;
static uint32_t kpss_rw[0x1000 / 4] __attribute__((aligned(4096)));   /* what handoff wrote to the KPSS block */
static uint32_t pmem_page[0x1000 / 4] __attribute__((aligned(4096))); /* the trace word page */
static uint32_t ring_page[0x1000 / 4] __attribute__((aligned(4096))); /* start of a kernel ring half */
static uint32_t crumb_page[0x1000 / 4] __attribute__((aligned(4096))); /* the Linux kernel's breadcrumb page */
static volatile uint32_t park_page[0x1000 / 4] __attribute__((aligned(4096))); /* CPU1's park page (bb2droid_park) */
static volatile int sev_event;                                         /* CPU1's event register */

static unsigned crumb_nonzero(void)
{
    unsigned i, n = 0;

    for (i = 0; i < 0x1000 / 4; i++)
        n += crumb_page[i] != 0;
    return n;
}

static void report_pmem(void)
{
    unsigned i;

    printf("SHIM EXIT word page w0=0x%08x w1=0x%08x w80=0x%08x loader:", pmem_page[0], pmem_page[1],
           pmem_page[0x80]);
    for (i = 0xC0; i <= 0xDF; i++)
        if (pmem_page[i])
            printf(" %02x=%08x", i, pmem_page[i]);
    printf(" kpss +0x38=%u\n", kpss_rw[0x38 / 4]);
    printf("SHIM EXIT kernel breadcrumb page nonzero_words=%u\n", crumb_nonzero());
    printf("SHIM EXIT park page first_word=0x%08x magic=0x%08x state=0x%08x release=0x%08x looks=%u taken=0x%08x "
           "mode=%u cap=%u\n",
           park_page[0], park_page[OWK_MAGIC / 4], park_page[OWK_STATE / 4], park_page[OWK_RELEASE / 4],
           park_page[OWK_LOOPS / 4], park_page[OWK_TAKEN / 4], park_page[OWK_MODE / 4], park_page[OWK_CAP / 4]);
    {
        unsigned h_words = 0;

        for (i = 0; i < OWX_H_BYTES / 4; i++)
            h_words += park_page[(OWQ_OFFSET + OWQ_O_H) / 4 + i] != 0;
        printf("SHIM EXIT park page q20z magic=0x%08x h_nonzero_words=%u\n", park_page[OWQ_OFFSET / 4], h_words);
    }
}

static void report_live(void)
{
    printf("SHIM anonymous buffers still mapped at exit=%u of %u\n", live_segs(), seg_count);
}
#define KERNEL_SYSPAGE 0xFE0B0000u /* where the fake kernel sees the system page */
#define CC_HZ 27000000ull          /* the counter behind the fake ClockCycles() */
static struct syspage_entry syspage = {
    .size = 64,
    .total_size = sizeof(struct syspage_entry),
    .num_cpu = 2,
    /* As on the device: the count is reported shifted left by 32, the low word is 0. */
    .qtime = { { .cycles_per_sec = CC_HZ << 32, .nsec_inc = 976562, .timer_rate = 30517578,
                 .timer_scale = -15, .timer_load = 32, .intr = 18 } },
    .cpuinfo = { { 0, 1512, 0x67A }, { 1, 1512, 0x67A } },
    .callout_code = { 0xE59F0010u, 0xE5900000u, 0xE3A01000u, 0xE12FFF1Eu },
};
struct syspage_entry *_syspage_ptr = &syspage;

static __thread uint32_t tl_cpsr = 0x60000010u; /* USR */
static __thread uint32_t tl_cpu;
static __thread uint32_t tl_csselr = 1;
static __thread int tl_policy = SCHED_RR, tl_priority = 10;
static volatile int cpu1_policy = SCHED_RR, cpu1_priority = 10; /* the thread pinned to core 1, for its status */
static volatile int away_policy = SCHED_RR, away_priority = 10; /* the same while BB2DROID_FAKE_T1_AWAY held it */
static int self_fd = -1;                                        /* /proc/self/as */

/* Stand-ins for the code symbols. The trampoline bytes only need to be copyable.
 * Mach-O (macOS) names the data section differently from ELF (Linux) and puts an underscore
 * before every C symbol; the text below is otherwise the same for both. With ELF the
 * assembler is handed this text in the middle of the compiler's own, so the section it was in
 * is restored at the end. */
#ifdef __APPLE__
#define SHIM_DATA ".section __DATA,__data\n"
#define SHIM_DATA_END ""
#define SHIM_SYM(name) "_" #name
#else
#define SHIM_DATA ".pushsection .data\n"
#define SHIM_DATA_END ".popsection\n"
#define SHIM_SYM(name) #name
#endif
#define SHIM_LABEL(name) ".globl " SHIM_SYM(name) "\n" SHIM_SYM(name) ":\n"
__asm__(SHIM_DATA
        ".p2align 6\n"
        SHIM_LABEL(__crit_begin) " .space 128\n"
        SHIM_LABEL(crit_tramp_real) " .long 0xe3888c02\n .long 0xe5848080\n .space 280\n"
        SHIM_LABEL(crit_tramp_end_real)
        ".p2align 6\n"
        SHIM_LABEL(crit_tramp2_real) " .long 0xe3888c02\n .long 0xe5848080\n .space 248\n"
        SHIM_LABEL(crit_tramp2_end_real)
        ".p2align 6\n"
        SHIM_LABEL(crit_tramp3_real) " .long 0xe3888002\n .long 0xe5848160\n .space 232\n"
        SHIM_LABEL(crit_tramp3_ret_real) " .long 0xee015f10\n .space 28\n"
        SHIM_LABEL(crit_tramp3_end_real)
        ".p2align 6\n"
        SHIM_LABEL(crit_park_real) " .long 0xee110f10\n .long 0xe5870218\n .space 204\n"
        SHIM_LABEL(crit_park_end_real)
        SHIM_LABEL(__crit_end) " .space 64\n"
        SHIM_LABEL(__dry_begin) " .space 128\n"
        SHIM_LABEL(crit_tramp_dry) " .long 0xe3888c02\n .long 0xe5848080\n .space 280\n"
        SHIM_LABEL(crit_tramp_end_dry)
        SHIM_LABEL(__dry_end) " .space 64\n"
        SHIM_DATA_END);

static uint64_t now_ns(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static const char *fake(const char *name)
{
    const char *value = getenv(name);

    return value && *value ? value : NULL;
}

static int fake_is(const char *name, const char *want)
{
    const char *value = fake(name);

    return value && strcmp(value, want) == 0;
}

/* The GPU's core clock register (GFX3D_CC). BB2DROID_FAKE_GPU=<ms>: BB10 goes on drawing for that long after the loader
 * has mapped it, "always": it never stops, "nomap": the register cannot be mapped. Default: the clock is stopped. */
static uint32_t mmcc_page[PAGE / 4] __attribute__((aligned(PAGE)));
static uint64_t mmcc_since;
static void gpu_tick(void)
{
    const char *mode = fake("BB2DROID_FAKE_GPU");
    int on = mode && mmcc_since && (strcmp(mode, "always") == 0 ||
                                    now_ns() - mmcc_since < strtoull(mode, NULL, 10) * 1000000ull);

    mmcc_page[0x80 / 4] = on ? 0x80ff08a5u : 0x80ff08a0u;
}

/* BB2DROID_FAKE_CLOCK=stuck: the system clock does not move (a broken time base).
 * BB2DROID_FAKE_MONO_BASE=<ns>: the clock reads <ns> when the process starts (so that a state file with
 * a fixed timer_expiry_clock_ns can be tested). BB2DROID_FAKE_MONO_LATE=<s>: from the second read of
 * bide's counter on, the clock is <s> seconds ahead (time that passed before the last look). */
#define TICK_NS 976562ull
int shim_clock_gettime(int clock, struct timespec *t)
{
    static uint64_t start;
    uint64_t ns = now_ns() / TICK_NS * TICK_NS;

    (void)clock;
    if (start == 0)
        start = ns;
    if (fake("BB2DROID_FAKE_MONO_BASE"))
        ns = strtoull(fake("BB2DROID_FAKE_MONO_BASE"), NULL, 10) / TICK_NS * TICK_NS + (ns - start);
    if (fake("BB2DROID_FAKE_MONO_LATE") && as_reads >= 2)
        ns += strtoull(fake("BB2DROID_FAKE_MONO_LATE"), NULL, 10) * 1000000000ull;
    if (fake_is("BB2DROID_FAKE_CLOCK", "stuck"))
        ns = 5000000000ull;
    gpu_tick();
    t->tv_sec = (time_t)(ns / 1000000000ull);
    t->tv_nsec = (long)(ns % 1000000000ull);
    return 0;
}

/* The timer block as the first device run showed it (default), or one of the variants:
 *   BB2DROID_FAKE_TIMER=dead     the counts do not move
 *   BB2DROID_FAKE_TIMER=gptonly  DGT disabled, GPT as on the device
 *   BB2DROID_FAKE_TIMER=fast     DGT counts twice as fast as DGT_CLK_CTL says
 *   BB2DROID_FAKE_TIMER=short    DGT wraps every 4 counts
 * Device: DGT ENABLE 3, MATCH 0x2327e at 6.75 MHz; GPT ENABLE 3, MATCH 0x20 at 32768 Hz. */
#define DGT_PERIOD 0x2327Eu
#define GPT_PERIOD 0x20u
uint32_t shim_timer_reg(uint32_t offset)
{
    const char *mode = fake("BB2DROID_FAKE_TIMER");
    int dead = mode && strcmp(mode, "dead") == 0;
    uint64_t ns = dead ? 0 : now_ns(), dgt, gpt = ns * 32768ull / 1000000000ull;
    uint32_t dgt_period = mode && strcmp(mode, "short") == 0 ? 4u : DGT_PERIOD;

    dgt = ns / 4000ull * 27ull + ns % 4000ull * 27ull / 4000ull; /* 6.75 MHz without overflow */
    if (mode && strcmp(mode, "fast") == 0)
        dgt *= 2;
    switch (offset) {
    case 0x04: return GPT_PERIOD;
    case 0x08: return (uint32_t)(gpt % GPT_PERIOD);
    case 0x0C: return 3;
    case 0x24: return dgt_period;
    case 0x28:
        if (mode && strcmp(mode, "gptonly") == 0)
            return 0;
        return (uint32_t)(dgt % dgt_period);
    case 0x2C: return mode && strcmp(mode, "gptonly") == 0 ? 0 : 3;
    case 0x34: return 3;
    case 0x40: return 1;        /* AP watchdog as the stock daemon leaves it */
    case 0x44: return 0x80000000u;
    case 0x4C: return 0x18FF38u;
    case 0x5C: return 0x1B7F24u;
    default: return 0;
    }
}

__attribute__((constructor)) static void shim_init(void)
{
    const char *slot = fake("BB2DROID_FAKE_SLOT"), *layout = fake("BB2DROID_FAKE_PHYS");
    uint32_t i;

    /* Every process slot is a page table: the host's 64-bit addresses are cut to 32 bits by the
     * tool, so its own pages can land in any megabyte. */
    for (i = 0; i < 4096; i++)
        proc_l1[i] = (L2_PA + (i % 256) * 0x400u) | 1u;
    for (i = 0xFE0; i < 0xFF0; i++)
        kern_l1[i] = ((0x802u + i - 0xFE0u) << 20) | 0x40Eu;
    kern_l1[0xFFF] = 0x80270001u;
    if (slot && strcmp(slot, "conflict") == 0)
        kern_l1[ARENA_PA >> 20] = 0x80271001u;
    if (slot && strcmp(slot, "identity") == 0)
        kern_l1[ARENA_PA >> 20] = (ARENA_PA & 0xFFF00000u) | 0x1140Eu;
    if (slot && strcmp(slot, "allconflict") == 0)
        for (i = 0x800; i < 0xFE0; i++)
            kern_l1[i] = 0x80271001u;
    if (!layout) {
        phys_add(ARENA_PA, 0x3F000000u);
    } else {
        for (i = 0x81C; i <= 0x90B; i++) /* as read on the phone */
            kern_l1[i] = (KERN_L2_PA | 1u) + (i - 0x81Cu) * 0x400u;
        for (i = 0; i < PAGE / 4; i++)
            kern_l2_page[i] = 0x8765445Eu; /* a small page of some other memory */
        if (strcmp(layout, "device") == 0) {
            phys_add(0x82D20000u, 0x00060000u);
            phys_add(0x83000000u, 0x03400000u);
            phys_add(0x8EC00000u, 0x00B00000u);
            phys_add(0x8F800000u, 0x00300000u);
            phys_add(0x8FE00000u, 0x2F3F6000u);
        } else if (strcmp(layout, "low8") == 0) {
            phys_add(0x82D20000u, 0x00010000u);
            phys_add(0x83000000u, 0x07000000u);
            phys_add(0x8FE00000u, 0x2F3F6000u);
        } else if (strcmp(layout, "fragmented") == 0) {
            phys_add(0x82D20000u, 0x00010000u);
            phys_add(0x83000000u, 0x00400000u);
            phys_add(0x84000000u, 0x00400000u);
            phys_add(0x85000000u, 0x00400000u);
            phys_add(0x91000000u, 0x00400000u);
        } else if (strcmp(layout, "exhausted") == 0) {
            phys_add(0x82D20000u, 0x00010000u);
            phys_add(0x83000000u, 0x02800000u);
        } else {
            fprintf(stderr, "shim: unknown BB2DROID_FAKE_PHYS %s\n", layout);
            abort();
        }
    }
    {
        static const struct {
            const char *name;
            uint32_t offset, size;
        } stock[] = { { "slogger2_preserved", 0x1000, 0x901000 }, { "slogger", 0x902000, 0x200000 },
                      { "CPU_DLL", 0xB02000, 0x14 }, { "sanity_reset", 0xB03000, 0x100 },
                      { "core_dump", 0xB04000, 0x200000 }, { "bb2droid_trace", 0xD04000, 0x80000 },
                      { "bb2droid_park", 0xD84000, 0x1000 } };
        const char *pmem = fake("BB2DROID_FAKE_PMEM"), *park = fake("BB2DROID_FAKE_PARK");
        unsigned n = sizeof(stock) / sizeof(stock[0]), k, at = 0;

        if (pmem && strcmp(pmem, "moved") == 0)
            pmem_object_pa -= 0x100000u;
        if (park && strcmp(park, "moved") == 0)
            park_object_pa += 0x1000u;
        if (park && strcmp(park, "outside") == 0)
            park_object_pa = 0xBFE00000u;
        if (park && strcmp(park, "onobject") == 0)
            park_object_pa = pmem_object_pa + 0x3000u;
        for (i = 0; i < n; i++) {
            unsigned char *e = toc_page + at * 0x60u;
            uint32_t offset = i == 5 ? pmem_object_pa - 0xBF1F7000u : i == 6 ? park_object_pa - 0xBF1F7000u :
                              stock[i].offset;
            uint32_t size = i == 6 && park && strcmp(park, "small") == 0 ? 0x800u : stock[i].size, sum = 0;

            if ((i == 5 && pmem && strcmp(pmem, "none") == 0) || (i == 6 && park && strcmp(park, "none") == 0))
                continue;
            at++;
            e[0] = 0xEF, e[1] = 0xBE, e[2] = 0xEF, e[3] = 0xBE;
            memcpy(e + 0x08, &offset, 4);
            memcpy(e + 0x10, &size, 4);
            strcpy((char *)e + 0x18, stock[i].name);
            for (k = 0; k < 0x58; k++)
                sum += e[k];
            if ((i == 5 && pmem && strcmp(pmem, "badsum") == 0) || (i == 6 && park && strcmp(park, "badsum") == 0))
                sum++;
            memcpy(e + 0x58, &sum, 4);
        }
        park_page[0] = 0x0BADC0DEu; /* an earlier boot's leftovers: --check must leave them */
        park_page[OWK_STATE / 4] = 0x4B500001u;
        pmem_page[0] = 0x57443242u; /* an earlier run's trace: a rehearsal must leave it alone */
        pmem_page[1] = 0x11110000u;
        pmem_page[0x80] = 0x51320080u;
    }
    ring_page[0] = fake_is("BB2DROID_FAKE_RING", "bad") ? 0 : 0xBEEFEEEEu;
    tzbuf_page[0] = 0xCu; /* what a stock pet leaves */
    tzbuf_page[1] = 0xCu;
    tzbuf_page[2] = fake_is("BB2DROID_FAKE_TZBUF", "other") ? 0 : 1u;
    tzbuf_page[3] = 0x0003F840u;
    if (fake_is("BB2DROID_FAKE_KERNEL_PAGE", "stale")) {
        crumb_page[0] = 0x42303251u;
        crumb_page[1] = 0x00000007u;
        crumb_page[100] = 0x12345678u;
    }
    if (fake("BB2DROID_FAKE_PMEM_REPORT"))
        atexit(report_pmem);
    if (fake("BB2DROID_FAKE_LIVE_REPORT"))
        atexit(report_live);
    for (i = 0; i < PAGE / 4; i++)
        l2_page[i] = 0x90900000u | 0xC7Eu; /* small page, region 7, shared, nG */
    if (fake("BB2DROID_FAKE_NCPU"))
        syspage.num_cpu = (unsigned short)strtoul(fake("BB2DROID_FAKE_NCPU"), NULL, 10);
    syspage.system_private[0].kern_syspageptr = (struct syspage_entry *)(uintptr_t)KERNEL_SYSPAGE;
    syspage.arm_cpu[0].clock_cycles = (uint64_t (*)(void))(uintptr_t)(
        KERNEL_SYSPAGE + (uint32_t)offsetof(struct syspage_entry, callout_code));
    if (fake_is("BB2DROID_FAKE_CLOCK", "plain")) { /* an ordinary 64-bit cycle counter, no callout */
        syspage.qtime[0].cycles_per_sec = 1000000000ull;
        syspage.cpuinfo[0].flags = syspage.cpuinfo[1].flags = 0x47A;
        syspage.arm_cpu[0].clock_cycles = NULL;
    }
}

/* ------------------------------------------------------------------ QNX calls */

uint64_t ClockCycles(void)
{
    uint64_t ns = now_ns();

    if (fake_is("BB2DROID_FAKE_CLOCK", "plain"))
        return ns;
    /* a 32-bit hardware count in the upper word, as cycles_per_sec says */
    return (uint64_t)(uint32_t)(ns / 1000ull * 27ull + ns % 1000ull * 27ull / 1000ull) << 32;
}

int ThreadCtl(int command, void *data)
{
    if (fake("BB2DROID_FAKE_CTLFAIL")) {
        errno = EPERM;
        return -1;
    }
    if (command == _NTO_TCTL_RUNMASK) {
        uint32_t cpu = (uint32_t)__builtin_ctz((unsigned)(uintptr_t)data);

        if (cpu == 1 && fake("BB2DROID_FAKE_CPU1_OFFLINE"))
            for (;;)
                pause();
        if (!(cpu == 1 && fake("BB2DROID_FAKE_CPU1_STUCK0")))
            tl_cpu = cpu;
        return 0;
    }
    if (command == _NTO_TCTL_IO_PRIV) {
        if (!fake("BB2DROID_FAKE_NOPRIV"))
            tl_cpsr = 0x6000001Fu;
        return 0;
    }
    errno = EINVAL;
    return -1;
}

uint32_t shim_cpsr(void)
{
    return tl_cpsr;
}

static uint32_t ccsidr_of(uint32_t csselr)
{
    return csselr == 0 ? 0xA007E01Au : csselr == 1 ? 0x2007E01Au : 0x701FE03Au;
}

uint32_t shim_cp15(const char *name)
{
    static const struct {
        const char *name;
        uint32_t value;
    } table[] = {
        { "MIDR", 0x511F04D4u }, { "CTR", 0x8054C004u }, { "SCTLR", SCTLR_VALUE }, { "ACTLR", 0 },
        { "TTBR0", TTBR0_VALUE }, { "TTBR1", TTBR1_VALUE }, { "DACR", 1 }, { "NMRR", 0x40E040E0u },
        { "VBAR", 0x2E027C60u }, { "CONTEXTIDR", 0xC7 }, { "CLIDR", 0x0A200023u },
    };
    size_t i;

    if ((tl_cpsr & 0x1Fu) != 0x1Fu)
        raise(SIGILL); /* a CP15 read in USR mode is an undefined instruction */
    if (strcmp(name, "MPIDR") == 0)
        return 0x80000000u | tl_cpu;
    if (strcmp(name, "TTBCR") == 0)
        return fake("BB2DROID_FAKE_TTBCR") ? (uint32_t)strtoul(fake("BB2DROID_FAKE_TTBCR"), NULL, 16) : 1;
    if (strcmp(name, "PRRR") == 0)
        return fake("BB2DROID_FAKE_PRRR") ? (uint32_t)strtoul(fake("BB2DROID_FAKE_PRRR"), NULL, 16) : 0xFF0A81A8u;
    if (strcmp(name, "CSSELR") == 0)
        return tl_csselr;
    if (strcmp(name, "CCSIDR") == 0)
        return ccsidr_of(tl_csselr);
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (strcmp(name, table[i].name) == 0)
            return table[i].value;
    fprintf(stderr, "shim: unknown CP15 register %s\n", name);
    abort();
}

void *shim_mmap64(void *address, size_t length, int prot, int flags, int fd, off64_t offset)
{
    uint32_t pa = (uint32_t)offset;

    (void)address;
    (void)fd;
    if (!(flags & MAP_PHYS)) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if (flags & MAP_ANON) {
        void *result = arena + arena_used;
        unsigned r;

        if ((prot & PROT_EXEC) && fake("BB2DROID_FAKE_NOEXEC")) {
            errno = EPERM;
            return MAP_FAILED;
        }
        for (r = 0; r < phys_count && phys[r].len < length; r++)
            ;
        if (fake("BB2DROID_FAKE_MAXALLOC") && length > strtoul(fake("BB2DROID_FAKE_MAXALLOC"), NULL, 16))
            r = phys_count;
        if (r == phys_count || length > ARENA_LEN - arena_used ||
            seg_count == sizeof(segs) / sizeof(segs[0])) {
            errno = ENOMEM;
            return MAP_FAILED;
        }
        segs[seg_count].offset = arena_used;
        segs[seg_count].len = (uint32_t)length;
        segs[seg_count].pa = phys[r].pa;
        segs[seg_count++].live = 1;
        phys[r].pa += (uint32_t)length;
        phys[r].len -= (uint32_t)length;
        arena_used += (uint32_t)length;
        return result;
    }
    if (prot & PROT_WRITE) {
        /* Only what the policy of handoff allows may ever be asked for. */
        if (prot != (PROT_READ | PROT_WRITE | PROT_NOCACHE) || length != PAGE ||
            (pa != TMR_PA && pa != pmem_object_pa && pa != pmem_object_pa + 0x1000u && pa != park_object_pa)) {
            fprintf(stderr, "shim: writable physical mapping of pa=0x%08x requested\n", pa);
            abort();
        }
        if (fake_is("BB2DROID_FAKE_RWFAIL", "park") ? pa == park_object_pa :
            fake("BB2DROID_FAKE_RWFAIL") && (!fake_is("BB2DROID_FAKE_RWFAIL", "kernel") || pa == pmem_object_pa + 0x1000u)) {
            errno = EPERM;
            return MAP_FAILED;
        }
        return pa == TMR_PA ? (void *)kpss_rw : pa == pmem_object_pa ? (void *)pmem_page :
               pa == park_object_pa ? (void *)park_page : (void *)crumb_page;
    }
    if (prot & PROT_EXEC) {
        fprintf(stderr, "shim: executable physical mapping requested\n");
        abort();
    }
    if (pa == 0xBF1F7000u && length <= PAGE)
        return toc_page;
    if (pa == TZBUF_PA && length <= PAGE && !fake_is("BB2DROID_FAKE_TZBUF", "nomap")) {
        printf("SHIM tz buffer page mapped read-only (prot=0x%x)\n", (unsigned)prot);
        return tzbuf_page;
    }
    if (pa == 0xBFFFB000u && length <= PAGE)
        return ring_page;
    if (pa == 0x04000000u && length <= PAGE && !fake_is("BB2DROID_FAKE_GPU", "nomap")) {
        mmcc_since = now_ns();
        gpu_tick();
        return mmcc_page;
    }
    if (pa == TMR_PA && length <= PAGE)
        return timer_page;
    if (pa == PROC_PA && length <= sizeof(proc_l1))
        return proc_l1;
    if (pa == KERN_PA && length <= sizeof(kern_l1))
        return kern_l1;
    if (pa >= L2_PA && pa < L2_PA + 0x100000u && length <= PAGE)
        return l2_page;
    if (pa >= KERN_L2_PA && pa < KERN_L2_PA + 0xF0u * 0x400u && length <= PAGE)
        return kern_l2_page;
    errno = ENXIO;
    return MAP_FAILED;
}

/* /proc/<pid>/as of the fake bide: only O_RDONLY, only its pid, only 4 bytes at the counter.
 *   BB2DROID_FAKE_BIDE=gone      the process does not exist
 *   BB2DROID_FAKE_BIDE=noread    the read fails
 *   BB2DROID_FAKE_BIDE_COUNTER=<hex>   what every read returns (default 0x1a4)
 *   BB2DROID_FAKE_BIDE_COUNTER2=<hex>  what the second and later reads return (a pet between the looks) */
int shim_open(const char *path, int flags, ...)
{
    int mode = 0;

    if (strncmp(path, "/proc/", 6) == 0) {
        char want[40];

        if (flags != O_RDONLY) {
            fprintf(stderr, "shim: %s opened with flags 0x%x: only O_RDONLY may be asked for\n", path, flags);
            abort();
        }
        if (strcmp(path, "/proc/self/as") == 0) /* the loader's own threads: devctl below */
            return self_fd = open("/dev/null", O_RDONLY);
        snprintf(want, sizeof(want), "/proc/%u/as", BIDE_PID);
        if (strcmp(path, want) != 0 || fake_is("BB2DROID_FAKE_BIDE", "gone")) {
            errno = ENOENT;
            return -1;
        }
        as_fd = open("/dev/null", O_RDONLY);
        as_at = -1;
        return as_fd;
    }
    if (flags & O_CREAT) {
        va_list list;

        va_start(list, flags);
        mode = va_arg(list, int);
        va_end(list);
    }
    return open(path, flags, mode);
}

off64_t shim_lseek64(int fd, off64_t offset, int whence)
{
    if (fd < 0 || fd != as_fd || whence != SEEK_SET) {
        fprintf(stderr, "shim: lseek64 on something that is not /proc/<pid>/as, or not SEEK_SET\n");
        abort();
    }
    as_at = offset;
    return offset;
}

ssize_t shim_read(int fd, void *buffer, size_t length)
{
    if (fd >= 0 && fd == as_fd) {
        uint32_t value = BIDE_COUNTER;

        if (length != 4) {
            fprintf(stderr, "shim: read of %zu bytes from /proc/<pid>/as (only the counter word)\n", length);
            abort();
        }
        as_reads++;
        if (fake("BB2DROID_FAKE_BIDE_COUNTER"))
            value = (uint32_t)strtoul(fake("BB2DROID_FAKE_BIDE_COUNTER"), NULL, 16);
        if (as_reads >= 2 && fake("BB2DROID_FAKE_BIDE_COUNTER2"))
            value = (uint32_t)strtoul(fake("BB2DROID_FAKE_BIDE_COUNTER2"), NULL, 16);
        if (fake_is("BB2DROID_FAKE_BIDE", "noread") || as_at != (off64_t)BIDE_COUNTER_VA) {
            printf("SHIM bide counter read %u at 0x%llx: nothing there\n", as_reads, (unsigned long long)as_at);
            errno = EIO;
            return -1;
        }
        printf("SHIM bide counter read %u at 0x%08x -> 0x%08x\n", as_reads, BIDE_COUNTER_VA, value);
        memcpy(buffer, &value, 4);
        return 4;
    }
    return read(fd, buffer, length);
}

int shim_close(int fd)
{
    if (fd >= 0 && fd == as_fd)
        as_fd = -1;
    if (fd >= 0 && fd == self_fd)
        self_fd = -1;
    return close(fd);
}

/* The status of one thread of the loader: asked only about T1, right after a not-parked return. */
int devctl(int fd, int command, void *data, size_t bytes, int *info)
{
    procfs_status *status = data;

    (void)info;
    if (fd < 0 || fd != self_fd || command != DCMD_PROC_TIDSTATUS || bytes != sizeof(*status)) {
        fprintf(stderr, "shim: devctl that is not DCMD_PROC_TIDSTATUS on /proc/self/as\n");
        abort();
    }
    /* A thread that was kept off its core is still READY, as it was scheduled then, when T0 asks (the
     * model's T1 may have ended by now). Any other T1 has returned: STATE_DEAD. */
    status->state = fake("BB2DROID_FAKE_T1_AWAY") ? 2 : 0;
    status->priority = status->real_priority = (uint8_t)(status->state ? away_priority : cpu1_priority);
    status->policy = (uint8_t)(status->state ? away_policy : cpu1_policy);
    status->last_cpu = 1;
    return 0;
}

int shim_pthread_getschedparam(pthread_t thread, int *policy, struct sched_param *param)
{
    (void)thread;
    if (fake_is("BB2DROID_FAKE_SCHED", "noget"))
        return ESRCH;
    *policy = tl_policy;
    param->sched_priority = tl_priority;
    return 0;
}

int shim_pthread_setschedparam(pthread_t thread, int policy, const struct sched_param *param)
{
    (void)thread;
    if (fake_is("BB2DROID_FAKE_SCHED", "eperm"))
        return EPERM;
    tl_policy = policy;
    tl_priority = param->sched_priority;
    if (tl_cpu == 1) {
        cpu1_policy = policy;
        cpu1_priority = param->sched_priority;
    }
    printf("SHIM sched cpu=%u policy=%s priority=%d\n", tl_cpu,
           policy == SCHED_FIFO ? "FIFO" : policy == SCHED_RR ? "RR" : "?", param->sched_priority);
    return 0;
}

/* The record of the live anonymous buffer that holds [p, p + length), or NULL. */
static struct seg *seg_of(const unsigned char *p, size_t length)
{
    unsigned i;

    for (i = 0; i < seg_count; i++)
        if (segs[i].live && p >= arena + segs[i].offset &&
            p + length <= arena + segs[i].offset + segs[i].len)
            return &segs[i];
    return NULL;
}

int shim_munmap(void *address, size_t length)
{
    const unsigned char *p = address;
    struct seg *seg;

    if (p < arena || p >= arena + ARENA_LEN)
        return 0; /* a read-only view of a fake table */
    seg = seg_of(p, length);
    if (!seg || p != arena + seg->offset || length != seg->len) {
        fprintf(stderr, "shim: munmap of something that is not one whole anonymous buffer\n");
        abort();
    }
    seg->live = 0; /* the physical run is not handed out again */
    return 0;
}

int shim_mem_offset64(const void *address, int fd, size_t length, off64_t *offset, size_t *contiguous)
{
    const unsigned char *p = address;

    const struct seg *seg = seg_of(p, length);

    (void)fd;
    if (!seg) {
        errno = EINVAL;
        return -1;
    }
    *offset = (off64_t)seg->pa + (p - (arena + seg->offset));
    *contiguous = length;
    if (fake("BB2DROID_FAKE_SHORTRUN") && length > 0x200000u)
        *contiguous = 0x200000u;
    return 0;
}

int shim_msync(void *address, size_t length, int flags)
{
    unsigned i;

    (void)address;
    (void)length;
    (void)flags;
    if (fake("BB2DROID_FAKE_TABLE_FLIP")) /* the kernel moved its message window during the call */
        for (i = 0xFF0; i <= 0xFF7; i++)
            kern_l1[i] = ((kern_l1[i] & 0xFFFFFC00u) + 0x00004000u) | 1u;
    return 0;
}

int shim_mlockall(int flags)
{
    (void)flags;
    if (fake("BB2DROID_FAKE_NOMLOCK")) {
        errno = EPERM;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ models of the sections */

static void model_fault(const char *what)
{
    printf("MODEL FAULT %s (on the device this would be an abort inside the masked section)\n", what);
    fflush(stdout);
    abort();
}

static unsigned char *arena_at(uint32_t pa, uint32_t length)
{
    unsigned i;

    for (i = 0; i < seg_count; i++)
        if (segs[i].live && pa >= segs[i].pa && pa - segs[i].pa <= segs[i].len &&
            length <= segs[i].len - (pa - segs[i].pa))
            return arena + segs[i].offset + (pa - segs[i].pa);
    model_fault("a register points outside memory this process still has mapped");
    return NULL;
}

static uint32_t timer_read(uint32_t timer_va)
{
    if (timer_va == (uint32_t)(uintptr_t)&timer_page[0x28 / 4])
        return shim_timer_reg(0x28);
    if (timer_va == (uint32_t)(uintptr_t)&timer_page[0x08 / 4])
        return shim_timer_reg(0x08);
    model_fault("timer_va is not a timer COUNT register");
    return 0;
}

static uint32_t sample(uint32_t timer_va)
{
    return timer_va ? timer_read(timer_va) : 0;
}

static uint32_t no_ticks; /* for the waits that use no timer */

/* The WAITEQ macro of loader-crit-body.inc: *left ticks are counted down across the wraps of a
 * clear-on-match timer (period ticks each). */
static uint32_t waiteq(const volatile uint32_t *word, uint32_t value, uint32_t *count,
                       uint32_t timer_va, uint32_t previous, uint32_t *left, uint32_t period)
{
    if (*count == 0)
        *count = 1;
    for (;;) {
        uint32_t now, step;

        if (*word != value)
            return WAIT_CHANGED;
        if (--*count == 0)
            return WAIT_COUNT;
        if ((*count & 0xFFu) || !timer_va)
            continue;
        now = timer_read(timer_va);
        step = now - previous;
        if (now < previous)
            step += period;
        previous = now;
        if (step < *left) {
            *left -= step;
            continue;
        }
        *left = 0;
        return WAIT_TIMER;
    }
}

static void mask(struct crit_args *a, int dry, uint32_t *before, uint32_t *masked)
{
    (void)a;
    *before = tl_cpsr;
    if (!dry) /* BB2DROID_FAKE_NOAMASK: the A bit cannot be changed (SCR.AW = 0) */
        tl_cpsr |= fake("BB2DROID_FAKE_NOAMASK") ? 0xC0u : fake("BB2DROID_FAKE_NOFMASK") ? 0x180u : 0x1C0u;
    *masked = tl_cpsr;
}

static uint32_t unmask(uint32_t before)
{
    tl_cpsr = (tl_cpsr & ~0x1C0u) | (before & 0x1C0u);
    return tl_cpsr;
}

static int on_core(uint32_t expect, uint32_t *store)
{
    *store = 0x80000000u | tl_cpu;
    return tl_cpu == expect;
}

static int m_irqoff(struct crit_args *a, int dry)
{
    uint32_t count = a->hold_iters, left = a->hold_ticks, start;
    int rc = CRIT_OK;

    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
    } else {
        a->t_start = start = sample(a->timer_va);
        a->exit_reason = waiteq(&a->never, 0, &count, a->timer_va, start, &left, a->timer_period);
        a->iters_left = count;
        a->ticks_left = left;
        a->t_end = sample(a->timer_va);
    }
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    return rc;
}

static int m_rally_t1(struct crit_args *a, int dry)
{
    uint32_t count = a->t1_go_iters, state;
    int rc = CRIT_OK;

    a->t1_cpsr_before = tl_cpsr;
    a->t1_state = T1_READY;
    if (waiteq(&a->t0_cmd, CMD_IDLE, &count, 0, 0, &no_ticks, 0) != WAIT_CHANGED) {
        a->t1_go_left = count;
        state = T1_TIMEOUT;
        rc = CRIT_E_T1_TIMEOUT;
    } else if (a->t1_go_left = count, a->t0_cmd != CMD_GO) {
        state = T1_ABORTED;
        rc = CRIT_E_T1_ABORTED;
    } else {
        mask(a, dry, &a->t1_cpsr_before, &a->t1_cpsr_masked);
        if (!on_core(a->t1_expect_cpu, &a->t1_mpidr)) {
            state = T1_WRONGCPU;
            rc = CRIT_E_WRONGCPU;
        } else {
            a->t1_state = T1_PARKED;
            count = a->t1_rel_iters;
            a->t1_exit_reason = waiteq(&a->t0_cmd, CMD_GO, &count, 0, 0, &no_ticks, 0);
            a->t1_rel_left = count;
            state = T1_DONE;
        }
        a->t1_cpsr_after = unmask(a->t1_cpsr_before);
    }
    a->t1_result = (uint32_t)rc;
    a->t1_state = state;
    return rc;
}

/* GO, then wait for PARKED. Returns 0 when T1 is parked. */
static int rally_go(struct crit_args *a)
{
    uint32_t count = a->poll_iters;

    a->t0_cmd = CMD_GO;
    (void)waiteq(&a->t1_state, T1_READY, &count, 0, 0, &no_ticks, 0);
    a->poll_left = count;
    a->t1_seen = a->t1_state;
    return a->t1_seen == T1_PARKED ? 0 : -1;
}

static int m_rally_t0(struct crit_args *a, int dry)
{
    uint32_t count = a->hold_iters, left = a->hold_ticks, start;
    int rc = CRIT_OK;

    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
        a->t0_cmd = CMD_ABORT;
    } else {
        a->t_start = sample(a->timer_va);
        if (rally_go(a) != 0) {
            rc = CRIT_E_NOPARK;
            a->t0_cmd = CMD_ABORT;
        } else {
            a->t_rally = start = sample(a->timer_va);
            a->exit_reason = waiteq(&a->never, 0, &count, a->timer_va, start, &left, a->timer_period);
            a->iters_left = count;
            a->ticks_left = left;
            a->t_end = sample(a->timer_va);
            if (!fake("BB2DROID_FAKE_T0_NORELEASE")) /* T0 "dies" after the hold: T1 must free itself */
                a->t0_cmd = CMD_RELEASE;
        }
    }
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    return rc;
}

static int m_cache(struct crit_args *a, int dry)
{
    int rc = CRIT_OK, level;

    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
    } else {
        a->csselr_save = tl_csselr;
        a->clidr = 0x0A200023u;
        for (level = 0; level < 3; level++)
            a->ccsidr[level] = ccsidr_of(dry ? tl_csselr : (uint32_t)level);
        a->csselr_after = tl_csselr;
    }
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    return rc;
}

static uint32_t setway_count(int dry)
{
    uint32_t total = 0, level;

    for (level = 0; level < 2; level++) { /* CLIDR 0x0a200023: L1 separate, L2 unified, LoC = 2 */
        uint32_t value = ccsidr_of(dry ? tl_csselr : level << 1);

        total += (((value >> 3) & 0x3FFu) + 1) * (((value >> 13) & 0x7FFFu) + 1);
    }
    return total;
}

static int m_flush(struct crit_args *a, int dry)
{
    int rc = CRIT_OK;

    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
    } else {
        a->t_start = sample(a->timer_va);
        a->csselr_save = tl_csselr;
        a->clidr = 0x0A200023u;
        a->setway_ops = setway_count(dry);
        a->csselr_after = tl_csselr;
        a->t_end = sample(a->timer_va);
    }
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    return rc;
}

static uint32_t current_ttbcr(void)
{
    return fake("BB2DROID_FAKE_TTBCR") ? (uint32_t)strtoul(fake("BB2DROID_FAKE_TTBCR"), NULL, 16) : 1;
}

static int m_ttbr(struct crit_args *a, int dry)
{
    uint32_t crumb = CR_MASKED;
    int rc = CRIT_OK;

    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    a->ttbr0_seen = TTBR0_VALUE;
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
    } else if (a->exp_ttbr0 != TTBR0_VALUE) {
        rc = CRIT_E_TTBR0;
    } else if ((a->ttbcr_seen = current_ttbcr()) != a->exp_ttbcr) {
        rc = CRIT_E_TTBCR;
    } else {
        a->t_start = sample(a->timer_va);
        if (!dry) {
            uint32_t size = 0x4000u >> (a->exp_ttbcr & 7u);
            const uint32_t *copy = (const uint32_t *)(const void *)arena_at(a->new_ttbr0 & ~(size - 1), size);

            if ((a->new_ttbr0 & (size - 1)) != 0x2Bu || memcmp(copy, proc_l1, size) != 0)
                model_fault("ttbr: the new TTBR0 is not an exact copy of the process table");
            if (a->clean_va != (uint32_t)(uintptr_t)copy || a->clean_len != size)
                model_fault("ttbr: the range cleaned to memory is not the table copy");
        }
        a->ttbr0_inside = dry ? TTBR0_VALUE : a->new_ttbr0;
        a->probe_got = a->probe;
        a->ttbr0_after = TTBR0_VALUE;
        a->t_end = sample(a->timer_va);
        crumb |= CR_CHECKED | CR_TRAMP_PREP | CR_TTBR0_SW | CR_TLB1 | CR_PROBE | CR_TTBR0_RS | CR_TLB2;
    }
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    a->crumb = crumb | CR_UNMASKED;
    return rc;
}

static int m_mmucycle(struct crit_args *a, int dry)
{
    const unsigned char *source = dry ? crit_tramp_dry : crit_tramp_real;
    uint32_t crumb = CR_MASKED, first_word, i;
    int rc = CRIT_OK;

    memcpy(&first_word, source, 4);
    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    a->ttbr0_seen = TTBR0_VALUE;
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
    } else if (a->exp_ttbr0 != TTBR0_VALUE) {
        rc = CRIT_E_TTBR0;
    } else if ((a->ttbcr_seen = current_ttbcr()) != a->exp_ttbcr) {
        rc = CRIT_E_TTBCR;
    } else {
        crumb |= CR_CHECKED;
        a->t_start = sample(a->timer_va);
        if (!(a->flags & F_SOLO)) {
            if (rally_go(a) != 0)
                rc = CRIT_E_NOPARK;
            else
                crumb |= CR_RALLIED;
        }
    }
    if (rc == CRIT_OK) {
        a->t_rally = sample(a->timer_va);
        if (a->stage < 2 || a->stage > 5)
            model_fault("mmucycle: stage outside 2..5");
        if (live_segs() != 1)
            model_fault("mmucycle: buffers of the placement search are still mapped");
        if (!dry) {
            const uint32_t *full = (const uint32_t *)(const void *)arena_at(a->new_ttbr0 & ~0x3FFFu, 0x4000);
            uint32_t slot = a->tramp_entry >> 20, section = full[slot];

            if ((a->new_ttbr0 & 0x3FFFu) != 0x2Bu)
                model_fault("mmucycle: the full table is not 16 KiB aligned");
            if (a->clean_va != (uint32_t)(uintptr_t)full || a->clean_len < 0x4000u + a->tramp_len ||
                a->clean_len > 0x5000u)
                model_fault("mmucycle: the range cleaned to memory is not the table and the trampoline");
            for (i = 0; i < 4096; i++)
                if (i != slot && full[i] != (i < 2048 ? proc_l1[i] : kern_l1[i]))
                    model_fault("mmucycle: the full table differs from the live tables");
            if (a->stage >= 3) {
                if (tbl_kind(section) != TBL_SECT || (section & 0xFFF00000u) != (a->tramp_entry & 0xFFF00000u) ||
                    (section & (1u << 4)) || ((section >> 10) & 3u) != 1u || (section & (1u << 15)) ||
                    ((section >> 5) & 0xFu) != 0)
                    model_fault("mmucycle: no executable PL1 identity section for the trampoline");
                if (memcmp(arena_at(a->tramp_entry, a->tramp_len), source, a->tramp_len) != 0)
                    model_fault("mmucycle: the trampoline copy differs from the code");
            }
        }
        if (a->stage >= 3) {
            if ((uint32_t)(uintptr_t)(arena + (a->tramp_va - (uint32_t)(uintptr_t)arena)) != a->tramp_va ||
                a->tramp_len != (uint32_t)((dry ? crit_tramp_end_dry : crit_tramp_end_real) - source))
                model_fault("mmucycle: trampoline address or length");
            crumb |= CR_IDENT_READ | CR_TRAMP_IN | CR_TRAMP_OUT | CR_BACK;
            a->probe_ident = first_word;
        }
        if (a->stage >= 5)
            crumb |= CR_CLEAN_DONE;
        if (a->stage >= 4) {
            crumb |= CR_M_OFF_NEXT | CR_M_BACK;
            a->sctlr_before = SCTLR_VALUE;
            a->sctlr_offval = SCTLR_VALUE & ~1u;
            a->sctlr_read_off = dry ? SCTLR_VALUE : SCTLR_VALUE & ~1u;
        }
        crumb |= CR_TRAMP_PREP | CR_TTBR0_SW | CR_TTBCR_SW | CR_TLB1 | CR_PROBE | CR_TTBCR_RS | CR_TTBR0_RS |
                 CR_TLB2;
        a->ttbr0_inside = dry ? TTBR0_VALUE : a->new_ttbr0;
        a->ttbcr_inside = dry ? a->ttbcr_seen : 0;
        a->probe_got = a->probe;
        a->ttbr0_after = TTBR0_VALUE;
        a->ttbcr_after = a->ttbcr_seen;
        a->sctlr_after = SCTLR_VALUE;
        a->t_end = sample(a->timer_va);
        if (!(a->flags & F_SOLO)) {
            a->t0_cmd = CMD_RELEASE;
            crumb |= CR_RELEASED;
        }
    } else {
        a->t0_cmd = CMD_ABORT;
    }
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    a->crumb = crumb | CR_UNMASKED;
    return rc;
}

static void stage_word(const struct crit_args *a, uint32_t stage);

/* What the model waits for in real time where the device counts calibrated iterations. */
#define MODEL_WAIT_US 300000u

/* CMD_PARK on CPU1: the checks of handoff_t1, trampoline 3 and the stub in the park page, as far as
 * a model can follow them. Returns the T1 state to end with (T1_DONE after the way back). In a
 * real run the process ends in the model of T0 while this thread is in the stub's loop. */
static uint32_t m_park_path(struct crit_args *a, int *rc)
{
    const uint32_t tramp3_len = (uint32_t)(crit_tramp3_end_real - crit_tramp3_real);
    const uint32_t stub_len = (uint32_t)(crit_park_end_real - crit_park_real);
    const uint32_t ret = a->tramp_entry + OW_TRAMP3_OFFSET + (uint32_t)(crit_tramp3_ret_real - crit_tramp3_real);
    uint32_t param[OWP_SIZE / 4], crumb = 0, target, state, count, looks = 0, cap, mode;
    int rehearsal = !(a->flags & F_OW_JUMP);

    a->t1_ttbr0_seen = fake("BB2DROID_FAKE_T1_BADTT") ? TTBR0_VALUE + 0x4000u : TTBR0_VALUE;
    if (a->t1_ttbr0_seen != a->exp_ttbr0 || (a->t1_ttbcr_seen = current_ttbcr()) != a->exp_ttbcr) {
        *rc = CRIT_E_TTBR0;
        return T1_BADTT;
    }
    crumb |= T1CR_TABLE;
    if (a->tramp3_entry != a->tramp_entry + OW_TRAMP3_OFFSET || tramp3_len > OW_PARAM_OFFSET - OW_TRAMP3_OFFSET ||
        memcmp(arena_at(a->tramp3_entry, tramp3_len), crit_tramp3_real, tramp3_len) != 0)
        model_fault("handoff: the copy of trampoline 3 is not where tramp3_entry says");
    if (a->park_ret != ret)
        model_fault("handoff: park_ret is not the return entry of the trampoline 3 copy");
    memcpy(&a->t1_probe_ident, arena_at(a->tramp3_entry, 4), 4);
    memcpy(param, arena_at(a->ow_param, OWP_SIZE), sizeof(param));
    if (param[OWP_PARK_PA / 4] != park_object_pa || a->park_va != (uint32_t)(uintptr_t)park_page)
        model_fault("handoff: the parameter block or park_va does not name the park page");
    crumb |= T1CR_TRAMP_IN;
    a->t1_crumb = crumb;
    a->t1_csselr_save = tl_csselr;
    a->t1_sctlr_before = SCTLR_VALUE;
    /* --- the stub: what the page must hold when CPU1 gets there */
    mode = park_page[OWK_MODE / 4];
    cap = park_page[OWK_CAP / 4];
    if (stub_len > OWK_CODE_MAX || memcmp((const void *)park_page, crit_park_real, stub_len) != 0)
        model_fault("handoff: the park page does not start with the stub's code");
    if (park_page[OWK_MAGIC / 4] != OWK_MAGIC_VALUE || (mode != OWK_MODE_WFE && mode != OWK_MODE_POLL) ||
        park_page[OWK_WORDS_PA / 4] != (a->words_va ? pmem_object_pa : 0) ||
        park_page[OWK_REHEARSAL / 4] != (uint32_t)rehearsal)
        model_fault("handoff: the park page's words (magic, mode, trace page, rehearsal flag)");
    if (cap != 0 ? (!rehearsal || mode != OWK_MODE_POLL || park_page[OWK_CAP_ADDR / 4] != ret) :
                   park_page[OWK_CAP_ADDR / 4] != 0)
        model_fault("handoff: the stub's cap is for a rehearsal in poll mode only, with the return address");
    if (mode == OWK_MODE_POLL && park_page[OWK_DELAY / 4] == 0)
        model_fault("handoff: poll mode without a delay count");
    if (fake("BB2DROID_FAKE_T1_NOSTUB")) { /* the marker never appears; T0 backs out and leaves the address */
        if (fake("BB2DROID_FAKE_T1_NOBACK"))
            for (;;)
                pause();
        while (park_page[OWK_RELEASE / 4] == 0)
            usleep(100);
    } else {
        if (park_page[OWK_RELEASE / 4] != 0)
            model_fault("handoff: the release word is not 0 when CPU1 enters the stub");
        park_page[OWK_SCTLR / 4] = SCTLR_VALUE & ~5u;
        park_page[OWK_MPIDR / 4] = a->t1_mpidr;
        park_page[OWK_LOOPS / 4] = 0;
        if (park_page[OWK_WORDS_PA / 4])
            stage_word(a, OWS_T1_STUB);
        park_page[OWK_STATE / 4] = OWK_PARKED;
        if (fake("BB2DROID_FAKE_T1_NOBACK"))
            for (;;)
                pause();
    }
    state = OWK_RELEASED;
    while ((target = park_page[OWK_RELEASE / 4]) == 0) {
        park_page[OWK_LOOPS / 4] = ++looks;
        if (cap != 0 && looks >= cap && park_page[OWK_CAP_ADDR / 4] != 0) {
            target = park_page[OWK_CAP_ADDR / 4];
            state = OWK_CAPPED;
            break;
        }
        if (mode == OWK_MODE_WFE) {
            while (!sev_event) /* asleep: nothing but an event wakes it */
                usleep(100);
            sev_event = 0;
        } else {
            usleep(1000);
        }
    }
    park_page[OWK_TAKEN / 4] = target;
    park_page[OWK_STATE / 4] = state;
    if (target != ret)
        model_fault("handoff: the release word does not hold the return entry of trampoline 3");
    crumb |= T1CR_M_BACK | T1CR_BACK | T1CR_RESTORED;
    a->t1_ttbr0_after = TTBR0_VALUE;
    a->t1_ttbcr_after = a->t1_ttbcr_seen;
    a->t1_sctlr_after = SCTLR_VALUE;
    a->t1_crumb = crumb;
    a->t1_state = T1_BACK;
    count = a->t1_rel_iters;
    a->t1_exit_reason = waiteq(&a->t0_cmd, CMD_PARK, &count, 0, 0, &no_ticks, 0);
    a->t1_rel_left = count;
    return T1_DONE;
}

/* T1 of handoff: like rally_t1 plus the set/way clean; with F_OW_JUMP it waits for T0's next word
 * without a cap. CMD_PARK sends it to the park stub (m_park_path). */
static int m_handoff_t1(struct crit_args *a, int dry)
{
    uint32_t count = a->t1_go_iters, state;
    int rc = CRIT_OK;

    a->t1_cpsr_before = tl_cpsr;
    a->t1_state = T1_READY;
    if (count == 0)
        count = 1;
    while (a->t0_cmd == CMD_IDLE) { /* WAITEQ with the heartbeat */
        a->t1_beat = count;
        if (--count == 0)
            break;
        if (a->t1_go_iters - count == 1000 && fake("BB2DROID_FAKE_T1_AWAY")) {
            /* off the core from here, long before T0 masks: no turn, no heartbeat, GO goes by unseen */
            away_policy = tl_policy;
            away_priority = tl_priority;
            while (a->t0_cmd == CMD_IDLE || a->t0_cmd == CMD_GO)
                usleep(100);
            break;
        }
    }
    if (count == 0) {
        a->t1_go_left = count;
        state = T1_TIMEOUT;
        rc = CRIT_E_T1_TIMEOUT;
    } else if (a->t1_go_left = count, a->t0_cmd != CMD_GO) {
        state = T1_ABORTED;
        rc = CRIT_E_T1_ABORTED;
    } else {
        mask(a, dry, &a->t1_cpsr_before, &a->t1_cpsr_masked);
        if (!on_core(a->t1_expect_cpu, &a->t1_mpidr)) {
            state = T1_WRONGCPU;
            rc = CRIT_E_WRONGCPU;
        } else {
            if (fake("BB2DROID_FAKE_T1_SLOW"))
                while (a->t0_cmd == CMD_GO)
                    usleep(100);
            a->t1_state = T1_PARKED;
            state = T1_DONE;
            if (a->flags & F_OW_JUMP) {
                while (a->t0_cmd == CMD_GO)
                    usleep(100);
                a->t1_exit_reason = WAIT_CHANGED;
            } else {
                count = a->t1_rel_iters;
                a->t1_exit_reason = waiteq(&a->t0_cmd, CMD_GO, &count, 0, 0, &no_ticks, 0);
                a->t1_rel_left = count;
            }
            if (a->t1_exit_reason == WAIT_CHANGED && a->t0_cmd == CMD_PARK)
                state = m_park_path(a, &rc);
            else if (a->t1_exit_reason == WAIT_CHANGED && a->t0_cmd == CMD_COMMIT)
                model_fault("handoff: CMD_COMMIT reached CPU1 without CMD_PARK");
        }
        a->t1_cpsr_after = unmask(a->t1_cpsr_before);
    }
    a->t1_result = (uint32_t)rc;
    a->t1_state = state;
    return rc;
}

static void stage_word(const struct crit_args *a, uint32_t stage)
{
    if (a->words_va)
        pmem_page[stage] = OWS_BASE | stage;
}

static int m_handoff(struct crit_args *a, int dry)
{
    uint32_t crumb = CR_MASKED, first_word, i;
    int rc = CRIT_OK;

    if (dry)
        model_fault("handoff: the nop copy is never called (--dry is a rehearsal with the real code)");
    memcpy(&first_word, crit_tramp2_real, 4);
    mask(a, dry, &a->cpsr_before, &a->cpsr_masked);
    a->ttbr0_seen = TTBR0_VALUE;
    if (!on_core(a->expect_cpu, &a->mpidr)) {
        rc = CRIT_E_WRONGCPU;
    } else if (a->exp_ttbr0 != TTBR0_VALUE) {
        rc = CRIT_E_TTBR0;
    } else if ((a->ttbcr_seen = current_ttbcr()) != a->exp_ttbcr) {
        rc = CRIT_E_TTBCR;
    } else {
        if (a->words_va && a->words_va != (uint32_t)(uintptr_t)pmem_page)
            model_fault("handoff: words_va is not the mapping of the trace word page");
        crumb |= CR_CHECKED;
        stage_word(a, OWS_MASKED);
        a->t_start = sample(a->timer_va);
        {   /* RALLY_GO with the timer: the poll counts its ticks, their limit is never reached */
            uint32_t count = a->poll_iters, left = 0x7FFFFFFFu;

            a->beat_masked = a->t1_beat;
            a->t0_cmd = CMD_GO;
            (void)waiteq(&a->t1_state, T1_READY, &count, a->timer_va, a->t_start, &left, a->timer_period);
            a->poll_left = count;
            a->poll_ticks = 0x7FFFFFFFu - left;
            a->t1_seen = a->t1_state;
        }
        if (a->t1_seen != T1_PARKED) {
            rc = CRIT_E_NOPARK;
            a->beat_polled = a->t1_beat;
            a->t_end = sample(a->timer_va);
        } else {
            crumb |= CR_RALLIED;
        }
    }
    if (rc == CRIT_OK) {
        const uint32_t *full = (const uint32_t *)(const void *)arena_at(a->new_ttbr0 & ~0x3FFFu, 0x4000);
        uint32_t slot = a->tramp_entry >> 20, section = full[slot], param[OWP_SIZE / 4], go, mem, waited;
        const unsigned char *blob;

        stage_word(a, OWS_PARKED);
        a->t_rally = sample(a->timer_va);
        if (live_segs() != 1)
            model_fault("handoff: buffers of the placement search are still mapped");
        if ((a->new_ttbr0 & 0x3FFFu) != 0x2Bu)
            model_fault("handoff: the full table is not 16 KiB aligned");
        if (a->clean_va != (uint32_t)(uintptr_t)full || a->clean_len != 0x5000u)
            model_fault("handoff: the range cleaned to memory is not the table and the trampoline page");
        for (i = 0; i < 4096; i++)
            if (i != slot && full[i] != (i < 2048 ? proc_l1[i] : kern_l1[i]))
                model_fault("handoff: the full table differs from the live tables");
        if (tbl_kind(section) != TBL_SECT || (section & 0xFFF00000u) != (a->tramp_entry & 0xFFF00000u) ||
            (section & (1u << 4)) || ((section >> 10) & 3u) != 1u || (section & (1u << 15)) ||
            ((section >> 5) & 0xFu) != 0)
            model_fault("handoff: no executable PL1 identity section for the trampoline");
        if (a->tramp_entry != (a->new_ttbr0 & ~0x3FFFu) + 0x4000u ||
            a->tramp_len != (uint32_t)(crit_tramp2_end_real - crit_tramp2_real) ||
            memcmp(arena_at(a->tramp_entry, a->tramp_len), crit_tramp2_real, a->tramp_len) != 0)
            model_fault("handoff: the trampoline copy differs from the code of the second trampoline");
        if (a->ow_param != a->tramp_entry + OW_PARAM_OFFSET)
            model_fault("handoff: parameter block address");
        memcpy(param, arena_at(a->ow_param, OWP_SIZE), sizeof(param));
        go = param[OWP_GO / 4];
        if (param[OWP_WORDS_VA / 4] != a->words_va ||
            param[OWP_WORDS_PA / 4] != (a->words_va ? pmem_object_pa : 0))
            model_fault("handoff: the parameter block does not name the trace word page");
        if (param[OWP_BLOB / 4] != a->tramp_entry + 0x1000u)
            model_fault("handoff: the blob is not right behind the trampoline page");
        blob = arena_at(param[OWP_BLOB / 4], OWH_HDR_SIZE);
        mem = ow_le32(blob + OWH_O_MEM_SIZE);
        blob = arena_at(param[OWP_BLOB / 4], mem);
        if (ow_le32(blob + OWH_O_MAGIC0) != OWH_MAGIC0 ||
            ow_sum(blob, ow_le32(blob + OWH_O_FILE_SIZE)) != ow_le32(blob + OWH_O_CHECKSUM))
            model_fault("handoff: what lies at the jump target is not the blob");
        if ((go == OWP_GO_MAGIC) != !!(a->flags & F_OW_JUMP))
            model_fault("handoff: F_OW_JUMP and the parameter block disagree");
        if (ow_tz(blob)) {
            /* What the payload's tz_init() needs: the table right behind the file, inside the blob's
             * memory, with its checksum; and the stock buffer page as the stock pet left it. */
            uint32_t file = ow_le32(blob + OWH_O_FILE_SIZE);
            const unsigned char *table = blob + file;

            if (mem - file < OWT_BYTES || ow_le32(table + OWT_O_MAGIC) != OWT_MAGIC ||
                ow_le32(table + OWT_O_COUNT) < ow_tz_pets(blob) || ow_le32(table + OWT_O_COUNT) > OWT_MAX_TOKENS ||
                ow_tz_table_sum(table) != ow_le32(table + OWT_O_SUM) || ow_le32(table + OWT_O_BUF_PA) != TZBUF_PA)
                model_fault("handoff: a TrustZone pet blob without a valid token table behind its file");
            if (ow_le32(table + OWT_O_COUNTER) != BIDE_COUNTER + 1u || ow_le32(table + OWT_O_INFO) != BIDE_COUNTER)
                model_fault("handoff: the token table does not start at bide's counter + 1");
            if (as_reads != 2)
                model_fault("handoff: bide's counter was not read twice (first look, last look)");
            if (tzbuf_page[0] != 0xCu || tzbuf_page[1] != 0xCu || tzbuf_page[2] != 1u || tzbuf_page[3] != 0x0003F840u)
                model_fault("handoff: the stock SCM buffer page was written");
            printf("SHIM TZ table at blob+0x%x magic=0x%08x count=%u buf=0x%08x first=0x%08x sum=0x%08x left_ms=%u "
                   "info=0x%08x,%u\n",
                   file, ow_le32(table + OWT_O_MAGIC), ow_le32(table + OWT_O_COUNT), ow_le32(table + OWT_O_BUF_PA),
                   ow_le32(table + OWT_O_COUNTER), ow_le32(table + OWT_O_SUM), ow_le32(table + OWT_O_LEFT_MS),
                   ow_le32(table + OWT_O_INFO), ow_le32(table + OWT_O_INFO + 4));
            if (fake("BB2DROID_FAKE_TZ_DUMP")) {
                FILE *dump = fopen(fake("BB2DROID_FAKE_TZ_DUMP"), "wb");

                if (!dump || fwrite(table, 1, OWT_BYTES, dump) != OWT_BYTES || fclose(dump) != 0)
                    model_fault("handoff: cannot write BB2DROID_FAKE_TZ_DUMP");
            }
        }
        {
            /* The Q20Z block at park page + 0x400. Only a kernel bundle (segments, no
             * F_TZ_PET) that was given a bide state has one; a rehearsal has cleared its H again. The
             * rest of the page behind the stub's words is zero. */
            const volatile unsigned char *zb = (const volatile unsigned char *)(const volatile void *)park_page +
                                               OWQ_OFFSET;
            uint32_t any = 0, h_any = 0;

            for (i = OWK_SIZE / 4; i < PAGE / 4; i++)
                if ((i < OWQ_OFFSET / 4 || i >= (OWQ_OFFSET + OWQ_BYTES) / 4) && park_page[i] != 0)
                    model_fault("handoff: the park page is not zero behind the stub's words and outside the Q20Z block");
            for (i = 0; i < OWQ_BYTES; i++)
                any |= zb[i];
            for (i = 0; i < OWX_H_BYTES; i++)
                h_any |= zb[OWQ_O_H + i];
            if (any) {
                if (ow_tz(blob) || ow_nseg(blob) == 0)
                    model_fault("handoff: a Q20Z block for a blob that is not a kernel bundle");
                if (ow_q20z_get32(zb + OWQ_O_MAGIC) != OWQ_MAGIC || ow_q20z_get32(zb + OWQ_O_VERSION) != 1u ||
                    ow_q20z_get32(zb + OWQ_O_COUNTER) != BIDE_COUNTER || ow_q20z_get32(zb + OWQ_O_BUF_PA) != TZBUF_PA ||
                    ow_q20z_get32(zb + OWQ_O_PID) != BIDE_PID || ow_q20z_get32(zb + 0x1C) != 0)
                    model_fault("handoff: the Q20Z block does not carry bide's counter, buffer and pid");
                if (ow_q20z_get32(zb + OWQ_O_NSUM) != ~ow_q20z_get32(zb + OWQ_O_SUM))
                    model_fault("handoff: the Q20Z block's two sum words are not complements");
                if (as_reads != 2)
                    model_fault("handoff: bide's counter was not read twice (first look, last look)");
                if (tzbuf_page[0] != 0xCu || tzbuf_page[1] != 0xCu || tzbuf_page[2] != 1u || tzbuf_page[3] != 0x0003F840u)
                    model_fault("handoff: the stock SCM buffer page was written");
                if (go == OWP_GO_MAGIC ? !ow_q20z_valid(zb) || !h_any : ow_q20z_valid(zb) || h_any)
                    model_fault("handoff: a real run needs a valid Q20Z block with H, a rehearsal one whose H is cleared");
                printf("SHIM Q20Z block at park+0x%x magic=0x%08x version=%u counter=0x%08x buf=0x%08x period_ms=%u "
                       "left_ms=%u pid=%u sum=0x%08x nsum=0x%08x h=%s valid=%d\n",
                       OWQ_OFFSET, ow_q20z_get32(zb + OWQ_O_MAGIC), ow_q20z_get32(zb + OWQ_O_VERSION),
                       ow_q20z_get32(zb + OWQ_O_COUNTER), ow_q20z_get32(zb + OWQ_O_BUF_PA),
                       ow_q20z_get32(zb + OWQ_O_PERIOD_MS), ow_q20z_get32(zb + OWQ_O_LEFT_MS),
                       ow_q20z_get32(zb + OWQ_O_PID), ow_q20z_get32(zb + OWQ_O_SUM), ow_q20z_get32(zb + OWQ_O_NSUM),
                       h_any ? "present" : "cleared", ow_q20z_valid(zb));
            } else if (ow_nseg(blob) != 0) {
                if (!ow_tz(blob) && as_reads != 0)
                    model_fault("handoff: bide's counter was read, and the kernel bundle got no Q20Z block");
                printf("SHIM Q20Z block: none (park+0x%x..+0x%x is zero)\n", OWQ_OFFSET, OWQ_OFFSET + OWQ_BYTES - 1);
            }
            if (fake("BB2DROID_FAKE_Q20Z_DUMP")) {
                FILE *dump = fopen(fake("BB2DROID_FAKE_Q20Z_DUMP"), "wb");
                unsigned char copy[OWQ_BYTES];

                for (i = 0; i < OWQ_BYTES; i++)
                    copy[i] = zb[i];
                if (!dump || fwrite(copy, 1, OWQ_BYTES, dump) != OWQ_BYTES || fclose(dump) != 0)
                    model_fault("handoff: cannot write BB2DROID_FAKE_Q20Z_DUMP");
            }
        }
        crumb |= CR_TRAMP_PREP | CR_TTBR0_SW | CR_TTBCR_SW | CR_TLB1 | CR_PROBE | CR_IDENT_READ;
        a->ttbr0_inside = a->new_ttbr0;
        a->ttbcr_inside = 0;
        a->probe_got = a->probe;
        a->probe_ident = first_word;
        stage_word(a, OWS_TABLE);
        /* CPU1 first: CMD_PARK, then its marker in the park page (read through the mapping). */
        if (a->park_va != (uint32_t)(uintptr_t)park_page || param[OWP_PARK_PA / 4] != park_object_pa ||
            a->park_iters == 0 || a->back_iters == 0)
            model_fault("handoff: park_va, the parameter block's park address or the two caps");
        a->t0_cmd = CMD_PARK;
        for (waited = 0; waited < MODEL_WAIT_US && park_page[OWK_STATE / 4] != OWK_PARKED; waited += 100)
            usleep(100);
        a->park_seen = park_page[OWK_STATE / 4];
        a->park_left = a->park_seen == OWK_PARKED ? 1 + (MODEL_WAIT_US - waited) : 0;
        if (a->park_seen != OWK_PARKED) {
            rc = CRIT_E_NOSTUB;
            park_page[OWK_RELEASE / 4] = a->park_ret; /* a late CPU1 finds its way back */
            sev_event = 1;
            crumb |= CR_TTBCR_RS | CR_TTBR0_RS | CR_TLB2;
            a->ttbr0_after = TTBR0_VALUE;
            a->ttbcr_after = a->ttbcr_seen;
            a->sctlr_after = SCTLR_VALUE;
            a->t_end = sample(a->timer_va);
            a->t0_cmd = CMD_ABORT;
            goto out;
        }
        crumb |= CR_T1_STUB;
        stage_word(a, OWS_T1_SEEN);
        if (go == OWP_GO_MAGIC) {
            a->t0_cmd = CMD_COMMIT;
            stage_word(a, OWS_COMMIT);
            stage_word(a, OWS_C_OFF);
            stage_word(a, OWS_M_OFF);
            printf("SHIM JUMP pc=0x%08x cpu=%u sctlr=0x%08x cpsr=0x%08x t1=%s t0_cmd=%u wdt_rst_written=%u\n",
                   param[OWP_BLOB / 4], tl_cpu, SCTLR_VALUE & ~5u, tl_cpsr,
                   a->t1_state == T1_PARKED ? "PARKED" : "?", (unsigned)a->t0_cmd, kpss_rw[0x38 / 4]);
            printf("SHIM JUMP cpu1 stub pa=0x%08x state=%s sctlr=0x%08x mpidr=0x%08x release=0x%08x mode=%s cap=%u "
                   "rehearsal_flag=%u\n",
                   param[OWP_PARK_PA / 4], park_page[OWK_STATE / 4] == OWK_PARKED ? "PARKED" : "?",
                   park_page[OWK_SCTLR / 4], park_page[OWK_MPIDR / 4], park_page[OWK_RELEASE / 4],
                   park_page[OWK_MODE / 4] == OWK_MODE_POLL ? "poll" : "wfe", park_page[OWK_CAP / 4],
                   park_page[OWK_REHEARSAL / 4]);
            printf("SHIM JUMP blob id=0x%08x rt_magic=0x%08x rt_words=%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x\n",
                   ow_le32(blob + OWH_O_RT_RUN_ID), ow_le32(blob + OWH_O_RT_MAGIC),
                   ow_le32(blob + OWH_O_RT_WORDS), ow_le32(blob + OWH_O_RT_WORDS + 4),
                   ow_le32(blob + OWH_O_RT_WORDS + 8), ow_le32(blob + OWH_O_RT_WORDS + 12),
                   ow_le32(blob + OWH_O_RT_WORDS + 16), ow_le32(blob + OWH_O_RT_WORDS + 20),
                   ow_le32(blob + OWH_O_RT_WORDS + 24), ow_le32(blob + OWH_O_RT_WORDS + 28));
            printf("SHIM JUMP word page w0=0x%08x w1=0x%08x w2=0x%08x w80=0x%08x loader:", pmem_page[0],
                   pmem_page[1], pmem_page[2], pmem_page[0x80]);
            for (i = 0xC0; i <= 0xDF; i++)
                if (pmem_page[i])
                    printf(" %02x=%08x", i, pmem_page[i]);
            printf("\nSHIM JUMP kpss writes:");
            for (i = 0; i < PAGE / 4; i++)
                if (kpss_rw[i])
                    printf(" +0x%02x=%u", i * 4, kpss_rw[i]);
            printf("\n");
            /* What the payload's relocation would find: every source where the runtime area says,
             * with the checksum of the header, and nothing of ours on a destination. */
            printf("SHIM JUMP segments=%u entry=0x%08x r1=%u r2=0x%08x kernel_page_nonzero_words=%u",
                   ow_nseg(blob), ow_le32(blob + OWH_O_ENTRY_PA), ow_le32(blob + OWH_O_ENTRY_R1),
                   ow_le32(blob + OWH_O_ENTRY_R2), crumb_nonzero());
            for (i = 0; i < ow_nseg(blob); i++) {
                uint32_t src = ow_le32(blob + OWH_O_RT_SEG_SRC + 4 * i), len = ow_seg(blob, i, OWH_SEG_LEN);
                uint32_t dst = ow_seg(blob, i, OWH_SEG_DST), table = a->new_ttbr0 & 0xFFFFC000u;
                uint32_t own = (src + len) - table;

                if (ow_seg_sum(arena_at(src, len), len) != ow_seg(blob, i, OWH_SEG_SUM))
                    model_fault("handoff: a segment source does not have the checksum of the header");
                if (src < param[OWP_BLOB / 4] + mem || ow_overlap(table, own, dst, len))
                    model_fault("handoff: a segment source lies in the blob, or our memory on a destination");
                printf(" src%u=0x%08x->0x%08x+0x%x", i, src, dst, len);
            }
            printf("\n");
            fflush(stdout);
            _exit(0);
        }
        crumb |= CR_TRAMP_IN | CR_C_OFF | CR_M_BACK | CR_TRAMP_OUT | CR_BACK | CR_TTBCR_RS | CR_TTBR0_RS |
                 CR_TLB2;
        stage_word(a, OWS_C_OFF);
        a->sctlr_before = SCTLR_VALUE;
        a->sctlr_offval = SCTLR_VALUE & ~5u;
        a->sctlr_read_off = SCTLR_VALUE & ~5u;
        a->ttbr0_after = TTBR0_VALUE;
        a->ttbcr_after = a->ttbcr_seen;
        a->sctlr_after = SCTLR_VALUE;
        a->t_end = sample(a->timer_va);
        park_page[OWK_RELEASE / 4] = a->park_ret; /* bring CPU1 back from the stub */
        sev_event = 1;
        for (waited = 0; waited < MODEL_WAIT_US && a->t1_state != T1_BACK; waited += 100)
            usleep(100);
        a->t1_back_seen = a->t1_state;
        a->back_left = a->t1_back_seen == T1_BACK ? 1 + (MODEL_WAIT_US - waited) : 0;
        if (a->t1_back_seen != T1_BACK) {
            rc = CRIT_E_NOBACK;
            a->t0_cmd = CMD_ABORT;
        } else {
            crumb |= CR_T1_BACK | CR_RELEASED;
            a->t0_cmd = CMD_RELEASE;
        }
    } else {
        a->t0_cmd = CMD_ABORT;
    }
out:
    a->cpsr_end = tl_cpsr;
    a->cpsr_after = unmask(a->cpsr_before);
    a->crumb = crumb | CR_UNMASKED;
    return rc;
}

#define MODEL(name)                                                         \
    int crit_##name##_real(struct crit_args *a) { return m_##name(a, 0); } \
    int crit_##name##_dry(struct crit_args *a) { return m_##name(a, 1); }
MODEL(irqoff)
MODEL(rally_t0)
MODEL(rally_t1)
MODEL(cache)
MODEL(flush)
MODEL(ttbr)
MODEL(mmucycle)
MODEL(handoff_t1)
MODEL(handoff)
