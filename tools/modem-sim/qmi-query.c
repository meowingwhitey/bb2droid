// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// qmi-query: asks the modem a short, fixed list of status questions over one of the QMUX control
// channels BB10 left open, from the root shell of the test kernel, after the handoff.
//
// The test kernel registers no SMD driver, so the program reaches the channel itself: it maps the
// shared memory (SMEM, 0x80000000, 2 MiB) through /dev/mem, finds the channel in the SMD channel
// table, and speaks the SMD packet protocol on it (arch/arm/mach-msm/smd.c of Linux 3.4: the two
// half-channel headers, the FIFO item split in two halves, a 20-byte packet header). It signals
// the modem the way smd.c does on the MSM8960: bit 3 of the APCS IPC register (0x02011008). On
// the channel it speaks QMUX and QMI.
//
// Commands (one item per output line, "QMIQ ...", last line "QMIQ RESULT rc=<n> <word>"):
//   channels                         read only: SMEM header and the state of the ten QMUX
//                                    control channels and of IPCRTR. Maps SMEM read-only and
//                                    never maps the IPC register
//   query [-c <channel>] [-t <ms>] [<item>...]
//                                    sends the questions of the items, in order (default: all):
//                                      version  CTL get version info (services and versions)
//                                      opmode   DMS get operating mode
//                                      caps     DMS get device capabilities
//                                      serving  NAS get serving system
//                                      signal   NAS get signal strength
//                                      syssel   NAS get system selection preference
//                                      sysinfo  NAS get system information
//                                      siginfo  NAS get signal information
//                                      card     UIM get card status
//                                    -c one of DATA5_CNTL..DATA9_CNTL, DATA12_CNTL..DATA16_CNTL
//                                    (default DATA5_CNTL); -t the wait for each answer, 200..10000
//                                    ms (default 3000)
//   mode [-c <channel> | -d <dev>] lte|auto
//                                    NAS set system selection preference, the mode preference
//                                    only (lte: LTE; auto: GSM, UMTS and LTE) and only until the
//                                    next power cycle (change duration 0x00), then reads it back
//   radio [-c <channel> | -d <dev>] lpm|online
//                                    DMS set operating mode: low power (airplane mode) or online
//                                    only, then reads it back
//   watch [-c <channel> | -d <dev>] [-n <rounds>] [-i <ms>]
//                                    NAS get system information every -i ms (100..5000, default
//                                    200), -n times (1..600, default 150); prints a technology's
//                                    line (service, domain, reject cause, network code) when it
//                                    changes
//
// What query writes, and nothing else:
//   - in the channel's FIFO item (SMEM 338+cid), its own packets in the half the application
//     processor writes; in the channel item (SMEM 14+cid), the head index and fHEAD of the
//     application processor's half and, after reading, the tail index of the modem's half and
//     fTAIL of the application processor's half;
//   - the value 1<<3 to the APCS IPC register 0x02011008, which raises the modem's SMD interrupt.
// The messages a query can send are those of the allow-list below and nothing else: CTL get
// version info, get client ID and release client ID, and the questions of the items. A client ID is
// asked for each service used and given back at the end. No message that changes the modem's
// state, its settings, the SIM or the network is in the list, and qmi_send() refuses any other.
// (The data, mode and radio commands add their own messages, each only while it runs; data -I
// adds WDS create, modify and delete profile for one non-persistent profile of its own.)
//
// Output carries no identifier: nothing the modem sends is printed as text. Every printed
// value is a word from this file or a number of at most six digits; a longer number prints as
// '#'. Packets that are not the answer (for example indications to the clients BB10 had) are
// counted, not printed. The operator name, the cell, the SIM's application identifier and the
// numbers of the card are never decoded.
//
// With -DQMI_QUERY_HOST the same file builds for a computer: SMEM and the IPC register are then
// regular files named by --smem and --ipc (only in that build). hosttest/ uses that build with a
// simulated modem.

#ifdef QMI_QUERY_HOST
// clock_gettime, CLOCK_MONOTONIC, nanosleep and O_CLOEXEC are POSIX.1-2008. Under -std=c11
// glibc declares them only when asked; macOS declares them at this level too.
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE // macOS hides O_NOFOLLOW from strict POSIX builds
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#endif

typedef __UINT8_TYPE__ u8;
typedef __UINT16_TYPE__ u16;
typedef __UINT32_TYPE__ u32;
typedef __INT8_TYPE__ i8;
typedef __INT16_TYPE__ i16;
typedef __INT32_TYPE__ i32;
typedef __UINT64_TYPE__ u64;
typedef __SIZE_TYPE__ usize;

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// ---------------------------------------------------------------------------------------------
// Addresses and layout (Linux 3.4: include/mach/msm_iomap-8960.h, smd_private.h, msm_smsm.h,
// smd.c, devices-8960.c)

#define SMEM_PHYS 0x80000000u
#define SMEM_SIZE 0x00200000u
#define IPC_PHYS 0x02011000u          // MSM8960_APCS_GCC_PHYS
#define IPC_PAGE 0x1000u
#define IPC_OFFSET 0x8u               // smd_int.out_offset of the modem edge
#define IPC_MODEM_SMD (1u << 3)       // smd_int.out_bit_pos of the modem edge

#define SMEM_VERSION_OFFSET 0x40u     // proc_comm[4] first, then version[32]
#define SMEM_HEAP_OFFSET 0xC0u        // initialized, free_offset, heap_remaining, reserved
#define SMEM_TOC_OFFSET 0xD0u         // heap_toc[]: allocated, offset, size, reserved
#define SMEM_VERSION 0x000Bu          // upper half of the apps (8) or modem (9) version word
#define ITEM_CHANNEL_ALLOC_TBL 13u
#define ITEM_SMD_BASE 14u
#define ITEM_SMD_FIFO_BASE 338u
#define ITEM_LAST 425u
#define CHANNELS 64u
#define ALLOC_ENTRY 32u               // name[20], cid, type, ref_count
#define HALF 20u                      // struct smd_half_channel
#define HALF_STATE 0u
#define HALF_FHEAD 8u
#define HALF_FTAIL 9u
#define HALF_FBLOCKREADINTR 11u
#define HALF_TAIL 12u
#define HALF_HEAD 16u
#define SS_OPENED 2u
#define EDGE_APPS_MODEM 0u
#define PKT_HEADER 20u                // SMD_HEADER_SIZE: length, then four zero words

// ---------------------------------------------------------------------------------------------
// QMI message identifiers (public QMI definitions as in libqmi's data files)

#define SVC_CTL 0x00
#define SVC_WDS 0x01
#define SVC_DMS 0x02
#define SVC_NAS 0x03
#define SVC_UIM 0x0B
#define SVC_WDA 0x1A

#define CTL_GET_VERSION_INFO 0x0021
#define CTL_GET_CLIENT_ID 0x0022
#define CTL_RELEASE_CLIENT_ID 0x0023
#define DMS_GET_CAPABILITIES 0x0020
#define DMS_GET_OPERATING_MODE 0x002D
#define NAS_GET_SIGNAL_STRENGTH 0x0020
#define NAS_GET_SERVING_SYSTEM 0x0024
#define NAS_GET_SYS_SEL_PREF 0x0034
#define NAS_GET_SYS_INFO 0x004D
#define NAS_GET_SIG_INFO 0x004F
#define UIM_GET_CARD_STATUS 0x002F
#define WDS_GET_PKT_SRVC_STATUS 0x0022
#define WDS_GET_PROFILE_LIST 0x002A
#define WDS_GET_PROFILE_SETTINGS 0x002B
#define WDS_GET_RUNTIME_SETTINGS 0x002D
#define WDS_GET_CURRENT_BEARER 0x0044
#define WDS_GET_DEFAULT_PROFILE 0x0049
#define WDA_GET_DATA_FORMAT 0x0021

// The allow-list: the only (service, message) pairs qmi_send() writes to the channel.
static const struct allowed {
    u8 svc;
    u16 msg;
} ALLOW[] = {
    { SVC_CTL, CTL_GET_VERSION_INFO },   { SVC_CTL, CTL_GET_CLIENT_ID },
    { SVC_CTL, CTL_RELEASE_CLIENT_ID },  { SVC_DMS, DMS_GET_OPERATING_MODE },
    { SVC_DMS, DMS_GET_CAPABILITIES },   { SVC_NAS, NAS_GET_SERVING_SYSTEM },
    { SVC_NAS, NAS_GET_SIGNAL_STRENGTH }, { SVC_NAS, NAS_GET_SYS_SEL_PREF },
    { SVC_NAS, NAS_GET_SYS_INFO },       { SVC_NAS, NAS_GET_SIG_INFO },
    { SVC_UIM, UIM_GET_CARD_STATUS },
    { SVC_WDS, WDS_GET_PKT_SRVC_STATUS }, { SVC_WDS, WDS_GET_CURRENT_BEARER },
    { SVC_WDS, WDS_GET_RUNTIME_SETTINGS }, { SVC_WDS, WDS_GET_PROFILE_LIST },
    { SVC_WDS, WDS_GET_PROFILE_SETTINGS }, { SVC_WDS, WDS_GET_DEFAULT_PROFILE },
    { SVC_WDA, WDA_GET_DATA_FORMAT },
};

// The ten control channels BB10's QMUX server opens (libqmux_server_v1: rmnet0-9).
static const char *const QMUX_CHANNELS[] = {
    "DATA5_CNTL", "DATA6_CNTL", "DATA7_CNTL", "DATA8_CNTL", "DATA9_CNTL",
    "DATA12_CNTL", "DATA13_CNTL", "DATA14_CNTL", "DATA15_CNTL", "DATA16_CNTL",
};

#define WAIT_MS_DEFAULT 3000u
#define WAIT_MS_MIN 200u
#define WAIT_MS_MAX 10000u
#define POLL_MS 2u
#define MAX_PACKET 4096u        // longer packets are skipped, not stored
#define MAX_STALE 512u          // packets waiting before the first question, at most
#define RUN_MS_MAX 60000u       // the whole query run

enum {
    RC_OK = 0,
    RC_USAGE = 2,
    RC_OPEN = 3,        // /dev/mem or the files could not be opened or mapped
    RC_LAYOUT = 4,      // SMEM not recognised, channel missing or not as expected
    RC_STATE = 5,       // channel not open on both sides
    RC_DESYNC = 6,      // the modem's FIFO holds something that is not a packet
    RC_NO_ANSWER = 7,   // the modem did not answer in time
    RC_REFUSED = 8,     // message not on the allow-list (never sent)
    RC_NO_ROOM = 9,     // the FIFO toward the modem is full
    RC_QMI = 10,        // the answer was a QMI failure or could not be decoded
};

// ---------------------------------------------------------------------------------------------
// System interface

#ifdef QMI_QUERY_HOST
#define MEM_PATH "/dev/null" // never used in the host build: --smem and --ipc name the files
static long sys_open(const char *path, int writable)
{
    int fd = open(path, (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}
static long sys_close(long fd) { return close((int)fd) < 0 ? -errno : 0; }
static long sys_write(long fd, const void *buf, u32 n)
{
    long r = (long)write((int)fd, buf, n);
    return r < 0 ? -errno : r;
}
// Host files are mapped from offset 0; the physical address only selects the file.
static volatile u8 *sys_map(long fd, u32 phys, u32 size, int writable)
{
    (void)phys;
    void *p = mmap(0, size, PROT_READ | (writable ? PROT_WRITE : 0), MAP_SHARED, (int)fd, 0);
    return p == MAP_FAILED ? 0 : (volatile u8 *)p;
}
static void sys_unmap(volatile u8 *p, u32 size) { munmap((void *)p, size); }
// Host test only: "unix:<path>" stands for the kernel's device, as a datagram socket (one message
// per send and per receive) connected to the simulated device at <path>.
static long sys_open_dev(const char *path)
{
    if (strncmp(path, "unix:", 5) == 0) {
        struct sockaddr_un me, dev;
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        if (fd < 0)
            return -errno;
        memset(&me, 0, sizeof(me));
        memset(&dev, 0, sizeof(dev));
        me.sun_family = dev.sun_family = AF_UNIX;
        snprintf(me.sun_path, sizeof(me.sun_path), "%s.client", path + 5);
        snprintf(dev.sun_path, sizeof(dev.sun_path), "%s", path + 5);
        unlink(me.sun_path);
        if (bind(fd, (struct sockaddr *)&me, sizeof(me)) < 0 ||
            connect(fd, (struct sockaddr *)&dev, sizeof(dev)) < 0) {
            int e = errno;
            close(fd);
            return -e;
        }
        return fd;
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}
static long sys_read(long fd, void *buf, u32 n)
{
    long r = (long)read((int)fd, buf, n);
    return r < 0 ? -errno : r;
}
static long sys_poll_in(long fd, u32 ms)
{
    struct pollfd p = { (int)fd, POLLIN, 0 };
    int r = poll(&p, 1, (int)ms);
    if (r > 0 && (p.revents & (POLLERR | POLLHUP)))
        return -EPIPE;
    return r < 0 ? -errno : (r > 0 && (p.revents & POLLIN));
}
// The settings file's temporary copy: any old one removed, then created new (never through a link),
// readable by the owner and the folder's group only.
static long sys_create_excl(const char *path)
{
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0640);
    return fd < 0 ? -errno : fd;
}
static int sys_present(const char *path) { return access(path, F_OK) == 0; }
static long sys_rename(const char *a, const char *b) { return rename(a, b) < 0 ? -errno : 0; }
static int sys_exists(const char *path) { return access(path, F_OK) == 0; }
static void sleep_ms(u32 ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    nanosleep(&ts, 0);
}
static u32 now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u32)ts.tv_sec * 1000u + (u32)ts.tv_nsec / 1000000u;
}
static void barrier(void) { __sync_synchronize(); }
#else // ARM Linux, EABI

#define MEM_PATH "/dev/mem"
#define NR_WRITE 4
#define NR_OPEN 5
#define NR_CLOSE 6
#define NR_MUNMAP 91
#define NR_NANOSLEEP 162
#define NR_MMAP2 192
#define NR_EXIT_GROUP 248
#define NR_CLOCK_GETTIME 263
#define O_RDONLY_SYNC_CLOEXEC 0x81000 // O_RDONLY | O_SYNC | O_CLOEXEC
#define O_RDWR_SYNC_CLOEXEC 0x81002   // O_RDWR | O_SYNC | O_CLOEXEC
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1

struct k_timespec {
    long tv_sec;
    long tv_nsec;
};

static long sc(long n, long a, long b, long c)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory", "cc");
    return r0;
}

static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5)
                     : "memory", "cc");
    return r0;
}

static long sys_open(const char *path, int writable)
{
    return sc(NR_OPEN, (long)path, writable ? O_RDWR_SYNC_CLOEXEC : O_RDONLY_SYNC_CLOEXEC, 0);
}
static long sys_close(long fd) { return sc(NR_CLOSE, fd, 0, 0); }
static long sys_write(long fd, const void *buf, u32 n) { return sc(NR_WRITE, fd, (long)buf, (long)n); }
#define NR_READ 3
#define NR_RENAME 38
#define NR_IOCTL 54
#define NR_POLL 168
#define NR_SOCKET 281
#define O_RDWR_CLOEXEC 0x80002          // O_RDWR | O_CLOEXEC
#define NR_UNLINK 10
#define NR_ACCESS 33
#define O_CREATE_EXCL 0x880C1           // O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW (ARM 0x8000) | O_CLOEXEC
#define O_RDONLY_CLOEXEC 0x80000
struct k_pollfd {
    int fd;
    short events;
    short revents;
};
static long sys_open_dev(const char *path) { return sc(NR_OPEN, (long)path, O_RDWR_CLOEXEC, 0); }
static long sys_read(long fd, void *buf, u32 n) { return sc(NR_READ, fd, (long)buf, (long)n); }
static long sys_poll_in(long fd, u32 ms)
{
    struct k_pollfd p = { (int)fd, 1, 0 }; // POLLIN
    long r = sc(NR_POLL, (long)&p, 1, (long)ms);
    if (r > 0 && (p.revents & (8 | 16))) // POLLERR | POLLHUP: the kernel stopped the channel
        return -32;
    return r < 0 ? r : (r > 0 && (p.revents & 1));
}
static long sys_create_excl(const char *path)
{
    sc(NR_UNLINK, (long)path, 0, 0);
    return sc(NR_OPEN, (long)path, O_CREATE_EXCL, 0640);
}
// access(F_OK): presence without opening (opening /dev/smdcntlN would make the kernel adopt the channel).
static int sys_present(const char *path) { return sc(NR_ACCESS, (long)path, 0, 0) == 0; }
static long sys_rename(const char *a, const char *b) { return sc(NR_RENAME, (long)a, (long)b, 0); }
static int sys_exists(const char *path)
{
    long fd = sc(NR_OPEN, (long)path, O_RDONLY_CLOEXEC, 0);
    if (fd < 0)
        return 0;
    sc(NR_CLOSE, fd, 0, 0);
    return 1;
}
static long sys_socket(long domain, long type) { return sc(NR_SOCKET, domain, type, 0); }
static long sys_ioctl(long fd, u32 req, void *arg) { return sc(NR_IOCTL, fd, (long)req, (long)arg); }
static volatile u8 *sys_map(long fd, u32 phys, u32 size, int writable)
{
    long r = sc6(NR_MMAP2, 0, (long)size, PROT_READ | (writable ? PROT_WRITE : 0), MAP_SHARED, fd,
                 (long)(phys >> 12));
    return (r < 0 && r > -4096) ? 0 : (volatile u8 *)r;
}
static void sys_unmap(volatile u8 *p, u32 size) { sc(NR_MUNMAP, (long)p, (long)size, 0); }
static void sleep_ms(u32 ms)
{
    struct k_timespec ts = { (long)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    sc(NR_NANOSLEEP, (long)&ts, 0, 0);
}
static u32 now_ms(void)
{
    struct k_timespec ts = { 0, 0 };
    sc(NR_CLOCK_GETTIME, 1, (long)&ts, 0); // CLOCK_MONOTONIC
    return (u32)ts.tv_sec * 1000u + (u32)ts.tv_nsec / 1000000u;
}
static void barrier(void) { __asm__ volatile("dmb" ::: "memory"); }

__attribute__((noreturn)) static void sys_exit(int code)
{
    for (;;)
        sc(NR_EXIT_GROUP, code, 0, 0);
}

void *memset(void *dst, int c, usize n);
void *memcpy(void *dst, const void *src, usize n);
u32 __aeabi_uidiv(u32 n, u32 d);
u64 __aeabi_uidivmod(u32 n, u32 d);

__attribute__((used)) void *memset(void *dst, int c, usize n)
{
    volatile u8 *p = dst;
    while (n--)
        *p++ = (u8)c;
    return dst;
}

__attribute__((used)) void *memcpy(void *dst, const void *src, usize n)
{
    volatile u8 *d = dst;
    const u8 *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

static u32 udivmod32(u32 n, u32 d, u32 *rem)
{
    u32 q = 0, r = 0;
    if (!d) {
        *rem = 0;
        return 0;
    }
    for (int i = 31; i >= 0; i--) {
        u32 carry = r >> 31;
        r = (r << 1) | ((n >> i) & 1u);
        if (carry || r >= d) {
            r -= d;
            q |= 1u << i;
        }
    }
    *rem = r;
    return q;
}

__attribute__((used)) u32 __aeabi_uidiv(u32 n, u32 d)
{
    u32 r;
    return udivmod32(n, d, &r);
}

__attribute__((used)) u64 __aeabi_uidivmod(u32 n, u32 d)
{
    u32 r, q = udivmod32(n, d, &r);
    return (u64)q | ((u64)r << 32);
}
#endif

// ---------------------------------------------------------------------------------------------
// Output: buffered, one item per line. Numbers above 999999 print as '#'.

static char obuf[4096];
static u32 olen;

static void out_flush(void)
{
    u32 done = 0;
    while (done < olen) {
        long r = sys_write(1, obuf + done, olen - done);
        if (r <= 0)
            break;
        done += (u32)r;
    }
    olen = 0;
}

static void o_c(char c)
{
    if (olen == sizeof(obuf))
        out_flush();
    obuf[olen++] = c;
}

static void o_s(const char *s)
{
    while (*s)
        o_c(*s++);
}

static void o_u(u32 v)
{
    char t[12];
    int n = 0;
    if (v > 999999u) {
        o_c('#');
        return;
    }
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        o_c(t[--n]);
}

static void o_i(i32 v)
{
    if (v < 0) {
        o_c('-');
        o_u(0u - (u32)v);
    } else {
        o_u((u32)v);
    }
}

static void o_hex16(u32 v)
{
    static const char hex[] = "0123456789abcdef";
    o_s("0x");
    for (int s = 12; s >= 0; s -= 4)
        o_c(hex[(v >> s) & 15u]);
}

static void o_begin(const char *what)
{
    o_s("QMIQ ");
    o_s(what);
}

static void o_kv_u(const char *k, u32 v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_u(v);
}

static void o_kv_i(const char *k, i32 v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_i(v);
}

static void o_kv_s(const char *k, const char *v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_s(v);
}

static void o_end(void) { o_c('\n'); }

static const char *name_of(const char *const *names, u32 count, u32 v)
{
    return v < count ? names[v] : "other";
}

static int result(int rc, const char *word)
{
    o_begin("RESULT");
    o_kv_u("rc", (u32)rc);
    o_c(' ');
    o_s(word);
    o_end();
    out_flush();
    return rc;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int parse_u32(const char *s, u32 *v)
{
    u32 r = 0;
    if (!*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || r > 100000000u)
            return 0;
        r = r * 10u + (u32)(*s - '0');
    }
    *v = r;
    return 1;
}

// ---------------------------------------------------------------------------------------------
// Shared memory access. All access is to mapped device memory: bytes, or aligned words.

static volatile u8 *smem;
static volatile u8 *ipc;

static u32 rd32(u32 off) { return *(volatile u32 *)(smem + off); }
static void wr32(u32 off, u32 v) { *(volatile u32 *)(smem + off) = v; }

// Returns the offset of an allocated item in the main SMEM area and its size, or 0.
static u32 item(u32 n, u32 *size)
{
    u32 e = SMEM_TOC_OFFSET + 16u * n;
    u32 allocated = rd32(e), off = rd32(e + 4u), sz = rd32(e + 8u), aux = rd32(e + 12u);
    if (n > ITEM_LAST || allocated != 1u || (aux & 0xFFFFFFFCu) || (off & 3u) || !sz ||
        off >= SMEM_SIZE || sz > SMEM_SIZE - off || off < SMEM_TOC_OFFSET + 16u * (ITEM_LAST + 1u))
        return 0;
    *size = sz;
    return off;
}

static int layout_ok(void)
{
    u32 init = rd32(SMEM_HEAP_OFFSET);
    u32 apps = rd32(SMEM_VERSION_OFFSET + 4u * 8u), modem = rd32(SMEM_VERSION_OFFSET + 4u * 9u);
    return init == 1u && ((apps >> 16) == SMEM_VERSION || (modem >> 16) == SMEM_VERSION);
}

struct channel {
    u32 cid, type;
    u32 send, recv;     // offsets of the two half-channel headers
    u32 tx, rx;         // offsets of the two FIFO halves
    u32 fifo;           // size of each half, a power of two
};

static int name_is(u32 entry, const char *name)
{
    u32 i;
    for (i = 0; i < 20u; i++) {
        char c = (char)smem[entry + i];
        if (c != name[i])
            return 0;
        if (!c)
            return 1;
    }
    return 0;
}

// 0 found, 1 not in the table, -1 layout not as expected.
static int find_channel(const char *name, struct channel *ch)
{
    u32 size, tbl = item(ITEM_CHANNEL_ALLOC_TBL, &size), n;
    if (!tbl)
        return -1;
    for (n = 0; n < CHANNELS && (n + 1u) * ALLOC_ENTRY <= size; n++) {
        u32 e = tbl + n * ALLOC_ENTRY;
        if (!name_is(e, name))
            continue;
        u32 cid = rd32(e + 20u), type = rd32(e + 24u), isz, fsz;
        if (cid != n || (type & 0xFFu) != EDGE_APPS_MODEM)
            return -1;
        u32 info = item(ITEM_SMD_BASE + cid, &isz), fifo = item(ITEM_SMD_FIFO_BASE + cid, &fsz);
        if (!info || isz != 2u * HALF || !fifo || fsz < 64u || (fsz & (fsz - 1u)))
            return -1;
        ch->cid = cid;
        ch->type = type;
        ch->send = info;                // ch0: the edge's local processor, the apps
        ch->recv = info + HALF;         // ch1: the modem
        ch->fifo = fsz / 2u;
        ch->tx = fifo;
        ch->rx = fifo + fsz / 2u;
        return 0;
    }
    return 1;
}

static int is_packet_channel(const struct channel *ch)
{
    u32 xfer = (ch->type >> 8) & 0xFu; // smd.c smd_is_packet()
    if (xfer == 1u)
        return 0;
    if (xfer == 2u)
        return 1;
    return ch->cid > 4u || ch->cid == 1u;
}

static const char *const STATES[] = { "closed", "opening", "opened", "flushing", "closing",
                                      "reset", "reset_opening" };

static void print_channel(const char *name, const struct channel *ch)
{
    u32 mask = ch->fifo - 1u;
    u32 sh = rd32(ch->send + HALF_HEAD), st = rd32(ch->send + HALF_TAIL);
    u32 rh = rd32(ch->recv + HALF_HEAD), rt = rd32(ch->recv + HALF_TAIL);
    o_begin("channel");
    o_kv_s("name", name);
    o_kv_u("cid", ch->cid);
    o_kv_s("xfer", is_packet_channel(ch) ? "packet" : "stream");
    o_kv_u("fifo", ch->fifo);
    o_kv_s("apps", name_of(STATES, COUNT(STATES), rd32(ch->send + HALF_STATE)));
    o_kv_s("modem", name_of(STATES, COUNT(STATES), rd32(ch->recv + HALF_STATE)));
    if (sh < ch->fifo && st < ch->fifo && rh < ch->fifo && rt < ch->fifo) {
        o_kv_u("to_modem_waiting", (sh - st) & mask);
        o_kv_u("from_modem_waiting", (rh - rt) & mask);
        o_kv_s("from_modem_full", ((rh - rt) & mask) >= mask - PKT_HEADER ? "yes" : "no");
    } else {
        o_kv_s("indexes", "out_of_range");
    }
    o_kv_u("apps_fhead", smem[ch->send + HALF_FHEAD]);
    o_kv_u("apps_ftail", smem[ch->send + HALF_FTAIL]);
    o_kv_u("modem_fhead", smem[ch->recv + HALF_FHEAD]);
    o_kv_u("modem_ftail", smem[ch->recv + HALF_FTAIL]);
    o_end();
}

// ---------------------------------------------------------------------------------------------
// SMD packets on the channel

static struct channel cur;
static u32 packets_skipped, bytes_skipped;

static void notify_modem(void)
{
    barrier();
    *(volatile u32 *)(ipc + IPC_OFFSET) = IPC_MODEM_SMD;
    barrier();
}

static int indexes_ok(void)
{
    return rd32(cur.send + HALF_HEAD) < cur.fifo && rd32(cur.send + HALF_TAIL) < cur.fifo &&
           rd32(cur.recv + HALF_HEAD) < cur.fifo && rd32(cur.recv + HALF_TAIL) < cur.fifo;
}

// The only function that writes packet bytes to shared memory. Called only by pkt_write().
static int smd_write_packet(const u8 *data, u32 len)
{
    u32 mask = cur.fifo - 1u;
    u32 head = rd32(cur.send + HALF_HEAD), tail = rd32(cur.send + HALF_TAIL), i;
    if (head >= cur.fifo || tail >= cur.fifo)
        return RC_DESYNC;
    if (mask - ((head - tail) & mask) < PKT_HEADER + len)
        return RC_NO_ROOM;
    u8 hdr[PKT_HEADER];
    for (i = 0; i < PKT_HEADER; i++)
        hdr[i] = 0;
    hdr[0] = (u8)len;
    hdr[1] = (u8)(len >> 8);
    for (i = 0; i < PKT_HEADER; i++)
        smem[cur.tx + ((head + i) & mask)] = hdr[i];
    for (i = 0; i < len; i++)
        smem[cur.tx + ((head + PKT_HEADER + i) & mask)] = data[i];
    barrier();
    wr32(cur.send + HALF_HEAD, (head + PKT_HEADER + len) & mask);
    barrier();
    smem[cur.send + HALF_FHEAD] = 1;
    notify_modem();
    return RC_OK;
}

// The character-device transport (a kernel driver's /dev/smdcntlN-style node: one write is
// one packet, one read returns one packet), used instead of shared memory when dev_fd >= 0.
static long dev_fd = -1;

static int pkt_write(const u8 *data, u32 len)
{
    if (dev_fd >= 0) {
        // The kernel's device: EPERM its allow-list, EPROTO/EMSGSIZE framing, EAGAIN/ETIMEDOUT
        // a full FIFO, ENETRESET/ESHUTDOWN the channel stopped (see the interface note).
        long r = sys_write(dev_fd, data, len);
        if (r == (long)len)
            return RC_OK;
        o_begin("port write_errno=");
        o_u((u32)(r < 0 ? -r : 0));
        o_end();
        return r == -1 || r == -71 || r == -90 ? RC_REFUSED : r == -11 || r == -110 ? RC_NO_ROOM : RC_DESYNC;
    }
    return smd_write_packet(data, len);
}

static int smd_read_packet(u8 *buf, u32 cap, u32 *len);

static int pkt_read(u8 *buf, u32 cap, u32 *len)
{
    if (dev_fd >= 0) {
        long r = sys_poll_in(dev_fd, 0);
        if (r == 0)
            return 1;
        if (r < 0)
            return -1;
        r = sys_read(dev_fd, buf, cap);
        if (r <= 0)
            return -1;
        *len = (u32)r;
        return 0;
    }
    return smd_read_packet(buf, cap, len);
}

// Reads one packet from the modem's half into buf. 0 = a packet (*len set; longer than cap:
// skipped, *len = 0), 1 = nothing complete yet, -1 = not a packet.
static int smd_read_packet(u8 *buf, u32 cap, u32 *len)
{
    u32 mask = cur.fifo - 1u;
    u32 head = rd32(cur.recv + HALF_HEAD), tail = rd32(cur.recv + HALF_TAIL), i;
    if (head >= cur.fifo || tail >= cur.fifo)
        return -1;
    u32 avail = (head - tail) & mask;
    if (avail < PKT_HEADER)
        return 1;
    u32 w[5];
    for (i = 0; i < 5u; i++) {
        u32 b0 = smem[cur.rx + ((tail + 4u * i) & mask)];
        u32 b1 = smem[cur.rx + ((tail + 4u * i + 1u) & mask)];
        u32 b2 = smem[cur.rx + ((tail + 4u * i + 2u) & mask)];
        u32 b3 = smem[cur.rx + ((tail + 4u * i + 3u) & mask)];
        w[i] = b0 | b1 << 8 | b2 << 16 | b3 << 24;
    }
    if (!w[0] || w[0] > mask - PKT_HEADER || w[1] || w[2] || w[3] || w[4])
        return -1;
    if (avail < PKT_HEADER + w[0])
        return 1;
    if (w[0] <= cap) {
        for (i = 0; i < w[0]; i++)
            buf[i] = smem[cur.rx + ((tail + PKT_HEADER + i) & mask)];
        *len = w[0];
    } else {
        *len = 0;
        bytes_skipped += w[0];
    }
    barrier();
    wr32(cur.recv + HALF_TAIL, (tail + PKT_HEADER + w[0]) & mask);
    barrier();
    smem[cur.send + HALF_FTAIL] = 1;
    if (!smem[cur.recv + HALF_FBLOCKREADINTR])
        notify_modem();
    return 0;
}

// ---------------------------------------------------------------------------------------------
// QMUX and QMI

static u8 pkt[MAX_PACKET];
static u8 ctl_txn;
static u16 svc_txn;

static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 le32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

// Messages that change the data call, allowed only in the data command (data_mode).
#define DATA_CTL_SYNC 0x0027
#define DATA_WDS_START_NETWORK 0x0020
#define DATA_WDS_STOP_NETWORK 0x0021
#define DATA_WDS_SET_IP_FAMILY 0x004D
static const struct allowed ALLOW_DATA[] = {
    { SVC_CTL, DATA_CTL_SYNC }, { SVC_WDS, DATA_WDS_START_NETWORK },
    { SVC_WDS, DATA_WDS_STOP_NETWORK }, { SVC_WDS, DATA_WDS_SET_IP_FAMILY },
};
static int data_mode;

// The one message of the mode command (mode_mode): NAS set system selection preference with
// only the mode preference and a change duration of 0x00, until the next power cycle (the modem
// forgets it at its next start and does not write it to its settings).
#define MODE_NAS_SET_SYS_SEL_PREF 0x0033
static const struct allowed ALLOW_MODE[] = { { SVC_NAS, MODE_NAS_SET_SYS_SEL_PREF } };
static int mode_mode;

// The one message of the radio command (radio_mode): DMS set operating mode, low power (0x01)
// or online (0x00) only: airplane mode and back.
#define RADIO_DMS_SET_OPERATING_MODE 0x002E
static const struct allowed ALLOW_RADIO[] = { { SVC_DMS, RADIO_DMS_SET_OPERATING_MODE } };
static int radio_mode;

// The IMS profile of data -I (ims_mode): WDS create profile (profile type 3GPP and persistent = 0
// only, so the modem drops the profile at its next start), modify profile (that profile only:
// PDP type, APN, P-CSCF address via PCO, IM CN flag) and delete profile (that profile only). The
// kernel's word ims (patch 0134) lets them through for a profile the same open file created.
#define IMS_WDS_CREATE_PROFILE 0x0027
#define IMS_WDS_MODIFY_PROFILE 0x0028
#define IMS_WDS_DELETE_PROFILE 0x0029
static const struct allowed ALLOW_IMS[] = {
    { SVC_WDS, IMS_WDS_CREATE_PROFILE }, { SVC_WDS, IMS_WDS_MODIFY_PROFILE }, { SVC_WDS, IMS_WDS_DELETE_PROFILE },
};
static int ims_mode;

static int allowed(u8 svc, u16 msg)
{
    for (u32 i = 0; i < COUNT(ALLOW); i++)
        if (ALLOW[i].svc == svc && ALLOW[i].msg == msg)
            return 1;
    for (u32 i = 0; data_mode && i < COUNT(ALLOW_DATA); i++)
        if (ALLOW_DATA[i].svc == svc && ALLOW_DATA[i].msg == msg)
            return 1;
    for (u32 i = 0; mode_mode && i < COUNT(ALLOW_MODE); i++)
        if (ALLOW_MODE[i].svc == svc && ALLOW_MODE[i].msg == msg)
            return 1;
    for (u32 i = 0; radio_mode && i < COUNT(ALLOW_RADIO); i++)
        if (ALLOW_RADIO[i].svc == svc && ALLOW_RADIO[i].msg == msg)
            return 1;
    for (u32 i = 0; ims_mode && i < COUNT(ALLOW_IMS); i++)
        if (ALLOW_IMS[i].svc == svc && ALLOW_IMS[i].msg == msg)
            return 1;
    return 0;
}

// Builds and writes one request: QMUX header, then the CTL or service header and the TLVs.
static int qmi_send(u8 svc, u8 client, u16 msg, const u8 *tlvs, u32 tlv_len, u16 *txn_out)
{
    u8 m[160]; // the longest: modify profile with an APN of 100 characters (133 bytes)
    u32 n = 0, i, hdr = svc == SVC_CTL ? 6u : 7u;
    if (!allowed(svc, msg)) {
        o_begin("refused");
        o_kv_u("svc", svc);
        o_c(' ');
        o_s("msg=");
        o_hex16(msg);
        o_end();
        return RC_REFUSED;
    }
    if (6u + hdr + tlv_len > sizeof(m))
        return RC_REFUSED;
    u32 qmux_len = 5u + hdr + tlv_len; // QMUX length counts everything after the I/F type byte
    m[n++] = 0x01;                     // I/F type: QMUX
    m[n++] = (u8)qmux_len;
    m[n++] = (u8)(qmux_len >> 8);
    m[n++] = 0x00;                     // control flags: from the control point
    m[n++] = svc;
    m[n++] = client;
    m[n++] = 0x00;                     // QMI control flags: request
    if (svc == SVC_CTL) {
        ctl_txn = (u8)(ctl_txn + 1u);
        if (!ctl_txn)
            ctl_txn = 1;
        m[n++] = ctl_txn;
        *txn_out = ctl_txn;
    } else {
        svc_txn = (u16)(svc_txn + 1u);
        if (!svc_txn)
            svc_txn = 1;
        m[n++] = (u8)svc_txn;
        m[n++] = (u8)(svc_txn >> 8);
        *txn_out = svc_txn;
    }
    m[n++] = (u8)msg;
    m[n++] = (u8)(msg >> 8);
    m[n++] = (u8)tlv_len;
    m[n++] = (u8)(tlv_len >> 8);
    for (i = 0; i < tlv_len; i++)
        m[n++] = tlvs[i];
    return pkt_write(m, n);
}

struct answer {
    const u8 *tlv; // first TLV
    u32 tlv_len;
};

static int quiet_skips;

static void print_skip(const u8 *p, u32 len)
{
    packets_skipped++;
    if (quiet_skips)
        return;
    o_begin("skip");
    if (len >= 6u && p[0] == 0x01) {
        o_kv_u("svc", p[4]);
        o_kv_u("client", p[5]);
        if (len >= (p[4] == SVC_CTL ? 12u : 13u)) {
            const u8 *s = p + 6;
            u16 msg = p[4] == SVC_CTL ? le16(s + 2) : le16(s + 3);
            o_kv_u("type", s[0]);
            o_c(' ');
            o_s("msg=");
            o_hex16(msg);
        }
    } else {
        o_kv_s("frame", "not_qmux");
    }
    o_kv_u("len", len);
    o_end();
}

// Waits for the answer to (svc, client, msg, txn). Other packets are counted.
static int qmi_wait(u8 svc, u8 client, u16 msg, u16 txn, u32 wait_ms, struct answer *a)
{
    u32 start = now_ms();
    for (;;) {
        u32 len;
        int r = pkt_read(pkt, sizeof(pkt), &len);
        if (r < 0)
            return RC_DESYNC;
        if (r == 0) {
            u32 sdu = svc == SVC_CTL ? 6u : 7u;
            if (len >= 6u + sdu && pkt[0] == 0x01 && le16(pkt + 1) == len - 1u && (pkt[3] & 0x80u) &&
                pkt[4] == svc && pkt[5] == client) {
                const u8 *s = pkt + 6;
                u16 t = svc == SVC_CTL ? s[1] : le16(s + 1);
                u16 id = svc == SVC_CTL ? le16(s + 2) : le16(s + 3);
                u16 tl = svc == SVC_CTL ? le16(s + 4) : le16(s + 5);
                u8 kind = s[0];
                int is_resp = svc == SVC_CTL ? (kind & 0x03u) == 0x01u : (kind & 0x06u) == 0x02u;
                if (is_resp && t == txn && id == msg && 6u + sdu + tl <= len) {
                    a->tlv = s + sdu;
                    a->tlv_len = tl;
                    return RC_OK;
                }
            }
            if (len)
                print_skip(pkt, len);
            else
                packets_skipped++;
            continue;
        }
        if (now_ms() - start > wait_ms)
            return RC_NO_ANSWER;
        sleep_ms(POLL_MS);
    }
}

// Finds TLV type t; returns its value and length, or 0.
static const u8 *tlv_find(const struct answer *a, u8 t, u32 *len)
{
    u32 i = 0;
    while (i + 3u <= a->tlv_len) {
        u32 l = le16(a->tlv + i + 1u);
        if (i + 3u + l > a->tlv_len)
            return 0;
        if (a->tlv[i] == t) {
            *len = l;
            return a->tlv + i + 3u;
        }
        i += 3u + l;
    }
    return 0;
}

// Lists the TLV types and lengths of an answer (never the values).
static void print_tlv_list(const char *what, const struct answer *a)
{
    u32 i = 0;
    o_begin(what);
    o_s(" tlvs=");
    int first = 1;
    while (i + 3u <= a->tlv_len) {
        u32 l = le16(a->tlv + i + 1u);
        if (!first)
            o_c(',');
        first = 0;
        o_hex16(a->tlv[i]);
        o_c(':');
        o_u(l);
        if (i + 3u + l > a->tlv_len)
            break;
        i += 3u + l;
    }
    o_end();
}

// The result TLV (0x02): 0 success. Prints a line for a failure.
static int qmi_result(const char *what, const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x02, &l);
    if (!v || l < 4u) {
        o_begin(what);
        o_kv_s("result", "missing");
        o_end();
        return RC_QMI;
    }
    if (le16(v)) {
        o_begin(what);
        o_kv_s("result", "failure");
        o_kv_u("error", le16(v + 2));
        o_end();
        return RC_QMI;
    }
    return RC_OK;
}

static u32 wait_ms = WAIT_MS_DEFAULT;

static int ask(u8 svc, u8 client, u16 msg, const u8 *tlvs, u32 tlv_len, struct answer *a)
{
    u16 txn = 0;
    int rc = qmi_send(svc, client, msg, tlvs, tlv_len, &txn);
    if (rc)
        return rc;
    return qmi_wait(svc, client, msg, txn, wait_ms, a);
}

// ---------------------------------------------------------------------------------------------
// Decoders. Each prints only enumerations as words and small numbers.

static const char *const SERVICES[] = {
    "ctl", "wds", "dms", "nas", "qos", "wms", "pds", "auth", "at", "voice", "cat2", "uim",
    "pbm", "qchat", "rmtfs", "test", "loc", "sar", "imss", "adc", "csd", "mfs", "time", "ts",
    "tmd", "sap", "wda", "tsync", "rfsa", "csvt", "qcmap", "imsp", "imsvt", "imsa", "coex",
};
static const char *const RADIO_IF[] = { "none", "cdma1x", "evdo", "amps", "gsm", "umts", "other6",
                                         "other7", "lte", "tdscdma" };
static const char *const OPMODES[] = { "online", "low_power", "factory_test", "offline",
                                       "resetting", "shutting_down", "persistent_low_power",
                                       "mode_only_low_power" };
static const char *const REG_STATES[] = { "not_registered", "registered", "searching", "denied",
                                          "unknown" };
static const char *const ATTACH[] = { "unknown", "attached", "detached" };
static const char *const NETWORK[] = { "unknown", "3gpp2", "3gpp" };
static const char *const DATA_CAP[] = { "none", "cs", "ps", "cs_and_ps", "cs_or_ps" };
static const char *const CARD_STATES[] = { "absent", "present", "error" };
static const char *const APP_TYPES[] = { "unknown", "sim", "usim", "ruim", "csim", "isim" };
static const char *const APP_STATES[] = { "unknown", "detected", "pin1_or_upin_required",
                                          "puk1_or_upuk_required", "checking_personalization",
                                          "pin1_blocked", "illegal", "ready" };
static const char *const PIN_STATES[] = { "not_initialized", "enabled_not_verified",
                                          "enabled_verified", "disabled", "blocked",
                                          "permanently_blocked" };

static const char *svc_name(u32 svc) { return name_of(SERVICES, COUNT(SERVICES), svc); }

static void o_radio_list(const char *k, const u8 *v, u32 n)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    if (!n)
        o_s("none");
    for (u32 i = 0; i < n; i++) {
        if (i)
            o_c(',');
        o_s(name_of(RADIO_IF, COUNT(RADIO_IF), v[i]));
    }
}

static int show_version(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 1u || l < 1u + 5u * v[0])
        return RC_QMI;
    for (u32 i = 0; i < v[0]; i++) {
        const u8 *e = v + 1 + 5u * i;
        o_begin("version");
        o_kv_s("service", svc_name(e[0]));
        o_kv_u("id", e[0]);
        o_kv_u("major", le16(e + 1));
        o_kv_u("minor", le16(e + 3));
        o_end();
    }
    return RC_OK;
}

static int show_opmode(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 1u)
        return RC_QMI;
    o_begin("opmode");
    o_kv_s("mode", name_of(OPMODES, COUNT(OPMODES), v[0]));
    if ((v = tlv_find(a, 0x10, &l)) != 0 && l >= 2u) {
        o_c(' ');
        o_s("offline_reason=");
        o_hex16(le16(v));
    }
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 1u)
        o_kv_s("hardware_restricted", v[0] ? "yes" : "no");
    o_end();
    return RC_OK;
}

static int show_caps(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 11u || l < 11u + v[10])
        return RC_QMI;
    o_begin("caps");
    o_kv_u("max_tx_kbps", le32(v) / 1000u);
    o_kv_u("max_rx_kbps", le32(v + 4) / 1000u);
    o_kv_s("data", name_of(DATA_CAP, COUNT(DATA_CAP), v[8]));
    o_kv_s("sim", v[9] == 2u ? "supported" : v[9] == 1u ? "not_supported" : "other");
    o_radio_list("radios", v + 11, v[10]);
    o_end();
    return RC_OK;
}

static int show_serving(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 5u || l < 5u + v[4])
        return RC_QMI;
    o_begin("serving");
    o_kv_s("registration", name_of(REG_STATES, COUNT(REG_STATES), v[0]));
    o_kv_s("cs", name_of(ATTACH, COUNT(ATTACH), v[1]));
    o_kv_s("ps", name_of(ATTACH, COUNT(ATTACH), v[2]));
    o_kv_s("network", name_of(NETWORK, COUNT(NETWORK), v[3]));
    o_radio_list("radios", v + 5, v[4]);
    if ((v = tlv_find(a, 0x10, &l)) != 0 && l >= 1u)
        o_kv_s("roaming", v[0] == 0u ? "on" : v[0] == 1u ? "off" : "other");
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 1u && l >= 1u + v[0]) {
        o_c(' ');
        o_s("data_caps=");
        for (u32 i = 0; i < v[0]; i++) {
            if (i)
                o_c(',');
            o_u(v[1 + i]);
        }
    }
    if ((v = tlv_find(a, 0x12, &l)) != 0 && l >= 4u) { // operator code only, not the name
        o_kv_u("mcc", le16(v));
        o_kv_u("mnc", le16(v + 2));
    }
    o_end();
    print_tlv_list("serving", a);
    return RC_OK;
}

// Small TLVs (at most 8 bytes) as hex bytes separated by '.', for the values this file does not decode by name. Used
// only for answers whose small TLVs hold preferences and states, never an identifier.
static void print_small_tlvs(const char *what, const struct answer *a, const u8 *skip, u32 nskip)
{
    static const char hex[] = "0123456789abcdef";
    u32 i = 0;
    o_begin(what);
    while (i + 3u <= a->tlv_len) {
        u8 t = a->tlv[i];
        u32 l = le16(a->tlv + i + 1u), k;
        if (i + 3u + l > a->tlv_len)
            break;
        int skipped = t == 0x02;
        for (k = 0; k < nskip; k++)
            skipped |= t == skip[k];
        if (!skipped && l >= 1u && l <= 8u) {
            o_c(' ');
            o_hex16(t);
            o_c('=');
            for (k = 0; k < l; k++) { // bytes apart, so no run of seven digits
                if (k)
                    o_c('.');
                o_c(hex[a->tlv[i + 3u + k] >> 4]);
                o_c(hex[a->tlv[i + 3u + k] & 15u]);
            }
        }
        i += 3u + l;
    }
    o_end();
}

static const char *const SRV_STATUS[] = { "none", "limited", "service", "limited_regional", "power_save" };
static const char *const SRV_DOMAIN[] = { "none", "cs", "ps", "cs_ps", "camped" };

// NAS get system information: per radio technology the service status, and from the system
// information the service domain, capability and the registration reject (domain, cause). The
// location fields (LAC, TAC, cell, scrambling code) are skipped, never printed.
static void o_sysinfo_rat(const char *rat, const struct answer *a, u8 status_tlv, u8 info_tlv)
{
    u32 l;
    const u8 *v = tlv_find(a, status_tlv, &l);
    const u8 *w = tlv_find(a, info_tlv, &l);
    u32 li = l;
    if (!v && !w)
        return;
    o_begin("sysinfo");
    o_kv_s("rat", rat);
    if (v) {
        o_kv_s("status", name_of(SRV_STATUS, COUNT(SRV_STATUS), v[0]));
        if (status_tlv >= 0x12u)
            o_kv_s("true_status", name_of(SRV_STATUS, COUNT(SRV_STATUS), v[1]));
    }
    // domain valid, domain, capability valid, capability, roaming valid, roaming, forbidden valid,
    // forbidden, LAC valid, LAC (2), cell valid, cell (4), reject valid, reject domain, cause
    // (bytes 0-18; the location bytes 8-15 are not read)
    if (w && li >= 19u) {
        if (w[0])
            o_kv_s("domain", name_of(SRV_DOMAIN, COUNT(SRV_DOMAIN), w[1]));
        if (w[2])
            o_kv_s("capability", name_of(SRV_DOMAIN, COUNT(SRV_DOMAIN), w[3]));
        if (w[4])
            o_kv_s("roaming", w[5] ? "on" : "off");
        if (w[6])
            o_kv_s("forbidden", w[7] ? "yes" : "no");
        if (w[16]) {
            o_kv_s("reject_domain", name_of(SRV_DOMAIN, COUNT(SRV_DOMAIN), w[17]));
            o_kv_u("reject_cause", w[18]);
        } else {
            o_kv_s("reject", "none");
        }
        // network ID valid, MCC (3 characters), MNC (3, 0xFF when two digits): the network's
        // code, printed digits only
        if (li >= 26u && w[19]) {
            o_s(" net=");
            for (u32 k = 20; k < 26u; k++)
                if (w[k] >= '0' && w[k] <= '9')
                    o_c((char)w[k]);
        }
    }
    o_end();
}

static int show_sysinfo(const struct answer *a)
{
    static const u8 skip[] = { 0x15, 0x16, 0x17, 0x18, 0x19, 0x25 }; // system info: has location
    o_sysinfo_rat("gsm", a, 0x12, 0x17);
    o_sysinfo_rat("wcdma", a, 0x13, 0x18);
    o_sysinfo_rat("lte", a, 0x14, 0x19);
    print_small_tlvs("sysinfo small", a, skip, sizeof(skip));
    print_tlv_list("sysinfo", a);
    return RC_OK;
}

static const char *const SRV_DOMAIN_PREF[] = { "cs_only", "ps_only", "cs_ps", "ps_attach", "ps_detach" };

// NAS get system selection preference: mode preference (radio technologies), service domain
// preference, network selection; the other small TLVs as hex (usage setting, voice domain
// preference and acquisition order, by the modem's numbering).
static int show_syssel(const struct answer *a)
{
    u32 l;
    const u8 *v;
    o_begin("syssel");
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 2u) {
        u32 m = le16(v);
        o_s(" mode=");
        o_s(m & 0x04u ? "gsm," : "");
        o_s(m & 0x08u ? "umts," : "");
        o_s(m & 0x10u ? "lte," : "");
        o_s(m & 0x03u ? "cdma," : "");
        o_s(m & 0x20u ? "tdscdma," : "");
        o_hex16(m);
    }
    if ((v = tlv_find(a, 0x16, &l)) != 0 && l >= 1u)
        o_kv_s("selection", v[0] == 0 ? "automatic" : v[0] == 1 ? "manual" : "other");
    if ((v = tlv_find(a, 0x18, &l)) != 0 && l >= 4u)
        o_kv_s("domain_pref", name_of(SRV_DOMAIN_PREF, COUNT(SRV_DOMAIN_PREF), le32(v)));
    o_end();
    print_small_tlvs("syssel small", a, 0, 0);
    print_tlv_list("syssel", a);
    return RC_OK;
}

// NAS get signal information: GSM RSSI, WCDMA RSSI and Ec/Io, LTE RSSI, RSRQ, RSRP and SNR.
static int show_siginfo(const struct answer *a)
{
    u32 l;
    const u8 *v;
    o_begin("siginfo");
    if ((v = tlv_find(a, 0x12, &l)) != 0 && l >= 1u)
        o_kv_i("gsm_rssi", (i8)v[0]);
    if ((v = tlv_find(a, 0x13, &l)) != 0 && l >= 3u) {
        o_kv_i("wcdma_rssi", (i8)v[0]);
        o_kv_i("wcdma_ecio_half_db", -(i32)le16(v + 1));
    }
    if ((v = tlv_find(a, 0x14, &l)) != 0 && l >= 6u) {
        o_kv_i("lte_rssi", (i8)v[0]);
        o_kv_i("lte_rsrq", (i8)v[1]);
        o_kv_i("lte_rsrp", (i16)le16(v + 2));
        o_kv_i("lte_snr_tenth_db", (i16)le16(v + 4));
    }
    o_end();
    print_tlv_list("siginfo", a);
    return RC_OK;
}

static int show_signal(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 2u)
        return RC_QMI;
    o_begin("signal");
    o_kv_i("dbm", (i8)v[0]);
    o_kv_s("radio", name_of(RADIO_IF, COUNT(RADIO_IF), v[1]));
    if ((v = tlv_find(a, 0x16, &l)) != 0 && l >= 2u)
        o_kv_i("lte_rsrq_db", (i8)v[0]);
    if ((v = tlv_find(a, 0x17, &l)) != 0 && l >= 2u)
        o_kv_i("lte_snr_tenth_db", (i16)le16(v));
    if ((v = tlv_find(a, 0x18, &l)) != 0 && l >= 2u)
        o_kv_i("lte_rsrp_dbm", (i16)le16(v));
    o_end();
    print_tlv_list("signal", a);
    return RC_OK;
}

static int show_card(const struct answer *a)
{
    u32 l, i = 0, slot, app;
    const u8 *v = tlv_find(a, 0x10, &l);
    if (!v || l < 9u)
        return RC_QMI;
    u32 slots = v[8];
    o_begin("card");
    o_kv_u("slots", slots);
    o_end();
    i = 9;
    for (slot = 0; slot < slots && slot < 4u; slot++) {
        if (i + 6u > l)
            return RC_QMI;
        u32 apps = v[i + 5];
        o_begin("card");
        o_kv_u("slot", slot + 1u);
        o_kv_s("state", name_of(CARD_STATES, COUNT(CARD_STATES), v[i]));
        o_kv_s("upin", name_of(PIN_STATES, COUNT(PIN_STATES), v[i + 1]));
        o_kv_u("upin_retries", v[i + 2]);
        o_kv_u("upuk_retries", v[i + 3]);
        o_kv_u("error", v[i + 4]);
        o_kv_u("apps", apps);
        o_end();
        i += 6;
        for (app = 0; app < apps && app < 8u; app++) {
            if (i + 7u > l)
                return RC_QMI;
            u32 aid_len = v[i + 6];
            if (i + 7u + aid_len + 7u > l)
                return RC_QMI;
            const u8 *p = v + i + 7 + aid_len; // the application identifier is skipped
            o_begin("card");
            o_kv_u("slot", slot + 1u);
            o_kv_u("app", app + 1u);
            o_kv_s("type", name_of(APP_TYPES, COUNT(APP_TYPES), v[i]));
            o_kv_s("state", name_of(APP_STATES, COUNT(APP_STATES), v[i + 1]));
            o_kv_u("perso_state", v[i + 2]);
            o_kv_u("perso_feature", v[i + 3]);
            o_kv_s("universal_pin", p[0] ? "replaces_pin1" : "no");
            o_kv_s("pin1", name_of(PIN_STATES, COUNT(PIN_STATES), p[1]));
            o_kv_u("pin1_retries", p[2]);
            o_kv_u("puk1_retries", p[3]);
            o_kv_s("pin2", name_of(PIN_STATES, COUNT(PIN_STATES), p[4]));
            o_end();
            i += 7u + aid_len + 7u;
        }
    }
    return RC_OK;
}

// Text from the modem is printed only when it is a plain word: letters, digits, '.', '_' and
// '-', at most 40 characters, starting with a letter, with no run of seven digits. Else '#'.
static void o_word(const char *k, const u8 *v, u32 n)
{
    u32 i, run = 0;
    int ok = n > 0 && n <= 40u && ((v[0] | 0x20) >= 'a' && (v[0] | 0x20) <= 'z');
    for (i = 0; ok && i < n; i++) {
        u8 c = v[i];
        int digit = c >= '0' && c <= '9';
        run = digit ? run + 1u : 0u;
        if (run >= 7u || !(digit || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || c == '.' || c == '_' || c == '-'))
            ok = 0;
    }
    o_c(' ');
    o_s(k);
    o_c('=');
    if (!n)
        return;
    if (!ok) {
        o_c('#');
        return;
    }
    for (i = 0; i < n; i++)
        o_c((char)v[i]);
}

// Addresses never print, not even in part: only whether one is set (the prefix length prints apart).
static void o_ipv4(const char *k, u32 v)
{
    o_c(' ');
    o_s(k);
    o_s(v ? "=set" : "=none");
}

static void o_ipv6(const char *k, const u8 *v)
{
    int set = 0;
    for (int i = 0; i < 16; i++)
        set |= v[i];
    o_c(' ');
    o_s(k);
    o_s(set ? "=set" : "=none");
}

static u32 prefix_of(u32 mask)
{
    u32 n = 0;
    while (n < 32u && (mask & (0x80000000u >> n)))
        n++;
    return n;
}

static const char *const PKT_STATES[] = { "unknown", "disconnected", "connected", "suspended",
                                          "authenticating" };
static const char *const PDP_TYPES[] = { "ipv4", "ppp", "ipv6", "ipv4v6" };

static int show_pkt(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    if (!v || l < 1u)
        return RC_QMI;
    o_begin("pkt");
    o_kv_s("status", name_of(PKT_STATES, COUNT(PKT_STATES), v[0]));
    o_end();
    print_tlv_list("pkt", a);
    return RC_OK;
}

static int show_bearer(const struct answer *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x01, &l);
    o_begin("bearer");
    if (v && l >= 9u) {
        o_kv_s("network", name_of(NETWORK, COUNT(NETWORK), v[0]));
        o_c(' ');
        o_s("rat_mask=");
        o_hex16(le32(v + 1) & 0xFFFFu);
        o_c(' ');
        o_s("so_mask=");
        o_hex16(le32(v + 5) & 0xFFFFu);
    } else {
        o_kv_s("current", "none");
    }
    if ((v = tlv_find(a, 0x10, &l)) != 0 && l >= 9u) {
        o_kv_s("last_network", name_of(NETWORK, COUNT(NETWORK), v[0]));
        o_c(' ');
        o_s("last_rat_mask=");
        o_hex16(le32(v + 1) & 0xFFFFu);
    }
    o_end();
    print_tlv_list("bearer", a);
    return RC_OK;
}

// Settings of a call or of a profile, as both share the TLV numbers that are decoded here.
static void show_settings(const char *what, const struct answer *a, int runtime)
{
    u32 l;
    const u8 *v;
    o_begin(what);
    if ((v = tlv_find(a, 0x1F, &l)) != 0 && l >= 2u)
        o_kv_u("profile", v[1]);
    if ((v = tlv_find(a, 0x10, &l)) != 0)
        o_word("name", v, l);
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 1u)
        o_kv_s("pdp", name_of(PDP_TYPES, COUNT(PDP_TYPES), v[0]));
    if ((v = tlv_find(a, 0x14, &l)) != 0)
        o_word("apn", v, l);
    if ((v = tlv_find(a, 0x1D, &l)) != 0 && l >= 1u)
        o_kv_s("auth", v[0] == 0 ? "none" : v[0] == 1 ? "pap" : v[0] == 2 ? "chap" : "pap_or_chap");
    if ((v = tlv_find(a, 0x1B, &l)) != 0)
        o_kv_s("username", l ? "set" : "empty");
    if ((v = tlv_find(a, 0x1C, &l)) != 0)
        o_kv_s("password", l ? "set" : "empty");
    if (runtime) {
        if ((v = tlv_find(a, 0x2B, &l)) != 0 && l >= 1u)
            o_kv_u("ip_family", v[0]);
        if ((v = tlv_find(a, 0x1E, &l)) != 0 && l >= 4u)
            o_ipv4("ipv4", le32(v));
        if ((v = tlv_find(a, 0x21, &l)) != 0 && l >= 4u)
            o_kv_u("ipv4_prefix", prefix_of(le32(v)));
        if ((v = tlv_find(a, 0x20, &l)) != 0 && l >= 4u)
            o_kv_s("ipv4_gateway", le32(v) ? "set" : "zero");
        if ((v = tlv_find(a, 0x15, &l)) != 0 && l >= 4u)
            o_ipv4("dns4_1", le32(v));
        if ((v = tlv_find(a, 0x16, &l)) != 0 && l >= 4u)
            o_ipv4("dns4_2", le32(v));
        if ((v = tlv_find(a, 0x25, &l)) != 0 && l >= 17u) {
            o_ipv6("ipv6", v);
            o_kv_u("ipv6_prefix", v[16]);
        }
        if ((v = tlv_find(a, 0x26, &l)) != 0 && l >= 17u)
            o_kv_s("ipv6_gateway", "set");
        if ((v = tlv_find(a, 0x27, &l)) != 0 && l >= 16u)
            o_ipv6("dns6_1", v);
        if ((v = tlv_find(a, 0x28, &l)) != 0 && l >= 16u)
            o_ipv6("dns6_2", v);
        if ((v = tlv_find(a, 0x29, &l)) != 0 && l >= 4u)
            o_kv_u("mtu", le32(v));
        // IMS: whether the P-CSCF was asked for by PCO, how many P-CSCF addresses and domain
        // names the network gave (counts only), and the IM CN subsystem flag.
        if ((v = tlv_find(a, 0x22, &l)) != 0 && l >= 1u)
            o_kv_s("pcscf_by_pco", v[0] ? "yes" : "no");
        if ((v = tlv_find(a, 0x23, &l)) != 0 && l >= 1u)
            o_kv_u("pcscf4", v[0]);
        if ((v = tlv_find(a, 0x2E, &l)) != 0 && l >= 1u)
            o_kv_u("pcscf6", v[0]);
        if ((v = tlv_find(a, 0x24, &l)) != 0 && l >= 1u)
            o_kv_u("pcscf_names", v[0]);
        if ((v = tlv_find(a, 0x2C, &l)) != 0 && l >= 1u)
            o_kv_s("imcn", v[0] ? "yes" : "no");
    }
    o_end();
    print_tlv_list(what, a);
}

static int show_runtime(const struct answer *a)
{
    show_settings("runtime", a, 1);
    return RC_OK;
}

static const char *const LINK_PROTOCOLS[] = { "unknown", "802.3", "raw_ip" };

static int show_dataformat(const struct answer *a)
{
    u32 l;
    const u8 *v;
    o_begin("dataformat");
    if ((v = tlv_find(a, 0x10, &l)) != 0 && l >= 1u)
        o_kv_s("qos_header", v[0] ? "yes" : "no");
    if ((v = tlv_find(a, 0x11, &l)) != 0 && l >= 4u)
        o_kv_s("link", name_of(LINK_PROTOCOLS, COUNT(LINK_PROTOCOLS), le32(v)));
    if ((v = tlv_find(a, 0x12, &l)) != 0 && l >= 4u)
        o_kv_u("ul_aggregation", le32(v));
    if ((v = tlv_find(a, 0x13, &l)) != 0 && l >= 4u)
        o_kv_u("dl_aggregation", le32(v));
    o_end();
    print_tlv_list("dataformat", a);
    return RC_OK;
}

static int show_none(const struct answer *a)
{
    (void)a;
    return RC_OK;
}

// ---------------------------------------------------------------------------------------------
// Commands

static long mem_fd = -1;
static long ipc_fd = -1;
static const char *smem_path = MEM_PATH;
static const char *ipc_path = MEM_PATH;

static int map_all(int writable)
{
    mem_fd = sys_open(smem_path, writable);
    if (mem_fd < 0)
        return RC_OPEN;
    smem = sys_map(mem_fd, SMEM_PHYS, SMEM_SIZE, writable);
    if (!smem)
        return RC_OPEN;
    if (writable) {
        ipc_fd = sys_open(ipc_path, 1);
        if (ipc_fd < 0)
            return RC_OPEN;
        ipc = sys_map(ipc_fd, IPC_PHYS, IPC_PAGE, 1);
        if (!ipc)
            return RC_OPEN;
    }
    return RC_OK;
}

static void unmap_all(void)
{
    if (ipc)
        sys_unmap(ipc, IPC_PAGE);
    if (smem)
        sys_unmap(smem, SMEM_SIZE);
    if (ipc_fd >= 0)
        sys_close(ipc_fd);
    if (mem_fd >= 0)
        sys_close(mem_fd);
    ipc = smem = 0;
    ipc_fd = mem_fd = -1;
}

static int kernel_owns_channels(void);

static int cmd_channels(void)
{
    // With the kernel's driver the channels are its own, and it hides shared memory from /dev/mem.
    if (kernel_owns_channels())
        return result(RC_REFUSED, "kernel_owns_channel");
    int rc = map_all(0);
    if (rc) {
        unmap_all();
        return result(rc, "open_failed");
    }
    if (!layout_ok()) {
        unmap_all();
        return result(RC_LAYOUT, "smem_not_recognised");
    }
    o_begin("smem layout=recognised");
    o_end();
    static const char *const extra[] = { "IPCRTR", "DS", "DATA1", "DIAG" };
    for (u32 i = 0; i < COUNT(QMUX_CHANNELS) + COUNT(extra); i++) {
        const char *name = i < COUNT(QMUX_CHANNELS) ? QMUX_CHANNELS[i] : extra[i - COUNT(QMUX_CHANNELS)];
        struct channel ch;
        int f = find_channel(name, &ch);
        if (f == 0) {
            print_channel(name, &ch);
        } else {
            o_begin("channel");
            o_kv_s("name", name);
            o_kv_s("found", f > 0 ? "no" : "not_as_expected");
            o_end();
        }
    }
    unmap_all();
    return result(RC_OK, "ok");
}

struct item {
    const char *name;
    u8 svc;
    u16 msg;
    int (*show)(const struct answer *);
    const u8 *tlvs;     // fixed request TLVs, or 0
    u32 tlv_len;
    int (*custom)(void); // instead of one request, or 0
};

static int run_profiles(void);

// Requested settings of WDS get runtime settings: profile ID and name, PDP type, APN, DNS,
// authentication, IP address, gateway, P-CSCF (by PCO, address lists, domain names), MTU,
// IP family, IM CN flag (not the user name).
static const u8 RUNTIME_MASK[] = { 0x10, 0x04, 0x00, 0x9F, 0xBF, 0x01, 0x00 };

static const struct item ITEMS[] = {
    { "version", SVC_CTL, CTL_GET_VERSION_INFO, show_version, 0, 0, 0 },
    { "opmode", SVC_DMS, DMS_GET_OPERATING_MODE, show_opmode, 0, 0, 0 },
    { "caps", SVC_DMS, DMS_GET_CAPABILITIES, show_caps, 0, 0, 0 },
    { "serving", SVC_NAS, NAS_GET_SERVING_SYSTEM, show_serving, 0, 0, 0 },
    { "signal", SVC_NAS, NAS_GET_SIGNAL_STRENGTH, show_signal, 0, 0, 0 },
    { "syssel", SVC_NAS, NAS_GET_SYS_SEL_PREF, show_syssel, 0, 0, 0 },
    { "sysinfo", SVC_NAS, NAS_GET_SYS_INFO, show_sysinfo, 0, 0, 0 },
    { "siginfo", SVC_NAS, NAS_GET_SIG_INFO, show_siginfo, 0, 0, 0 },
    { "card", SVC_UIM, UIM_GET_CARD_STATUS, show_card, 0, 0, 0 },
    { "pkt", SVC_WDS, WDS_GET_PKT_SRVC_STATUS, show_pkt, 0, 0, 0 },
    { "bearer", SVC_WDS, WDS_GET_CURRENT_BEARER, show_bearer, 0, 0, 0 },
    { "runtime", SVC_WDS, WDS_GET_RUNTIME_SETTINGS, show_runtime, RUNTIME_MASK, sizeof(RUNTIME_MASK), 0 },
    { "profiles", SVC_WDS, WDS_GET_PROFILE_LIST, show_none, 0, 0, run_profiles },
    { "dataformat", SVC_WDA, WDA_GET_DATA_FORMAT, show_dataformat, 0, 0, 0 },
};

static u8 clients[256]; // client ID per service, 0 = none

static int get_client(u8 svc)
{
    struct answer a;
    u8 t[4] = { 0x01, 0x01, 0x00, svc };
    if (clients[svc])
        return RC_OK;
    int rc = ask(SVC_CTL, 0, CTL_GET_CLIENT_ID, t, sizeof(t), &a);
    if (rc)
        return rc;
    if (qmi_result("client", &a))
        return RC_QMI;
    u32 l;
    const u8 *v = tlv_find(&a, 0x01, &l);
    if (!v || l < 2u || v[0] != svc || !v[1])
        return RC_QMI;
    clients[svc] = v[1];
    o_begin("client");
    o_kv_s("service", svc_name(svc));
    o_kv_u("id", v[1]);
    o_end();
    return RC_OK;
}

static void release_clients(void)
{
    for (u32 svc = 1; svc < 256u; svc++) {
        if (!clients[svc])
            continue;
        struct answer a;
        u8 t[5] = { 0x01, 0x02, 0x00, (u8)svc, clients[svc] };
        int rc = ask(SVC_CTL, 0, CTL_RELEASE_CLIENT_ID, t, sizeof(t), &a);
        o_begin("release");
        o_kv_s("service", svc_name(svc));
        o_kv_u("id", clients[svc]);
        o_kv_s("result", rc ? "no_answer" : qmi_result("release", &a) ? "failure" : "ok");
        o_end();
        clients[svc] = 0;
    }
}

// WDS profile list (3GPP), the settings of each profile and the default profile number.
static int run_profiles(void)
{
    struct answer a;
    static const u8 list_req[] = { 0x10, 0x01, 0x00, 0x00 };       // profile type 3GPP
    static const u8 default_req[] = { 0x01, 0x02, 0x00, 0x00, 0x00 }; // 3GPP, embedded family
    u8 idx[24];
    u32 n = 0, l, i;
    int rc = get_client(SVC_WDS);
    if (rc)
        return rc;
    rc = ask(SVC_WDS, clients[SVC_WDS], WDS_GET_PROFILE_LIST, list_req, sizeof(list_req), &a);
    if (rc)
        return rc;
    if (qmi_result("profiles", &a))
        return RC_QMI;
    const u8 *v = tlv_find(&a, 0x01, &l);
    if (!v || l < 1u)
        return RC_QMI;
    u32 count = v[0], off = 1;
    o_begin("profiles");
    o_kv_u("count", count);
    o_end();
    for (i = 0; i < count && off + 3u <= l; i++) {
        u32 nl = v[off + 2];
        if (off + 3u + nl > l)
            return RC_QMI;
        o_begin("profile");
        o_kv_u("type", v[off]);
        o_kv_u("index", v[off + 1]);
        o_word("name", v + off + 3, nl);
        o_end();
        if (v[off] == 0 && n < sizeof(idx))
            idx[n++] = v[off + 1];
        off += 3u + nl;
    }
    for (i = 0; i < n; i++) {
        u8 req[5] = { 0x01, 0x02, 0x00, 0x00, idx[i] };
        rc = ask(SVC_WDS, clients[SVC_WDS], WDS_GET_PROFILE_SETTINGS, req, sizeof(req), &a);
        if (rc)
            return rc;
        if (qmi_result("profile_settings", &a))
            continue;
        o_begin("profile_settings");
        o_kv_u("index", idx[i]);
        o_end();
        show_settings("profile_settings", &a, 0);
    }
    rc = ask(SVC_WDS, clients[SVC_WDS], WDS_GET_DEFAULT_PROFILE, default_req, sizeof(default_req), &a);
    if (rc)
        return rc;
    if (!qmi_result("default_profile", &a) && (v = tlv_find(&a, 0x01, &l)) != 0 && l >= 1u) {
        o_begin("default_profile");
        o_kv_u("index", v[0]);
        o_end();
    }
    return RC_OK;
}

static int channel_allowed(const char *name)
{
    for (u32 i = 0; i < COUNT(QMUX_CHANNELS); i++)
        if (str_eq(name, QMUX_CHANNELS[i]))
            return 1;
    return 0;
}

static const char *const WORDS[] = { "ok", "ok", "usage", "open_failed", "layout",
                                     "channel_not_open", "desync", "no_answer", "refused",
                                     "no_room", "qmi_failure" };
static const char *dev_path;     // -d: a character device instead of shared memory
static int chan_explicit;        // -c given

// The kernel's QMUX driver (CONFIG_Q20_MODEM) adopts a control channel when its /dev/smdcntlN is
// opened and from then on reads the modem's FIFO itself: the /dev/mem transport would race it (both
// move the same indices). So when /proc/q20_modem or any /dev/smdcntlN exists, /dev/mem is refused
// and /dev/smdcntl0 (DATA5_CNTL) is the default. Presence is checked with access(), never open().
#ifdef QMI_QUERY_HOST
static const char *kroot = ""; // host test only (--kroot): a folder standing for "/"
#define DEV_SCHEME "unix:"
#else
#define kroot ""
#define DEV_SCHEME ""
#endif
static char kbuf[200], default_dev[200];

static const char *kpath(const char *scheme, const char *a, const char *b)
{
    const char *parts[4] = { scheme, kroot, a, b };
    u32 n = 0;
    for (int i = 0; i < 4; i++)
        for (const char *t = parts[i]; t && *t && n + 1u < sizeof(kbuf); t++)
            kbuf[n++] = *t;
    kbuf[n] = 0;
    return kbuf;
}

static int kernel_owns_channels(void)
{
    if (sys_present(kpath("", "/proc/q20_modem", 0)))
        return 1;
    for (int i = 0; i < 10; i++) {
        char d[2] = { (char)('0' + i), 0 };
        if (sys_present(kpath("", "/dev/smdcntl", d)))
            return 1;
    }
    return 0;
}

// 0, or a result: the device chosen instead of /dev/mem, or /dev/mem refused.
static int choose_transport(void)
{
    if (dev_path || !kernel_owns_channels())
        return 0;
    if (chan_explicit || !sys_present(kpath("", "/dev/smdcntl0", 0)))
        return result(RC_REFUSED, "kernel_owns_channel");
    const char *d = kpath(DEV_SCHEME, "/dev/smdcntl0", 0);
    u32 n = 0;
    for (; d[n] && n + 1u < sizeof(default_dev); n++)
        default_dev[n] = d[n];
    default_dev[n] = 0;
    dev_path = default_dev;
    o_begin("port");
    o_kv_s("transport", "device");
    o_kv_s("reason", "kernel_owns_channel");
    o_end();
    return 0;
}
static u32 run_start;

static void close_port(void)
{
    if (dev_fd >= 0)
        sys_close(dev_fd);
    dev_fd = -1;
    unmap_all();
}

// Opens the channel (shared memory with every check of rc 3-6, or the device), and reads and
// counts the packets already waiting. RC_OK or a result line already printed.
static int open_port(const char *chname)
{
    int rc = choose_transport();
    if (rc)
        return rc;
    if (dev_path) {
        dev_fd = sys_open_dev(dev_path);
        if (dev_fd < 0)
            return result(RC_OPEN, "device_open_failed");
        o_begin("port");
        o_kv_s("device", dev_path);
        o_end();
    } else {
        rc = map_all(1);
        if (rc) {
            close_port();
            return result(rc, "open_failed");
        }
        if (!layout_ok()) {
            close_port();
            return result(RC_LAYOUT, "smem_not_recognised");
        }
        int f = find_channel(chname, &cur);
        if (f) {
            close_port();
            return result(RC_LAYOUT, f > 0 ? "channel_not_found" : "channel_not_as_expected");
        }
        print_channel(chname, &cur);
        if (!is_packet_channel(&cur)) {
            close_port();
            return result(RC_LAYOUT, "channel_not_packet");
        }
        if (rd32(cur.send + HALF_STATE) != SS_OPENED || rd32(cur.recv + HALF_STATE) != SS_OPENED) {
            close_port();
            return result(RC_STATE, "channel_not_open");
        }
        if (!indexes_ok()) {
            close_port();
            return result(RC_DESYNC, "indexes_out_of_range");
        }
    }
    // Packets left from before: read and counted, never printed.
    u32 stale = 0;
    run_start = now_ms();
    for (;;) {
        u32 len;
        int r = pkt_read(pkt, sizeof(pkt), &len);
        if (r < 0) {
            close_port();
            return result(RC_DESYNC, "desync_before_first_question");
        }
        if (r > 0 || ++stale >= MAX_STALE)
            break;
    }
    o_begin("stale");
    o_kv_u("packets", stale);
    o_kv_u("skipped_bytes", bytes_skipped);
    o_end();
    return RC_OK;
}

static int cmd_query(const char *chname, const struct item **list, u32 n)
{
    const char *const *words = WORDS;
    int rc = open_port(chname);
    if (rc)
        return rc;
    u32 start = run_start;
    rc = RC_OK;
    for (u32 i = 0; i < n && rc != RC_DESYNC; i++) {
        const struct item *it = list[i];
        struct answer a;
        int r = RC_OK;
        if (now_ms() - start > RUN_MS_MAX) {
            rc = RC_NO_ANSWER;
            break;
        }
        if (it->custom) {
            r = it->custom();
            goto done;
        }
        if (it->svc != SVC_CTL)
            r = get_client(it->svc);
        if (!r)
            r = ask(it->svc, it->svc == SVC_CTL ? 0 : clients[it->svc], it->msg, it->tlvs, it->tlv_len, &a);
        if (!r) {
            r = qmi_result(it->name, &a);
            if (!r && it->show(&a)) {
                print_tlv_list(it->name, &a);
                r = RC_QMI;
            }
        }
    done:
        if (r) {
            o_begin(it->name);
            o_kv_s("outcome", words[r < (int)COUNT(WORDS) ? r : 1]);
            o_end();
            if (!rc || r == RC_DESYNC)
                rc = r;
        }
    }
    if (rc != RC_DESYNC)
        release_clients();
    o_begin("counts");
    o_kv_u("skipped_packets", packets_skipped);
    o_kv_u("skipped_bytes", bytes_skipped);
    o_end();
    if (dev_fd < 0)
        print_channel(chname, &cur);
    close_port();
    return result(rc, words[rc < (int)COUNT(WORDS) ? rc : 1]);
}

// ---------------------------------------------------------------------------------------------
// data: start or bind a data call, write its settings to a file, set up the interface, keep it

#define PCSCF_MAX 6         // addresses of each family kept (the modem's lists hold at most 6)
#define PCSCF_NAMES_MAX 4   // P-CSCF domain names kept
#define PCSCF_NAME_LEN 253  // the longest domain name (RFC 1035)

struct call {
    u32 ipv4, mask4, gw4, dns4[2];
    u8 ipv6[16], prefix6, gw6[16], dns6[2][16];
    int has6, has_gw6, ndns6;
    u32 mtu, family, profile;
    char apn[64];
    // P-CSCF of the call (runtime settings 0x23 IPv4 list, 0x2E IPv6 list, 0x24 domain names):
    // written to the settings file of data -I only, never printed.
    u32 pcscf4[PCSCF_MAX], npcscf4, npcscf6, npcscf_names;
    u8 pcscf6[PCSCF_MAX][16];
    char pcscf_name[PCSCF_NAMES_MAX][PCSCF_NAME_LEN + 1];
};

static char ebuf[3072];
static u32 elen;

static void e_s(const char *t)
{
    while (*t && elen + 1u < sizeof(ebuf))
        ebuf[elen++] = *t++;
}

static void e_u(u32 v)
{
    char t[12];
    int n = 0;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n && elen + 1u < sizeof(ebuf))
        ebuf[elen++] = t[--n];
}

static void e_ip4(u32 v)
{
    for (int i = 3; i >= 0; i--) {
        e_u((v >> (8 * i)) & 255u);
        if (i)
            e_s(".");
    }
}

static void e_ip6(const u8 *v)
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i += 2) {
        char t[6];
        u32 w = (u32)v[i] << 8 | v[i + 1], k = 0;
        int started = 0;
        for (int sh = 12; sh >= 0; sh -= 4) {
            u32 d = (w >> sh) & 15u;
            if (d || started || sh == 0) {
                t[k++] = hex[d];
                started = 1;
            }
        }
        t[k] = 0;
        e_s(t);
        if (i < 14)
            e_s(":");
    }
}

static void parse_call(const struct answer *a, struct call *c)
{
    u32 l, i;
    const u8 *v;
    memset(c, 0, sizeof(*c));
    if ((v = tlv_find(a, 0x1E, &l)) != 0 && l >= 4u)
        c->ipv4 = le32(v);
    if ((v = tlv_find(a, 0x21, &l)) != 0 && l >= 4u)
        c->mask4 = le32(v);
    if ((v = tlv_find(a, 0x20, &l)) != 0 && l >= 4u)
        c->gw4 = le32(v);
    if ((v = tlv_find(a, 0x15, &l)) != 0 && l >= 4u)
        c->dns4[0] = le32(v);
    if ((v = tlv_find(a, 0x16, &l)) != 0 && l >= 4u)
        c->dns4[1] = le32(v);
    if ((v = tlv_find(a, 0x25, &l)) != 0 && l >= 17u) {
        memcpy(c->ipv6, v, 16);
        c->prefix6 = v[16];
        c->has6 = 1;
    }
    if ((v = tlv_find(a, 0x26, &l)) != 0 && l >= 16u) {
        memcpy(c->gw6, v, 16);
        c->has_gw6 = 1;
    }
    if ((v = tlv_find(a, 0x27, &l)) != 0 && l >= 16u)
        memcpy(c->dns6[c->ndns6++], v, 16);
    if ((v = tlv_find(a, 0x28, &l)) != 0 && l >= 16u)
        memcpy(c->dns6[c->ndns6++], v, 16);
    if ((v = tlv_find(a, 0x29, &l)) != 0 && l >= 4u)
        c->mtu = le32(v);
    if ((v = tlv_find(a, 0x2B, &l)) != 0 && l >= 1u)
        c->family = v[0];
    if ((v = tlv_find(a, 0x1F, &l)) != 0 && l >= 2u)
        c->profile = v[1];
    if ((v = tlv_find(a, 0x14, &l)) != 0)
        for (i = 0; i < l && i + 1u < sizeof(c->apn) && v[i] > ' ' && v[i] < 0x7F; i++)
            c->apn[i] = (char)v[i];
    // P-CSCF lists (Qualcomm's WDS definition, wds_get_runtime_settings_resp_msg_v01): each a count
    // byte, then IPv4 addresses as u32 little endian (0x23), IPv6 addresses of 16 bytes (0x2E),
    // domain names as a u16 length and the name (0x24). A list cut short is read as far as it goes.
    if ((v = tlv_find(a, 0x23, &l)) != 0 && l >= 1u)
        for (i = 0; i < v[0] && 1u + 4u * (i + 1u) <= l && c->npcscf4 < PCSCF_MAX; i++)
            if (le32(v + 1 + 4u * i))
                c->pcscf4[c->npcscf4++] = le32(v + 1 + 4u * i);
    if ((v = tlv_find(a, 0x2E, &l)) != 0 && l >= 1u)
        for (i = 0; i < v[0] && 1u + 16u * (i + 1u) <= l && c->npcscf6 < PCSCF_MAX; i++)
            memcpy(c->pcscf6[c->npcscf6++], v + 1 + 16u * i, 16);
    if ((v = tlv_find(a, 0x24, &l)) != 0 && l >= 1u) {
        u32 off = 1;
        for (i = 0; i < v[0] && off + 2u <= l; i++) {
            u32 n = le16(v + off), k, ok = n > 0 && n <= PCSCF_NAME_LEN && off + 2u + n <= l;
            // A name goes into the file only as letters, digits, '.' and '-': nothing else can
            // reach a line of it.
            for (k = 0; ok && k < n; k++) {
                u8 ch = v[off + 2u + k];
                ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' ||
                     ch == '-';
            }
            if (ok && c->npcscf_names < PCSCF_NAMES_MAX) {
                memcpy(c->pcscf_name[c->npcscf_names], v + off + 2u, n);
                c->pcscf_name[c->npcscf_names++][n] = 0;
            }
            off += 2u + n;
        }
    }
}

// Writes the P-CSCF lists of data -I to the settings file (comma-separated, maybe empty).
static void e_pcscf(const struct call *c)
{
    e_s("\nPCSCF4=");
    for (u32 i = 0; i < c->npcscf4; i++) {
        if (i)
            e_s(",");
        e_ip4(c->pcscf4[i]);
    }
    e_s("\nPCSCF6=");
    for (u32 i = 0; i < c->npcscf6; i++) {
        if (i)
            e_s(",");
        e_ip6(c->pcscf6[i]);
    }
    e_s("\nPCSCF_FQDN=");
    for (u32 i = 0; i < c->npcscf_names; i++) {
        if (i)
            e_s(",");
        e_s(c->pcscf_name[i]);
    }
}

static int env_pcscf; // data -I: the settings file carries the P-CSCF lines

// The settings file: KEY=value lines with the real addresses, for the interface set-up and the
// Android side. Written to <path>.tmp, then renamed. Never printed.
static void write_env(const char *path, const char *state, const char *port, const char *iface,
                      const char *mode, const struct call *c)
{
    int up = c && state[0] == 'u';
    elen = 0;
    e_s("STATE=");
    e_s(state);
    e_s("\nPORT=");
    e_s(port);
    e_s("\nIFACE=");
    e_s(iface ? iface : "");
    e_s("\nMODE=");
    e_s(mode);
    if (up) {
        e_s("\nPROFILE=");
        e_u(c->profile);
        e_s("\nAPN=");
        e_s(c->apn);
        e_s("\nFAMILY=");
        e_u(c->family);
        e_s("\nMTU=");
        e_u(c->mtu);
        if (c->ipv4) {
            e_s("\nIPV4=");
            e_ip4(c->ipv4);
            e_s("\nPREFIX4=");
            e_u(prefix_of(c->mask4));
            e_s("\nGATEWAY4=");
            if (c->gw4)
                e_ip4(c->gw4);
            e_s("\nDNS4=");
            for (int i = 0; i < 2; i++)
                if (c->dns4[i]) {
                    if (i && c->dns4[0])
                        e_s(",");
                    e_ip4(c->dns4[i]);
                }
        }
        if (c->has6) {
            e_s("\nIPV6=");
            e_ip6(c->ipv6);
            e_s("\nPREFIX6=");
            e_u(c->prefix6);
            e_s("\nGATEWAY6=");
            if (c->has_gw6)
                e_ip6(c->gw6);
            e_s("\nDNS6=");
            for (int i = 0; i < c->ndns6; i++) {
                if (i)
                    e_s(",");
                e_ip6(c->dns6[i]);
            }
        }
        if (env_pcscf)
            e_pcscf(c);
    }
    e_s("\nUPDATED=");
    e_u(now_ms() / 1000u);
    e_s("\n");
    static char tmp[160];
    u32 n = 0;
    for (const char *t = path; *t && n + 5u < sizeof(tmp); t++)
        tmp[n++] = *t;
    tmp[n] = 0;
    e_s("");
    const char *suffix = ".tmp";
    for (int i = 0; suffix[i]; i++)
        tmp[n++] = suffix[i];
    tmp[n] = 0;
    long fd = sys_create_excl(tmp);
    int ok = fd >= 0 && sys_write(fd, ebuf, elen) == (long)elen;
    if (fd >= 0)
        sys_close(fd);
    if (ok)
        ok = sys_rename(tmp, path) == 0;
    o_begin("data");
    o_kv_s("env", ok ? "written" : "write_failed");
    o_kv_s("state", state);
    o_end();
}

#ifndef QMI_QUERY_HOST
// The rmnet interface: link protocol (msm_rmnet.h), IPv4 address and mask, IPv6 address, MTU,
// up or down, through the classic ioctls. Routing and DNS are left to Android.
struct k_ifreq {
    char name[16];
    union {
        struct {
            u16 family, port;
            u32 addr;
            u8 zero[8];
        } in;
        int value;
        short flags;
    } u;
};
struct k_in6_ifreq {
    u8 addr[16];
    u32 prefixlen;
    int ifindex;
};
#define SIOCGIFFLAGS 0x8913
#define SIOCSIFFLAGS 0x8914
#define SIOCSIFADDR 0x8916
#define SIOCSIFNETMASK 0x891C
#define SIOCSIFMTU 0x8922
#define SIOCGIFINDEX 0x8933
#define RMNET_IOCTL_SET_LLP_ETHERNET 0x89F1
#define RMNET_IOCTL_SET_LLP_IP 0x89F2
#define RMNET_IOCTL_SET_QOS_ENABLE 0x89F4
#define RMNET_IOCTL_SET_QOS_DISABLE 0x89F5

static u32 be32(u32 v) { return v >> 24 | (v >> 8 & 0xFF00u) | (v << 8 & 0xFF0000u) | v << 24; }

static void ifr_init(struct k_ifreq *r, const char *iface)
{
    memset(r, 0, sizeof(*r));
    for (int i = 0; i < 15 && iface[i]; i++)
        r->name[i] = iface[i];
}

static void log_ioctl(const char *what, long r)
{
    o_begin("iface");
    o_kv_s("step", what);
    if (r < 0)
        o_kv_u("errno", (u32)-r);
    else
        o_kv_s("result", "ok");
    o_end();
}

static void iface_set(const char *iface, int llp, int up, const struct call *c)
{
    struct k_ifreq r;
    long s4 = sys_socket(2, 2), s6;
    if (s4 < 0) {
        log_ioctl("socket", s4);
        return;
    }
    if (!up) {
        ifr_init(&r, iface);
        if (sys_ioctl(s4, SIOCGIFFLAGS, &r) >= 0) {
            r.u.flags = (short)(r.u.flags & ~1);
            log_ioctl("down", sys_ioctl(s4, SIOCSIFFLAGS, &r));
        }
        sys_close(s4);
        return;
    }
    if (llp & 3) {
        ifr_init(&r, iface);
        log_ioctl((llp & 3) == 2 ? "llp_ip" : "llp_ethernet",
                  sys_ioctl(s4, (llp & 3) == 2 ? RMNET_IOCTL_SET_LLP_IP : RMNET_IOCTL_SET_LLP_ETHERNET, &r));
        ifr_init(&r, iface);
        log_ioctl(llp & 0x10 ? "qos_header_on" : "qos_header_off",
                  sys_ioctl(s4, llp & 0x10 ? RMNET_IOCTL_SET_QOS_ENABLE : RMNET_IOCTL_SET_QOS_DISABLE, &r));
    }
    if (c->ipv4) {
        ifr_init(&r, iface);
        r.u.in.family = 2;
        r.u.in.addr = be32(c->ipv4);
        log_ioctl("ipv4_address", sys_ioctl(s4, SIOCSIFADDR, &r));
        ifr_init(&r, iface);
        r.u.in.family = 2;
        r.u.in.addr = be32(c->mask4 ? c->mask4 : 0xFFFFFFFFu);
        log_ioctl("ipv4_netmask", sys_ioctl(s4, SIOCSIFNETMASK, &r));
    }
    if (c->mtu >= 576u && c->mtu <= 2000u) {
        ifr_init(&r, iface);
        r.u.value = (int)c->mtu;
        log_ioctl("mtu", sys_ioctl(s4, SIOCSIFMTU, &r));
    }
    ifr_init(&r, iface);
    long g = sys_ioctl(s4, SIOCGIFFLAGS, &r);
    if (g >= 0) {
        r.u.flags = (short)(r.u.flags | 1);
        g = sys_ioctl(s4, SIOCSIFFLAGS, &r);
    }
    log_ioctl("up", g);
    if (c->has6) {
        ifr_init(&r, iface);
        long gi = sys_ioctl(s4, SIOCGIFINDEX, &r);
        s6 = sys_socket(10, 2);
        if (gi >= 0 && s6 >= 0) {
            struct k_in6_ifreq r6;
            memcpy(r6.addr, c->ipv6, 16);
            r6.prefixlen = c->prefix6 ? c->prefix6 : 64u;
            r6.ifindex = r.u.value;
            log_ioctl("ipv6_address", sys_ioctl(s6, SIOCSIFADDR, &r6));
        } else {
            log_ioctl("ipv6_socket", gi < 0 ? gi : s6);
        }
        if (s6 >= 0)
            sys_close(s6);
    }
    sys_close(s4);
}
#else
static void iface_set(const char *iface, int llp, int up, const struct call *c)
{
    (void)iface;
    (void)c;
    o_begin("iface");
    o_kv_s("step", "skipped_host");
    o_kv_u("llp", (u32)llp);
    o_kv_u("up", (u32)up);
    o_end();
}
#endif

// The 3GPP profile whose APN is apn, or -1; -2 when the list cannot be read, or (strict) when the
// list is longer than this reads or a profile's settings cannot be read. Read only. Prints the
// profiles it looked at, masked.
static int find_profile(const char *apn, int strict)
{
    struct answer a;
    static const u8 list_req[] = { 0x10, 0x01, 0x00, 0x00 };
    u8 idx[24];
    u32 n = 0, l, i, off = 1;
    if (ask(SVC_WDS, clients[SVC_WDS], WDS_GET_PROFILE_LIST, list_req, sizeof(list_req), &a) ||
        qmi_result("profiles", &a))
        return -2;
    const u8 *v = tlv_find(&a, 0x01, &l);
    if (!v || l < 1u)
        return -2;
    for (i = 0; i < v[0] && off + 3u <= l && n < sizeof(idx); i++) {
        if (v[off] == 0)
            idx[n++] = v[off + 1];
        off += 3u + v[off + 2];
    }
    if (strict && i < v[0])
        return -2;
    for (i = 0; i < n; i++) {
        u8 req[5] = { 0x01, 0x02, 0x00, 0x00, idx[i] };
        if (ask(SVC_WDS, clients[SVC_WDS], WDS_GET_PROFILE_SETTINGS, req, sizeof(req), &a) ||
            qmi_result("profile_settings", &a)) {
            if (strict)
                return -2;
            continue;
        }
        const u8 *p = tlv_find(&a, 0x14, &l);
        u32 k = 0;
        while (p && k < l && apn[k] && (p[k] | 0x20) == (apn[k] | 0x20))
            k++;
        int match = p && k == l && !apn[k];
        o_begin("data");
        o_kv_u("profile", idx[i]);
        if (p)
            o_word("apn", p, l);
        o_kv_s("match", match ? "yes" : "no");
        o_end();
        if (match)
            return idx[i];
    }
    return -1;
}

static u8 pkt_status(void)
{
    struct answer a;
    u32 l;
    const u8 *v;
    if (ask(SVC_WDS, clients[SVC_WDS], WDS_GET_PKT_SRVC_STATUS, 0, 0, &a) || qmi_result("pkt", &a) ||
        !(v = tlv_find(&a, 0x01, &l)) || l < 1u)
        return 0;
    return v[0];
}

// An APN name for -a: 1-100 characters, letters, digits, '.' and '-' (3GPP TS 23.003 labels).
#define APN_MAX 100u
static int apn_ok(const char *p)
{
    u32 k = 0;
    for (; p[k]; k++) {
        char c = p[k];
        if (k >= APN_MAX || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                              c == '.' || c == '-'))
            return 0;
    }
    return k > 0;
}

// data -I: a non-persistent 3GPP profile for the IMS call, as stock BB10 makes one for its IMS PDN
// (WDS create profile with profile type 3GPP and persistent = 0, then modify profile with the PDP
// type, the APN, the P-CSCF address request via PCO and the IM CN flag; TLV numbers of libqmi's WDS
// definition, 0x8F of Qualcomm's). The network then gives the P-CSCF in the PCO of the call. The
// modem drops the profile at its next start; the profile is deleted at the end of the run. Returns
// its index, or -1 (a line printed; nothing left behind).
static int ims_profile_create(const char *apn, u32 family)
{
    struct answer a;
    static const u8 create[] = { 0x01, 0x01, 0x00, 0x00,   // profile type 3GPP
                                 0x8F, 0x01, 0x00, 0x00 }; // persistent: no
    u8 t[5 + 4 + 3 + APN_MAX + 4 + 4];
    u32 n = 0, k = 0, l;
    const u8 *v;
    if (ask(SVC_WDS, clients[SVC_WDS], IMS_WDS_CREATE_PROFILE, create, sizeof(create), &a) ||
        qmi_result("ims_profile", &a) || !(v = tlv_find(&a, 0x01, &l)) || l < 2u || v[0] != 0x00) {
        o_begin("data ims_profile=create_failed");
        o_end();
        return -1;
    }
    u8 idx = v[1];
    o_begin("data ims_profile=created");
    o_kv_u("index", idx);
    o_kv_s("persistent", "no");
    o_end();
    while (apn[k] && k < APN_MAX)
        k++;
    t[n++] = 0x01; // the profile: 3GPP, index
    t[n++] = 2;
    t[n++] = 0;
    t[n++] = 0x00;
    t[n++] = idx;
    t[n++] = 0x11; // PDP type: IPv4 (0), IPv6 (2), IPv4v6 (3)
    t[n++] = 1;
    t[n++] = 0;
    t[n++] = family == 4u ? 0x00 : family == 6u ? 0x02 : 0x03;
    t[n++] = 0x14; // APN name
    t[n++] = (u8)k;
    t[n++] = 0;
    for (u32 i = 0; i < k; i++)
        t[n++] = (u8)apn[i];
    t[n++] = 0x1F; // P-CSCF address request via PCO: yes
    t[n++] = 1;
    t[n++] = 0;
    t[n++] = 0x01;
    t[n++] = 0x22; // IM CN flag: yes
    t[n++] = 1;
    t[n++] = 0;
    t[n++] = 0x01;
    int rc = ask(SVC_WDS, clients[SVC_WDS], IMS_WDS_MODIFY_PROFILE, t, n, &a);
    if (!rc)
        rc = qmi_result("ims_profile", &a);
    o_begin("data ims_profile=");
    o_s(rc ? "modify_failed" : "set");
    o_kv_u("index", idx);
    o_kv_s("pdp", family == 4u ? "ipv4" : family == 6u ? "ipv6" : "ipv4v6");
    o_kv_s("pcscf_by_pco", "yes");
    o_kv_s("imcn", "yes");
    o_end();
    if (rc) {
        u8 d[5] = { 0x01, 0x02, 0x00, 0x00, idx };
        int r = rc == RC_DESYNC ? rc : ask(SVC_WDS, clients[SVC_WDS], IMS_WDS_DELETE_PROFILE, d, sizeof(d), &a);
        o_begin("data ims_profile=deleted");
        o_kv_s("result", r ? "no_answer" : qmi_result("ims_profile", &a) ? "failure" : "ok");
        o_end();
        return -1;
    }
    return idx;
}

// Start the call with a 3GPP profile index, or with the APN name alone when profile < 0 (the
// modem then takes the other settings from its defaults). 0 started (handle set), 1 already up
// on this port (no effect), else rc.
static int start_call(int profile, const char *apn, u32 family, u32 *handle)
{
    struct answer a;
    u8 t[4 + 3 + APN_MAX];
    u32 n = 0, l, k = 0;
    const u8 *v;
    if (profile >= 0) {
        t[n++] = 0x31; // 3GPP profile index
        t[n++] = 1;
        t[n++] = 0;
        t[n++] = (u8)profile;
    } else {
        while (apn[k] && k < APN_MAX)
            k++;
        t[n++] = 0x14; // APN name
        t[n++] = (u8)k;
        t[n++] = 0;
        for (u32 i = 0; i < k; i++)
            t[n++] = (u8)apn[i];
    }
    if (family) {
        t[n++] = 0x19; // IP family preference
        t[n++] = 1;
        t[n++] = 0;
        t[n++] = (u8)family;
    }
    int rc = ask(SVC_WDS, clients[SVC_WDS], DATA_WDS_START_NETWORK, t, n, &a);
    if (rc)
        return rc;
    v = tlv_find(&a, 0x02, &l);
    if (v && l >= 4u && le16(v) && le16(v + 2) == 0x001Au) {
        o_begin("data start=no_effect");
        o_end();
        return 1;
    }
    if (qmi_result("start", &a)) {
        o_begin("data start=failed");
        if ((v = tlv_find(&a, 0x10, &l)) != 0 && l >= 2u)
            o_kv_u("call_end_reason", le16(v));
        if ((v = tlv_find(&a, 0x11, &l)) != 0 && l >= 4u) {
            o_kv_u("verbose_type", le16(v));
            o_kv_u("verbose_reason", le16(v + 2));
        }
        o_end();
        return RC_QMI;
    }
    if ((v = tlv_find(&a, 0x01, &l)) == 0 || l < 4u)
        return RC_QMI;
    *handle = le32(v);
    o_begin("data start=ok");
    o_end();
    return 0;
}

static int read_call(struct call *c)
{
    struct answer a;
    if (ask(SVC_WDS, clients[SVC_WDS], WDS_GET_RUNTIME_SETTINGS, RUNTIME_MASK, sizeof(RUNTIME_MASK), &a) ||
        qmi_result("runtime", &a))
        return RC_QMI;
    show_settings("runtime", &a, 1);
    parse_call(&a, c);
    return RC_OK;
}

// Link protocol the modem uses on this port: 1 802.3, 2 raw IP, 0 unknown; plus 0x10 when the
// modem expects the 6-byte QMI QoS header on every uplink packet.
static int modem_llp(void)
{
    struct answer a;
    u32 l;
    const u8 *v;
    if (get_client(SVC_WDA) ||
        ask(SVC_WDA, clients[SVC_WDA], WDA_GET_DATA_FORMAT, 0, 0, &a) || qmi_result("dataformat", &a))
        return 0;
    show_dataformat(&a);
    int qos = (v = tlv_find(&a, 0x10, &l)) != 0 && l >= 1u && v[0] ? 0x10 : 0;
    v = tlv_find(&a, 0x11, &l);
    return (v && l >= 4u && (le32(v) == 1u || le32(v) == 2u) ? (int)le32(v) : 0) | qos;
}

struct data_opts {
    const char *chname, *apn, *iface, *env;
    int profile, sync, llp; // llp: -1 auto from the modem, 0 leave, 1 ethernet, 2 raw IP
    u32 family, hold_s, poll_s;
    int ims; // -I: the call on a non-persistent IMS profile made for this run
};

static int cmd_data(const struct data_opts *o)
{
    struct call c;
    u32 handle = 0, last_poll = 0, backoff = 5, next_try = 0;
    int started = 0, rc, llp = o->llp, ims_profile = -1;
    u8 status = 0;
    const char *port, *word = 0;
    static char stop[168];
    u32 n = 0;
    for (const char *t = o->env; *t && n + 6u < sizeof(stop); t++)
        stop[n++] = *t;
    for (const char *t = ".stop"; *t; t++)
        stop[n++] = *t;
    stop[n] = 0;

    rc = open_port(o->chname);
    if (rc)
        return rc;
    port = dev_path ? dev_path : o->chname;
    data_mode = 1;
    quiet_skips = 1;
    if (o->sync) {
        struct answer a;
        rc = ask(SVC_CTL, 0, DATA_CTL_SYNC, 0, 0, &a);
        o_begin("data sync");
        o_kv_s("result", rc ? "no_answer" : qmi_result("sync", &a) ? "failure" : "ok");
        o_end();
        if (rc)
            goto out;
        sleep_ms(500);
    }
    rc = get_client(SVC_WDS);
    if (rc)
        goto out;
    int profile = o->profile;
    if (o->ims) {
        // Nothing is changed when a call is up on this port already (it is not this run's), or
        // when a stored profile has the APN: such a profile is never used or changed. WDS get
        // profile settings does not say whether a profile is persistent, so each one counts as
        // stored (a profile a killed run left also counts until the modem's next start).
        if (pkt_status() == 2) {
            o_begin("data ims_profile=refused reason=call_up_on_port");
            o_end();
            rc = RC_REFUSED;
            word = "call_already_up";
            goto out;
        }
        int found = find_profile(o->apn, 1);
        if (found != -1) {
            o_begin("data ims_profile=refused");
            if (found >= 0)
                o_kv_u("stored_profile", (u32)found);
            else
                o_kv_s("reason", "profiles_unreadable");
            o_end();
            rc = found >= 0 ? RC_REFUSED : RC_QMI;
            word = found >= 0 ? "apn_in_stored_profile" : "profiles_unreadable";
            goto out;
        }
        ims_mode = 1;
        ims_profile = ims_profile_create(o->apn, o->family);
        if (ims_profile < 0) {
            rc = RC_QMI;
            word = "ims_profile_failed";
            goto out;
        }
        profile = ims_profile;
        env_pcscf = 1;
    }
    if (o->family) {
        struct answer a;
        u8 t[4] = { 0x01, 0x01, 0x00, (u8)o->family };
        if (!ask(SVC_WDS, clients[SVC_WDS], DATA_WDS_SET_IP_FAMILY, t, sizeof(t), &a))
            qmi_result("ip_family", &a);
    }
    if (profile < 0 && o->apn)
        profile = find_profile(o->apn, 0);
    if (profile < 0 && !o->apn) {
        o_begin("data profile=none");
        o_end();
        rc = RC_QMI;
        goto out;
    }
    o_begin("data");
    if (profile >= 0)
        o_kv_u("use_profile", (u32)profile);
    else
        o_kv_s("use_apn", "name_only"); // no modem profile has this APN: start with the name
    o_end();
    if (llp < 0)
        llp = modem_llp();
    write_env(o->env, "starting", port, o->iface, "none", 0);

    for (;;) {
        u32 now = now_ms();
        if (sys_exists(stop)) {
            o_begin("data stop=file");
            o_end();
            break;
        }
        if (o->hold_s && now - run_start > o->hold_s * 1000u) {
            o_begin("data stop=hold_expired");
            o_end();
            break;
        }
        if (!last_poll || now - last_poll >= o->poll_s * 1000u) {
            u8 st = pkt_status();
            last_poll = now ? now : 1;
            if (st != status) {
                o_begin("data");
                o_kv_s("pkt", name_of(PKT_STATES, COUNT(PKT_STATES), st));
                o_kv_s("was", name_of(PKT_STATES, COUNT(PKT_STATES), status));
                o_kv_u("skipped_packets", packets_skipped);
                o_end();
                if (st == 2 && read_call(&c) != RC_OK) {
                    last_poll = now; // settings not readable yet: try again at the next poll
                    goto drain;
                }
                if (st == 2) {
                    write_env(o->env, "up", port, o->iface, started ? "started" : "bound", &c);
                    if (o->iface)
                        iface_set(o->iface, llp, 1, &c);
                    backoff = 5;
                } else if (status == 2) {
                    write_env(o->env, "down", port, o->iface, started ? "started" : "bound", 0);
                    if (o->iface)
                        iface_set(o->iface, 0, 0, &c);
                    started = 0;
                }
                status = st;
            }
            if (status != 2 && st != 0 && now >= next_try) {
                int r = start_call(profile, o->apn, o->family, &handle);
                if (r == 0) {
                    started = 1;
                    last_poll = 0;
                    continue;
                }
                // Failed, or no effect (the modem says a call is up while the port's status says not,
                // e.g. suspended during a voice call): the next try after the back-off, the status at
                // the next poll. Never back to back.
                next_try = now + backoff * 1000u;
                backoff = backoff < 60u ? backoff * 2u : 60u;
            }
        }
    drain:;
        u32 len;
        int r = pkt_read(pkt, sizeof(pkt), &len);
        if (r < 0) {
            rc = RC_DESYNC;
            break;
        }
        if (r == 0) {
            print_skip(pkt, len);
            continue;
        }
        sleep_ms(100);
    }
    if (rc != RC_DESYNC && started && handle) {
        struct answer a;
        u8 t[7] = { 0x01, 0x04, 0x00, (u8)handle, (u8)(handle >> 8), (u8)(handle >> 16), (u8)(handle >> 24) };
        int r = ask(SVC_WDS, clients[SVC_WDS], DATA_WDS_STOP_NETWORK, t, sizeof(t), &a);
        o_begin("data stop_call");
        o_kv_s("result", r ? "no_answer" : qmi_result("stop", &a) ? "failure" : "ok");
        o_end();
    }
    if (o->iface)
        iface_set(o->iface, 0, 0, &c);
    write_env(o->env, "down", port, o->iface, started ? "started" : "bound", 0);
    if (rc != RC_DESYNC && ims_profile >= 0) {
        // The run's IMS profile goes once its call is stopped (a run killed before this leaves
        // it to the modem's next start, which drops non-persistent profiles).
        struct answer a;
        u8 t[5] = { 0x01, 0x02, 0x00, 0x00, (u8)ims_profile };
        int r = ask(SVC_WDS, clients[SVC_WDS], IMS_WDS_DELETE_PROFILE, t, sizeof(t), &a);
        o_begin("data ims_profile=deleted");
        o_kv_u("index", (u32)ims_profile);
        o_kv_s("result", r ? "no_answer" : qmi_result("ims_profile", &a) ? "failure" : "ok");
        o_end();
    }
out:
    if (rc != RC_DESYNC)
        release_clients();
    o_begin("counts");
    o_kv_u("skipped_packets", packets_skipped);
    o_kv_u("skipped_bytes", bytes_skipped);
    o_end();
    close_port();
    return result(rc, word ? word : WORDS[rc < (int)COUNT(WORDS) ? rc : 1]);
}

// mode: sets the mode preference until the next power cycle (lte: LTE only; auto: GSM, UMTS and
// LTE, as the modem had it), then reads the preference back. Nothing else is set.
static int cmd_mode(const char *chname, u32 pref)
{
    struct answer a;
    int rc = open_port(chname);
    if (rc)
        return rc;
    rc = get_client(SVC_NAS);
    if (!rc) {
        const u8 t[] = { 0x11, 0x02, 0x00, (u8)pref, (u8)(pref >> 8), // mode preference
                         0x17, 0x01, 0x00, 0x00 };                    // until the next power cycle
        mode_mode = 1;
        rc = ask(SVC_NAS, clients[SVC_NAS], MODE_NAS_SET_SYS_SEL_PREF, t, sizeof(t), &a);
        mode_mode = 0;
        if (!rc)
            rc = qmi_result("mode", &a);
        o_begin("mode");
        o_kv_s("set", rc ? "failed" : "ok");
        o_s(" pref=");
        o_hex16(pref);
        o_kv_s("duration", "power_cycle");
        o_end();
        if (!rc && !ask(SVC_NAS, clients[SVC_NAS], NAS_GET_SYS_SEL_PREF, 0, 0, &a) && !qmi_result("syssel", &a))
            show_syssel(&a);
    }
    if (rc != RC_DESYNC)
        release_clients();
    close_port();
    return result(rc, WORDS[rc < (int)COUNT(WORDS) ? rc : 1]);
}

// radio: DMS set operating mode, low power (lpm) or online, then reads the mode back.
static int cmd_radio(const char *chname, u8 mode)
{
    struct answer a;
    int rc = open_port(chname);
    if (rc)
        return rc;
    rc = get_client(SVC_DMS);
    if (!rc) {
        const u8 t[] = { 0x01, 0x01, 0x00, mode };
        radio_mode = 1;
        rc = ask(SVC_DMS, clients[SVC_DMS], RADIO_DMS_SET_OPERATING_MODE, t, sizeof(t), &a);
        radio_mode = 0;
        if (!rc)
            rc = qmi_result("radio", &a);
        o_begin("radio");
        o_kv_s("set", rc ? "failed" : "ok");
        o_kv_s("mode", mode ? "low_power" : "online");
        o_end();
        if (!ask(SVC_DMS, clients[SVC_DMS], DMS_GET_OPERATING_MODE, 0, 0, &a) && !qmi_result("opmode", &a))
            show_opmode(&a);
    }
    if (rc != RC_DESYNC)
        release_clients();
    close_port();
    return result(rc, WORDS[rc < (int)COUNT(WORDS) ? rc : 1]);
}

// watch: NAS get system information every interval_ms, n times; prints the time (ms from the
// start) and the per-technology line only when it differs from the last one printed.
static int cmd_watch(const char *chname, u32 n, u32 interval_ms)
{
    static const u8 st_tlv[3] = { 0x12, 0x13, 0x14 }, info_tlv[3] = { 0x17, 0x18, 0x19 };
    static const char *const rat[3] = { "gsm", "wcdma", "lte" };
    u8 last[3][32];
    u32 last_len[3] = { 0, 0, 0 };
    int rc = open_port(chname);
    if (rc)
        return rc;
    rc = get_client(SVC_NAS);
    u32 t0 = now_ms();
    for (u32 round = 0; !rc && round < n; round++) {
        struct answer a;
        if (round)
            sleep_ms(interval_ms);
        rc = ask(SVC_NAS, clients[SVC_NAS], NAS_GET_SYS_INFO, 0, 0, &a);
        if (rc || qmi_result("sysinfo", &a))
            break;
        for (u32 r = 0; r < 3u; r++) {
            u8 sig[32];
            u32 k = 0, l;
            const u8 *v = tlv_find(&a, st_tlv[r], &l);
            sig[k++] = v ? 1 : 0;
            if (v && l >= 2u) {
                sig[k++] = v[0];
                sig[k++] = v[1];
            }
            const u8 *w = tlv_find(&a, info_tlv[r], &l);
            if (!v && !w) { // technology not reported: remember that, print nothing
                last_len[r] = 1;
                last[r][0] = 0;
                continue;
            }
            if (w && l >= 26u) { // domain, capability, roaming, forbidden, reject, network (no location)
                static const u8 pick[] = { 0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25 };
                for (u32 i = 0; i < sizeof(pick); i++)
                    sig[k++] = w[pick[i]];
            }
            u32 same = k == last_len[r];
            for (u32 i = 0; same && i < k; i++)
                same = sig[i] == last[r][i];
            if (same)
                continue;
            memcpy(last[r], sig, k);
            last_len[r] = k;
            o_begin("watch");
            o_kv_u("ms", now_ms() - t0);
            o_end();
            o_sysinfo_rat(rat[r], &a, st_tlv[r], info_tlv[r]);
        }
    }
    if (rc != RC_DESYNC)
        release_clients();
    close_port();
    return result(rc, WORDS[rc < (int)COUNT(WORDS) ? rc : 1]);
}

static int usage(void)
{
    o_begin("usage channels | query [-c DATAn_CNTL | -d DEV] [-t ms] [ITEM...] | data [-c DATAn_CNTL | -d DEV] (-p N | -a APN [-I]) [-f 4|6] [-i IFACE] [-o ENV] [-l auto|keep|ip|ethernet] [-s] [-H s] [-P s] | mode [-c DATAn_CNTL | -d DEV] lte|auto | radio [-c DATAn_CNTL | -d DEV] lpm|online | watch [-c DATAn_CNTL | -d DEV] [-n N] [-i ms]");
    o_end();
    return result(RC_USAGE, "usage");
}

#ifdef QMI_QUERY_HOST
// Host test only: tries to send a message that is not on the allow-list.
static int cmd_test_refuse(void)
{
    int rc = map_all(1);
    if (!rc && find_channel("DATA5_CNTL", &cur))
        rc = RC_LAYOUT;
    if (rc) {
        unmap_all();
        return result(rc, "open_failed");
    }
    u16 txn;
    rc = qmi_send(SVC_DMS, 1, 0x0025, 0, 0, &txn); // DMS get IDs: not allowed
    unmap_all();
    return result(rc, rc == RC_REFUSED ? "refused" : "sent");
}
#endif

// A device node for -d: /dev/smdcntl<digit(s)>, or any path in the host build.
static int dev_allowed(const char *p)
{
#ifdef QMI_QUERY_HOST
    return *p != 0;
#else
    const char *pre = "/dev/smdcntl";
    while (*pre && *p == *pre) {
        pre++;
        p++;
    }
    if (*pre || !*p)
        return 0;
    for (; *p; p++)
        if (*p < '0' || *p > '9')
            return 0;
    return 1;
#endif
}

// The settings file lives in /data/local/modem (root, its group the Android-side app's): a plain name
// there, nothing else (host test: any absolute path).
static int env_allowed(const char *p)
{
#ifdef QMI_QUERY_HOST
    return p[0] == '/';
#else
    const char *pre = "/data/local/modem/";
    while (*pre && *p == *pre) {
        pre++;
        p++;
    }
    if (*pre || !*p || *p == '.')
        return 0;
    for (; *p; p++)
        if (*p == '/')
            return 0;
    return 1;
#endif
}

static int parse_data(int argc, char **argv, int i)
{
    struct data_opts o = { "DATA5_CNTL", 0, 0, "/data/local/modem/qmi-data.env", -1, 0, -1, 0, 0, 10, 0 };
    u32 v;
    for (; i < argc; i++) {
        const char *a = argv[i], *b = i + 1 < argc ? argv[i + 1] : 0;
        if (str_eq(a, "-s")) {
            o.sync = 1;
            continue;
        }
        if (str_eq(a, "-I")) {
            o.ims = 1;
            continue;
        }
        if (!b)
            return usage();
        i++;
        if (str_eq(a, "-c") && channel_allowed(b)) {
            o.chname = b;
            chan_explicit = 1;
        }
        else if (str_eq(a, "-d") && dev_allowed(b))
            dev_path = b;
        else if (str_eq(a, "-p") && parse_u32(b, &v) && v >= 1u && v <= 24u)
            o.profile = (int)v;
        else if (str_eq(a, "-a") && apn_ok(b))
            o.apn = b;
        else if (str_eq(a, "-f") && (str_eq(b, "4") || str_eq(b, "6")))
            o.family = b[0] - '0';
        else if (str_eq(a, "-i") && b[0] && b[0] != '-')
            o.iface = b;
        else if (str_eq(a, "-o") && env_allowed(b))
            o.env = b;
        else if (str_eq(a, "-l") && (str_eq(b, "auto") || str_eq(b, "keep") || str_eq(b, "ip") || str_eq(b, "ethernet")))
            o.llp = str_eq(b, "auto") ? -1 : str_eq(b, "keep") ? 0 : str_eq(b, "ip") ? 2 : 1;
        else if (str_eq(a, "-H") && parse_u32(b, &v) && v <= 86400u)
            o.hold_s = v;
        else if (str_eq(a, "-P") && parse_u32(b, &v) && v >= 1u && v <= 600u)
            o.poll_s = v;
        else if (str_eq(a, "-t") && parse_u32(b, &wait_ms) && wait_ms >= WAIT_MS_MIN && wait_ms <= WAIT_MS_MAX)
            ;
        else
            return usage();
    }
    if (o.profile < 0 && !o.apn)
        return usage();
    if (o.ims && (o.profile >= 0 || !o.apn)) // -I makes its own profile for the APN of -a
        return usage();
    return cmd_data(&o);
}

static int run(int argc, char **argv)
{
    int i = 1;
#ifdef QMI_QUERY_HOST
    while (i + 1 < argc && (str_eq(argv[i], "--smem") || str_eq(argv[i], "--ipc") || str_eq(argv[i], "--kroot"))) {
        if (str_eq(argv[i], "--smem"))
            smem_path = argv[i + 1];
        else if (str_eq(argv[i], "--ipc"))
            ipc_path = argv[i + 1];
        else
            kroot = argv[i + 1];
        i += 2;
    }
    if (i < argc && str_eq(argv[i], "test-refuse"))
        return cmd_test_refuse();
#endif
    if (i >= argc)
        return usage();
    if (str_eq(argv[i], "channels") && i + 1 == argc)
        return cmd_channels();
    if (str_eq(argv[i], "data"))
        return parse_data(argc, argv, i + 1);
    if (str_eq(argv[i], "radio") || str_eq(argv[i], "watch")) {
        const char *cmd = argv[i], *ch = "DATA5_CNTL";
        u32 n = 150, iv = 200;
        for (i++; i + 1 < argc; i += 2) {
            if (str_eq(argv[i], "-c") && channel_allowed(argv[i + 1])) {
                ch = argv[i + 1];
                chan_explicit = 1;
            } else if (str_eq(argv[i], "-d") && dev_allowed(argv[i + 1])) {
                dev_path = argv[i + 1];
            } else if (str_eq(cmd, "watch") && str_eq(argv[i], "-n") && parse_u32(argv[i + 1], &n) && n >= 1u &&
                       n <= 600u) {
            } else if (str_eq(cmd, "watch") && str_eq(argv[i], "-i") && parse_u32(argv[i + 1], &iv) &&
                       iv >= 100u && iv <= 5000u) {
            } else {
                return usage();
            }
        }
        if (str_eq(cmd, "watch"))
            return i == argc ? cmd_watch(ch, n, iv) : usage();
        if (i + 1 != argc)
            return usage();
        if (str_eq(argv[i], "lpm"))
            return cmd_radio(ch, 0x01);
        if (str_eq(argv[i], "online"))
            return cmd_radio(ch, 0x00);
        return usage();
    }
    if (str_eq(argv[i], "mode")) {
        const char *ch = "DATA5_CNTL";
        for (i++; i + 1 < argc; i += 2) {
            if (str_eq(argv[i], "-c") && channel_allowed(argv[i + 1])) {
                ch = argv[i + 1];
                chan_explicit = 1;
            } else if (str_eq(argv[i], "-d") && dev_allowed(argv[i + 1])) {
                dev_path = argv[i + 1];
            } else {
                return usage();
            }
        }
        if (i + 1 != argc)
            return usage();
        if (str_eq(argv[i], "lte"))
            return cmd_mode(ch, 0x0010u);
        if (str_eq(argv[i], "auto"))
            return cmd_mode(ch, 0x001Cu);
        return usage();
    }
    if (!str_eq(argv[i], "query"))
        return usage();
    const char *chname = "DATA5_CNTL";
    const struct item *list[COUNT(ITEMS)];
    u32 n = 0;
    for (i++; i < argc; i++) {
        if (str_eq(argv[i], "-c") && i + 1 < argc) {
            chname = argv[++i];
            chan_explicit = 1;
            if (!channel_allowed(chname))
                return usage();
        } else if (str_eq(argv[i], "-t") && i + 1 < argc) {
            if (!parse_u32(argv[++i], &wait_ms) || wait_ms < WAIT_MS_MIN || wait_ms > WAIT_MS_MAX)
                return usage();
        } else if (str_eq(argv[i], "-d") && i + 1 < argc) {
            dev_path = argv[++i];
            if (!dev_allowed(dev_path))
                return usage();
        } else {
            u32 k;
            for (k = 0; k < COUNT(ITEMS); k++)
                if (str_eq(argv[i], ITEMS[k].name))
                    break;
            if (k == COUNT(ITEMS) || n == COUNT(ITEMS))
                return usage();
            list[n++] = &ITEMS[k];
        }
    }
    if (!n)
        for (; n < COUNT(ITEMS); n++)
            list[n] = &ITEMS[n];
    return cmd_query(chname, list, n);
}

#ifdef QMI_QUERY_HOST
int main(int argc, char **argv)
{
    int rc = run(argc, argv);
    out_flush();
    return rc;
}
#else
__attribute__((used, noreturn)) void qmi_query_entry(long *sp);

__attribute__((used, noreturn)) void qmi_query_entry(long *sp)
{
    int rc = run((int)sp[0], (char **)(sp + 1));
    out_flush();
    sys_exit(rc);
}

// The kernel starts here with sp pointing at argc, argv[], NULL, envp[].
__attribute__((naked, noreturn, used)) void _start(void)
{
    __asm__ volatile("mov r0, sp\n\t"
                     "bic r1, r0, #7\n\t"
                     "mov sp, r1\n\t"
                     "bl qmi_query_entry\n\t"
                     "1: b 1b\n\t");
}
#endif
