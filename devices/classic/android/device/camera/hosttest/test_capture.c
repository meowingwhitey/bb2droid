// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * Host test of the capture side of camera.q20: the image pipeline (../isp.c), the 3A (../aaa.c), the output
 * sizes (../streams.c), the V4L2 code (../v4l2.c) and the capture engine (../engine.c), against the stand-in
 * driver of fake_v4l2.c (synthetic Bayer frames in real time). run.sh builds it on Linux with the stand-in log
 * header of stub/ and the JPEG stand-in of jpeg_stub.c (test_jpeg.c tests the real encoder).
 * Every case runs in a child process of its own with a time limit, so a deadlock shows as a failure.
 *
 *   test_capture [case ...]     all cases when none is named; exit status 0 when every case passed
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <linux/videodev2.h>

#include "aaa.h"
#include "engine.h"
#include "fake_v4l2.h"
#include "isp.h"
#include "streams.h"
#include "v4l2.h"

FILE *q20_test_log;
static int g_failed;
static const char *g_case;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (!(cond)) {                                                \
            fprintf(stderr, "FAIL %s line %d: ", g_case, __LINE__);   \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
            g_failed = 1;                                             \
        }                                                             \
    } while (0)

/* ------------------------------------------------------------------ helpers */

static void pack_mipi(uint8_t *line, int x, int v)
{
    uint8_t *g = line + (x >> 2) * 5;
    int k = x & 3;

    g[k] = (uint8_t)(v >> 2);
    g[4] = (uint8_t)((g[4] & ~(3 << (2 * k))) | ((v & 3) << (2 * k)));
}

/* QCOM packing: pixel k of each 64-bit little-endian word in bits 10k+9..10k. */
static void pack_qcom(uint8_t *line, int x, int v)
{
    uint8_t *w = line + (x / 6) * 8;
    uint64_t word = 0;
    int k;

    for (k = 0; k < 8; k++)
        word |= (uint64_t)w[k] << (8 * k);
    word &= ~((uint64_t)0x3FF << (10 * (x % 6)));
    word |= (uint64_t)(v & 0x3FF) << (10 * (x % 6));
    for (k = 0; k < 8; k++)
        w[k] = (uint8_t)(word >> (8 * k));
}

/* A raw frame: value(x, y, colour) for each pixel of a GBRG mosaic, MIPI packed or (qcom) QCOM-packed with the
 * driver's 16-byte line padding. */
static struct q20_raw make_raw_packed(int w, int h, int (*value)(int x, int y, int c, void *ctx), void *ctx, int qcom)
{
    struct q20_raw r;
    int stride = qcom ? ((w + 5) / 6 * 8 + 15) & ~15 : (((w * 10 + 7) / 8) + 7) & ~7, x, y;
    uint8_t *data = calloc((size_t)stride, (size_t)h);

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int c = (y & 1) ? ((x & 1) ? 1 : 0) : ((x & 1) ? 2 : 1);
            if (qcom)
                pack_qcom(data + (size_t)y * stride, x, value(x, y, c, ctx));
            else
                pack_mipi(data + (size_t)y * stride, x, value(x, y, c, ctx));
        }
    r.data = data;
    r.width = w;
    r.height = h;
    r.stride = stride;
    r.order = Q20_BAYER_GBRG;
    r.packing = qcom ? Q20_RAW10_QCOM : Q20_RAW10_MIPI;
    return r;
}

static struct q20_raw make_raw(int w, int h, int (*value)(int x, int y, int c, void *ctx), void *ctx)
{
    return make_raw_packed(w, h, value, ctx, 0);
}

static int flat_value(int x, int y, int c, void *ctx)
{
    (void)x;
    (void)y;
    (void)c;
    return *(int *)ctx;
}

static void neutral_tone(struct q20_tone *t, int black)
{
    memset(t, 0, sizeof(*t));
    t->black = black;
    t->white = 1023;
    t->gain[0] = t->gain[1] = t->gain[2] = 1.0f;
    t->saturation = 1.0f;
    q20_tone_build(t);
}

/* A ramp across the frame with a different level per colour (so that every pixel differs from its neighbours). */
static int flat_or_ramp(int x, int y, int c, void *ctx)
{
    (void)ctx;
    return 64 + (x * 3 + y * 2 + c * 97) % 900;
}

/* ------------------------------------------------------------------ pipeline */

static void case_raw_unpack(void)
{
    int w = 37, h = 3, x, y;
    int vals[3 * 37];
    struct q20_raw r;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            vals[y * w + x] = (x * 97 + y * 31) % 1024;
    {
        int stride = ((w * 10 + 7) / 8 + 7) & ~7;
        uint8_t *d = calloc((size_t)stride, (size_t)h + 1);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                pack_mipi(d + (size_t)y * stride, x, vals[y * w + x]);
        r.data = d;
        r.width = w;
        r.height = h;
        r.stride = stride;
        r.order = Q20_BAYER_GBRG;
        r.packing = Q20_RAW10_MIPI;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                CHECK(q20_raw_pixel(&r, x, y) == vals[y * w + x], "MIPI pixel %d,%d: %d, not %d", x, y,
                      q20_raw_pixel(&r, x, y), vals[y * w + x]);
        free(d);
    }
    {
        /* QCOM-packed, 37 pixels: 7 words, the last one partly used; lines padded to 16 bytes. */
        int stride = ((w + 5) / 6 * 8 + 15) & ~15;
        uint8_t *d = calloc((size_t)stride, (size_t)h + 1);
        CHECK(stride == 64, "stride %d", stride);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                pack_qcom(d + (size_t)y * stride, x, vals[y * w + x]);
        r.data = d;
        r.width = w;
        r.height = h;
        r.stride = stride;
        r.order = Q20_BAYER_GBRG;
        r.packing = Q20_RAW10_QCOM;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
                CHECK(q20_raw_pixel(&r, x, y) == vals[y * w + x], "QCOM pixel %d,%d: %d, not %d", x, y,
                      q20_raw_pixel(&r, x, y), vals[y * w + x]);
        /* Bits 63..60 of each word are 0. */
        for (y = 0; y < h; y++)
            for (x = 0; x < 7; x++)
                CHECK((d[(size_t)y * stride + x * 8 + 7] & 0xF0) == 0, "word %d of line %d: top bits", x, y);
        free(d);
    }
    {
        /* The same mosaic in both layouts renders the same picture, also from crops that start inside a word. */
        static const int crops[][4] = {{0, 0, 328, 186}, {8, 2, 300, 180}, {14, 4, 290, 170}};
        struct q20_raw m = make_raw_packed(328, 186, flat_or_ramp, NULL, 0);
        struct q20_raw q = make_raw_packed(328, 186, flat_or_ramp, NULL, 1);
        struct q20_tone t;
        unsigned c;
        neutral_tone(&t, 64);
        for (c = 0; c < 3; c++) {
            int quality;
            for (quality = 0; quality < 2; quality++) {
                struct q20_rect crop = {crops[c][0], crops[c][1], crops[c][2], crops[c][3]};
                uint8_t *a = calloc(1, 200 * 120 * 4), *b = calloc(1, 200 * 120 * 4);
                struct q20_image ia = {Q20_IMG_RGBA, 200, 120, a, 800, NULL, NULL, NULL, 0, 0, 0};
                struct q20_image ib = {Q20_IMG_RGBA, 200, 120, b, 800, NULL, NULL, NULL, 0, 0, 0};
                CHECK(q20_isp_render(&m, &crop, &t, &ia, quality) == 0 && q20_isp_render(&q, &crop, &t, &ib, quality) == 0,
                      "render");
                CHECK(!memcmp(a, b, 200 * 120 * 4), "MIPI and QCOM layouts differ (crop %u, quality %d)", c, quality);
                free(a);
                free(b);
            }
        }
        free((void *)m.data);
        free((void *)q.data);
    }
    {
        uint16_t d16[37];
        uint8_t d8[37];
        for (x = 0; x < w; x++) {
            d16[x] = (uint16_t)vals[x];
            d8[x] = (uint8_t)(vals[x] >> 2);
        }
        r.data = (const uint8_t *)d16;
        r.height = 1;
        r.stride = (int)sizeof(d16);
        r.packing = Q20_RAW10_16;
        for (x = 0; x < w; x++)
            CHECK(q20_raw_pixel(&r, x, 0) == vals[x], "16-bit pixel %d", x);
        r.data = d8;
        r.stride = (int)sizeof(d8);
        r.packing = Q20_RAW8;
        for (x = 0; x < w; x++)
            CHECK(q20_raw_pixel(&r, x, 0) == (vals[x] & ~3), "8-bit pixel %d", x);
    }
}

/* A grey field stays grey, in every output kind, both demosaics, every chroma layout. */
static void case_grey_stays_grey(void)
{
    int level = 64 + 300, qcom;
    struct q20_rect crop = {0, 0, 328, 186};
    struct q20_tone t;
    static const int sizes[][2] = {{80, 45}, {160, 120}, {320, 180}, {640, 480}};
    unsigned s;

    neutral_tone(&t, 64);
    for (qcom = 0; qcom < 2; qcom++) {
    struct q20_raw r = make_raw_packed(328, 186, flat_value, &level, qcom);
    for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        int w = sizes[s][0], h = sizes[s][1], i;
        struct q20_image img = {Q20_IMG_RGBA, w, h, NULL, w * 4, NULL, NULL, NULL, 0, 0, 0};
        uint8_t *buf = malloc((size_t)w * h * 4 + 64);
        memset(buf, 0xA5, (size_t)w * h * 4 + 64);
        img.data = buf;
        CHECK(q20_isp_render(&r, &crop, &t, &img, 0) == 0, "render RGBA %dx%d", w, h);
        for (i = 0; i < w * h; i++) {
            uint8_t *p = buf + 4 * i;
            if (abs(p[0] - p[1]) > 1 || abs(p[2] - p[1]) > 1 || p[3] != 255) {
                CHECK(0, "RGBA %dx%d pixel %d not grey: %d %d %d %d", w, h, i, p[0], p[1], p[2], p[3]);
                break;
            }
        }
        CHECK(buf[(size_t)w * h * 4] == 0xA5, "RGBA %dx%d wrote past the picture", w, h);
        /* YUV: planar (YV12-like) and semi-planar (NV21-like). */
        {
            int cw = (w + 1) / 2, ch = (h + 1) / 2, step;
            for (step = 1; step <= 2; step++) {
                size_t ysz = (size_t)w * h, csz = (size_t)cw * step * ch;
                uint8_t *yuv = malloc(ysz + 2 * csz + 64);
                struct q20_image y = {Q20_IMG_YUV420, w, h, NULL, 0, yuv, NULL, NULL, w, cw * step, step};
                memset(yuv, 0xA5, ysz + 2 * csz + 64);
                if (step == 1) {
                    y.cr = yuv + ysz;
                    y.cb = yuv + ysz + csz;
                } else {
                    y.cr = yuv + ysz;
                    y.cb = yuv + ysz + 1;
                }
                CHECK(q20_isp_render(&r, &crop, &t, &y, 0) == 0, "render YUV %dx%d step %d", w, h, step);
                for (i = 0; i < cw * ch; i++) {
                    int cb = y.cb[(size_t)(i / cw) * y.cstride + (i % cw) * step];
                    int cr = y.cr[(size_t)(i / cw) * y.cstride + (i % cw) * step];
                    if (abs(cb - 128) > 1 || abs(cr - 128) > 1) {
                        CHECK(0, "YUV %dx%d step %d chroma %d: %d %d", w, h, step, i, cb, cr);
                        break;
                    }
                }
                CHECK(abs(yuv[0] - buf[1]) <= 1, "Y %d vs RGB %d", yuv[0], buf[1]);
                CHECK(yuv[ysz + (step == 1 ? 2 * csz : csz)] == 0xA5, "YUV %dx%d step %d wrote past the planes", w,
                      h, step);
                free(yuv);
            }
        }
        free(buf);
    }
    free((void *)r.data);
    }
}

/* The scene's colour patches come out with the right hue (white light, neutral gains). */
struct scene {
    float scale;
};
static int scene_value(int x, int y, int c, void *ctx)
{
    struct scene *s = ctx;
    float u = (x + 0.5f) / 1640.0f, v = (y + 0.5f) / 926.0f, rad = 0.2f;
    int p;
    for (p = 0; p < 6; p++) {
        float rgb[3], x0, y0, x1, y1;
        fake_patch(p, rgb, &x0, &y0, &x1, &y1);
        if (u >= x0 && u < x1 && v >= y0 && v < y1)
            rad = rgb[c];
    }
    return 64 + (int)lrintf(rad * s->scale);
}

static void patch_colour(const uint8_t *rgba, int w, int h, int p, int out[3])
{
    float rgb[3], x0, y0, x1, y1;
    int cx, cy;
    fake_patch(p, rgb, &x0, &y0, &x1, &y1);
    cx = (int)((x0 + x1) / 2 * w);
    cy = (int)((y0 + y1) / 2 * h);
    out[0] = rgba[4 * (cy * w + cx)];
    out[1] = rgba[4 * (cy * w + cx) + 1];
    out[2] = rgba[4 * (cy * w + cx) + 2];
}

static void case_colour_patches(void)
{
    struct scene sc = {900.0f};
    struct q20_raw r = make_raw(1640, 926, scene_value, &sc);
    struct q20_rect crop = {0, 0, 1640, 926};
    struct q20_tone t;
    int w, q;

    neutral_tone(&t, 64);
    t.saturation = 1.25f;
    q20_tone_build(&t);
    for (q = 0; q < 2; q++) {
        int c[6][3];
        w = q ? 1280 : 640;
        int h = q ? 720 : 360, p;
        uint8_t *buf = malloc((size_t)w * h * 4);
        struct q20_image img = {Q20_IMG_RGBA, w, h, buf, w * 4, NULL, NULL, NULL, 0, 0, 0};
        CHECK(q20_isp_render(&r, &crop, &t, &img, q) == 0, "render");
        for (p = 0; p < 6; p++)
            patch_colour(buf, w, h, p, c[p]);
        CHECK(c[0][0] > c[0][1] + 60 && c[0][0] > c[0][2] + 60, "red patch %d %d %d", c[0][0], c[0][1], c[0][2]);
        CHECK(c[1][1] > c[1][0] + 60 && c[1][1] > c[1][2] + 60, "green patch %d %d %d", c[1][0], c[1][1], c[1][2]);
        CHECK(c[2][2] > c[2][0] + 60 && c[2][2] > c[2][1] + 60, "blue patch %d %d %d", c[2][0], c[2][1], c[2][2]);
        CHECK(abs(c[3][0] - c[3][2]) < 6 && c[3][1] > 200, "white patch %d %d %d", c[3][0], c[3][1], c[3][2]);
        CHECK(abs(c[4][0] - c[4][2]) < 6 && c[4][1] > c[5][1] + 40, "grey %d %d %d / black %d", c[4][0], c[4][1],
              c[4][2], c[5][1]);
        free(buf);
    }
    free((void *)r.data);
}

/* Statistics: the means follow the illuminant, the focus measure follows the texture. */
static void case_statistics(void)
{
    struct scene sc = {600.0f};
    struct q20_raw r = make_raw(1640, 926, scene_value, &sc);
    struct q20_stats st;
    int level = 1023, clip;

    q20_isp_stats(&r, 64, 1023, NULL, &st);
    CHECK(st.samples > 2000, "samples %u", st.samples);
    CHECK(st.luma > 100 && st.luma < 250, "luma %.1f", st.luma);
    CHECK(st.clipped < 0.01, "clipped %.3f", st.clipped);
    free((void *)r.data);
    r = make_raw(328, 186, flat_value, &level);
    q20_isp_stats(&r, 64, 1023, NULL, &st);
    CHECK(st.clipped > 0.99, "all clipped: %.3f", st.clipped);
    clip = st.mean[1] == 0.0;
    CHECK(clip, "clipped cells left out of the means (%.1f)", st.mean[1]);
    CHECK(st.contrast < 0.5, "flat field contrast %.2f", st.contrast);
    free((void *)r.data);
}

/* ------------------------------------------------------------------ 3A */

/* A sensor model: latency 2 frames, luma = k * exposure * gain, clipped at the range. */
struct model {
    struct q20_exposure hist[64];
    int n;
};

static void ae_run(double k, int frames, struct q20_ae *ae, const struct q20_exposure_limits *lim,
                   const struct q20_ctl *ctl, int *converged_at, double *last_luma, int flash)
{
    struct q20_exposure hist[512];
    int f;
    *converged_at = -1;
    for (f = 0; f < frames && f < 510; f++) {
        struct q20_stats st;
        struct q20_exposure got = f >= 2 ? hist[f - 2] : ae->want;
        double l = k * (double)got.exp_ns * got.again * got.dgain;
        memset(&st, 0, sizeof(st));
        st.luma = l > 959 ? 959 : l;
        st.clipped = l > 900 ? 0.5 : 0.0;
        st.mean[0] = st.mean[1] = st.mean[2] = st.luma;
        q20_ae_frame(ae, ctl, lim, &got, &st, 959, flash);
        hist[f] = ae->want;
        if (ae->state == Q20_AE_STATE_CONVERGED && *converged_at < 0)
            *converged_at = f;
        *last_luma = st.luma;
    }
}

static void base_ctl(struct q20_ctl *c)
{
    memset(c, 0, sizeof(*c));
    c->mode = Q20_MODE_AUTO;
    c->ae_mode = Q20_AE_ON;
    c->antibanding = Q20_ANTIBANDING_OFF;
    c->fps_min = 15;
    c->fps_max = 30;
    c->awb_mode = Q20_AWB_AUTO;
    c->af_mode = Q20_AF_CONTINUOUS_PICTURE;
}

static void case_ae_converges(void)
{
    struct q20_exposure_limits lim = {13000, 16588000, 16651000, 16651000, 1.0f, 16.0f, 2.0f};
    struct q20_ctl ctl;
    static const double scenes[] = {3e-6, 3e-5, 3e-4, 3e-3};
    double target = 0.15 * 959, luma;
    unsigned i;

    base_ctl(&ctl);
    for (i = 0; i < sizeof(scenes) / sizeof(scenes[0]); i++) {
        struct q20_ae ae;
        int at, f, changes = 0;
        q20_ae_init(&ae, &lim);
        ae_run(scenes[i], 40, &ae, &lim, &ctl, &at, &luma, 0);
        CHECK(at >= 0 && at <= 30, "scene %u: converged at frame %d", i, at);
        CHECK(fabs(log2(luma / target)) < 0.25 || (i == 0 && ae.state == Q20_AE_STATE_CONVERGED),
              "scene %u: luma %.1f, target %.1f", i, luma, target);
        /* No hunting once there: 30 more frames without a change. */
        {
            struct q20_exposure before = ae.want;
            for (f = 0; f < 30; f++) {
                struct q20_stats st;
                double l = scenes[i] * (double)ae.want.exp_ns * ae.want.again * ae.want.dgain;
                memset(&st, 0, sizeof(st));
                st.luma = l > 959 ? 959 : l;
                q20_ae_frame(&ae, &ctl, &lim, &ae.want, &st, 959, 0);
                if (ae.want.exp_ns != before.exp_ns || ae.want.again != before.again)
                    changes++;
                before = ae.want;
            }
            CHECK(changes == 0, "scene %u: %d changes after convergence", i, changes);
        }
        CHECK(ae.want.exp_ns <= lim.exp_max_ns && ae.want.again <= lim.again_max && ae.want.dgain <= 2.0f,
              "scene %u: out of the limits", i);
    }
    /* Too dark for the sensor: converged at the limit, flash required in auto-flash mode. */
    {
        struct q20_ae ae;
        int at;
        q20_ae_init(&ae, &lim);
        ctl.ae_mode = Q20_AE_ON_AUTO_FLASH;
        ae_run(3e-8, 60, &ae, &lim, &ctl, &at, &luma, 1);
        CHECK(ae.state == Q20_AE_STATE_FLASH_REQUIRED, "dark scene, auto flash: state %d", ae.state);
        CHECK(ae.want.again >= 15.9f && ae.want.dgain >= 1.99f, "dark scene at the limit: %.2f %.2f", ae.want.again,
              ae.want.dgain);
        /* Precapture with the auto flash: the AE asks for the flash and ends converged. */
        ctl.ae_trigger = Q20_TRIGGER_START;
        ae_run(3e-8, 1, &ae, &lim, &ctl, &at, &luma, 1);
        CHECK(ae.flash_wanted, "precapture in the dark with auto flash wants the flash");
        CHECK(ae.state == Q20_AE_STATE_PRECAPTURE, "precapture state %d", ae.state);
        ctl.ae_trigger = Q20_TRIGGER_IDLE;
        ae_run(3e-5, 40, &ae, &lim, &ctl, &at, &luma, 1);
        CHECK(ae.state == Q20_AE_STATE_CONVERGED, "precapture ends converged: %d", ae.state);
    }
    /* Exposure compensation +2 EV doubles twice. */
    {
        struct q20_ae a0, a1;
        double l0, l1;
        int at;
        base_ctl(&ctl);
        q20_ae_init(&a0, &lim);
        q20_ae_init(&a1, &lim);
        ae_run(3e-4, 40, &a0, &lim, &ctl, &at, &l0, 0);
        ctl.ae_comp = 6;
        ae_run(3e-4, 40, &a1, &lim, &ctl, &at, &l1, 0);
        CHECK(fabs(log2(l1 / l0) - 2.0) < 0.35, "+2 EV: %.1f -> %.1f", l0, l1);
    }
    /* Lock: nothing moves. */
    {
        struct q20_ae ae;
        struct q20_exposure w;
        int at;
        base_ctl(&ctl);
        q20_ae_init(&ae, &lim);
        w = ae.want;
        ctl.ae_lock = 1;
        ae_run(3e-3, 10, &ae, &lim, &ctl, &at, &luma, 0);
        CHECK(ae.state == Q20_AE_STATE_LOCKED && ae.want.exp_ns == w.exp_ns, "lock");
    }
}

static void case_anti_banding(void)
{
    struct q20_exposure_limits lim = {13000, 33263000, 33326000, 33326000, 1.0f, 16.0f, 2.0f};
    struct q20_ctl ctl;
    struct q20_ae ae;
    double luma;
    int at;

    base_ctl(&ctl);
    ctl.antibanding = Q20_ANTIBANDING_50HZ;
    q20_ae_init(&ae, &lim);
    ae_run(5e-6, 40, &ae, &lim, &ctl, &at, &luma, 0);
    CHECK(ae.want.exp_ns >= 10000000 && ae.want.exp_ns % 10000000 == 0, "50 Hz: exposure %lld ns",
          (long long)ae.want.exp_ns);
    /* Below one period nothing can be done (and nothing is changed). */
    q20_ae_init(&ae, &lim);
    ae_run(3e-4, 40, &ae, &lim, &ctl, &at, &luma, 0);
    CHECK(ae.want.exp_ns < 10000000, "bright: exposure %lld ns", (long long)ae.want.exp_ns);
}

static void case_awb_grey_world(void)
{
    struct q20_awb awb;
    struct q20_ctl ctl;
    struct q20_stats st;
    int f;

    base_ctl(&ctl);
    q20_awb_init(&awb);
    memset(&st, 0, sizeof(st));
    /* Warm light: red strong, blue weak. */
    st.mean[0] = 160;
    st.mean[1] = 100;
    st.mean[2] = 60;
    for (f = 0; f < 30; f++)
        q20_awb_frame(&awb, &ctl, &st);
    CHECK(fabsf(awb.gain[0] * 160 - 100) < 4 && fabsf(awb.gain[2] * 60 - 100) < 4, "gains %.3f %.3f", awb.gain[0],
          awb.gain[2]);
    CHECK(awb.state == Q20_AWB_STATE_CONVERGED, "state %d", awb.state);
    ctl.awb_lock = 1;
    st.mean[0] = 50;
    q20_awb_frame(&awb, &ctl, &st);
    CHECK(awb.state == Q20_AWB_STATE_LOCKED && fabsf(awb.gain[0] * 160 - 100) < 4, "lock");
    ctl.awb_lock = 0;
    ctl.awb_mode = Q20_AWB_INCANDESCENT;
    q20_awb_frame(&awb, &ctl, &st);
    CHECK(awb.state == Q20_AWB_STATE_INACTIVE && awb.gain[2] > awb.gain[0], "incandescent preset");
}

static double contrast_at(int pos, int best)
{
    double d = (pos - best) / 60.0;
    return 50.0 / (1.0 + d * d) + 5.0;
}

static void case_af_sweep(void)
{
    struct q20_af af;
    struct q20_ctl ctl;
    struct q20_stats st;
    int f, seen_scan = 0;
    int pos_hist[8] = {0};

    base_ctl(&ctl);
    ctl.af_mode = Q20_AF_AUTO;
    q20_af_init(&af, 0, 0, 744, 284);
    memset(&st, 0, sizeof(st));
    ctl.af_trigger = Q20_TRIGGER_START;
    for (f = 0; f < 80; f++) {
        /* The frame shows the lens where it was asked to be two frames ago. */
        st.contrast = contrast_at(pos_hist[(f + 6) % 8], 430);
        q20_af_frame(&af, &ctl, &st, 10.0f);
        pos_hist[f % 8] = af.pos;
        ctl.af_trigger = Q20_TRIGGER_IDLE;
        if (af.state == Q20_AF_STATE_ACTIVE_SCAN)
            seen_scan = 1;
        if (af.state == Q20_AF_STATE_FOCUSED_LOCKED || af.state == Q20_AF_STATE_NOT_FOCUSED_LOCKED)
            break;
    }
    CHECK(seen_scan, "ACTIVE_SCAN before the lock (CameraX's tap-to-focus waits for it)");
    CHECK(af.state == Q20_AF_STATE_FOCUSED_LOCKED, "state %d after %d frames", af.state, f);
    CHECK(abs(af.pos - 430) <= 40, "lens at %d, sharpest at 430", af.pos);
    CHECK(f < 70, "sweep took %d frames", f);
    /* Nothing to focus on: not focused, back to the rest position. */
    q20_af_init(&af, 0, 0, 744, 284);
    ctl.af_trigger = Q20_TRIGGER_START;
    for (f = 0; f < 80; f++) {
        st.contrast = 5.0;
        q20_af_frame(&af, &ctl, &st, 10.0f);
        ctl.af_trigger = Q20_TRIGGER_IDLE;
        if (af.state == Q20_AF_STATE_NOT_FOCUSED_LOCKED || af.state == Q20_AF_STATE_FOCUSED_LOCKED)
            break;
    }
    CHECK(af.state == Q20_AF_STATE_NOT_FOCUSED_LOCKED && af.pos == 284, "flat: state %d pos %d", af.state, af.pos);
    /* Continuous picture: rests at the hyperfocal position, a trigger scans (passively) and locks. */
    ctl.af_mode = Q20_AF_CONTINUOUS_PICTURE;
    q20_af_init(&af, 0, 0, 744, 284);
    q20_af_frame(&af, &ctl, &st, 10.0f);
    CHECK(af.state == Q20_AF_STATE_PASSIVE_FOCUSED && af.pos == 284, "continuous rest: %d %d", af.state, af.pos);
    ctl.af_trigger = Q20_TRIGGER_START;
    q20_af_frame(&af, &ctl, &st, 10.0f);
    CHECK(af.state == Q20_AF_STATE_PASSIVE_SCAN, "continuous trigger: %d", af.state);
    ctl.af_trigger = Q20_TRIGGER_CANCEL;
    q20_af_frame(&af, &ctl, &st, 10.0f);
    CHECK(af.state == Q20_AF_STATE_PASSIVE_FOCUSED && af.pos == 284, "cancel: %d %d", af.state, af.pos);
    /* Fixed focus: always inactive. */
    q20_af_init(&af, 1, 0, 0, 0);
    q20_af_frame(&af, &ctl, &st, 0.0f);
    CHECK(af.state == Q20_AF_STATE_INACTIVE && q20_af_lens_state(&af) == Q20_LENS_STATIONARY, "fixed");
}

/* ------------------------------------------------------------------ nodes and sizes */

static void case_nodes_and_sizes(void)
{
    struct fake_cam *rear, *front;
    struct q20_node_info n;
    struct q20_stream_cfg s;
    int p, st;

    fake_reset(1, 1, &rear, &front);
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_REAR, &n) == 0, "rear found");
    CHECK(!strcmp(n.path, "/dev/video0") && n.n_modes == 3 && n.order == Q20_BAYER_GBRG &&
              n.packing == Q20_RAW10_QCOM, "rear: %s %d modes order %d packing %d", n.path, n.n_modes, n.order,
          n.packing);
    CHECK(n.exposure.present && n.gain.present && n.focus.present && n.focus.max == 744 && n.focus.def == 284,
          "rear controls");
    CHECK(n.modes[0].frame_ns > 16000000 && n.modes[0].frame_ns < 17000000, "rear preview interval %lld",
          (long long)n.modes[0].frame_ns);
    CHECK(q20_engine_pick_modes(&n, &p, &st) == 0 && p == 0 && st == 2, "rear modes %d %d", p, st);
    CHECK(q20_streams_build(&n, p, st, &s) == 0, "rear sizes");
    CHECK(s.active_w == 3280 && s.active_h == 1852, "active %dx%d", s.active_w, s.active_h);
    CHECK(q20_streams_has_jpeg(&s, 3280, 1852) && q20_streams_has_jpeg(&s, 2464, 1848) &&
              q20_streams_has_jpeg(&s, 640, 480), "rear JPEG sizes");
    CHECK(q20_streams_has_proc(&s, 1280, 720) && q20_streams_has_proc(&s, 640, 480) &&
              q20_streams_has_proc(&s, 320, 240) && q20_streams_has_proc(&s, 720, 480) &&
              !q20_streams_has_proc(&s, 1920, 1080), "rear processed sizes");
    CHECK(s.proc_min_ns <= 33370000, "an output at 30 fps (the old camera API needs one): %lld",
          (long long)s.proc_min_ns);
    CHECK(s.jpeg_max_bytes > 3280 * 1852 / 2, "JPEG buffer %d", s.jpeg_max_bytes);

    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_FRONT, &n) == 0, "front found");
    CHECK(!n.focus.present && n.gain.min == 368, "front controls");
    CHECK(n.order == Q20_BAYER_GRBG && n.packing == Q20_RAW10_QCOM, "front: 'Qg10' is QCOM-packed GRBG");
    CHECK(q20_engine_pick_modes(&n, &p, &st) == 0 && p == 0 && st == 0, "front modes");
    CHECK(q20_streams_build(&n, p, st, &s) == 0 && q20_streams_has_jpeg(&s, 1612, 1208) &&
              q20_streams_has_jpeg(&s, 1600, 1200) && q20_streams_has_jpeg(&s, 1600, 900), "front JPEG sizes");

    fake_reset(0, 1, &rear, &front);
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_REAR, &n) == -ENOENT, "no rear node: -ENOENT");
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_FRONT, &n) == 0 && !strcmp(n.path, "/dev/video1"), "front alone");
}

/* ------------------------------------------------------------------ engine */

struct treq {
    struct q20_req r;
    uint8_t *mem[Q20_MAX_OUTPUTS];
    int kind[Q20_MAX_OUTPUTS];   /* Q20_IMG_* for images */
};

struct trec {
    pthread_mutex_t lock;
    int done, shutters, order_bad, shutter_after_done, flash_on, flash_off, flash_lit, device_errors;
    uint32_t last_frame;
    int64_t last_ts;
    int min_gap_ms;
    struct q20_res res[256];
    int status[256][Q20_MAX_OUTPUTS];
    int jpeg_size[256];
    int nonzero[256];
    uint8_t bars[8][3];          /* centres of the 8 colour bars of the last 640x360 RGBA output */
    uint32_t frame[256];
    int shutter_seen[256];
};

static struct trec g_rec;

static int t_lock(void *ctx, struct q20_req *r, int i, struct q20_image *img, uint8_t **blob, size_t *cap)
{
    struct treq *q = (struct treq *)r;
    struct q20_out *o = &r->out[i];

    (void)ctx;
    if (o->kind == Q20_OUT_JPEG) {
        q->mem[i] = calloc(1, 1 << 20);
        *blob = q->mem[i];
        *cap = (1 << 20) - 8;
        return 0;
    }
    if (q->kind[i] == Q20_IMG_YUV420) {
        size_t ysz = (size_t)o->width * o->height;
        q->mem[i] = calloc(1, ysz * 3 / 2 + 16);
        img->kind = Q20_IMG_YUV420;
        img->y = q->mem[i];
        img->cr = q->mem[i] + ysz;
        img->cb = q->mem[i] + ysz + 1;
        img->ystride = o->width;
        img->cstride = o->width;
        img->cstep = 2;
        return 0;
    }
    q->mem[i] = calloc(1, (size_t)o->width * o->height * 4);
    img->kind = Q20_IMG_RGBA;
    img->data = q->mem[i];
    img->stride = o->width * 4;
    return 0;
}

static void t_unlock(void *ctx, struct q20_req *r, int i)
{
    (void)ctx;
    (void)r;
    (void)i;
}

static void t_shutter(void *ctx, struct q20_req *r, int64_t ts)
{
    (void)ctx;
    pthread_mutex_lock(&g_rec.lock);
    g_rec.shutters++;
    if (r->frame_number < 256)
        g_rec.shutter_seen[r->frame_number] = 1;
    if (g_rec.last_ts && ts <= g_rec.last_ts)
        g_rec.order_bad++;
    if (g_rec.last_ts) {
        int gap = (int)((ts - g_rec.last_ts) / 1000000);
        if (gap < g_rec.min_gap_ms || g_rec.min_gap_ms == 0)
            g_rec.min_gap_ms = gap;
    }
    g_rec.last_ts = ts;
    pthread_mutex_unlock(&g_rec.lock);
}

static void t_done(void *ctx, struct q20_req *r, const struct q20_res *res)
{
    struct treq *q = (struct treq *)r;
    uint32_t f = r->frame_number;
    int i;

    (void)ctx;
    pthread_mutex_lock(&g_rec.lock);
    if (g_rec.done > 0 && f <= g_rec.last_frame)
        g_rec.order_bad++;
    g_rec.last_frame = f;
    if (f < 256) {
        g_rec.res[f] = *res;
        g_rec.frame[f] = f;
        if (res->error == Q20_RES_OK && !g_rec.shutter_seen[f])
            g_rec.shutter_after_done++;
        for (i = 0; i < r->n_out; i++) {
            g_rec.status[f][i] = r->out[i].status;
            if (r->out[i].kind == Q20_OUT_JPEG)
                g_rec.jpeg_size[f] = r->out[i].jpeg_size;
            else if (q->mem[i] != NULL) {
                size_t k, n = (size_t)r->out[i].width * r->out[i].height;
                if (q->kind[i] == Q20_IMG_RGBA && r->out[i].width == 640 && r->out[i].height == 360) {
                    int b;
                    for (b = 0; b < 8; b++)
                        memcpy(g_rec.bars[b], q->mem[i] + ((size_t)180 * 640 + (size_t)(b * 80 + 40)) * 4, 3);
                }
                for (k = 0; k < n; k += 97)
                    if (q->mem[i][k]) {
                        g_rec.nonzero[f] = 1;
                        break;
                    }
            }
        }
    }
    g_rec.done++;
    pthread_mutex_unlock(&g_rec.lock);
    for (i = 0; i < Q20_MAX_OUTPUTS; i++)
        free(q->mem[i]);
    free(q);
}

static int t_flash(void *ctx, int on)
{
    (void)ctx;
    pthread_mutex_lock(&g_rec.lock);
    if (on)
        g_rec.flash_on++;
    else
        g_rec.flash_off++;
    g_rec.flash_lit = on;
    pthread_mutex_unlock(&g_rec.lock);
    return 0;
}

static void t_device_error(void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&g_rec.lock);
    g_rec.device_errors++;
    pthread_mutex_unlock(&g_rec.lock);
}

static struct q20_engine *open_engine(const char *card, int flash)
{
    struct q20_camera_cfg cfg;
    struct q20_engine_ops ops;
    struct q20_engine *eng = NULL;
    int rc;

    memset(&g_rec, 0, sizeof(g_rec));
    pthread_mutex_init(&g_rec.lock, NULL);
    memset(&cfg, 0, sizeof(cfg));
    cfg.sys = &fake_sys;
    if (q20_v4l2_find(&fake_sys, card, &cfg.node) < 0)
        return NULL;
    q20_engine_pick_modes(&cfg.node, &cfg.preview_mode, &cfg.still_mode);
    cfg.active_w = cfg.node.modes[cfg.still_mode].width;
    cfg.active_h = cfg.node.modes[cfg.still_mode].height;
    cfg.black = strcmp(card, Q20_CARD_REAR) ? 42 : 64;
    cfg.white = 1023;
    cfg.has_flash = flash;
    cfg.fixed_focus = !cfg.node.focus.present;
    cfg.min_focus_diopters = cfg.fixed_focus ? 0.0f : 10.0f;
    cfg.hyperfocal = cfg.node.focus.def;
    cfg.fnumber = 2.2f;
    cfg.focal_mm = 3.5f;
    cfg.make = "BlackBerry";
    cfg.model = "test";
    cfg.latency = 2;
    cfg.dgain_max = 2.0f;
    cfg.saturation = 1.25f;
    memset(&ops, 0, sizeof(ops));
    ops.lock = t_lock;
    ops.unlock = t_unlock;
    ops.shutter = t_shutter;
    ops.done = t_done;
    ops.flash = flash ? t_flash : NULL;
    ops.device_error = t_device_error;
    rc = q20_engine_new(&cfg, &ops, &eng);
    CHECK(rc == 0, "engine for %s: %d", card, rc);
    return eng;
}

static struct treq *new_req(uint32_t frame, int preview_w, int preview_h, int yuv_w, int yuv_h, int jpeg_w, int jpeg_h)
{
    struct treq *q = calloc(1, sizeof(*q));
    int n = 0;

    q->r.frame_number = frame;
    base_ctl(&q->r.ctl);
    q->r.ctl.antibanding = Q20_ANTIBANDING_AUTO;
    q->r.jpeg.quality = 90;
    q->r.jpeg.thumb_w = 160;
    q->r.jpeg.thumb_h = 120;
    if (preview_w) {
        q->r.out[n].kind = Q20_OUT_IMAGE;
        q->r.out[n].width = preview_w;
        q->r.out[n].height = preview_h;
        q->kind[n++] = Q20_IMG_RGBA;
    }
    if (yuv_w) {
        q->r.out[n].kind = Q20_OUT_IMAGE;
        q->r.out[n].width = yuv_w;
        q->r.out[n].height = yuv_h;
        q->kind[n++] = Q20_IMG_YUV420;
    }
    if (jpeg_w) {
        q->r.out[n].kind = Q20_OUT_JPEG;
        q->r.out[n].width = jpeg_w;
        q->r.out[n].height = jpeg_h;
        n++;
    }
    q->r.n_out = n;
    return q;
}

static void wait_done(int n, int seconds)
{
    int i;

    for (i = 0; i < seconds * 100; i++) {
        int d;
        pthread_mutex_lock(&g_rec.lock);
        d = g_rec.done;
        pthread_mutex_unlock(&g_rec.lock);
        if (d >= n)
            return;
        usleep(10000);
    }
}

static void case_engine_preview(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;

    fake_reset(1, 1, &rear, NULL);
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 45; f++)
        CHECK(q20_engine_submit(eng, &new_req(f, 960, 720, 320, 240, 0, 0)->r) == 0, "submit %u", f);
    wait_done(45, 10);
    CHECK(g_rec.done == 45 && g_rec.shutters == 45, "done %d shutters %d", g_rec.done, g_rec.shutters);
    CHECK(g_rec.order_bad == 0 && g_rec.shutter_after_done == 0, "order: %d, shutter late: %d", g_rec.order_bad,
          g_rec.shutter_after_done);
    CHECK(g_rec.min_gap_ms >= 25, "the rear sensor runs at 60 fps; clients get at most 30: gap %d ms",
          g_rec.min_gap_ms);
    for (f = 0; f < 45; f++)
        CHECK(g_rec.res[f].error == 0 && g_rec.status[f][0] == 0 && g_rec.status[f][1] == 0 && g_rec.nonzero[f],
              "frame %u: error %d status %d %d", f, g_rec.res[f].error, g_rec.status[f][0], g_rec.status[f][1]);
    CHECK(g_rec.res[44].mode == 0, "preview from the binned mode");
    CHECK(g_rec.res[44].ae_state == Q20_AE_STATE_CONVERGED, "AE state after 45 frames: %d", g_rec.res[44].ae_state);
    CHECK(g_rec.res[44].awb_state == Q20_AWB_STATE_CONVERGED, "AWB state: %d", g_rec.res[44].awb_state);
    CHECK(g_rec.res[44].af_state == Q20_AF_STATE_PASSIVE_FOCUSED, "AF state: %d", g_rec.res[44].af_state);
    CHECK(g_rec.res[44].flash_state == Q20_FLASH_STATE_UNAVAILABLE, "no flash unit: %d", g_rec.res[44].flash_state);
    CHECK(g_rec.res[44].exposure_ns > 0 && g_rec.res[44].iso >= 100, "exposure %lld iso %d",
          (long long)g_rec.res[44].exposure_ns, g_rec.res[44].iso);
    CHECK(rear->focus == 284, "lens at the driver's default (hyperfocal) for preview: %d", rear->focus);
    q20_engine_free(eng);
    CHECK(!rear->streaming, "stream stopped at close");
}

static void case_engine_still(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;
    int ons;

    fake_reset(1, 0, &rear, NULL);
    eng = open_engine(Q20_CARD_REAR, 1);
    if (eng == NULL)
        return;
    for (f = 0; f < 10; f++)
        q20_engine_submit(eng, &new_req(f, 960, 720, 0, 0, 0, 0)->r);
    wait_done(10, 5);
    ons = rear->streamons;
    q20_engine_submit(eng, &new_req(10, 960, 720, 0, 0, 3280, 1852)->r);
    q20_engine_submit(eng, &new_req(11, 960, 720, 0, 0, 2464, 1848)->r);
    for (f = 12; f < 16; f++)
        q20_engine_submit(eng, &new_req(f, 960, 720, 0, 0, 0, 0)->r);
    wait_done(16, 10);
    CHECK(g_rec.done == 16, "done %d", g_rec.done);
    CHECK(g_rec.res[10].error == 0 && g_rec.res[10].mode == 2 && g_rec.jpeg_size[10] > 0 && g_rec.status[10][1] == 0,
          "still: error %d mode %d size %d status %d", g_rec.res[10].error, g_rec.res[10].mode, g_rec.jpeg_size[10],
          g_rec.status[10][1]);
    CHECK(g_rec.res[11].mode == 2 && g_rec.jpeg_size[11] > 0, "4:3 still from the still mode");
    CHECK(g_rec.status[10][0] == 0 && g_rec.nonzero[10], "preview of the still request filled too");
    CHECK(g_rec.res[15].mode == 0, "back to the preview mode: %d", g_rec.res[15].mode);
    CHECK(rear->streamons == ons + 2, "one switch there and one back: %d", rear->streamons - ons);
    CHECK(g_rec.res[10].flash_state == Q20_FLASH_STATE_READY && g_rec.flash_on == 0, "no flash asked: %d",
          g_rec.res[10].flash_state);
    q20_engine_free(eng);
}

static void case_engine_still_without_memory(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;

    fake_reset(1, 0, &rear, NULL);
    rear->memory = 8L << 20; /* the preview buffers fit, the still ones do not */
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 3; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    q20_engine_submit(eng, &new_req(3, 640, 480, 0, 0, 3280, 1852)->r);
    wait_done(4, 10);
    CHECK(g_rec.res[3].error == 0 && g_rec.res[3].mode == 0 && g_rec.jpeg_size[3] > 0,
          "still from the preview mode when the still mode has no memory: error %d mode %d size %d",
          g_rec.res[3].error, g_rec.res[3].mode, g_rec.jpeg_size[3]);
    q20_engine_free(eng);
}

static void case_engine_flash(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    struct treq *q;
    uint32_t f;

    fake_reset(1, 0, &rear, NULL);
    eng = open_engine(Q20_CARD_REAR, 1);
    if (eng == NULL)
        return;
    for (f = 0; f < 6; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    /* Precapture with "always flash", then the still. */
    q = new_req(6, 640, 480, 0, 0, 0, 0);
    q->r.ctl.ae_mode = Q20_AE_ON_ALWAYS_FLASH;
    q->r.ctl.ae_trigger = Q20_TRIGGER_START;
    q20_engine_submit(eng, &q->r);
    for (f = 7; f < 20; f++) {
        q = new_req(f, 640, 480, 0, 0, 0, 0);
        q->r.ctl.ae_mode = Q20_AE_ON_ALWAYS_FLASH;
        q20_engine_submit(eng, &q->r);
    }
    q = new_req(20, 640, 480, 0, 0, 1920, 1080);
    q->r.ctl.ae_mode = Q20_AE_ON_ALWAYS_FLASH;
    q->r.ctl.intent = Q20_INTENT_STILL_CAPTURE;
    q20_engine_submit(eng, &q->r);
    for (f = 21; f < 24; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(24, 10);
    CHECK(g_rec.flash_on >= 1, "the flash came on");
    CHECK(g_rec.res[20].flash_state == Q20_FLASH_STATE_FIRED, "still with the flash: %d", g_rec.res[20].flash_state);
    CHECK(g_rec.res[6].ae_state == Q20_AE_STATE_PRECAPTURE, "precapture state %d", g_rec.res[6].ae_state);
    CHECK(!g_rec.flash_lit, "the flash is dark after the still");
    /* Torch mode lights it while asked, then it goes dark. */
    for (f = 24; f < 30; f++) {
        q = new_req(f, 640, 480, 0, 0, 0, 0);
        q->r.ctl.flash_mode = Q20_FLASH_TORCH;
        q20_engine_submit(eng, &q->r);
    }
    wait_done(30, 5);
    CHECK(g_rec.flash_lit && g_rec.res[29].flash_state == Q20_FLASH_STATE_FIRED, "torch mode");
    q20_engine_submit(eng, &new_req(30, 640, 480, 0, 0, 0, 0)->r);
    wait_done(31, 5);
    CHECK(!g_rec.flash_lit, "torch mode off");
    q20_engine_free(eng);
}

static void case_engine_autofocus(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    struct treq *q;
    uint32_t f, locked = 0;
    int scan = 0;

    fake_reset(1, 0, &rear, NULL);
    rear->best_focus = 520;
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 90; f++) {
        q = new_req(f, 640, 480, 0, 0, 0, 0);
        q->r.ctl.af_mode = Q20_AF_AUTO;
        if (f == 5)
            q->r.ctl.af_trigger = Q20_TRIGGER_START;
        q20_engine_submit(eng, &q->r);
    }
    wait_done(90, 15);
    for (f = 5; f < 90; f++) {
        if (g_rec.res[f].af_state == Q20_AF_STATE_ACTIVE_SCAN)
            scan = 1;
        if (g_rec.res[f].af_state == Q20_AF_STATE_FOCUSED_LOCKED && !locked)
            locked = f;
    }
    CHECK(scan && locked, "scan %d, locked at %u", scan, locked);
    CHECK(abs(rear->focus - 520) <= 60, "lens at %d, the scene is sharp at 520", rear->focus);
    q20_engine_free(eng);
}

static void case_engine_stall_recovers(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;
    int bad = 0;

    fake_reset(1, 0, &rear, NULL);
    rear->stall_after = 6;
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 15; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(15, 10);
    for (f = 0; f < 15; f++)
        bad += g_rec.res[f].error != 0;
    CHECK(g_rec.done == 15 && bad == 0, "after a stall the stream restarts and no request fails: %d failed", bad);
    CHECK(rear->streamons >= 2, "restarted: %d STREAMON", rear->streamons);
    CHECK(g_rec.device_errors == 0, "no device error");
    q20_engine_free(eng);
}

/* Frames that take longer to come out of DQBUF than a frame time (a slow driver, a starved thread): the dequeue
 * takes what is ready and returns instead of chasing every new frame (it never returned on a slow CI machine). */
static void case_engine_slow_driver(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;

    fake_reset(1, 0, &rear, NULL);
    rear->make_ms = 40; /* 2.4 frame times of the 60 fps preview mode */
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 8; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    q20_engine_submit(eng, &new_req(8, 640, 480, 0, 0, 3280, 1852)->r);
    wait_done(9, 20);
    CHECK(g_rec.done == 9, "every request done: %d", g_rec.done);
    for (f = 0; f < 9; f++)
        CHECK(g_rec.res[f].error == 0, "frame %u: error %d", f, g_rec.res[f].error);
    CHECK(g_rec.jpeg_size[8] > 0, "the still");
    q20_engine_free(eng);
}

/* The sensor's colour bars (white, yellow, cyan, green, magenta, red, blue, black) come out right in every Bayer
 * order the driver can report, QCOM-packed (the PIX0 path) and MIPI RAW10 (an RDI path): the order is taken
 * from the fourcc, the layout and stride from the format. */
static void case_colour_bars_per_order(void)
{
    static const uint32_t fourccs[] = {FAKE_FMT_QRGGB10, FAKE_FMT_QGRBG10, FAKE_FMT_QGBRG10, FAKE_FMT_QBGGR10,
                                       FAKE_FMT_SGRBG10P};
    static const char *names[] = {"QR10", "Qg10", "QG10", "QB10", "pgAA"};
    static const int want[8][3] = {{1, 1, 1}, {1, 1, 0}, {0, 1, 1}, {0, 1, 0}, {1, 0, 1}, {1, 0, 0}, {0, 0, 1}, {0, 0, 0}};
    unsigned i;

    for (i = 0; i < sizeof(fourccs) / sizeof(fourccs[0]); i++) {
        struct fake_cam *rear;
        struct q20_engine *eng;
        uint32_t f;
        int b, c;

        fake_reset(1, 0, &rear, NULL);
        rear->fourcc = fourccs[i];
        eng = open_engine(Q20_CARD_REAR, 0);
        if (eng == NULL)
            return;
        for (f = 0; f < 30; f++) {
            struct treq *q = new_req(f, 640, 360, 0, 0, 0, 0);
            q->r.test_pattern = 1;
            q20_engine_submit(eng, &q->r);
        }
        wait_done(30, 15);
        CHECK(g_rec.done == 30 && rear->pattern == 1, "%s: done %d, pattern %d", names[i], g_rec.done, rear->pattern);
        for (b = 0; b < 8; b++) {
            const uint8_t *p = g_rec.bars[b];
            int hi = 255, lo = 0;
            for (c = 0; c < 3; c++) {
                if (want[b][c] && p[c] < hi)
                    hi = p[c];
                if (!want[b][c] && p[c] > lo)
                    lo = p[c];
            }
            CHECK((b == 7 ? lo < 40 : hi > 90 && hi > lo + 60), "%s bar %d: %d %d %d", names[i], b, p[0], p[1], p[2]);
        }
        q20_engine_free(eng);
    }
}

static void case_engine_dead_camera(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;
    int bad = 0;

    fake_reset(1, 0, &rear, NULL);
    rear->streamon_eio = 1000;
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 6; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(6, 10);
    for (f = 0; f < 6; f++)
        bad += g_rec.res[f].error == Q20_RES_NO_FRAME && g_rec.status[f][0] < 0;
    CHECK(g_rec.done == 6 && bad == 6, "every request fails as a whole: %d of %d", bad, g_rec.done);
    CHECK(g_rec.shutters == 0, "no shutter without a frame");
    CHECK(g_rec.device_errors == 1, "one device error: %d", g_rec.device_errors);
    q20_engine_free(eng);
}

static void case_engine_busy_then_free(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;

    fake_reset(1, 0, &rear, NULL);
    rear->streamon_busy = 3; /* the other camera still in its idle hold */
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    q20_engine_submit(eng, &new_req(0, 640, 480, 0, 0, 0, 0)->r);
    wait_done(1, 5);
    CHECK(g_rec.done == 1 && g_rec.res[0].error == 0, "STREAMON retried after EBUSY");
    q20_engine_free(eng);
}

static void case_engine_flush(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;
    int flushed = 0;

    fake_reset(1, 0, &rear, NULL);
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 5; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 3280, 1852)->r);
    q20_engine_flush(eng);
    CHECK(g_rec.done == 5, "every request back when flush returns: %d", g_rec.done);
    CHECK(g_rec.order_bad == 0, "in frame order");
    for (f = 0; f < 5; f++)
        flushed += g_rec.res[f].error == Q20_RES_FLUSHED;
    CHECK(flushed >= 3, "queued ones flushed: %d", flushed);
    /* Still usable afterwards. */
    q20_engine_submit(eng, &new_req(5, 640, 480, 0, 0, 0, 0)->r);
    wait_done(6, 5);
    CHECK(g_rec.res[5].error == 0, "a request after the flush works");
    q20_engine_free(eng);
}

static void case_engine_front(void)
{
    struct fake_cam *front;
    struct q20_engine *eng;
    uint32_t f;

    fake_reset(0, 1, NULL, &front);
    eng = open_engine(Q20_CARD_FRONT, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 20; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    q20_engine_submit(eng, &new_req(20, 640, 480, 0, 0, 1600, 1200)->r);
    wait_done(21, 10);
    CHECK(g_rec.done == 21 && g_rec.res[19].error == 0 && g_rec.jpeg_size[20] > 0, "front preview and still");
    CHECK(front->streamons == 1, "front: one mode, no switch for the still: %d", front->streamons);
    CHECK(front->gain >= 368, "gain within the front's range: %d", front->gain);
    CHECK(g_rec.res[19].af_state == Q20_AF_STATE_INACTIVE, "fixed focus: AF inactive");
    q20_engine_free(eng);
}

static void case_engine_crop_zoom(void)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    struct treq *q;

    fake_reset(1, 0, &rear, NULL);
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    q = new_req(0, 640, 480, 0, 0, 0, 0);
    q->r.crop = (struct q20_rect){820, 463, 1640, 926}; /* 2x zoom */
    q20_engine_submit(eng, &q->r);
    q = new_req(1, 640, 480, 0, 0, 0, 0);
    q->r.crop = (struct q20_rect){0, 0, 100, 100}; /* beyond 4x: limited */
    q20_engine_submit(eng, &q->r);
    wait_done(2, 5);
    CHECK(g_rec.res[0].crop.w == 1640 && g_rec.res[0].crop.x == 820, "2x crop kept");
    CHECK(g_rec.res[1].crop.w == 820 && g_rec.res[1].crop.h == 463, "zoom limited to 4x: %dx%d", g_rec.res[1].crop.w,
          g_rec.res[1].crop.h);
    {
        struct q20_rect r = q20_engine_fit((struct q20_rect){0, 0, 3280, 1852}, 640, 480);
        CHECK(r.h == 1852 && r.w == 2469 && r.x == 405, "4:3 part of the 16:9 field: %d %d %d", r.x, r.w, r.h);
    }
    q20_engine_free(eng);
}

/* ------------------------------------------------------------------ runner */

static const struct {
    const char *name;
    void (*run)(void);
} k_cases[] = {
    {"raw_unpack", case_raw_unpack},
    {"grey_stays_grey", case_grey_stays_grey},
    {"colour_patches", case_colour_patches},
    {"statistics", case_statistics},
    {"ae_converges", case_ae_converges},
    {"anti_banding", case_anti_banding},
    {"awb_grey_world", case_awb_grey_world},
    {"af_sweep", case_af_sweep},
    {"nodes_and_sizes", case_nodes_and_sizes},
    {"engine_preview", case_engine_preview},
    {"engine_still", case_engine_still},
    {"engine_still_without_memory", case_engine_still_without_memory},
    {"engine_flash", case_engine_flash},
    {"engine_autofocus", case_engine_autofocus},
    {"engine_stall_recovers", case_engine_stall_recovers},
    {"engine_slow_driver", case_engine_slow_driver},
    {"colour_bars_per_order", case_colour_bars_per_order},
    {"engine_dead_camera", case_engine_dead_camera},
    {"engine_busy_then_free", case_engine_busy_then_free},
    {"engine_flush", case_engine_flush},
    {"engine_front", case_engine_front},
    {"engine_crop_zoom", case_engine_crop_zoom},
};

static int run_case(int i)
{
    pid_t pid;
    int status;

    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        alarm(60);
        g_case = k_cases[i].name;
        q20_test_log = getenv("Q20_TEST_VERBOSE") ? stderr : NULL;
        k_cases[i].run();
        fflush(NULL);
        _exit(g_failed);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid)
        return 1;
    if (WIFSIGNALED(status)) {
        fprintf(stderr, "FAIL %s: %s\n", k_cases[i].name,
                WTERMSIG(status) == SIGALRM ? "no end within 60 s (a deadlock?)" : strsignal(WTERMSIG(status)));
        return 1;
    }
    return WEXITSTATUS(status) != 0;
}

int main(int argc, char **argv)
{
    int failed = 0, ran = 0;
    size_t i;

    for (i = 0; i < sizeof(k_cases) / sizeof(k_cases[0]); i++) {
        int wanted = argc < 2, a;
        for (a = 1; a < argc; a++)
            wanted |= !strcmp(argv[a], k_cases[i].name);
        if (!wanted)
            continue;
        ran++;
        if (run_case((int)i)) {
            failed++;
            printf("FAIL %s\n", k_cases[i].name);
        } else {
            printf("ok   %s\n", k_cases[i].name);
        }
    }
    printf("CAMERA-HOSTTEST pass=%d fail=%d\n", ran - failed, failed);
    return failed || !ran;
}
