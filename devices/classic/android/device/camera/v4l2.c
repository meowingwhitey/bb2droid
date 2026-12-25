// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/* BlackBerry Classic (Q20): the V4L2 capture side of camera.q20. What it does and why: v4l2.h. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <linux/videodev2.h>

#include <log/log.h>

#include "v4l2.h"

/* Older UAPI headers lack the packed 10-bit Bayer formats (mainline names, same values). */
#ifndef V4L2_PIX_FMT_SBGGR10P
#define V4L2_PIX_FMT_SBGGR10P v4l2_fourcc('p', 'B', 'A', 'A')
#endif
#ifndef V4L2_PIX_FMT_SGBRG10P
#define V4L2_PIX_FMT_SGBRG10P v4l2_fourcc('p', 'G', 'A', 'A')
#endif
#ifndef V4L2_PIX_FMT_SGRBG10P
#define V4L2_PIX_FMT_SGRBG10P v4l2_fourcc('p', 'g', 'A', 'A')
#endif
#ifndef V4L2_PIX_FMT_SRGGB10P
#define V4L2_PIX_FMT_SRGGB10P v4l2_fourcc('p', 'R', 'A', 'A')
#endif
/* Qualcomm's QCOM-packed 10-bit Bayer (their later videodev2.h; private to the Q20 capture driver): the frames of
 * the ISPIF PIX0 / VFE path, 6 pixels per 64-bit word, lines padded to 16 bytes. */
#define Q20_PIX_FMT_QBGGR10 v4l2_fourcc('Q', 'B', '1', '0')
#define Q20_PIX_FMT_QGBRG10 v4l2_fourcc('Q', 'G', '1', '0')
#define Q20_PIX_FMT_QGRBG10 v4l2_fourcc('Q', 'g', '1', '0')
#define Q20_PIX_FMT_QRGGB10 v4l2_fourcc('Q', 'R', '1', '0')

static int sys_open(const char *path, int flags)
{
    return open(path, flags);
}

static int sys_ioctl(int fd, unsigned long request, void *arg)
{
    return ioctl(fd, request, arg);
}

const struct q20_sys q20_sys_libc = {
    .open = sys_open,
    .close = close,
    .ioctl = sys_ioctl,
    .mmap = mmap,
    .munmap = munmap,
    .poll = poll,
};

struct buffer {
    void *ptr;
    size_t len;
};

struct q20_v4l2 {
    const struct q20_sys *sys;
    struct q20_node_info info;
    int fd;
    int mode;       /* streaming in this mode, -1: not streaming */
    int fmt_mode;   /* the format last set, -1: none */
    int nbuf;
    struct buffer buf[Q20_MAX_BUFFERS];
    int width, height, stride;
};

static int xioctl(const struct q20_sys *sys, int fd, unsigned long request, void *arg)
{
    int rc;

    do {
        rc = sys->ioctl(fd, request, arg);
    } while (rc < 0 && errno == EINTR);
    return rc < 0 ? -errno : 0;
}

static const struct {
    uint32_t fourcc;
    enum q20_bayer order;
    enum q20_packing packing;
} k_formats[] = {
    {Q20_PIX_FMT_QRGGB10, Q20_BAYER_RGGB, Q20_RAW10_QCOM},
    {Q20_PIX_FMT_QGRBG10, Q20_BAYER_GRBG, Q20_RAW10_QCOM},
    {Q20_PIX_FMT_QGBRG10, Q20_BAYER_GBRG, Q20_RAW10_QCOM},
    {Q20_PIX_FMT_QBGGR10, Q20_BAYER_BGGR, Q20_RAW10_QCOM},
    {V4L2_PIX_FMT_SRGGB10P, Q20_BAYER_RGGB, Q20_RAW10_MIPI},
    {V4L2_PIX_FMT_SGRBG10P, Q20_BAYER_GRBG, Q20_RAW10_MIPI},
    {V4L2_PIX_FMT_SGBRG10P, Q20_BAYER_GBRG, Q20_RAW10_MIPI},
    {V4L2_PIX_FMT_SBGGR10P, Q20_BAYER_BGGR, Q20_RAW10_MIPI},
    {V4L2_PIX_FMT_SRGGB10, Q20_BAYER_RGGB, Q20_RAW10_16},
    {V4L2_PIX_FMT_SGRBG10, Q20_BAYER_GRBG, Q20_RAW10_16},
    {V4L2_PIX_FMT_SGBRG10, Q20_BAYER_GBRG, Q20_RAW10_16},
    {V4L2_PIX_FMT_SBGGR10, Q20_BAYER_BGGR, Q20_RAW10_16},
    {V4L2_PIX_FMT_SRGGB8, Q20_BAYER_RGGB, Q20_RAW8},
    {V4L2_PIX_FMT_SGRBG8, Q20_BAYER_GRBG, Q20_RAW8},
    {V4L2_PIX_FMT_SGBRG8, Q20_BAYER_GBRG, Q20_RAW8},
    {V4L2_PIX_FMT_SBGGR8, Q20_BAYER_BGGR, Q20_RAW8},
};

static void query_range(const struct q20_sys *sys, int fd, uint32_t id, struct q20_range *r)
{
    struct v4l2_queryctrl q;

    memset(r, 0, sizeof(*r));
    memset(&q, 0, sizeof(q));
    q.id = id;
    if (xioctl(sys, fd, VIDIOC_QUERYCTRL, &q) < 0 || (q.flags & V4L2_CTRL_FLAG_DISABLED))
        return;
    r->present = 1;
    r->min = q.minimum;
    r->max = q.maximum;
    r->step = q.step > 0 ? q.step : 1;
    r->def = q.default_value;
}

int q20_v4l2_probe(const struct q20_sys *sys, const char *path, struct q20_node_info *info)
{
    struct v4l2_capability cap;
    struct v4l2_fmtdesc desc;
    uint32_t caps;
    unsigned i, k;
    int fd, rc = -ENODEV;

    memset(info, 0, sizeof(*info));
    fd = sys->open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return errno == ENOENT ? -ENOENT : -(errno ? errno : ENODEV);
    snprintf(info->path, sizeof(info->path), "%s", path);
    memset(&cap, 0, sizeof(cap));
    if (xioctl(sys, fd, VIDIOC_QUERYCAP, &cap) < 0)
        goto out;
    caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
    if (!(caps & V4L2_CAP_VIDEO_CAPTURE) || !(caps & V4L2_CAP_STREAMING))
        goto out;
    snprintf(info->card, sizeof(info->card), "%.*s", (int)sizeof(cap.card), (const char *)cap.card);

    for (i = 0; i < 16 && info->fourcc == 0; i++) {
        memset(&desc, 0, sizeof(desc));
        desc.index = i;
        desc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(sys, fd, VIDIOC_ENUM_FMT, &desc) < 0)
            break;
        for (k = 0; k < sizeof(k_formats) / sizeof(k_formats[0]); k++) {
            if (desc.pixelformat == k_formats[k].fourcc) {
                info->fourcc = desc.pixelformat;
                info->order = k_formats[k].order;
                info->packing = k_formats[k].packing;
                break;
            }
        }
    }
    /* The rear node knows its sensor (S5K3H7 or OV8835, different Bayer orders) after its first open: the
     * current format says which order this one has. */
    {
        struct v4l2_format f;
        memset(&f, 0, sizeof(f));
        f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(sys, fd, VIDIOC_G_FMT, &f) == 0) {
            for (k = 0; k < sizeof(k_formats) / sizeof(k_formats[0]); k++) {
                if (f.fmt.pix.pixelformat == k_formats[k].fourcc) {
                    info->fourcc = f.fmt.pix.pixelformat;
                    info->order = k_formats[k].order;
                    info->packing = k_formats[k].packing;
                    break;
                }
            }
        }
    }
    if (info->fourcc == 0) {
        ALOGE("%s (%s): no raw Bayer format offered", path, info->card);
        goto out;
    }
    for (i = 0; i < 32 && info->n_modes < Q20_MAX_MODES; i++) {
        struct v4l2_frmsizeenum fs;
        struct v4l2_frmivalenum fi;
        struct q20_mode *m;
        memset(&fs, 0, sizeof(fs));
        fs.index = i;
        fs.pixel_format = info->fourcc;
        if (xioctl(sys, fd, VIDIOC_ENUM_FRAMESIZES, &fs) < 0)
            break;
        if (fs.type != V4L2_FRMSIZE_TYPE_DISCRETE)
            break;
        m = &info->modes[info->n_modes];
        m->width = (int)fs.discrete.width;
        m->height = (int)fs.discrete.height;
        m->frame_ns = 33333333;
        memset(&fi, 0, sizeof(fi));
        fi.index = 0;
        fi.pixel_format = info->fourcc;
        fi.width = fs.discrete.width;
        fi.height = fs.discrete.height;
        if (xioctl(sys, fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) == 0 && fi.type == V4L2_FRMIVAL_TYPE_DISCRETE &&
            fi.discrete.denominator > 0)
            m->frame_ns = (int64_t)fi.discrete.numerator * 1000000000LL / fi.discrete.denominator;
        if (m->width >= 2 && m->height >= 2)
            info->n_modes++;
    }
    if (info->n_modes == 0) {
        ALOGE("%s (%s): no frame size offered", path, info->card);
        goto out;
    }
    query_range(sys, fd, V4L2_CID_EXPOSURE, &info->exposure);
    query_range(sys, fd, V4L2_CID_GAIN, &info->gain);
    query_range(sys, fd, V4L2_CID_FOCUS_ABSOLUTE, &info->focus);
    query_range(sys, fd, Q20_CID_TEST_PATTERN, &info->pattern);
    query_range(sys, fd, V4L2_CID_EXPOSURE_AUTO_PRIORITY, &info->stretch);
    rc = 0;
out:
    sys->close(fd);
    return rc;
}

int q20_v4l2_find(const struct q20_sys *sys, const char *card, struct q20_node_info *info)
{
    char path[32];
    int i;

    for (i = 0; i < 16; i++) {
        snprintf(path, sizeof(path), "/dev/video%d", i);
        if (q20_v4l2_probe(sys, path, info) == 0 && strcmp(info->card, card) == 0)
            return 0;
    }
    memset(info, 0, sizeof(*info));
    return -ENOENT;
}

int q20_v4l2_open(const struct q20_sys *sys, const struct q20_node_info *info, struct q20_v4l2 **out)
{
    struct q20_v4l2 *v;

    *out = NULL;
    v = calloc(1, sizeof(*v));
    if (v == NULL)
        return -ENOMEM;
    v->sys = sys;
    v->info = *info;
    v->mode = -1;
    v->fmt_mode = -1;
    v->fd = sys->open(info->path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (v->fd < 0) {
        int rc = -(errno ? errno : ENODEV);
        free(v);
        return rc;
    }
    *out = v;
    return 0;
}

static void free_buffers(struct q20_v4l2 *v)
{
    struct v4l2_requestbuffers req;
    int i;

    for (i = 0; i < v->nbuf; i++) {
        if (v->buf[i].ptr != NULL && v->buf[i].ptr != MAP_FAILED)
            v->sys->munmap(v->buf[i].ptr, v->buf[i].len);
        v->buf[i].ptr = NULL;
    }
    if (v->nbuf > 0) {
        memset(&req, 0, sizeof(req));
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        xioctl(v->sys, v->fd, VIDIOC_REQBUFS, &req);
    }
    v->nbuf = 0;
}

void q20_v4l2_stop(struct q20_v4l2 *v)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

    if (v->mode >= 0)
        xioctl(v->sys, v->fd, VIDIOC_STREAMOFF, &type);
    v->mode = -1;
    free_buffers(v);
}

void q20_v4l2_close(struct q20_v4l2 *v)
{
    if (v == NULL)
        return;
    q20_v4l2_stop(v);
    v->sys->close(v->fd);
    free(v);
}

int q20_v4l2_streaming_mode(const struct q20_v4l2 *v)
{
    return v->mode;
}

int q20_v4l2_set_mode(struct q20_v4l2 *v, int mode)
{
    struct v4l2_format fmt;
    int rc;

    if (mode < 0 || mode >= v->info.n_modes)
        return -EINVAL;
    if (v->fmt_mode == mode)
        return 0;
    if (v->mode >= 0 || v->nbuf > 0)
        q20_v4l2_stop(v);
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = (uint32_t)v->info.modes[mode].width;
    fmt.fmt.pix.height = (uint32_t)v->info.modes[mode].height;
    fmt.fmt.pix.pixelformat = v->info.fourcc;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    rc = xioctl(v->sys, v->fd, VIDIOC_S_FMT, &fmt);
    if (rc < 0) {
        ALOGE("%s: S_FMT %dx%d: %s", v->info.card, v->info.modes[mode].width, v->info.modes[mode].height,
              strerror(-rc));
        return rc;
    }
    if ((int)fmt.fmt.pix.width != v->info.modes[mode].width || (int)fmt.fmt.pix.height != v->info.modes[mode].height ||
        fmt.fmt.pix.pixelformat != v->info.fourcc) {
        ALOGE("%s: S_FMT gave %ux%u, not %dx%d", v->info.card, fmt.fmt.pix.width, fmt.fmt.pix.height,
              v->info.modes[mode].width, v->info.modes[mode].height);
        v->fmt_mode = -1;
        return -EINVAL;
    }
    v->width = (int)fmt.fmt.pix.width;
    v->height = (int)fmt.fmt.pix.height;
    v->stride = (int)fmt.fmt.pix.bytesperline;
    if (v->stride <= 0) {
        switch (v->info.packing) {
        case Q20_RAW10_QCOM:
            v->stride = ((v->width + 5) / 6 * 8 + 15) & ~15;
            break;
        case Q20_RAW10_MIPI:
            v->stride = (v->width * 10 + 7) / 8;
            break;
        default:
            v->stride = v->width * (v->info.packing == Q20_RAW8 ? 1 : 2);
            break;
        }
    }
    v->fmt_mode = mode;
    return 0;
}

static int alloc_buffers(struct q20_v4l2 *v, int nbuf)
{
    struct v4l2_requestbuffers req;
    int i, rc;

    if (nbuf > Q20_MAX_BUFFERS)
        nbuf = Q20_MAX_BUFFERS;
    for (;;) {
        memset(&req, 0, sizeof(req));
        req.count = (uint32_t)nbuf;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        rc = xioctl(v->sys, v->fd, VIDIOC_REQBUFS, &req);
        if (rc == -ENOMEM && nbuf > 2) {
            ALOGW("%s: no memory for %d buffers, trying %d", v->info.card, nbuf, nbuf - 1);
            nbuf--;
            continue;
        }
        if (rc < 0)
            return rc;
        break;
    }
    if (req.count < 2 || req.count > Q20_MAX_BUFFERS) {
        if (req.count > 0) {
            v->nbuf = (int)(req.count > Q20_MAX_BUFFERS ? Q20_MAX_BUFFERS : req.count);
            free_buffers(v);
        }
        return -ENOMEM;
    }
    v->nbuf = (int)req.count;
    for (i = 0; i < v->nbuf; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.index = (uint32_t)i;
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        rc = xioctl(v->sys, v->fd, VIDIOC_QUERYBUF, &b);
        if (rc < 0)
            goto fail;
        v->buf[i].len = b.length;
        v->buf[i].ptr = v->sys->mmap(NULL, b.length, PROT_READ, MAP_SHARED, v->fd, (off_t)b.m.offset);
        if (v->buf[i].ptr == MAP_FAILED) {
            v->buf[i].ptr = NULL;
            rc = -(errno ? errno : ENOMEM);
            goto fail;
        }
        if ((size_t)v->stride * v->height > b.length) {
            ALOGE("%s: buffer of %u bytes for %d lines of %d bytes", v->info.card, b.length, v->height, v->stride);
            rc = -EINVAL;
            goto fail;
        }
        rc = xioctl(v->sys, v->fd, VIDIOC_QBUF, &b);
        if (rc < 0)
            goto fail;
    }
    return 0;
fail:
    free_buffers(v);
    return rc;
}

int q20_v4l2_start(struct q20_v4l2 *v, int mode, int nbuf)
{
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int rc, attempt;

    if (v->mode == mode)
        return 0;
    for (attempt = 0; attempt < 2; attempt++) {
        q20_v4l2_stop(v);
        v->fmt_mode = -1; /* set it again: the driver re-clamps the controls per mode */
        rc = q20_v4l2_set_mode(v, mode);
        if (rc < 0)
            return rc;
        rc = alloc_buffers(v, nbuf);
        if (rc < 0) {
            ALOGE("%s: buffers for %dx%d: %s", v->info.card, v->width, v->height, strerror(-rc));
            return rc;
        }
        rc = xioctl(v->sys, v->fd, VIDIOC_STREAMON, &type);
        if (rc == 0) {
            v->mode = mode;
            ALOGI("%s: streaming %dx%d, %d buffers", v->info.card, v->width, v->height, v->nbuf);
            return 0;
        }
        ALOGE("%s: STREAMON %dx%d: %s%s", v->info.card, v->width, v->height, strerror(-rc),
              rc == -EIO && attempt == 0 ? " (retrying once)" : "");
        free_buffers(v);
        if (rc != -EIO)
            break;
    }
    return rc;
}

static int64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int q20_v4l2_dequeue(struct q20_v4l2 *v, int timeout_ms, struct q20_frame *frame)
{
    int64_t end = now_ns() + (int64_t)timeout_ms * 1000000LL;
    struct v4l2_buffer got;
    int have = 0, rc, budget;

    if (v->mode < 0)
        return -EINVAL;
    for (;;) {
        struct pollfd pfd = {v->fd, POLLIN, 0};
        int64_t left = (end - now_ns()) / 1000000LL;
        if (left < 0)
            left = 0;
        rc = v->sys->poll(&pfd, 1, (int)left);
        if (rc < 0 && errno == EINTR)
            continue;
        if (rc < 0)
            return -errno;
        if (rc == 0)
            return -ETIMEDOUT;
        if (pfd.revents & POLLERR)
            return -EPIPE;
        /* Take the buffers that are ready; keep the newest, give the older ones back. At most one round over the
         * buffers: a buffer given back can be filled again while this loop runs, and when each turn takes
         * longer than a frame (a starved thread, a slow driver) the loop would otherwise never end. */
        for (budget = v->nbuf; budget > 0; budget--) {
            struct v4l2_buffer b;
            memset(&b, 0, sizeof(b));
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            rc = xioctl(v->sys, v->fd, VIDIOC_DQBUF, &b);
            if (rc == -EAGAIN)
                break;
            if (rc < 0) {
                if (have)
                    xioctl(v->sys, v->fd, VIDIOC_QBUF, &got);
                return rc;
            }
            if (b.index >= (uint32_t)v->nbuf) {
                ALOGE("%s: DQBUF gave buffer %u of %d", v->info.card, b.index, v->nbuf);
                return -EIO;
            }
            if (b.flags & V4L2_BUF_FLAG_ERROR) {
                /* The driver has stopped (a stall): the caller restarts the stream. */
                if (have)
                    xioctl(v->sys, v->fd, VIDIOC_QBUF, &got);
                ALOGE("%s: frame %u flagged as an error: the capture stopped", v->info.card, b.sequence);
                return -EPIPE;
            }
            if (have)
                xioctl(v->sys, v->fd, VIDIOC_QBUF, &got);
            got = b;
            have = 1;
        }
        if (have)
            break;
        if (now_ns() >= end)
            return -ETIMEDOUT;
    }
    frame->index = (int)got.index;
    frame->data = v->buf[got.index].ptr;
    frame->width = v->width;
    frame->height = v->height;
    frame->stride = v->stride;
    frame->sequence = got.sequence;
    frame->timestamp_ns = (int64_t)got.timestamp.tv_sec * 1000000000LL + (int64_t)got.timestamp.tv_usec * 1000LL;
    if (frame->timestamp_ns == 0)
        frame->timestamp_ns = now_ns();
    return 0;
}

int q20_v4l2_requeue(struct q20_v4l2 *v, const struct q20_frame *frame)
{
    struct v4l2_buffer b;

    if (v->mode < 0 || frame->index < 0 || frame->index >= v->nbuf)
        return -EINVAL;
    memset(&b, 0, sizeof(b));
    b.index = (uint32_t)frame->index;
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    return xioctl(v->sys, v->fd, VIDIOC_QBUF, &b);
}

int q20_v4l2_get_ctrl(struct q20_v4l2 *v, uint32_t id, int32_t *value)
{
    struct v4l2_control c;
    int rc;

    memset(&c, 0, sizeof(c));
    c.id = id;
    rc = xioctl(v->sys, v->fd, VIDIOC_G_CTRL, &c);
    if (rc == 0)
        *value = c.value;
    return rc;
}

int q20_v4l2_set_ctrl(struct q20_v4l2 *v, uint32_t id, int32_t value, int32_t *applied)
{
    struct v4l2_control c;
    int rc;

    memset(&c, 0, sizeof(c));
    c.id = id;
    c.value = value;
    rc = xioctl(v->sys, v->fd, VIDIOC_S_CTRL, &c);
    if (rc < 0)
        return rc;
    if (applied != NULL) {
        *applied = value;
        q20_v4l2_get_ctrl(v, id, applied);
    }
    return 0;
}
