// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// ims-reg: tries one IMS (VoLTE) registration from the phone and reports only the outcome.
//
// It runs on the Android root shell while the IMS packet data call is up: qmi-query's data command
// started it on its own QMUX device and rmnet interface and wrote the call's IPv4 address and DNS
// servers to a settings file (tools/modem-sim/qmi-query.c, write_env). One run:
//   1. Identity. UIM get card status finds the ISIM application; its IMPI (EF 6F02, read
//      transparent), home domain (EF 6F03, read transparent) and first IMPU (EF 6F04, linear fixed:
//      read record 1) are read on it. Without an ISIM, or when its files cannot be read, the IMPI,
//      the temporary IMPU and the home domain are derived from the USIM's IMSI (EF 6F07) and the
//      length of its network code (EF_AD 6FAD) as TS 23.003 says. Kept in memory only. With an
//      ISIM, also its service table (EF_IST 6F07, printed as flags) and its P-CSCF addresses
//      (EF_P-CSCF 6F09, linear fixed: read record 1, 2, ... TS 31.103 4.2.8).
//   2. Uplink. A policy rule "from <IMS address> lookup table 9050" (preference 9050) and in that
//      table a default entry through the IMS interface, through rtnetlink, for the length of the
//      run: Android's own rules would send packets from the IMS address out of the internet
//      interface. Sockets are bound to the IMS address only, not to an interface: the modem
//      delivers the IMS call's downlink on rmnet0.
//   3. P-CSCF, in this order: the P-CSCF the network gave by PCO, which qmi-query data -I writes to
//      the settings file (PCSCF4 addresses as they are, PCSCF_FQDN names by an A question; PCSCF6
//      is counted only, as this program registers over IPv4); the EF_P-CSCF entries (IPv4 as it
//      is, an FQDN by an A question); the home domain by DNS NAPTR, SRV, A (RFC 3263); the 3GPP
//      default domain from the IMSI when the home domain came from the ISIM and differs. Asked of
//      the IMS call's DNS servers. -p skips this.
//   4. REGISTER without protection (TS 24.229 5.1.1.2): Authorization with the IMPI and empty
//      nonce and response, Security-Client (ipsec-3gpp, hmac-sha-1-96 and hmac-md5-96, aes-cbc and
//      null, the two protected ports and SPIs of this run), Supported path and sec-agree, Require
//      and Proxy-Require sec-agree, +sip.instance and the MMTel ICSI in the Contact, Expires.
//      UDP, or TCP when the message is longer than 1300 bytes, when DNS offers only TCP, when the
//      answer is 513, or with -T tcp.
//   5. 401: the nonce is base64(RAND 16 || AUTN 16 [|| server data]) (RFC 3310). UIM authenticate
//      runs it: IMS AKA context on the ISIM, else 3G context on the USIM. A sync failure (AUTS) is
//      answered with auts and an empty password, once. With RES as the password the digest
//      response is computed (RFC 2617, RFC 3310); with CK and IK four ESP transport-mode SAs and
//      their four policies are set up through XFRM netlink (TS 33.203 7.1, keys by Annex H:
//      hmac-md5-96 IK, hmac-sha-1-96 IK || 32 zero bits, aes-cbc CK); then the REGISTER goes
//      again, protected, from the protected client port to the P-CSCF's protected server port,
//      with Security-Verify.
//   6. After the final answer to that REGISTER (or -t seconds): on 200 a de-REGISTER (Expires 0)
//      over the same SAs unless -k; then the policies and SAs, the rule and the table entry this
//      run made are removed, the UIM client is given back and every socket is closed. Also on
//      errors and on SIGINT, SIGTERM, SIGHUP and SIGQUIT. The SAs and policies also carry a hard
//      lifetime (-t plus five minutes) in case the program is killed; -C removes a rule and table
//      entry a killed run left.
//
// Output: one item per line, "IMSR <step> key=value ...", last line "IMSR RESULT rc=<n> <word>".
// Every printed value is a word from this file or a number of at most six digits (a longer
// number prints as '#'). Never printed or written: the IMSI, IMPI, IMPU, home domain, phone
// numbers, DNS names, IP addresses (also those of EF_P-CSCF and the PCO), RAND, AUTN, RES, CK,
// IK, AUTS, nonces, digest values, SPIs, the instance ID and message bodies. SIP answers are reported by
// status code and a word from this file (never the reason phrase); -v adds the names of the
// header fields of each answer (letters and '-' only; anything else prints as "other").
//
// What it may send to the modem (the allow-list below, checked by q_send): CTL get client ID (for
// UIM only), CTL release client ID (its own), UIM get card status, UIM read transparent, UIM read
// record and UIM authenticate. Nothing that writes to the card or changes the modem. -u (USIM
// only) sends no card status and no read record. XFRM: it creates only SAs with the SPIs it chose
// (EEXIST stops it: nothing is replaced) and only policies whose selectors carry the ports it bound,
// and it deletes exactly those, by SPI and by selector. rtnetlink: one rule and one table entry
// (CREATE|EXCL), deleted by preference, source and table, and by table and interface.
//
// With -DIMS_REG_HOST the same file builds for a computer (hosttest/): the QMUX device is a Unix
// datagram socket ("unix:<path>"), the DNS port and the SIP port of address-only P-CSCFs can be
// moved (--dns-port, --sip-port), and the XFRM and rtnetlink requests are written as hex to files
// (--xfrm-log, --rtnl-log) instead of going to a kernel, each answered "done" (or an error with
// --xfrm-fail N, --rtnl-fail N); the interface index is 7.

#ifdef IMS_REG_HOST
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#else
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#ifndef IMS_REG_HOST
#include <linux/fib_rules.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/xfrm.h>
#include <net/if.h>
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

enum {
    RC_OK = 0,
    RC_USAGE = 2,
    RC_SETUP = 3,      // settings file, interface, sockets or the QMUX device
    RC_UIM = 4,        // the card did not give an identity or an answer
    RC_DNS = 5,        // no P-CSCF found
    RC_NO_ANSWER = 6,  // the P-CSCF (or the modem) did not answer in time
    RC_REJECTED = 7,   // a final answer other than 401 or 200
    RC_AKA = 8,        // the card refused the challenge (MAC failure, second sync failure)
    RC_XFRM = 9,       // the SAs or policies could not be set up
    RC_REFUSED = 10,   // a message not on the allow-list (never sent)
    RC_SIGNAL = 11,    // stopped by a signal
    RC_PROTOCOL = 12,  // an answer this program cannot use (no AKA challenge, no usable Security-Server)
};
static const char *const RC_WORDS[] = { "registered", "registered", "usage", "setup_failed", "uim_failed",
                                        "dns_failed", "no_answer", "rejected", "aka_failed", "xfrm_failed",
                                        "refused", "interrupted", "protocol_error" };

// ---------------------------------------------------------------------------------------------
// Output: buffered, one item per line, flushed at each line end. Numbers above 999999 print as '#'.

static char obuf[4096];
static u32 olen;

static void out_flush(void)
{
    u32 done = 0;
    while (done < olen) {
        ssize_t r = write(1, obuf + done, olen - done);
        if (r < 0 && errno == EINTR)
            continue;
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

static void o_hex16(u32 v)
{
    static const char hex[] = "0123456789abcdef";
    o_s("0x");
    for (int s = 12; s >= 0; s -= 4)
        o_c(hex[(v >> s) & 15u]);
}

static void o_begin(const char *what)
{
    o_s("IMSR ");
    o_s(what);
}

static void o_kv_u(const char *k, u32 v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_u(v);
}

static void o_kv_s(const char *k, const char *v)
{
    o_c(' ');
    o_s(k);
    o_c('=');
    o_s(v);
}

static void o_kv_yes(const char *k, int v) { o_kv_s(k, v ? "yes" : "no"); }

static void o_end(void)
{
    o_c('\n');
    out_flush();
}

// ---------------------------------------------------------------------------------------------
// Small helpers

static int str_eq(const char *a, const char *b) { return strcmp(a, b) == 0; }

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// Case-insensitive comparison of a counted string with a C string.
static int ci_eqn(const char *a, size_t n, const char *b)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!b[i] || lower(a[i]) != lower(b[i]))
            return 0;
    return b[i] == 0;
}

static int parse_u32(const char *s, size_t n, u32 *v)
{
    u32 r = 0;
    if (!n || n > 10)
        return 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
        u64 t = (u64)r * 10u + (u32)(s[i] - '0');
        if (t > 0xFFFFFFFFu)
            return 0;
        r = (u32)t;
    }
    *v = r;
    return 1;
}

static int parse_u32z(const char *s, u32 *v) { return parse_u32(s, strlen(s), v); }

// Dotted IPv4 to a number in host order.
static int parse_ipv4(const char *s, size_t n, u32 *out)
{
    u32 v = 0, part = 0;
    int dots = 0, digits = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '.') {
            if (!digits || ++dots > 3)
                return 0;
            v = v << 8 | part;
            part = 0;
            digits = 0;
        } else if (s[i] >= '0' && s[i] <= '9' && digits < 3) {
            part = part * 10u + (u32)(s[i] - '0');
            digits++;
            if (part > 255u)
                return 0;
        } else {
            return 0;
        }
    }
    if (dots != 3 || !digits)
        return 0;
    *out = v << 8 | part;
    return 1;
}

static u32 now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u32)ts.tv_sec * 1000u + (u32)(ts.tv_nsec / 1000000L);
}

static void wipe(void *p, size_t n)
{
    volatile u8 *v = p;
    while (n--)
        *v++ = 0;
}

static int rnd_fd = -1;

static int rnd(void *p, size_t n)
{
    u8 *b = p;
    if (rnd_fd < 0)
        rnd_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    while (n) {
        ssize_t r = rnd_fd < 0 ? -1 : read(rnd_fd, b, n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        b += r;
        n -= (size_t)r;
    }
    return 0;
}

static u32 rnd32(void)
{
    u32 v = 0;
    rnd(&v, sizeof(v));
    return v;
}

static void set_cloexec(int fd) { fcntl(fd, F_SETFD, FD_CLOEXEC); }

// Text buffers with an overflow mark.
struct tb {
    char *p;
    size_t cap, n;
    int over;
};

static void tb_init(struct tb *b, char *mem, size_t cap)
{
    b->p = mem;
    b->cap = cap;
    b->n = 0;
    b->over = 0;
    mem[0] = 0;
}

static void tb_mem(struct tb *b, const void *s, size_t n)
{
    if (b->over || b->n + n + 1u > b->cap) {
        b->over = 1;
        return;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void tb_s(struct tb *b, const char *s) { tb_mem(b, s, strlen(s)); }

static void tb_u(struct tb *b, u32 v)
{
    char t[12];
    int k = 0;
    do {
        t[k++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (k) {
        char c = t[--k];
        tb_mem(b, &c, 1);
    }
}

static void tb_ip(struct tb *b, u32 ip)
{
    for (int i = 3; i >= 0; i--) {
        tb_u(b, (ip >> (8 * i)) & 255u);
        if (i)
            tb_s(b, ".");
    }
}

static void tb_hex(struct tb *b, const u8 *v, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        char t[2] = { hex[v[i] >> 4], hex[v[i] & 15u] };
        tb_mem(b, t, 2);
    }
}

// ---------------------------------------------------------------------------------------------
// MD5 (RFC 1321) and base64 (RFC 4648)

struct md5 {
    u32 h[4];
    u64 n;
    u8 b[64];
};

static const u32 MD5_K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
};
static const u8 MD5_S[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };

static void md5_block(u32 h[4], const u8 *p)
{
    u32 w[16], a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 16; i++)
        w[i] = (u32)p[4 * i] | (u32)p[4 * i + 1] << 8 | (u32)p[4 * i + 2] << 16 | (u32)p[4 * i + 3] << 24;
    for (int i = 0; i < 64; i++) {
        u32 f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        u32 t = d, x = a + f + MD5_K[i] + w[g];
        int s = MD5_S[(i >> 4) * 4 + (i & 3)];
        d = c;
        c = b;
        b = b + ((x << s) | (x >> (32 - s)));
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
}

static void md5_init(struct md5 *m)
{
    m->h[0] = 0x67452301;
    m->h[1] = 0xefcdab89;
    m->h[2] = 0x98badcfe;
    m->h[3] = 0x10325476;
    m->n = 0;
}

static void md5_add(struct md5 *m, const void *data, size_t n)
{
    const u8 *p = data;
    while (n--) {
        m->b[m->n++ & 63u] = *p++;
        if (!(m->n & 63u))
            md5_block(m->h, m->b);
    }
}

static void md5_end(struct md5 *m, u8 out[16])
{
    u64 bits = m->n * 8u;
    u8 one = 0x80, zero = 0;
    md5_add(m, &one, 1);
    while ((m->n & 63u) != 56u)
        md5_add(m, &zero, 1);
    for (int i = 0; i < 8; i++) {
        u8 c = (u8)(bits >> (8 * i));
        md5_add(m, &c, 1);
    }
    for (int i = 0; i < 16; i++)
        out[i] = (u8)(m->h[i / 4] >> (8 * (i % 4)));
    wipe(m, sizeof(*m));
}

static void hex_of(const u8 *v, size_t n, char *out)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hex[v[i] >> 4];
        out[2 * i + 1] = hex[v[i] & 15u];
    }
    out[2 * n] = 0;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void tb_b64(struct tb *b, const u8 *v, size_t n)
{
    for (size_t i = 0; i < n; i += 3) {
        u32 x = (u32)v[i] << 16 | (i + 1 < n ? (u32)v[i + 1] << 8 : 0) | (i + 2 < n ? v[i + 2] : 0);
        char t[4] = { B64[x >> 18 & 63], B64[x >> 12 & 63], i + 1 < n ? B64[x >> 6 & 63] : '=',
                      i + 2 < n ? B64[x & 63] : '=' };
        tb_mem(b, t, 4);
    }
}

// Decodes base64 (padding optional). Returns the length, or -1.
static int b64_dec(const char *s, size_t n, u8 *out, size_t cap)
{
    u32 acc = 0, bits = 0;
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        const char *p;
        if (s[i] == '=')
            break;
        if (!s[i] || (p = strchr(B64, s[i])) == 0)
            return -1;
        acc = acc << 6 | (u32)(p - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (k >= cap)
                return -1;
            out[k++] = (u8)(acc >> bits);
        }
    }
    return (int)k;
}

// ---------------------------------------------------------------------------------------------
// Signals: a flag and a pipe that every wait includes.

static volatile sig_atomic_t got_signal;
static int sig_pipe[2] = { -1, -1 };

static void on_signal(int s)
{
    int e = errno;
    char c = 1;
    got_signal = s;
    if (sig_pipe[1] >= 0 && write(sig_pipe[1], &c, 1) < 0)
        got_signal = s;
    errno = e;
}

static int signals_init(void)
{
    struct sigaction sa;
    if (pipe(sig_pipe) < 0)
        return -1;
    for (int i = 0; i < 2; i++) {
        set_cloexec(sig_pipe[i]);
        fcntl(sig_pipe[i], F_SETFL, fcntl(sig_pipe[i], F_GETFL) | O_NONBLOCK);
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    int sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
    for (u32 i = 0; i < COUNT(sigs); i++)
        sigaction(sigs[i], &sa, 0);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, 0);
    return 0;
}

// Waits until one of fds is readable, at most ms. Returns its index, -1 when the time is up, -2
// on a signal.
static int wait_in(const int *fds, int n, int ms)
{
    struct pollfd p[6];
    u32 start = now_ms();
    for (;;) {
        if (got_signal)
            return -2;
        int left = ms - (int)(now_ms() - start);
        if (left < 0)
            left = 0;
        for (int i = 0; i < n; i++) {
            p[i].fd = fds[i];
            p[i].events = POLLIN;
            p[i].revents = 0;
        }
        p[n].fd = sig_pipe[0];
        p[n].events = POLLIN;
        p[n].revents = 0;
        int r = poll(p, (nfds_t)(n + 1), left);
        if (r < 0 && errno == EINTR)
            continue;
        if (got_signal)
            return -2;
        if (r <= 0)
            return -1;
        for (int i = 0; i < n; i++)
            if (p[i].revents)
                return i;
        if (!left)
            return -1;
    }
}

// The whole run's deadline (-t).
static u32 run_start, run_ms;

static int time_left(void)
{
    u32 used = now_ms() - run_start;
    return used >= run_ms ? 0 : (int)(run_ms - used);
}

// ---------------------------------------------------------------------------------------------
// Options and the settings file

static struct {
    const char *dev, *env, *iface, *imei_file;
    u32 pcscf;
    u16 pcscf_port;
    int has_pcscf, keep, verbose, usim_only, transport, cleanup; // transport: 0 auto, 1 udp, 2 tcp
    u32 timeout_s, expires;
#ifdef IMS_REG_HOST
    u16 dns_port, sip_port;
    const char *xfrm_log, *rtnl_log;
    u32 xfrm_fail, rtnl_fail;
#endif
} O;

// The SIP port of a P-CSCF given without one (EF_P-CSCF, an A record): 5060 (host build: --sip-port).
static u16 sip_port(void)
{
#ifdef IMS_REG_HOST
    return O.sip_port ? O.sip_port : 5060;
#else
    return 5060;
#endif
}

// The P-CSCF the network gave by PCO, from the settings file of qmi-query data -I: PCSCF4 addresses,
// PCSCF_FQDN names, and the number of PCSCF6 addresses (counted only: this program registers over
// IPv4). Kept in memory, never printed.
#define PCO_MAX 6
#define PCO_NAMES 4

static struct {
    int up;
    char iface[16];
    u32 ip, dns[2], mtu;
    int ndns;
    u32 pcscf4[PCO_MAX];
    int npcscf4, npcscf6, nnames;
    char name[PCO_NAMES][254];
} E;

// One comma-separated list of a settings line (kind 4: PCSCF4, 6: PCSCF6, 0: PCSCF_FQDN; empty
// items skipped). A name is kept only when it is letters, digits, '.' and '-'.
static void env_list(const char *v, size_t vl, int kind)
{
    for (size_t i = 0; i < vl;) {
        const char *s = v + i, *comma = memchr(s, ',', vl - i);
        size_t l = comma ? (size_t)(comma - s) : vl - i, k;
        if (l && kind == 4 && E.npcscf4 < PCO_MAX && parse_ipv4(s, l, &E.pcscf4[E.npcscf4]) && E.pcscf4[E.npcscf4])
            E.npcscf4++;
        else if (l && kind == 6)
            E.npcscf6++;
        else if (l && kind == 0 && E.nnames < PCO_NAMES && l < sizeof(E.name[0])) {
            for (k = 0; k < l; k++)
                if (!((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= 'A' && s[k] <= 'Z') || (s[k] >= '0' && s[k] <= '9') ||
                      s[k] == '.' || s[k] == '-'))
                    break;
            if (k == l) {
                memcpy(E.name[E.nnames], s, l);
                E.name[E.nnames++][l] = 0;
            }
        }
        i += l + 1;
    }
}

static int env_read(void)
{
    static char t[4096];
    int fd = open(O.env, O_RDONLY | O_CLOEXEC);
    ssize_t n = 0;
    if (fd >= 0) {
        n = read(fd, t, sizeof(t) - 1);
        close(fd);
    }
    if (fd < 0 || n <= 0)
        return -1;
    t[n] = 0;
    for (char *line = t; *line;) {
        char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char *eq = memchr(line, '=', len);
        if (eq) {
            size_t kl = (size_t)(eq - line), vl = len - kl - 1;
            const char *v = eq + 1;
            if (kl == 5 && !memcmp(line, "STATE", 5))
                E.up = vl == 2 && !memcmp(v, "up", 2);
            else if (kl == 5 && !memcmp(line, "IFACE", 5) && vl < sizeof(E.iface)) {
                memcpy(E.iface, v, vl);
                E.iface[vl] = 0;
            } else if (kl == 4 && !memcmp(line, "IPV4", 4))
                parse_ipv4(v, vl, &E.ip);
            else if (kl == 3 && !memcmp(line, "MTU", 3))
                parse_u32(v, vl, &E.mtu);
            else if (kl == 4 && !memcmp(line, "DNS4", 4)) {
                const char *comma = memchr(v, ',', vl);
                size_t l1 = comma ? (size_t)(comma - v) : vl;
                if (parse_ipv4(v, l1, &E.dns[E.ndns]))
                    E.ndns++;
                if (comma && parse_ipv4(comma + 1, vl - l1 - 1, &E.dns[E.ndns]))
                    E.ndns++;
            } else if (kl == 6 && !memcmp(line, "PCSCF4", 6))
                env_list(v, vl, 4);
            else if (kl == 6 && !memcmp(line, "PCSCF6", 6))
                env_list(v, vl, 6);
            else if (kl == 10 && !memcmp(line, "PCSCF_FQDN", 10))
                env_list(v, vl, 0);
        }
        if (!end)
            break;
        line = end + 1;
    }
    wipe(t, sizeof(t));
    return 0;
}

// ---------------------------------------------------------------------------------------------
// UIM over the QMUX device (QMI identifiers as in libqmi's public data files; authenticate as in
// the public QMI UIM definitions: target TLV 0x01, authentication data TLV 0x02 = context u8,
// length u16, data; answer TLV 0x10 card result SW1 SW2, TLV 0x11 length u16 and data)

#define SVC_CTL 0x00
#define SVC_UIM 0x0B
#define CTL_GET_CLIENT_ID 0x0022
#define CTL_RELEASE_CLIENT_ID 0x0023
#define UIM_READ_TRANSPARENT 0x0020
#define UIM_READ_RECORD 0x0021
#define UIM_GET_CARD_STATUS 0x002F
#define UIM_AUTHENTICATE 0x0034

// The allow-list: the only (service, message) pairs q_send() writes to the device.
static const struct allowed {
    u8 svc;
    u16 msg;
} ALLOW[] = {
    { SVC_CTL, CTL_GET_CLIENT_ID },   { SVC_CTL, CTL_RELEASE_CLIENT_ID }, { SVC_UIM, UIM_GET_CARD_STATUS },
    { SVC_UIM, UIM_READ_TRANSPARENT }, { SVC_UIM, UIM_READ_RECORD },      { SVC_UIM, UIM_AUTHENTICATE },
};

#define AUTH_CONTEXT_3G 0x03
#define AUTH_CONTEXT_IMS 0x0B
#define TARGET_PRIMARY_GW 0x00   // the USIM (primary GW provisioning application)
#define TARGET_NONPROV_SLOT1 0x04 // an application by its AID (the ISIM)
#define UIM_WAIT_MS 10000u

static int q_fd = -1;
static u8 q_pkt[4096];
static u16 q_txn;
static u8 q_ctl_txn, uim_client;
static u32 q_other;
static int usim_only_sends; // set by -u: card status and read record become refused

static u16 le16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u16 be16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }

static int q_allowed(u8 svc, u16 msg, const u8 *t, u32 tl)
{
    int found = 0;
    for (u32 i = 0; i < COUNT(ALLOW); i++)
        if (ALLOW[i].svc == svc && ALLOW[i].msg == msg)
            found = 1;
    if (!found)
        return 0;
    if (usim_only_sends && svc == SVC_UIM && (msg == UIM_GET_CARD_STATUS || msg == UIM_READ_RECORD))
        return 0;
    if (svc == SVC_CTL && msg == CTL_GET_CLIENT_ID) // only a UIM client
        return tl == 4 && t[0] == 0x01 && t[1] == 1 && t[2] == 0 && t[3] == SVC_UIM;
    if (svc == SVC_CTL && msg == CTL_RELEASE_CLIENT_ID) // only the client this run holds
        return tl == 5 && t[0] == 0x01 && t[1] == 2 && t[2] == 0 && t[3] == SVC_UIM && uim_client && t[4] == uim_client;
    return 1;
}

static int q_send(u8 svc, u8 client, u16 msg, const u8 *t, u32 tl, u16 *txn)
{
    u8 m[600];
    u32 n = 0, hdr = svc == SVC_CTL ? 6u : 7u;
    if (!q_allowed(svc, msg, t, tl) || 6u + hdr + tl > sizeof(m)) {
        o_begin("uim");
        o_kv_s("refused", "not_on_allow_list");
        o_kv_u("svc", svc);
        o_s(" msg=");
        o_hex16(msg);
        o_end();
        return RC_REFUSED;
    }
    u32 ql = 5u + hdr + tl;
    m[n++] = 0x01; // QMUX
    m[n++] = (u8)ql;
    m[n++] = (u8)(ql >> 8);
    m[n++] = 0x00; // from the control point
    m[n++] = svc;
    m[n++] = client;
    m[n++] = 0x00; // request
    if (svc == SVC_CTL) {
        if (!++q_ctl_txn)
            q_ctl_txn = 1;
        m[n++] = q_ctl_txn;
        *txn = q_ctl_txn;
    } else {
        if (!++q_txn)
            q_txn = 1;
        m[n++] = (u8)q_txn;
        m[n++] = (u8)(q_txn >> 8);
        *txn = q_txn;
    }
    m[n++] = (u8)msg;
    m[n++] = (u8)(msg >> 8);
    m[n++] = (u8)tl;
    m[n++] = (u8)(tl >> 8);
    memcpy(m + n, t, tl);
    n += tl;
    ssize_t r = write(q_fd, m, n);
    wipe(m, sizeof(m));
    if (r == (ssize_t)n)
        return RC_OK;
    o_begin("uim");
    o_kv_s("write", "failed");
    o_kv_u("errno", r < 0 ? (u32)errno : 0);
    o_end();
    return r < 0 && errno == EPERM ? RC_REFUSED : RC_UIM;
}

struct qans {
    const u8 *tlv;
    u32 len;
};

static const u8 *tlv_find(const struct qans *a, u8 t, u32 *len)
{
    u32 i = 0;
    while (i + 3u <= a->len) {
        u32 l = le16(a->tlv + i + 1u);
        if (i + 3u + l > a->len)
            return 0;
        if (a->tlv[i] == t) {
            *len = l;
            return a->tlv + i + 3u;
        }
        i += 3u + l;
    }
    return 0;
}

static int q_wait(u8 svc, u8 client, u16 msg, u16 txn, struct qans *a)
{
    u32 start = now_ms();
    for (;;) {
        int left = (int)UIM_WAIT_MS - (int)(now_ms() - start);
        if (left > time_left())
            left = time_left();
        if (left <= 0)
            return RC_NO_ANSWER;
        int w = wait_in(&q_fd, 1, left);
        if (w == -2)
            return RC_SIGNAL;
        if (w < 0)
            continue;
        ssize_t n = read(q_fd, q_pkt, sizeof(q_pkt));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return RC_UIM;
        u32 len = (u32)n, sdu = svc == SVC_CTL ? 6u : 7u;
        if (len >= 6u + sdu && q_pkt[0] == 0x01 && le16(q_pkt + 1) == len - 1u && (q_pkt[3] & 0x80u) &&
            q_pkt[4] == svc && q_pkt[5] == client) {
            const u8 *s = q_pkt + 6;
            u16 t = svc == SVC_CTL ? s[1] : le16(s + 1);
            u16 id = svc == SVC_CTL ? le16(s + 2) : le16(s + 3);
            u16 tl = svc == SVC_CTL ? le16(s + 4) : le16(s + 5);
            int is_resp = svc == SVC_CTL ? (s[0] & 0x03u) == 0x01u : (s[0] & 0x06u) == 0x02u;
            if (is_resp && t == txn && id == msg && 6u + sdu + tl <= len) {
                a->tlv = s + sdu;
                a->len = tl;
                return RC_OK;
            }
        }
        q_other++;
    }
}

// Sends one request and waits for its answer. *qerr: the QMI error (0 = success, 0xFFFF = no
// result TLV).
static int q_ask(u8 svc, u8 client, u16 msg, const u8 *t, u32 tl, struct qans *a, u16 *qerr)
{
    u16 txn;
    u32 l;
    int rc = q_send(svc, client, msg, t, tl, &txn);
    if (!rc)
        rc = q_wait(svc, client, msg, txn, a);
    if (rc)
        return rc;
    const u8 *v = tlv_find(a, 0x02, &l);
    *qerr = !v || l < 4u ? 0xFFFFu : le16(v) ? le16(v + 2) : 0;
    return RC_OK;
}

static int dev_allowed(const char *p)
{
#ifdef IMS_REG_HOST
    return strncmp(p, "unix:", 5) == 0 && p[5];
#else
    if (strncmp(p, "/dev/smdcntl", 12) || !p[12])
        return 0;
    for (p += 12; *p; p++)
        if (*p < '0' || *p > '9')
            return 0;
    return 1;
#endif
}

static int q_open(void)
{
#ifdef IMS_REG_HOST
    struct sockaddr_un me, dev;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    memset(&me, 0, sizeof(me));
    memset(&dev, 0, sizeof(dev));
    me.sun_family = dev.sun_family = AF_UNIX;
    if (strlen(O.dev + 5) + 8 > sizeof(me.sun_path)) {
        close(fd);
        return -1;
    }
    strcpy(me.sun_path, O.dev + 5);
    strcat(me.sun_path, ".client");
    strcpy(dev.sun_path, O.dev + 5);
    unlink(me.sun_path);
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) < 0 || connect(fd, (struct sockaddr *)&dev, sizeof(dev)) < 0) {
        close(fd);
        return -1;
    }
    set_cloexec(fd);
    q_fd = fd;
#else
    q_fd = open(O.dev, O_RDWR | O_CLOEXEC);
#endif
    return q_fd < 0 ? -1 : 0;
}

static int uim_get_client(void)
{
    static const u8 t[4] = { 0x01, 0x01, 0x00, SVC_UIM };
    struct qans a;
    u16 err;
    u32 l;
    int rc = q_ask(SVC_CTL, 0, CTL_GET_CLIENT_ID, t, sizeof(t), &a, &err);
    if (rc)
        return rc;
    const u8 *v = tlv_find(&a, 0x01, &l);
    if (err || !v || l < 2u || v[0] != SVC_UIM || !v[1]) {
        o_begin("uim");
        o_kv_s("client", "refused");
        o_kv_u("error", err);
        o_end();
        return RC_UIM;
    }
    uim_client = v[1];
    return RC_OK;
}

static void uim_release(void)
{
    if (q_fd < 0)
        return;
    if (uim_client) {
        u8 t[5] = { 0x01, 0x02, 0x00, SVC_UIM, uim_client };
        struct qans a;
        u16 err = 0;
        int saved = got_signal; // the release is sent even after a signal or the deadline
        got_signal = 0;
        run_ms = now_ms() - run_start + 3000u;
        int rc = q_ask(SVC_CTL, 0, CTL_RELEASE_CLIENT_ID, t, sizeof(t), &a, &err);
        if (saved)
            got_signal = saved;
        o_begin("uim");
        o_kv_s("release", rc ? "no_answer" : err ? "failure" : "ok");
        o_kv_u("other_packets", q_other);
        o_end();
        uim_client = 0;
    }
    close(q_fd);
    q_fd = -1;
}

static u8 isim_aid[32];
static u32 isim_aid_len;
static int has_isim, has_usim;

static u32 put_tlv(u8 *b, u32 n, u8 t, const void *v, u32 l)
{
    b[n] = t;
    b[n + 1] = (u8)l;
    b[n + 2] = (u8)(l >> 8);
    memcpy(b + n + 3, v, l);
    return n + 3u + l;
}

static u32 put_target(u8 *b, u32 n, int isim)
{
    u8 v[2 + sizeof(isim_aid)];
    v[0] = isim ? TARGET_NONPROV_SLOT1 : TARGET_PRIMARY_GW;
    v[1] = isim ? (u8)isim_aid_len : 0;
    if (isim)
        memcpy(v + 2, isim_aid, isim_aid_len);
    return put_tlv(b, n, 0x01, v, 2u + v[1]);
}

static void o_sw(const struct qans *a)
{
    u32 l;
    const u8 *v = tlv_find(a, 0x10, &l);
    if (v && l >= 2u) {
        o_s(" sw=");
        o_hex16((u32)v[0] << 8 | v[1]);
    }
}

// Card status: is there a USIM, an ISIM (and its AID)? Only slot 1's applications are looked at.
static int uim_card_status(void)
{
    struct qans a;
    u16 err;
    u32 l;
    int rc = q_ask(SVC_UIM, uim_client, UIM_GET_CARD_STATUS, 0, 0, &a, &err);
    if (rc)
        return rc;
    const u8 *v = tlv_find(&a, 0x10, &l);
    u32 apps = 0;
    if (!err && v && l >= 15u && v[8] >= 1u) {
        u32 i = 9, n = v[i + 5];
        i += 6;
        for (u32 k = 0; k < n && i + 7u <= l; k++) {
            u32 aid_len = v[i + 6];
            if (i + 7u + aid_len + 7u > l)
                break;
            apps++;
            if (v[i] == 2)
                has_usim = 1;
            if (v[i] == 5 && !has_isim && aid_len && aid_len <= sizeof(isim_aid)) {
                has_isim = 1;
                memcpy(isim_aid, v + i + 7, aid_len);
                isim_aid_len = aid_len;
            }
            i += 7u + aid_len + 7u;
        }
    }
    o_begin("card");
    o_kv_s("status", err ? "failure" : "ok");
    o_kv_u("apps", apps);
    o_kv_yes("usim", has_usim);
    o_kv_yes("isim", has_isim);
    o_end();
    return err ? RC_UIM : RC_OK;
}

// Reads a file of the ADF (path 3F00 7FFF): transparent when record == 0, else that record.
static int uim_quiet;  // uim_read prints no line for a failure
static u16 uim_last_sw; // the status word of the last failed read, 0 when none came

static int uim_read(int isim, u16 fid, u32 record, u8 *out, u32 cap, u32 *outlen)
{
    u8 t[80], file[7] = { (u8)fid, (u8)(fid >> 8), 4, 0x00, 0x3F, 0xFF, 0x7F };
    u8 info[4] = { (u8)record, (u8)(record >> 8), 0, 0 }; // offset 0 / record number, length 0: all
    struct qans a;
    u16 err;
    u32 n = put_target(t, 0, isim), l;
    n = put_tlv(t, n, 0x02, file, sizeof(file));
    n = put_tlv(t, n, 0x03, info, sizeof(info));
    int rc = q_ask(SVC_UIM, uim_client, record ? UIM_READ_RECORD : UIM_READ_TRANSPARENT, t, n, &a, &err);
    if (rc)
        return rc;
    const u8 *v = tlv_find(&a, 0x11, &l);
    if (err || !v || l < 2u || 2u + le16(v) > l || le16(v) > cap) {
        u32 sl;
        const u8 *sw = tlv_find(&a, 0x10, &sl);
        uim_last_sw = sw && sl >= 2u ? (u16)(sw[0] << 8 | sw[1]) : 0;
        if (!uim_quiet) {
            o_begin("uim");
            o_s(" file=");
            o_hex16(fid);
            o_kv_s("app", isim ? "isim" : "usim");
            o_kv_s("read", "failed");
            o_kv_u("error", err);
            o_sw(&a);
            o_end();
        }
        if (v)
            wipe((void *)(uintptr_t)v, l);
        return RC_UIM;
    }
    *outlen = le16(v);
    memcpy(out, v + 2, *outlen);
    wipe(q_pkt, sizeof(q_pkt));
    return RC_OK;
}

// AKA on the card. 0 = RES, CK, IK; 1 = sync failure (AUTS); 2 = MAC failure; else an RC_.
static int uim_aka(int isim, const u8 rnd16[16], const u8 autn[16], u8 *res, u32 *res_len, u8 ck[16], u8 ik[16],
                   u8 auts[14])
{
    u8 t[120], data[3 + 34];
    struct qans a;
    u16 err;
    u32 l, n = put_target(t, 0, isim);
    data[0] = isim ? AUTH_CONTEXT_IMS : AUTH_CONTEXT_3G;
    data[1] = 34;
    data[2] = 0;
    data[3] = 16;
    memcpy(data + 4, rnd16, 16);
    data[20] = 16;
    memcpy(data + 21, autn, 16);
    n = put_tlv(t, n, 0x02, data, sizeof(data));
    int rc = q_ask(SVC_UIM, uim_client, UIM_AUTHENTICATE, t, n, &a, &err);
    wipe(t, sizeof(t));
    wipe(data, sizeof(data));
    if (rc)
        return rc;
    const u8 *v = tlv_find(&a, 0x11, &l), *sw = 0;
    u32 swl = 0, cl = v && l >= 2u ? le16(v) : 0;
    const u8 *c = v ? v + 2 : 0;
    sw = tlv_find(&a, 0x10, &swl);
    rc = -1;
    if (v && 2u + cl <= l && cl >= 2u) {
        if (c[0] == 0xDC && c[1] == 14 && cl >= 16u) {
            memcpy(auts, c + 2, 14);
            rc = 1;
        } else if (c[0] == 0xDB && !err) {
            u32 i = 1, rl = c[i];
            if (rl >= 4u && rl <= 16u && i + 1u + rl + 1u + 16u + 1u + 16u <= cl && c[i + 1 + rl] == 16 &&
                c[i + 1 + rl + 1 + 16] == 16) {
                memcpy(res, c + i + 1, rl);
                *res_len = rl;
                memcpy(ck, c + i + 1 + rl + 1, 16);
                memcpy(ik, c + i + 1 + rl + 1 + 16 + 1, 16);
                rc = 0;
            }
        }
    }
    if (rc < 0 && sw && swl >= 2u && sw[0] == 0x98 && sw[1] == 0x62)
        rc = 2;
    if (rc < 0) {
        o_begin("aka");
        o_kv_s("answer", "unusable");
        o_kv_u("error", err);
        o_sw(&a);
        o_kv_u("content_bytes", cl);
        o_end();
        rc = RC_AKA;
    }
    if (v)
        wipe((void *)(uintptr_t)v, l);
    wipe(q_pkt, sizeof(q_pkt));
    return rc;
}

// ---------------------------------------------------------------------------------------------
// Identity (kept in memory only, wiped at the end)

static char id_impi[256], id_impu[256], id_domain[256], id_user[128], id_instance[80];
static int id_from_isim;

// An ISIM file's value: tag 0x80, length, text (printable ASCII, no spaces).
static int isim_text(const u8 *v, u32 n, char *out, size_t cap)
{
    if (n < 2u || v[0] != 0x80 || v[1] < 1u || 2u + v[1] > n || v[1] >= cap)
        return 0;
    for (u32 i = 0; i < v[1]; i++)
        if (v[2 + i] <= 0x20 || v[2 + i] >= 0x7F)
            return 0;
    memcpy(out, v + 2, v[1]);
    out[v[1]] = 0;
    return 1;
}

static int identity_isim(void)
{
    u8 f[256];
    u32 n;
    if (uim_read(1, 0x6F02, 0, f, sizeof(f), &n) || !isim_text(f, n, id_impi, sizeof(id_impi)))
        goto fail;
    if (uim_read(1, 0x6F03, 0, f, sizeof(f), &n) || !isim_text(f, n, id_domain, sizeof(id_domain)))
        goto fail;
    if (uim_read(1, 0x6F04, 1, f, sizeof(f), &n) || !isim_text(f, n, id_impu, sizeof(id_impu)))
        goto fail;
    wipe(f, sizeof(f));
    return 0;
fail:
    wipe(f, sizeof(f));
    return -1;
}

// The 3GPP default home domain from the USIM's IMSI and the length of its network code (EF_AD
// byte 4; 2 when the card does not say): ims.mnc<MNC, 3 digits>.mcc<MCC>.3gppnetwork.org
// (TS 23.003 13.2). imsi receives the digits.
static int imsi_domain(char imsi[16], char *domain, size_t cap, u32 *digits, u32 *mnc_len, int *mnc_known)
{
    u8 f[64];
    u32 n, k = 0;
    struct tb b;
    *mnc_len = 2;
    *mnc_known = 0;
    if (uim_read(0, 0x6F07, 0, f, sizeof(f), &n) || n < 3u || f[0] < 2u || f[0] > 8u || 1u + f[0] > n) {
        wipe(f, sizeof(f));
        return -1;
    }
    for (u32 i = 1; i <= f[0] && k < 15u; i++) {
        u32 lo = f[i] & 15u, hi = f[i] >> 4;
        if (i > 1 && lo <= 9u)
            imsi[k++] = (char)('0' + lo);
        if (hi <= 9u && k < 15u)
            imsi[k++] = (char)('0' + hi);
    }
    imsi[k] = 0;
    *digits = k;
    if (k < 6u) {
        wipe(f, sizeof(f));
        return -1;
    }
    if (!uim_read(0, 0x6FAD, 0, f, sizeof(f), &n) && n >= 4u && ((f[3] & 15u) == 2u || (f[3] & 15u) == 3u)) {
        *mnc_len = f[3] & 15u;
        *mnc_known = 1;
    }
    wipe(f, sizeof(f));
    tb_init(&b, domain, cap);
    tb_s(&b, "ims.mnc");
    if (*mnc_len == 2u)
        tb_s(&b, "0");
    tb_mem(&b, imsi + 3, *mnc_len);
    tb_s(&b, ".mcc");
    tb_mem(&b, imsi, 3);
    tb_s(&b, ".3gppnetwork.org");
    return b.over ? -1 : 0;
}

static int identity_usim(void)
{
    char imsi[16];
    u32 k, mnc_len;
    int mnc_known;
    struct tb b;
    if (imsi_domain(imsi, id_domain, sizeof(id_domain), &k, &mnc_len, &mnc_known)) {
        wipe(imsi, sizeof(imsi));
        return -1;
    }
    tb_init(&b, id_impi, sizeof(id_impi));
    tb_s(&b, imsi);
    tb_s(&b, "@");
    tb_s(&b, id_domain);
    tb_init(&b, id_impu, sizeof(id_impu));
    tb_s(&b, "sip:");
    tb_s(&b, id_impi);
    o_begin("identity");
    o_kv_s("source", "usim_imsi");
    o_kv_u("imsi_digits", k);
    o_kv_u("mnc_digits", mnc_len);
    o_kv_s("mnc_digits_from", mnc_known ? "ef_ad" : "assumed");
    o_end();
    wipe(imsi, sizeof(imsi));
    return 0;
}

// The ISIM's service table (EF_IST 6F07, TS 31.103 4.2.7), printed as flags only, and its
// P-CSCF addresses (EF_P-CSCF 6F09, 4.2.8: linear fixed, each record a TLV 80 L type address;
// type 00 FQDN in UTF-8, 01 IPv4, 02 IPv6; IPv4 taken as four octets or as dotted text). The
// addresses stay in memory.
#define PCSCF_EF_MAX 8
static struct {
    u32 ip;           // IPv4 entry (host order), else 0
    char fqdn[128];   // FQDN entry, else empty
} pcscf_ef[PCSCF_EF_MAX];
static u32 n_pcscf_ef;

static void pcscf_ef_parse(const u8 *v, u32 n, u32 counts[4])
{
    for (u32 i = 0; i + 3u <= n && v[i] == 0x80;) {
        u32 l = v[i + 1], type = v[i + 2];
        const u8 *a = v + i + 3;
        if (l < 1u || i + 2u + l > n)
            break;
        u32 al = l - 1u, ip = 0, ok = 0;
        if (type == 0 && al && al < sizeof(pcscf_ef[0].fqdn)) {
            ok = 1;
            for (u32 k = 0; k < al; k++)
                if (!((a[k] >= 'a' && a[k] <= 'z') || (a[k] >= 'A' && a[k] <= 'Z') || (a[k] >= '0' && a[k] <= '9') ||
                      a[k] == '.' || a[k] == '-'))
                    ok = 0;
            if (ok && n_pcscf_ef < PCSCF_EF_MAX) {
                memcpy(pcscf_ef[n_pcscf_ef].fqdn, a, al);
                pcscf_ef[n_pcscf_ef].fqdn[al] = 0;
                pcscf_ef[n_pcscf_ef++].ip = 0;
            }
            counts[ok ? 0 : 3]++;
        } else if (type == 1 && (al == 4u || parse_ipv4((const char *)a, al, &ip))) {
            if (al == 4u)
                ip = (u32)a[0] << 24 | (u32)a[1] << 16 | (u32)a[2] << 8 | a[3];
            if (ip && n_pcscf_ef < PCSCF_EF_MAX) {
                pcscf_ef[n_pcscf_ef].fqdn[0] = 0;
                pcscf_ef[n_pcscf_ef++].ip = ip;
            }
            counts[ip ? 1 : 3]++;
        } else {
            counts[type == 2 ? 2 : 3]++;
        }
        i += 2u + l;
    }
}

static void isim_extras(int want_pcscf)
{
    u8 f[256];
    u32 n, counts[4] = { 0, 0, 0, 0 }, records = 0;
    const char *how = "absent";
    uim_quiet = 1;
    int r = uim_read(1, 0x6F07, 0, f, sizeof(f), &n);
    o_begin("ist");
    if (r || !n) {
        o_kv_s("read", "absent");
    } else {
        o_kv_u("bytes", n);
        o_kv_yes("pcscf_address", f[0] & 0x01);
        o_kv_yes("gba", f[0] & 0x02);
        o_kv_yes("pcscf_local_breakout", f[0] & 0x10);
        o_kv_yes("sm_over_ip", f[0] & 0x80);
    }
    o_end();
    if (want_pcscf) {
        for (u32 rec = 1; rec <= PCSCF_EF_MAX; rec++) {
            if (uim_read(1, 0x6F09, rec, f, sizeof(f), &n))
                break;
            records++;
            pcscf_ef_parse(f, n, counts);
        }
        if (records)
            how = "records";
        else if (uim_last_sw != 0x6A82 && !uim_read(1, 0x6F09, 0, f, sizeof(f), &n)) {
            how = "transparent"; // a card that made the file transparent
            pcscf_ef_parse(f, n, counts);
        }
        o_begin("pcscf_ef");
        o_kv_s("read", how);
        o_kv_u("records", records);
        o_kv_u("fqdn", counts[0]);
        o_kv_u("ipv4", counts[1]);
        o_kv_u("ipv6", counts[2]);
        o_kv_u("other", counts[3]);
        o_end();
    }
    uim_quiet = 0;
    wipe(f, sizeof(f));
}

// The instance ID: the IMEI URN (TS 23.003, RFC 7254) when -m names a file holding the IMEI,
// else a random UUID URN.
static int instance_id(void)
{
    struct tb b;
    tb_init(&b, id_instance, sizeof(id_instance));
    if (O.imei_file) {
        char t[64];
        int fd = open(O.imei_file, O_RDONLY | O_CLOEXEC);
        ssize_t n = fd >= 0 ? read(fd, t, sizeof(t)) : -1;
        int d = 0;
        if (fd >= 0)
            close(fd);
        while (n > 0 && d < (int)n && t[d] >= '0' && t[d] <= '9')
            d++;
        if (d != 14 && d != 15) {
            wipe(t, sizeof(t));
            return -1;
        }
        tb_s(&b, "urn:gsma:imei:");
        tb_mem(&b, t, 8);
        tb_s(&b, "-");
        tb_mem(&b, t + 8, 6);
        tb_s(&b, "-0");
        wipe(t, sizeof(t));
    } else {
        u8 u[16];
        rnd(u, sizeof(u));
        u[6] = (u8)((u[6] & 0x0F) | 0x40);
        u[8] = (u8)((u[8] & 0x3F) | 0x80);
        tb_s(&b, "urn:uuid:");
        for (int i = 0; i < 16; i++) {
            tb_hex(&b, u + i, 1);
            if (i == 3 || i == 5 || i == 7 || i == 9)
                tb_s(&b, "-");
        }
    }
    return b.over ? -1 : 0;
}

static int identity(void)
{
    int rc;
    if (!O.usim_only) {
        rc = uim_card_status();
        if (rc)
            return rc;
    }
    if (has_isim && identity_isim() == 0) {
        id_from_isim = 1;
        o_begin("identity");
        o_kv_s("source", "isim");
        o_kv_s("impu_scheme", strncmp(id_impu, "tel:", 4) == 0 ? "tel" : strncmp(id_impu, "sips:", 5) == 0 ? "sips" : "sip");
        o_end();
    } else {
        if (has_isim) {
            o_begin("identity");
            o_kv_s("isim_files", "unusable");
            o_kv_s("fallback", "usim");
            o_end();
        }
        if (identity_usim())
            return RC_UIM;
    }
    if (has_isim)
        isim_extras(!O.has_pcscf && !E.npcscf4); // EF_P-CSCF only when neither -p nor PCO gives an address
    // The Contact's user part: the IMPU's, when it is a SIP URI.
    const char *p = strncmp(id_impu, "sip:", 4) == 0 ? id_impu + 4 : 0;
    const char *at = p ? strchr(p, '@') : 0;
    if (p && at && (size_t)(at - p) < sizeof(id_user)) {
        memcpy(id_user, p, (size_t)(at - p));
        id_user[at - p] = 0;
    }
    if (instance_id()) {
        o_begin("identity");
        o_kv_s("instance", "imei_file_unusable");
        o_end();
        return RC_SETUP;
    }
    o_begin("identity");
    o_kv_s("instance", O.imei_file ? "imei_urn" : "uuid_urn");
    o_kv_s("aka_app", has_isim ? "isim" : "usim");
    o_end();
    return RC_OK;
}

// ---------------------------------------------------------------------------------------------
// Sockets on the IMS call's address and interface

static int sock_new(int type, u16 port, u16 *bound)
{
    struct sockaddr_in a;
    socklen_t al = sizeof(a);
    int one = 1, fd = socket(AF_INET, type, 0);
    if (fd < 0)
        return -1;
    set_cloexec(fd);
    if (type == SOCK_STREAM)
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    // Bound to the address only, not to the interface: the modem delivers the IMS call's downlink
    // on rmnet0, and an interface-bound socket would not see it.
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(E.ip);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || getsockname(fd, (struct sockaddr *)&a, &al) < 0) {
        close(fd);
        return -1;
    }
    if (bound)
        *bound = ntohs(a.sin_port);
    return fd;
}

// A UDP socket on a random port in 33000..60999 (the protected ports).
static int sock_random_port(u16 *port)
{
    for (int i = 0; i < 40; i++) {
        u16 p = (u16)(33000u + rnd32() % 28000u);
        int fd = sock_new(SOCK_DGRAM, p, port);
        if (fd >= 0)
            return fd;
    }
    return -1;
}

static void sin_of(struct sockaddr_in *a, u32 ip, u16 port)
{
    memset(a, 0, sizeof(*a));
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    a->sin_addr.s_addr = htonl(ip);
}

// TCP connection from local port lport (0: any) to ip:port. Returns the socket or -1.
static int tcp_connect(u16 lport, u32 ip, u16 port)
{
    struct sockaddr_in a;
    int fd = sock_new(SOCK_STREAM, lport, 0);
    if (fd < 0)
        return -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    sin_of(&a, ip, port);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    struct pollfd p = { fd, POLLOUT, 0 };
    int left = time_left() < 10000 ? time_left() : 10000;
    int err = 0;
    socklen_t el = sizeof(err);
    while (poll(&p, 1, left) < 0 && errno == EINTR && !got_signal)
        ;
    if (!(p.revents & POLLOUT) || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const char *m, size_t n)
{
    while (n) {
        struct pollfd p = { fd, POLLOUT, 0 };
        ssize_t r = send(fd, m, n, 0);
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (poll(&p, 1, 2000) <= 0 && got_signal)
                return -1;
            continue;
        }
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return -1;
        m += r;
        n -= (size_t)r;
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// DNS (RFC 1035, RFC 2782, RFC 3403): NAPTR, SRV and A, over UDP to the IMS call's servers

#define T_A 1
#define T_SRV 33
#define T_NAPTR 35

static int dns_fd = -1;
static u8 dns_q[300], dns_a[4096];
static u32 dns_queries, dns_retries;

static u16 dns_port(void)
{
#ifdef IMS_REG_HOST
    return O.dns_port ? O.dns_port : 53;
#else
    return 53;
#endif
}

// Writes name as labels. Returns the length or 0.
static u32 dns_put_name(u8 *b, u32 cap, const char *name)
{
    u32 n = 0;
    while (*name) {
        const char *dot = strchr(name, '.');
        u32 l = dot ? (u32)(dot - name) : (u32)strlen(name);
        if (!l || l > 63u || n + 1u + l + 1u > cap)
            return 0;
        b[n++] = (u8)l;
        memcpy(b + n, name, l);
        n += l;
        name += l + (dot ? 1u : 0u);
    }
    b[n++] = 0;
    return n > 255u ? 0 : n;
}

// Reads a (possibly compressed) name at *off into out (lower case, dotted). 0 or -1.
static int dns_name(const u8 *m, u32 len, u32 *off, char *out, u32 cap)
{
    u32 p = *off, n = 0, jumps = 0;
    int jumped = 0;
    for (;;) {
        if (p >= len)
            return -1;
        u32 l = m[p];
        if ((l & 0xC0u) == 0xC0u) {
            if (p + 1u >= len || ++jumps > 20u)
                return -1;
            if (!jumped)
                *off = p + 2u;
            jumped = 1;
            p = (l & 0x3Fu) << 8 | m[p + 1];
            continue;
        }
        if (l & 0xC0u)
            return -1;
        if (!l) {
            if (!jumped)
                *off = p + 1u;
            break;
        }
        if (p + 1u + l > len || n + l + 2u > cap)
            return -1;
        if (n)
            out[n++] = '.';
        for (u32 i = 0; i < l; i++)
            out[n++] = lower((char)m[p + 1 + i]);
        p += 1u + l;
    }
    out[n] = 0;
    return 0;
}

static int name_eq(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return !*a && !*b;
}

// Asks one question. Returns the rcode (0..15) with the answer in dns_a[0..*alen), -1 no answer,
// -2 signal, -3 truncated or bad.
static int dns_ask(const char *name, u16 type, u32 *alen)
{
    u16 id = (u16)rnd32();
    u32 qn = 12;
    memset(dns_q, 0, 12);
    dns_q[0] = (u8)(id >> 8);
    dns_q[1] = (u8)id;
    dns_q[2] = 0x01; // RD
    dns_q[5] = 1;    // one question
    u32 nl = dns_put_name(dns_q + qn, sizeof(dns_q) - qn - 4u, name);
    if (!nl)
        return -3;
    qn += nl;
    dns_q[qn++] = (u8)(type >> 8);
    dns_q[qn++] = (u8)type;
    dns_q[qn++] = 0;
    dns_q[qn++] = 1; // IN
    for (int attempt = 0; attempt < 4; attempt++) {
        struct sockaddr_in to;
        u32 server = E.dns[attempt % (E.ndns ? E.ndns : 1)];
        int left = time_left();
        if (left <= 0)
            return -1;
        sin_of(&to, server, dns_port());
        dns_queries++;
        if (attempt)
            dns_retries++;
        if (sendto(dns_fd, dns_q, qn, 0, (struct sockaddr *)&to, sizeof(to)) != (ssize_t)qn)
            continue;
        u32 start = now_ms();
        for (;;) {
            int wait = 1500 - (int)(now_ms() - start);
            if (wait > time_left())
                wait = time_left();
            if (wait <= 0)
                break;
            int w = wait_in(&dns_fd, 1, wait);
            if (w == -2)
                return -2;
            if (w < 0)
                break;
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            ssize_t r = recvfrom(dns_fd, dns_a, sizeof(dns_a), 0, (struct sockaddr *)&from, &fl);
            if (r < (ssize_t)qn || from.sin_addr.s_addr != to.sin_addr.s_addr || from.sin_port != to.sin_port ||
                dns_a[0] != dns_q[0] || dns_a[1] != dns_q[1] || !(dns_a[2] & 0x80u) || dns_a[4] || dns_a[5] != 1)
                continue;
            int same = 1;
            for (u32 i = 12; i < qn; i++)
                if (lower((char)dns_a[i]) != lower((char)dns_q[i]))
                    same = 0;
            if (!same)
                continue;
            if (dns_a[2] & 0x02u)
                return -3; // truncated: not handled
            *alen = (u32)r;
            return dns_a[3] & 15u;
        }
    }
    return -1;
}

struct rr {
    u16 type;
    u32 rd, rdlen;
    char name[256];
};

// Walks the records: *sec 0 answer, 1 authority, 2 additional. Returns 1 for a record, 0 at the end,
// -1 on a malformed message.
struct rrwalk {
    u32 off, left[3];
    int sec;
};

static int rr_first(u32 len, struct rrwalk *w)
{
    char tmp[256];
    if (len < 12u)
        return -1;
    w->off = 12;
    if (dns_name(dns_a, len, &w->off, tmp, sizeof(tmp)) || w->off + 4u > len)
        return -1;
    w->off += 4u;
    w->left[0] = be16(dns_a + 6);
    w->left[1] = be16(dns_a + 8);
    w->left[2] = be16(dns_a + 10);
    w->sec = 0;
    return 0;
}

static int rr_next(u32 len, struct rrwalk *w, struct rr *r, int *sec)
{
    while (w->sec < 3 && !w->left[w->sec])
        w->sec++;
    if (w->sec >= 3)
        return 0;
    w->left[w->sec]--;
    *sec = w->sec;
    if (dns_name(dns_a, len, &w->off, r->name, sizeof(r->name)) || w->off + 10u > len)
        return -1;
    r->type = (u16)(dns_a[w->off] << 8 | dns_a[w->off + 1]);
    r->rdlen = (u32)(dns_a[w->off + 8] << 8 | dns_a[w->off + 9]);
    r->rd = w->off + 10u;
    if (r->rd + r->rdlen > len)
        return -1;
    w->off = r->rd + r->rdlen;
    return 1;
}

static struct {
    u32 naptr_records, naptr_usable, srv_records, a_records;
    int naptr_rcode, srv_rcode, a_rcode;
    int transport; // 1 udp, 2 tcp
    const char *via;
} D;

static void dns_reset(void)
{
    memset(&D, 0, sizeof(D));
    D.naptr_rcode = D.srv_rcode = D.a_rcode = -4; // -4: not asked
    D.via = "none";
}

static char dns_target[256];

// A for name; the first address. 0 or -1.
static int dns_a_lookup(const char *name, u32 *ip)
{
    u32 len;
    struct rrwalk w;
    struct rr r;
    int sec, rc = dns_ask(name, T_A, &len);
    D.a_rcode = rc;
    if (rc != 0 || rr_first(len, &w))
        return rc == -2 ? -2 : -1;
    while (rr_next(len, &w, &r, &sec) == 1) {
        if (sec == 0 && r.type == T_A && r.rdlen == 4u) {
            D.a_records++;
            if (D.a_records == 1u)
                *ip = (u32)dns_a[r.rd] << 24 | (u32)dns_a[r.rd + 1] << 16 | (u32)dns_a[r.rd + 2] << 8 | dns_a[r.rd + 3];
        }
    }
    return D.a_records ? 0 : -1;
}

// SRV for name: the best target (lowest priority, highest weight) and its address (from the
// additional records, else an A question). 0, -1 none, -2 signal.
static int dns_srv_lookup(const char *name, u32 *ip, u16 *port)
{
    u32 len, best_p = 0x10000, best_w = 0;
    struct rrwalk w;
    struct rr r;
    int sec, found = 0, rc = dns_ask(name, T_SRV, &len);
    D.srv_rcode = rc;
    if (rc == -2)
        return -2;
    if (rc != 0 || rr_first(len, &w))
        return -1;
    while (rr_next(len, &w, &r, &sec) == 1) {
        if (sec != 0 || r.type != T_SRV || r.rdlen < 7u)
            continue;
        u32 pr = (u32)(dns_a[r.rd] << 8 | dns_a[r.rd + 1]), wt = (u32)(dns_a[r.rd + 2] << 8 | dns_a[r.rd + 3]);
        u32 off = r.rd + 6u;
        char target[256];
        D.srv_records++;
        if (dns_name(dns_a, len, &off, target, sizeof(target)) || !target[0])
            continue;
        if (!found || pr < best_p || (pr == best_p && wt > best_w)) {
            best_p = pr;
            best_w = wt;
            *port = (u16)(dns_a[r.rd + 4] << 8 | dns_a[r.rd + 5]);
            memcpy(dns_target, target, sizeof(target));
            found = 1;
        }
    }
    if (!found || !*port)
        return -1;
    // the additional section of the same answer
    if (rr_first(len, &w) == 0)
        while (rr_next(len, &w, &r, &sec) == 1)
            if (sec == 2 && r.type == T_A && r.rdlen == 4u && name_eq(r.name, dns_target)) {
                D.a_records++;
                *ip = (u32)dns_a[r.rd] << 24 | (u32)dns_a[r.rd + 1] << 16 | (u32)dns_a[r.rd + 2] << 8 | dns_a[r.rd + 3];
                return 0;
            }
    return dns_a_lookup(dns_target, ip);
}

// RFC 3263 4.1/4.2: NAPTR (SIP+D2U, SIP+D2T with flag "s"), else SRV _sip._udp / _sip._tcp,
// else A on port 5060. O.transport restricts the choice.
static int dns_pcscf(const char *domain, u32 *ip, u16 *port)
{
    u32 len;
    struct rrwalk w;
    struct rr r;
    int sec, rc = dns_ask(domain, T_NAPTR, &len);
    char repl[256], best[256];
    u32 best_o = 0x10000, best_p = 0x10000;
    int best_t = 0;
    D.naptr_rcode = rc;
    if (rc == -2)
        return -2;
    if (rc == 0 && rr_first(len, &w) == 0) {
        while (rr_next(len, &w, &r, &sec) == 1) {
            if (sec != 0 || r.type != T_NAPTR || r.rdlen < 7u)
                continue;
            D.naptr_records++;
            u32 o = (u32)(dns_a[r.rd] << 8 | dns_a[r.rd + 1]), p = (u32)(dns_a[r.rd + 2] << 8 | dns_a[r.rd + 3]);
            u32 off = r.rd + 4u, end = r.rd + r.rdlen;
            const u8 *fl, *sv;
            u32 fll, svl;
            fll = dns_a[off];
            fl = dns_a + off + 1;
            off += 1u + fll;
            if (off >= end)
                continue;
            svl = dns_a[off];
            sv = dns_a + off + 1;
            off += 1u + svl;
            if (off >= end)
                continue;
            off += 1u + dns_a[off]; // regexp
            if (off >= end || dns_name(dns_a, len, &off, repl, sizeof(repl)) || !repl[0])
                continue;
            int s_flag = 0, t = 0;
            for (u32 i = 0; i < fll; i++)
                if (lower((char)fl[i]) == 's')
                    s_flag = 1;
            if (ci_eqn((const char *)sv, svl, "SIP+D2U"))
                t = 1;
            else if (ci_eqn((const char *)sv, svl, "SIP+D2T"))
                t = 2;
            if (!s_flag || !t || (O.transport && O.transport != t))
                continue;
            D.naptr_usable++;
            if (o < best_o || (o == best_o && p < best_p)) {
                best_o = o;
                best_p = p;
                best_t = t;
                memcpy(best, repl, sizeof(repl));
            }
        }
        if (best_t) {
            D.transport = best_t;
            D.via = "naptr";
            rc = dns_srv_lookup(best, ip, port);
            if (rc != -1)
                return rc;
        }
    }
    // No usable NAPTR: SRV for the transports allowed, UDP first.
    for (int t = 1; t <= 2; t++) {
        if (O.transport && O.transport != t)
            continue;
        struct tb b;
        char name[300];
        tb_init(&b, name, sizeof(name));
        tb_s(&b, t == 1 ? "_sip._udp." : "_sip._tcp.");
        tb_s(&b, domain);
        if (b.over)
            continue;
        rc = dns_srv_lookup(name, ip, port);
        wipe(name, sizeof(name));
        if (rc == -2)
            return -2;
        if (rc == 0) {
            D.transport = t;
            D.via = "srv";
            return 0;
        }
    }
    rc = dns_a_lookup(domain, ip);
    if (rc == 0) {
        D.transport = O.transport ? O.transport : 1;
        D.via = "a";
        *port = sip_port();
    }
    return rc;
}

static const char *rcode_word(int rc)
{
    static const char *const W[] = { "noerror", "formerr", "servfail", "nxdomain", "notimp", "refused" };
    return rc == -1 ? "no_answer" : rc == -2 ? "interrupted" : rc == -3 ? "unusable" : rc < 0 ? "not_asked"
           : rc < 6 ? W[rc] : "other";
}

// ---------------------------------------------------------------------------------------------
// SIP messages (RFC 3261): parsing of answers

#define MAX_HDR 96

struct hdr {
    const char *name, *val;
    size_t nl, vl;
};

struct sipm {
    int code;   // a response's status, or 0 for a request
    struct hdr h[MAX_HDR];
    int nh;
};

static char ans_buf[16384]; // the matched answer, kept for parsing
static struct sipm ans;

static int hdr_is(const struct hdr *h, const char *name, const char *compact)
{
    return ci_eqn(h->name, h->nl, name) || (compact && ci_eqn(h->name, h->nl, compact));
}

static const struct hdr *hdr_get(const struct sipm *m, const char *name, const char *compact, int nth)
{
    for (int i = 0; i < m->nh; i++)
        if (hdr_is(&m->h[i], name, compact) && nth-- == 0)
            return &m->h[i];
    return 0;
}

// Parses the head of a message in place (folded lines joined). 0 or -1.
static int sip_parse(char *m, size_t head_len, struct sipm *s)
{
    size_t i = 0;
    memset(s, 0, sizeof(*s));
    for (size_t k = 0; k + 2u < head_len; k++)
        if (m[k] == '\r' && m[k + 1] == '\n' && (m[k + 2] == ' ' || m[k + 2] == '\t'))
            m[k] = m[k + 1] = ' ';
    char *eol = memchr(m, '\r', head_len);
    if (!eol)
        return -1;
    if (head_len >= 12u && !memcmp(m, "SIP/2.0 ", 8)) {
        u32 code;
        if (!parse_u32(m + 8, 3, &code) || code < 100u || code > 699u)
            return -1;
        s->code = (int)code;
    }
    i = (size_t)(eol - m) + 2u;
    while (i < head_len) {
        char *e = memchr(m + i, '\r', head_len - i);
        size_t ll = e ? (size_t)(e - (m + i)) : head_len - i;
        char *colon = memchr(m + i, ':', ll);
        if (ll && colon && s->nh < MAX_HDR) {
            struct hdr *h = &s->h[s->nh++];
            h->name = m + i;
            h->nl = (size_t)(colon - (m + i));
            while (h->nl && (h->name[h->nl - 1] == ' ' || h->name[h->nl - 1] == '\t'))
                h->nl--;
            h->val = colon + 1;
            h->vl = (size_t)((m + i + ll) - h->val);
            while (h->vl && (*h->val == ' ' || *h->val == '\t')) {
                h->val++;
                h->vl--;
            }
            while (h->vl && (h->val[h->vl - 1] == ' ' || h->val[h->vl - 1] == '\t'))
                h->vl--;
        }
        i += ll + 2u;
    }
    return 0;
}

// Finds a parameter ";name=value" (or "name=value" in a comma list) in [v, v+n). The value is
// returned unquoted. 1 found, 0 not.
static int param_get(const char *v, size_t n, const char *name, const char **out, size_t *ol)
{
    size_t nl = strlen(name);
    for (size_t i = 0; i + nl < n; i++) {
        if ((i == 0 || v[i - 1] == ';' || v[i - 1] == ',' || v[i - 1] == ' ') && ci_eqn(v + i, nl, name) &&
            (v[i + nl] == '=' || v[i + nl] == ' ')) {
            size_t k = i + nl;
            while (k < n && v[k] == ' ')
                k++;
            if (k >= n || v[k] != '=')
                continue;
            k++;
            while (k < n && v[k] == ' ')
                k++;
            if (k < n && v[k] == '"') {
                size_t e = k + 1;
                while (e < n && v[e] != '"')
                    e += v[e] == '\\' ? 2u : 1u;
                if (e > n)
                    return 0;
                *out = v + k + 1;
                *ol = e - k - 1;
                return 1;
            }
            size_t e = k;
            while (e < n && v[e] != ';' && v[e] != ',' && v[e] != ' ')
                e++;
            *out = v + k;
            *ol = e - k;
            return 1;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------------------------
// The registration's state

static u32 pcscf_ip;
static u16 pcscf_port;
static int fd_unprot = -1, fd_uc = -1, fd_us = -1, tcp_unprot = -1, tcp_prot = -1;
static u16 port_unprot, port_uc, port_us;
static u32 spi_uc, spi_us;
static int transport_unprot, transport_prot; // 1 udp, 2 tcp
static char call_id[40], from_tag[20];
static u32 cseq;
static u32 expires_asked;
static u32 sip_ignored; // requests and stray packets received and not answered

struct secserver {
    int ok, alg, ealg; // alg 1 hmac-md5-96, 2 hmac-sha-1-96; ealg 0 null, 1 aes-cbc
    u32 q, spi_c, spi_s;
    u16 port_c, port_s;
    u32 offers;
};
static struct secserver sec;
static char sec_verify[1024];

struct challenge {
    int ok, qop; // qop 0 none, 1 auth, 2 auth-int
    char realm[256], nonce[512], opaque[512];
    int has_opaque;
    u32 nonce_bytes;
    u8 rand[16], autn[16];
};
static struct challenge ch;
static u8 aka_res[16], aka_ck[16], aka_ik[16];
static u32 aka_res_len, nc, nc_protected;
static int registered, deregistered;

static const char *const ALG_NAMES[] = { "none", "hmac-md5-96", "hmac-sha-1-96" };
static const char *const EALG_NAMES[] = { "null", "aes-cbc" };

static const char *status_word(int code)
{
    static const struct {
        int code;
        const char *word;
    } W[] = {
        { 100, "trying" }, { 200, "ok" }, { 202, "accepted" }, { 301, "moved" }, { 302, "moved" },
        { 305, "use_proxy" }, { 400, "bad_request" }, { 401, "unauthorized" }, { 403, "forbidden" },
        { 404, "not_found" }, { 405, "method_not_allowed" }, { 407, "proxy_auth_required" },
        { 408, "request_timeout" }, { 413, "too_large" }, { 420, "bad_extension" },
        { 421, "extension_required" }, { 423, "interval_too_brief" }, { 480, "unavailable" },
        { 489, "bad_event" }, { 494, "security_agreement_required" }, { 500, "server_error" },
        { 501, "not_implemented" }, { 502, "bad_gateway" }, { 503, "service_unavailable" },
        { 504, "server_timeout" }, { 513, "message_too_large" }, { 600, "busy_everywhere" },
        { 603, "decline" },
    };
    for (u32 i = 0; i < COUNT(W); i++)
        if (W[i].code == code)
            return W[i].word;
    return code < 200 ? "provisional" : code < 300 ? "success" : "other";
}

// -v: the header field names of a message: letters and '-' only, else "other".
static void print_names(const char *stage, const struct sipm *m)
{
    o_begin("headers");
    o_kv_s("stage", stage);
    o_s(" names=");
    for (int i = 0; i < m->nh; i++) {
        const struct hdr *h = &m->h[i];
        int ok = h->nl && h->nl <= 40u;
        for (size_t k = 0; ok && k < h->nl; k++)
            ok = (h->name[k] >= 'a' && h->name[k] <= 'z') || (h->name[k] >= 'A' && h->name[k] <= 'Z') ||
                 h->name[k] == '-';
        if (i)
            o_c(',');
        if (ok)
            for (size_t k = 0; k < h->nl; k++)
                o_c(lower(h->name[k]));
        else
            o_s("other");
    }
    o_end();
}

// ---------------------------------------------------------------------------------------------
// Building the REGISTER

static char req[8192];

static void rand_hex(char *out, u32 bytes)
{
    u8 r[32];
    rnd(r, bytes);
    hex_of(r, bytes, out);
}

static void tb_security_client(struct tb *b)
{
    static const struct {
        int alg, ealg;
    } OFFERS[] = { { 2, 1 }, { 2, 0 }, { 1, 1 }, { 1, 0 } };
    tb_s(b, "Security-Client: "); // prot=esp and mod=trans are the defaults (TS 24.229 7.2A.7)
    for (u32 i = 0; i < COUNT(OFFERS); i++) {
        if (i)
            tb_s(b, ",");
        tb_s(b, "ipsec-3gpp;spi-c=");
        tb_u(b, spi_uc);
        tb_s(b, ";spi-s=");
        tb_u(b, spi_us);
        tb_s(b, ";port-c=");
        tb_u(b, port_uc);
        tb_s(b, ";port-s=");
        tb_u(b, port_us);
        tb_s(b, ";alg=");
        tb_s(b, ALG_NAMES[OFFERS[i].alg]);
        tb_s(b, ";ealg=");
        tb_s(b, EALG_NAMES[OFFERS[i].ealg]);
    }
    tb_s(b, "\r\n");
}

static void tb_quoted(struct tb *b, const char *s)
{
    tb_s(b, "\"");
    tb_s(b, s);
    tb_s(b, "\"");
}

// The digest response (RFC 2617 3.2.2) with password (RES, or empty with auts). out: 32 hex.
static void digest(const u8 *pw, u32 pwl, const char *method, const char *uri, const char *cnonce, u32 count,
                   char out[33])
{
    struct md5 m;
    u8 h1[16], h2[16], r[16];
    char x1[33], x2[33], ncs[9];
    md5_init(&m);
    md5_add(&m, id_impi, strlen(id_impi));
    md5_add(&m, ":", 1);
    md5_add(&m, ch.realm, strlen(ch.realm));
    md5_add(&m, ":", 1);
    md5_add(&m, pw, pwl);
    md5_end(&m, h1);
    hex_of(h1, 16, x1);
    md5_init(&m);
    md5_add(&m, method, strlen(method));
    md5_add(&m, ":", 1);
    md5_add(&m, uri, strlen(uri));
    if (ch.qop == 2) { // auth-int, empty body
        u8 e[16];
        char xe[33];
        struct md5 z;
        md5_init(&z);
        md5_end(&z, e);
        hex_of(e, 16, xe);
        md5_add(&m, ":", 1);
        md5_add(&m, xe, 32);
    }
    md5_end(&m, h2);
    hex_of(h2, 16, x2);
    md5_init(&m);
    md5_add(&m, x1, 32);
    md5_add(&m, ":", 1);
    md5_add(&m, ch.nonce, strlen(ch.nonce));
    md5_add(&m, ":", 1);
    if (ch.qop) {
        for (int i = 7; i >= 0; i--)
            ncs[7 - i] = "0123456789abcdef"[(count >> (4 * i)) & 15u];
        ncs[8] = 0;
        md5_add(&m, ncs, 8);
        md5_add(&m, ":", 1);
        md5_add(&m, cnonce, strlen(cnonce));
        md5_add(&m, ":", 1);
        md5_add(&m, ch.qop == 2 ? "auth-int" : "auth", ch.qop == 2 ? 8 : 4);
        md5_add(&m, ":", 1);
    }
    md5_add(&m, x2, 32);
    md5_end(&m, r);
    hex_of(r, 16, out);
    wipe(h1, sizeof(h1));
    wipe(x1, sizeof(x1));
}

enum { STAGE_INITIAL, STAGE_RESYNC, STAGE_PROTECTED, STAGE_DEREGISTER };
static const char *const STAGES[] = { "initial", "resync", "protected", "deregister" };
static char cnonce[20], last_cnonce[20];
static int sas_up; // the SAs and policies are in place: protected and de-REGISTER go through them

static int stage_protected(int stage) { return stage >= STAGE_PROTECTED && sas_up; }

// Builds the REGISTER of a stage into req; returns its length (0 on overflow).
static size_t build_register(int stage, const char *branch, const u8 *auts)
{
    struct tb b;
    char uri[300], resp[33];
    int prot = stage_protected(stage);
    int tcp = prot ? transport_prot == 2 : transport_unprot == 2;
    u16 port = prot ? port_us : tcp ? 0 : port_unprot;
    tb_init(&b, uri, sizeof(uri));
    tb_s(&b, "sip:");
    tb_s(&b, id_domain);
    tb_init(&b, req, sizeof(req));
    tb_s(&b, "REGISTER ");
    tb_s(&b, uri);
    tb_s(&b, " SIP/2.0\r\nVia: SIP/2.0/");
    tb_s(&b, tcp ? "TCP " : "UDP ");
    tb_ip(&b, E.ip);
    if (port) {
        tb_s(&b, ":");
        tb_u(&b, port);
    }
    tb_s(&b, ";branch=");
    tb_s(&b, branch);
    tb_s(&b, ";rport\r\nMax-Forwards: 70\r\nFrom: <");
    tb_s(&b, id_impu);
    tb_s(&b, ">;tag=");
    tb_s(&b, from_tag);
    tb_s(&b, "\r\nTo: <");
    tb_s(&b, id_impu);
    tb_s(&b, ">\r\nCall-ID: ");
    tb_s(&b, call_id);
    tb_s(&b, "\r\nCSeq: ");
    tb_u(&b, cseq);
    tb_s(&b, " REGISTER\r\nContact: <sip:");
    if (id_user[0]) {
        tb_s(&b, id_user);
        tb_s(&b, "@");
    }
    tb_ip(&b, E.ip);
    if (prot ? port_us : port_unprot) {
        tb_s(&b, ":");
        tb_u(&b, prot ? port_us : port_unprot);
    }
    if (tcp)
        tb_s(&b, ";transport=tcp");
    tb_s(&b, ">;+sip.instance=\"<");
    tb_s(&b, id_instance);
    tb_s(&b, ">\";+g.3gpp.icsi-ref=\"urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel\"");
    if (stage == STAGE_DEREGISTER)
        tb_s(&b, ";expires=0");
    tb_s(&b, "\r\nExpires: ");
    tb_u(&b, stage == STAGE_DEREGISTER ? 0 : expires_asked);
    tb_s(&b, "\r\nSupported: path, sec-agree\r\nRequire: sec-agree\r\nProxy-Require: sec-agree\r\n");
    tb_s(&b, "Authorization: Digest username=");
    tb_quoted(&b, id_impi);
    if (stage == STAGE_INITIAL || !ch.ok) {
        tb_s(&b, ",realm=");
        tb_quoted(&b, id_domain);
        tb_s(&b, ",uri=");
        tb_quoted(&b, uri);
        tb_s(&b, ",nonce=\"\",response=\"\",algorithm=AKAv1-MD5\r\n");
    } else {
        u32 count = ++nc;
        rand_hex(cnonce, 8);
        if (stage == STAGE_RESYNC)
            digest((const u8 *)"", 0, "REGISTER", uri, cnonce, count, resp);
        else
            digest(aka_res, aka_res_len, "REGISTER", uri, cnonce, count, resp);
        memcpy(last_cnonce, cnonce, sizeof(cnonce));
        tb_s(&b, ",realm=");
        tb_quoted(&b, ch.realm);
        tb_s(&b, ",nonce=");
        tb_quoted(&b, ch.nonce);
        tb_s(&b, ",uri=");
        tb_quoted(&b, uri);
        tb_s(&b, ",response=");
        tb_quoted(&b, resp);
        tb_s(&b, ",algorithm=AKAv1-MD5");
        if (ch.qop) {
            char ncs[9];
            for (int i = 7; i >= 0; i--)
                ncs[7 - i] = "0123456789abcdef"[(count >> (4 * i)) & 15u];
            ncs[8] = 0;
            tb_s(&b, ",cnonce=");
            tb_quoted(&b, cnonce);
            tb_s(&b, ch.qop == 2 ? ",qop=auth-int,nc=" : ",qop=auth,nc=");
            tb_s(&b, ncs);
        }
        if (ch.has_opaque) {
            tb_s(&b, ",opaque=");
            tb_quoted(&b, ch.opaque);
        }
        if (auts) {
            tb_s(&b, ",auts=\"");
            tb_b64(&b, auts, 14);
            tb_s(&b, "\"");
        }
        tb_s(&b, "\r\n");
        wipe(resp, sizeof(resp));
    }
    tb_security_client(&b);
    if (prot) {
        tb_s(&b, "Security-Verify: ");
        tb_s(&b, sec_verify);
        tb_s(&b, "\r\n");
    }
    tb_s(&b, "Content-Length: 0\r\n\r\n");
    wipe(uri, sizeof(uri));
    return b.over ? 0 : b.n;
}

// ---------------------------------------------------------------------------------------------
// Sending a REGISTER and waiting for its final answer (UDP with timers E and F of RFC 3261
// 17.1.2.2, or TCP)

#define T1 500u
#define T2 4000u
#define TIMER_F 32000u

static char rx[32768];
static size_t rx_len;

// The answer to (branch, cseq)? Copies a matching final or provisional answer to ans_buf/ans.
static int take_message(char *m, size_t len, const char *branch, u32 want_cseq)
{
    struct sipm s;
    char *end = 0;
    for (size_t i = 0; i + 3u < len; i++)
        if (m[i] == '\r' && m[i + 1] == '\n' && m[i + 2] == '\r' && m[i + 3] == '\n') {
            end = m + i + 2;
            break;
        }
    if (!end || len >= sizeof(ans_buf))
        return 0;
    memcpy(ans_buf, m, len);
    if (sip_parse(ans_buf, (size_t)(end - m), &s) || !s.code) {
        sip_ignored++;
        return 0;
    }
    const struct hdr *v = hdr_get(&s, "Via", "v", 0), *c = hdr_get(&s, "CSeq", 0, 0),
                     *id = hdr_get(&s, "Call-ID", "i", 0);
    const char *br;
    size_t brl;
    u32 n;
    size_t k = 0;
    if (!v || !c || !id || !ci_eqn(id->val, id->vl, call_id))
        goto other;
    while (k < c->vl && c->val[k] >= '0' && c->val[k] <= '9')
        k++;
    if (!parse_u32(c->val, k, &n) || n != want_cseq || !param_get(v->val, v->vl, "branch", &br, &brl) ||
        !ci_eqn(br, brl, branch))
        goto other;
    ans = s;
    return s.code;
other:
    sip_ignored++;
    return 0;
}

struct sendinfo {
    u32 ms, retransmits, provisional;
};

// Returns the final status (>= 200), 0 no final answer in time, -1 signal, -2 send or connection
// failure.
static int transact(int prot, const char *branch, size_t len, struct sendinfo *si)
{
    int tcp = prot ? transport_prot == 2 : transport_unprot == 2;
    int *tfd = prot ? &tcp_prot : &tcp_unprot;
    int fds[2], nfds;
    u16 dport = prot ? sec.port_s : pcscf_port;
    struct sockaddr_in to;
    u32 start = now_ms(), interval = T1, next = start + T1;
    sin_of(&to, pcscf_ip, dport);
    memset(si, 0, sizeof(*si));
    if (tcp) {
        if (*tfd < 0)
            *tfd = tcp_connect(prot ? port_uc : 0, pcscf_ip, dport);
        if (*tfd < 0)
            return -2;
        rx_len = 0;
        if (send_all(*tfd, req, len))
            return -2;
        fds[0] = *tfd;
        nfds = 1;
    } else {
        int fd = prot ? fd_uc : fd_unprot;
        if (sendto(fd, req, len, 0, (struct sockaddr *)&to, sizeof(to)) != (ssize_t)len)
            return -2;
        fds[0] = fd;
        fds[1] = fd_us;
        nfds = prot ? 2 : 1;
    }
    for (;;) {
        u32 now = now_ms(), used = now - start;
        int left = used >= TIMER_F ? 0 : (int)(TIMER_F - used);
        if (left > time_left())
            left = time_left();
        if (left <= 0) {
            si->ms = now_ms() - start;
            return 0;
        }
        int wait = left;
        if (!tcp && (int)(next - now) < wait)
            wait = (int)(next - now) < 0 ? 0 : (int)(next - now);
        int w = wait_in(fds, nfds, wait);
        if (w == -2)
            return -1;
        if (w == -1) {
            if (!tcp && (int)(now_ms() - next) >= 0) {
                int fd = prot ? fd_uc : fd_unprot;
                if (sendto(fd, req, len, 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)len)
                    si->retransmits++;
                interval = si->provisional ? T2 : (interval * 2u > T2 ? T2 : interval * 2u);
                next = now_ms() + interval;
            }
            continue;
        }
        int code = 0;
        if (tcp) {
            ssize_t r = recv(fds[0], rx + rx_len, sizeof(rx) - rx_len, 0);
            if (r < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            if (r <= 0)
                return -2;
            rx_len += (size_t)r;
            for (;;) { // whole messages: head, then Content-Length bytes
                size_t head = 0, body = 0;
                for (size_t i = 0; i + 3u < rx_len; i++)
                    if (rx[i] == '\r' && rx[i + 1] == '\n' && rx[i + 2] == '\r' && rx[i + 3] == '\n') {
                        head = i + 4u;
                        break;
                    }
                if (!head)
                    break;
                for (size_t i = 0; i + 15u < head; i++) {
                    if ((i == 0 || rx[i - 1] == '\n') &&
                        (ci_eqn(rx + i, 15, "content-length:") || ci_eqn(rx + i, 2, "l:"))) {
                        size_t k = i + (rx[i + 1] == ':' ? 2u : 15u);
                        u32 v = 0;
                        while (rx[k] == ' ')
                            k++;
                        while (rx[k] >= '0' && rx[k] <= '9' && v < 100000u)
                            v = v * 10u + (u32)(rx[k++] - '0');
                        body = v;
                        break;
                    }
                }
                if (rx_len < head + body)
                    break;
                int c = take_message(rx, head + body, branch, cseq);
                memmove(rx, rx + head + body, rx_len - head - body);
                rx_len -= head + body;
                if (c >= 100 && c < 200)
                    si->provisional++;
                else if (c)
                    code = c;
                if (code)
                    break;
            }
            if (rx_len == sizeof(rx))
                return -2;
        } else {
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            ssize_t r = recvfrom(fds[w], rx, sizeof(rx) - 1, 0, (struct sockaddr *)&from, &fl);
            if (r <= 0)
                continue;
            if (from.sin_addr.s_addr != to.sin_addr.s_addr) {
                sip_ignored++;
                continue;
            }
            int c = take_message(rx, (size_t)r, branch, cseq);
            if (c >= 100 && c < 200)
                si->provisional++;
            else if (c)
                code = c;
        }
        wipe(rx, sizeof(rx));
        if (code) {
            si->ms = now_ms() - start;
            return code;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Reading the 401: the AKA challenge and the Security-Server header

static int copy_unq(const char *v, size_t n, char *out, size_t cap)
{
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (v[i] == '\\' && i + 1 < n)
            i++;
        if (k + 1 >= cap)
            return -1;
        out[k++] = v[i];
    }
    out[k] = 0;
    return 0;
}

static int read_challenge(void)
{
    memset(&ch, 0, sizeof(ch));
    u32 challenges = 0;
    int aka2 = 0;
    for (int i = 0; i < ans.nh; i++) {
        const struct hdr *h = &ans.h[i];
        const char *v;
        size_t vl;
        if (!hdr_is(h, "WWW-Authenticate", 0))
            continue;
        challenges++;
        if (h->vl < 7u || !ci_eqn(h->val, 6, "digest") || (h->val[6] != ' ' && h->val[6] != '\t'))
            continue;
        if (!param_get(h->val + 7, h->vl - 7, "algorithm", &v, &vl))
            continue;
        if (ci_eqn(v, vl, "AKAv2-MD5"))
            aka2 = 1;
        if (!ci_eqn(v, vl, "AKAv1-MD5") || ch.ok)
            continue;
        if (!param_get(h->val + 7, h->vl - 7, "nonce", &v, &vl) || copy_unq(v, vl, ch.nonce, sizeof(ch.nonce)))
            continue;
        if (!param_get(h->val + 7, h->vl - 7, "realm", &v, &vl) || copy_unq(v, vl, ch.realm, sizeof(ch.realm)))
            continue;
        if (param_get(h->val + 7, h->vl - 7, "opaque", &v, &vl) && !copy_unq(v, vl, ch.opaque, sizeof(ch.opaque)))
            ch.has_opaque = 1;
        if (param_get(h->val + 7, h->vl - 7, "qop", &v, &vl)) {
            for (size_t k = 0; k < vl; k++) {
                size_t e = k;
                while (e < vl && v[e] != ',' && v[e] != ' ')
                    e++;
                if (ci_eqn(v + k, e - k, "auth"))
                    ch.qop = 1;
                else if (ci_eqn(v + k, e - k, "auth-int") && !ch.qop)
                    ch.qop = 2;
                k = e;
            }
        }
        u8 nb[384];
        int n = b64_dec(ch.nonce, strlen(ch.nonce), nb, sizeof(nb));
        if (n < 32)
            continue;
        memcpy(ch.rand, nb, 16);
        memcpy(ch.autn, nb + 16, 16);
        ch.nonce_bytes = (u32)n;
        wipe(nb, sizeof(nb));
        ch.ok = 1;
    }
    o_begin("challenge");
    o_kv_u("www_authenticate", challenges);
    o_kv_s("algorithm", ch.ok ? "akav1-md5" : aka2 ? "akav2-md5_unsupported" : "none_usable");
    if (ch.ok) {
        o_kv_s("qop", ch.qop == 1 ? "auth" : ch.qop == 2 ? "auth-int" : "none");
        o_kv_u("nonce_bytes", ch.nonce_bytes);
        o_kv_yes("server_data", ch.nonce_bytes > 32u);
        o_kv_yes("opaque", ch.has_opaque);
        o_kv_s("realm", strcmp(ch.realm, id_domain) == 0 ? "home_domain" : "other");
    }
    o_end();
    return ch.ok ? 0 : -1;
}

// Security-Server: every entry; the usable one with the highest q is chosen. Security-Verify is
// the same entries, in the same order.
static int read_security_server(void)
{
    struct tb vb;
    memset(&sec, 0, sizeof(sec));
    tb_init(&vb, sec_verify, sizeof(sec_verify));
    for (int i = 0; i < ans.nh; i++) {
        const struct hdr *h = &ans.h[i];
        if (!hdr_is(h, "Security-Server", 0))
            continue;
        if (vb.n)
            tb_s(&vb, ", ");
        tb_mem(&vb, h->val, h->vl);
        for (size_t k = 0; k < h->vl;) {
            size_t e = k;
            int inq = 0;
            while (e < h->vl && (inq || h->val[e] != ',')) {
                if (h->val[e] == '"')
                    inq = !inq;
                e++;
            }
            const char *s = h->val + k, *v;
            size_t n = e - k, vl, m = 0;
            struct secserver c;
            memset(&c, 0, sizeof(c));
            sec.offers++;
            while (n && *s == ' ') {
                s++;
                n--;
            }
            while (m < n && s[m] != ';' && s[m] != ' ')
                m++;
            k = e + 1;
            c.q = 1000;
            if (!ci_eqn(s, m, "ipsec-3gpp"))
                continue;
            if (param_get(s, n, "q", &v, &vl)) { // q as thousandths
                u32 q = 0, scale = 1000;
                int dot = 0;
                for (size_t j = 0; j < vl; j++) {
                    if (v[j] == '.')
                        dot = 1;
                    else if (v[j] >= '0' && v[j] <= '9') {
                        if (!dot)
                            q = q * 10u + (u32)(v[j] - '0') * 1000u;
                        else if (scale > 1u) {
                            scale /= 10u;
                            q += (u32)(v[j] - '0') * scale;
                        }
                    }
                }
                c.q = q;
            }
            if (param_get(s, n, "prot", &v, &vl) && !ci_eqn(v, vl, "esp"))
                continue;
            if (param_get(s, n, "mod", &v, &vl) && !ci_eqn(v, vl, "trans"))
                continue;
            if (!param_get(s, n, "alg", &v, &vl))
                continue;
            c.alg = ci_eqn(v, vl, "hmac-md5-96") ? 1 : ci_eqn(v, vl, "hmac-sha-1-96") ? 2 : 0;
            c.ealg = 0;
            if (param_get(s, n, "ealg", &v, &vl))
                c.ealg = ci_eqn(v, vl, "null") ? 0 : ci_eqn(v, vl, "aes-cbc") ? 1 : -1;
            u32 pc, ps;
            if (!c.alg || c.ealg < 0 || !param_get(s, n, "spi-c", &v, &vl) || !parse_u32(v, vl, &c.spi_c) ||
                !param_get(s, n, "spi-s", &v, &vl) || !parse_u32(v, vl, &c.spi_s) ||
                !param_get(s, n, "port-c", &v, &vl) || !parse_u32(v, vl, &pc) || !pc || pc > 65535u ||
                !param_get(s, n, "port-s", &v, &vl) || !parse_u32(v, vl, &ps) || !ps || ps > 65535u)
                continue;
            c.port_c = (u16)pc;
            c.port_s = (u16)ps;
            c.ok = 1;
            if (!sec.ok || c.q > sec.q) {
                u32 offers = sec.offers;
                sec = c;
                sec.offers = offers;
            }
        }
    }
    o_begin("secagree");
    o_kv_u("server_offers", sec.offers);
    if (sec.ok) {
        o_kv_s("chosen", "ipsec-3gpp");
        o_kv_s("alg", ALG_NAMES[sec.alg]);
        o_kv_s("ealg", EALG_NAMES[sec.ealg]);
        o_kv_u("server_port_c", sec.port_c);
        o_kv_u("server_port_s", sec.port_s);
    } else {
        o_kv_s("chosen", vb.n ? "none_usable" : "no_security_server");
    }
    o_end();
    return sec.ok && !vb.over ? 0 : -1;
}

// ---------------------------------------------------------------------------------------------
// XFRM: four ESP transport-mode SAs and four policies (TS 33.203 7.1). Layouts as in
// <linux/xfrm.h>; the ARM build checks them against the NDK's header.

typedef struct {
    u32 w[4];
} k_xaddr;

struct k_xsel {
    k_xaddr daddr, saddr;
    u16 dport, dport_mask, sport, sport_mask, family;
    u8 prefixlen_d, prefixlen_s, proto;
    int32_t ifindex;
    u32 user;
};

struct k_xid {
    k_xaddr daddr;
    u32 spi;
    u8 proto;
};

struct k_xlft_cfg {
    u64 soft_byte_limit, hard_byte_limit, soft_packet_limit, hard_packet_limit;
    u64 soft_add_expires_seconds, hard_add_expires_seconds, soft_use_expires_seconds, hard_use_expires_seconds;
};

struct k_xlft_cur {
    u64 bytes, packets, add_time, use_time;
};

struct k_xsa_info {
    struct k_xsel sel;
    struct k_xid id;
    k_xaddr saddr;
    struct k_xlft_cfg lft;
    struct k_xlft_cur curlft;
    u32 stats[3];
    u32 seq, reqid;
    u16 family;
    u8 mode, replay_window, flags;
};

struct k_xsa_id {
    k_xaddr daddr;
    u32 spi;
    u16 family;
    u8 proto;
};

struct k_xpol_info {
    struct k_xsel sel;
    struct k_xlft_cfg lft;
    struct k_xlft_cur curlft;
    u32 priority, index;
    u8 dir, action, flags, share;
};

struct k_xpol_id {
    struct k_xsel sel;
    u32 index;
    u8 dir;
};

struct k_xtmpl {
    struct k_xid id;
    u16 family;
    k_xaddr saddr;
    u32 reqid;
    u8 mode, share, optional;
    u32 aalgos, ealgos, calgos;
};

_Static_assert(sizeof(struct k_xsel) == 56, "xfrm_selector");
_Static_assert(sizeof(struct k_xsa_info) == 224 && offsetof(struct k_xsa_info, lft) == 96 &&
                   offsetof(struct k_xsa_info, reqid) == 208 && offsetof(struct k_xsa_info, mode) == 214,
               "xfrm_usersa_info");
_Static_assert(sizeof(struct k_xsa_id) == 24, "xfrm_usersa_id");
_Static_assert(sizeof(struct k_xpol_info) == 168 && offsetof(struct k_xpol_info, dir) == 160, "xfrm_userpolicy_info");
_Static_assert(sizeof(struct k_xpol_id) == 64, "xfrm_userpolicy_id");
_Static_assert(sizeof(struct k_xtmpl) == 64 && offsetof(struct k_xtmpl, saddr) == 28 &&
                   offsetof(struct k_xtmpl, aalgos) == 52,
               "xfrm_user_tmpl");
#ifndef IMS_REG_HOST
_Static_assert(sizeof(struct k_xsel) == sizeof(struct xfrm_selector) &&
                   offsetof(struct k_xsel, ifindex) == offsetof(struct xfrm_selector, ifindex),
               "selector");
_Static_assert(sizeof(struct k_xsa_info) == sizeof(struct xfrm_usersa_info) &&
                   offsetof(struct k_xsa_info, saddr) == offsetof(struct xfrm_usersa_info, saddr) &&
                   offsetof(struct k_xsa_info, lft) == offsetof(struct xfrm_usersa_info, lft) &&
                   offsetof(struct k_xsa_info, seq) == offsetof(struct xfrm_usersa_info, seq) &&
                   offsetof(struct k_xsa_info, reqid) == offsetof(struct xfrm_usersa_info, reqid) &&
                   offsetof(struct k_xsa_info, family) == offsetof(struct xfrm_usersa_info, family) &&
                   offsetof(struct k_xsa_info, mode) == offsetof(struct xfrm_usersa_info, mode) &&
                   offsetof(struct k_xsa_info, replay_window) == offsetof(struct xfrm_usersa_info, replay_window),
               "usersa_info");
_Static_assert(sizeof(struct k_xsa_id) == sizeof(struct xfrm_usersa_id) &&
                   offsetof(struct k_xsa_id, proto) == offsetof(struct xfrm_usersa_id, proto),
               "usersa_id");
_Static_assert(sizeof(struct k_xpol_info) == sizeof(struct xfrm_userpolicy_info) &&
                   offsetof(struct k_xpol_info, priority) == offsetof(struct xfrm_userpolicy_info, priority) &&
                   offsetof(struct k_xpol_info, dir) == offsetof(struct xfrm_userpolicy_info, dir),
               "userpolicy_info");
_Static_assert(sizeof(struct k_xpol_id) == sizeof(struct xfrm_userpolicy_id) &&
                   offsetof(struct k_xpol_id, dir) == offsetof(struct xfrm_userpolicy_id, dir),
               "userpolicy_id");
_Static_assert(sizeof(struct k_xtmpl) == sizeof(struct xfrm_user_tmpl) &&
                   offsetof(struct k_xtmpl, reqid) == offsetof(struct xfrm_user_tmpl, reqid) &&
                   offsetof(struct k_xtmpl, aalgos) == offsetof(struct xfrm_user_tmpl, aalgos),
               "user_tmpl");
_Static_assert(XFRM_MSG_NEWSA == 0x10 && XFRM_MSG_DELSA == 0x11 && XFRM_MSG_NEWPOLICY == 0x13 &&
                   XFRM_MSG_DELPOLICY == 0x14 && XFRMA_ALG_CRYPT == 2 && XFRMA_TMPL == 5 &&
                   XFRMA_ALG_AUTH_TRUNC == 20 && XFRM_POLICY_IN == 0 && XFRM_POLICY_OUT == 1 &&
                   XFRM_MODE_TRANSPORT == 0,
               "xfrm numbers");
#endif

#define K_MSG_NEWSA 0x10
#define K_MSG_DELSA 0x11
#define K_MSG_NEWPOLICY 0x13
#define K_MSG_DELPOLICY 0x14
#define K_ATTR_ALG_CRYPT 2
#define K_ATTR_TMPL 5
#define K_ATTR_ALG_AUTH_TRUNC 20
#define K_DIR_IN 0
#define K_DIR_OUT 1
#define K_NLMSG_ERROR 2
#define K_F_REQUEST 0x1
#define K_F_ACK 0x4
#define K_INF 0xFFFFFFFFFFFFFFFFull
#define K_ESP 50
#define K_AF_INET 2
#define POLICY_PRIORITY 1000u

struct xsa {
    int out;
    u32 src, dst, spi, reqid;
    u16 sport, dport;
    int has_sa, has_pol;
};
static struct xsa xs[4];
static int nxs;
static u32 xfrm_removed_sa, xfrm_removed_pol, xfrm_remove_errors;

static u8 nl[1024];
static u32 nl_len, nl_seq;

static void nl_start(u16 type, u16 flags)
{
    memset(nl, 0, sizeof(nl));
    nl_len = 16;
    nl[4] = (u8)type;
    nl[5] = (u8)(type >> 8);
    nl[6] = (u8)flags;
    nl[7] = (u8)(flags >> 8);
}

static void nl_put(const void *p, u32 n)
{
    memcpy(nl + nl_len, p, n);
    nl_len += (n + 3u) & ~3u;
}

static void nl_attr(u16 type, const void *p, u32 n)
{
    u16 h[2] = { (u16)(4u + n), type };
    memcpy(nl + nl_len, h, 4);
    memcpy(nl + nl_len + 4, p, n);
    nl_len += (4u + n + 3u) & ~3u;
}

#define NLK_XFRM 0 // the two netlink families this program speaks
#define NLK_RT 1
#define K_NETLINK_RT 0 // rtnetlink's protocol number in <linux/netlink.h>

#ifdef IMS_REG_HOST
static u32 nl_count[2];

// Host: the request is written as one hex line to --xfrm-log (XFRM) or --rtnl-log (policy rule
// and table entry); the answer is "done", or -EEXIST for the request numbered --xfrm-fail or
// --rtnl-fail.
static int nl_talk_on(int k)
{
    u32 seq = ++nl_seq;
    const char *log = k == NLK_RT ? O.rtnl_log : O.xfrm_log;
    u32 fail = k == NLK_RT ? O.rtnl_fail : O.xfrm_fail;
    memcpy(nl, &nl_len, 4);
    memcpy(nl + 8, &seq, 4);
    nl_count[k]++;
    if (log) {
        static char line[2 * sizeof(nl) + 8];
        int fd = open(log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
        hex_of(nl, nl_len, line + 3);
        memcpy(line, "NL ", 3);
        line[3 + 2 * nl_len] = '\n';
        if (fd >= 0) {
            if (write(fd, line, 4u + 2u * nl_len) < 0)
                o_kv_s("log", "failed");
            close(fd);
        }
        wipe(line, sizeof(line));
    }
    wipe(nl, sizeof(nl));
    return fail && nl_count[k] == fail ? -EEXIST : 0;
}
static void nl_close(void) {}
#else
static int nl_fds[2] = { -1, -1 };

// Sends the request and reads the kernel's acknowledgement. 0 or -errno.
static int nl_talk_on(int which)
{
    struct sockaddr_nl k;
    u32 seq = ++nl_seq;
    static u8 r[4096];
    int nl_fd = nl_fds[which];
    memcpy(nl, &nl_len, 4);
    memcpy(nl + 8, &seq, 4);
    if (nl_fd < 0) {
        nl_fd = nl_fds[which] = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, which == NLK_RT ? K_NETLINK_RT : NETLINK_XFRM);
        memset(&k, 0, sizeof(k));
        k.nl_family = AF_NETLINK;
        if (nl_fd < 0 || bind(nl_fd, (struct sockaddr *)&k, sizeof(k)) < 0) {
            wipe(nl, sizeof(nl));
            return nl_fd < 0 ? -errno : -EADDRNOTAVAIL;
        }
    }
    memset(&k, 0, sizeof(k));
    k.nl_family = AF_NETLINK;
    ssize_t s = sendto(nl_fd, nl, nl_len, 0, (struct sockaddr *)&k, sizeof(k));
    wipe(nl, sizeof(nl));
    if (s != (ssize_t)nl_len)
        return -errno;
    u32 start = now_ms();
    for (;;) {
        int left = 3000 - (int)(now_ms() - start);
        if (left <= 0)
            return -ETIMEDOUT;
        struct pollfd p = { nl_fd, POLLIN, 0 };
        int pr = poll(&p, 1, left);
        if (pr < 0 && errno == EINTR)
            continue;
        if (pr <= 0)
            return -ETIMEDOUT;
        ssize_t n = recv(nl_fd, r, sizeof(r), 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 16)
            return -EIO;
        for (u32 off = 0; off + 16u <= (u32)n;) {
            u32 ml, ms;
            u16 mt;
            memcpy(&ml, r + off, 4);
            memcpy(&mt, r + off + 4, 2);
            memcpy(&ms, r + off + 8, 4);
            if (ml < 16u || off + ml > (u32)n)
                break;
            if (ms == seq && mt == K_NLMSG_ERROR && ml >= 20u) {
                int32_t e;
                memcpy(&e, r + off + 16, 4);
                return e;
            }
            off += (ml + 3u) & ~3u;
        }
    }
}
static void nl_close(void)
{
    for (int i = 0; i < 2; i++) {
        if (nl_fds[i] >= 0)
            close(nl_fds[i]);
        nl_fds[i] = -1;
    }
}
#endif

static int nl_talk(void) { return nl_talk_on(NLK_XFRM); }
static int rt_talk(void) { return nl_talk_on(NLK_RT); }

static void addr4(k_xaddr *a, u32 ip)
{
    memset(a, 0, sizeof(*a));
    a->w[0] = htonl(ip);
}

static void sel_of(const struct xsa *x, struct k_xsel *s, int ports)
{
    memset(s, 0, sizeof(*s));
    addr4(&s->daddr, x->dst);
    addr4(&s->saddr, x->src);
    if (ports) {
        s->dport = htons(x->dport);
        s->sport = htons(x->sport);
        s->dport_mask = s->sport_mask = 0xFFFF;
    }
    s->family = K_AF_INET;
    s->prefixlen_d = s->prefixlen_s = 32;
}

static void lft_of(struct k_xlft_cfg *l)
{
    l->soft_byte_limit = l->hard_byte_limit = l->soft_packet_limit = l->hard_packet_limit = K_INF;
    l->hard_add_expires_seconds = O.timeout_s + 300u; // in case the program is killed
}

static int xfrm_new_sa(const struct xsa *x, const u8 *ik_esp, u32 ik_len, const u8 *ck_esp, u32 ck_len)
{
    struct k_xsa_info i;
    u8 a[72 + 20 + 4], e[68 + 16 + 4];
    memset(&i, 0, sizeof(i));
    sel_of(x, &i.sel, 0);
    addr4(&i.id.daddr, x->dst);
    i.id.spi = htonl(x->spi);
    i.id.proto = K_ESP;
    addr4(&i.saddr, x->src);
    lft_of(&i.lft);
    i.reqid = x->reqid;
    i.family = K_AF_INET;
    i.mode = 0; // transport
    i.replay_window = 32;
    memset(a, 0, sizeof(a));
    memset(e, 0, sizeof(e));
    const char *an = sec.alg == 1 ? "hmac(md5)" : "hmac(sha1)", *en = sec.ealg ? "cbc(aes)" : "ecb(cipher_null)";
    u32 v = ik_len * 8u, trunc = 96;
    memcpy(a, an, strlen(an));
    memcpy(a + 64, &v, 4);
    memcpy(a + 68, &trunc, 4);
    memcpy(a + 72, ik_esp, ik_len);
    v = ck_len * 8u;
    memcpy(e, en, strlen(en));
    memcpy(e + 64, &v, 4);
    if (ck_len)
        memcpy(e + 68, ck_esp, ck_len);
    nl_start(K_MSG_NEWSA, K_F_REQUEST | K_F_ACK);
    nl_put(&i, sizeof(i));
    nl_attr(K_ATTR_ALG_AUTH_TRUNC, a, 72u + ik_len);
    nl_attr(K_ATTR_ALG_CRYPT, e, 68u + ck_len);
    wipe(a, sizeof(a));
    wipe(e, sizeof(e));
    return nl_talk();
}

static int xfrm_new_policy(const struct xsa *x)
{
    struct k_xpol_info p;
    struct k_xtmpl t;
    memset(&p, 0, sizeof(p));
    memset(&t, 0, sizeof(t));
    sel_of(x, &p.sel, 1);
    lft_of(&p.lft);
    p.priority = POLICY_PRIORITY;
    p.dir = x->out ? K_DIR_OUT : K_DIR_IN;
    p.action = 0; // allow
    addr4(&t.id.daddr, x->dst);
    t.id.spi = htonl(x->spi);
    t.id.proto = K_ESP;
    t.family = K_AF_INET;
    addr4(&t.saddr, x->src);
    t.reqid = x->reqid;
    t.mode = 0;
    t.aalgos = t.ealgos = t.calgos = 0xFFFFFFFFu;
    nl_start(K_MSG_NEWPOLICY, K_F_REQUEST | K_F_ACK);
    nl_put(&p, sizeof(p));
    nl_attr(K_ATTR_TMPL, &t, sizeof(t));
    return nl_talk();
}

static int xfrm_del_policy(const struct xsa *x)
{
    struct k_xpol_id p;
    memset(&p, 0, sizeof(p));
    sel_of(x, &p.sel, 1);
    p.dir = x->out ? K_DIR_OUT : K_DIR_IN;
    nl_start(K_MSG_DELPOLICY, K_F_REQUEST | K_F_ACK);
    nl_put(&p, sizeof(p));
    return nl_talk();
}

static int xfrm_del_sa(const struct xsa *x)
{
    struct k_xsa_id s;
    memset(&s, 0, sizeof(s));
    addr4(&s.daddr, x->dst);
    s.spi = htonl(x->spi);
    s.family = K_AF_INET;
    s.proto = K_ESP;
    nl_start(K_MSG_DELSA, K_F_REQUEST | K_F_ACK);
    nl_put(&s, sizeof(s));
    return nl_talk();
}

static void xfrm_remove(void)
{
    for (int i = 0; i < nxs; i++)
        if (xs[i].has_pol) {
            if (xfrm_del_policy(&xs[i]))
                xfrm_remove_errors++;
            else
                xfrm_removed_pol++;
            xs[i].has_pol = 0;
        }
    for (int i = 0; i < nxs; i++)
        if (xs[i].has_sa) {
            if (xfrm_del_sa(&xs[i]))
                xfrm_remove_errors++;
            else
                xfrm_removed_sa++;
            xs[i].has_sa = 0;
        }
}

// The four SAs (inbound SPIs are the receiver's: ours from Security-Client, the P-CSCF's from
// Security-Server) and their policies. TS 33.203 Annex H: IK_ESP = IK (hmac-md5-96) or
// IK || 32 zero bits (hmac-sha-1-96); CK_ESP = CK (aes-cbc) or none (null).
static int xfrm_setup(void)
{
    u8 ik_esp[20], ck_esp[16];
    u32 ik_len = sec.alg == 1 ? 16u : 20u, ck_len = sec.ealg ? 16u : 0u, start = now_ms();
    int r = 0;
    const char *step = "sa";
    memset(ik_esp, 0, sizeof(ik_esp));
    memcpy(ik_esp, aka_ik, 16);
    memcpy(ck_esp, aka_ck, 16);
    u32 base = 0x10000000u | (rnd32() & 0x0FFFFFF0u);
    struct xsa plan[4] = {
        { 1, E.ip, pcscf_ip, sec.spi_s, base + 1u, port_uc, sec.port_s, 0, 0 },
        { 1, E.ip, pcscf_ip, sec.spi_c, base + 2u, port_us, sec.port_c, 0, 0 },
        { 0, pcscf_ip, E.ip, spi_uc, base + 3u, sec.port_s, port_uc, 0, 0 },
        { 0, pcscf_ip, E.ip, spi_us, base + 4u, sec.port_c, port_us, 0, 0 },
    };
    memcpy(xs, plan, sizeof(plan));
    nxs = 4;
    for (int i = 0; i < nxs && !r; i++)
        if ((r = xfrm_new_sa(&xs[i], ik_esp, ik_len, ck_esp, ck_len)) == 0)
            xs[i].has_sa = 1;
    if (!r)
        step = "policy";
    for (int i = 0; i < nxs && !r; i++)
        if ((r = xfrm_new_policy(&xs[i])) == 0)
            xs[i].has_pol = 1;
    wipe(ik_esp, sizeof(ik_esp));
    wipe(ck_esp, sizeof(ck_esp));
    u32 sas = 0, pols = 0;
    for (int i = 0; i < nxs; i++) {
        sas += xs[i].has_sa ? 1u : 0u;
        pols += xs[i].has_pol ? 1u : 0u;
    }
    o_begin("xfrm");
    o_kv_s("outcome", r ? "failed" : "ok");
    if (r) {
        o_kv_s("step", step);
        o_kv_u("errno", (u32)-r);
    }
    o_kv_u("states", sas);
    o_kv_u("policies", pols);
    o_kv_s("mode", "transport");
    o_kv_s("auth", sec.alg == 1 ? "hmac-md5-96" : "hmac-sha-1-96");
    o_kv_s("enc", sec.ealg ? "aes-cbc" : "null");
    o_kv_u("ms", now_ms() - start);
    o_end();
    return r ? RC_XFRM : RC_OK;
}

// ---------------------------------------------------------------------------------------------
// While the run lasts: an IPv4 policy rule "from <IMS address> lookup table RULE_TABLE"
// (preference RULE_PREF) and in that table one default entry through the IMS interface.
// Android's own rules would send packets from the IMS address out of the internet interface.
// Added before the first packet, removed at the end (also on errors and signals); adding the
// entry refuses to replace one (EEXIST stops the run); -C removes what a killed run left.

#define RULE_PREF 9050u
#define RULE_TABLE 9050u
#define K_MSG_NEWENTRY 24 // <linux/rtnetlink.h>: new and delete of a table entry (between
#define K_MSG_DELENTRY 25 // RTM_GETADDR 22 and RTM_NEWNEIGH 28)
#define K_MSG_NEWRULE 32
#define K_MSG_DELRULE 33
#define K_F_EXCL 0x200
#define K_F_CREATE 0x400
#define K_RTA_OIF 4
#define K_RTA_TABLE 15
#define K_FRA_SRC 2
#define K_FRA_PRIORITY 6
#define K_FRA_TABLE 15
#ifndef IMS_REG_HOST
_Static_assert(RTM_GETADDR == 22 && RTM_NEWNEIGH == 28 && RTM_NEWRULE == K_MSG_NEWRULE && RTM_DELRULE == K_MSG_DELRULE &&
                   RTA_OIF == K_RTA_OIF && RTA_TABLE == K_RTA_TABLE && FRA_SRC == K_FRA_SRC &&
                   FRA_PRIORITY == K_FRA_PRIORITY && FRA_TABLE == K_FRA_TABLE && FR_ACT_TO_TBL == 1 &&
                   RT_SCOPE_LINK == 253 && RTPROT_STATIC == 4 && RTN_UNICAST == 1 && NLM_F_EXCL == K_F_EXCL &&
                   NLM_F_CREATE == K_F_CREATE && sizeof(struct rtmsg) == 12 && sizeof(struct fib_rule_hdr) == 12,
               "rtnetlink numbers");
#endif

static u32 if_index;
static int pol_entry, pol_rule;

// The table entry: family IPv4, destination 0/0, table in the attribute, protocol static, scope
// link, unicast, through if_index.
static int rt_entry(int add, int with_oif)
{
    u8 h[12] = { K_AF_INET, 0, 0, 0, 0, 4, 253, 1, 0, 0, 0, 0 };
    u32 t = RULE_TABLE, oif = if_index;
    nl_start(add ? K_MSG_NEWENTRY : K_MSG_DELENTRY, K_F_REQUEST | K_F_ACK | (add ? K_F_CREATE | K_F_EXCL : 0));
    nl_put(h, sizeof(h));
    nl_attr(K_RTA_TABLE, &t, 4);
    if (with_oif)
        nl_attr(K_RTA_OIF, &oif, 4);
    return rt_talk();
}

// The rule: family IPv4, action "to table"; source the IMS address /32 (with_src), else any
// source at this preference and table (-C).
static int rt_rule(int add, int with_src)
{
    u8 h[12] = { K_AF_INET, 0, (u8)(with_src ? 32 : 0), 0, 0, 0, 0, 1, 0, 0, 0, 0 };
    u32 pref = RULE_PREF, t = RULE_TABLE, src = htonl(E.ip);
    nl_start(add ? K_MSG_NEWRULE : K_MSG_DELRULE, K_F_REQUEST | K_F_ACK | (add ? K_F_CREATE | K_F_EXCL : 0));
    nl_put(h, sizeof(h));
    if (with_src)
        nl_attr(K_FRA_SRC, &src, 4);
    nl_attr(K_FRA_PRIORITY, &pref, 4);
    nl_attr(K_FRA_TABLE, &t, 4);
    return rt_talk();
}

static int policy_setup(void)
{
    const char *step = "table_entry";
    int r = rt_entry(1, 1);
    if (!r) {
        pol_entry = 1;
        step = "rule";
        if ((r = rt_rule(1, 1)) == 0)
            pol_rule = 1;
    }
    o_begin("policy");
    o_kv_s("outcome", r ? "failed" : "ok");
    if (r) {
        o_kv_s("step", step);
        o_kv_u("errno", (u32)-r);
        if (r == -EEXIST && !pol_entry)
            o_kv_s("hint", "left_by_an_earlier_run_remove_with_-C");
    }
    o_kv_u("pref", RULE_PREF);
    o_kv_u("table", RULE_TABLE);
    o_end();
    return r ? RC_SETUP : RC_OK;
}

static void policy_remove(void)
{
    int a = 0, b = 0;
    if (!pol_rule && !pol_entry)
        return;
    if (pol_rule)
        a = rt_rule(0, 1);
    if (pol_entry)
        b = rt_entry(0, 1);
    o_begin("policy_cleanup");
    if (pol_rule)
        o_kv_s("rule", a ? "failed" : "removed");
    if (pol_entry)
        o_kv_s("table_entry", b ? "failed" : "removed");
    o_end();
    pol_rule = pol_entry = 0;
}

// ---------------------------------------------------------------------------------------------
// Finding the P-CSCF

static void print_dns(const char *source, u32 entry, u32 t0)
{
    o_begin("dns");
    o_kv_s("source", source);
    if (entry)
        o_kv_u("entry", entry);
    o_kv_s("naptr", rcode_word(D.naptr_rcode));
    o_kv_u("naptr_records", D.naptr_records);
    o_kv_u("naptr_usable", D.naptr_usable);
    o_kv_s("srv", rcode_word(D.srv_rcode));
    o_kv_u("srv_records", D.srv_records);
    o_kv_s("a", rcode_word(D.a_rcode));
    o_kv_u("a_records", D.a_records);
    o_kv_u("queries", dns_queries);
    o_kv_u("retries", dns_retries);
    o_kv_u("ms", now_ms() - t0);
    o_end();
}

// In this order: the P-CSCF the network gave by PCO (the settings file's PCSCF4 addresses as they
// are, then its PCSCF_FQDN names by an A question), the ISIM's EF_P-CSCF entries (an IPv4 address
// as it is, an FQDN by an A question), the home domain (NAPTR, SRV, A), the 3GPP default domain
// from the IMSI when the home domain came from the ISIM and differs. -p skips all of this. Sets
// pcscf_ip, pcscf_port and transport_unprot; prints where the P-CSCF came from and how many the
// PCO gave, never the P-CSCF.
static int discover(void)
{
    const char *source = "option", *entry = 0, *found_by = "option";
    int rc, udp_or_forced = O.transport ? O.transport : 1;
    if (O.has_pcscf) {
        pcscf_ip = O.pcscf;
        pcscf_port = O.pcscf_port;
        transport_unprot = udp_or_forced;
        goto found;
    }
    source = "pco";
    if (E.npcscf4 || E.npcscf6 || E.nnames) {
        o_begin("pco");
        o_kv_u("pcscf4", (u32)E.npcscf4);
        o_kv_u("pcscf6", (u32)E.npcscf6);
        o_kv_u("fqdn", (u32)E.nnames);
        o_kv_s("ipv6", E.npcscf6 ? "not_used" : "none");
        o_end();
    }
    if (E.npcscf4) {
        pcscf_ip = E.pcscf4[0];
        entry = "ipv4";
        found_by = "direct";
        pcscf_port = sip_port();
        transport_unprot = udp_or_forced;
        goto found;
    }
    for (int i = 0; i < E.nnames; i++) {
        u32 t0 = now_ms();
        dns_reset();
        rc = dns_a_lookup(E.name[i], &pcscf_ip);
        print_dns(source, (u32)i + 1u, t0);
        if (rc == -2)
            return RC_SIGNAL;
        if (rc)
            continue;
        entry = "fqdn";
        found_by = "a";
        pcscf_port = sip_port();
        transport_unprot = udp_or_forced;
        goto found;
    }
    source = "isim_ef";
    for (u32 i = 0; i < n_pcscf_ef; i++) {
        if (pcscf_ef[i].ip) {
            pcscf_ip = pcscf_ef[i].ip;
            entry = "ipv4";
            found_by = "direct";
        } else {
            u32 t0 = now_ms();
            dns_reset();
            rc = dns_a_lookup(pcscf_ef[i].fqdn, &pcscf_ip);
            print_dns(source, i + 1u, t0);
            if (rc == -2)
                return RC_SIGNAL;
            if (rc)
                continue;
            entry = "fqdn";
            found_by = "a";
        }
        pcscf_port = sip_port();
        transport_unprot = udp_or_forced;
        goto found;
    }
    for (int pass = 0; pass < 2; pass++) {
        char dflt[256], imsi[16];
        const char *domain = id_domain;
        u32 t0 = now_ms();
        if (pass == 1) {
            u32 k, ml;
            int mk, r;
            if (!id_from_isim)
                break; // the home domain was the default domain
            uim_quiet = 1;
            r = imsi_domain(imsi, dflt, sizeof(dflt), &k, &ml, &mk);
            uim_quiet = 0;
            wipe(imsi, sizeof(imsi));
            if (r || name_eq(dflt, id_domain)) {
                o_begin("dns");
                o_kv_s("source", "default_domain");
                o_kv_s("asked", r ? "no_imsi" : "same_as_home_domain");
                o_end();
                wipe(dflt, sizeof(dflt));
                break;
            }
            domain = dflt;
            t0 = now_ms();
        }
        source = pass ? "default_domain" : "home_domain";
        dns_reset();
        rc = dns_pcscf(domain, &pcscf_ip, &pcscf_port);
        print_dns(source, 0, t0);
        wipe(dflt, sizeof(dflt));
        if (rc == -2)
            return RC_SIGNAL;
        if (rc == 0) {
            transport_unprot = D.transport;
            found_by = D.via;
            goto found;
        }
    }
    o_begin("pcscf");
    o_kv_s("source", "none");
    o_end();
    return RC_DNS;
found:
    o_begin("pcscf");
    o_kv_s("source", source);
    if (entry)
        o_kv_s("entry", entry);
    o_kv_s("found_by", found_by);
    o_kv_s("transport", transport_unprot == 2 ? "tcp" : "udp");
    o_kv_u("port", pcscf_port);
    o_end();
    return RC_OK;
}

// ---------------------------------------------------------------------------------------------
// The run

#define UDP_MAX 1300u // RFC 3261 18.1.1: longer requests go over TCP when the path MTU is unknown

static int stage_send(int stage, const u8 *auts, struct sendinfo *si)
{
    char branch[32];
    int prot = stage_protected(stage), *tr = prot ? &transport_prot : &transport_unprot, size_rule = 0;
    u32 nc_before = nc;
    memcpy(branch, "z9hG4bK", 7);
    rand_hex(branch + 7, 8);
    cseq++;
    size_t len = build_register(stage, branch, auts);
    if (len > UDP_MAX && *tr == 1 && O.transport != 1) {
        *tr = 2;
        size_rule = 1;
        nc = nc_before;
        len = build_register(stage, branch, auts);
    }
    if (stage == STAGE_PROTECTED)
        nc_protected = nc;
    if (!len)
        return -3;
    o_begin("send");
    o_kv_s("stage", STAGES[stage]);
    o_kv_s("transport", *tr == 2 ? "tcp" : "udp");
    if (size_rule)
        o_kv_s("tcp_because", "size");
    o_kv_yes("protected", prot);
    o_kv_u("bytes", (u32)len);
    o_kv_u("cseq", cseq);
    o_kv_u("expires", stage == STAGE_DEREGISTER ? 0 : expires_asked);
    o_end();
    int code = transact(prot, branch, len, si);
    wipe(req, sizeof(req));
    o_begin("answer");
    o_kv_s("stage", STAGES[stage]);
    if (code > 0) {
        o_kv_u("status", (u32)code);
        o_kv_s("word", status_word(code));
    } else {
        o_kv_s("status", code == 0 ? "none" : code == -1 ? "interrupted" : "send_failed");
    }
    o_kv_u("ms", si->ms);
    o_kv_u("retransmits", si->retransmits);
    o_kv_u("provisional", si->provisional);
    o_end();
    if (code > 0 && O.verbose)
        print_names(STAGES[stage], &ans);
    return code;
}

static int code_rc(int code)
{
    return code == 0 ? RC_NO_ANSWER : code == -1 ? RC_SIGNAL : code == -2 ? RC_SETUP : code == -3 ? RC_PROTOCOL
           : RC_REJECTED;
}

// 423: Min-Expires; 0 when absent or unusable.
static u32 min_expires(void)
{
    const struct hdr *h = hdr_get(&ans, "Min-Expires", 0, 0);
    u32 v;
    return h && parse_u32(h->val, h->vl, &v) && v <= 4000000u ? v : 0;
}

// After 200: what the registration was granted.
static void report_registered(void)
{
    u32 contacts = 0, granted = 0, uris = 0, v;
    int ours = 0;
    char me[64];
    struct tb b;
    tb_init(&b, me, sizeof(me));
    tb_ip(&b, E.ip);
    tb_s(&b, ":");
    tb_u(&b, port_us);
    const struct hdr *h;
    for (int i = 0; (h = hdr_get(&ans, "Contact", "m", i)) != 0; i++) {
        for (size_t k = 0; k < h->vl;) { // entries of the list (commas inside <> or quotes skipped)
            size_t e = k;
            int inq = 0, ina = 0;
            while (e < h->vl && (inq || ina || h->val[e] != ',')) {
                if (h->val[e] == '"')
                    inq = !inq;
                else if (!inq && h->val[e] == '<')
                    ina = 1;
                else if (!inq && h->val[e] == '>')
                    ina = 0;
                e++;
            }
            const char *pv;
            size_t pl;
            contacts++;
            int mine = 0;
            for (size_t j = k; j + b.n <= e; j++)
                if (!memcmp(h->val + j, me, b.n) && (j + b.n == e || h->val[j + b.n] < '0' || h->val[j + b.n] > '9'))
                    mine = 1;
            if (mine && param_get(h->val + k, e - k, "expires", &pv, &pl) && parse_u32(pv, pl, &v)) {
                granted = v;
                ours = 1;
            }
            k = e + 1;
        }
    }
    if (!ours && (h = hdr_get(&ans, "Expires", 0, 0)) != 0 && parse_u32(h->val, h->vl, &v))
        granted = v;
    for (int i = 0; (h = hdr_get(&ans, "P-Associated-URI", 0, i)) != 0; i++) {
        uris++;
        for (size_t k = 0; k < h->vl; k++)
            if (h->val[k] == ',')
                uris++;
    }
    // Authentication-Info: rspauth (RFC 2617 3.2.3, RFC 3310 3.5) checked with RES as the password.
    const char *rspauth = "absent", *pv;
    size_t pl;
    if ((h = hdr_get(&ans, "Authentication-Info", 0, 0)) != 0 && param_get(h->val, h->vl, "rspauth", &pv, &pl)) {
        char uri[300], want[33];
        tb_init(&b, uri, sizeof(uri));
        tb_s(&b, "sip:");
        tb_s(&b, id_domain);
        digest(aka_res, aka_res_len, "", uri, last_cnonce, nc_protected, want);
        rspauth = pl == 32u && ci_eqn(pv, pl, want) ? "ok" : "mismatch";
        wipe(want, sizeof(want));
        wipe(uri, sizeof(uri));
    }
    wipe(me, sizeof(me));
    o_begin("registered");
    o_kv_u("expires", granted);
    o_kv_s("expires_from", ours ? "contact" : "expires_header");
    o_kv_u("contacts", contacts);
    o_kv_u("associated_uris", uris);
    o_kv_s("rspauth", rspauth);
    o_end();
}

static int result_word(int rc, const char *word)
{
    o_begin("RESULT");
    o_kv_u("rc", (u32)rc);
    o_c(' ');
    o_s(word);
    o_end();
    return rc;
}

static int result(int rc) { return result_word(rc, RC_WORDS[rc < (int)COUNT(RC_WORDS) ? rc : 1]); }

static void close_fd(int *fd)
{
    if (*fd >= 0)
        close(*fd);
    *fd = -1;
}

// The end of every run: de-REGISTER when registered (unless -k), the SAs and policies removed, the
// UIM client given back, every socket closed, every secret wiped.
static int finish(int rc)
{
    if (registered && !deregistered && !O.keep) {
        // A signal or the deadline does not skip the de-REGISTER: it has 8 s of its own. A second
        // signal ends it.
        struct sendinfo si;
        int saved = got_signal;
        got_signal = 0;
        run_ms = now_ms() - run_start + 8000u;
        int code = stage_send(STAGE_DEREGISTER, 0, &si);
        deregistered = code >= 200 && code < 300;
        o_begin("deregister");
        o_kv_s("outcome", deregistered ? "ok" : code > 0 ? "rejected" : code == -1 ? "interrupted" : "no_answer");
        o_end();
        if (saved)
            got_signal = saved;
    }
    if (nxs) {
        xfrm_remove();
        o_begin("cleanup");
        o_kv_u("states_removed", xfrm_removed_sa);
        o_kv_u("policies_removed", xfrm_removed_pol);
        o_kv_u("remove_errors", xfrm_remove_errors);
        o_end();
    }
    policy_remove();
    nl_close();
    close_fd(&tcp_prot);
    close_fd(&tcp_unprot);
    close_fd(&fd_uc);
    close_fd(&fd_us);
    close_fd(&fd_unprot);
    close_fd(&dns_fd);
    uim_release();
    close_fd(&rnd_fd);
    if (got_signal && rc == RC_OK && !registered)
        rc = RC_SIGNAL;
    o_begin("counts");
    o_kv_u("sip_ignored", sip_ignored);
    o_kv_u("dns_queries", dns_queries);
    o_kv_u("total_ms", now_ms() - run_start);
    o_kv_yes("registered", registered);
    o_kv_yes("deregistered", deregistered);
    o_kv_yes("kept", registered && O.keep);
    o_end();
    wipe(id_impi, sizeof(id_impi));
    wipe(id_impu, sizeof(id_impu));
    wipe(id_domain, sizeof(id_domain));
    wipe(id_user, sizeof(id_user));
    wipe(id_instance, sizeof(id_instance));
    wipe(&ch, sizeof(ch));
    wipe(aka_res, sizeof(aka_res));
    wipe(aka_ck, sizeof(aka_ck));
    wipe(aka_ik, sizeof(aka_ik));
    wipe(sec_verify, sizeof(sec_verify));
    wipe(req, sizeof(req));
    wipe(ans_buf, sizeof(ans_buf));
    wipe(rx, sizeof(rx));
    wipe(dns_a, sizeof(dns_a));
    wipe(dns_q, sizeof(dns_q));
    wipe(dns_target, sizeof(dns_target));
    wipe(q_pkt, sizeof(q_pkt));
    wipe(isim_aid, sizeof(isim_aid));
    wipe(&E, sizeof(E));
    return result(rc);
}

#ifndef IMS_REG_HOST
// rp_filter of the interface and of "all": a strict reverse-path filter drops answers from
// addresses the tables do not lead back to through the interface.
static int read_digit(const char *a, const char *b, const char *c)
{
    char path[96], v[4];
    struct tb t;
    tb_init(&t, path, sizeof(path));
    tb_s(&t, a);
    tb_s(&t, b);
    tb_s(&t, c);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, v, sizeof(v)) : -1;
    if (fd >= 0)
        close(fd);
    return n > 0 && v[0] >= '0' && v[0] <= '9' ? v[0] - '0' : -1;
}

// /sys/class/net/<iface>/flags: -1 absent, else IFF_UP.
static int iface_up(const char *iface)
{
    char path[96], v[16];
    struct tb t;
    u32 f = 0;
    tb_init(&t, path, sizeof(path));
    tb_s(&t, "/sys/class/net/");
    tb_s(&t, iface);
    tb_s(&t, "/flags");
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, v, sizeof(v)) : -1;
    if (fd >= 0)
        close(fd);
    if (n < 3 || v[0] != '0' || v[1] != 'x')
        return -1;
    for (ssize_t i = 2; i < n; i++) {
        char c = lower(v[i]);
        if (c >= '0' && c <= '9')
            f = f << 4 | (u32)(c - '0');
        else if (c >= 'a' && c <= 'f')
            f = f << 4 | (u32)(c - 'a' + 10);
        else
            break;
    }
    return (int)(f & 1u);
}

// The IMS call's downlink arrives on rmnet0 (the modem uses DMUX channel 0 for it), so rmnet0
// must be up, and a strict reverse-path filter on it may drop the answers.
#define DOWNLINK_IFACE "rmnet0"

static int iface_check(void)
{
    unsigned idx = if_nametoindex(O.iface);
    int own = read_digit("/proc/sys/net/ipv4/conf/", O.iface, "/rp_filter");
    int dl = read_digit("/proc/sys/net/ipv4/conf/", DOWNLINK_IFACE, "/rp_filter");
    int all = read_digit("/proc/sys/net/ipv4/conf/", "all", "/rp_filter");
    int up = iface_up(DOWNLINK_IFACE);
    if_index = idx;
    o_begin("iface");
    o_kv_yes("present", idx != 0);
    if (own >= 0)
        o_kv_u("rp_filter", (u32)own);
    o_kv_s("downlink_iface", DOWNLINK_IFACE);
    o_kv_s("downlink_up", up < 0 ? "absent" : up ? "yes" : "no");
    if (dl >= 0)
        o_kv_u("downlink_rp_filter", (u32)dl);
    if (all >= 0)
        o_kv_u("all_rp_filter", (u32)all);
    o_end();
    return idx ? 0 : -1;
}
#endif

static int run(void)
{
    int rc, code, tries = 0, resyncs = 0;
    struct sendinfo si;
    u8 auts[14];
    run_start = now_ms();
    run_ms = O.timeout_s * 1000u;
    expires_asked = O.expires;
    o_begin("start");
    o_kv_u("timeout_s", O.timeout_s);
    o_kv_s("transport", O.transport == 1 ? "udp" : O.transport == 2 ? "tcp" : "auto");
    o_kv_yes("pcscf_given", O.has_pcscf);
    o_kv_yes("usim_only", O.usim_only);
    o_kv_yes("keep", O.keep);
    o_end();
    u8 probe[4];
    if (signals_init() || rnd(probe, sizeof(probe))) {
        o_begin("setup");
        o_kv_s("signals_or_random", "failed");
        o_end();
        return finish(RC_SETUP);
    }

    // The IMS call's settings
    if (env_read()) {
        o_begin("env");
        o_kv_s("file", "unreadable");
        o_end();
        return finish(RC_SETUP);
    }
    o_begin("env");
    o_kv_s("state", E.up ? "up" : "not_up");
    o_kv_s("iface", str_eq(E.iface, O.iface) ? "match" : "other");
    o_kv_yes("ipv4", E.ip != 0);
    o_kv_u("dns_servers", (u32)E.ndns);
    o_kv_u("mtu", E.mtu);
    o_end();
    if (!E.up || !str_eq(E.iface, O.iface) || !E.ip || (!O.has_pcscf && !E.npcscf4 && !E.ndns))
        return finish(RC_SETUP);
#ifndef IMS_REG_HOST
    if (iface_check())
        return finish(RC_SETUP);
#endif

    // 1. Identity
    if (q_open()) {
        o_begin("uim");
        o_kv_s("device", "open_failed");
        o_kv_u("errno", (u32)errno);
        o_end();
        return finish(RC_SETUP);
    }
    rc = uim_get_client();
    if (!rc)
        rc = identity();
    if (rc)
        return finish(rc);

    // Packets from the IMS address out through the IMS interface
#ifdef IMS_REG_HOST
    if_index = 7; // no such interface on a computer: a fixed number for the requests
#endif
    rc = policy_setup();
    if (rc)
        return finish(rc);

    // Sockets: one without protection, the protected client and server ports, DNS
    fd_unprot = sock_new(SOCK_DGRAM, 0, &port_unprot);
    fd_uc = sock_random_port(&port_uc);
    fd_us = sock_random_port(&port_us);
    if (!O.has_pcscf)
        dns_fd = sock_new(SOCK_DGRAM, 0, 0);
    if (fd_unprot < 0 || fd_uc < 0 || fd_us < 0 || (!O.has_pcscf && dns_fd < 0)) {
        o_begin("sockets");
        o_kv_s("bound", "failed");
        o_kv_u("errno", (u32)errno);
        o_end();
        return finish(RC_SETUP);
    }
    o_begin("sockets");
    o_kv_s("bound", "ok");
    o_kv_u("protected_port_c", port_uc);
    o_kv_u("protected_port_s", port_us);
    o_end();

    // 2. P-CSCF
    rc = discover();
    close_fd(&dns_fd);
    if (rc)
        return finish(rc);
    transport_prot = transport_unprot;

    // 3. REGISTER without protection
    do
        spi_uc = rnd32();
    while (spi_uc < 0x100u);
    do
        spi_us = rnd32();
    while (spi_us < 0x100u || spi_us == spi_uc);
    rand_hex(call_id, 16);
    rand_hex(from_tag, 6);
    for (;;) {
        code = stage_send(STAGE_INITIAL, 0, &si);
        if (code == 423 && min_expires() && tries++ < 2) {
            expires_asked = min_expires();
            continue;
        }
        if (code == 513 && transport_unprot == 1 && tries++ < 2) {
            transport_unprot = transport_prot = 2;
            continue;
        }
        break;
    }
    if (code >= 200 && code < 300) { // registered without a challenge
        registered = 1;
        o_begin("registered");
        o_kv_s("challenge", "none");
        o_end();
        return finish(RC_OK);
    }
    if (code != 401)
        return finish(code_rc(code));

    // 4. AKA on the card, then the SAs, then the protected REGISTER
    for (;;) {
        u32 t0 = now_ms();
        if (read_challenge())
            return finish(RC_PROTOCOL);
        nc = 0;
        if (read_security_server())
            return finish(RC_PROTOCOL);
        rc = uim_aka(has_isim, ch.rand, ch.autn, aka_res, &aka_res_len, aka_ck, aka_ik, auts);
        o_begin("aka");
        o_kv_s("app", has_isim ? "isim" : "usim");
        o_kv_s("context", has_isim ? "ims" : "3g");
        o_kv_s("outcome", rc == 0 ? "ok" : rc == 1 ? "sync_failure" : rc == 2 ? "mac_failure" : "failed");
        if (rc == 0)
            o_kv_u("res_bytes", aka_res_len);
        o_kv_u("ms", now_ms() - t0);
        o_end();
        if (rc == 0)
            break;
        if (rc == 2)
            return finish(RC_AKA);
        if (rc != 1)
            return finish(rc);
        if (resyncs++) {
            wipe(auts, sizeof(auts));
            return finish(RC_AKA);
        }
        code = stage_send(STAGE_RESYNC, auts, &si);
        wipe(auts, sizeof(auts));
        if (code != 401)
            return finish(code_rc(code));
    }
    rc = xfrm_setup();
    if (rc)
        return finish(rc);
    sas_up = 1;
    tries = 0;
    for (;;) {
        code = stage_send(STAGE_PROTECTED, 0, &si);
        if (code == 423 && min_expires() && tries++ < 2) {
            expires_asked = min_expires();
            continue;
        }
        break;
    }
    if (code < 200 || code >= 300)
        return finish(code_rc(code));
    registered = 1;
    report_registered();
    return finish(RC_OK);
}

// -C: removes the rule and the table entry a killed run left (any source address at RULE_PREF
// in RULE_TABLE; one rule per call). SAs and policies expire by their lifetime.
static int cleanup_only(void)
{
#ifdef IMS_REG_HOST
    if_index = 7;
#else
    if_index = if_nametoindex(O.iface);
#endif
    int a = rt_rule(0, 0), b = rt_entry(0, if_index != 0);
    nl_close();
    o_begin("cleanup_only");
    o_kv_s("rule", !a ? "removed" : a == -ENOENT ? "absent" : "failed");
    o_kv_s("table_entry", !b ? "removed" : b == -ESRCH || b == -ENOENT ? "absent" : "failed");
    o_kv_u("pref", RULE_PREF);
    o_kv_u("table", RULE_TABLE);
    o_end();
    int bad = (a && a != -ENOENT) || (b && b != -ESRCH && b != -ENOENT);
    return result_word(bad ? RC_SETUP : RC_OK, bad ? "cleanup_failed" : "cleaned");
}

// ---------------------------------------------------------------------------------------------
// Options

static int usage(void)
{
    o_begin("usage [-d /dev/smdcntlN] [-e ENV] [-i IFACE] [-p IPV4[:PORT]] [-T udp|tcp] [-t SECONDS] "
            "[-x EXPIRES] [-m IMEI_FILE] [-u] [-k] [-v] | -C [-i IFACE]");
    o_end();
    return result(RC_USAGE);
}

// The settings file: a plain name in /data/local/modem (host build: any absolute path).
static int env_allowed(const char *p)
{
#ifdef IMS_REG_HOST
    return p[0] == '/';
#else
    const char *pre = "/data/local/modem/";
    if (strncmp(p, pre, strlen(pre)))
        return 0;
    p += strlen(pre);
    if (!*p || *p == '.')
        return 0;
    return strchr(p, '/') == 0;
#endif
}

static int iface_ok(const char *p)
{
    size_t n = strlen(p);
    if (!n || n > 15u)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= '0' && p[i] <= '9') || p[i] == '_' || p[i] == '.' || p[i] == '-'))
            return 0;
    return 1;
}

static int parse_pcscf(const char *s)
{
    const char *colon = strchr(s, ':');
    size_t n = colon ? (size_t)(colon - s) : strlen(s);
    u32 port = 5060;
    if (!parse_ipv4(s, n, &O.pcscf) || !O.pcscf)
        return 0;
    if (colon && (!parse_u32z(colon + 1, &port) || !port || port > 65535u))
        return 0;
    O.pcscf_port = (u16)port;
    O.has_pcscf = 1;
    return 1;
}

static int parse_args(int argc, char **argv)
{
    O.dev = "/dev/smdcntl2";
    O.env = "/data/local/modem/qmi-data.env";
    O.iface = "rmnet1";
    O.timeout_s = 60;
    O.expires = 600000;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *b = i + 1 < argc ? argv[i + 1] : 0;
        u32 v;
        if (str_eq(a, "-u"))
            O.usim_only = 1;
        else if (str_eq(a, "-C"))
            O.cleanup = 1;
        else if (str_eq(a, "-k"))
            O.keep = 1;
        else if (str_eq(a, "-v"))
            O.verbose = 1;
        else if (!b)
            return 0;
        else if (str_eq(a, "-d") && dev_allowed(b))
            O.dev = b, i++;
        else if (str_eq(a, "-e") && env_allowed(b))
            O.env = b, i++;
        else if (str_eq(a, "-i") && iface_ok(b))
            O.iface = b, i++;
        else if (str_eq(a, "-p") && parse_pcscf(b))
            i++;
        else if (str_eq(a, "-T") && (str_eq(b, "udp") || str_eq(b, "tcp")))
            O.transport = b[0] == 'u' ? 1 : 2, i++;
        else if (str_eq(a, "-t") && parse_u32z(b, &v) && v >= 5u && v <= 600u)
            O.timeout_s = v, i++;
        else if (str_eq(a, "-x") && parse_u32z(b, &v) && v >= 60u && v <= 600000u)
            O.expires = v, i++;
        else if (str_eq(a, "-m") && b[0] == '/')
            O.imei_file = b, i++;
#ifdef IMS_REG_HOST
        else if (str_eq(a, "--dns-port") && parse_u32z(b, &v) && v && v <= 65535u)
            O.dns_port = (u16)v, i++;
        else if (str_eq(a, "--xfrm-log") && b[0] == '/')
            O.xfrm_log = b, i++;
        else if (str_eq(a, "--xfrm-fail") && parse_u32z(b, &v) && v)
            O.xfrm_fail = v, i++;
        else if (str_eq(a, "--rtnl-log") && b[0] == '/')
            O.rtnl_log = b, i++;
        else if (str_eq(a, "--rtnl-fail") && parse_u32z(b, &v) && v)
            O.rtnl_fail = v, i++;
        else if (str_eq(a, "--sip-port") && parse_u32z(b, &v) && v && v <= 65535u)
            O.sip_port = (u16)v, i++;
#endif
        else
            return 0;
    }
    usim_only_sends = O.usim_only;
    return 1;
}

int main(int argc, char **argv)
{
#ifdef IMS_REG_HOST
    if (argc < 2) // the host build has no defaults that exist: its device is a socket
        return usage();
#endif
    if (!parse_args(argc, argv))
        return usage();
    return O.cleanup ? cleanup_only() : run();
}
