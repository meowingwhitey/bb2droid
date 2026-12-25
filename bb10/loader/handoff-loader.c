/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright The bb2droid Authors
 *
 * handoff-loader — the handoff loader. A root process that holds SYS mode (PL1) through
 * ThreadCtl(_NTO_TCTL_IO_PRIV). Every command except `handoff` is a test that comes back to QNX;
 * `handoff` stops QNX and hands the CPU to the payload.
 *
 *   handoff-loader [-l <logfile>] [--dry] [--notimer] [--nolock] <command>
 *     info                       read-only: CP15, timers, level-1 tables, memory attributes
 *     irqoff <cpu> <ms> [--long] mask IRQ/FIQ/aborts on one core for <ms> (1..200, 3000 with
 *                                --long and a validated timer), restore
 *     rally <ms>                 CPU0 and CPU1 both masked for <ms>, release
 *     cache <cpu>                CSSELR select + CCSIDR read for L1D, L1I, L2 (masked, microseconds)
 *     flush <cpu> [--clean-only] set/way DCCISW (or DCCSW) over every level, ICIALLU, BPIALL
 *     ttbr <cpu>                 TTBR0 <- copy of the process level-1 table, one read, restore
 *     mmucycle [--stage N] [--solo]
 *        1 build the 16 KiB table and report (nothing masked)     2 TTBR0+TTBCR switch and back
 *        3 + branch through the identity section and back         4 + SCTLR.M off and on
 *        5 + set/way clean before SCTLR.M off          (2..5 park CPU1 first unless --solo)
 *     handoff --blob <file> --pmem-base <hex> --park-base <hex> [--park wfe|poll]
 *            [--dry | --check] [--no-pet] [--prio <11..20>]
 *                                The handoff: the one command that does NOT come back. Copies the
 *                                payload blob (bb10/payload), sends CPU1 to the park stub
 *                                (MMU and data cache off, in the page --park-base names: the
 *                                "bb2droid_park" object of this boot), turns the caches and the MMU off
 *                                on CPU0 and jumps to the blob.
 *                                --dry: rehearsal with the real code, returns (see below);
 *                                --check: every check and the copy, nothing masked.
 *                                A blob with relocation segments (a kernel) is given as a bundle:
 *                                the blob followed by the segments' bytes (pack-bundle.py).
 *                                --prio: both threads run SCHED_FIFO at this level around the
 *                                section and get their own scheduling back when it returns.
 *                                Without it (the default) nothing is changed. See "scheduling".
 *
 * --dry runs the same code path through the copy in which every cps/msr/mcr is a nop. For
 * `handoff` it means something else: the real masked code runs (CPU1 parked, table switch,
 * SCTLR.C and SCTLR.M off) but the trampoline turns both back on and returns instead of jumping.
 * --notimer makes the wait loops use their iteration cap only; --nolock skips mlockall().
 * Time: outside the sections clock_gettime(CLOCK_MONOTONIC); inside, the DGT (or GPT) count of
 * the KPSS timer block, read-only, with its clear-on-match wraps counted (see "timer" below).
 * ClockCycles() is printed for comparison only.
 * All privileged writes live in loader-crit.S between __crit_begin and __crit_end.
 * Before each masked section an "ENTER" line goes to stdout and to the O_SYNC log; the "BACK"
 * line after it exists only if the section returned.
 *
 * Never written: IMEM, eMMC, boot areas, calibration data. Physical mappings of memory this
 * process does not own are read-only (tio_map_ro, map_ro_cached), with three exceptions that only
 * `handoff` uses, all through map_rw_page() and its policy (loader-handoff.h, ow_rw_target_ok):
 * the KPSS timer block, for one watchdog pet (RST <- 1, the write the stock daemon makes every
 * 40 s), the trace word page inside the preservedmem object reserved for this project, and, for
 * a blob that starts a Linux kernel, the kernel's breadcrumb page in the same object (cleared
 * before a real run).
 *
 * Exit: 0 pass, 1 usage, 2 preparation failed (nothing masked), 3 refused by a check (nothing
 *       switched), 4 the section ran and a result is wrong, 5 unexpected fatal signal.
 */

#include <devctl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/procfs.h>
#include <sys/syspage.h>

#include "../common/toolio.h"
#include "loader-crit.h"
#include "loader-handoff.h"
#include "loader-table.h"

#define LOADER_VERSION "9"
#define LOADER_VERSION_WORD 0x484C0009u /* "HL" + version: runtime word 0 of the blob */

_Static_assert(_NTO_TCTL_IO_PRIV == 1, "_NTO_TCTL_IO_PRIV");
_Static_assert(_NTO_TCTL_RUNMASK == 4, "_NTO_TCTL_RUNMASK");

#define TMR_BASE DEV_KPSS_BASE /* KPSS timer block, CPU0 view: devices/<device>/bb10/device-profile.h */
#define GPT_MATCH 0x04u      /* msm-3.4 arch/arm/mach-msm/timer.c: GPT regbase = base + 0x04 */
#define GPT_COUNT 0x08u
#define GPT_ENABLE 0x0Cu
#define DGT_MATCH 0x24u      /* DGT regbase = base + 0x24 */
#define DGT_COUNT 0x28u
#define DGT_ENABLE 0x2Cu
#define DGT_CLK_CTL 0x34u
#define TIMER_EN 1u
#define TIMER_CLR_ON_MATCH 2u

#define IRQOFF_MAX_MS 200u   /* without --long */
#define LONG_MAX_MS 3000u    /* with --long. The watchdog margin is bark 49.99 s - pet period 40 s
                              * = 10 s, and the pet may slip by the masked time. --long is
                              * refused without a timer that agrees with clock_gettime. */
#define RALLY_MAX_MS 200u
#define POLL_MS 50u          /* T0 waits this long for T1 to park */
#define PRIO_MIN 11u         /* --prio: above the priority a QNX thread starts with (10) ... */
#define PRIO_MAX 20u         /* ... and below 21, where QNX's drivers put their event threads by default:
                              * those still preempt T1 while it spins on CPU1 waiting for GO */
#define T1_GO_MS 3000u       /* T1 waits this long for GO with interrupts enabled */
#define READY_WAIT_MS 500u   /* T0 (C) waits this long for T1 to report READY */
#define PARK_MS 500u         /* handoff T0: cap (in calibrated iterations) for CPU1 to show up in the stub */
#define BACK_MS 500u         /* handoff T0: cap for CPU1 to come back from the stub (rehearsal) */
#define PARK_POLL_CAP 3000u  /* rehearsal, poll mode: the stub leaves by itself after this many looks */
#define PROBE_MAGIC 0x51C0FFEEu
#define BUF_LEN 0x10000u     /* contiguous buffer: 16 KiB table + trampoline page fit at any alignment */
#define BALLAST_CHUNK 0x1000000u    /* first size of the large buffers of the placement search */
#define BALLAST_MIN_CHUNK 0x100000u /* the search gives up below this size */
#define BALLAST_DEFAULT_MB 256u     /* cap on the large buffers held at once */
#define BALLAST_LIMIT_MB 512u       /* largest --ballast value */
#define BALLAST_MAX_BUFFERS 32      /* cap on buffers held at once, the first small one included */

#define MODE_MASK 0x1Fu
#define MODE_SYS 0x1Fu
#define CPSR_A 0x100u
#define CPSR_I 0x80u
#define CPSR_F 0x40u
#define CPSR_AIF_MODE 0x1DFu /* what the restore must bring back: A, I, F and the mode */

static int g_dry;
static int (*g_t1_fn)(struct crit_args *); /* what T1 runs; NULL = rally_t1 */
static const char *g_log_path;             /* the -l argument, to reopen the log (handoff) */
static int g_notimer;
static int g_nolock;
static uint32_t g_ballast_mb = BALLAST_DEFAULT_MB;
static uint32_t g_prio;                /* handoff --prio: SCHED_FIFO level around the section, 0 = unchanged */
static uint64_t g_cps;                 /* syspage cycles_per_sec, in ClockCycles() units */
static struct crit_args g_args __attribute__((aligned(256)));
static struct crit_args g_cal __attribute__((aligned(256)));
static struct tio_map g_timer_map;
static uint32_t g_timer_va, g_timer_hz;
static uint32_t g_timer_period;        /* ticks per wrap of a clear-on-match timer, 0 = free-running */
static const char *g_timer_name = "none";
static uint32_t g_ipms;                /* wait-loop iterations per millisecond */
static int g_time_suspect;             /* the time bases disagree: long waits are refused */

#define CRIT(name) (g_dry ? crit_##name##_dry : crit_##name##_real)
#define VARIANT (g_dry ? "dry" : "real")

#ifdef LOADER_HOSTTEST
/* Host flow test (hosttest/flow.sh): the registers come from hosttest/shim/shim.c. */
uint32_t shim_cpsr(void);
uint32_t shim_cp15(const char *name);

static uint32_t rd_cpsr(void)
{
    return shim_cpsr();
}

#define CP15_READER(name, op1, crn, crm, op2) \
    static uint32_t rd_##name(void)           \
    {                                         \
        return shim_cp15(#name);              \
    }
#else
__attribute__((noinline)) static uint32_t rd_cpsr(void)
{
    uint32_t value;

    __asm__ volatile("mrs %0, cpsr" : "=r"(value));
    return value;
}

#define CP15_READER(name, op1, crn, crm, op2)                               \
    __attribute__((noinline)) static uint32_t rd_##name(void)               \
    {                                                                       \
        uint32_t value;                                                     \
        __asm__ volatile("mrc p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 \
                         : "=r"(value));                                    \
        return value;                                                       \
    }
#endif

CP15_READER(MIDR, 0, c0, c0, 0)
CP15_READER(CTR, 0, c0, c0, 1)
CP15_READER(MPIDR, 0, c0, c0, 5)
CP15_READER(SCTLR, 0, c1, c0, 0)
CP15_READER(ACTLR, 0, c1, c0, 1)
CP15_READER(TTBR0, 0, c2, c0, 0)
CP15_READER(TTBR1, 0, c2, c0, 1)
CP15_READER(TTBCR, 0, c2, c0, 2)
CP15_READER(DACR, 0, c3, c0, 0)
CP15_READER(PRRR, 0, c10, c2, 0)
CP15_READER(NMRR, 0, c10, c2, 1)
CP15_READER(VBAR, 0, c12, c0, 0)
CP15_READER(CONTEXTIDR, 0, c13, c0, 1)
CP15_READER(CLIDR, 1, c0, c0, 1)
CP15_READER(CSSELR, 2, c0, c0, 0)
CP15_READER(CCSIDR, 1, c0, c0, 0)

struct cp15 {
    uint32_t cpsr, midr, ctr, mpidr, sctlr, actlr, ttbr0, ttbr1, ttbcr, dacr, prrr, nmrr, vbar,
        contextidr, clidr, csselr, ccsidr;
};

/* Needs SYS mode. */
static void read_cp15(struct cp15 *r)
{
    r->cpsr = rd_cpsr();
    r->midr = rd_MIDR();
    r->ctr = rd_CTR();
    r->mpidr = rd_MPIDR();
    r->sctlr = rd_SCTLR();
    r->actlr = rd_ACTLR();
    r->ttbr0 = rd_TTBR0();
    r->ttbr1 = rd_TTBR1();
    r->ttbcr = rd_TTBCR();
    r->dacr = rd_DACR();
    r->prrr = rd_PRRR();
    r->nmrr = rd_NMRR();
    r->vbar = rd_VBAR();
    r->contextidr = rd_CONTEXTIDR();
    r->clidr = rd_CLIDR();
    r->csselr = rd_CSSELR();
    r->ccsidr = rd_CCSIDR();
}

static void sleep_ms(uint32_t ms)
{
    struct timespec t;

    t.tv_sec = (time_t)(ms / 1000u);
    t.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&t, NULL);
}

/* The time base outside the masked sections. On QNX it advances once per system tick (about
 * 1 ms on this device), so intervals measured with it are kept at 50 ms or longer. */
static uint64_t now_ns(void)
{
    struct timespec t;

    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0)
        return 0;
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Waits (bounded) until clock_gettime() changes and returns the new value: an interval that
 * starts here starts on a tick edge. */
static uint64_t tick_edge(void)
{
    uint64_t t0 = now_ns(), t = t0;
    uint32_t i;

    for (i = 0; i < 200000u && t == t0; i++)
        t = now_ns();
    return t;
}

static uint32_t clamp32(uint64_t value)
{
    return value > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)value;
}

/* ClockCycles() difference in microseconds. On this device cycles_per_sec has its low 32 bits
 * clear (the counter is reported shifted left, CLOCKCYCLES_INCR_BIT), so delta * 1000000 does not
 * fit in 64 bits: both numbers are scaled down first. Only printed, never used for a decision. */
static uint32_t cyc_us(uint64_t delta)
{
    uint64_t cps = g_cps;

    while (delta >= (1ull << 43) && cps > 1) {
        delta >>= 1;
        cps >>= 1;
    }
    if (cps == 0 || delta >= (1ull << 43))
        return 0;
    return clamp32(delta * 1000000ull / cps);
}

static uint32_t ticks_us(uint64_t ticks)
{
    return g_timer_hz ? clamp32(ticks * 1000000ull / g_timer_hz) : 0;
}

static uint32_t iters_us(uint32_t iterations)
{
    return g_ipms ? clamp32((uint64_t)iterations * 1000ull / g_ipms) : 0;
}

#define HI32(v) ((unsigned long)((uint64_t)(v) >> 32))
#define LO32(v) ((unsigned long)((uint64_t)(v) & 0xFFFFFFFFu))

static void touch(const void *begin, const void *end)
{
    const volatile unsigned char *p = begin, *last = end;
    volatile unsigned char sink = 0;

    for (; p < last; p += 256)
        sink ^= *p;
    if (last > (const volatile unsigned char *)begin)
        sink ^= last[-1];
    (void)sink;
}

static int usage(void)
{
    out("usage: handoff-loader [-l <logfile>] [--dry] [--notimer] [--nolock] <command>\n"
        "  info | irqoff <cpu> <ms> [--long] | rally <ms> | cache <cpu>\n"
        "  flush <cpu> [--clean-only] | ttbr <cpu>\n"
        "  mmucycle [--stage 1..5] [--solo] [--ballast <MiB 0..%u, default %u>]\n",
        BALLAST_LIMIT_MB, BALLAST_DEFAULT_MB);
    out("  handoff --blob <file> --pmem-base <hex> --park-base <hex> [--park wfe|poll]\n" /* out() holds 399 bytes */
        "         [--dry | --check] [--no-pet] [--ballast <MiB>]\n"
        "         [--tzwdt-state <tzwdt-state export file> [--min-left-s <0..480, default %u>]]\n"
        "         without --dry or --check this does not come back\n",
        OWX_MIN_LEFT_S);
    out("         --prio <%u..%u>: both threads SCHED_FIFO at this level around the section (default: unchanged)\n",
        PRIO_MIN, PRIO_MAX);
    out("         --tzwdt-state: a TrustZone pet blob gets its token table; a kernel bundle (segments)\n"
        "         gets the Q20Z block at park page +0x%x\n", OWQ_OFFSET);
    return tio_end(1, "USAGE");
}

/* ------------------------------------------------------------------ memory */

/* Read-only cached view of physical memory (level-1/level-2 tables). A cached view sees what
 * the kernel wrote even when the newest words are still in the data cache. */
__attribute__((noinline)) static const volatile uint32_t *map_ro_cached(uint32_t pa, uint32_t len)
{
    void *va;

    if ((pa & (TIO_PAGE - 1)) || !tio_range_ok(pa, len) ||
        tio_overlaps(pa, len, TIO_TZ_FIRST, TIO_TZ_LAST)) {
        out("LOADER map-ro-cached pa=0x%08lx len=0x%lx rejected\n", (unsigned long)pa,
            (unsigned long)len);
        return NULL;
    }
    va = mmap64(NULL, len, PROT_READ, MAP_PHYS | MAP_SHARED, NOFD, (off64_t)pa);
    if (va == MAP_FAILED) {
        out("LOADER map-ro-cached pa=0x%08lx len=0x%lx failed errno=%d(%s)\n", (unsigned long)pa,
            (unsigned long)len, errno, strerror(errno));
        return NULL;
    }
    return va;
}

struct buf {
    unsigned char *va;
    uint32_t pa, len;
    int exec;
};

/* Kernel-chosen anonymous memory. MAP_PHYS|MAP_ANON is forced, so this can never map an
 * address the caller picked. */
__attribute__((noinline)) static void *alloc_anonymous(size_t length, int exec)
{
    return mmap64(NULL, length, PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0),
                  MAP_PRIVATE | MAP_PHYS | MAP_ANON, NOFD, 0);
}

/* Physically contiguous buffer below 4 GiB. want_exec: try PROT_EXEC first, fall back without. */
static int alloc_contig(struct buf *b, uint32_t len, int want_exec)
{
    off64_t offset = 0;
    size_t contiguous = 0;
    void *va = MAP_FAILED;
    uint32_t i;

    memset(b, 0, sizeof(*b));
    if (want_exec) {
        va = alloc_anonymous(len, 1);
        if (va == MAP_FAILED)
            out("LOADER alloc len=0x%lx prot=RWX failed errno=%d(%s), retrying RW\n",
                (unsigned long)len, errno, strerror(errno));
        else
            b->exec = 1;
    }
    if (va == MAP_FAILED)
        va = alloc_anonymous(len, 0);
    if (va == MAP_FAILED) {
        out("LOADER alloc len=0x%lx failed errno=%d(%s)\n", (unsigned long)len, errno,
            strerror(errno));
        return -1;
    }
    if (mem_offset64(va, NOFD, len, &offset, &contiguous) != 0 ||
        (uint64_t)offset + len > 0x100000000ull) {
        out("LOADER alloc mem_offset64 failed or above 4 GiB errno=%d\n", errno);
        return -1;
    }
    for (i = 0; i < len; i += TIO_PAGE) {
        off64_t page = 0;

        if (mem_offset64((char *)va + i, NOFD, TIO_PAGE, &page, &contiguous) != 0 ||
            (uint64_t)page != (uint64_t)offset + i) {
            out("LOADER alloc not contiguous at page %lu\n", (unsigned long)(i / TIO_PAGE));
            return -1;
        }
    }
    b->va = va;
    b->pa = (uint32_t)offset;
    b->len = len;
    for (i = 0; i < len; i += 4)
        *(volatile uint32_t *)(void *)(b->va + i) = 0; /* own memory: populate every page */
    out("LOADER alloc va=0x%08lx pa=0x%08lx len=0x%lx exec=%d contiguous=yes\n",
        (unsigned long)(uintptr_t)b->va, (unsigned long)b->pa, (unsigned long)len, b->exec);
    return 0;
}

/* One kernel-chosen anonymous buffer for the placement search of `mmucycle`. Unlike alloc_contig()
 * it writes nothing to the buffer and accepts a contiguous run shorter than the mapping: b->len
 * is the whole mapping (what munmap gets), *run the contiguous length from b->pa. Prints nothing.
 * Returns 0, or -1 with errno set and nothing left mapped. */
static int alloc_run(struct buf *b, uint32_t len, uint32_t *run)
{
    off64_t offset = 0;
    size_t contiguous = 0;
    void *va;
    int saved;

    memset(b, 0, sizeof(*b));
    va = alloc_anonymous(len, 1);
    if (va != MAP_FAILED)
        b->exec = 1;
    else
        va = alloc_anonymous(len, 0);
    if (va == MAP_FAILED)
        return -1;
    errno = 0;
    if (mem_offset64(va, NOFD, len, &offset, &contiguous) != 0 || contiguous < TIO_PAGE ||
        ((uint64_t)offset & (TIO_PAGE - 1)) || (uint64_t)offset + len > 0x100000000ull) {
        saved = errno ? errno : EINVAL;
        (void)munmap(va, len);
        memset(b, 0, sizeof(*b));
        errno = saved;
        return -1;
    }
    b->va = va;
    b->pa = (uint32_t)offset;
    b->len = len;
    *run = contiguous < len ? (uint32_t)contiguous : len;
    return 0;
}

/* Makes the `need` bytes at `offset` of our own buffer ready: every page present, zeroed and at
 * the expected physical address. Returns 0 or -1. */
static int claim_window(const struct buf *b, uint32_t offset, uint32_t need)
{
    uint32_t i;

    for (i = 0; i < need; i += 4)
        *(volatile uint32_t *)(void *)(b->va + offset + i) = 0;
    for (i = 0; i < need; i += TIO_PAGE) {
        off64_t page = 0;
        size_t contiguous = 0;

        if (mem_offset64(b->va + offset + i, NOFD, TIO_PAGE, &page, &contiguous) != 0 ||
            (uint64_t)page != (uint64_t)b->pa + offset + i) {
            out("LOADER place the chosen window is not where it was at page %lu\n",
                (unsigned long)(i / TIO_PAGE));
            return -1;
        }
    }
    return 0;
}

/* Unmaps every held buffer except held[keep] (keep < 0: all of them). */
static void release_bufs(const struct buf *held, unsigned count, int keep)
{
    uint32_t bytes = 0;
    unsigned i, released = 0, failed = 0;

    for (i = 0; i < count; i++) {
        if ((int)i == keep)
            continue;
        if (munmap(held[i].va, held[i].len) != 0) {
            out("LOADER place munmap of buffer %u failed errno=%d(%s): it stays mapped until exit\n",
                i, errno, strerror(errno));
            failed++;
            continue;
        }
        released++;
        bytes += held[i].len;
    }
    out("LOADER place released=%u buffers (%lu KiB) munmap_failed=%u kept=%d\n", released,
        (unsigned long)(bytes >> 10), failed, keep < 0 ? 0 : 1);
}

/* ------------------------------------------------------------------ timer */

/* On this phone both timers of the block run in clear-on-match mode (ENABLE = 3). GPT wraps
 * every 0x20 counts of 32768 Hz (the QNX tick), DGT every 0x2327e counts. A wrapping counter is a
 * time base when the wraps are counted: see WAITEQ in loader-crit-body.inc. struct tacc is the C
 * copy of that rule and is what the rate is measured with, so the rate and the wait agree even
 * if the real period is MATCH + 1. */
struct tacc {
    uint32_t prev, period, wraps, maxstep;
    uint64_t ticks;
};

static void tacc_step(struct tacc *a, uint32_t now)
{
    uint32_t step = now - a->prev;

    if (now < a->prev) {
        step += a->period;
        a->wraps++;
    }
    a->prev = now;
    a->ticks += step;
    if (step > a->maxstep)
        a->maxstep = step;
}

struct clockm {
    uint64_t ns;       /* clock_gettime(CLOCK_MONOTONIC) window, from one tick edge to another */
    uint64_t cc0, cc1; /* ClockCycles() at both ends */
    uint32_t loops;
    struct tacc dgt, gpt;
};

static uint32_t timer_reg(uint32_t offset)
{
#ifdef LOADER_HOSTTEST
    return shim_timer_reg(offset); /* hosttest/shim/shim.c computes the registers when read */
#else
    return *(const volatile uint32_t *)(const volatile void *)(g_timer_map.p + offset);
#endif
}

/* Counts both timers against clock_gettime() for about `ms`. Read-only. The caller holds the
 * fault guard and has set the two periods. Ends after a bounded number of loops even when the
 * clock does not move (ns is then short and the caller sees it). */
static void measure_clocks(uint32_t ms, struct clockm *m)
{
    uint64_t want = (uint64_t)ms * 1000000ull, t0 = tick_edge(), t = t0;
    uint32_t i;

    m->ns = 0;
    m->loops = 0;
    m->dgt.ticks = m->gpt.ticks = 0;
    m->dgt.wraps = m->gpt.wraps = m->dgt.maxstep = m->gpt.maxstep = 0;
    m->cc0 = ClockCycles();
    m->dgt.prev = timer_reg(DGT_COUNT);
    m->gpt.prev = timer_reg(GPT_COUNT);
    while (m->loops < 8000000u) {
        for (i = 0; i < 8; i++) {
            tacc_step(&m->dgt, timer_reg(DGT_COUNT));
            tacc_step(&m->gpt, timer_reg(GPT_COUNT));
        }
        m->loops++;
        t = now_ns();
        if (t - t0 >= want)
            break;
    }
    m->cc1 = ClockCycles();
    m->ns = t - t0;
}

static uint32_t rate_hz(uint64_t ticks, uint64_t ns)
{
    return ns ? clamp32(ticks * 1000000000ull / ns) : 0;
}

/* 1 when a and b differ by no more than 1/fraction of the larger one. */
static int within(uint32_t a, uint32_t b, uint32_t fraction)
{
    uint32_t big = a > b ? a : b, small = a > b ? b : a;

    return big != 0 && big - small <= (uint32_t)((uint64_t)big / fraction); /* 64-bit: no new import */
}

static void print_clockm(const char *tag, const struct clockm *m)
{
    uint64_t delta = m->cc1 - m->cc0;

    out("LOADER %s window_ns=%lu loops=%lu clockcycles first=0x%08lx%08lx last=0x%08lx%08lx "
        "delta=0x%08lx%08lx delta_us=%lu\n",
        tag, (unsigned long)clamp32(m->ns), (unsigned long)m->loops, HI32(m->cc0), LO32(m->cc0),
        HI32(m->cc1), LO32(m->cc1), HI32(delta), LO32(delta), (unsigned long)cyc_us(delta));
    out("LOADER %s DGT ticks=%lu wraps=%lu maxstep=%lu hz=%lu | GPT ticks=%lu wraps=%lu maxstep=%lu "
        "hz=%lu\n",
        tag, (unsigned long)clamp32(m->dgt.ticks), (unsigned long)m->dgt.wraps,
        (unsigned long)m->dgt.maxstep, (unsigned long)rate_hz(m->dgt.ticks, m->ns),
        (unsigned long)clamp32(m->gpt.ticks), (unsigned long)m->gpt.wraps,
        (unsigned long)m->gpt.maxstep, (unsigned long)rate_hz(m->gpt.ticks, m->ns));
}

struct timer_probe {
    const char *name;
    uint32_t count, enable, match, nominal;
    uint32_t en_value, match_value, period, backsteps, hz_a, hz_b, hz, wraps, maxstep;
    int stable, usable;
    const char *why;
};

/* Decides whether the wait loops may use this counter. */
static void judge_timer(struct timer_probe *t, const struct tacc *a, const struct tacc *b,
                        uint64_t ns_a, uint64_t ns_b)
{
    t->hz_a = rate_hz(a->ticks, ns_a);
    t->hz_b = rate_hz(b->ticks, ns_b);
    t->hz = rate_hz(a->ticks + b->ticks, ns_a + ns_b);
    t->wraps = a->wraps + b->wraps;
    t->maxstep = a->maxstep > b->maxstep ? a->maxstep : b->maxstep;
    t->stable = timer_reg(t->enable) == t->en_value && timer_reg(t->match) == t->match_value;
    t->usable = 0;
    if (!(t->en_value & TIMER_EN))
        t->why = "not enabled";
    else if (!t->stable)
        t->why = "ENABLE or MATCH changed while measuring";
    else if (t->period != 0 && t->period < 8)
        t->why = "period too short";
    else if (t->backsteps > (t->period ? 1u : 0u))
        t->why = "steps back between adjacent reads";
    else if (t->hz < 1000)
        t->why = "does not count";
    else if (!within(t->hz_a, t->hz_b, 10))
        t->why = "rate differs between the two windows";
    else if (t->period != 0 && t->maxstep > t->period / 2)
        t->why = "reads too far apart for the period";
    else {
        t->usable = 1;
        t->why = within(t->hz, t->nominal, 10) ? "ok" : "ok, but not the expected rate";
    }
    out("LOADER timer %s count@+0x%02lx enable=0x%lx match=0x%08lx mode=%s period=%lu backsteps=%lu "
        "wraps=%lu maxstep=%lu hz_a=%lu hz_b=%lu hz=%lu expected=%lu stable=%d usable=%d (%s)\n",
        t->name, (unsigned long)t->count, (unsigned long)t->en_value, (unsigned long)t->match_value,
        t->period ? "clear-on-match" : "free-running", (unsigned long)t->period,
        (unsigned long)t->backsteps, (unsigned long)t->wraps, (unsigned long)t->maxstep,
        (unsigned long)t->hz_a, (unsigned long)t->hz_b, (unsigned long)t->hz,
        (unsigned long)t->nominal, t->stable, t->usable, t->why);
}

static void probe_begin(struct timer_probe *t)
{
    uint32_t previous, value, i;

    t->en_value = timer_reg(t->enable);
    t->match_value = timer_reg(t->match);
    t->period = (t->en_value & TIMER_CLR_ON_MATCH) ? t->match_value : 0;
    t->backsteps = 0;
    previous = timer_reg(t->count);
    for (i = 0; i < 64; i++) { /* adjacent reads: at most the one wrap of a periodic counter */
        value = timer_reg(t->count);
        if (value < previous)
            t->backsteps++;
        previous = value;
    }
}

/* Maps the timer block read-only (before the thread is pinned). */
static int timer_map(void)
{
    int result = tio_map_ro(TMR_BASE, TIO_PAGE, &g_timer_map);

    if (result != 0)
        out("LOADER timer map failed (%s, rc %d)\n", tio_map_verdict(result), tio_map_rc(result));
    return result;
}

/* Picks a counter for the wait loops and measures its rate against clock_gettime() over two
 * 50 ms windows. Read-only; call it pinned to one core. The wait loops also have an iteration
 * cap, so a wrong pick cannot make a wait endless. msm-3.4 timer.c expects GPT 32768 Hz and
 * DGT 27 MHz / (DGT_CLK_CTL + 1) = 6.75 MHz. */
static int timer_pick(void)
{
    struct timer_probe dgt = { .name = "DGT", .count = DGT_COUNT, .enable = DGT_ENABLE,
                               .match = DGT_MATCH };
    struct timer_probe gpt = { .name = "GPT", .count = GPT_COUNT, .enable = GPT_ENABLE,
                               .match = GPT_MATCH, .nominal = 32768 };
    static struct clockm a, b;
    const struct timer_probe *chosen = NULL;
    volatile int ok = 0;
    uint32_t clk_ctl;

    if (TIO_GUARD()) {
        clk_ctl = timer_reg(DGT_CLK_CTL);
        dgt.nominal = 27000000u >> ((clk_ctl & 3u) == 3u ? 2 : (clk_ctl & 3u) == 1u ? 1 : 0);
        if ((clk_ctl & 3u) == 2u)
            dgt.nominal = 9000000u;
        out("LOADER timer block pa=0x%08lx DGT_CLK_CTL=0x%lx\n", (unsigned long)TMR_BASE,
            (unsigned long)clk_ctl);
        probe_begin(&dgt);
        probe_begin(&gpt);
        a.dgt.period = b.dgt.period = dgt.period;
        a.gpt.period = b.gpt.period = gpt.period;
        measure_clocks(50, &a);
        measure_clocks(50, &b);
        print_clockm("clock a", &a);
        print_clockm("clock b", &b);
        judge_timer(&dgt, &a.dgt, &b.dgt, a.ns, b.ns);
        judge_timer(&gpt, &a.gpt, &b.gpt, a.ns, b.ns);
        ok = 1;
        TIO_UNGUARD();
    } else {
        tio_report_fault();
    }
    if (!ok)
        return -1;
    if (a.ns < 40000000ull || b.ns < 40000000ull)
        out("LOADER timer WARNING clock_gettime(CLOCK_MONOTONIC) did not cover the 50 ms windows\n");
    if (g_notimer)
        out("LOADER timer --notimer: wait loops use the iteration cap only\n");
    else if (dgt.usable)
        chosen = &dgt;
    else if (gpt.usable)
        chosen = &gpt;
    if (chosen) {
        g_timer_va = (uint32_t)(uintptr_t)(g_timer_map.p + chosen->count);
        g_timer_hz = chosen->hz;
        g_timer_period = chosen->period;
        g_timer_name = chosen->name;
        if (!within(chosen->hz, chosen->nominal, 10)) {
            g_time_suspect = 1;
            out("LOADER timer WARNING %s measures %lu Hz against clock_gettime, expected about %lu: "
                "one of the two time bases is off\n",
                chosen->name, (unsigned long)chosen->hz, (unsigned long)chosen->nominal);
        }
    }
    out("LOADER timer chosen=%s hz=%lu period=%lu (%lu us) suspect=%d\n", g_timer_name,
        (unsigned long)g_timer_hz, (unsigned long)g_timer_period,
        (unsigned long)ticks_us(g_timer_period), g_time_suspect);
    return 0;
}

/* ------------------------------------------------------------------ preparation */

/* Pins the calling thread to one core, takes SYS mode and confirms both. Returns 0, -1 when a
 * call failed, -2 when the thread did not get SYS mode, -3 when it is on another core. */
static int pin_and_priv(unsigned cpu)
{
    uint32_t cpsr = 0, mpidr = 0;
    int i;

    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << cpu)) == -1)
        return -1;
    (void)sched_yield();
    if (ThreadCtl(_NTO_TCTL_IO_PRIV, 0) == -1)
        return -1;
    cpsr = rd_cpsr();
    if ((cpsr & MODE_MASK) != MODE_SYS)
        return -2;
    for (i = 0; i < 50; i++) {
        mpidr = rd_MPIDR();
        if ((mpidr & 0xFFu) == cpu)
            return 0;
        sleep_ms(2);
    }
    return -3;
}

static const char *pin_error(int result)
{
    return result == -1 ? "ThreadCtl failed" : result == -2 ? "no SYS mode" : "wrong core";
}

/* ------------------------------------------------------------------ scheduling */
/* Neither thread asks for a priority unless --prio is given: both then run at the level the shell
 * started the loader with (10, round robin, on the phone), and anything at that level or above can
 * take CPU1 from T1 while it waits for GO. Once CPU0 is masked T1 has POLL_MS to park. On a phone
 * T1 once did not run one turn of its wait in that time and T0 backed out (t1-not-parked).
 * --prio makes T1 (before it reports READY) and T0 (before the ENTER line) SCHED_FIFO at the given
 * level; each gets its own scheduling back when its section returns. A call that fails is printed
 * and refuses nothing: that thread runs as it would without the option. */

struct sched_save {
    struct sched_param param;
    int policy, get_error, set_error, restore_error; /* set_error -1: not asked for */
};

static const char *policy_name(int policy)
{
    return policy == SCHED_FIFO ? "FIFO" : policy == SCHED_RR ? "RR" : policy == SCHED_OTHER ? "OTHER" : "?";
}

/* The calling thread's scheduling goes to *save; with --prio the thread becomes SCHED_FIFO at that level. */
static void sched_raise(struct sched_save *save)
{
    struct sched_param param;

    memset(save, 0, sizeof(*save));
    save->set_error = save->restore_error = -1;
    save->get_error = pthread_getschedparam(pthread_self(), &save->policy, &save->param);
    if (g_prio == 0 || save->get_error != 0)
        return;
    param = save->param;
    param.sched_priority = (int)g_prio;
    save->set_error = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
}

static void sched_restore(struct sched_save *save)
{
    if (save->set_error == 0)
        save->restore_error = pthread_setschedparam(pthread_self(), save->policy, &save->param);
}

static void sched_report(const char *who, const struct sched_save *save)
{
    if (save->set_error == -1)
        out("LOADER sched %s policy=%s priority=%d (read error=%d), left as it is%s\n", who,
            policy_name(save->policy), (int)save->param.sched_priority, save->get_error,
            g_prio ? ": it could not be read, so --prio was not applied" : " (no --prio)");
    else
        out("LOADER sched %s policy=%s priority=%d before; --prio %lu: %s (error=%d)\n", who,
            policy_name(save->policy), (int)save->param.sched_priority, (unsigned long)g_prio,
            save->set_error == 0 ? "now FIFO at that level until the section returns" :
            "WARNING the change failed, the thread runs as before", save->set_error);
}

/* Ends a command whose preparation stopped: 3 = a check refused, anything else = it failed.
 * In both cases nothing was masked. */
static int prep_end(int rc)
{
    return tio_end(rc, rc == 3 ? "REFUSED-PREPARE" : "PREPARE-FAILED");
}

/* Steps 2..5 of the common preparation. Returns 0 or the exit code. */
static int prepare(unsigned cpu)
{
    int result;

    g_cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    out("LOADER prepare variant=%s cpu=%u cycles_per_sec=0x%08lx%08lx num_cpu=%u\n", VARIANT, cpu,
        HI32(g_cps), LO32(g_cps), (unsigned)_syspage_ptr->num_cpu);
    if (cpu >= _syspage_ptr->num_cpu) {
        out("LOADER prepare cpu %u does not exist\n", cpu);
        return 3;
    }
    if (g_nolock) {
        out("LOADER prepare --nolock: mlockall skipped (pages are only pre-touched)\n");
    } else if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        out("LOADER prepare mlockall failed errno=%d(%s). --nolock skips it.\n", errno,
            strerror(errno));
        return 2;
    } else {
        out("LOADER prepare mlockall ok\n");
    }
    if (timer_map() != 0)
        return 2;
    touch(__crit_begin, __crit_end);
    touch(__dry_begin, __dry_end);
    touch(&g_args, &g_args + 1);
    touch(&g_cal, &g_cal + 1);
    result = pin_and_priv(cpu);
    if (result != 0) {
        out("LOADER prepare pin cpu=%u failed: %s errno=%d\n", cpu, pin_error(result), errno);
        return result == -3 ? 3 : 2;
    }
    out("LOADER prepare pinned mpidr=0x%08lx cpsr=0x%08lx crit=0x%08lx..0x%08lx dry=0x%08lx..0x%08lx "
        "args=0x%08lx\n",
        (unsigned long)rd_MPIDR(), (unsigned long)rd_cpsr(), (unsigned long)(uintptr_t)__crit_begin,
        (unsigned long)(uintptr_t)__crit_end, (unsigned long)(uintptr_t)__dry_begin,
        (unsigned long)(uintptr_t)__dry_end, (unsigned long)(uintptr_t)&g_args);
    {
        struct sched_param param;
        int policy = 0, error;

        memset(&param, 0, sizeof(param));
        error = pthread_getschedparam(pthread_self(), &policy, &param);
        out("LOADER prepare sched policy=%s priority=%d (read error=%d): what the loader was started with\n",
            policy_name(policy), (int)param.sched_priority, error);
    }
    return timer_pick() != 0 ? 2 : 0;
}

static const char *wait_name(uint32_t reason);

/* Wait-loop iterations per millisecond on this core, measured on the dry copy of the same loop
 * (same instructions, same timer reads) against clock_gettime(CLOCK_MONOTONIC). The loop runs
 * with interrupts enabled here, so the QNX tick keeps counting. Step 6 of the preparation.
 * Every round is printed: a failure leaves the numbers needed to judge it. Returns 0 or the
 * exit code. */
static int calibrate(unsigned cpu)
{
    uint32_t n = 100000, round, good = 0, ipms, best = 0, best_ticks = 0, best_cc = 0;
    uint64_t t0, t1, c0, c1, ns;

    memset(&g_cal, 0, sizeof(g_cal));
    g_cal.expect_cpu = cpu;
    g_cal.timer_va = g_timer_va;
    g_cal.timer_period = g_timer_period;
    for (round = 0; round < 16 && good < 3; round++) {
        uint32_t ticks, by_ticks = 0, by_cc = 0, cc_us;

        g_cal.hold_iters = n;
        g_cal.hold_ticks = 0xFFFFFFFFu; /* the timer is read and accumulated but never ends it */
        t0 = tick_edge();
        c0 = ClockCycles();
        if (crit_irqoff_dry(&g_cal) != CRIT_OK) {
            out("LOADER calibrate dry loop refused (core changed?) mpidr=0x%08lx\n",
                (unsigned long)g_cal.mpidr);
            return 3;
        }
        c1 = ClockCycles();
        t1 = now_ns();
        ns = t1 - t0;
        ticks = g_timer_va ? 0xFFFFFFFFu - g_cal.ticks_left : 0;
        cc_us = cyc_us(c1 - c0);
        ipms = ns ? clamp32((uint64_t)n * 1000000ull / ns) : 0;
        if (ticks)
            by_ticks = clamp32((uint64_t)n * g_timer_hz / 1000u / ticks);
        if (cc_us)
            by_cc = clamp32((uint64_t)n * 1000ull / cc_us);
        out("LOADER calibrate round=%lu n=%lu wall_ns=%lu exit=%s iters_left=%lu timer_ticks=%lu "
            "clockcycles_delta=0x%08lx%08lx clockcycles_us=%lu ipms wall=%lu timer=%lu "
            "clockcycles=%lu\n",
            (unsigned long)round, (unsigned long)n, (unsigned long)clamp32(ns),
            wait_name(g_cal.exit_reason), (unsigned long)g_cal.iters_left, (unsigned long)ticks,
            HI32(c1 - c0), LO32(c1 - c0), (unsigned long)cc_us, (unsigned long)ipms,
            (unsigned long)by_ticks, (unsigned long)by_cc);
        if (g_cal.exit_reason != WAIT_COUNT) {
            out("LOADER calibrate the loop did not run to its count\n");
            return 2;
        }
        if (ns >= 100000000ull) { /* 100 ms: one tick of error is 1 % */
            if (ipms > best) {
                best = ipms;
                best_ticks = by_ticks;
                best_cc = by_cc;
            }
            good++;
        } else if (n < 0x10000000u) {
            n *= 4;
        } else {
            break;
        }
    }
    if (good == 0 || best < 100) {
        out("LOADER calibrate failed: clock_gettime(CLOCK_MONOTONIC) never showed 100 ms for the "
            "loop (last n=%lu), or the rate is implausible (best=%lu). See the rounds above.\n",
            (unsigned long)n, (unsigned long)best);
        return 2;
    }
    g_ipms = best;
    if (g_timer_va) {
        if (best_ticks == 0 || !within(best, best_ticks, 4)) {
            g_time_suspect = 1;
            if (best_ticks != 0 && best_ticks < g_ipms)
                g_ipms = best_ticks;
            out("LOADER calibrate WARNING the %s count and clock_gettime disagree about the loop "
                "(ipms %lu against %lu): using the smaller, long waits are refused\n",
                g_timer_name, (unsigned long)best_ticks, (unsigned long)best);
        }
    }
    out("LOADER calibrate iterations_per_ms=%lu (n=%lu, by clock_gettime=%lu, by %s=%lu, by "
        "ClockCycles=%lu%s) suspect=%d\n",
        (unsigned long)g_ipms, (unsigned long)n, (unsigned long)best, g_timer_name,
        (unsigned long)best_ticks, (unsigned long)best_cc,
        best_cc == 0 ? " unusable" : within(best, best_cc, 4) ? " agrees" : " DISAGREES",
        g_time_suspect);
    return 0;
}

static uint32_t iters_for(uint32_t ms)
{
    uint64_t n = (uint64_t)g_ipms * ms;

    if (g_timer_va)
        n += n / 4; /* the timer ends the wait; the cap is the backstop */
    if (n < 1)
        n = 1;
    return n > 0xFFFFFFF0ull ? 0xFFFFFFF0u : (uint32_t)n;
}

/* Iteration cap for a wait that no timer ends (polls between the two threads). Saturates. */
static uint32_t cap_for(uint32_t ms)
{
    uint64_t n = (uint64_t)g_ipms * ms;

    if (n < 1)
        n = 1;
    return n > 0xFFFFFFF0ull ? 0xFFFFFFF0u : (uint32_t)n;
}

static void fill_hold(struct crit_args *a, uint32_t ms)
{
    a->timer_va = g_timer_va;
    a->timer_period = g_timer_period;
    a->hold_iters = iters_for(ms);
    a->hold_ticks = g_timer_va ? clamp32((uint64_t)ms * g_timer_hz / 1000u) : 0xFFFFFFFFu;
    if (a->hold_ticks == 0)
        a->hold_ticks = 1;
}

static const char *wait_name(uint32_t reason)
{
    return reason == WAIT_CHANGED ? "word-changed" : reason == WAIT_COUNT ? "iteration-cap" :
           reason == WAIT_TIMER ? "timer" : "-";
}

static const char *rc_name(int rc)
{
    static const char *const names[] = { "ok", "wrong-core", "t1-not-parked", "ttbr0-changed",
                                         "ttbcr-changed", "t1-timeout", "t1-aborted",
                                         "cpu1-not-in-stub", "cpu1-not-back" };

    return rc >= 0 && rc <= 8 ? names[rc] : "?";
}

/* Prints the CPSR trace of T0 and returns the number of problems. */
static int report_mask(const struct crit_args *a, int rc)
{
    int bad = 0;

    out("LOADER cpsr before=0x%08lx masked=0x%08lx end=0x%08lx after=0x%08lx mpidr=0x%08lx rc=%d(%s)\n",
        (unsigned long)a->cpsr_before, (unsigned long)a->cpsr_masked, (unsigned long)a->cpsr_end,
        (unsigned long)a->cpsr_after, (unsigned long)a->mpidr, rc, rc_name(rc));
    if (g_dry)
        return 0;
    if (!(a->cpsr_masked & CPSR_I)) {
        out("LOADER FAIL cpsid did not set CPSR.I\n");
        bad++;
    }
    out("LOADER fiq-mask %s (CPSR.F after cpsid = %d)\n",
        (a->cpsr_masked & CPSR_F) ? "took effect" : "ignored: FIQ stays enabled (SCR.FW=0?)",
        (a->cpsr_masked & CPSR_F) ? 1 : 0);
    out("LOADER abort-mask %s (CPSR.A before=%d after cpsid=%d restored=%d)\n",
        (a->cpsr_masked & CPSR_A) ? "took effect" :
        "ignored: asynchronous aborts stay enabled (SCR.AW=0?)",
        (a->cpsr_before & CPSR_A) ? 1 : 0, (a->cpsr_masked & CPSR_A) ? 1 : 0,
        (a->cpsr_after & CPSR_A) ? 1 : 0);
    if ((a->cpsr_after & CPSR_AIF_MODE) != (a->cpsr_before & CPSR_AIF_MODE)) {
        out("LOADER FAIL CPSR A/I/F/mode bits not restored\n");
        bad++;
    }
    return bad;
}

/* Time stamps taken outside a masked section. Both clocks are served by the kernel, so they are
 * taken before anything that must not be followed by a system call. */
struct stamp {
    uint64_t ns, cc;
};

static void stamp(struct stamp *s)
{
    s->ns = now_ns();
    s->cc = ClockCycles();
}

/* Prints what is known about the duration of a section. The two outside clocks may lose time
 * while interrupts are masked (the QNX tick is an interrupt), so for a hold the numbers that
 * count are the ones taken inside: accumulated timer ticks and loop iterations.
 * hold: the section had a hold loop (irqoff, rally). */
static void report_time(const struct crit_args *a, const struct stamp *before,
                        const struct stamp *after, int hold)
{
    uint32_t raw = a->t_end - a->t_start;

    if (g_timer_period && a->t_end < a->t_start)
        raw += g_timer_period;
    out("LOADER time outside clock_gettime_us=%lu clockcycles_us=%lu (both include the calls "
        "around the section and may stall while masked)\n",
        (unsigned long)clamp32((after->ns - before->ns) / 1000u),
        (unsigned long)cyc_us(after->cc - before->cc));
    out("LOADER time timer=%s period=%lu start=0x%08lx rally=0x%08lx end=0x%08lx "
        "end_minus_start_us=%lu%s\n",
        g_timer_name, (unsigned long)g_timer_period, (unsigned long)a->t_start,
        (unsigned long)a->t_rally, (unsigned long)a->t_end,
        (unsigned long)(a->timer_va ? ticks_us(raw) : 0),
        !a->timer_va ? " (no timer)" :
        g_timer_period ? " (right only when the section was shorter than one period)" : "");
    if (hold) {
        uint32_t used = a->hold_iters - a->iters_left, by_iters = iters_us(used);
        uint32_t ticks = a->timer_va ? a->hold_ticks - a->ticks_left : 0, by_timer = ticks_us(ticks);

        out("LOADER hold exit=%s iters_used=%lu iters_left=%lu held_us_by_iters=%lu ticks_waited=%lu "
            "ticks_left=%lu held_us_by_timer=%lu agree=%s\n",
            wait_name(a->exit_reason), (unsigned long)used, (unsigned long)a->iters_left,
            (unsigned long)by_iters, (unsigned long)ticks, (unsigned long)a->ticks_left,
            (unsigned long)by_timer,
            !a->timer_va ? "n/a(no timer)" : within(by_iters, by_timer, 4) ? "yes" :
            "NO (the loop speed or the timer changed inside the section)");
    }
}

/* ------------------------------------------------------------------ T1 */

static pthread_t g_t1;
static volatile int g_t1_errno;
static struct sched_save g_t1_sched;   /* written by T1 before READY and after its section, printed by T0 */

static void *t1_main(void *unused)
{
    struct crit_args *a = &g_args;
    int result;

    (void)unused;
    result = pin_and_priv(a->t1_expect_cpu);
    if (result != 0) {
        g_t1_errno = errno;
        a->t1_state = result == -1 ? T1_CTLFAIL : result == -2 ? T1_NOSYS : T1_WRONGCPU;
        return NULL;
    }
    touch(__crit_begin, __crit_end);
    touch(__dry_begin, __dry_end);
    touch(a, a + 1);
    sched_raise(&g_t1_sched);
    (void)(g_t1_fn ? g_t1_fn : CRIT(rally_t1))(a);
    sched_restore(&g_t1_sched);
    if (a->t1_state == T1_DONE && a->t1_exit_reason != WAIT_CHANGED)
        /* T0 never released: it may be stuck or dead on CPU0 with interrupts masked. This thread
         * is then the only one that can still say how far T0 got. */
        out("LOADER T1 left the park by its iteration cap (no RELEASE from T0). T0 breadcrumbs: "
            "crumb=0x%08lx t0_cmd=%lu cpsr_masked=0x%08lx mpidr=0x%08lx ttbr0_inside=0x%08lx "
            "ttbcr_inside=0x%08lx sctlr_read_off=0x%08lx\n",
            (unsigned long)a->crumb, (unsigned long)a->t0_cmd, (unsigned long)a->cpsr_masked,
            (unsigned long)a->mpidr, (unsigned long)a->ttbr0_inside, (unsigned long)a->ttbcr_inside,
            (unsigned long)a->sctlr_read_off);
    return NULL;
}

static const char *t1_name(uint32_t state)
{
    static const char *const names[] = { "IDLE", "READY", "PARKED", "DONE", "WRONGCPU", "TIMEOUT",
                                         "ABORTED", "NOSYS", "CTLFAIL", "BACK", "BADTT" };

    return state <= 10 ? names[state] : "?";
}

/* Fills the T1 fields, starts T1 and waits for READY. hold_iters must be set already.
 * Returns 0 or the exit code; on failure T0 has written ABORT and nothing was masked. */
static int t1_start(void)
{
    struct crit_args *a = &g_args;
    uint64_t rel = 4ull * ((uint64_t)a->hold_iters + a->poll_iters) + cap_for(200);
    uint32_t waited;
    int error;

    a->t0_cmd = CMD_IDLE;
    a->t1_state = T1_IDLE;
    a->t1_expect_cpu = 1;
    a->t1_go_iters = cap_for(T1_GO_MS);
    a->t1_rel_iters = rel > 0xFFFFFFF0ull ? 0xFFFFFFF0u : (uint32_t)rel;
    error = pthread_create(&g_t1, NULL, t1_main, NULL);
    if (error != 0) {
        out("LOADER t1 pthread_create failed error=%d\n", error);
        return 2;
    }
    for (waited = 0; waited < READY_WAIT_MS && a->t1_state == T1_IDLE; waited += 5)
        sleep_ms(5);
    if (a->t1_state != T1_READY) {
        a->t0_cmd = CMD_ABORT;
        out("LOADER t1 not READY after %lu ms: state=%s errno=%d. CPU1 is offline or the thread "
            "could not reach it. Nothing was masked.\n",
            (unsigned long)waited, t1_name(a->t1_state), (int)g_t1_errno);
        return 3;
    }
    out("LOADER t1 READY after %lu ms go_iters=%lu rel_iters=%lu\n", (unsigned long)waited,
        (unsigned long)a->t1_go_iters, (unsigned long)a->t1_rel_iters);
    sched_report("t1", &g_t1_sched);
    return 0;
}

/* What procnto says about T1's thread, taken right after T0 came back without PARKED and before
 * anything is printed or joined: was the thread running, ready or blocked, at which priority, and
 * on which core did it last run. The same call a debugger makes on its own process (read only). */
static procfs_status g_t1_status;
static int g_t1_status_error;
static uint32_t g_t1_status_word;

static void t1_status_take(void)
{
    int fd;

    g_t1_status_word = g_args.t1_state;
    memset(&g_t1_status, 0, sizeof(g_t1_status));
    g_t1_status.tid = g_t1;
    fd = open("/proc/self/as", O_RDONLY);
    if (fd < 0) {
        g_t1_status_error = errno ? errno : -1;
        return;
    }
    g_t1_status_error = devctl(fd, DCMD_PROC_TIDSTATUS, &g_t1_status, sizeof(g_t1_status), NULL);
    (void)close(fd);
}

static void t1_status_report(void)
{
    static const char *const names[] = { "DEAD", "RUNNING", "READY", "STOPPED", "SEND", "RECEIVE", "REPLY",
                                         "STACK", "WAITTHREAD", "WAITPAGE", "SIGSUSPEND", "SIGWAITINFO",
                                         "NANOSLEEP", "MUTEX", "CONDVAR", "JOIN", "INTR", "SEM" };
    unsigned state = g_t1_status.state;

    if (g_t1_status_error != 0) {
        out("LOADER handoff t1 right after the section: state word=%s; its thread status could not be read "
            "(error=%d)\n", t1_name(g_t1_status_word), g_t1_status_error);
        return;
    }
    out("LOADER handoff t1 right after the section: state word=%s; thread tid=%lu%s state=%u(%s) priority=%u "
        "real_priority=%u policy=%s last_cpu=%u\n",
        t1_name(g_t1_status_word), (unsigned long)(uintptr_t)g_t1_status.tid,
        g_t1_status.tid == g_t1 ? "" : " (NOT T1: its thread is gone, this is the next one)", state,
        state < sizeof(names) / sizeof(names[0]) ? names[state] : "?", (unsigned)g_t1_status.priority,
        (unsigned)g_t1_status.real_priority, policy_name(g_t1_status.policy), (unsigned)g_t1_status.last_cpu);
}

/* Waits for T1 to finish and prints its trace. Returns the number of problems. */
static int t1_finish(int t0_rc)
{
    struct crit_args *a = &g_args;
    uint32_t waited, state;
    int bad = 0;

    for (waited = 0; waited < 4000; waited += 5) {
        state = a->t1_state;
        if (state != T1_READY && state != T1_PARKED && state != T1_IDLE && state != T1_BACK)
            break;
        sleep_ms(5);
    }
    state = a->t1_state;
    if (state == T1_READY || state == T1_PARKED || state == T1_IDLE || state == T1_BACK) {
        out("LOADER FAIL t1 still %s after %lu ms (not joined)\n", t1_name(state),
            (unsigned long)waited);
        return 1;
    }
    (void)pthread_join(g_t1, NULL);
    if (g_t1_sched.set_error == 0)
        out("LOADER sched t1 back to policy=%s priority=%d (error=%d)\n", policy_name(g_t1_sched.policy),
            (int)g_t1_sched.param.sched_priority, g_t1_sched.restore_error);
    out("LOADER t1 state=%s result=%lu(%s) mpidr=0x%08lx cpsr before=0x%08lx masked=0x%08lx "
        "after=0x%08lx go_left=%lu rel_left=%lu parked_exit=%s\n",
        t1_name(state), (unsigned long)a->t1_result, rc_name((int)a->t1_result),
        (unsigned long)a->t1_mpidr, (unsigned long)a->t1_cpsr_before,
        (unsigned long)a->t1_cpsr_masked, (unsigned long)a->t1_cpsr_after,
        (unsigned long)a->t1_go_left, (unsigned long)a->t1_rel_left, wait_name(a->t1_exit_reason));
    if (t0_rc != CRIT_OK)
        return 0; /* T0 already failed; T1's trace is information */
    if (state != T1_DONE) {
        out("LOADER FAIL t1 ended in %s\n", t1_name(state));
        bad++;
    }
    if (a->t1_exit_reason != WAIT_CHANGED) {
        out("LOADER FAIL t1 left the park by its cap, not by RELEASE (core speeds differ?) "
            "crumb=0x%08lx\n",
            (unsigned long)a->crumb);
        bad++;
    }
    if (!g_dry) {
        if (!(a->t1_cpsr_masked & CPSR_I)) {
            out("LOADER FAIL t1 cpsid did not set CPSR.I\n");
            bad++;
        }
        if ((a->t1_cpsr_after & CPSR_AIF_MODE) != (a->t1_cpsr_before & CPSR_AIF_MODE)) {
            out("LOADER FAIL t1 CPSR A/I/F/mode bits not restored\n");
            bad++;
        }
    }
    return bad;
}

/* ------------------------------------------------------------------ irqoff, rally, cache, flush */

static int alive(void)
{
    sleep_ms(20);
    out("LOADER alive after 20 ms sleep cpsr=0x%08lx mpidr=0x%08lx\n", (unsigned long)rd_cpsr(),
        (unsigned long)rd_MPIDR());
    return 0;
}

static int cmd_irqoff(unsigned cpu, uint32_t ms)
{
    struct crit_args *a = &g_args;
    struct stamp before, after;
    int rc, bad;

    if ((rc = prepare(cpu)) != 0 || (rc = calibrate(cpu)) != 0)
        return prep_end(rc);
    if (ms > IRQOFF_MAX_MS && (!g_timer_va || g_time_suspect)) {
        out("LOADER irqoff --long needs a timer that agrees with clock_gettime (timer=%s "
            "suspect=%d): with the iteration count alone a change of the core clock could "
            "stretch %lu ms about four times. Nothing was masked.\n",
            g_timer_name, g_time_suspect, (unsigned long)ms);
        return prep_end(3);
    }
    memset(a, 0, sizeof(*a));
    a->expect_cpu = cpu;
    fill_hold(a, ms);
    out("LOADER ENTER irqoff variant=%s cpu=%u ms=%lu hold_iters=%lu hold_ticks=%lu timer=%s "
        "(no BACK line below = the section did not return)\n",
        VARIANT, cpu, (unsigned long)ms, (unsigned long)a->hold_iters, (unsigned long)a->hold_ticks,
        g_timer_name);
    stamp(&before);
    rc = CRIT(irqoff)(a);
    stamp(&after); /* before any output: the log is O_SYNC */
    out("LOADER BACK irqoff\n");
    bad = report_mask(a, rc);
    report_time(a, &before, &after, rc == CRIT_OK);
    alive();
    if (rc != CRIT_OK)
        return tio_end(3, "REFUSED-WRONG-CORE");
    return tio_end(bad ? 4 : 0, bad ? "IRQOFF-FAIL" : g_dry ? "IRQOFF-DRY-OK" : "IRQOFF-OK");
}

static int cmd_rally(uint32_t ms)
{
    struct crit_args *a = &g_args;
    struct stamp before, after;
    int rc, bad;

    if ((rc = prepare(0)) != 0 || (rc = calibrate(0)) != 0)
        return prep_end(rc);
    memset(a, 0, sizeof(*a));
    a->expect_cpu = 0;
    fill_hold(a, ms);
    a->poll_iters = cap_for(POLL_MS);
    if ((rc = t1_start()) != 0)
        return tio_end(rc, rc == 3 ? "CPU1-UNAVAILABLE" : "PREPARE-FAILED");
    out("LOADER ENTER rally variant=%s ms=%lu hold_iters=%lu hold_ticks=%lu poll_iters=%lu timer=%s "
        "(no BACK line below = the section did not return)\n",
        VARIANT, (unsigned long)ms, (unsigned long)a->hold_iters, (unsigned long)a->hold_ticks,
        (unsigned long)a->poll_iters, g_timer_name);
    stamp(&before);
    rc = CRIT(rally_t0)(a);
    stamp(&after); /* before any output: the log is O_SYNC */
    out("LOADER BACK rally\n");
    bad = report_mask(a, rc);
    report_time(a, &before, &after, rc == CRIT_OK);
    out("LOADER rally t1_seen=%s poll_left=%lu rally_us_by_iters=%lu\n", t1_name(a->t1_seen),
        (unsigned long)a->poll_left, (unsigned long)iters_us(a->poll_iters - a->poll_left));
    bad += t1_finish(rc);
    alive();
    if (rc != CRIT_OK)
        return tio_end(3, rc == CRIT_E_NOPARK ? "RALLY-ABORTED-CPU1-NOT-PARKED" : "REFUSED-WRONG-CORE");
    return tio_end(bad ? 4 : 0, bad ? "RALLY-FAIL" : g_dry ? "RALLY-DRY-OK" : "RALLY-OK");
}

static void print_ccsidr(const char *name, uint32_t value)
{
    uint32_t line = 1u << ((value & 7u) + 4), ways = ((value >> 3) & 0x3FFu) + 1,
             sets = ((value >> 13) & 0x7FFFu) + 1;

    out("LOADER cache %s ccsidr=0x%08lx line=%lu ways=%lu sets=%lu size=%lu KiB way_size=%lu\n",
        name, (unsigned long)value, (unsigned long)line, (unsigned long)ways, (unsigned long)sets,
        (unsigned long)(line * ways * sets / 1024u), (unsigned long)(line * sets));
}

static int cmd_cache(unsigned cpu)
{
    struct crit_args *a = &g_args;
    int rc, bad;

    if ((rc = prepare(cpu)) != 0)
        return prep_end(rc);
    memset(a, 0, sizeof(*a));
    a->expect_cpu = cpu;
    out("LOADER ENTER cache variant=%s cpu=%u (no BACK line below = the section did not return)\n",
        VARIANT, cpu);
    rc = CRIT(cache)(a);
    out("LOADER BACK cache\n");
    bad = report_mask(a, rc);
    out("LOADER cache clidr=0x%08lx csselr before=0x%lx after=0x%lx\n", (unsigned long)a->clidr,
        (unsigned long)a->csselr_save, (unsigned long)a->csselr_after);
    if (g_dry)
        out("LOADER cache dry: CSSELR was not written, the three CCSIDR values are for csselr=0x%lx\n",
            (unsigned long)a->csselr_save);
    print_ccsidr("L1D(csselr=0)", a->ccsidr[0]);
    print_ccsidr("L1I(csselr=1)", a->ccsidr[1]);
    print_ccsidr("L2(csselr=2)", a->ccsidr[2]);
    if (rc == CRIT_OK && a->csselr_after != a->csselr_save) {
        out("LOADER FAIL CSSELR not restored\n");
        bad++;
    }
    alive();
    if (rc != CRIT_OK)
        return tio_end(3, "REFUSED-WRONG-CORE");
    return tio_end(bad ? 4 : 0, bad ? "CACHE-FAIL" : g_dry ? "CACHE-DRY-OK" : "CACHE-OK");
}

static int cmd_flush(unsigned cpu, int clean_only)
{
    struct crit_args *a = &g_args;
    struct stamp before, after;
    int rc, bad;

    if ((rc = prepare(cpu)) != 0)
        return prep_end(rc);
    memset(a, 0, sizeof(*a));
    a->expect_cpu = cpu;
    a->flags = clean_only ? F_CLEAN_ONLY : 0;
    a->timer_va = g_timer_va;
    a->timer_period = g_timer_period;
    out("LOADER ENTER flush variant=%s cpu=%u op=%s (no BACK line below = the section did not "
        "return)\n",
        VARIANT, cpu, clean_only ? "DCCSW" : "DCCISW");
    stamp(&before);
    rc = CRIT(flush)(a);
    stamp(&after); /* before any output: the log is O_SYNC */
    out("LOADER BACK flush\n");
    bad = report_mask(a, rc);
    report_time(a, &before, &after, 0);
    out("LOADER flush clidr=0x%08lx setway_ops=%lu csselr before=0x%lx after=0x%lx\n",
        (unsigned long)a->clidr, (unsigned long)a->setway_ops, (unsigned long)a->csselr_save,
        (unsigned long)a->csselr_after);
    if (rc == CRIT_OK && (a->csselr_after != a->csselr_save || a->setway_ops == 0)) {
        out("LOADER FAIL CSSELR not restored or no set/way operation ran\n");
        bad++;
    }
    alive();
    if (rc != CRIT_OK)
        return tio_end(3, "REFUSED-WRONG-CORE");
    return tio_end(bad ? 4 : 0, bad ? "FLUSH-FAIL" : g_dry ? "FLUSH-DRY-OK" : "FLUSH-OK");
}

/* ------------------------------------------------------------------ level-1 tables */

struct tables {
    struct cp15 reg;
    uint32_t n, proc_pa, proc_len, kern_pa;
    const volatile uint32_t *proc, *kern;
};

/* Reads the translation registers on the current core (SYS mode needed) and maps both level-1
 * tables read-only. Returns 0 or the exit code. */
static int tables_open(struct tables *t)
{
    volatile uint32_t sink = 0;
    uint32_t i;

    memset(t, 0, sizeof(*t));
    read_cp15(&t->reg);
    t->n = t->reg.ttbcr & 7u;
    t->proc_len = tbl_ttbr0_size(t->n);
    t->proc_pa = t->reg.ttbr0 & ~(t->proc_len - 1);
    t->kern_pa = t->reg.ttbr1 & ~0x3FFFu;
    out("LOADER tables ttbcr=0x%08lx ttbr0=0x%08lx ttbr1=0x%08lx sctlr=0x%08lx dacr=0x%08lx "
        "prrr=0x%08lx nmrr=0x%08lx\n",
        (unsigned long)t->reg.ttbcr, (unsigned long)t->reg.ttbr0, (unsigned long)t->reg.ttbr1,
        (unsigned long)t->reg.sctlr, (unsigned long)t->reg.dacr, (unsigned long)t->reg.prrr,
        (unsigned long)t->reg.nmrr);
    if ((t->reg.ttbcr & ~7u) || (t->reg.ttbr0 & (t->proc_len - 1) & ~0x7Fu) ||
        !(t->reg.sctlr & 1u)) {
        out("LOADER tables unexpected TTBCR flags, TTBR0 low bits or MMU off: refusing\n");
        return 3;
    }
    out("LOADER tables process L1 pa=0x%08lx len=0x%lx kernel L1 pa=0x%08lx\n",
        (unsigned long)t->proc_pa, (unsigned long)t->proc_len, (unsigned long)t->kern_pa);
    t->proc = map_ro_cached(t->proc_pa, t->proc_len < TIO_PAGE ? TIO_PAGE : t->proc_len);
    t->kern = map_ro_cached(t->kern_pa, 0x4000);
    if (!t->proc || !t->kern)
        return 2;
    if (TIO_GUARD()) { /* a fault here is caught; later reads are unguarded */
        for (i = 0; i < t->proc_len / 4; i++)
            sink ^= t->proc[i];
        for (i = 0; i < TBL_L1_ENTRIES; i++)
            sink ^= t->kern[i];
        TIO_UNGUARD();
    } else {
        out("LOADER tables read");
        tio_report_fault();
        return 2;
    }
    return 0;
}

static const char *kind_name(enum tbl_kind kind)
{
    static const char *const names[] = { "fault", "table", "section", "supersection", "reserved" };

    return names[kind];
}

static void summarize(const char *name, const volatile uint32_t *table, uint32_t first, uint32_t end)
{
    uint32_t counts[5] = { 0, 0, 0, 0, 0 }, i, start = first, runs = 0;
    enum tbl_kind kind, run_kind = tbl_kind(table[first]);

    for (i = first; i <= end; i++) {
        kind = i < end ? tbl_kind(table[i]) : TBL_FAULT;
        if (i < end)
            counts[kind]++;
        if (i == end || kind != run_kind) {
            if (run_kind != TBL_FAULT && runs++ < 40)
                out("LOADER   %s [0x%03lx..0x%03lx] va=0x%08lx %s first=0x%08lx last=0x%08lx\n",
                    name, (unsigned long)start, (unsigned long)(i - 1), (unsigned long)start << 20,
                    kind_name(run_kind), (unsigned long)table[start], (unsigned long)table[i - 1]);
            start = i;
            run_kind = kind;
        }
    }
    out("LOADER %s entries 0x%03lx..0x%03lx: fault=%lu table=%lu section=%lu supersection=%lu "
        "reserved=%lu runs=%lu%s\n",
        name, (unsigned long)first, (unsigned long)(end - 1), (unsigned long)counts[0],
        (unsigned long)counts[1], (unsigned long)counts[2], (unsigned long)counts[3],
        (unsigned long)counts[4], (unsigned long)runs, runs > 40 ? " (first 40 printed)" : "");
}

/* Second-level descriptor that the first-level entry `l1` (a page table) holds for va.
 * Returns 0 and the descriptor, or -1. */
static int l2_entry(uint32_t l1, uint32_t va, uint32_t *pte)
{
    uint32_t l2_pa;
    const volatile uint32_t *page;
    volatile int ok = 0;

    if (tbl_kind(l1) != TBL_TABLE)
        return -1;
    l2_pa = (l1 & 0xFFFFFC00u) + ((va >> 12) & 0xFFu) * 4;
    page = map_ro_cached(l2_pa & ~(TIO_PAGE - 1), TIO_PAGE);
    if (!page)
        return -1;
    if (TIO_GUARD()) {
        *pte = page[(l2_pa & (TIO_PAGE - 1)) / 4];
        ok = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER tables level-2 read");
        tio_report_fault();
    }
    (void)munmap((void *)(uintptr_t)page, TIO_PAGE);
    return ok ? 0 : -1;
}

/* Descriptor that maps one of our own pages: *level = 1 for a section, 2 for a page.
 * Returns 0 and the descriptor, or -1. */
static int own_pte(const struct tables *t, uint32_t va, uint32_t *pte, int *level)
{
    uint32_t l1;

    if (va >= (0x80000000u >> (t->n ? t->n - 1 : 0)) && t->n)
        return -1;
    l1 = t->proc[va >> 20];
    if (tbl_kind(l1) == TBL_SECT) {
        *pte = l1;
        *level = 1;
        return 0;
    }
    *level = 2;
    return l2_entry(l1, va, pte);
}

/* Memory-type region and S bit for the identity section. Returns 0 or the exit code. */
static int pick_attributes(const struct tables *t, uint32_t own_va, unsigned *region, unsigned *shared)
{
    unsigned n, pte_region = 0, pte_shared = 0;
    uint32_t pte = 0;
    const char *kind = "small-page";
    int picked, level = 2, decoded = -1;

    for (n = 0; n < 8; n++)
        out("LOADER attr region %u (TEX0,C,B=%u%u%u): type=%u inner=%u outer=%u\n", n, (n >> 2) & 1,
            (n >> 1) & 1, n & 1, tbl_prrr_type(t->reg.prrr, n), tbl_nmrr_inner(t->reg.nmrr, n),
            tbl_nmrr_outer(t->reg.nmrr, n));
    if (!(t->reg.sctlr & (1u << 28)) || (t->reg.sctlr & (1u << 29)) || (t->reg.dacr & 3u) != 1u) {
        out("LOADER attr SCTLR.TRE=0, SCTLR.AFE=1 or domain 0 is not client: design assumption "
            "broken, refusing\n");
        return 3;
    }
    picked = tbl_pick_region(t->reg.prrr, t->reg.nmrr);
    if (picked < 0) {
        out("LOADER attr PRRR has no normal-memory region: refusing\n");
        return 3;
    }
    *region = (unsigned)picked;
    *shared = 1;
    if (own_pte(t, own_va, &pte, &level) == 0) {
        if (level == 1) {
            decoded = tbl_section_region(pte, &pte_region, &pte_shared);
            kind = "section";
        } else if ((decoded = tbl_small_page_region(pte, &pte_region, &pte_shared)) != 0) {
            decoded = tbl_large_page_region(pte, &pte_region, &pte_shared);
            kind = "large-page";
        }
    }
    if (decoded == 0) {
        out("LOADER attr own page va=0x%08lx pte=0x%08lx region=%u shared=%u type=%u kind=%s\n",
            (unsigned long)own_va, (unsigned long)pte, pte_region, pte_shared,
            tbl_prrr_type(t->reg.prrr, pte_region), kind);
        if (tbl_prrr_type(t->reg.prrr, pte_region) == 2) {
            *region = pte_region; /* same type as the existing mapping of the same memory */
            *shared = pte_shared;
        }
    } else {
        out("LOADER attr own page va=0x%08lx: no page or section descriptor found, using the PRRR pick\n",
            (unsigned long)own_va);
    }
    out("LOADER attr chosen region=%u shared=%u (PRRR pick was %d) section template=0x%08lx\n",
        *region, *shared, picked, (unsigned long)tbl_section(0, *region, *shared));
    return 0;
}

/* with_ttbcr: the section also switched TTBCR (mmucycle). `ttbr` only checks it. */
static void report_tables(const struct crit_args *a, int with_ttbcr)
{
    out("LOADER ttbr0 seen=0x%08lx inside=0x%08lx after=0x%08lx probe=0x%08lx crumb=0x%05lx\n",
        (unsigned long)a->ttbr0_seen, (unsigned long)a->ttbr0_inside, (unsigned long)a->ttbr0_after,
        (unsigned long)a->probe_got, (unsigned long)a->crumb);
    if (with_ttbcr)
        out("LOADER ttbcr seen=0x%lx inside=0x%lx after=0x%lx\n", (unsigned long)a->ttbcr_seen,
            (unsigned long)a->ttbcr_inside, (unsigned long)a->ttbcr_after);
    else
        out("LOADER ttbcr seen=0x%lx (not switched by this command)\n", (unsigned long)a->ttbcr_seen);
}

static int cmd_ttbr(unsigned cpu)
{
    struct crit_args *a = &g_args;
    struct tables t;
    struct buf b;
    uint32_t offset, words, *copy, diff;
    struct stamp before, after;
    int rc, bad;

    if ((rc = prepare(cpu)) != 0 || (rc = tables_open(&t)) != 0)
        return prep_end(rc);
    if (alloc_contig(&b, BUF_LEN, 0) != 0)
        return tio_end(2, "ALLOC-FAILED");
    offset = tbl_align_offset(b.pa, t.proc_len);
    copy = (uint32_t *)(void *)(b.va + offset);
    words = t.proc_len / 4;
    tbl_copy(copy, t.proc, words);
    diff = tbl_diff(copy, t.proc, words);
    summarize("process-L1", t.proc, 0, words);
    out("LOADER ttbr copy pa=0x%08lx va=0x%08lx words=%lu differing=%lu\n",
        (unsigned long)(b.pa + offset), (unsigned long)(uintptr_t)copy, (unsigned long)words,
        (unsigned long)diff);
    memset(a, 0, sizeof(*a));
    a->expect_cpu = cpu;
    a->timer_va = g_timer_va;
    a->timer_period = g_timer_period;
    a->clean_va = (uint32_t)(uintptr_t)copy;
    a->clean_len = words * 4;
    a->exp_ttbr0 = t.reg.ttbr0;
    a->exp_ttbcr = t.reg.ttbcr;
    a->new_ttbr0 = (b.pa + offset) | (t.reg.ttbr0 & 0x7Fu);
    a->probe = PROBE_MAGIC;
    out("LOADER ENTER ttbr variant=%s cpu=%u ttbr0 0x%08lx -> 0x%08lx -> back "
        "(no BACK line below = the section did not return)\n",
        VARIANT, cpu, (unsigned long)a->exp_ttbr0, (unsigned long)a->new_ttbr0);
    stamp(&before);
    /* No system call from here to the end of the masked section (ClockCycles() is a
     * kernel trap on this device, so the time stamp is taken before the copy, not just before
     * the section). */
    tbl_copy(copy, t.proc, words);
    diff = tbl_diff(copy, t.proc, words);
    if (diff != 0) {
        out("LOADER ttbr the process table changed during the copy (%lu words): not entering\n",
            (unsigned long)diff);
        return tio_end(3, "REFUSED-TABLE-UNSTABLE");
    }
    rc = CRIT(ttbr)(a);
    stamp(&after); /* before any output: the log is O_SYNC */
    out("LOADER BACK ttbr\n");
    bad = report_mask(a, rc);
    report_time(a, &before, &after, 0);
    report_tables(a, 0);
    alive();
    if (rc != CRIT_OK)
        return tio_end(3, rc == CRIT_E_WRONGCPU ? "REFUSED-WRONG-CORE" : "REFUSED-TTBR-CHANGED");
    if (a->probe_got != PROBE_MAGIC || a->ttbr0_after != a->exp_ttbr0 ||
        (!g_dry && a->ttbr0_inside != a->new_ttbr0)) {
        out("LOADER FAIL probe or TTBR0 read-back is wrong\n");
        bad++;
    }
    return tio_end(bad ? 4 : 0, bad ? "TTBR-FAIL" : g_dry ? "TTBR-DRY-OK" : "TTBR-OK");
}

/* Prints the words of the table copy that differ from the live tables (at most TBL_DIFF_MAX). */
static void table_diffs(const char *tag, const char *when, const struct tbl_diffw *list, uint32_t bad)
{
    uint32_t i;

    out("LOADER %s table %s: differing_words=%lu%s\n", tag, when, (unsigned long)bad,
        bad > TBL_DIFF_MAX ? " (the first 16 follow)" : "");
    for (i = 0; i < bad && i < TBL_DIFF_MAX; i++)
        out("LOADER %s table diff index=0x%03lx (va 0x%08lx, %s half) copy=0x%08lx live=0x%08lx\n", tag,
            (unsigned long)list[i].index, (unsigned long)(list[i].index << 20),
            list[i].index < TBL_HALF ? "process" : "kernel", (unsigned long)list[i].copy,
            (unsigned long)list[i].live);
}

/*
 * The copy made earlier no longer matches the live tables (first_bad words, listed in `first`):
 * system calls came between that copy and its verification, and the kernel rewrites a few entries
 * of its table while it passes messages. Copies and verifies again back to back, at most three
 * times (tbl_settle: nothing but the two loops in between). Returns the differing words of the
 * last try; *retries = tries made. Prints what differed.
 */
static uint32_t table_retry(const char *tag, uint32_t *full, const struct tables *t, uint32_t tramp_pa,
                            uint32_t section, uint32_t first_bad, const struct tbl_diffw *first,
                            uint32_t *retries)
{
    struct tbl_diffw list[TBL_DIFF_MAX];
    enum tbl_place place = TBL_PLACE_CONFLICT;
    uint32_t bad, listed = 0;

    table_diffs(tag, "first verification (after the system calls that followed the copy)", first, first_bad);
    bad = tbl_settle(full, t->proc, t->kern, tramp_pa, section, TBL_SETTLE_TRIES, retries, &place, list,
                      TBL_DIFF_MAX, &listed);
    if (listed != 0)
        table_diffs(tag, bad ? "last repeated copy" : "a repeated copy that failed before one matched", list,
                    listed);
    out("LOADER %s table copy repeated back to back: retries=%lu of %lu differing_words=%lu placement=%s\n",
        tag, (unsigned long)*retries, (unsigned long)TBL_SETTLE_TRIES, (unsigned long)bad,
        place == TBL_PLACE_CONFLICT ? "CONFLICT" : "ok");
    return bad;
}

static const char *place_name(enum tbl_place place)
{
    return place == TBL_PLACE_FREE ? "free-slot" : place == TBL_PLACE_IDENTITY ?
           "already-identity-section(overridden in the copy)" : "CONFLICT";
}

struct placed {
    struct buf b;     /* the one buffer still mapped */
    uint32_t offset;  /* of the 16 KiB table inside it; the trampoline page follows */
};

/*
 * Finds memory of our own whose megabyte has a usable identity slot (see tbl_find_place).
 * The first buffer is the usual 64 KiB one. When its megabyte is taken, larger kernel-chosen
 * contiguous buffers are allocated and held until one of them reaches such a megabyte: on the
 * device the allocator hands out the lowest free run first and the kernel table is full from
 * slot 0x81c to 0x90b, so the low runs have to be held for a moment to get past them. Nothing is
 * written to a buffer that is not used. Every buffer but the chosen one is unmapped before this
 * returns, on success and on failure. Returns 0 with *p filled, or the exit code (after
 * tio_end()).
 * need: contiguous bytes wanted from the table on (TBL_USE_LEN for mmucycle; handoff puts the blob
 * behind the trampoline page). floor: lowest physical address accepted for the table (0 = any).
 */
static int place_table(const struct tables *t, struct placed *p, uint32_t need, uint32_t floor,
                       const struct tbl_range *avoid, unsigned avoid_count)
{
    struct buf held[BALLAST_MAX_BUFFERS];
    uint32_t cap = g_ballast_mb << 20, ballast = 0, chunk = BUF_LEN, run = 0;
    uint32_t offset = TBL_NO_PLACE;
    enum tbl_place kind = TBL_PLACE_CONFLICT;
    const char *stop = NULL;
    unsigned count = 0, avoided = 0;
    int chosen = -1;

    while (chosen < 0) {
        struct buf *b = &held[count];

        if (count == BALLAST_MAX_BUFFERS) {
            stop = "the buffer count cap";
            break;
        }
        if (count > 0) {
            while (chunk >= BALLAST_MIN_CHUNK && (ballast + chunk < ballast || ballast + chunk > cap))
                chunk >>= 1;
            if (chunk < BALLAST_MIN_CHUNK) {
                stop = "the --ballast cap";
                break;
            }
        }
        if (alloc_run(b, chunk, &run) != 0) {
            out("LOADER place alloc len=0x%lx failed errno=%d(%s)\n", (unsigned long)chunk, errno,
                strerror(errno));
            if (count == 0)
                return tio_end(2, "ALLOC-FAILED");
            chunk >>= 1;
            if (chunk < BALLAST_MIN_CHUNK) {
                stop = "no contiguous memory left for the smallest buffer";
                break;
            }
            continue;
        }
        if (count > 0)
            ballast += chunk;
        count++;
        offset = tbl_find_place_avoid(t->proc, t->kern, b->pa, run, need, floor, avoid, avoid_count,
                                       &kind, &avoided);
        out("LOADER place buf %u va=0x%08lx pa=0x%08lx len=0x%lx contiguous=0x%lx exec=%d slots "
            "0x%03lx..0x%03lx held=%lu KiB: %s\n",
            count - 1, (unsigned long)(uintptr_t)b->va, (unsigned long)b->pa, (unsigned long)b->len,
            (unsigned long)run, b->exec, (unsigned long)(b->pa >> 20),
            (unsigned long)((b->pa + (run - 1)) >> 20), (unsigned long)((ballast + BUF_LEN) >> 10),
            offset != TBL_NO_PLACE ? place_name(kind) :
            avoided ? "the bytes needed would lie on a segment destination (holding it, trying the next)" :
            floor && b->pa + (run - 1) < floor ? "below the lowest address allowed for the blob "
            "(holding it, trying the next)" :
            "CONFLICT in every megabyte of it (holding it, trying the next)");
        if (offset != TBL_NO_PLACE)
            chosen = (int)count - 1;
        else if (count == 1)
            chunk = BALLAST_CHUNK;
    }
    release_bufs(held, count, chosen);
    if (chosen < 0) {
        out("LOADER place no usable identity slot within %s (%u buffers, %lu KiB of large buffers, "
            "cap %lu MiB)\n",
            stop, count, (unsigned long)(ballast >> 10), (unsigned long)g_ballast_mb);
        return tio_end(3, "REFUSED-NO-FREE-IDENTITY-SLOT");
    }
    p->b = held[chosen];
    p->offset = offset;
    if (claim_window(&p->b, offset, need) != 0) {
        (void)munmap(p->b.va, p->b.len);
        return tio_end(2, "ALLOC-FAILED");
    }
    out("LOADER place using buf %d: table pa=0x%08lx trampoline pa=0x%08lx slot=0x%03lx (%lu KiB of "
        "the %lu KiB buffer are used, the rest is left untouched)\n",
        chosen, (unsigned long)(p->b.pa + offset), (unsigned long)(p->b.pa + offset + TBL_TABLE_LEN),
        (unsigned long)((p->b.pa + offset + TBL_TABLE_LEN) >> 20),
        (unsigned long)(need >> 10), (unsigned long)(p->b.len >> 10));
    return 0;
}

static int cmd_mmucycle(unsigned stage, int solo)
{
    struct crit_args *a = &g_args;
    struct tables t;
    struct placed placed;
    struct buf b;
    const unsigned char *tramp = g_dry ? crit_tramp_dry : crit_tramp_real;
    uint32_t tramp_len = (uint32_t)((g_dry ? crit_tramp_end_dry : crit_tramp_end_real) - tramp);
    uint32_t offset = 0, tramp_pa = 0, section = 0, *full = NULL, bad_words, first_word, i;
    uint32_t retries = 0, tries = 0, listed = 0;
    struct tbl_diffw diffs[TBL_DIFF_MAX];
    unsigned char *tramp_va = NULL;
    unsigned region = 0, shared = 0;
    enum tbl_place place = TBL_PLACE_CONFLICT;
    struct stamp before, after;
    int rc, bad, sync_rc;

    if ((rc = prepare(0)) != 0 || (rc = tables_open(&t)) != 0)
        return prep_end(rc);
    if (t.reg.ttbcr != 1u) {
        out("LOADER mmucycle TTBCR is not 1: the table layout assumes N=1, refusing\n");
        return tio_end(3, "REFUSED-TTBCR");
    }
    summarize("process-L1", t.proc, 0, TBL_HALF);
    summarize("kernel-L1-low", t.kern, 0, TBL_HALF);
    summarize("kernel-L1-high", t.kern, TBL_HALF, TBL_L1_ENTRIES);
    if ((rc = place_table(&t, &placed, TBL_USE_LEN, 0, NULL, 0)) != 0)
        return rc;
    b = placed.b;
    offset = placed.offset;
    full = (uint32_t *)(void *)(b.va + offset);
    tramp_va = b.va + offset + TBL_TABLE_LEN;
    tramp_pa = b.pa + offset + TBL_TABLE_LEN;
    if ((rc = pick_attributes(&t, (uint32_t)(uintptr_t)tramp_va, &region, &shared)) != 0)
        return tio_end(rc, "REFUSED-ATTRIBUTES");
    section = tbl_section(tramp_pa, region, shared);
    place = tbl_build(full, t.proc, t.kern, tramp_pa, section);
    out("LOADER mmucycle table pa=0x%08lx trampoline pa=0x%08lx slot=0x%03lx %s entry there=0x%08lx "
        "placement=%s\n",
        (unsigned long)(b.pa + offset), (unsigned long)tramp_pa, (unsigned long)(tramp_pa >> 20),
        (tramp_pa >> 20) < TBL_HALF ? "process" : "kernel",
        (unsigned long)tbl_slot_entry(t.proc, t.kern, tramp_pa), place_name(place));
    if (place == TBL_PLACE_CONFLICT) {
        out("LOADER mmucycle the slot was taken between the search and the build: not entering\n");
        return tio_end(3, "REFUSED-TABLE-UNSTABLE");
    }
    if (tramp_len == 0 || tramp_len > TIO_PAGE)
        return tio_end(2, "TRAMPOLINE-SIZE");
    for (i = 0; i < tramp_len; i++)
        ((volatile unsigned char *)tramp_va)[i] = tramp[i];
    first_word = *(const uint32_t *)(const void *)tramp;
    errno = 0;
    sync_rc = msync(tramp_va, TIO_PAGE, MS_SYNC | MS_INVALIDATE_ICACHE);
    i = sync_rc ? (uint32_t)errno : 0;
    bad_words = tbl_verify_list(full, t.proc, t.kern, tramp_pa, section, diffs, TBL_DIFF_MAX);
    if (bad_words != 0)
        bad_words = table_retry("mmucycle", full, &t, tramp_pa, section, bad_words, diffs, &retries);
    out("LOADER mmucycle section=0x%08lx trampoline va=0x%08lx len=%lu first_word=0x%08lx "
        "msync(INVALIDATE_ICACHE)=%d errno=%lu verify_bad_words=%lu table_retries=%lu\n",
        (unsigned long)section, (unsigned long)(uintptr_t)tramp_va, (unsigned long)tramp_len,
        (unsigned long)first_word, sync_rc, (unsigned long)i, (unsigned long)bad_words,
        (unsigned long)retries);
    if (stage == 1)
        return tio_end(bad_words ? 4 : 0, bad_words ? "TABLE-VERIFY-FAIL" : "MMUCYCLE-STAGE1-TABLE-OK");
    if (bad_words != 0) {
        out("LOADER mmucycle the table copy did not settle in %lu repeats: not entering\n",
            (unsigned long)TBL_SETTLE_TRIES);
        return tio_end(3, "REFUSED-TABLE-UNSTABLE");
    }

    if ((rc = calibrate(0)) != 0)
        return prep_end(rc);
    memset(a, 0, sizeof(*a));
    a->expect_cpu = 0;
    a->flags = solo ? F_SOLO : 0;
    a->stage = stage;
    a->timer_va = g_timer_va;
    a->timer_period = g_timer_period;
    a->poll_iters = cap_for(POLL_MS);
    a->hold_iters = cap_for(100); /* only sizes T1's park cap: the section itself has no hold */
    a->exp_ttbr0 = t.reg.ttbr0;
    a->exp_ttbcr = t.reg.ttbcr;
    a->new_ttbr0 = (b.pa + offset) | (t.reg.ttbr0 & 0x7Fu);
    a->probe = PROBE_MAGIC;
    a->tramp_va = (uint32_t)(uintptr_t)tramp_va;
    a->tramp_len = tramp_len;
    a->clean_va = (uint32_t)(uintptr_t)full; /* the table and the trampoline right behind it */
    a->clean_len = 0x4000u + tramp_len;
    if (!g_dry)
        a->tramp_entry = tramp_pa;
    else if (b.exec)
        a->tramp_entry = (uint32_t)(uintptr_t)tramp_va;
    else
        a->tramp_entry = (uint32_t)(uintptr_t)tramp; /* no executable buffer: the copy in the image */
    if (!solo && (rc = t1_start()) != 0)
        return tio_end(rc, rc == 3 ? "CPU1-UNAVAILABLE" : "PREPARE-FAILED");
    out("LOADER ENTER mmucycle variant=%s stage=%u solo=%d ttbr0 0x%08lx -> 0x%08lx ttbcr 1 -> 0 "
        "trampoline entry=0x%08lx (no BACK line below = the section did not return)\n",
        VARIANT, stage, solo, (unsigned long)a->exp_ttbr0, (unsigned long)a->new_ttbr0,
        (unsigned long)a->tramp_entry);
    stamp(&before);
    /* No system call from here to the end of the masked section (ClockCycles() is a kernel trap
     * on this device, so the time stamp comes before the table is built). */
    bad_words = tbl_settle(full, t.proc, t.kern, tramp_pa, section, TBL_SETTLE_TRIES, &tries, &place, diffs,
                            TBL_DIFF_MAX, &listed);
    if (place == TBL_PLACE_CONFLICT || bad_words != 0) {
        a->t0_cmd = CMD_ABORT;
        out("LOADER mmucycle the tables changed during the copy (%lu words, %lu tries): not entering\n",
            (unsigned long)bad_words, (unsigned long)tries);
        if (place != TBL_PLACE_CONFLICT)
            table_diffs("mmucycle", "copy right before the section", diffs, listed);
        return tio_end(3, "REFUSED-TABLE-UNSTABLE");
    }
    rc = CRIT(mmucycle)(a);
    stamp(&after); /* before any output: the log is O_SYNC */
    out("LOADER BACK mmucycle stage=%u (table copy right before the section: tries=%lu)\n", stage,
        (unsigned long)tries);
    if (listed != 0)
        table_diffs("mmucycle", "a copy right before the section that failed before one matched", diffs, listed);
    bad = report_mask(a, rc);
    report_time(a, &before, &after, 0);
    report_tables(a, 1);
    out("LOADER mmucycle ident_read=0x%08lx sctlr before=0x%08lx written=0x%08lx read_while_off=0x%08lx "
        "after=0x%08lx t1_seen=%s poll_left=%lu\n",
        (unsigned long)a->probe_ident, (unsigned long)a->sctlr_before, (unsigned long)a->sctlr_offval,
        (unsigned long)a->sctlr_read_off, (unsigned long)a->sctlr_after, t1_name(a->t1_seen),
        (unsigned long)a->poll_left);
    if (!solo)
        bad += t1_finish(rc);
    alive();
    if (rc != CRIT_OK)
        return tio_end(3, rc == CRIT_E_NOPARK ? "MMUCYCLE-ABORTED-CPU1-NOT-PARKED" :
                          rc == CRIT_E_WRONGCPU ? "REFUSED-WRONG-CORE" : "REFUSED-TTBR-CHANGED");
    if (a->probe_got != PROBE_MAGIC || a->ttbr0_after != a->exp_ttbr0 ||
        a->ttbcr_after != a->exp_ttbcr || !(a->sctlr_after & 1u)) {
        out("LOADER FAIL probe, TTBR0/TTBCR restore or SCTLR.M is wrong\n");
        bad++;
    }
    if (!g_dry && (a->ttbr0_inside != a->new_ttbr0 || a->ttbcr_inside != 0)) {
        out("LOADER FAIL TTBR0/TTBCR read-back inside the section is wrong\n");
        bad++;
    }
    if (stage >= 3 && (a->probe_ident != first_word || !(a->crumb & CR_TRAMP_OUT) ||
                       !(a->crumb & CR_BACK))) {
        out("LOADER FAIL identity read or trampoline breadcrumbs are wrong\n");
        bad++;
    }
    if (stage >= 4 && (!(a->crumb & CR_M_BACK) || a->sctlr_before != t.reg.sctlr ||
                       (!g_dry && (a->sctlr_read_off & 1u)))) {
        out("LOADER FAIL SCTLR.M did not go off and on as expected\n");
        bad++;
    }
    if (stage >= 5 && !(a->crumb & CR_CLEAN_DONE)) {
        out("LOADER FAIL the set/way clean did not run\n");
        bad++;
    }
    return tio_end(bad ? 4 : 0, bad ? "MMUCYCLE-FAIL" : g_dry ? "MMUCYCLE-DRY-OK" : "MMUCYCLE-OK");
}

/* ------------------------------------------------------------------ handoff */

/*
 * The handoff. The contract with the payload is documented in bb10/payload. Order:
 *   1 read the blob file, check its header (ow_check_header)
 *   2 find this boot's "bb2droid_trace" object in the preservedmem table of contents (read-only) and
 *     require --pmem-base to be its address; the blob's word page and text log must lie in it
 *   3 pin to CPU0, read the translation tables, place table + trampoline page + blob in one
 *     contiguous buffer of our own (identity slot for the trampoline, blob at 0x8FE00000 or above)
 *   4 copy the trampoline, its parameter block and the blob; read the blob back
 *   5 map the word page and the KPSS block (the only writable physical mappings, map_rw_page)
 *   6 real run: clear the word page, word[1] = id. Loader stages go to word[0xC0..0xDF]
 *   7 start T1 (CPU1), print the last line, fsync and close the log
 *   8 no system call from here: rebuild the table, pet the watchdog once, mask, go
 * --check stops after 5. --dry does everything but 6's clearing and comes back from 8.
 *
 * A kernel boot: a blob whose header lists relocation segments comes as a bundle (the blob,
 * then the bytes of each segment: loader-handoff.h, pack-bundle.py). 1 also checks the segment table
 * and the file length; 3 asks for room for the segment sources behind the blob and keeps all of
 * it off the destinations; 4 loads the sources, reads their checksums back, writes their
 * addresses into the runtime area (+0x184) and checks that the zImage and the ATAG list point at
 * this boot's object; 5 also maps the kernel's breadcrumb page, which 6 clears in a real run.
 * The payload, not this program, copies the segments: a rehearsal never touches a destination.
 */

static unsigned char g_blob[OWH_MEM_MAX];

/* The one writable mapping of physical memory this process does not own. The policy
 * (ow_rw_target_ok) allows the KPSS timer block, pages inside the preservedmem object of this
 * boot (the payload's part of it, and for a Linux handoff the kernel's breadcrumb page) and
 * CPU1's park page (the "bb2droid_park" object of this boot). Uncached, so a store is in
 * the device or in RAM when it retires. */
__attribute__((noinline)) static volatile uint32_t *map_rw_page(uint32_t pa, uint32_t pmem_base,
                                                                uint32_t pmem_len, int kernel_page,
                                                                uint32_t park)
{
    void *va;

    if (!ow_rw_target_ok(pa, TIO_PAGE, pmem_base, pmem_len, kernel_page, park)) {
        out("LOADER map-rw pa=0x%08lx rejected: not the KPSS block, not inside the object "
            "0x%08lx+0x%lx and not the park page\n",
            (unsigned long)pa, (unsigned long)pmem_base, (unsigned long)pmem_len);
        return NULL;
    }
    va = mmap64(NULL, TIO_PAGE, PROT_READ | PROT_WRITE | PROT_NOCACHE, MAP_PHYS | MAP_SHARED, NOFD,
                (off64_t)pa);
    if (va == MAP_FAILED) {
        out("LOADER map-rw pa=0x%08lx failed errno=%d(%s)\n", (unsigned long)pa, errno,
            strerror(errno));
        return NULL;
    }
    out("LOADER map-rw pa=0x%08lx len=0x1000 prot=READ|WRITE|NOCACHE va=0x%08lx\n",
        (unsigned long)pa, (unsigned long)(uintptr_t)va);
    return va;
}

/* The only device register write of this program: AP watchdog RST <- 1, what the stock
 * `watchdog` daemon writes every 40 s. */
__attribute__((noinline)) static void wdt_pet(volatile uint32_t *kpss)
{
    kpss[OWH_KPSS_WDT_RST / 4] = 1;
}

static void ow_stage(volatile uint32_t *words, uint32_t stage)
{
    if (words)
        words[stage] = OWS_BASE | stage;
}

static unsigned char g_bounce[0x8000];

/* Reads the blob part of the file into g_blob. *total = length of the file; *blob_len = length of
 * its blob part: the whole file, or the header's +0x14 when the header lists segments and that
 * many bytes are there (the segment bytes follow: *seg_fd is then open and positioned at them,
 * else it is -1). The file is read through once to learn its length and opened again for the
 * segments (no seek: the import list stays what it was). Returns 0 or -1. */
static int blob_read(const char *path, uint32_t *blob_len, uint32_t *total, int *seg_fd)
{
    uint32_t at = 0, want, declared, skipped = 0;
    long got;
    int fd = open(path, O_RDONLY);

    *seg_fd = -1;
    if (fd < 0) {
        out("LOADER handoff cannot open %s errno=%d(%s)\n", path, errno, strerror(errno));
        return -1;
    }
    for (;;) {
        if (at < sizeof(g_blob))
            got = (long)read(fd, g_blob + at, sizeof(g_blob) - at);
        else
            got = (long)read(fd, g_bounce, sizeof(g_bounce));
        if (got < 0) {
            out("LOADER handoff read of %s failed at 0x%lx errno=%d(%s)\n", path, (unsigned long)at, errno,
                strerror(errno));
            (void)close(fd);
            return -1;
        }
        if (got == 0)
            break;
        at += (uint32_t)got;
        if (at > OWH_BUNDLE_MAX) {
            out("LOADER handoff %s is longer than 0x%lx bytes\n", path, (unsigned long)OWH_BUNDLE_MAX);
            (void)close(fd);
            return -1;
        }
    }
    (void)close(fd);
    *total = at;
    *blob_len = at;
    want = at < sizeof(g_blob) ? at : (uint32_t)sizeof(g_blob);
    if (want >= OWH_HDR_SIZE && ow_le32(g_blob + OWH_O_NSEG) != 0) {
        declared = ow_le32(g_blob + OWH_O_FILE_SIZE);
        if (declared <= want)
            *blob_len = declared;
        fd = open(path, O_RDONLY);
        if (fd < 0) {
            out("LOADER handoff cannot open %s again errno=%d(%s)\n", path, errno, strerror(errno));
            return -1;
        }
        while (skipped < *blob_len && skipped < at) { /* up to the first byte after the blob part */
            want = *blob_len - skipped < sizeof(g_bounce) ? *blob_len - skipped : (uint32_t)sizeof(g_bounce);
            got = (long)read(fd, g_bounce, want);
            if (got <= 0) {
                out("LOADER handoff second read of %s failed at 0x%lx\n", path, (unsigned long)skipped);
                (void)close(fd);
                return -1;
            }
            skipped += (uint32_t)got;
        }
        *seg_fd = fd;
        return 0;
    }
    if (at > sizeof(g_blob)) {
        out("LOADER handoff %s is longer than 0x%lx bytes and its header lists no segments\n", path,
            (unsigned long)sizeof(g_blob));
        return -1;
    }
    return 0;
}

/* Reads the next `bytes` of the bundle into our own memory. The file data goes through a bounce
 * buffer so that every store to the placed copy is made by this thread, which is pinned to CPU0
 * (contract 2.3, step 1). Returns 0 or -1. */
static int seg_load(int fd, volatile unsigned char *to, uint32_t bytes)
{
    uint32_t at = 0, i;

    while (at < bytes) {
        uint32_t want = bytes - at < sizeof(g_bounce) ? bytes - at : (uint32_t)sizeof(g_bounce);
        long got = (long)read(fd, g_bounce, want);

        if (got <= 0)
            return -1;
        for (i = 0; i < (uint32_t)got; i++)
            to[at + i] = g_bounce[i];
        at += (uint32_t)got;
    }
    return 0;
}

/* Looks an object up in the table of contents of this boot: "bb2droid_trace" (--pmem-base) or, park != 0,
 * "bb2droid_park" (--park-base). 0, or the exit code after tio_end(). */
static int pmem_lookup(uint32_t want_pa, uint32_t *size, int park)
{
    const char *name = park ? OWM_PARK_NAME : OWM_NAME, *option = park ? "--park-base" : "--pmem-base";
    static unsigned char toc[OWM_TOC_BYTES];
    struct tio_map map;
    volatile int ok = 0;
    uint32_t pa = 0, i;
    int rc = tio_map_ro(OWM_TOC_PA, OWM_TOC_BYTES, &map);

    if (rc != 0)
        return tio_end(tio_map_rc(rc), "PMEM-TOC-MAP-FAILED");
    if (TIO_GUARD()) {
        for (i = 0; i < OWM_TOC_BYTES; i++)
            toc[i] = map.p[i];
        ok = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff preservedmem table read");
        tio_report_fault();
    }
    tio_unmap(&map);
    if (!ok)
        return tio_end(2, "PMEM-TOC-READ-FAILED");
    rc = ow_toc_find(toc, name, &pa, size);
    if (rc != 0) {
        out("LOADER handoff preservedmem has %s \"%s\" entry in this boot: run `pmem-object reserve %s "
            "%s` first%s\n",
            rc == -1 ? "no" : "a damaged", name, name, park ? "1000" : "80000",
            park ? " and give the address it prints as --park-base" :
                   " and build the blob with the address it prints");
        return tio_end(3, park ? "REFUSED-PARK-NOT-RESERVED" : "REFUSED-PMEM-NOT-RESERVED");
    }
    out("LOADER handoff preservedmem object %s pa=0x%08lx size=0x%lx (table of contents of this "
        "boot) %s=0x%08lx\n",
        name, (unsigned long)pa, (unsigned long)*size, option, (unsigned long)want_pa);
    if (pa != want_pa) {
        out("LOADER handoff the object is not where %s says%s\n", option,
            park ? "" : ": rebuild the blob for this boot");
        return tio_end(3, park ? "REFUSED-PARK-MOVED" : "REFUSED-PMEM-MOVED");
    }
    return 0;
}

/* ---- the GPU before the jump ---------------------------------------------------------------
 * QNX's driver stops the GPU's core clock when everything asked for has been drawn. A jump in the
 * middle of a frame leaves the GPU running through commands and page tables in memory that is the
 * new kernel's from then on. The kernel lets it finish as early as it can (q20_gpu_quiet()); it is
 * better not to hand one over. So the jump waits until the clock has been off for GPU_QUIET_MS: the
 * boot chooser's last words on the screen are such a frame. It goes ahead after GPU_WAIT_MS in any
 * case, because something that moves on the screen must not keep Android from starting. One
 * register is read, nothing is written. */
#define GPU_QUIET_MS 40u
#define GPU_WAIT_MS 3000u

static void gpu_quiet(void)
{
#ifdef DEV_GPU_CLOCK_REG
    struct tio_map map;
    volatile uint32_t looks = 0, running = 0, last = 0;
    volatile uint64_t begin, off_since, now;
    volatile int quiet = 0, ok = 0;

    if (tio_map_ro(DEV_GPU_CLOCK_REG, 4, &map) != 0) {
        out("LOADER handoff gpu: the clock register cannot be mapped, going on without a look\n");
        return;
    }
    begin = off_since = now = now_ns();
    if (TIO_GUARD()) {
        /* bounded by the number of looks too: a look takes 1 ms or more, also when the time stands still */
        while (!quiet && looks < GPU_WAIT_MS && now - begin < GPU_WAIT_MS * 1000000ull) {
            last = *(const volatile uint32_t *)(const volatile void *)map.p;
            looks++;
            now = now_ns();
            if (last & DEV_GPU_CLOCK_ON) {
                running++;
                off_since = now;
            } else if (now - off_since >= GPU_QUIET_MS * 1000000ull) {
                quiet = 1;
            }
            if (!quiet)
                sleep_ms(1);
        }
        ok = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff gpu clock read");
        tio_report_fault();
    }
    tio_unmap(&map);
    if (ok)
        out("LOADER handoff gpu: clock register 0x%08lx, running in %lu of %lu looks, waited %lu ms: %s\n",
            (unsigned long)last, (unsigned long)running, (unsigned long)looks,
            (unsigned long)((now - begin) / 1000000ull),
            quiet ? "it has stopped" : "it does NOT stop, going on (the kernel holds it)");
#endif
}

/* The ring is an auxiliary channel the payload appends to: its magic must be there now. */
static int ring_check(uint32_t ring_pa, uint32_t want)
{
    struct tio_map map;
    volatile uint32_t got = 0;
    volatile int ok = 0;
    int rc = tio_map_ro(ring_pa & ~3u, 4, &map);

    if (rc != 0)
        return tio_end(tio_map_rc(rc), "RING-MAP-FAILED");
    if (TIO_GUARD()) {
        got = *(const volatile uint32_t *)(const volatile void *)map.p;
        ok = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff ring read");
        tio_report_fault();
    }
    tio_unmap(&map);
    out("LOADER handoff ring pa=0x%08lx first word=0x%08lx expected=0x%08lx\n", (unsigned long)ring_pa,
        (unsigned long)got, (unsigned long)want);
    if (!ok)
        return tio_end(2, "RING-READ-FAILED");
    if (got != want)
        return tio_end(3, "REFUSED-RING-MAGIC");
    return 0;
}

/* ------------------------------------------------------------------ handoff: TrustZone pet
 * A blob with OWH_F_TZ_PET gets the tokens of a `tzwdt-state export`
 * file. Nothing here writes outside this process: the export is read, the live bide process is read
 * (/proc/<pid>/as, O_RDONLY, four bytes), the SCM buffer page is mapped read-only, and the token
 * table goes into the blob's own memory. Tokens are printed up to their first eight bytes. */
static struct ow_export g_tzx;
static char g_tz_text[OWX_FILE_MAX + 4];

/* The Q20Z block lies behind the stub's words in the park page. */
typedef char owq_fits_the_park_page[(OWQ_OFFSET >= OWK_SIZE && OWQ_OFFSET + OWQ_BYTES <= OWM_PARK_BYTES &&
                                     !(OWQ_OFFSET & 3u) && !(OWQ_BYTES & 3u)) ? 1 : -1];

/* The export file: read whole, parsed, compared with what the blob will send. block != 0: for the
 * Q20Z block of a kernel bundle, which takes H and no token. 0, or the exit code. */
static int tz_load(const char *path, uint32_t pets, int block)
{
    uint32_t i;

    uint32_t at = 0;
    enum ow_xerr xe;
    long got = 0;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        out("LOADER handoff cannot open the bide state %s errno=%d(%s)\n", path, errno, strerror(errno));
        return tio_end(2, "TZ-STATE-READ-FAILED");
    }
    while (at < sizeof(g_tz_text) && (got = (long)read(fd, g_tz_text + at, sizeof(g_tz_text) - at)) > 0)
        at += (uint32_t)got;
    (void)close(fd);
    if (got < 0) {
        out("LOADER handoff read of the bide state %s failed errno=%d(%s)\n", path, errno, strerror(errno));
        return tio_end(2, "TZ-STATE-READ-FAILED");
    }
    xe = ow_export_parse(g_tz_text, at, &g_tzx);
    for (got = 0; got < (long)sizeof(g_tz_text); got++) /* the file held H and every token */
        ((volatile char *)g_tz_text)[got] = 0;
    out("LOADER handoff bide state file=%s bytes=%lu%s parse: %s\n", path, (unsigned long)at,
        at > OWX_FILE_MAX ? "(or more)" : "", ow_xerr_name(xe));
    if (xe != OWX_OK)
        return tio_end(3, "REFUSED-TZ-STATE");
    if (block) {
        for (i = 0; i < OWT_MAX_TOKENS * OWT_TOKEN_BYTES; i++) /* the block takes no token */
            ((volatile unsigned char *)g_tzx.token)[i] = 0;
        out("LOADER handoff bide state: pid=%lu counter=0x%08lx counter_va=0x%08lx tzbuf_pa=0x%08lx "
            "tzbuf_check=MATCH period_ms=%lu export_epoch=%lu h=%s (for the Q20Z block: the kernel's first "
            "pet is counter 0x%08lx)\n",
            (unsigned long)g_tzx.pid, (unsigned long)g_tzx.counter, (unsigned long)g_tzx.counter_va,
            (unsigned long)g_tzx.tzbuf_pa, (unsigned long)ow_q20z_period_ms(&g_tzx),
            (unsigned long)g_tzx.time_epoch,
            g_tzx.has_h == 1u ? "present, 32 bytes" : g_tzx.has_h ? "MALFORMED (not 64 hex digits)" : "MISSING",
            (unsigned long)(g_tzx.counter + 1u));
        if (g_tzx.has_h == 1u)
            out("LOADER handoff bide state: h=%02x%02x%02x%02x%02x%02x%02x%02x.. (first 8 of 32 bytes)\n",
                g_tzx.h[0], g_tzx.h[1], g_tzx.h[2], g_tzx.h[3], g_tzx.h[4], g_tzx.h[5], g_tzx.h[6], g_tzx.h[7]);
        if (g_tzx.has_h != 1u || ow_q20z_period_ms(&g_tzx) == 0) {
            out("LOADER handoff the export has no usable \"h\" line or period: the Q20Z block cannot be "
                "made (export again with the current tzwdt-state)\n");
            return tio_end(3, "REFUSED-TZ-STATE");
        }
        return 0;
    }
    for (i = 0; i < OWX_H_BYTES; i++) /* a token-table blob never needs H */
        ((volatile unsigned char *)g_tzx.h)[i] = 0;
    g_tzx.has_h = 0;
    out("LOADER handoff bide state: pid=%lu counter=0x%08lx counter_va=0x%08lx tzbuf_pa=0x%08lx "
        "tzbuf_check=MATCH tokens=%lu (table takes %lu, the blob sends %lu) period_s=%lu export_epoch=%lu "
        "token[0x%08lx]=%02x%02x%02x%02x%02x%02x%02x%02x.. (first 8 of 32 bytes)\n",
        (unsigned long)g_tzx.pid, (unsigned long)g_tzx.counter, (unsigned long)g_tzx.counter_va,
        (unsigned long)g_tzx.tzbuf_pa, (unsigned long)g_tzx.tokens, (unsigned long)g_tzx.stored,
        (unsigned long)pets, (unsigned long)(g_tzx.period_ns / 1000000000ull),
        (unsigned long)g_tzx.time_epoch, (unsigned long)(g_tzx.counter + 1u), g_tzx.token[0][0],
        g_tzx.token[0][1], g_tzx.token[0][2], g_tzx.token[0][3], g_tzx.token[0][4], g_tzx.token[0][5],
        g_tzx.token[0][6], g_tzx.token[0][7]);
    if (g_tzx.stored < pets) {
        out("LOADER handoff the export holds %lu tokens, the blob sends %lu pets: export more\n",
            (unsigned long)g_tzx.stored, (unsigned long)pets);
        return tio_end(3, "REFUSED-TZ-STATE");
    }
    return 0;
}

/* bide's counter word, read from the live process: /proc/<pid>/as opened read-only, four bytes at
 * counter_va. 0, -1 (cannot open: bide is gone or has another pid), -2 (cannot read there). */
__attribute__((noinline)) static int tz_counter_read(uint32_t *value)
{
    char path[24] = "/proc/";
    unsigned char raw[4];
    uint32_t pid = g_tzx.pid, digits = 0, at = 6, i;
    char rev[12];
    int fd;

    do {
        rev[digits++] = (char)('0' + pid % 10u);
        pid /= 10u;
    } while (pid != 0 && digits < sizeof(rev));
    while (digits != 0)
        path[at++] = rev[--digits];
    for (i = 0; i < 4; i++)
        path[at++] = "/as"[i]; /* with the terminator */
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    if (lseek64(fd, (off64_t)g_tzx.counter_va, SEEK_SET) == (off64_t)-1 || read(fd, raw, 4) != 4) {
        (void)close(fd);
        return -2;
    }
    (void)close(fd);
    *value = ow_le32(raw);
    return 0;
}

/* The counter must still be the export's: one stock pet in between and every token is one late.
 * 0, or the exit code after tio_end(). */
static int tz_counter_check(const char *when)
{
    uint32_t live = 0;
    int rc = tz_counter_read(&live);

    if (rc != 0) {
        out("LOADER handoff bide counter (%s): cannot %s /proc/%lu/as at 0x%08lx errno=%d(%s)\n", when,
            rc == -1 ? "open" : "read", (unsigned long)g_tzx.pid, (unsigned long)g_tzx.counter_va, errno,
            strerror(errno));
        return tio_end(3, "REFUSED-TZ-COUNTER");
    }
    out("LOADER handoff bide counter (%s): /proc/%lu/as at 0x%08lx reads 0x%08lx, the export says 0x%08lx: %s\n",
        when, (unsigned long)g_tzx.pid, (unsigned long)g_tzx.counter_va, (unsigned long)live,
        (unsigned long)g_tzx.counter,
        live == g_tzx.counter ? "same" : "DIFFERENT (a stock pet came after the export: export again)");
    return live == g_tzx.counter ? 0 : tio_end(3, "REFUSED-TZ-COUNTER");
}

/* Time to the next stock pet, now. 0 when it is at least min_left_s (and at most one period). */
static int tz_left_check(const char *when, uint32_t min_left_s, uint32_t *left_ms)
{
    uint64_t now = now_ns();
    int rc = now == 0 ? -1 : ow_tz_left(g_tzx.expiry_ns, g_tzx.period_ns, now, left_ms);

    out("LOADER handoff next stock pet (%s): in %lu ms%s, needs at least %lu s: %s\n", when,
        (unsigned long)*left_ms, rc == -1 ? " (due or overdue)" : rc == -2 ? " (more than one period)" : "",
        (unsigned long)min_left_s,
        rc == 0 && *left_ms >= min_left_s * 1000u ? "OK" :
        rc == -2 ? "REFUSED, the export does not belong to this boot's clock" :
                   "REFUSED: wait for the next stock pet (tzwdt-state watch), export again and start within "
                   "the first minute after it");
    return rc == 0 && *left_ms >= min_left_s * 1000u ? 0 : -1;
}

/* The buffer page, read only: after a stock pet its first three words are 0xC, 0xC, 1. */
static int tz_buffer_peek(void)
{
    volatile uint32_t w[3] = { 0, 0, 0 };
    volatile int ok = 0;
    struct tio_map map;
    int rc = tio_map_ro(g_tzx.tzbuf_pa, 12, &map);

    if (rc != 0)
        return tio_end(tio_map_rc(rc), "TZ-BUFFER-MAP-FAILED");
    if (TIO_GUARD()) {
        w[0] = ((const volatile uint32_t *)(const volatile void *)map.p)[0];
        w[1] = ((const volatile uint32_t *)(const volatile void *)map.p)[1];
        w[2] = ((const volatile uint32_t *)(const volatile void *)map.p)[2];
        ok = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff tz buffer read");
        tio_report_fault();
    }
    tio_unmap(&map);
    if (!ok)
        return tio_end(2, "TZ-BUFFER-READ-FAILED");
    ok = w[0] == OWX_TZBUF_W0 && w[1] == OWX_TZBUF_W1 && w[2] == OWX_TZBUF_W2;
    out("LOADER handoff tz buffer page pa=0x%08lx reads +0=0x%lx +4=0x%lx +8=0x%lx (a stock pet leaves "
        "0xc 0xc 0x1; read only, the loader never writes this page): %s\n",
        (unsigned long)g_tzx.tzbuf_pa, (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2],
        ok ? "OK" : "NOT the answer of a stock pet");
    return ok ? 0 : tio_end(3, "REFUSED-TZ-BUFFER");
}

/* Writes the table at `t` and reads it back: bytes that differ. One copy of each in the image. */
__attribute__((noinline)) static uint32_t tz_table_same(const volatile unsigned char *t, uint32_t left_ms,
                                                        uint32_t since)
{
    return ow_tz_table_diff(t, &g_tzx, left_ms, g_tzx.counter, since);
}

__attribute__((noinline)) static uint32_t tz_table_put(volatile unsigned char *t, uint32_t left_ms,
                                                       uint32_t since)
{
    ow_tz_table(t, &g_tzx, left_ms, g_tzx.counter, since);
    return tz_table_same(t, left_ms, since);
}

/* The Q20Z block at park page + OWQ_OFFSET, through the uncached mapping of that
 * page. Written, read back; a rehearsal then clears H again (clear_h) and checks that. Returns
 * the differing bytes, 0xFFFFFFFF after a fault. */
__attribute__((noinline)) static uint32_t zb_same(volatile uint32_t *park, uint32_t left_ms, int clear_h)
{
    volatile uint32_t diff = 0xFFFFFFFFu;

    if (TIO_GUARD()) {
        diff = ow_q20z_diff((const volatile unsigned char *)(const volatile void *)park + OWQ_OFFSET, &g_tzx,
                            left_ms, clear_h);
        TIO_UNGUARD();
    } else {
        out("LOADER handoff Q20Z block read");
        tio_report_fault();
    }
    return diff;
}

__attribute__((noinline)) static uint32_t zb_put(volatile uint32_t *park, uint32_t left_ms, int clear_h)
{
    volatile unsigned char *block = (volatile unsigned char *)(volatile void *)park + OWQ_OFFSET;
    volatile uint32_t diff = 0xFFFFFFFFu;
    uint32_t i;

    if (TIO_GUARD()) {
        ow_q20z(block, &g_tzx, left_ms, 0);
        diff = ow_q20z_diff(block, &g_tzx, left_ms, 0);
        if (clear_h) {
            for (i = 0; i < OWX_H_BYTES; i++)
                block[OWQ_O_H + i] = 0;
            diff += ow_q20z_diff(block, &g_tzx, left_ms, 1);
        }
        TIO_UNGUARD();
    } else {
        out("LOADER handoff Q20Z block write");
        tio_report_fault();
    }
    return diff;
}

/* A real run that backed out leaves no H in the park page. */
__attribute__((noinline)) static void zb_wipe(volatile uint32_t *park)
{
    volatile unsigned char *block = (volatile unsigned char *)(volatile void *)park + OWQ_OFFSET;
    uint32_t i;

    if (TIO_GUARD()) {
        for (i = 0; i < OWX_H_BYTES; i++)
            block[OWQ_O_H + i] = 0;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff Q20Z block wipe");
        tio_report_fault();
    }
}

static uint32_t tz_since_export(void)
{
    uint32_t now = (uint32_t)time(NULL);

    return g_tzx.time_epoch != 0 && now >= g_tzx.time_epoch ? now - g_tzx.time_epoch : 0;
}

static void ow_reopen_log(void)
{
    if (tio_log < 0 && g_log_path)
        tio_log = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND | O_SYNC, 0644);
}

/* The words of the park page, read through its uncached mapping. Returns 0 when a read faulted. */
struct park_words {
    uint32_t magic, release, state, loops, taken, sctlr, mpidr;
};

static int park_read(const volatile uint32_t *park, struct park_words *w)
{
    volatile int ok = 0;

    memset(w, 0, sizeof(*w));
    if (TIO_GUARD()) {
        w->magic = park[OWK_MAGIC / 4];
        w->release = park[OWK_RELEASE / 4];
        w->state = park[OWK_STATE / 4];
        w->loops = park[OWK_LOOPS / 4];
        w->taken = park[OWK_TAKEN / 4];
        w->sctlr = park[OWK_SCTLR / 4];
        w->mpidr = park[OWK_MPIDR / 4];
        ok = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff park page read");
        tio_report_fault();
    }
    return ok;
}

static const char *park_state_name(uint32_t state)
{
    return state == OWK_PARKED ? "PARKED" : state == OWK_RELEASED ? "RELEASED" :
           state == OWK_CAPPED ? "LEFT-BY-CAP" : state == 0 ? "none" : "?";
}

static int cmd_handoff(const char *path, uint32_t pmem_base, uint32_t park_base, uint32_t park_mode,
                      int rehearse, int check_only, int no_pet, const char *bide_state, uint32_t min_left_s)
{
    const unsigned char *tramp3 = crit_tramp3_real, *stub = crit_park_real;
    uint32_t tramp3_len = (uint32_t)(crit_tramp3_end_real - crit_tramp3_real);
    uint32_t tramp3_ret = (uint32_t)(crit_tramp3_ret_real - crit_tramp3_real);
    uint32_t stub_len = (uint32_t)(crit_park_end_real - crit_park_real);
    uint32_t park_len = 0, park_ret = 0, first_word3 = 0, park_bad = 0, t1_now;
    uint32_t tz_left_ms = 0, tz_since = 0, tz_diff = 0;
    volatile unsigned char *tz_table = NULL;
    int cpu1_lost, tz = 0, zb = 0;
    volatile uint32_t *park = NULL;
    struct park_words pw;
    const char *mode_name = park_mode == OWK_MODE_POLL ? "poll" : "wfe";
    struct crit_args *a = &g_args;
    struct tables t;
    struct placed placed;
    struct buf b;
    const unsigned char *tramp = crit_tramp2_real;
    uint32_t tramp_len = (uint32_t)(crit_tramp2_end_real - crit_tramp2_real);
    uint32_t file_len = 0, total_len = 0, mem, sum, words_pa, log_pa, ring_pa, run_id, pmem_len = 0, need;
    uint32_t offset, tramp_pa, blob_pa, section, bad_words, first_word, i, diff = 0, sum_copy;
    uint32_t *full, wdt[4] = { 0, 0, 0, 0 }, stage_bad = 0, crumb_before[4] = { 0, 0, 0, 0 };
    uint32_t nseg, entry, seg_bytes = 0, seg_bad = 0, src_off[OWH_MAX_SEG], src_pa[OWH_MAX_SEG];
    uint32_t retries = 0, tries = 0, listed = 0;
    struct tbl_range avoid[OWH_MAX_SEG];
    struct tbl_diffw diffs[TBL_DIFF_MAX];
    volatile uint32_t *words = NULL, *kpss = NULL, *crumb = NULL, *param, *rt;
    volatile unsigned char *blob_va;
    unsigned char *tramp_va;
    unsigned region = 0, shared = 0;
    enum tbl_place place;
    enum ow_err e;
    struct stamp before, after;
    struct sched_save t0_sched;
    volatile int guarded = 0;
    int rc, bad, sync_rc, rt_filled, seg_fd = -1;

    /* 1. the blob */
    if (blob_read(path, &file_len, &total_len, &seg_fd) != 0)
        return tio_end(2, "BLOB-READ-FAILED");
    e = ow_check_header(g_blob, file_len);
    if (e == OW_OK && ow_bundle_len(g_blob) != total_len)
        e = OW_E_BUNDLE_LEN;
    out("LOADER handoff blob file=%s length=0x%lx blob part=0x%lx header check: %s\n", path,
        (unsigned long)total_len, (unsigned long)file_len, ow_err_name(e));
    if (e != OW_OK)
        return tio_end(3, "REFUSED-BLOB-HEADER");
    nseg = ow_nseg(g_blob);
    entry = ow_le32(g_blob + OWH_O_ENTRY_PA);
    mem = ow_le32(g_blob + OWH_O_MEM_SIZE);
    sum = ow_le32(g_blob + OWH_O_CHECKSUM);
    words_pa = ow_le32(g_blob + OWH_O_WORDS_PA);
    log_pa = ow_le32(g_blob + OWH_O_LOG_PA);
    ring_pa = ow_le32(g_blob + OWH_O_RING_PA);
    rt_filled = ow_le32(g_blob + OWH_O_RT_MAGIC) == OWH_RT_MAGIC;
    run_id = rt_filled ? ow_le32(g_blob + OWH_O_RT_RUN_ID) : 0;
    out("LOADER handoff blob mem_size=0x%lx checksum=0x%08lx id=0x%08lx%s kpss=0x%08lx words=0x%08lx "
        "log=0x%08lx+0x%lx ring=0x%08lx deny_ranges=%lu\n",
        (unsigned long)mem, (unsigned long)sum, (unsigned long)run_id,
        rt_filled ? "" : "(runtime area empty)", (unsigned long)ow_le32(g_blob + OWH_O_KPSS_BASE),
        (unsigned long)words_pa, (unsigned long)log_pa, (unsigned long)ow_le32(g_blob + OWH_O_LOG_LEN),
        (unsigned long)ring_pa, (unsigned long)ow_le32(g_blob + OWH_O_NDENY));

    /* 1b. a blob that pets TrustZone needs this boot's bide state */
    tz = ow_tz(g_blob);
    if (tz) {
        e = ow_check_tz_header(g_blob);
        out("LOADER handoff TrustZone pet blob (header version %lu, F_TZ_PET): pets=%lu smc_limit=%lu "
            "buffer window=0x%08lx..0x%08lx deny_ranges=%lu table room=0x%lx header check: %s\n",
            (unsigned long)ow_le32(g_blob + OWH_O_VERSION), (unsigned long)ow_tz_pets(g_blob),
            (unsigned long)(ow_le32(g_blob + OWH_O_TZ_COUNT) >> 8),
            (unsigned long)ow_le32(g_blob + OWH_O_TZ_WIN_LO), (unsigned long)ow_le32(g_blob + OWH_O_TZ_WIN_LAST),
            (unsigned long)ow_le32(g_blob + OWH_O_NDENY), (unsigned long)(mem - file_len), ow_err_name(e));
        if (e != OW_OK)
            return tio_end(3, "REFUSED-TZ-HEADER");
        if (!bide_state) {
            out("LOADER handoff this blob pets TrustZone: it needs --tzwdt-state <file of `tzwdt-state export`>\n");
            return tio_end(3, "REFUSED-TZ-NO-STATE");
        }
        if (!rehearse && !check_only && min_left_s < OWX_MIN_LEFT_REAL_S) {
            out("LOADER handoff --min-left-s %lu: a real run takes at least %u (a stock pet during the "
                "hand-off would make every token one late)\n",
                (unsigned long)min_left_s, OWX_MIN_LEFT_REAL_S);
            return tio_end(3, "REFUSED-TZ-MIN-LEFT");
        }
        if ((rc = tz_load(bide_state, ow_tz_pets(g_blob), 0)) != 0 ||
            (rc = tz_counter_check("first look")) != 0)
            return rc;
        if (nseg != 0)
            out("LOADER handoff NOTE this blob pets TrustZone itself and has segments: no Q20Z block is "
                "written for the kernel (the payload's pets would make its counter stale)\n");
    } else if (bide_state && nseg == 0) {
        out("LOADER handoff --tzwdt-state given, but the blob has no F_TZ_PET and no segments: nothing "
            "would use it\n");
        return tio_end(3, "REFUSED-TZ-STATE-WITHOUT-TZ-BLOB");
    } else if (bide_state) {
        /* 1c. a kernel bundle gets this boot's bide state as the Q20Z block. The checks
         * are those of the token table; the block is written right before ENTER. */
        zb = 1;
        out("LOADER handoff kernel bundle with --tzwdt-state: the kernel gets the Q20Z block at park page "
            "+0x%x (0x%x bytes)\n", OWQ_OFFSET, OWQ_BYTES);
        if (!rehearse && !check_only && min_left_s < OWX_MIN_LEFT_REAL_S) {
            out("LOADER handoff --min-left-s %lu: a real run takes at least %u (a stock pet during the "
                "hand-off would make the block's counter one short)\n",
                (unsigned long)min_left_s, OWX_MIN_LEFT_REAL_S);
            return tio_end(3, "REFUSED-TZ-MIN-LEFT");
        }
        if ((rc = tz_load(bide_state, 0, 1)) != 0 || (rc = tz_counter_check("first look")) != 0)
            return rc;
    } else if (nseg != 0) {
        out("LOADER handoff NOTE no --tzwdt-state: no Q20Z block (park page +0x%x stays 0). The kernel "
            "cannot pet TrustZone; its reset comes about 590 s after the last stock pet\n", OWQ_OFFSET);
    }

    /* 2. the trace channels belong to this boot's object */
    if ((rc = pmem_lookup(pmem_base, &pmem_len, 0)) != 0)
        return rc;
    e = ow_check_channels(g_blob, pmem_base, pmem_len);
    out("LOADER handoff channel check: %s\n", ow_err_name(e));
    if (e != OW_OK)
        return tio_end(3, "REFUSED-BLOB-CHANNELS");
    if (ring_pa != 0 && (rc = ring_check(ring_pa, ow_le32(g_blob + OWH_O_RING_MAGIC))) != 0)
        return rc;
    e = ow_check_segments(g_blob, pmem_base, pmem_len);
    out("LOADER handoff segments=%lu entry=0x%08lx r0=0x%lx r1=%lu r2=0x%08lx segment table check: %s\n",
        (unsigned long)nseg, (unsigned long)entry, (unsigned long)ow_le32(g_blob + OWH_O_ENTRY_R0),
        (unsigned long)ow_le32(g_blob + OWH_O_ENTRY_R1), (unsigned long)ow_le32(g_blob + OWH_O_ENTRY_R2),
        ow_err_name(e));
    if (e != OW_OK)
        return tio_end(3, "REFUSED-BLOB-SEGMENTS");
    /* 2b. where CPU1 parks: this boot's "bb2droid_park" object, outside everything else */
    if ((rc = pmem_lookup(park_base, &park_len, 1)) != 0)
        return rc;
    e = ow_check_park(g_blob, park_base, park_len, pmem_base, pmem_len);
    out("LOADER handoff park page pa=0x%08lx (stub %lu bytes, words from +0x%x, release word pa=0x%08lx) "
        "mode=%s against the bb2droid_trace object, the deny ranges, the ring and the %lu destinations: %s\n",
        (unsigned long)park_base, (unsigned long)stub_len, (unsigned)OWK_MAGIC,
        (unsigned long)(park_base + OWK_RELEASE), mode_name, (unsigned long)nseg, ow_err_name(e));
    if (e != OW_OK)
        return tio_end(3, "REFUSED-PARK-PLACEMENT");

    /* 3. tables and placement */
    if ((rc = prepare(0)) != 0 || (rc = tables_open(&t)) != 0)
        return prep_end(rc);
    if (t.reg.ttbcr != 1u) {
        out("LOADER handoff TTBCR is not 1: the table layout assumes N=1, refusing\n");
        return tio_end(3, "REFUSED-TTBCR");
    }
    if (tramp_len == 0 || tramp_len > OW_TRAMP3_OFFSET || tramp3_len == 0 ||
        tramp3_len > OW_PARAM_OFFSET - OW_TRAMP3_OFFSET || tramp3_ret >= tramp3_len || (tramp3_ret & 3u) ||
        stub_len == 0 || stub_len > OWK_CODE_MAX || (stub_len & 3u))
        return tio_end(2, "TRAMPOLINE-SIZE");
    for (i = 0; i < nseg; i++) { /* each source starts on a page of its own behind the blob */
        src_off[i] = TBL_USE_LEN + mem + seg_bytes;
        seg_bytes += (ow_pad4(ow_seg(g_blob, i, OWH_SEG_LEN)) + (TIO_PAGE - 1)) & ~(TIO_PAGE - 1);
        avoid[i].pa = ow_seg(g_blob, i, OWH_SEG_DST);
        avoid[i].len = ow_seg(g_blob, i, OWH_SEG_LEN);
    }
    need = TBL_USE_LEN + mem + seg_bytes;
    if ((rc = place_table(&t, &placed, need, OWH_BLOB_FLOOR, avoid, nseg)) != 0)
        return rc;
    b = placed.b;
    offset = placed.offset;
    full = (uint32_t *)(void *)(b.va + offset);
    tramp_va = b.va + offset + TBL_TABLE_LEN;
    tramp_pa = b.pa + offset + TBL_TABLE_LEN;
    blob_va = b.va + offset + TBL_USE_LEN;
    blob_pa = b.pa + offset + TBL_USE_LEN;
    e = ow_check_place(g_blob, blob_pa);
    out("LOADER handoff blob pa=0x%08lx..0x%08lx va=0x%08lx placement check: %s\n",
        (unsigned long)blob_pa, (unsigned long)(blob_pa + (mem - 1)), (unsigned long)(uintptr_t)blob_va,
        ow_err_name(e));
    if (e != OW_OK)
        return tio_end(3, "REFUSED-BLOB-PLACEMENT");
    if (tz) { /* 2.8 (3): where the payload will write its SCM command */
        e = ow_check_tzbuf(g_blob, g_tzx.tzbuf_pa, b.pa + offset, need, pmem_base, pmem_len, park_base);
        out("LOADER handoff tz buffer page pa=0x%08lx against the window 0x%08lx..0x%08lx, our own memory "
            "0x%08lx..0x%08lx, the bb2droid_trace object, the ring and the park page: %s\n",
            (unsigned long)g_tzx.tzbuf_pa, (unsigned long)ow_le32(g_blob + OWH_O_TZ_WIN_LO),
            (unsigned long)ow_le32(g_blob + OWH_O_TZ_WIN_LAST), (unsigned long)(b.pa + offset),
            (unsigned long)(b.pa + offset + (need - 1)), ow_err_name(e));
        if (e != OW_OK)
            return tio_end(3, "REFUSED-TZ-BUFFER");
        if ((rc = tz_buffer_peek()) != 0)
            return rc;
    }
    if (zb) { /* where the kernel will write its SCM command: the loader only reads the page */
        e = ow_check_zbuf(g_blob, g_tzx.tzbuf_pa, b.pa + offset, need, pmem_base, pmem_len, park_base);
        out("LOADER handoff tz buffer page pa=0x%08lx against the three QNX sysram ranges, our own memory "
            "0x%08lx..0x%08lx, the bb2droid_trace object, the ring, the park page and the %lu destinations: %s\n",
            (unsigned long)g_tzx.tzbuf_pa, (unsigned long)(b.pa + offset),
            (unsigned long)(b.pa + offset + (need - 1)), (unsigned long)nseg, ow_err_name(e));
        if (e != OW_OK)
            return tio_end(3, "REFUSED-TZ-BUFFER");
        if ((rc = tz_buffer_peek()) != 0)
            return rc;
    }
    if ((rc = pick_attributes(&t, (uint32_t)(uintptr_t)tramp_va, &region, &shared)) != 0)
        return tio_end(rc, "REFUSED-ATTRIBUTES");
    section = tbl_section(tramp_pa, region, shared);
    place = tbl_build(full, t.proc, t.kern, tramp_pa, section);
    out("LOADER handoff table pa=0x%08lx trampoline pa=0x%08lx slot=0x%03lx entry there=0x%08lx "
        "placement=%s\n",
        (unsigned long)(b.pa + offset), (unsigned long)tramp_pa, (unsigned long)(tramp_pa >> 20),
        (unsigned long)tbl_slot_entry(t.proc, t.kern, tramp_pa), place_name(place));
    if (place == TBL_PLACE_CONFLICT)
        return tio_end(3, "REFUSED-TABLE-UNSTABLE");

    /* 4. trampolines, blob, runtime words */
    for (i = 0; i < tramp_len; i++)
        ((volatile unsigned char *)tramp_va)[i] = tramp[i];
    for (i = 0; i < tramp3_len; i++) /* CPU1's trampoline: same page, same identity section */
        ((volatile unsigned char *)tramp_va)[OW_TRAMP3_OFFSET + i] = tramp3[i];
    first_word = *(const uint32_t *)(const void *)tramp;
    first_word3 = *(const uint32_t *)(const void *)tramp3;
    park_ret = tramp_pa + OW_TRAMP3_OFFSET + tramp3_ret;
    for (i = 0; i < file_len; i++)
        blob_va[i] = g_blob[i];
    rt = (volatile uint32_t *)(void *)(b.va + offset + TBL_USE_LEN + OWH_O_RT_WORDS);
    {
        const uint32_t values[OWH_RT_WORDS] = { LOADER_VERSION_WORD, blob_pa, b.pa + offset, tramp_pa,
                                                rd_cpsr(), t.reg.sctlr, 0, rehearse ? 1u : 0u };

        for (i = 0; i < OWH_RT_WORDS; i++)
            if (rt[i] == 0) /* a word make-payload.py set stays */
                rt[i] = values[i];
        *(volatile uint32_t *)(void *)(b.va + offset + TBL_USE_LEN + OWH_O_RT_MAGIC) = OWH_RT_MAGIC;
    }
    for (i = 0; i < file_len; i++)
        if ((i < OWH_O_RT || i >= OWH_HDR_SIZE) && blob_va[i] != g_blob[i])
            diff++;
    sum_copy = ow_sum(blob_va, file_len);
    if (tz) { /* 2.8 (4): the token table, behind the file's bytes and inside the blob's memory */
        int left_ok = tz_left_check("when the table is written", min_left_s, &tz_left_ms);

        tz_table = blob_va + file_len;
        tz_since = tz_since_export();
        tz_diff = tz_table_put(tz_table, tz_left_ms, tz_since);
        out("LOADER handoff tz token table pa=0x%08lx (blob + 0x%lx, 0x%x bytes): tokens=%lu "
            "first_counter=0x%08lx buffer=0x%08lx left_ms=%lu info=0x%08lx,%lu checksum=0x%08lx read back "
            "differing_bytes=%lu\n",
            (unsigned long)(blob_pa + file_len), (unsigned long)file_len, OWT_BYTES,
            (unsigned long)g_tzx.stored, (unsigned long)(g_tzx.counter + 1u), (unsigned long)g_tzx.tzbuf_pa,
            (unsigned long)tz_left_ms, (unsigned long)g_tzx.counter, (unsigned long)tz_since,
            (unsigned long)ow_tz_table_sum(tz_table), (unsigned long)tz_diff);
        if (tz_diff != 0)
            return tio_end(2, "TZ-TABLE-WRITE-FAILED");
        if (left_ok != 0) /* after everything else was shown: with an old export only this one fails */
            return tio_end(3, "REFUSED-TZ-LEFT");
    }
    if (zb && tz_left_check("when the Q20Z block is prepared", min_left_s, &tz_left_ms) != 0)
        zb = 2; /* refused below, after the segments were shown */
    for (i = 0; i < nseg; i++) { /* segment sources: loaded by this thread, checksum of what was placed */
        uint32_t len = ow_seg(g_blob, i, OWH_SEG_LEN), want = ow_seg(g_blob, i, OWH_SEG_SUM), got;
        volatile unsigned char *src_va = b.va + offset + src_off[i];

        src_pa[i] = b.pa + offset + src_off[i];
        if (seg_load(seg_fd, src_va, ow_pad4(len)) != 0) {
            out("LOADER handoff read of segment %lu failed errno=%d(%s)\n", (unsigned long)i, errno,
                strerror(errno));
            return tio_end(2, "BLOB-READ-FAILED");
        }
        got = ow_seg_sum(src_va, len);
        *(volatile uint32_t *)(void *)(b.va + offset + TBL_USE_LEN + OWH_O_RT_SEG_SRC + 4 * i) = src_pa[i];
        out("LOADER handoff segment %lu destination=0x%08lx..0x%08lx len=0x%lx source pa=0x%08lx "
            "va=0x%08lx (runtime +0x%lx) read back checksum=0x%08lx (header 0x%08lx)%s\n",
            (unsigned long)i, (unsigned long)avoid[i].pa, (unsigned long)(avoid[i].pa + (len - 1)),
            (unsigned long)len, (unsigned long)src_pa[i], (unsigned long)(uintptr_t)src_va,
            (unsigned long)(OWH_O_RT_SEG_SRC + 4 * i), (unsigned long)got, (unsigned long)want,
            got == want ? "" : " MISMATCH");
        if (got != want)
            seg_bad++;
    }
    if (seg_fd >= 0)
        (void)close(seg_fd);
    errno = 0;
    sync_rc = msync(tramp_va, TIO_PAGE, MS_SYNC | MS_INVALIDATE_ICACHE);
    i = sync_rc ? (uint32_t)errno : 0;
    bad_words = tbl_verify_list(full, t.proc, t.kern, tramp_pa, section, diffs, TBL_DIFF_MAX);
    if (bad_words != 0)
        bad_words = table_retry("handoff", full, &t, tramp_pa, section, bad_words, diffs, &retries);
    out("LOADER handoff copied: trampoline va=0x%08lx len=%lu first_word=0x%08lx msync=%d errno=%lu; blob "
        "read back checksum=0x%08lx (header 0x%08lx) differing_bytes=%lu; table verify_bad_words=%lu "
        "table_retries=%lu\n",
        (unsigned long)(uintptr_t)tramp_va, (unsigned long)tramp_len, (unsigned long)first_word, sync_rc,
        (unsigned long)i, (unsigned long)sum_copy, (unsigned long)sum, (unsigned long)diff,
        (unsigned long)bad_words, (unsigned long)retries);
    if (sum_copy != sum || diff != 0)
        return tio_end(4, "BLOB-COPY-MISMATCH");
    if (seg_bad != 0)
        return tio_end(3, "REFUSED-SEGMENT-CHECKSUM");
    if (bad_words != 0)
        return tio_end(4, "TABLE-VERIFY-FAIL");
    if (nseg != 0) {
        uint32_t zi = ow_seg_at(g_blob, entry), ai = ow_seg_at(g_blob, ow_le32(g_blob + OWH_O_ENTRY_R2));
        uint32_t page = 0, ram_size = 0, ram_addr = 0;
        int zrc = -1, arc = -1;

        e = ow_check_sources(g_blob, b.pa + offset, need, src_pa);
        out("LOADER handoff own memory 0x%08lx..0x%08lx (table, trampoline page, blob, %lu segment sources) "
            "against the destinations and the traces: %s\n",
            (unsigned long)(b.pa + offset), (unsigned long)(b.pa + offset + (need - 1)), (unsigned long)nseg,
            ow_err_name(e));
        if (e != OW_OK)
            return tio_end(3, "REFUSED-SEGMENT-PLACEMENT");
        if (zi < nseg)
            zrc = ow_zimage_crumb(b.va + offset + src_off[zi], ow_seg(g_blob, zi, OWH_SEG_LEN), &page);
        if (ai < nseg)
            arc = ow_atags_ramcon(b.va + offset + src_off[ai], ow_seg(g_blob, ai, OWH_SEG_LEN), &ram_size,
                                  &ram_addr);
        e = zi >= nseg ? OW_E_ZIMAGE : ai >= nseg ? OW_E_ATAGS :
            ow_check_linux(b.va + offset + src_off[zi], ow_seg(g_blob, zi, OWH_SEG_LEN),
                           b.va + offset + src_off[ai], ow_seg(g_blob, ai, OWH_SEG_LEN), pmem_base, pmem_len);
        out("LOADER handoff linux zImage=segment %ld (rc %d) breadcrumb page=0x%08lx want object+0x1000="
            "0x%08lx; atags=segment %ld (rc %d) q20_ramcon=0x%lx@0x%08lx want object+0x40000=0x%08lx "
            "within object size 0x%lx: %s\n",
            zi < nseg ? (long)zi : -1L, zrc, (unsigned long)page, (unsigned long)(pmem_base + OWM_KERNEL_PAGE),
            ai < nseg ? (long)ai : -1L, arc, (unsigned long)ram_size, (unsigned long)ram_addr,
            (unsigned long)(pmem_base + OWM_RAMCON), (unsigned long)pmem_len, ow_err_name(e));
        if (e != OW_OK)
            return tio_end(3, "REFUSED-KERNEL-ADDRESSES");
        { /* q20_park= and ATAG_INITRD2 of the same list */
            uint32_t found = 0, addr = 0, index = OWH_MAX_SEG, start = 0, size = 0;

            e = ow_check_atag_park(b.va + offset + src_off[ai], ow_seg(g_blob, ai, OWH_SEG_LEN), park_base,
                                   &found, &addr);
            if (found || e != OW_OK)
                out("LOADER handoff atags q20_park=0x%08lx --park-base=0x%08lx: %s\n", (unsigned long)addr,
                    (unsigned long)park_base, ow_err_name(e));
            else
                out("LOADER handoff NOTE the ATAG command line has no q20_park= word: the kernel is not told "
                    "where the park page%s is (--park-base=0x%08lx)\n",
                    zb ? " and the Q20Z block" : "", (unsigned long)park_base);
            if (e != OW_OK)
                return tio_end(3, "REFUSED-KERNEL-ADDRESSES");
            e = ow_check_initrd(g_blob, b.va + offset + src_off[ai], ow_seg(g_blob, ai, OWH_SEG_LEN), &index,
                                &start, &size);
            if (e == OW_OK && index == OWH_MAX_SEG)
                out("LOADER handoff atags initrd: no ATAG_INITRD2 (%lu segments: the kernel uses none of "
                    "them as an initrd)\n", (unsigned long)nseg);
            else
                out("LOADER handoff atags initrd: ATAG_INITRD2 start=0x%08lx size=0x%lx segment=%ld "
                    "(a segment of its own with that destination and length): %s\n",
                    (unsigned long)start, (unsigned long)size, index < OWH_MAX_SEG ? (long)index : -1L,
                    ow_err_name(e));
            if (e != OW_OK)
                return tio_end(3, "REFUSED-KERNEL-ADDRESSES");
        }
        {
            uint32_t banks = 0;
            int hits = ow_atags_mem_hits(b.va + offset + src_off[ai], ow_seg(g_blob, ai, OWH_SEG_LEN), park_base,
                                         OWM_PARK_BYTES, &banks);

            out("LOADER handoff park page 0x%08lx..0x%08lx against the %lu memory banks of the ATAG list: "
                "%s\n",
                (unsigned long)park_base, (unsigned long)(park_base + (OWM_PARK_BYTES - 1)),
                (unsigned long)banks,
                hits == 0 && banks != 0 ? "OK (in none: the kernel does not map it)" :
                hits == 0 ? ow_err_name(OW_E_ATAGS) : ow_err_name(OW_E_PARK_LINUX));
            if (hits != 0 || banks == 0)
                return tio_end(3, "REFUSED-PARK-IN-LINUX-MEMORY");
        }
    }
    if (ow_overlap(b.pa + offset, need, park_base, OWM_PARK_BYTES)) {
        out("LOADER handoff our own memory lies on the park page\n");
        return tio_end(3, "REFUSED-PARK-PLACEMENT");
    }
    if (zb == 2)
        return tio_end(3, "REFUSED-TZ-LEFT");

    /* 5. the writable pages */
    if (words_pa != 0 && !(words = map_rw_page(words_pa, pmem_base, pmem_len, 0, 0)))
        return tio_end(2, "WORD-PAGE-MAP-FAILED");
    if (!no_pet && !(kpss = map_rw_page(OWH_KPSS_BASE, pmem_base, pmem_len, 0, 0)))
        return tio_end(2, "KPSS-MAP-FAILED");
    if (nseg != 0 && !(crumb = map_rw_page(pmem_base + OWM_KERNEL_PAGE, pmem_base, pmem_len, 1, 0)))
        return tio_end(2, "KERNEL-PAGE-MAP-FAILED");
    if (!(park = map_rw_page(park_base, pmem_base, pmem_len, 0, park_base)))
        return tio_end(2, "PARK-PAGE-MAP-FAILED");
    if (!park_read(park, &pw))
        return tio_end(2, "CHANNEL-READ-FAILED");
    if (TIO_GUARD()) {
        wdt[0] = timer_reg(OWH_KPSS_WDT_EN);
        wdt[1] = timer_reg(OWH_KPSS_WDT_STS);
        wdt[2] = timer_reg(OWH_KPSS_WDT_BARK);
        wdt[3] = timer_reg(OWH_KPSS_WDT_BITE);
        if (words) {
            out("LOADER handoff word page before: w0=0x%08lx id=0x%08lx seq=%lu last=0x%08lx loader "
                "c0=0x%08lx c3=0x%08lx c8=0x%08lx cb=0x%08lx cc=0x%08lx cd=0x%08lx d0=0x%08lx\n",
                (unsigned long)words[0], (unsigned long)words[1], (unsigned long)words[2],
                (unsigned long)words[3], (unsigned long)words[OWS_CHECKED], (unsigned long)words[OWS_LAST_C],
                (unsigned long)words[OWS_MASKED], (unsigned long)words[OWS_COMMIT],
                (unsigned long)words[OWS_C_OFF], (unsigned long)words[OWS_M_OFF],
                (unsigned long)words[OWS_RETURNED]);
        }
        for (i = 0; crumb && i < 4; i++)
            crumb_before[i] = crumb[i];
        guarded = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff watchdog or word page read");
        tio_report_fault();
    }
    if (!guarded)
        return tio_end(2, "CHANNEL-READ-FAILED");
    out("LOADER handoff AP watchdog (read-only) EN=0x%lx STS=0x%lx BARK=0x%lx BITE=0x%lx pet=%s\n",
        (unsigned long)wdt[0], (unsigned long)wdt[1], (unsigned long)wdt[2], (unsigned long)wdt[3],
        kpss ? "once, right before masking" : "no (--no-pet)");
    if (crumb)
        out("LOADER handoff kernel breadcrumb page pa=0x%08lx before: %08lx %08lx %08lx %08lx (a real run "
            "clears the page; a rehearsal leaves it)\n",
            (unsigned long)(pmem_base + OWM_KERNEL_PAGE), (unsigned long)crumb_before[0],
            (unsigned long)crumb_before[1], (unsigned long)crumb_before[2], (unsigned long)crumb_before[3]);
    out("LOADER handoff park page before: magic=0x%08lx state=0x%08lx(%s) release=0x%08lx looks=%lu "
        "taken=0x%08lx (--check leaves the page; a rehearsal and a real run rewrite all of it)\n",
        (unsigned long)pw.magic, (unsigned long)pw.state, park_state_name(pw.state), (unsigned long)pw.release,
        (unsigned long)pw.loops, (unsigned long)pw.taken);
    out("LOADER handoff would jump to 0x%08lx (blob checksum 0x%08lx id 0x%08lx mem_size 0x%lx), "
        "CPU0, SCTLR.M=0 C=0, I and A masked; the payload then copies %lu segments and enters 0x%08lx\n",
        (unsigned long)blob_pa, (unsigned long)sum, (unsigned long)run_id, (unsigned long)mem,
        (unsigned long)nseg, (unsigned long)entry);
    out("LOADER handoff CPU1 would park first: TTBR0 0x%08lx TTBCR 0 (the table CPU0 uses), trampoline 3 "
        "pa=0x%08lx, SCTLR.M=0 C=0, stub pa=0x%08lx mode=%s, release word pa=0x%08lx (0 = stay; the "
        "rehearsal releases it to pa=0x%08lx)\n",
        (unsigned long)((b.pa + offset) | (t.reg.ttbr0 & 0x7Fu)), (unsigned long)(tramp_pa + OW_TRAMP3_OFFSET),
        (unsigned long)park_base, mode_name, (unsigned long)(park_base + OWK_RELEASE), (unsigned long)park_ret);
    if (tz)
        out("LOADER handoff the payload would pet TrustZone %lu time(s): counters 0x%08lx.., buffer 0x%08lx, "
            "next stock pet in %lu ms. The counter and the time are looked at once more right before ENTER\n",
            (unsigned long)ow_tz_pets(g_blob), (unsigned long)(g_tzx.counter + 1u),
            (unsigned long)g_tzx.tzbuf_pa, (unsigned long)tz_left_ms);
    if (zb)
        out("LOADER handoff the kernel would get the Q20Z block at pa=0x%08lx (park page + 0x%x, 0x%x "
            "bytes): counter=0x%08lx (its first pet is 0x%08lx) buffer=0x%08lx period_ms=%lu pid=%lu, next "
            "stock pet in %lu ms. Written right before ENTER, after the counter and the time were looked "
            "at once more; a rehearsal clears its H again\n",
            (unsigned long)(park_base + OWQ_OFFSET), OWQ_OFFSET, OWQ_BYTES, (unsigned long)g_tzx.counter,
            (unsigned long)(g_tzx.counter + 1u), (unsigned long)g_tzx.tzbuf_pa,
            (unsigned long)ow_q20z_period_ms(&g_tzx), (unsigned long)g_tzx.pid, (unsigned long)tz_left_ms);
    if (check_only)
        return tio_end(0, "HANDOFF-CHECK-OK");

    /* 6. word page. A rehearsal clears nothing: an earlier run's trace stays readable. */
    guarded = 0;
    if (TIO_GUARD()) {
        if (words && !rehearse) {
            for (i = 0; i < OWH_WORDS_BYTES / 4; i++)
                words[i] = 0;
            words[1] = run_id;
        }
        ow_stage(words, OWS_CHECKED);
        ow_stage(words, OWS_COPIED);
        guarded = !words || (words[OWS_CHECKED] == (OWS_BASE | OWS_CHECKED) &&
                             words[OWS_COPIED] == (OWS_BASE | OWS_COPIED) &&
                             (rehearse || (words[0] == 0 && words[1] == run_id)));
        if (crumb && !rehearse) { /* the Linux kernel's own breadcrumbs start from an empty page */
            for (i = 0; i < TIO_PAGE / 4; i++)
                crumb[i] = 0;
            for (i = 0; i < TIO_PAGE / 4; i++)
                if (crumb[i] != 0)
                    guarded = 0;
        }
        TIO_UNGUARD();
    } else {
        out("LOADER handoff word page write");
        tio_report_fault();
    }
    if (!guarded) {
        out("LOADER handoff the word page or the kernel breadcrumb page did not take the writes\n");
        return tio_end(2, "WORD-PAGE-WRITE-FAILED");
    }

    /* 7. arguments, T1, last words */
    if ((rc = calibrate(0)) != 0)
        return prep_end(rc);
    param = (volatile uint32_t *)(void *)(tramp_va + OW_PARAM_OFFSET);
    param[OWP_WORDS_VA / 4] = (uint32_t)(uintptr_t)words;
    param[OWP_WORDS_PA / 4] = words ? words_pa : 0;
    param[OWP_BLOB / 4] = blob_pa;
    param[OWP_GO / 4] = rehearse ? 0 : OWP_GO_MAGIC;
    param[OWP_PARK_PA / 4] = park_base;
    /* The park page: the stub and its words, all of it through the uncached mapping. */
    guarded = 0;
    if (TIO_GUARD()) {
        uint32_t cap = rehearse && park_mode == OWK_MODE_POLL ? PARK_POLL_CAP : 0;

        for (i = 0; i < TIO_PAGE / 4; i++)
            park[i] = 0;
        for (i = 0; i < stub_len / 4; i++)
            park[i] = ((const uint32_t *)(const void *)stub)[i];
        park[OWK_MAGIC / 4] = OWK_MAGIC_VALUE;
        park[OWK_VERSION / 4] = LOADER_VERSION_WORD;
        park[OWK_MODE / 4] = park_mode;
        park[OWK_DELAY / 4] = cap_for(1);
        park[OWK_CAP / 4] = cap;
        park[OWK_CAP_ADDR / 4] = cap ? park_ret : 0;
        park[OWK_WORDS_PA / 4] = words ? words_pa : 0;
        park[OWK_RUN_ID / 4] = run_id;
        park[OWK_REHEARSAL / 4] = rehearse ? 1u : 0u;
        for (i = 0; i < stub_len / 4; i++)
            if (park[i] != ((const uint32_t *)(const void *)stub)[i])
                park_bad++;
        for (i = stub_len / 4; i < TIO_PAGE / 4; i++)
            if (i < OWK_MAGIC / 4 || i >= OWK_SIZE / 4) {
                if (park[i] != 0)
                    park_bad++;
            }
        if (park[OWK_MAGIC / 4] != OWK_MAGIC_VALUE || park[OWK_RELEASE / 4] != 0 || park[OWK_STATE / 4] != 0 ||
            park[OWK_MODE / 4] != park_mode || park[OWK_CAP_ADDR / 4] != (cap ? park_ret : 0))
            park_bad++;
        guarded = 1;
        TIO_UNGUARD();
    } else {
        out("LOADER handoff park page write");
        tio_report_fault();
    }
    out("LOADER handoff park page written: stub %lu bytes first_word=0x%08lx mode=%s delay=%lu cap=%lu "
        "release=0 read back wrong_words=%lu\n",
        (unsigned long)stub_len, (unsigned long)*(const uint32_t *)(const void *)stub, mode_name,
        (unsigned long)cap_for(1), (unsigned long)(rehearse && park_mode == OWK_MODE_POLL ? PARK_POLL_CAP : 0),
        (unsigned long)park_bad);
    if (!guarded || park_bad != 0)
        return tio_end(2, "PARK-PAGE-WRITE-FAILED");
    memset(a, 0, sizeof(*a));
    a->expect_cpu = 0;
    a->flags = rehearse ? 0 : F_OW_JUMP;
    a->timer_va = g_timer_va;
    a->timer_period = g_timer_period;
    a->poll_iters = cap_for(POLL_MS);
    a->hold_iters = cap_for(100); /* only sizes T1's park cap in a rehearsal */
    a->exp_ttbr0 = t.reg.ttbr0;
    a->exp_ttbcr = t.reg.ttbcr;
    a->new_ttbr0 = (b.pa + offset) | (t.reg.ttbr0 & 0x7Fu);
    a->probe = PROBE_MAGIC;
    a->tramp_va = (uint32_t)(uintptr_t)tramp_va;
    a->tramp_len = tramp_len;
    a->clean_va = (uint32_t)(uintptr_t)full; /* the table and the whole trampoline page */
    a->clean_len = TBL_USE_LEN;
    a->tramp_entry = tramp_pa;
    a->ow_param = tramp_pa + OW_PARAM_OFFSET;
    a->words_va = (uint32_t)(uintptr_t)words;
    a->tramp3_entry = tramp_pa + OW_TRAMP3_OFFSET;
    a->park_va = (uint32_t)(uintptr_t)park;
    a->park_ret = park_ret;
    a->park_iters = cap_for(PARK_MS);
    a->back_iters = cap_for(BACK_MS);
    gpu_quiet(); /* before T1 starts: its wait for GO is bounded */
    g_t1_fn = crit_handoff_t1_real;
    if ((rc = t1_start()) != 0)
        return tio_end(rc, rc == 3 ? "CPU1-UNAVAILABLE" : "PREPARE-FAILED");
    sched_raise(&t0_sched); /* here and not later: the last look below stays the line before ENTER */
    sched_report("t0", &t0_sched);
    if (tz || zb) {
        /* 2.8 (3) once more, as late as a system call may come: T1 is READY (still in QNX, about to
         * be parked, not yet in the stub), the next line is ENTER. One line of output: T1 waits
         * T1_GO_MS for GO. A token-table blob gets its table's time words again; a kernel bundle
         * gets its Q20Z block now, behind the stub's words of the park page. */
        uint32_t live = 0;
        uint64_t now;
        int look = tz_counter_read(&live), left_rc = -1;

        if (look == 0 && live == g_tzx.counter) {
            now = now_ns();
            left_rc = now == 0 ? -1 : ow_tz_left(g_tzx.expiry_ns, g_tzx.period_ns, now, &tz_left_ms);
            if (left_rc == 0 && tz_left_ms < min_left_s * 1000u)
                left_rc = -1;
        }
        tz_since = tz_since_export();
        tz_diff = left_rc != 0 ? 0 : tz ? tz_table_put(tz_table, tz_left_ms, tz_since) :
                                          zb_put(park, tz_left_ms, rehearse);
        if (tz)
            out("LOADER handoff tz last look: /proc/%lu/as counter %s0x%08lx (export 0x%08lx) next stock pet "
                "in %lu ms (needs %lu s) %lu s since the export table checksum=0x%08lx differing_bytes=%lu: %s\n",
                (unsigned long)g_tzx.pid, look == 0 ? "" : look == -1 ? "CANNOT-OPEN " : "CANNOT-READ ",
                (unsigned long)live, (unsigned long)g_tzx.counter, (unsigned long)tz_left_ms,
                (unsigned long)min_left_s, (unsigned long)tz_since, (unsigned long)ow_tz_table_sum(tz_table),
                (unsigned long)tz_diff,
                look != 0 || live != g_tzx.counter ?
                    "REFUSED, the counter is not the export's (a stock pet came in between: export again)" :
                left_rc != 0 ? "REFUSED, too close to the next stock pet: wait for it (tzwdt-state watch), export "
                               "again and start within the first minute" :
                tz_diff != 0 ? "the table did not take the write" : "OK");
        else
            out("LOADER handoff tz last look: /proc/%lu/as counter %s0x%08lx (export 0x%08lx) next stock pet "
                "in %lu ms (needs %lu s) %lu s since the export q20z block pa=0x%08lx %s differing_bytes=%lu: "
                "%s\n",
                (unsigned long)g_tzx.pid, look == 0 ? "" : look == -1 ? "CANNOT-OPEN " : "CANNOT-READ ",
                (unsigned long)live, (unsigned long)g_tzx.counter, (unsigned long)tz_left_ms,
                (unsigned long)min_left_s, (unsigned long)tz_since, (unsigned long)(park_base + OWQ_OFFSET),
                left_rc != 0 ? "not written" : rehearse ? "written, read back, H cleared again (rehearsal)" :
                                                          "written, read back",
                (unsigned long)tz_diff,
                look != 0 || live != g_tzx.counter ?
                    "REFUSED, the counter is not the export's (a stock pet came in between: export again)" :
                left_rc != 0 ? "REFUSED, too close to the next stock pet: wait for it (tzwdt-state watch), export "
                               "again and start within the first minute" :
                tz_diff != 0 ? "the park page did not take the block" : "OK");
        if (look != 0 || live != g_tzx.counter || left_rc != 0 || tz_diff != 0) {
            a->t0_cmd = CMD_ABORT; /* T1 leaves its wait and ends; nothing was masked */
            sched_restore(&t0_sched);
            ow_stage(words, OWS_REFUSED);
            if (zb && tz_diff != 0)
                zb_wipe(park);
            return look != 0 || live != g_tzx.counter ? tio_end(3, "REFUSED-TZ-COUNTER") :
                   left_rc != 0 ? tio_end(3, "REFUSED-TZ-LEFT") :
                   tio_end(2, tz ? "TZ-TABLE-WRITE-FAILED" : "Q20Z-BLOCK-WRITE-FAILED");
        }
    }
    ow_stage(words, OWS_T1_READY);
    out("LOADER ENTER handoff %s ttbr0 0x%08lx -> 0x%08lx ttbcr 1 -> 0 trampoline entry=0x%08lx "
        "param=0x%08lx blob=0x%08lx; cpu1: trampoline 3=0x%08lx park=0x%08lx mode=%s return=0x%08lx\n",
        rehearse ? "rehearsal (comes back: no BACK line below = it did not)" : "REAL RUN",
        (unsigned long)a->exp_ttbr0, (unsigned long)a->new_ttbr0, (unsigned long)a->tramp_entry,
        (unsigned long)a->ow_param, (unsigned long)blob_pa, (unsigned long)a->tramp3_entry,
        (unsigned long)park_base, mode_name, (unsigned long)park_ret);
    stamp(&before);
    if (!rehearse && tz) {
        out("LOADER handoff LAST LINE blob_pa=0x%08lx checksum=0x%08lx id=0x%08lx segments=%lu "
            "entry=0x%08lx ttbr0=0x%08lx ttbcr=0 cpu1_park=0x%08lx cpu1_release_word=0x%08lx park_mode=%s "
            "tzbuf_pa=0x%08lx tz_first=0x%08lx tz_tokens=%lu tz_left_ms=%lu: nothing comes back after this "
            "line.\n", /* out() holds 399 bytes: the hint of the other LAST LINE does not fit here */
            (unsigned long)blob_pa, (unsigned long)sum, (unsigned long)run_id, (unsigned long)nseg,
            (unsigned long)entry, (unsigned long)a->new_ttbr0, (unsigned long)park_base,
            (unsigned long)(park_base + OWK_RELEASE), mode_name, (unsigned long)g_tzx.tzbuf_pa,
            (unsigned long)(g_tzx.counter + 1u), (unsigned long)g_tzx.stored, (unsigned long)tz_left_ms);
    } else if (!rehearse && zb) {
        out("LOADER handoff LAST LINE blob_pa=0x%08lx checksum=0x%08lx id=0x%08lx segments=%lu "
            "entry=0x%08lx ttbr0=0x%08lx ttbcr=0 cpu1_park=0x%08lx cpu1_release_word=0x%08lx park_mode=%s "
            "q20z=0x%08lx tz_counter=0x%08lx tzbuf_pa=0x%08lx tz_left_ms=%lu: nothing comes back after this "
            "line.\n",
            (unsigned long)blob_pa, (unsigned long)sum, (unsigned long)run_id, (unsigned long)nseg,
            (unsigned long)entry, (unsigned long)a->new_ttbr0, (unsigned long)park_base,
            (unsigned long)(park_base + OWK_RELEASE), mode_name, (unsigned long)(park_base + OWQ_OFFSET),
            (unsigned long)g_tzx.counter, (unsigned long)g_tzx.tzbuf_pa, (unsigned long)tz_left_ms);
    } else if (!rehearse) {
        out("LOADER handoff LAST LINE blob_pa=0x%08lx checksum=0x%08lx id=0x%08lx segments=%lu "
            "entry=0x%08lx ttbr0=0x%08lx ttbcr=0 cpu1_park=0x%08lx cpu1_release_word=0x%08lx park_mode=%s: "
            "nothing comes back after this line. Read the trace after the reset (pmem-object, make-payload.py "
            "decode).\n",
            (unsigned long)blob_pa, (unsigned long)sum, (unsigned long)run_id, (unsigned long)nseg,
            (unsigned long)entry, (unsigned long)a->new_ttbr0, (unsigned long)park_base,
            (unsigned long)(park_base + OWK_RELEASE), mode_name);
    }
    if (!rehearse) {
        (void)fsync(1);
        if (tio_log >= 0) {
            (void)fsync(tio_log);
            (void)close(tio_log);
            tio_log = -1;
        }
    }

    /* 8. No system call from here to the end of the masked section. */
    bad_words = tbl_settle(full, t.proc, t.kern, tramp_pa, section, TBL_SETTLE_TRIES, &tries, &place, diffs,
                            TBL_DIFF_MAX, &listed);
    if (place == TBL_PLACE_CONFLICT || bad_words != 0) {
        a->t0_cmd = CMD_ABORT;
        ow_stage(words, OWS_REFUSED);
        sched_restore(&t0_sched);
        ow_reopen_log();
        if (zb && !rehearse)
            zb_wipe(park);
        out("LOADER handoff the tables changed during the copy (%lu words, %lu tries): not entering\n",
            (unsigned long)bad_words, (unsigned long)tries);
        if (place != TBL_PLACE_CONFLICT)
            table_diffs("handoff", "copy right before the section", diffs, listed);
        return tio_end(3, "REFUSED-TABLE-UNSTABLE");
    }
    if (rt[6] == 0)
        rt[6] = timer_reg(DGT_COUNT); /* a read of the mapped timer block, not a system call */
    if (kpss)
        wdt_pet(kpss);
    ow_stage(words, OWS_LAST_C);
    rc = crit_handoff_real(a);

    /* Only a rehearsal, or a run that backed out before CMD_COMMIT, gets here. */
    stamp(&after);
    if (rc == CRIT_E_NOPARK)
        t1_status_take();
    sched_restore(&t0_sched);
    ow_stage(words, rc == CRIT_OK && rehearse ? OWS_RETURNED : OWS_REFUSED);
    ow_reopen_log();
    if (zb && !rehearse) { /* a real run that backed out: the block's H does not stay in the park page */
        zb_wipe(park);
        out("LOADER handoff the real run backed out: H of the Q20Z block cleared, differing_bytes=%lu\n",
            (unsigned long)zb_same(park, tz_left_ms, 1));
    }
    out("LOADER BACK handoff %s rc=%d(%s) (table copy right before the section: tries=%lu)\n",
        rehearse ? "rehearsal" : "REAL RUN: it backed out before the point of no return", rc, rc_name(rc),
        (unsigned long)tries);
    if (listed != 0)
        table_diffs("handoff", "a copy right before the section that failed before one matched", diffs, listed);
    if (t0_sched.set_error == 0)
        out("LOADER sched t0 back to policy=%s priority=%d (error=%d)\n", policy_name(t0_sched.policy),
            (int)t0_sched.param.sched_priority, t0_sched.restore_error);
    if (rc != CRIT_OK && !(a->crumb & CR_RALLIED))
        out("LOADER handoff NOTE T0 left before the table switch (crumb=0x%lx): the words of the switch, of the "
            "trampoline, of the stub and of the wait for T1_BACK were never written. They read 0 in the lines "
            "below and say nothing about CPU1\n", (unsigned long)a->crumb);
    bad = report_mask(a, rc);
    report_time(a, &before, &after, 0);
    if (a->crumb & CR_CHECKED) {
        /* T0's poll for PARKED: its length by the turns it ran (the calibration is from a loop with
         * interrupts enabled) and by the timer, whose wraps the poll counts. */
        uint32_t used = a->poll_iters - a->poll_left;

        out("LOADER handoff rally t1_seen=%s poll turns used=%lu of %lu (%lu us by the calibration) timer "
            "ticks=%lu (%lu us%s)\n",
            t1_name(a->t1_seen), (unsigned long)used, (unsigned long)a->poll_iters, (unsigned long)iters_us(used),
            (unsigned long)a->poll_ticks, (unsigned long)(a->timer_va ? ticks_us(a->poll_ticks) : 0),
            !a->timer_va ? ", no timer" : a->poll_ticks == 0x7FFFFFFFu ? ", THE COUNT JUMPED: not a time" :
            ", wraps counted: for a poll that ran to its cap this is the time T0 was masked");
    }
    if (rc == CRIT_E_NOPARK)
        t1_status_report();
    report_tables(a, 1);
    out("LOADER handoff ident_read=0x%08lx sctlr before=0x%08lx written_last=0x%08lx read_while_off=0x%08lx "
        "after=0x%08lx t1_seen=%s poll_left=%lu\n",
        (unsigned long)a->probe_ident, (unsigned long)a->sctlr_before, (unsigned long)a->sctlr_offval,
        (unsigned long)a->sctlr_read_off, (unsigned long)a->sctlr_after, t1_name(a->t1_seen),
        (unsigned long)a->poll_left);
    (void)park_read(park, &pw);
    if (!(a->crumb & CR_IDENT_READ)) /* T0 never wrote CMD_PARK: it did not look for the stub's marker */
        out("LOADER handoff cpu1 stub: T0 did not send CPU1 there (it backed out before CMD_PARK); park page now "
            "state=0x%08lx(%s) looks=%lu release=0x%08lx taken=0x%08lx\n",
            (unsigned long)pw.state, park_state_name(pw.state), (unsigned long)pw.loops,
            (unsigned long)pw.release, (unsigned long)pw.taken);
    else if (rc != CRIT_OK && rc != CRIT_E_NOBACK) /* no wait for T1_BACK on this way out */
        out("LOADER handoff cpu1 stub: t0 saw state=0x%08lx(%s) wait_left=%lu of %lu; park page now "
            "state=0x%08lx(%s) looks=%lu release=0x%08lx taken=0x%08lx sctlr_in_stub=0x%08lx mpidr=0x%08lx; "
            "t0 did not wait for T1_BACK\n",
            (unsigned long)a->park_seen, park_state_name(a->park_seen), (unsigned long)a->park_left,
            (unsigned long)a->park_iters, (unsigned long)pw.state, park_state_name(pw.state),
            (unsigned long)pw.loops, (unsigned long)pw.release, (unsigned long)pw.taken, (unsigned long)pw.sctlr,
            (unsigned long)pw.mpidr);
    else
        out("LOADER handoff cpu1 stub: t0 saw state=0x%08lx(%s) wait_left=%lu of %lu; park page now "
            "state=0x%08lx(%s) looks=%lu release=0x%08lx taken=0x%08lx sctlr_in_stub=0x%08lx mpidr=0x%08lx; "
            "t0 saw t1=%s after the release, wait_left=%lu of %lu\n",
            (unsigned long)a->park_seen, park_state_name(a->park_seen), (unsigned long)a->park_left,
            (unsigned long)a->park_iters, (unsigned long)pw.state, park_state_name(pw.state),
            (unsigned long)pw.loops, (unsigned long)pw.release, (unsigned long)pw.taken, (unsigned long)pw.sctlr,
            (unsigned long)pw.mpidr, t1_name(a->t1_back_seen), (unsigned long)a->back_left,
            (unsigned long)a->back_iters);
    bad += t1_finish(rc);
    if (rc == CRIT_E_NOPARK) /* after the join: T1 has stored where its wait ended */
        out("LOADER handoff t1 heartbeat (turns left of its wait for GO, of %lu): %lu when T0 had masked, %lu "
            "when T0's poll ended, %lu when T1 saw a command: %s\n",
            (unsigned long)a->t1_go_iters, (unsigned long)a->beat_masked, (unsigned long)a->beat_polled,
            (unsigned long)a->t1_go_left,
            a->beat_masked == a->beat_polled ?
                "T1 did NOT RUN one turn while T0 polled (it had lost CPU1 and nothing gave it back)" :
                "T1 was running while T0 polled");
    /* Decided after the join, not from a glance at t1_state: a CPU1 that is only late is not lost. */
    t1_now = a->t1_state;
    cpu1_lost = (rc == CRIT_E_NOBACK || rc == CRIT_E_NOSTUB) &&
                (t1_now == T1_READY || t1_now == T1_PARKED || t1_now == T1_IDLE || t1_now == T1_BACK);
    if (cpu1_lost) {
        out("LOADER handoff CPU1 DID NOT COME BACK from the park path (rc=%s): t1 is not joined. That core "
            "is masked outside QNX and this boot is not usable for another run: hold the power key for 15 "
            "seconds, then read the park page (pmem-object read pa:%08lx:1000 200 40).\n",
            rc_name(rc), (unsigned long)park_base);
    } else if (rc == CRIT_E_NOBACK) {
        (void)park_read(park, &pw);
        out("LOADER handoff CPU1 came back LATE: after T0 stopped waiting (%lu iterations) and before the "
            "join gave up. It is back in QNX. park page now state=0x%08lx(%s) looks=%lu taken=0x%08lx. "
            "T0's cap is too short for this device.\n",
            (unsigned long)a->back_iters, (unsigned long)pw.state, park_state_name(pw.state),
            (unsigned long)pw.loops, (unsigned long)pw.taken);
    }
    out("LOADER handoff cpu1 path: ttbr0 seen=0x%08lx after=0x%08lx ttbcr seen=0x%lx after=0x%lx sctlr "
        "before=0x%08lx after=0x%08lx ident_read=0x%08lx crumb=0x%02lx\n",
        (unsigned long)a->t1_ttbr0_seen, (unsigned long)a->t1_ttbr0_after, (unsigned long)a->t1_ttbcr_seen,
        (unsigned long)a->t1_ttbcr_after, (unsigned long)a->t1_sctlr_before, (unsigned long)a->t1_sctlr_after,
        (unsigned long)a->t1_probe_ident, (unsigned long)a->t1_crumb);
    alive();
    if (cpu1_lost)
        return tio_end(4, "HANDOFF-CPU1-LOST");
    if (rc == CRIT_E_NOSTUB)
        return tio_end(3, "HANDOFF-ABORTED-CPU1-NOT-IN-STUB");
    if (rc == CRIT_E_NOBACK)
        return tio_end(4, "HANDOFF-CPU1-LATE");
    if (rc != CRIT_OK)
        return tio_end(3, rc == CRIT_E_NOPARK ? "HANDOFF-ABORTED-CPU1-NOT-PARKED" :
                          rc == CRIT_E_WRONGCPU ? "REFUSED-WRONG-CORE" : "REFUSED-TTBR-CHANGED");
    if (!rehearse) {
        out("LOADER FAIL the real run returned without an error: the trampoline did not jump\n");
        return tio_end(4, "HANDOFF-RETURNED");
    }
    if (a->probe_got != PROBE_MAGIC || a->ttbr0_after != a->exp_ttbr0 ||
        a->ttbcr_after != a->exp_ttbcr || a->sctlr_after != t.reg.sctlr ||
        a->ttbr0_inside != a->new_ttbr0 || a->ttbcr_inside != 0) {
        out("LOADER FAIL probe, TTBR0/TTBCR switch or restore, or SCTLR after the section is wrong\n");
        bad++;
    }
    if (a->probe_ident != first_word || (a->crumb & (CR_TRAMP_OUT | CR_BACK | CR_C_OFF | CR_M_BACK)) !=
                                        (CR_TRAMP_OUT | CR_BACK | CR_C_OFF | CR_M_BACK) ||
        (a->crumb & CR_COMMIT)) {
        out("LOADER FAIL identity read or trampoline breadcrumbs are wrong\n");
        bad++;
    }
    if (a->sctlr_before != t.reg.sctlr || (a->sctlr_read_off & 5u) != 0 ||
        (a->sctlr_read_off | 5u) != (t.reg.sctlr | 5u)) {
        out("LOADER FAIL SCTLR.C and SCTLR.M did not both read 0 inside (or other bits changed)\n");
        bad++;
    }
    /* CPU1: it was in the stub with both off, left it through the release word, and is as before. */
    if ((a->crumb & (CR_T1_STUB | CR_T1_BACK)) != (CR_T1_STUB | CR_T1_BACK) || a->park_seen != OWK_PARKED ||
        a->t1_back_seen != T1_BACK) {
        out("LOADER FAIL T0 did not see CPU1 in the stub and back\n");
        bad++;
    }
    if (pw.state != OWK_RELEASED || pw.taken != park_ret || pw.release != park_ret ||
        pw.magic != OWK_MAGIC_VALUE || pw.loops == 0) {
        out("LOADER FAIL the park page does not say RELEASED to the return address (a LEFT-BY-CAP means "
            "the stub gave up waiting for T0)\n");
        bad++;
    }
    if ((pw.sctlr & 5u) != 0 || (pw.sctlr | 5u) != (a->t1_sctlr_before | 5u) || (pw.mpidr & 0xFFu) != 1u) {
        out("LOADER FAIL the stub did not run on CPU1 with SCTLR.M and SCTLR.C both 0\n");
        bad++;
    }
    if (a->t1_ttbr0_seen != a->exp_ttbr0 || a->t1_ttbr0_after != a->exp_ttbr0 ||
        a->t1_ttbcr_seen != a->exp_ttbcr || a->t1_ttbcr_after != a->exp_ttbcr ||
        a->t1_sctlr_after != a->t1_sctlr_before || !(a->t1_sctlr_before & 1u) ||
        a->t1_probe_ident != first_word3 ||
        a->t1_crumb != (T1CR_TABLE | T1CR_TRAMP_IN | T1CR_M_BACK | T1CR_BACK | T1CR_RESTORED)) {
        out("LOADER FAIL CPU1's TTBR0/TTBCR/SCTLR were not switched and restored as expected\n");
        bad++;
    }
    out("LOADER handoff cpu1 stub looks=%lu in mode=%s (wfe: a small number means the core slept and "
        "`sev` woke it; poll: about one per millisecond in the stub)\n",
        (unsigned long)pw.loops, mode_name);
    sum_copy = ow_sum(blob_va, file_len);
    bad_words = tbl_verify(full, t.proc, t.kern, tramp_pa, section);
    for (i = 0, seg_bad = 0; i < nseg; i++)
        if (ow_seg_sum(b.va + offset + src_off[i], ow_seg(g_blob, i, OWH_SEG_LEN)) !=
            ow_seg(g_blob, i, OWH_SEG_SUM))
            seg_bad++;
    if (words && TIO_GUARD()) {
        static const unsigned char want[] = { OWS_CHECKED, OWS_COPIED, OWS_T1_READY, OWS_LAST_C, OWS_MASKED,
                                              OWS_PARKED, OWS_TABLE, OWS_T1_STUB, OWS_T1_SEEN, OWS_C_OFF,
                                              OWS_RETURNED };

        for (i = 0; i < sizeof(want); i++)
            if (words[want[i]] != (OWS_BASE | want[i]))
                stage_bad++;
        TIO_UNGUARD();
    }
    out("LOADER handoff after the cache off/on round trip: blob checksum=0x%08lx (%s) table "
        "verify_bad_words=%lu loader stage words wrong=%lu%s\n",
        (unsigned long)sum_copy, sum_copy == sum ? "same" : "CHANGED", (unsigned long)bad_words,
        (unsigned long)stage_bad, words ? "" : " (no word page)");
    if (nseg != 0)
        out("LOADER handoff after the round trip: segment sources with a changed checksum=%lu of %lu; no "
            "destination was written (the payload copies, and it was not entered)\n",
            (unsigned long)seg_bad, (unsigned long)nseg);
    if (sum_copy != sum || stage_bad != 0 || seg_bad != 0) {
        out("LOADER FAIL memory or the trace page is not what it was before the round trip\n");
        bad++;
    }
    if (tz) {
        tz_diff = tz_table_same(tz_table, tz_left_ms, tz_since);
        out("LOADER handoff after the round trip: tz token table differing_bytes=%lu checksum=0x%08lx; no "
            "TrustZone call was made (the payload makes them, and it was not entered)\n",
            (unsigned long)tz_diff, (unsigned long)ow_tz_table_sum(tz_table));
        if (tz_diff != 0) {
            out("LOADER FAIL the token table changed during the round trip\n");
            bad++;
        }
    }
    if (zb) {
        tz_diff = zb_same(park, tz_left_ms, 1);
        out("LOADER handoff after the round trip: q20z block differing_bytes=%lu (H is cleared: a rehearsal "
            "leaves no block a kernel would take); no TrustZone call was made\n", (unsigned long)tz_diff);
        if (tz_diff != 0) {
            out("LOADER FAIL the Q20Z block changed during the round trip\n");
            bad++;
        }
    }
    if (!bad)
        ow_stage(words, OWS_T1_BACK);
    out("LOADER handoff rehearsal done: a real run would have jumped to 0x%08lx with CPU1 left in the stub at "
        "0x%08lx\n",
        (unsigned long)blob_pa, (unsigned long)park_base);
    return tio_end(bad ? 4 : 0, bad ? "HANDOFF-DRY-FAIL" : "HANDOFF-DRY-OK");
}

/* ------------------------------------------------------------------ info */

struct info_slot {
    unsigned cpu;
    volatile int state; /* 0 running, 1 done, <0 pin_and_priv() result */
    volatile int error;
    volatile int cancel;   /* set by the main thread when it stops waiting */
    volatile int measured; /* 1 = clocks holds a measurement, -1 = a register read faulted */
    struct cp15 reg;
    struct clockm clocks;
};

#define INFO_CLOCK_MS 200u

static void *info_thread(void *arg)
{
    struct info_slot *slot = arg;
    int result = pin_and_priv(slot->cpu);

    if (result != 0) {
        slot->error = errno;
        slot->state = result;
        return NULL;
    }
    read_cp15(&slot->reg);
    slot->state = 2;
    /* The same counters seen from this core: how ClockCycles(), clock_gettime() and the two
     * timers move over 200 ms. The main thread only sleeps meanwhile, so the fault guard is
     * free. */
    if (g_timer_map.p != NULL && !slot->cancel) {
        if (TIO_GUARD()) {
            uint32_t enable = timer_reg(DGT_ENABLE);

            slot->clocks.dgt.period = (enable & TIMER_CLR_ON_MATCH) ? timer_reg(DGT_MATCH) : 0;
            enable = timer_reg(GPT_ENABLE);
            slot->clocks.gpt.period = (enable & TIMER_CLR_ON_MATCH) ? timer_reg(GPT_MATCH) : 0;
            measure_clocks(INFO_CLOCK_MS, &slot->clocks);
            TIO_UNGUARD();
            slot->measured = 1;
        } else {
            slot->measured = -1;
        }
    }
    slot->state = 1;
    return NULL;
}

/* What the kernel publishes about its clocks (system page, read-only). cycles_per_sec with the
 * low 32 bits clear and ARM_CPU_FLAG_CC_INCR_BIT_32 mean ClockCycles() returns a 32-bit hardware
 * count shifted left by 32. The clock_cycles callout is the code the kernel runs for
 * ClockCycles(); its words show which counter that is. */
static void info_clocks(unsigned cpus)
{
    const struct qtime_entry *q = SYSPAGE_ENTRY(qtime);
    const struct cpuinfo_entry *ci = SYSPAGE_ENTRY(cpuinfo);
    const struct arm_cpu_entry *ac = SYSPAGE_CPU_ENTRY(arm, cpu);
    const struct system_private_entry *sp = SYSPAGE_ENTRY(system_private);
    uint32_t callout = (uint32_t)(uintptr_t)ac->clock_cycles;
    uint32_t kernel = (uint32_t)(uintptr_t)sp->kern_syspageptr, total = _syspage_ptr->total_size;
    uint32_t offset = callout - kernel, i;
    int inside = callout != 0 && callout >= kernel && offset < total && !(offset & 3u);
    unsigned cpu;

    out("LOADER info qtime cycles_per_sec=0x%08lx%08lx timer_rate=%lu timer_scale=%ld "
        "timer_load=%lu nsec_inc=%lu intr=%ld flags=0x%lx\n",
        HI32(q->cycles_per_sec), LO32(q->cycles_per_sec), (unsigned long)q->timer_rate,
        (long)q->timer_scale, (unsigned long)q->timer_load, (unsigned long)q->nsec_inc,
        (long)q->intr, (unsigned long)q->flags);
    for (cpu = 0; cpu < cpus && cpu < 2; cpu++)
        out("LOADER info cpuinfo cpu%u speed=%lu flags=0x%lx clockcycles_incr_bit=%u\n", cpu,
            (unsigned long)ci[cpu].speed, (unsigned long)ci[cpu].flags,
            (ci[cpu].flags & 0x200u) ? 32u : 0u); /* ARM_CPU_FLAG_CC_INCR_BIT_32 */
    out("LOADER info syspage user=0x%08lx kernel=0x%08lx total_size=%lu clock_cycles callout=0x%08lx "
        "(%s)\n",
        (unsigned long)(uintptr_t)_syspage_ptr, (unsigned long)kernel, (unsigned long)total,
        (unsigned long)callout,
        callout == 0 ? "none: the kernel emulates ClockCycles() from the tick timer" :
        inside ? "inside the system page, words below" : "outside the system page, not read");
    if (!inside)
        return;
    if (TIO_GUARD()) {
        for (i = 0; i < 32 && offset + 4 * i + 16 <= total; i += 4) {
            const volatile uint32_t *w =
                (const volatile uint32_t *)(const volatile void *)((const char *)_syspage_ptr +
                                                                   offset + 4 * i);

            out("LOADER info callout +0x%02lx: %08lx %08lx %08lx %08lx\n", (unsigned long)(4 * i),
                (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3]);
        }
        TIO_UNGUARD();
    } else {
        tio_report_fault();
    }
}

static void print_cp15(unsigned cpu, const struct cp15 *r)
{
    out("LOADER info cpu%u cpsr=0x%08lx midr=0x%08lx mpidr=0x%08lx ctr=0x%08lx\n", cpu,
        (unsigned long)r->cpsr, (unsigned long)r->midr, (unsigned long)r->mpidr,
        (unsigned long)r->ctr);
    out("LOADER info cpu%u sctlr=0x%08lx actlr=0x%08lx ttbcr=0x%08lx ttbr0=0x%08lx ttbr1=0x%08lx "
        "dacr=0x%08lx\n",
        cpu, (unsigned long)r->sctlr, (unsigned long)r->actlr, (unsigned long)r->ttbcr,
        (unsigned long)r->ttbr0, (unsigned long)r->ttbr1, (unsigned long)r->dacr);
    out("LOADER info cpu%u prrr=0x%08lx nmrr=0x%08lx vbar=0x%08lx contextidr=0x%08lx clidr=0x%08lx "
        "csselr=0x%lx ccsidr(current selection)=0x%08lx\n",
        cpu, (unsigned long)r->prrr, (unsigned long)r->nmrr, (unsigned long)r->vbar,
        (unsigned long)r->contextidr, (unsigned long)r->clidr, (unsigned long)r->csselr,
        (unsigned long)r->ccsidr);
    out("LOADER info cpu%u sctlr bits: M=%lu C=%lu I=%lu V(high vectors)=%lu TRE=%lu AFE=%lu\n", cpu,
        (unsigned long)(r->sctlr & 1), (unsigned long)(r->sctlr >> 2 & 1),
        (unsigned long)(r->sctlr >> 12 & 1), (unsigned long)(r->sctlr >> 13 & 1),
        (unsigned long)(r->sctlr >> 28 & 1), (unsigned long)(r->sctlr >> 29 & 1));
}

/* Read-only. Each core is read from its own thread so that a core that is offline shows up as a
 * timeout instead of hanging the tool. */
static int cmd_info(void)
{
    static struct info_slot slots[2];
    struct tables t;
    struct buf b;
    struct tio_map uncached;
    pthread_t thread;
    unsigned cpu, cpus, region, shared;
    uint32_t waited, i, mismatches = 0;
    int have = -1, have_timer, rc, sync_rc;

    g_cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    cpus = _syspage_ptr->num_cpu;
    out("LOADER info version=%s num_cpu=%u cycles_per_sec=0x%08lx%08lx crit=%lu bytes dry=%lu bytes "
        "trampoline=%lu bytes\n",
        LOADER_VERSION, cpus, HI32(g_cps), LO32(g_cps), (unsigned long)(__crit_end - __crit_begin),
        (unsigned long)(__dry_end - __dry_begin),
        (unsigned long)(crit_tramp_end_real - crit_tramp_real));
    info_clocks(cpus);
    errno = 0;
    rc = mlockall(MCL_CURRENT | MCL_FUTURE);
    out("LOADER info mlockall(MCL_CURRENT|MCL_FUTURE)=%d errno=%d\n", rc, rc ? errno : 0);
    have_timer = timer_map() == 0;
    for (cpu = 0; cpu < cpus && cpu < 2; cpu++) {
        slots[cpu].cpu = cpu;
        slots[cpu].state = 0;
        if (pthread_create(&thread, NULL, info_thread, &slots[cpu]) != 0) {
            out("LOADER info cpu%u pthread_create failed\n", cpu);
            continue;
        }
        for (waited = 0; waited < READY_WAIT_MS && slots[cpu].state == 0; waited += 5)
            sleep_ms(5);
        for (i = 0; i < 20 * INFO_CLOCK_MS && slots[cpu].state == 2; i += 5)
            sleep_ms(5); /* the 200 ms clock comparison */
        if (slots[cpu].state == 2) {
            slots[cpu].cancel = 1;
            out("LOADER info cpu%u clock comparison did not finish (thread left behind)\n", cpu);
            print_cp15(cpu, &slots[cpu].reg);
        } else if (slots[cpu].state == 1) {
            const char *tag = cpu ? "info cpu1 clock" : "info cpu0 clock";

            (void)pthread_join(thread, NULL);
            print_cp15(cpu, &slots[cpu].reg);
            if (slots[cpu].measured == 1)
                print_clockm(tag, &slots[cpu].clocks);
            else
                out("LOADER %s not measured (%s)\n", tag,
                    slots[cpu].measured ? "a timer register read faulted" : "no timer map");
            if (have < 0)
                have = (int)cpu;
        } else if (slots[cpu].state == 0) {
            slots[cpu].cancel = 1;
            out("LOADER info cpu%u no answer in %lu ms: the core is offline or busy (thread left "
                "behind)\n",
                cpu, (unsigned long)waited);
        } else {
            (void)pthread_join(thread, NULL);
            out("LOADER info cpu%u pin failed: %s errno=%d\n", cpu, pin_error(slots[cpu].state),
                (int)slots[cpu].error);
        }
    }
    if (have < 0)
        return tio_end(2, "INFO-NO-CORE");
    if (cpus > 1 && slots[0].state == 1 && slots[1].state == 1)
        out("LOADER info ttbr1 cpu0=0x%08lx cpu1=0x%08lx (%s)\n",
            (unsigned long)slots[0].reg.ttbr1, (unsigned long)slots[1].reg.ttbr1,
            slots[0].reg.ttbr1 == slots[1].reg.ttbr1 ? "same kernel table" : "per-core kernel tables");

    /* The main thread reads its own view for the table work (the process table is shared). */
    rc = pin_and_priv((unsigned)have);
    if (rc != 0) {
        out("LOADER info main thread pin failed: %s\n", pin_error(rc));
        return tio_end(2, "INFO-PIN-FAILED");
    }
    if (!have_timer || timer_pick() != 0)
        out("LOADER info timer block could not be read\n");
    if ((rc = tables_open(&t)) != 0)
        return tio_end(rc, "INFO-TABLES-UNREADABLE");
    summarize("process-L1", t.proc, 0, t.proc_len / 4);
    summarize("kernel-L1-low", t.kern, 0, TBL_HALF);
    summarize("kernel-L1-high", t.kern, TBL_HALF, TBL_L1_ENTRIES);
    out("LOADER info entry for high vectors 0xffff0000: kernel[0xfff]=0x%08lx; for this code "
        "va=0x%08lx: process[0x%03lx]=0x%08lx\n",
        (unsigned long)t.kern[0xFFF], (unsigned long)(uintptr_t)__crit_begin,
        (unsigned long)((uintptr_t)__crit_begin >> 20),
        (unsigned long)t.proc[((uintptr_t)__crit_begin >> 20) & (t.proc_len / 4 - 1)]);
    if (tio_map_ro(t.kern_pa, 0x4000, &uncached) == 0) {
        if (TIO_GUARD()) {
            for (i = 0; i < TBL_L1_ENTRIES; i++)
                if (((const volatile uint32_t *)(const volatile void *)uncached.p)[i] != t.kern[i])
                    mismatches++;
            TIO_UNGUARD();
            out("LOADER info kernel L1 cached view vs uncached view: %lu differing words\n",
                (unsigned long)mismatches);
        } else {
            tio_report_fault();
        }
        tio_unmap(&uncached);
    }
    if (alloc_contig(&b, BUF_LEN, 1) == 0) {
        uint32_t offset = tbl_align_offset(b.pa, 0x4000u), tramp_pa = b.pa + offset + 0x4000u;

        errno = 0;
        sync_rc = msync(b.va, TIO_PAGE, MS_SYNC | MS_INVALIDATE_ICACHE);
        out("LOADER info msync(MS_SYNC|MS_INVALIDATE_ICACHE)=%d errno=%d\n", sync_rc,
            sync_rc ? errno : 0);
        if (pick_attributes(&t, (uint32_t)(uintptr_t)b.va, &region, &shared) == 0)
            out("LOADER info a table built now would use trampoline pa=0x%08lx slot=0x%03lx "
                "kernel entry there=0x%08lx (%s) section=0x%08lx\n",
                (unsigned long)tramp_pa, (unsigned long)(tramp_pa >> 20),
                (unsigned long)t.kern[tramp_pa >> 20], kind_name(tbl_kind(t.kern[tramp_pa >> 20])),
                (unsigned long)tbl_section(tramp_pa, region, shared));
        if (tbl_kind(t.kern[tramp_pa >> 20]) == TBL_TABLE) {
            /* What the kernel maps at the virtual address equal to our physical address: tells
             * whether its table range there is an identity window over RAM. Read only. */
            uint32_t pte = 0;

            if (l2_entry(t.kern[tramp_pa >> 20], tramp_pa, &pte) == 0)
                out("LOADER info kernel level-2 entry for va=0x%08lx is 0x%08lx (%s); `mmucycle` looks "
                    "for a free slot with larger buffers\n",
                    (unsigned long)tramp_pa, (unsigned long)pte,
                    (pte & 3u) == 0 ? "fault" :
                    (pte & 2u) && (pte & 0xFFFFF000u) == (tramp_pa & 0xFFFFF000u) ?
                    "small page of the same physical page: an identity map here" :
                    "maps something else");
        }
    }
    return tio_end(0, "INFO-OK");
}

/* ------------------------------------------------------------------ main */

int main(int argc, char **argv)
{
    const char *words[4] = { NULL, NULL, NULL, NULL }, *blob = NULL;
    uint32_t number[2] = { 0, 0 }, stage = 1, pmem_base = 0, park_base = 0, park_mode = OWK_MODE_WFE;
    int index, count = 0, is_long = 0, clean_only = 0, solo = 0, have_stage = 0, have_ballast = 0;
    int check_only = 0, no_pet = 0, have_pmem = 0, have_park = 0, have_mode = 0, have_left = 0;
    const char *bide_state = NULL;
    uint32_t min_left_s = OWX_MIN_LEFT_S;

    for (index = 1; index + 1 < argc && strcmp(argv[index], "-l") != 0; index++)
        ;
    if (index + 1 < argc)
        g_log_path = argv[index + 1];
    index = tio_begin("LOADER", argc, argv);
    out("LOADER version=%s start_us=%lu\n", LOADER_VERSION, (unsigned long)tio_now_us());
    for (; index < argc; index++) {
        const char *arg = argv[index];

        if (strcmp(arg, "--dry") == 0)
            g_dry = 1;
        else if (strcmp(arg, "--notimer") == 0)
            g_notimer = 1;
        else if (strcmp(arg, "--nolock") == 0)
            g_nolock = 1;
        else if (strcmp(arg, "--long") == 0)
            is_long = 1;
        else if (strcmp(arg, "--clean-only") == 0)
            clean_only = 1;
        else if (strcmp(arg, "--solo") == 0)
            solo = 1;
        else if (strcmp(arg, "--stage") == 0 && index + 1 < argc) {
            if (tio_parse_u32(argv[++index], 10, &stage) != 0)
                return usage();
            have_stage = 1;
        } else if (strcmp(arg, "--ballast") == 0 && index + 1 < argc) {
            if (tio_parse_u32(argv[++index], 10, &g_ballast_mb) != 0 || g_ballast_mb > BALLAST_LIMIT_MB)
                return usage();
            have_ballast = 1;
        } else if (strcmp(arg, "--blob") == 0 && index + 1 < argc) {
            blob = argv[++index];
        } else if (strcmp(arg, "--pmem-base") == 0 && index + 1 < argc) {
            if (tio_parse_u32(argv[++index], 16, &pmem_base) != 0)
                return usage();
            have_pmem = 1;
        } else if (strcmp(arg, "--park-base") == 0 && index + 1 < argc) {
            if (tio_parse_u32(argv[++index], 16, &park_base) != 0)
                return usage();
            have_park = 1;
        } else if (strcmp(arg, "--park") == 0 && index + 1 < argc) {
            index++;
            if (strcmp(argv[index], "poll") == 0)
                park_mode = OWK_MODE_POLL;
            else if (strcmp(argv[index], "wfe") != 0)
                return usage();
            have_mode = 1;
        } else if (strcmp(arg, "--tzwdt-state") == 0 && index + 1 < argc) {
            bide_state = argv[++index];
        } else if (strcmp(arg, "--min-left-s") == 0 && index + 1 < argc) {
            if (tio_parse_u32(argv[++index], 10, &min_left_s) != 0 || min_left_s > 480)
                return usage();
            have_left = 1;
        } else if (strcmp(arg, "--prio") == 0 && index + 1 < argc) {
            if (tio_parse_u32(argv[++index], 10, &g_prio) != 0 || g_prio < PRIO_MIN || g_prio > PRIO_MAX)
                return usage();
        } else if (strcmp(arg, "--check") == 0)
            check_only = 1;
        else if (strcmp(arg, "--no-pet") == 0)
            no_pet = 1;
        else if (arg[0] == '-' || count == 3)
            return usage();
        else
            words[count++] = arg;
    }
    if (count == 0)
        return usage();
    if (count > 1 && tio_parse_u32(words[1], 10, &number[0]) != 0)
        return usage();
    if (count > 2 && tio_parse_u32(words[2], 10, &number[1]) != 0)
        return usage();
    if ((is_long && strcmp(words[0], "irqoff") != 0) ||
        (clean_only && strcmp(words[0], "flush") != 0) ||
        ((solo || have_stage) && strcmp(words[0], "mmucycle") != 0) ||
        (have_ballast && strcmp(words[0], "mmucycle") != 0 && strcmp(words[0], "handoff") != 0) ||
        ((blob || have_pmem || have_park || have_mode || check_only || no_pet || bide_state || have_left ||
          g_prio) && strcmp(words[0], "handoff") != 0) ||
        (have_left && !bide_state))
        return usage();
    if (strcmp(words[0], "handoff") == 0) {
        int rehearse = g_dry;

        if (count != 1 || !blob || !have_pmem || !have_park || (rehearse && check_only) || g_notimer)
            return usage();
        g_dry = 0; /* for handoff --dry is a rehearsal with the real code, not the nop copy */
        return cmd_handoff(blob, pmem_base, park_base, park_mode, rehearse, check_only, no_pet, bide_state,
                          min_left_s);
    }

    if (strcmp(words[0], "info") == 0 && count == 1)
        return cmd_info();
    if (strcmp(words[0], "irqoff") == 0 && count == 3 && number[0] < 2) {
        if (number[1] < 1 || number[1] > (is_long ? LONG_MAX_MS : IRQOFF_MAX_MS)) {
            out("LOADER irqoff ms must be 1..%u (1..%u with --long)\n", IRQOFF_MAX_MS, LONG_MAX_MS);
            return tio_end(1, "USAGE");
        }
        return cmd_irqoff(number[0], number[1]);
    }
    if (strcmp(words[0], "rally") == 0 && count == 2) {
        if (number[0] < 1 || number[0] > RALLY_MAX_MS) {
            out("LOADER rally ms must be 1..%u\n", RALLY_MAX_MS);
            return tio_end(1, "USAGE");
        }
        return cmd_rally(number[0]);
    }
    if (strcmp(words[0], "cache") == 0 && count == 2 && number[0] < 2)
        return cmd_cache(number[0]);
    if (strcmp(words[0], "flush") == 0 && count == 2 && number[0] < 2)
        return cmd_flush(number[0], clean_only);
    if (strcmp(words[0], "ttbr") == 0 && count == 2 && number[0] < 2)
        return cmd_ttbr(number[0]);
    if (strcmp(words[0], "mmucycle") == 0 && count == 1 && stage >= 1 && stage <= 5)
        return cmd_mmucycle(stage, solo);
    return usage();
}
