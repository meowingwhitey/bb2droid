// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors
//
// QMI client over one QMUX control channel. See qmi.h. Framing (all little-endian):
//   01 | length u16 (bytes after the 01) | flags u8 (00 from us, 80 from the modem) | service u8 |
//   client u8 | QMI SDU
//   CTL SDU:     flags u8 | txn u8  | msg u16 | tlv length u16 | TLVs
//   service SDU: flags u8 | txn u16 | msg u16 | tlv length u16 | TLVs
// Answers: CTL flags bit 0, service flags bit 1. Indications: CTL bit 1, service bit 2.
#include "qmi.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0 // macOS (host tests only)
#endif

struct pending {
    uint8_t svc, client;
    uint16_t msg, txn;
    int done;
    struct qmi_msg *out;
    struct pending *next;
};

static int s_fd = -1;
static int s_alive;
static pthread_t s_reader;
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv;
static pthread_once_t s_cv_once = PTHREAD_ONCE_INIT;
static struct pending *s_pending;
static uint8_t s_ctl_txn;
static uint16_t s_svc_txn;
static qmi_indication_fn s_ind;
static void *s_ind_arg;
static int s_stop_pipe[2] = { -1, -1 };

uint16_t qmi_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t qmi_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

const uint8_t *qmi_tlv(const struct qmi_msg *m, uint8_t type, uint16_t *len)
{
    size_t i = 0;
    while (i + 3 <= m->tlv_len) {
        uint16_t l = qmi_le16(m->tlv + i + 1);
        if (i + 3 + l > m->tlv_len)
            return NULL;
        if (m->tlv[i] == type) {
            *len = l;
            return m->tlv + i + 3;
        }
        i += 3u + l;
    }
    return NULL;
}

int qmi_put_tlv(uint8_t *buf, size_t cap, size_t *n, uint8_t type, const void *value, uint16_t len)
{
    if (*n + 3u + len > cap)
        return -1;
    buf[(*n)++] = type;
    buf[(*n)++] = (uint8_t)len;
    buf[(*n)++] = (uint8_t)(len >> 8);
    if (len)
        memcpy(buf + *n, value, len);
    *n += len;
    return 0;
}

// Requests wait on CLOCK_MONOTONIC: a wall-clock change (the first NITZ or NTP time) must not stretch
// or cut a wait. macOS (host tests only) has no pthread_condattr_setclock and keeps the default clock.
#if defined(__linux__)
#define WAIT_CLOCK CLOCK_MONOTONIC
#else
#define WAIT_CLOCK CLOCK_REALTIME
#endif

static void cv_init(void)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
#if defined(__linux__)
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(&s_cv, &a);
    pthread_condattr_destroy(&a);
}

static int open_unix(const char *path)
{
    struct sockaddr_un me, dev;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -errno;
    memset(&me, 0, sizeof(me));
    memset(&dev, 0, sizeof(dev));
    me.sun_family = dev.sun_family = AF_UNIX;
    snprintf(me.sun_path, sizeof(me.sun_path), "%s.client", path);
    snprintf(dev.sun_path, sizeof(dev.sun_path), "%s", path);
    unlink(me.sun_path);
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) < 0 ||
        connect(fd, (struct sockaddr *)&dev, sizeof(dev)) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

// Delivers one message from the modem: wakes the request waiting for it, or hands it on.
static void deliver(const uint8_t *b, size_t n)
{
    struct qmi_msg m;
    if (n < 12 || b[0] != 0x01 || qmi_le16(b + 1) != n - 1 || !(b[3] & 0x80))
        return;
    int ctl = b[4] == QMI_SVC_CTL;
    size_t hdr = ctl ? 6 : 7;
    if (n < 6 + hdr)
        return;
    const uint8_t *s = b + 6;
    uint8_t flags = s[0];
    uint16_t txn = ctl ? s[1] : qmi_le16(s + 1);
    m.svc = b[4];
    m.client = b[5];
    m.msg = ctl ? qmi_le16(s + 2) : qmi_le16(s + 3);
    m.tlv_len = ctl ? qmi_le16(s + 4) : qmi_le16(s + 5);
    if (6 + hdr + m.tlv_len > n || m.tlv_len > sizeof(m.tlv))
        return;
    memcpy(m.tlv, s + hdr, m.tlv_len);
    int answer = ctl ? (flags & 0x03) == 0x01 : (flags & 0x06) == 0x02;
    if (answer) {
        pthread_mutex_lock(&s_mu);
        for (struct pending *p = s_pending; p; p = p->next) {
            if (!p->done && p->svc == m.svc && p->client == m.client && p->msg == m.msg && p->txn == txn) {
                *p->out = m;
                p->done = 1;
                pthread_cond_broadcast(&s_cv);
                pthread_mutex_unlock(&s_mu);
                return;
            }
        }
        pthread_mutex_unlock(&s_mu);
    }
    if (s_ind)
        s_ind(&m, s_ind_arg);
}

static void *reader(void *arg)
{
    (void)arg;
    uint8_t buf[QMI_MAX_MSG + 16];
    for (;;) {
        struct pollfd p[2] = { { s_fd, POLLIN, 0 }, { s_stop_pipe[0], POLLIN, 0 } };
        int r = poll(p, 2, -1);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 || (p[1].revents & POLLIN))
            break;
        if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL))
            break;
        if (!(p[0].revents & POLLIN))
            continue;
        ssize_t n = read(s_fd, buf, sizeof(buf));
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (n <= 0)
            break;
        deliver(buf, (size_t)n);
    }
    pthread_mutex_lock(&s_mu);
    s_alive = 0;
    pthread_cond_broadcast(&s_cv);
    pthread_mutex_unlock(&s_mu);
    return NULL;
}

int qmi_open(const char *dev, qmi_indication_fn ind, void *arg)
{
    pthread_once(&s_cv_once, cv_init);
    if (s_fd >= 0)
        return -EBUSY;
    int fd = strncmp(dev, "unix:", 5) == 0 ? open_unix(dev + 5) : open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return fd < -1 ? fd : -errno;
    if (pipe(s_stop_pipe) < 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    s_fd = fd;
    s_ind = ind;
    s_ind_arg = arg;
    s_alive = 1;
    if (pthread_create(&s_reader, NULL, reader, NULL) != 0) {
        close(fd);
        s_fd = -1;
        s_alive = 0;
        return -EAGAIN;
    }
    return 0;
}

void qmi_close(void)
{
    if (s_fd < 0)
        return;
    if (write(s_stop_pipe[1], "x", 1) < 0) {
        // the reader also ends when the device closes
    }
    pthread_join(s_reader, NULL);
    close(s_fd);
    close(s_stop_pipe[0]);
    close(s_stop_pipe[1]);
    s_fd = -1;
    s_stop_pipe[0] = s_stop_pipe[1] = -1;
}

int qmi_alive(void)
{
    pthread_mutex_lock(&s_mu);
    int a = s_alive;
    pthread_mutex_unlock(&s_mu);
    return a;
}

int qmi_request(uint8_t svc, uint8_t client, uint16_t msg, const uint8_t *tlvs, size_t tlv_len,
                struct qmi_msg *out, int *qmi_error, int timeout_ms)
{
    uint8_t b[QMI_MAX_MSG];
    size_t hdr = svc == QMI_SVC_CTL ? 6 : 7, n = 0;
    struct pending p;
    if (6 + hdr + tlv_len > sizeof(b) || 6 + hdr + tlv_len > 1003)
        return -EMSGSIZE;
    memset(&p, 0, sizeof(p));
    pthread_mutex_lock(&s_mu);
    if (!s_alive) {
        pthread_mutex_unlock(&s_mu);
        return -ENETRESET;
    }
    uint16_t qlen = (uint16_t)(5 + hdr + tlv_len);
    b[n++] = 0x01;
    b[n++] = (uint8_t)qlen;
    b[n++] = (uint8_t)(qlen >> 8);
    b[n++] = 0x00;
    b[n++] = svc;
    b[n++] = client;
    b[n++] = 0x00;
    if (svc == QMI_SVC_CTL) {
        if (++s_ctl_txn == 0)
            s_ctl_txn = 1;
        p.txn = s_ctl_txn;
        b[n++] = s_ctl_txn;
    } else {
        if (++s_svc_txn == 0)
            s_svc_txn = 1;
        p.txn = s_svc_txn;
        b[n++] = (uint8_t)s_svc_txn;
        b[n++] = (uint8_t)(s_svc_txn >> 8);
    }
    b[n++] = (uint8_t)msg;
    b[n++] = (uint8_t)(msg >> 8);
    b[n++] = (uint8_t)tlv_len;
    b[n++] = (uint8_t)(tlv_len >> 8);
    if (tlv_len)
        memcpy(b + n, tlvs, tlv_len);
    n += tlv_len;
    p.svc = svc;
    p.client = client;
    p.msg = msg;
    p.out = out;
    p.next = s_pending;
    s_pending = &p;
    // The write happens outside the lock: the kernel may hold it while the FIFO toward the modem is
    // full, and the reader thread must still be able to deliver answers meanwhile.
    pthread_mutex_unlock(&s_mu);
    ssize_t w = write(s_fd, b, n);
    int e = errno;
    pthread_mutex_lock(&s_mu);
    int rc = 0;
    if (w != (ssize_t)n) {
        rc = w < 0 ? -e : -EIO;
    } else {
        struct timespec until;
        clock_gettime(WAIT_CLOCK, &until);
        until.tv_sec += timeout_ms / 1000;
        until.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) {
            until.tv_sec++;
            until.tv_nsec -= 1000000000L;
        }
        while (!p.done && s_alive) {
            if (pthread_cond_timedwait(&s_cv, &s_mu, &until) == ETIMEDOUT)
                break;
        }
        if (!p.done)
            rc = s_alive ? -ETIMEDOUT : -ENETRESET;
    }
    for (struct pending **pp = &s_pending; *pp; pp = &(*pp)->next) {
        if (*pp == &p) {
            *pp = p.next;
            break;
        }
    }
    pthread_mutex_unlock(&s_mu);
    if (rc)
        return rc;
    uint16_t l;
    const uint8_t *r = qmi_tlv(out, 0x02, &l);
    *qmi_error = (!r || l < 4) ? -1 : (qmi_le16(r) ? (int)qmi_le16(r + 2) : 0);
    return 0;
}

int qmi_get_client(uint8_t svc)
{
    struct qmi_msg m;
    uint8_t t[4];
    size_t n = 0;
    int err;
    qmi_put_tlv(t, sizeof(t), &n, 0x01, &svc, 1);
    int rc = qmi_request(QMI_SVC_CTL, 0, 0x0022, t, n, &m, &err, 5000);
    if (rc)
        return rc;
    uint16_t l;
    const uint8_t *v = qmi_tlv(&m, 0x01, &l);
    if (err || !v || l < 2 || v[0] != svc || !v[1])
        return -EPROTO;
    return v[1];
}

void qmi_release_client(uint8_t svc, uint8_t client)
{
    struct qmi_msg m;
    uint8_t v[2] = { svc, client }, t[5];
    size_t n = 0;
    int err;
    qmi_put_tlv(t, sizeof(t), &n, 0x01, v, 2);
    qmi_request(QMI_SVC_CTL, 0, 0x0023, t, n, &m, &err, 3000);
}
