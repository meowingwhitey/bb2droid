// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/* A stand-in for the test kernel's capture driver, for the host tests of camera.q20. What it does: fake_v4l2.h. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <linux/videodev2.h>

#include "fake_v4l2.h"

/* The two layouts the driver can report: QCOM-packed (PIX0/VFE path, the default) and MIPI RAW10 (RDI). */
static const struct {
    uint32_t fourcc;
    int qcom;
    uint8_t cfa[2][2]; /* colour at (x & 1, y & 1): 0 R, 1 G, 2 B; [y][x] */
} k_fmts[] = {
    {FAKE_FMT_QBGGR10, 1, {{2, 1}, {1, 0}}}, {FAKE_FMT_QGBRG10, 1, {{1, 2}, {0, 1}}},
    {FAKE_FMT_QGRBG10, 1, {{1, 0}, {2, 1}}}, {FAKE_FMT_QRGGB10, 1, {{0, 1}, {1, 2}}},
    {FAKE_FMT_SBGGR10P, 0, {{2, 1}, {1, 0}}}, {FAKE_FMT_SGBRG10P, 0, {{1, 2}, {0, 1}}},
    {FAKE_FMT_SGRBG10P, 0, {{1, 0}, {2, 1}}}, {FAKE_FMT_SRGGB10P, 0, {{0, 1}, {1, 2}}},
};

static int fmt_index(uint32_t fourcc)
{
    unsigned i;

    for (i = 0; i < sizeof(k_fmts) / sizeof(k_fmts[0]); i++)
        if (k_fmts[i].fourcc == fourcc)
            return (int)i;
    return 0;
}

static int stride_of(uint32_t fourcc, int w)
{
    return k_fmts[fmt_index(fourcc)].qcom ? ((w + 5) / 6 * 8 + 15) & ~15 : (((w * 10 + 7) / 8) + 7) & ~7;
}

#define OFFSET_STEP 0x1000000
/* Longest exposure with longer frames allowed (Q20_CAP_FRAME_MAX_US less the margin of a sensor). */
#define STRETCH_MAX_US 249000
#define MAX_BUF 6
#define HISTORY 16
/* The lens needs this long to come to rest. */
#define LENS_NS 8000000LL

struct state {
    struct fake_cam cam;
    int present;
    int owner;                 /* fd that allocated buffers, -1 none */
    int nbuf;
    size_t len;
    int stride;
    uint8_t *buf[MAX_BUF];
    int queued[MAX_BUF + 1], nqueued;   /* FIFO of buffer indices with the driver */
    struct {
        int index;
        uint32_t seq;
        int64_t ts;
        int error;
    } done[MAX_BUF + 1];
    int ndone;
    uint32_t next_seq;         /* next frame the sensor makes */
    int64_t next_ts;           /* and when it is there */
    struct {
        uint32_t from;
        int exp_us, gain, pattern;
    } hist[HISTORY];
    int nhist;
    struct {
        int64_t when;
        int pos;
    } lens[HISTORY];           /* where the lens was sent, and when */
    int nlens;
    int stalled;
    /* The last picture made and what it was made from (making a 6 MP frame costs more than a frame time on a
     * slow machine; the scene changes only with the settings). */
    uint8_t *cache;
    size_t cache_len;
    int cache_key[8];
};

static struct state g_nodes[2];
static int g_next_fd = 1;

static const float k_patch_rgb[6][3] = {
    {0.60f, 0.12f, 0.08f}, {0.12f, 0.50f, 0.15f}, {0.08f, 0.15f, 0.60f},
    {0.90f, 0.90f, 0.90f}, {0.18f, 0.18f, 0.18f}, {0.03f, 0.03f, 0.03f},
};

void fake_patch(int patch, float rgb[3], float *x0, float *y0, float *x1, float *y1)
{
    memcpy(rgb, k_patch_rgb[patch], sizeof(float) * 3);
    *x0 = 0.05f + patch * 0.15f;
    *x1 = *x0 + 0.12f;
    *y0 = 0.10f;
    *y1 = 0.40f;
}

static int64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

void fake_reset(int rear_present, int front_present, struct fake_cam **rear, struct fake_cam **front)
{
    int i, k;

    for (i = 0; i < 2; i++) {
        for (k = 0; k < MAX_BUF; k++)
            free(g_nodes[i].buf[k]);
        free(g_nodes[i].cache);
    }
    memset(g_nodes, 0, sizeof(g_nodes));
    for (i = 0; i < 2; i++) {
        struct fake_cam *c = &g_nodes[i].cam;
        g_nodes[i].owner = -1;
        c->index = i;
        c->fourcc = FAKE_FMT_QGRBG10; /* the driver's default layout and order (both sensors, kernel patch 0112) */
        c->illum[0] = c->illum[1] = c->illum[2] = 1.0f;
        c->light = 1.0f;
        c->best_focus = 400;
        c->exp_us = 16000;
        c->gain = 256;
    }
    {
        struct fake_cam *c = &g_nodes[0].cam;
        c->card = Q20_CARD_REAR;
        c->nmodes = 4;
        c->modes[0] = (struct fake_mode){1640, 926, 16651000, 16588, 0, 1852};
        c->modes[1] = (struct fake_mode){3280, 2464, 41657000, 41594, 306, 2464};
        c->modes[2] = (struct fake_mode){3280, 1852, 33326000, 33263, 0, 1852};
        c->modes[3] = (struct fake_mode){1640, 1232, 33352000, 33289, 306, 2464};
        c->gain_min = 256;
        c->gain_max = 4096;
        c->has_focus = 1;
        c->focus_max = 744;
        c->focus_def = 284;
        c->focus = 284;
        c->black = 64;
        g_nodes[0].present = rear_present;
    }
    {
        struct fake_cam *c = &g_nodes[1].cam;
        c->card = Q20_CARD_FRONT;
        c->nmodes = 1;
        c->modes[0] = (struct fake_mode){1612, 1208, 33604000, 33604, 0, 1208};
        c->gain_min = 368;
        c->gain_max = 3680;
        c->gain = 368;
        c->black = 42;
        g_nodes[1].present = front_present;
    }
    if (rear)
        *rear = rear_present ? &g_nodes[0].cam : NULL;
    if (front)
        *front = front_present ? &g_nodes[1].cam : NULL;
}

/* fd -> node: fd = 100 * (node + 1) + n */
static struct state *node_of(int fd)
{
    int i = fd / 100 - 1;

    if (i < 0 || i > 1 || !g_nodes[i].present)
        return NULL;
    return &g_nodes[i];
}

static int f_open(const char *path, int flags)
{
    int i;

    (void)flags;
    if (sscanf(path, "/dev/video%d", &i) != 1 || i < 0 || i > 1 || !g_nodes[i].present) {
        errno = ENOENT;
        return -1;
    }
    return 100 * (i + 1) + (g_next_fd++ % 100);
}

static void stop(struct state *s)
{
    s->cam.streaming = 0;
    s->nqueued = 0;
    s->ndone = 0;
}

static void free_bufs(struct state *s)
{
    int k;

    for (k = 0; k < MAX_BUF; k++) {
        free(s->buf[k]);
        s->buf[k] = NULL;
    }
    s->nbuf = 0;
    s->owner = -1;
    s->nqueued = 0;
    s->ndone = 0;
}

static int f_close(int fd)
{
    struct state *s = node_of(fd);

    if (s != NULL && s->owner == fd) {
        stop(s);
        free_bufs(s);
    }
    return 0;
}

/* The settings frame seq was taken with. */
static void settings_at(const struct state *s, uint32_t seq, int *exp_us, int *gain, int *pattern)
{
    int i;

    *exp_us = s->cam.exp_us;
    *gain = s->cam.gain;
    *pattern = s->cam.pattern;
    for (i = s->nhist - 1; i >= 0; i--) {
        if (s->hist[i].from <= seq) {
            *exp_us = s->hist[i].exp_us;
            *gain = s->hist[i].gain;
            *pattern = s->hist[i].pattern;
            return;
        }
    }
}

/* A sensor row takes as long in every mode, so a picture with fewer rows than its frame has room for is read early. */
static int line_ns(const struct fake_cam *c)
{
    return (int)(c->modes[0].frame_ns * 9 / 10 / c->modes[0].h);
}

/* Height in the quick mode's picture (0 to 1) of row y of a mode's. */
static float scene_v(const struct fake_mode *m, const struct fake_mode *quick, float y)
{
    return (y / m->h * m->rows - m->above) / quick->rows;
}

/* Where the lens was while a frame's texture (0.55 to 0.85 of the quick mode's height) was exposed; -1: on its way. */
static int lens_during(const struct state *s, int64_t ts, int exp_us)
{
    const struct fake_mode *m = &s->cam.modes[s->cam.mode], *q = &s->cam.modes[0];
    int64_t readout = (int64_t)line_ns(&s->cam) * m->h;
    int64_t from = ts - (int64_t)exp_us * 1000 + (int64_t)(readout * ((0.55 * q->rows + m->above) / m->rows));
    int64_t to = ts + (int64_t)(readout * ((0.85 * q->rows + m->above) / m->rows));
    int i, pos = s->nlens > 0 ? s->lens[0].pos : s->cam.focus;

    for (i = 1; i < s->nlens; i++) {
        if (s->lens[i].when + LENS_NS <= from)
            pos = s->lens[i].pos;
        else if (s->lens[i].when < to)
            return -1;
    }
    return pos;
}

/* One line of 10-bit values into the node's layout. */
static void put_line(uint8_t *line, const uint16_t *v, int w, int qcom)
{
    int x;

    if (qcom) {
        for (x = 0; x < w; x += 6) {
            uint64_t word = 0;
            int k;
            for (k = 0; k < 6 && x + k < w; k++)
                word |= (uint64_t)(v[x + k] & 0x3FF) << (10 * k);
            for (k = 0; k < 8; k++)
                line[(x / 6) * 8 + k] = (uint8_t)(word >> (8 * k));
        }
        return;
    }
    for (x = 0; x < w; x++) {
        uint8_t *g = line + (x >> 2) * 5;
        int k = x & 3;
        g[k] = (uint8_t)(v[x] >> 2);
        g[4] = (uint8_t)((g[4] & ~(3 << (2 * k))) | ((v[x] & 3) << (2 * k)));
    }
}

/* Radiance of the scene at (u, v) for colour c, focus factor sharp (1 = sharp, 0 = blurred), pixel (x, y). */
static float radiance(const struct fake_cam *c, float u, float v, int col, float sharp, int x, int y, int pattern)
{
    int p;

    if (pattern) {
        static const float bars[8][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0},
                                         {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0, 0, 0}};
        return bars[(int)(u * 8.0f) & 7][col] * 0.9f;
    }
    for (p = 0; p < 6; p++) {
        float x0 = 0.05f + p * 0.15f;
        if (u >= x0 && u < x0 + 0.12f && v >= 0.10f && v < 0.40f)
            return k_patch_rgb[p][col];
    }
    if (!c->flat && u >= 0.40f && u < 0.60f && v >= 0.55f && v < 0.85f) {
        int check = ((x >> 2) + (y >> 2)) & 1;
        return 0.30f + (check ? 0.20f : -0.20f) * sharp;
    }
    return 0.20f;
}

static void make_frame(struct state *s, int index, uint32_t seq, int64_t ts)
{
    const struct fake_cam *c = &s->cam;
    const struct fake_mode *m = &c->modes[c->mode];
    int exp_us, gain, focus, pattern, x, y;
    float scale, sharp, d;

    settings_at(s, seq, &exp_us, &gain, &pattern);
    focus = lens_during(s, ts, exp_us);
    if (c->make_ms > 0) {
        struct timespec ts = {c->make_ms / 1000, (long)(c->make_ms % 1000) * 1000000L};
        while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
            ;
    }
    {
        int key[8] = {c->mode * 0x10000 + fmt_index(c->fourcc), exp_us, gain, focus, pattern, (int)(c->light * 1000.0f),
                      (int)(c->illum[0] * 100.0f) * 10000 + (int)(c->illum[1] * 100.0f) * 100 + (int)(c->illum[2] * 100.0f),
                      c->flat * 100000 + c->best_focus};
        if (s->cache != NULL && s->cache_len == s->len && !memcmp(key, s->cache_key, sizeof(key))) {
            memcpy(s->buf[index], s->cache, s->len);
            return;
        }
        memcpy(s->cache_key, key, sizeof(key));
    }
    /* 0.20 grey, white light 1.0, 10 ms at 1x: 140 above black. */
    scale = c->light * exp_us * (gain / 256.0f) / 10000.0f * 700.0f;
    d = c->has_focus ? fabsf((float)(focus - c->best_focus)) / 60.0f : 0.0f;
    sharp = focus < 0 ? 0.0f : 1.0f / (1.0f + d * d);
    {
        int f = fmt_index(c->fourcc);
        uint16_t *row = malloc(sizeof(uint16_t) * (size_t)m->w);
        for (y = 0; y < m->h && row != NULL; y++) {
            float v = scene_v(m, &c->modes[0], y + 0.5f);
            for (x = 0; x < m->w; x++) {
                int col = k_fmts[f].cfa[y & 1][x & 1];
                float r = radiance(c, (x + 0.5f) / m->w, v, col, sharp, x, y, pattern) * c->illum[col] * scale;
                int val = c->black + (int)lrintf(r);
                row[x] = (uint16_t)(val > 1023 ? 1023 : val);
            }
            put_line(s->buf[index] + (size_t)y * s->stride, row, m->w, k_fmts[f].qcom);
        }
        free(row);
    }
    if (s->cache_len != s->len) {
        free(s->cache);
        s->cache = malloc(s->len);
        s->cache_len = s->cache ? s->len : 0;
    }
    if (s->cache != NULL)
        memcpy(s->cache, s->buf[index], s->len);
}

/* How long frame seq is: the mode's time, or its exposure and the mode's margin. */
static int64_t frame_length(const struct state *s, uint32_t seq)
{
    const struct fake_mode *m = &s->cam.modes[s->cam.mode];
    int exp_us, gain, pattern;
    int64_t need;

    settings_at(s, seq, &exp_us, &gain, &pattern);
    need = (int64_t)exp_us * 1000 + (m->frame_ns - (int64_t)m->exp_max_us * 1000);
    return need > m->frame_ns ? need : m->frame_ns;
}

/* The exposure the driver keeps. */
static int clamp_exposure(const struct fake_cam *c, int us)
{
    int max = c->stretch ? STRETCH_MAX_US : c->modes[c->mode].exp_max_us;

    us = us < 1 ? 1 : us > max ? max : us;
    if (c->line_ns > 0) {
        int64_t lines = ((int64_t)us * 1000 + c->line_ns / 2) / c->line_ns;
        us = (int)(((lines < 1 ? 1 : lines) * c->line_ns + 500) / 1000);
    }
    return us;
}

/* Makes every frame whose time has come; a frame with no buffer queued is dropped. */
static void advance(struct state *s)
{
    int64_t t;

    if (!s->cam.streaming || s->stalled)
        return;
    t = now_ns();
    while (s->next_ts <= t) {
        uint32_t seq = s->next_seq++;
        int64_t ts = s->next_ts;
        s->next_ts += frame_length(s, s->next_seq);
        if (s->nqueued > 0 && s->ndone < MAX_BUF) {
            int index = s->queued[0];
            memmove(s->queued, s->queued + 1, sizeof(int) * (size_t)(s->nqueued - 1));
            s->nqueued--;
            make_frame(s, index, seq, ts);
            s->done[s->ndone].index = index;
            s->done[s->ndone].seq = seq;
            s->done[s->ndone].ts = ts;
            s->done[s->ndone].error = 0;
            if (s->cam.stall_after > 0 && s->cam.delivered + s->ndone + 1 >= s->cam.stall_after) {
                /* The driver gives up: this buffer comes back flagged, the stream is stopped. */
                s->done[s->ndone].error = 1;
                s->ndone++;
                s->stalled = 1;
                if (!s->cam.stall_forever)
                    s->cam.stall_after = 0;
                return;
            }
            s->ndone++;
        }
    }
}

static void push_settings(struct state *s)
{
    uint32_t from = s->cam.streaming ? s->next_seq + 1 : 0;

    if (!s->cam.streaming)
        s->nhist = 0;
    if (s->nhist == HISTORY) {
        memmove(s->hist, s->hist + 1, sizeof(s->hist[0]) * (HISTORY - 1));
        s->nhist--;
    }
    s->hist[s->nhist].from = from;
    s->hist[s->nhist].exp_us = s->cam.exp_us;
    s->hist[s->nhist].gain = s->cam.gain;
    s->hist[s->nhist].pattern = s->cam.pattern;
    s->nhist++;
}

static int fail(int e)
{
    errno = e;
    return -1;
}

static void fill_fmt(struct state *s, struct v4l2_format *f)
{
    const struct fake_mode *m = &s->cam.modes[s->cam.mode];

    memset(&f->fmt.pix, 0, sizeof(f->fmt.pix));
    f->fmt.pix.width = (uint32_t)m->w;
    f->fmt.pix.height = (uint32_t)m->h;
    f->fmt.pix.pixelformat = s->cam.fourcc;
    f->fmt.pix.field = V4L2_FIELD_NONE;
    f->fmt.pix.bytesperline = (uint32_t)stride_of(s->cam.fourcc, m->w);
    f->fmt.pix.sizeimage = f->fmt.pix.bytesperline * (uint32_t)m->h;
}

static int f_ioctl(int fd, unsigned long req, void *arg)
{
    struct state *s = node_of(fd);
    struct fake_cam *c;

    if (s == NULL)
        return fail(EBADF);
    c = &s->cam;
    switch (req) {
    case VIDIOC_QUERYCAP: {
        struct v4l2_capability *cap = arg;
        memset(cap, 0, sizeof(*cap));
        snprintf((char *)cap->driver, sizeof(cap->driver), "q20_cam");
        snprintf((char *)cap->card, sizeof(cap->card), "%s", c->card);
        cap->capabilities = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING | V4L2_CAP_DEVICE_CAPS;
        cap->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING;
        return 0;
    }
    case VIDIOC_ENUM_FMT: {
        struct v4l2_fmtdesc *d = arg;
        if (d->index != 0 || d->type != V4L2_BUF_TYPE_VIDEO_CAPTURE)
            return fail(EINVAL);
        d->pixelformat = c->fourcc;
        return 0;
    }
    case VIDIOC_ENUM_FRAMESIZES: {
        struct v4l2_frmsizeenum *f = arg;
        if (f->index >= (uint32_t)c->nmodes || f->pixel_format != c->fourcc)
            return fail(EINVAL);
        f->type = V4L2_FRMSIZE_TYPE_DISCRETE;
        f->discrete.width = (uint32_t)c->modes[f->index].w;
        f->discrete.height = (uint32_t)c->modes[f->index].h;
        return 0;
    }
    case VIDIOC_ENUM_FRAMEINTERVALS: {
        struct v4l2_frmivalenum *f = arg;
        int k;
        if (f->index != 0)
            return fail(EINVAL);
        for (k = 0; k < c->nmodes; k++) {
            if ((uint32_t)c->modes[k].w == f->width && (uint32_t)c->modes[k].h == f->height) {
                f->type = V4L2_FRMIVAL_TYPE_DISCRETE;
                f->discrete.numerator = (uint32_t)(c->modes[k].frame_ns / 1000);
                f->discrete.denominator = 1000000;
                return 0;
            }
        }
        return fail(EINVAL);
    }
    case VIDIOC_G_FMT:
        fill_fmt(s, arg);
        return 0;
    case VIDIOC_S_FMT: {
        struct v4l2_format *f = arg;
        long want = (long)f->fmt.pix.width * f->fmt.pix.height, best = -1;
        int k, pick = 0;
        if (c->streaming || s->nbuf > 0)
            return fail(EBUSY);
        for (k = 0; k < c->nmodes; k++) {
            long d = labs((long)c->modes[k].w * c->modes[k].h - want);
            if (best < 0 || d < best) {
                best = d;
                pick = k;
            }
        }
        c->mode = pick;
        c->exp_us = clamp_exposure(c, c->exp_us);
        fill_fmt(s, f);
        return 0;
    }
    case VIDIOC_REQBUFS: {
        struct v4l2_requestbuffers *r = arg;
        struct v4l2_format f;
        uint32_t k;
        if (r->memory != V4L2_MEMORY_MMAP)
            return fail(EINVAL);
        if (s->owner >= 0 && s->owner != fd)
            return fail(EBUSY);
        if (c->streaming)
            return fail(EBUSY);
        free_bufs(s);
        if (r->count == 0)
            return 0;
        if (r->count < 2)
            r->count = 2;
        if (r->count > MAX_BUF)
            r->count = MAX_BUF;
        fill_fmt(s, &f);
        if (c->memory > 0 && (long)r->count * f.fmt.pix.sizeimage > c->memory)
            return fail(ENOMEM);
        s->len = f.fmt.pix.sizeimage;
        s->stride = (int)f.fmt.pix.bytesperline;
        for (k = 0; k < r->count; k++)
            s->buf[k] = calloc(1, s->len);
        s->nbuf = (int)r->count;
        s->owner = fd;
        return 0;
    }
    case VIDIOC_QUERYBUF: {
        struct v4l2_buffer *b = arg;
        if (b->index >= (uint32_t)s->nbuf)
            return fail(EINVAL);
        b->length = (uint32_t)s->len;
        b->m.offset = b->index * OFFSET_STEP;
        return 0;
    }
    case VIDIOC_QBUF: {
        struct v4l2_buffer *b = arg;
        int k;
        if (b->index >= (uint32_t)s->nbuf)
            return fail(EINVAL);
        for (k = 0; k < s->nqueued; k++)
            if (s->queued[k] == (int)b->index)
                return fail(EINVAL);
        s->queued[s->nqueued++] = (int)b->index;
        return 0;
    }
    case VIDIOC_DQBUF: {
        struct v4l2_buffer *b = arg;
        if (!c->streaming)
            return fail(EINVAL);
        advance(s);
        if (s->ndone == 0)
            return fail(EAGAIN);
        b->index = (uint32_t)s->done[0].index;
        b->sequence = s->done[0].seq;
        b->timestamp.tv_sec = (time_t)(s->done[0].ts / 1000000000LL);
        b->timestamp.tv_usec = (suseconds_t)(s->done[0].ts % 1000000000LL / 1000);
        b->flags = V4L2_BUF_FLAG_MAPPED | V4L2_BUF_FLAG_DONE | (s->done[0].error ? V4L2_BUF_FLAG_ERROR : 0);
        b->bytesused = (uint32_t)s->len;
        b->length = (uint32_t)s->len;
        if (!s->done[0].error)
            c->delivered++;
        memmove(s->done, s->done + 1, sizeof(s->done[0]) * (size_t)(s->ndone - 1));
        s->ndone--;
        return 0;
    }
    case VIDIOC_STREAMON:
        if (c->streaming)
            return 0;
        if (s->nqueued < 2)
            return fail(ENOBUFS);
        if (c->streamon_eio > 0) {
            c->streamon_eio--;
            return fail(EIO);
        }
        if (c->streamon_busy > 0) {
            c->streamon_busy--;
            return fail(EBUSY);
        }
        c->streaming = 1;
        c->streamons++;
        if (c->exp_us > c->exp_us_max)
            c->exp_us_max = c->exp_us;
        s->stalled = 0;
        s->next_seq = 3;
        s->nhist = 0;
        s->hist[0].from = 0;
        s->hist[0].exp_us = c->exp_us;
        s->hist[0].gain = c->gain;
        s->hist[0].pattern = c->pattern;
        s->nhist = 1;
        s->next_ts = now_ns() + frame_length(s, s->next_seq);
        return 0;
    case VIDIOC_STREAMOFF:
        c->streamoffs++;
        stop(s);
        s->stalled = 0;
        return 0;
    case VIDIOC_QUERYCTRL: {
        struct v4l2_queryctrl *q = arg;
        uint32_t id = q->id;
        memset(q, 0, sizeof(*q));
        q->id = id;
        q->step = 1;
        if (id == V4L2_CID_EXPOSURE) {
            q->minimum = 1;
            q->maximum = 1000000;
            q->default_value = 16000;
        } else if (id == V4L2_CID_GAIN) {
            q->minimum = c->gain_min;
            q->maximum = c->gain_max;
            q->default_value = c->gain_min;
        } else if (id == V4L2_CID_FOCUS_ABSOLUTE && c->has_focus) {
            q->minimum = 0;
            q->maximum = c->focus_max;
            q->default_value = c->focus_def;
        } else if (id == Q20_CID_TEST_PATTERN || (id == V4L2_CID_EXPOSURE_AUTO_PRIORITY && !c->no_stretch)) {
            q->minimum = 0;
            q->maximum = 1;
        } else {
            return fail(EINVAL);
        }
        return 0;
    }
    case VIDIOC_S_CTRL: {
        struct v4l2_control *k = arg;
        c->s_ctrls++;
        if (k->id == V4L2_CID_EXPOSURE) {
            c->exp_us = clamp_exposure(c, k->value);
            if (c->streaming && c->exp_us > c->exp_us_max)
                c->exp_us_max = c->exp_us;
        } else if (k->id == V4L2_CID_EXPOSURE_AUTO_PRIORITY && !c->no_stretch) {
            c->stretch = k->value != 0;
            c->exp_us = clamp_exposure(c, c->exp_us);
        } else if (k->id == V4L2_CID_GAIN) {
            int v = k->value < c->gain_min ? c->gain_min : k->value > c->gain_max ? c->gain_max : k->value;
            c->gain = v / 8 * 8;
        } else if (k->id == V4L2_CID_FOCUS_ABSOLUTE && c->has_focus) {
            if (s->nlens == 0) {
                s->lens[0].when = 0;
                s->lens[s->nlens++].pos = c->focus;
            }
            if (s->nlens == HISTORY) {
                memmove(s->lens, s->lens + 1, sizeof(s->lens[0]) * (HISTORY - 1));
                s->nlens--;
            }
            c->focus = k->value < 0 ? 0 : k->value > c->focus_max ? c->focus_max : k->value;
            c->focus_writes++;
            s->lens[s->nlens].when = now_ns();
            s->lens[s->nlens++].pos = c->focus;
        } else if (k->id == Q20_CID_TEST_PATTERN) {
            c->pattern = k->value != 0;
        } else {
            return fail(EINVAL);
        }
        push_settings(s);
        return 0;
    }
    case VIDIOC_G_CTRL: {
        struct v4l2_control *k = arg;
        if (k->id == V4L2_CID_EXPOSURE)
            k->value = c->exp_us;
        else if (k->id == V4L2_CID_GAIN)
            k->value = c->gain;
        else if (k->id == V4L2_CID_FOCUS_ABSOLUTE && c->has_focus)
            k->value = c->focus;
        else if (k->id == Q20_CID_TEST_PATTERN)
            k->value = c->pattern;
        else if (k->id == V4L2_CID_EXPOSURE_AUTO_PRIORITY && !c->no_stretch)
            k->value = c->stretch;
        else if (k->id == Q20_CID_LINE_TIME_NS)
            k->value = line_ns(c);
        else
            return fail(EINVAL);
        return 0;
    }
    default:
        return fail(ENOTTY);
    }
}

static void *f_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    struct state *s = node_of(fd);
    long i = off / OFFSET_STEP;

    (void)addr;
    (void)prot;
    (void)flags;
    if (s == NULL || i < 0 || i >= s->nbuf || len > s->len) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    return s->buf[i];
}

static int f_munmap(void *addr, size_t len)
{
    (void)addr;
    (void)len;
    return 0;
}

static int f_poll(struct pollfd *fds, nfds_t n, int timeout_ms)
{
    struct state *s = n ? node_of(fds[0].fd) : NULL;
    int64_t end = now_ns() + (int64_t)timeout_ms * 1000000LL;

    if (s == NULL)
        return fail(EINVAL);
    for (;;) {
        fds[0].revents = 0;
        if (!s->cam.streaming || (s->stalled && s->ndone == 0)) {
            fds[0].revents = POLLERR;
            return 1;
        }
        advance(s);
        if (s->ndone > 0) {
            fds[0].revents = POLLIN;
            return 1;
        }
        if (now_ns() >= end)
            return 0;
        {
            struct timespec ts = {0, 1000000};
            nanosleep(&ts, NULL);
        }
    }
}

const struct q20_sys fake_sys = {
    .open = f_open,
    .close = f_close,
    .ioctl = f_ioctl,
    .mmap = f_mmap,
    .munmap = f_munmap,
    .poll = f_poll,
};
