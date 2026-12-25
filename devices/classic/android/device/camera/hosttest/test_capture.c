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
    struct q20_exposure_limits lim = {13000, 16588000, 16651000, 16651000, 1.0f, 16.0f, 2.0f, 50};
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
    struct q20_exposure_limits lim = {13000, 33263000, 33326000, 33326000, 1.0f, 16.0f, 2.0f, 50};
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
    /* AUTO goes by the mains frequency of the place. */
    ctl.antibanding = Q20_ANTIBANDING_AUTO;
    q20_ae_init(&ae, &lim);
    ae_run(5e-6, 40, &ae, &lim, &ctl, &at, &luma, 0);
    CHECK(ae.want.exp_ns >= 10000000 && ae.want.exp_ns % 10000000 == 0, "auto at 50 Hz: exposure %lld ns",
          (long long)ae.want.exp_ns);
    lim.mains_hz = 60;
    q20_ae_init(&ae, &lim);
    ae_run(5e-6, 40, &ae, &lim, &ctl, &at, &luma, 0);
    CHECK(ae.want.exp_ns >= 8333333 && ae.want.exp_ns % 8333333 == 0, "auto at 60 Hz: exposure %lld ns",
          (long long)ae.want.exp_ns);
}

static void case_mains_frequency(void)
{
    static const struct {
        const char *zone;
        int hz;
    } k[] = {
        {"Europe/Rome", 50}, {"Europe/London", 50}, {"Asia/Jakarta", 50}, {"Asia/Tokyo", 50}, {"Africa/Lagos", 50},
        {"Australia/Sydney", 50}, {"America/New_York", 60}, {"America/Toronto", 60}, {"America/Mexico_City", 60},
        {"America/Sao_Paulo", 60}, {"America/Bogota", 60}, {"America/Caracas", 60}, {"America/Indiana/Knox", 60},
        {"America/Argentina/Buenos_Aires", 50}, {"America/Santiago", 50}, {"America/Santo_Domingo", 60},
        {"America/Santarem", 60}, {"America/La_Paz", 50}, {"America/Montevideo", 50}, {"America/Jamaica", 50},
        {"Asia/Seoul", 60}, {"Asia/Taipei", 60}, {"Asia/Manila", 60}, {"Asia/Riyadh", 60}, {"Asia/Shanghai", 50},
        {"Pacific/Honolulu", 60}, {"Pacific/Auckland", 50}, {"Pacific/Midway", 50}, {"GMT", 50}, {"", 50},
    };
    unsigned i;

    for (i = 0; i < sizeof(k) / sizeof(k[0]); i++)
        CHECK(q20_mains_hz(k[i].zone) == k[i].hz, "%s: %d Hz", k[i].zone, q20_mains_hz(k[i].zone));
    CHECK(q20_mains_hz(NULL) == 50, "no zone");
}

/* The exposure the AE settles on in a scene that needs total ms at 1x (as the engine asks: latency 2). */
static struct q20_exposure settle(double total_ms, const struct q20_exposure_limits *lim, const struct q20_ctl *ctl,
                                  int *state)
{
    struct q20_ae ae;
    double luma;
    int at;

    q20_ae_init(&ae, lim);
    ae_run(0.15 * 959 / (total_ms * 1e6), 200, &ae, lim, ctl, &at, &luma, 0);
    if (state)
        *state = ae.state;
    return ae.want;
}

/* Where the light goes: 1/30 s before gain, longer frames only in the dark and only where the request has room. */
static void case_ae_long_frames(void)
{
    /* The rear sensor's preview mode as the driver gives it, and its still mode. */
    const struct q20_exposure_limits pre = {17000, 16402000, 16651000, 250000000, 1.0f, 15.0f, 2.0f, 50};
    const struct q20_exposure_limits old = {17000, 16402000, 16651000, 16651000, 1.0f, 15.0f, 2.0f, 50};
    const struct q20_exposure_limits full = {17000, 33087000, 33322000, 250000000, 1.0f, 15.0f, 2.0f, 50};
    struct q20_exposure_limits us = pre;
    struct q20_exposure e, s;
    struct q20_ctl ctl;
    double ms;
    int state;

    base_ctl(&ctl);
    ctl.antibanding = Q20_ANTIBANDING_AUTO;
    /* Daylight and a bright room: inside the sensor's own frame, so that every second frame makes 30 per second. */
    for (ms = 0.1; ms < 27.0; ms *= 1.3) {
        e = settle(ms, &pre, &ctl, NULL);
        CHECK(e.exp_ns <= pre.exp_max_ns && e.frame_ns == pre.frame_ns, "%.1f ms: exposure %lld ns, frame %lld ns", ms,
              (long long)e.exp_ns, (long long)e.frame_ns);
    }
    /* A room in the evening: still 30 frames per second. */
    e = settle(150.0, &pre, &ctl, &state);
    CHECK(e.exp_ns == 30000000 && e.again > 3.8f && e.again < 6.5f && e.frame_ns < 33400000,
          "evening: %lld ns at %.1fx, frame %lld ns", (long long)e.exp_ns, e.again, (long long)e.frame_ns);
    CHECK(state == Q20_AE_STATE_CONVERGED, "evening: state %d", state);
    /* Darker: longer frames, never longer than the range allows, always whole periods, converged at the end. */
    e = settle(600.0, &pre, &ctl, NULL);
    CHECK(e.exp_ns == 50000000, "dark: %lld ns", (long long)e.exp_ns);
    e = settle(5000.0, &pre, &ctl, &state);
    CHECK(e.exp_ns == 60000000 && e.again > 14.9f && e.dgain > 1.99f && e.frame_ns <= 66700000,
          "darkest: %lld ns at %.1fx %.1fx, frame %lld ns", (long long)e.exp_ns, e.again, e.dgain,
          (long long)e.frame_ns);
    CHECK(state == Q20_AE_STATE_CONVERGED, "darkest: state %d (nothing more can be done)", state);
    /* A still takes the time first. */
    ctl.intent = Q20_INTENT_STILL_CAPTURE;
    s = settle(250.0, &full, &ctl, NULL);
    ctl.intent = Q20_INTENT_PREVIEW;
    e = settle(250.0, &pre, &ctl, NULL);
    CHECK(s.exp_ns == 50000000 && e.exp_ns == 30000000 && s.again < e.again, "still %lld ns at %.1fx, preview %lld at %.1fx",
          (long long)s.exp_ns, s.again, (long long)e.exp_ns, e.again);
    /* A fixed 30 frames per second (video): no longer frame, however dark. */
    ctl.fps_min = 30;
    e = settle(5000.0, &pre, &ctl, &state);
    CHECK(e.exp_ns == 30000000 && e.frame_ns <= 33400000, "fixed 30: %lld ns, frame %lld ns", (long long)e.exp_ns,
          (long long)e.frame_ns);
    CHECK(state == Q20_AE_STATE_CONVERGED, "fixed 30: state %d", state);
    ctl.fps_min = 15;
    /* A driver that cannot make a frame longer: whole periods inside the mode's frame. */
    e = settle(600.0, &old, &ctl, &state);
    CHECK(e.exp_ns == 10000000 && e.frame_ns == old.frame_ns, "old driver: %lld ns", (long long)e.exp_ns);
    CHECK(state == Q20_AE_STATE_CONVERGED, "old driver in the dark: state %d", state);
    /* 60 Hz: two periods are a little more than the preview mode's frame takes. */
    us.mains_hz = 60;
    e = settle(25.0, &us, &ctl, NULL);
    CHECK(e.exp_ns == 16666666 && e.frame_ns < 17000000, "60 Hz: %lld ns, frame %lld ns", (long long)e.exp_ns,
          (long long)e.frame_ns);
    e = settle(150.0, &us, &ctl, NULL);
    CHECK(e.exp_ns == 33333332, "60 Hz, evening: %lld ns", (long long)e.exp_ns);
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

/* The focus measure against the lens code, 216 to 744 in steps of 12, x 1000 of its best: four windows of one picture
 * the phone took on a table (2026-12-25, OV8835). A chair 0.7 m away with a mesh back (fine detail: a narrow peak), a
 * lamp on the ceiling (an edge without texture: a wide one), a curtain 3 m away, the table top next to the phone. */
#define CURVE_FIRST 216
#define CURVE_STEP 12
#define CURVE_N 45
static const short k_chair[CURVE_N] = {
    188, 188, 187, 188, 189, 217, 238, 301, 476, 758, 988, 1000, 800, 533, 332, 231, 186, 161, 143, 130, 118, 108, 99,
    93, 88, 83, 78, 74, 71, 68, 64, 62, 59, 57, 54, 52, 51, 49, 47, 45, 44, 43, 41, 40, 39};
static const short k_lamp[CURVE_N] = {
    738, 739, 728, 722, 725, 796, 840, 911, 959, 979, 1000, 977, 924, 837, 769, 694, 635, 578, 537, 509, 496, 468, 449,
    436, 427, 415, 402, 391, 389, 380, 372, 379, 377, 367, 363, 368, 354, 348, 349, 354, 350, 334, 344, 328, 344};
static const short k_curtain[CURVE_N] = {
    679, 660, 681, 667, 673, 766, 829, 842, 939, 1000, 957, 995, 944, 838, 820, 691, 646, 587, 540, 507, 459, 432, 405,
    378, 351, 327, 313, 294, 281, 271, 261, 251, 246, 238, 233, 230, 224, 219, 219, 214, 209, 210, 204, 204, 204};
static const short k_table[CURVE_N] = {
    164, 164, 164, 166, 164, 165, 170, 167, 170, 170, 172, 173, 174, 175, 178, 184, 184, 187, 190, 197, 201, 212, 218,
    237, 262, 291, 340, 415, 535, 650, 731, 871, 947, 931, 987, 1000, 962, 961, 955, 903, 911, 884, 854, 863, 830};
static const short k_nothing[CURVE_N] = {
    500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500,
    500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500};

#define FOCUS_REST 325

/* A lens, a scene and frames, as the engine shows them to the AF: a frame that follows a move does not show the lens
 * at rest, and says something wrong. */
struct bench {
    struct q20_af af;
    struct q20_ctl ctl;
    const short *curve;
    double light, noise;    /* noise: share of the value, both ways */
    int lit;
    int at, moves, frames;  /* the lens; how often it was moved; frames so far */
    int moved;              /* the last frame moved it */
    unsigned rnd;
};

static void bench_open(struct bench *b, int mode, const short *curve)
{
    memset(b, 0, sizeof(*b));
    base_ctl(&b->ctl);
    b->ctl.af_mode = (uint8_t)mode;
    b->curve = curve;
    b->light = 100.0;
    q20_af_init(&b->af, 0, 220, 744, 316, FOCUS_REST);
    b->at = b->af.pos;
}

static double curve_at(const short *curve, int pos)
{
    double k = (double)(pos - CURVE_FIRST) / CURVE_STEP;
    int i = (int)k;

    i = i < 0 ? 0 : i > CURVE_N - 2 ? CURVE_N - 2 : i;
    return curve[i] + (curve[i + 1] - curve[i]) * (k - i);
}

/* One frame with a trigger. Returns the AF state. */
static int bench_frame(struct bench *b, int trigger)
{
    struct q20_af_view v;

    b->rnd = b->rnd * 1103515245u + 12345u;
    v.contrast = curve_at(b->curve, b->at) * (1.0 + b->noise * ((int)(b->rnd >> 16 & 1023) - 512) / 512.0);
    v.light = b->light;
    v.settled = !b->moved;
    v.steady = 1;
    v.lit = b->lit;
    if (b->moved)
        v.contrast = 5000.0;
    b->ctl.af_trigger = (uint8_t)trigger;
    q20_af_frame(&b->af, &b->ctl, &v, 16.0f);
    b->moved = b->af.pos != b->at;
    b->moves += b->moved;
    b->at = b->af.pos;
    b->frames++;
    return b->af.state;
}

/* Frames until the AF is in one of the two states; how many, or -1 after max. */
static int bench_until(struct bench *b, int one, int other, int max)
{
    int f;

    for (f = 1; f <= max; f++) {
        int st = bench_frame(b, Q20_TRIGGER_IDLE);
        if (st == one || st == other)
            return f;
    }
    return -1;
}

/* A touch: the search from anywhere finds the sharpest place of the window, or says that there is none. */
static void case_af_search(void)
{
    static const struct {
        const char *name;
        const short *curve;
        int lo, hi;
    } k_scenes[] = {
        {"chair", k_chair, 336, 350}, {"lamp", k_lamp, 324, 346}, {"curtain", k_curtain, 318, 356},
        {"table", k_table, 612, 668},
    };
    struct bench b;
    unsigned i;
    int from, f, most = 0, st;

    for (i = 0; i < sizeof(k_scenes) / sizeof(k_scenes[0]); i++)
        for (from = 220; from <= 744; from += 31) {
            bench_open(&b, Q20_AF_AUTO, k_scenes[i].curve);
            b.noise = 0.01;
            b.rnd = (unsigned)from;
            b.af.pos = b.at = from;
            CHECK(bench_frame(&b, Q20_TRIGGER_IDLE) == Q20_AF_STATE_INACTIVE && b.at == from, "no trigger, no search");
            st = bench_frame(&b, Q20_TRIGGER_START);
            CHECK(st == Q20_AF_STATE_ACTIVE_SCAN, "ACTIVE_SCAN before the lock (CameraX's tap-to-focus waits for it): %d", st);
            f = bench_until(&b, Q20_AF_STATE_FOCUSED_LOCKED, Q20_AF_STATE_NOT_FOCUSED_LOCKED, 100);
            CHECK(b.af.state == Q20_AF_STATE_FOCUSED_LOCKED && b.at >= k_scenes[i].lo && b.at <= k_scenes[i].hi,
                  "%s from %d: state %d, lens at %d after %d frames", k_scenes[i].name, from, b.af.state, b.at, f);
            most = f > most ? f : most;
            CHECK(bench_frame(&b, Q20_TRIGGER_IDLE) == Q20_AF_STATE_FOCUSED_LOCKED, "stays locked");
        }
    CHECK(most <= 56, "the longest search took %d frames", most);
    /* Nothing to focus on: not focused, and the lens goes where most things are sharp. */
    bench_open(&b, Q20_AF_AUTO, k_nothing);
    b.noise = 0.03;
    bench_frame(&b, Q20_TRIGGER_START);
    f = bench_until(&b, Q20_AF_STATE_FOCUSED_LOCKED, Q20_AF_STATE_NOT_FOCUSED_LOCKED, 100);
    CHECK(f > 0 && b.af.state == Q20_AF_STATE_NOT_FOCUSED_LOCKED && b.at == FOCUS_REST, "nothing: state %d, lens at %d",
          b.af.state, b.at);
    /* A cancel in the middle. */
    bench_frame(&b, Q20_TRIGGER_START);
    bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(q20_af_lens_state(&b.af) == Q20_LENS_MOVING, "the lens moves during a search");
    CHECK(bench_frame(&b, Q20_TRIGGER_CANCEL) == Q20_AF_STATE_INACTIVE, "cancel");
    f = b.moves;
    CHECK(bench_until(&b, Q20_AF_STATE_ACTIVE_SCAN, Q20_AF_STATE_FOCUSED_LOCKED, 20) == -1 && b.moves == f, "and it stays so");
    /* Every frame says that the lens is still on its way (a driver that lies): the search ends all the same. */
    bench_frame(&b, Q20_TRIGGER_START);
    for (f = 0; f < 200 && b.af.search; f++) {
        struct q20_af_view v = {1.0, 1.0, 0, 1, 0};
        b.ctl.af_trigger = Q20_TRIGGER_IDLE;
        q20_af_frame(&b.af, &b.ctl, &v, 16.0f);
    }
    CHECK(b.af.state == Q20_AF_STATE_NOT_FOCUSED_LOCKED && f < 200, "a lens that never settles: state %d", b.af.state);
}

/* The continuous modes: the focus follows the scene by itself. */
static void case_af_continuous(void)
{
    static const int k_modes[2] = {Q20_AF_CONTINUOUS_PICTURE, Q20_AF_CONTINUOUS_VIDEO};
    struct bench b;
    int f, i, m, moves, scans;

    for (m = 0; m < 2; m++) {
        bench_open(&b, k_modes[m], k_chair);
        b.noise = 0.03;
        CHECK(bench_frame(&b, Q20_TRIGGER_IDLE) == Q20_AF_STATE_INACTIVE && b.at == FOCUS_REST, "mode %d: starts at rest", m);
        f = bench_until(&b, Q20_AF_STATE_PASSIVE_SCAN, -1, 20);
        CHECK(f > 0, "mode %d: looks at the scene by itself (%d)", m, f);
        f = bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, Q20_AF_STATE_PASSIVE_UNFOCUSED, 40);
        CHECK(f > 0 && b.af.state == Q20_AF_STATE_PASSIVE_FOCUSED && abs(b.at - 343) <= 8, "mode %d: state %d at %d after %d",
              m, b.af.state, b.at, f);
        /* Nothing changes: the lens is left alone, through the noise of the pictures and small changes of the light. */
        moves = b.moves;
        for (f = 0; f < 900; f++) {
            b.light = 100.0 * (1.0 + 0.1 * ((f / 40) & 1));
            bench_frame(&b, Q20_TRIGGER_IDLE);
        }
        CHECK(b.moves == moves && b.af.state == Q20_AF_STATE_PASSIVE_FOCUSED, "mode %d: %d moves in a still scene", m,
              b.moves - moves);
        /* Somebody passes by. */
        b.curve = k_table;
        b.light = 60.0;
        for (f = 0; f < 5; f++)
            bench_frame(&b, Q20_TRIGGER_IDLE);
        b.curve = k_chair;
        b.light = 100.0;
        CHECK(b.moves == moves || m == 0, "mode %d: %d moves", m, b.moves - moves);
        bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, -1, 60);
        for (f = 0; f < 60; f++)
            bench_frame(&b, Q20_TRIGGER_IDLE);
        CHECK(abs(b.at - 343) <= 8, "mode %d: back at the chair: %d", m, b.at);
        /* Another scene: close things, then far ones again. */
        for (i = 0; i < 2; i++) {
            b.curve = i ? k_curtain : k_table;
            b.light = i ? 100.0 : 40.0;
            f = bench_until(&b, Q20_AF_STATE_PASSIVE_SCAN, -1, 40);
            CHECK(f > 0, "mode %d, scene %d: noticed after %d", m, i, f);
            f = bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, Q20_AF_STATE_PASSIVE_UNFOCUSED, 80);
            CHECK(f > 0 && b.af.state == Q20_AF_STATE_PASSIVE_FOCUSED &&
                      (i ? b.at >= 312 && b.at <= 360 : b.at >= 606 && b.at <= 672),
                  "mode %d, scene %d: state %d at %d after %d", m, i, b.af.state, b.at, f);
        }
        /* A scene that never comes to rest is not chased, only looked at now and then. */
        scans = 0;
        for (f = 0; f < 300; f++) {
            int was = b.af.state;
            b.curve = f & 1 ? k_table : k_chair;
            b.light = f & 1 ? 40.0 : 100.0;
            bench_frame(&b, Q20_TRIGGER_IDLE);
            scans += b.af.state == Q20_AF_STATE_PASSIVE_SCAN && was != b.af.state;
        }
        CHECK(scans <= 6, "mode %d: %d searches in 300 restless frames", m, scans);
        /* Nothing to focus on. */
        b.curve = k_nothing;
        b.light = 10.0;
        for (f = 0; f < 200; f++)
            bench_frame(&b, Q20_TRIGGER_IDLE);
        CHECK(b.af.state == Q20_AF_STATE_PASSIVE_UNFOCUSED && b.at == FOCUS_REST, "mode %d: nothing: state %d at %d", m,
              b.af.state, b.at);
        moves = b.moves;
        for (f = 0; f < 300; f++)
            bench_frame(&b, Q20_TRIGGER_IDLE);
        CHECK(b.moves == moves, "mode %d: %d moves with nothing to focus on", m, b.moves - moves);
        /* The LED goes on where there was nothing to see: worth a look; in a scene in focus it is not. */
        b.lit = 1;
        b.curve = k_chair;
        f = bench_until(&b, Q20_AF_STATE_PASSIVE_SCAN, -1, 40);
        CHECK(f > 0, "mode %d: a look with the LED on", m);
        bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, -1, 60);
        for (f = 0; f < 20; f++)
            bench_frame(&b, Q20_TRIGGER_IDLE);
        moves = b.moves;
        b.lit = 0;
        b.light = 3.0;
        for (f = 0; f < 60; f++)
            bench_frame(&b, Q20_TRIGGER_IDLE);
        CHECK(b.moves == moves && b.af.state == Q20_AF_STATE_PASSIVE_FOCUSED, "mode %d: the LED goes off: %d moves", m,
              b.moves - moves);
    }
    /* The picture stays much softer than what the search had seen (the hand moved): once more, but not for ever. */
    bench_open(&b, Q20_AF_CONTINUOUS_PICTURE, k_chair);
    bench_until(&b, Q20_AF_STATE_PASSIVE_SCAN, -1, 20);
    scans = 1;
    for (f = 0; f < 400; f++) {
        static short soft[CURVE_N];
        int was = b.af.state;
        for (i = 0; i < CURVE_N; i++)
            soft[i] = (short)(k_chair[i] / 4);
        b.curve = b.af.search ? k_chair : soft;
        bench_frame(&b, Q20_TRIGGER_IDLE);
        scans += b.af.state == Q20_AF_STATE_PASSIVE_SCAN && was != b.af.state;
    }
    CHECK(scans == 3, "%d searches for a picture that stays soft", scans);
}

/* Triggers in the continuous modes (Android's table of the AF states). */
static void case_af_triggers(void)
{
    struct bench b;
    int f, moves, st;

    /* In focus: locks at once, without moving; a cancel gives the lens back and nothing is searched again. */
    bench_open(&b, Q20_AF_CONTINUOUS_PICTURE, k_chair);
    bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, -1, 60);
    for (f = 0; f < 10; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    moves = b.moves;
    CHECK(bench_frame(&b, Q20_TRIGGER_START) == Q20_AF_STATE_FOCUSED_LOCKED, "in focus: %d", b.af.state);
    b.curve = k_table;
    for (f = 0; f < 60; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(b.af.state == Q20_AF_STATE_FOCUSED_LOCKED && b.moves == moves, "locked, whatever the scene does");
    b.curve = k_chair;
    CHECK(bench_frame(&b, Q20_TRIGGER_CANCEL) == Q20_AF_STATE_INACTIVE, "cancel: %d", b.af.state);
    CHECK(bench_frame(&b, Q20_TRIGGER_IDLE) == Q20_AF_STATE_PASSIVE_FOCUSED, "the scene is still in focus: %d", b.af.state);
    for (f = 0; f < 60; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(b.moves == moves, "%d moves after the cancel", b.moves - moves);
    /* During a search: the lock waits for its end. */
    b.curve = k_table;
    b.light = 30.0;
    bench_until(&b, Q20_AF_STATE_PASSIVE_SCAN, -1, 40);
    CHECK(bench_frame(&b, Q20_TRIGGER_START) == Q20_AF_STATE_PASSIVE_SCAN, "in a search: %d", b.af.state);
    f = bench_until(&b, Q20_AF_STATE_FOCUSED_LOCKED, Q20_AF_STATE_NOT_FOCUSED_LOCKED, 80);
    CHECK(f > 0 && b.af.state == Q20_AF_STATE_FOCUSED_LOCKED && b.at > 600, "then locked: %d at %d", b.af.state, b.at);
    bench_frame(&b, Q20_TRIGGER_CANCEL);
    /* Another scene, and the search has not begun: it begins with the trigger. */
    b.curve = k_chair;
    b.light = 100.0;
    for (f = 0; f < 60 && !b.af.stale; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(!b.af.search && b.af.stale, "the scene is lost");
    st = bench_frame(&b, Q20_TRIGGER_START);
    CHECK(st == Q20_AF_STATE_PASSIVE_SCAN && b.af.search, "a trigger does not wait for calm: %d", st);
    bench_until(&b, Q20_AF_STATE_FOCUSED_LOCKED, Q20_AF_STATE_NOT_FOCUSED_LOCKED, 80);
    CHECK(b.af.state == Q20_AF_STATE_FOCUSED_LOCKED && abs(b.at - 343) <= 8, "and locks: %d at %d", b.af.state, b.at);
    /* Before any scene is known. */
    bench_open(&b, Q20_AF_CONTINUOUS_PICTURE, k_chair);
    CHECK(bench_frame(&b, Q20_TRIGGER_START) == Q20_AF_STATE_PASSIVE_SCAN, "a trigger on the first frame: %d", b.af.state);
    bench_until(&b, Q20_AF_STATE_FOCUSED_LOCKED, Q20_AF_STATE_NOT_FOCUSED_LOCKED, 80);
    CHECK(b.af.state == Q20_AF_STATE_FOCUSED_LOCKED, "locks: %d", b.af.state);
    /* Nothing in focus: locks as such, at once. */
    bench_open(&b, Q20_AF_CONTINUOUS_PICTURE, k_nothing);
    bench_until(&b, Q20_AF_STATE_PASSIVE_UNFOCUSED, -1, 100);
    CHECK(bench_frame(&b, Q20_TRIGGER_START) == Q20_AF_STATE_NOT_FOCUSED_LOCKED, "nothing in focus: %d", b.af.state);
    /* A film: a trigger during a search locks where the best place was so far. */
    bench_open(&b, Q20_AF_CONTINUOUS_VIDEO, k_table);
    bench_until(&b, Q20_AF_STATE_PASSIVE_SCAN, -1, 40);
    for (f = 0; f < 12; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(bench_frame(&b, Q20_TRIGGER_START) == Q20_AF_STATE_NOT_FOCUSED_LOCKED, "a film: %d", b.af.state);
    moves = b.moves;
    for (f = 0; f < 60; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(b.moves == moves && b.af.state == Q20_AF_STATE_NOT_FOCUSED_LOCKED, "stays: %d moves", b.moves - moves);
    bench_frame(&b, Q20_TRIGGER_CANCEL);
    f = bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, -1, 100);
    CHECK(f > 0 && b.at > 600, "and goes on after the cancel: %d at %d", b.af.state, b.at);
    /* A picture that is about to be taken: hurries a search that is due, leaves everything else alone. */
    bench_open(&b, Q20_AF_CONTINUOUS_PICTURE, k_chair);
    bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(q20_af_hurry(&b.af) && b.af.state == Q20_AF_STATE_PASSIVE_SCAN, "a search that is due starts");
    bench_until(&b, Q20_AF_STATE_PASSIVE_FOCUSED, -1, 60);
    for (f = 0; f < 10; f++)
        bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(!q20_af_hurry(&b.af), "in focus: no search");
    bench_open(&b, Q20_AF_AUTO, k_chair);
    bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(!q20_af_hurry(&b.af), "AUTO: only a trigger searches");
}

/* The distances of AF OFF and of the results; a lens without focus. */
static void case_af_distances(void)
{
    struct bench b;
    struct q20_af af;
    struct q20_af_view v = {100.0, 1.0, 1, 1, 0};

    bench_open(&b, Q20_AF_OFF, k_chair);
    b.ctl.focus_diopters = 0.0f;
    CHECK(bench_frame(&b, Q20_TRIGGER_IDLE) == Q20_AF_STATE_INACTIVE && b.at == 316, "infinity: %d", b.at);
    CHECK(q20_af_diopters(&b.af, 16.0f) == 0.0f, "reported: %.2f", q20_af_diopters(&b.af, 16.0f));
    CHECK(q20_af_lens_state(&b.af) == Q20_LENS_STATIONARY, "the lens rests");
    bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(q20_af_lens_state(&b.af) == Q20_LENS_MOVING, "and moves with the frame after");
    b.ctl.focus_diopters = 16.0f;
    bench_frame(&b, Q20_TRIGGER_START);
    CHECK(b.at == 744 && fabsf(q20_af_diopters(&b.af, 16.0f) - 16.0f) < 0.01f, "the nearest: %d", b.at);
    b.ctl.focus_diopters = 8.0f;
    bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(b.at == 530 && fabsf(q20_af_diopters(&b.af, 16.0f) - 8.0f) < 0.05f, "half way: %d", b.at);
    b.ctl.mode = Q20_MODE_OFF;
    b.ctl.af_mode = Q20_AF_CONTINUOUS_PICTURE;
    b.ctl.focus_diopters = 100.0f;
    bench_frame(&b, Q20_TRIGGER_IDLE);
    CHECK(b.at == 744, "control mode OFF, more than there is: %d", b.at);
    /* Codes a driver does not have. */
    q20_af_init(&af, 0, 220, 300, 316, FOCUS_REST);
    CHECK(af.far == 300 && af.pos == 300, "clamped: %d %d", af.far, af.pos);
    /* Fixed focus: always inactive. */
    q20_af_init(&af, 1, 0, 0, 0, 0);
    b.ctl.mode = Q20_MODE_AUTO;
    b.ctl.af_trigger = Q20_TRIGGER_START;
    q20_af_frame(&af, &b.ctl, &v, 0.0f);
    CHECK(af.state == Q20_AF_STATE_INACTIVE && q20_af_lens_state(&af) == Q20_LENS_STATIONARY && !q20_af_hurry(&af) &&
              q20_af_diopters(&af, 0.0f) == 0.0f, "fixed");
}

/* ------------------------------------------------------------------ nodes and sizes */

static void case_nodes_and_sizes(void)
{
    struct fake_cam *rear, *front;
    struct q20_node_info n;
    struct q20_stream_cfg s;
    struct q20_field q, w;
    struct q20_camera_cfg cfg;
    int k;

    fake_reset(1, 1, &rear, &front);
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_REAR, &n) == 0, "rear found");
    CHECK(!strcmp(n.path, "/dev/video0") && n.n_modes == 4 && n.order == Q20_BAYER_GRBG &&
              n.packing == Q20_RAW10_QCOM, "rear: %s %d modes order %d packing %d", n.path, n.n_modes, n.order,
          n.packing);
    CHECK(n.exposure.present && n.gain.present && n.focus.present && n.focus.max == 744 && n.focus.def == 284,
          "rear controls");
    CHECK(n.modes[0].frame_ns > 16000000 && n.modes[0].frame_ns < 17000000, "rear preview interval %lld",
          (long long)n.modes[0].frame_ns);
    CHECK(q20_engine_pick_modes(&n, &q, &w) == 0 && q.preview_mode == 0 && q.still_mode == 2 && q.x == 0 &&
              q.y == 306 && q.w == 3280 && q.h == 1852, "rear, quick: modes %d %d, %dx%d at %d", q.preview_mode,
          q.still_mode, q.w, q.h, q.y);
    CHECK(w.preview_mode == 3 && w.still_mode == 1 && w.x == 0 && w.y == 0 && w.w == 3280 && w.h == 2464,
          "rear, whole: modes %d %d, %dx%d", w.preview_mode, w.still_mode, w.w, w.h);
    cfg.quick = q;
    cfg.whole = w;
    CHECK(!q20_engine_needs_whole(&cfg, 1280, 720) && !q20_engine_needs_whole(&cfg, 3280, 1852) &&
              !q20_engine_needs_whole(&cfg, 640, 360) && q20_engine_needs_whole(&cfg, 960, 720) &&
              q20_engine_needs_whole(&cfg, 720, 480) && q20_engine_needs_whole(&cfg, 3280, 2464), "which field");
    CHECK(q20_streams_build(&n, &q, &w, &s) == 0, "rear sizes");
    CHECK(s.active_w == 3280 && s.active_h == 2464, "active %dx%d", s.active_w, s.active_h);
    CHECK(s.jpeg[0].w == 3280 && s.jpeg[0].h == 2464 && s.jpeg[1].w == 3280 && s.jpeg[1].h == 1852 &&
              q20_streams_has_jpeg(&s, 2048, 1536) && q20_streams_has_jpeg(&s, 640, 480), "rear JPEG sizes");
    CHECK(q20_streams_has_jpeg(&s, 2464, 2464) && q20_streams_has_jpeg(&s, 1848, 2464) &&
              q20_streams_has_proc(&s, 720, 720) && q20_streams_has_proc(&s, 540, 720), "square and upright pictures");
    for (k = 0; k < s.n_jpeg; k++)
        CHECK(s.jpeg[k].h != 2460 && s.jpeg[k].h != 1845, "%dx%d is hardly a size of its own", s.jpeg[k].w, s.jpeg[k].h);
    CHECK(q20_streams_has_proc(&s, 1280, 720) && q20_streams_has_proc(&s, 640, 480) &&
              q20_streams_has_proc(&s, 320, 240) && q20_streams_has_proc(&s, 720, 480) &&
              !q20_streams_has_proc(&s, 1920, 1080), "rear processed sizes");
    CHECK(s.proc_min_ns <= 33370000, "an output at 30 fps (the old camera API needs one): %lld",
          (long long)s.proc_min_ns);
    CHECK(s.jpeg_max_bytes > 3280 * 2464 / 2, "JPEG buffer %d", s.jpeg_max_bytes);
    /* No less than the phone took (measured on 2026-12-25), and not far above. */
    CHECK(s.jpeg_min_ns[0] >= 1410000000LL && s.jpeg_min_ns[0] <= 1500000000LL && s.jpeg_min_ns[1] >= 1180000000LL &&
              s.jpeg_min_ns[1] <= 1300000000LL, "photo times %lld %lld", (long long)s.jpeg_min_ns[0],
          (long long)s.jpeg_min_ns[1]);
    for (k = 0; k < s.n_jpeg; k++)
        CHECK(s.jpeg_stall_ns[k] == s.jpeg_min_ns[k] && (k == 0 || s.jpeg_min_ns[k] <= s.jpeg_min_ns[k - 1]),
              "photo time of %dx%d", s.jpeg[k].w, s.jpeg[k].h);

    /* A kernel before patch 0160 cannot preview the whole field: photos stay 16:9 or a part of that. */
    rear->nmodes = 3;
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_REAR, &n) == 0 && n.n_modes == 3 && q20_engine_pick_modes(&n, &q, &w) == 0,
          "rear with three modes");
    CHECK(q.preview_mode == 0 && q.still_mode == 2 && q.y == 0 && !memcmp(&q, &w, sizeof(q)), "one pair: %d %d",
          w.preview_mode, w.still_mode);
    CHECK(q20_streams_build(&n, &q, &w, &s) == 0 && s.active_w == 3280 && s.active_h == 1852 &&
              q20_streams_has_jpeg(&s, 3280, 1852) && q20_streams_has_jpeg(&s, 2464, 1848) &&
              !q20_streams_has_jpeg(&s, 3280, 2464) && s.proc_min_ns == 33333333, "its sizes");

    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_FRONT, &n) == 0, "front found");
    CHECK(!n.focus.present && n.gain.min == 368, "front controls");
    CHECK(n.order == Q20_BAYER_GRBG && n.packing == Q20_RAW10_QCOM, "front: 'Qg10' is QCOM-packed GRBG");
    CHECK(q20_engine_pick_modes(&n, &q, &w) == 0 && q.preview_mode == 0 && q.still_mode == 0 &&
              !memcmp(&q, &w, sizeof(q)), "front modes");
    CHECK(q20_streams_build(&n, &q, &w, &s) == 0 && q20_streams_has_jpeg(&s, 1612, 1208) &&
              q20_streams_has_jpeg(&s, 1600, 1200) && q20_streams_has_jpeg(&s, 1600, 900) &&
              q20_streams_has_jpeg(&s, 1208, 1208) && q20_streams_has_jpeg(&s, 904, 1208), "front JPEG sizes");
    CHECK(s.jpeg_min_ns[0] >= 360000000LL && s.jpeg_min_ns[0] <= 500000000LL, "front photo time %lld",
          (long long)s.jpeg_min_ns[0]);

    fake_reset(0, 1, &rear, &front);
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_REAR, &n) == -ENOENT, "no rear node: -ENOENT");
    CHECK(q20_v4l2_find(&fake_sys, Q20_CARD_FRONT, &n) == 0 && !strcmp(n.path, "/dev/video1"), "front alone");
}

/* ------------------------------------------------------------------ engine */

extern int q20_stub_quality;     /* jpeg_stub.c */
extern uint8_t q20_stub_pic[240][320];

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
    int locked_most;             /* outputs locked at the same time, at most */
    uint8_t bars[8][3];          /* centres of the 8 colour bars of the last 640x360 RGBA output */
    uint8_t pic[240][320];       /* the last RGBA output's green at 320x240 points */
    uint32_t frame[256];
    int shutter_seen[256];
};

static struct trec g_rec;

static int g_locked;

static int t_lock(void *ctx, struct q20_req *r, int i, struct q20_image *img, uint8_t **blob, size_t *cap)
{
    struct treq *q = (struct treq *)r;
    struct q20_out *o = &r->out[i];

    (void)ctx;
    if (++g_locked > g_rec.locked_most)
        g_rec.locked_most = g_locked;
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
    g_locked--;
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
                if (q->kind[i] == Q20_IMG_RGBA) {
                    int x, y, w = r->out[i].width, h = r->out[i].height;
                    for (y = 0; y < 240; y++)
                        for (x = 0; x < 320; x++)
                            g_rec.pic[y][x] = q->mem[i][((size_t)((2 * y + 1) * h / 480) * w + (2 * x + 1) * w / 640) * 4 + 1];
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
    q20_engine_pick_modes(&cfg.node, &cfg.quick, &cfg.whole);
    cfg.active_w = cfg.whole.w;
    cfg.active_h = cfg.whole.h;
    cfg.black = strcmp(card, Q20_CARD_REAR) ? 42 : 64;
    cfg.white = 1023;
    cfg.has_flash = flash;
    cfg.fixed_focus = !cfg.node.focus.present;
    cfg.min_focus_diopters = cfg.fixed_focus ? 0.0f : 16.0f;
    cfg.focus_min = 220;
    cfg.focus_max = cfg.node.focus.max;
    cfg.focus_far = 316;
    cfg.hyperfocal = FOCUS_REST;
    cfg.fnumber = 2.2f;
    cfg.focal_mm = 3.5f;
    cfg.make = "BlackBerry";
    cfg.model = "test";
    cfg.latency = 2;
    cfg.dgain_max = 2.0f;
    cfg.saturation = 1.25f;
    cfg.mains_hz = 50;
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
    CHECK(g_rec.res[0].af_state == Q20_AF_STATE_INACTIVE && g_rec.res[44].af_state == Q20_AF_STATE_PASSIVE_FOCUSED,
          "AF state: %d, then %d", g_rec.res[0].af_state, g_rec.res[44].af_state);
    CHECK(g_rec.res[44].flash_state == Q20_FLASH_STATE_UNAVAILABLE, "no flash unit: %d", g_rec.res[44].flash_state);
    CHECK(g_rec.res[44].exposure_ns > 0 && g_rec.res[44].iso >= 100, "exposure %lld iso %d",
          (long long)g_rec.res[44].exposure_ns, g_rec.res[44].iso);
    CHECK(abs(rear->focus - 400) <= 10, "lens at %d, the scene is sharp at 400", rear->focus);
    q20_engine_free(eng);
    CHECK(!rear->streaming, "stream stopped at close");
}

/* The dark: the frames grow with the exposure where the driver can, inside the request's frame-rate range. */
static void engine_in_the_dark(int no_stretch, int fps_min, int *exp_us, int *gap_ms, struct q20_res *last)
{
    struct fake_cam *rear;
    struct q20_engine *eng;
    uint32_t f;

    memset(last, 0, sizeof(*last));
    fake_reset(1, 0, &rear, NULL);
    rear->light = 0.002f;
    rear->no_stretch = no_stretch;
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (f = 0; f < 60; f++) {
        struct treq *q = new_req(f, 640, 360, 0, 0, 0, 0);
        q->r.ctl.fps_min = fps_min;
        q20_engine_submit(eng, &q->r);
    }
    wait_done(60, 15);
    CHECK(g_rec.done == 60 && g_rec.order_bad == 0, "done %d, order %d", g_rec.done, g_rec.order_bad);
    CHECK(g_rec.res[59].ae_state == Q20_AE_STATE_CONVERGED, "AE state %d", g_rec.res[59].ae_state);
    *exp_us = rear->exp_us_max;
    *last = g_rec.res[59];
    *gap_ms = (int)((g_rec.res[59].timestamp_ns - g_rec.res[49].timestamp_ns) / 10000000);
    q20_engine_free(eng);
}

static void case_engine_dark(void)
{
    struct q20_res r;
    int us = 0, gap = 0;

    engine_in_the_dark(0, 15, &us, &gap, &r);
    CHECK(us == 60000 && r.exposure_ns == 60000000, "15 to 30 frames per second: exposure %d us, result %lld ns", us,
          (long long)r.exposure_ns);
    CHECK(r.frame_ns > 60000000 && r.frame_ns < 66700000, "frame duration %lld ns", (long long)r.frame_ns);
    CHECK(gap >= 58 && gap <= 70, "frames every %d ms", gap);
    engine_in_the_dark(0, 30, &us, &gap, &r);
    CHECK(us == 30000 && r.exposure_ns == 30000000, "fixed 30: exposure %d us, result %lld ns", us,
          (long long)r.exposure_ns);
    CHECK(gap >= 29 && gap <= 37, "fixed 30: frames every %d ms", gap);
    engine_in_the_dark(1, 15, &us, &gap, &r);
    CHECK(us <= 16588 && r.exposure_ns == 10000000 && r.frame_ns == 16651000,
          "driver without longer frames: exposure %d us, result %lld ns, frame %lld ns", us, (long long)r.exposure_ns,
          (long long)r.frame_ns);
    CHECK(gap >= 30 && gap <= 37, "driver without longer frames: every %d ms", gap);
}

/* Nothing changes in front of the camera: nothing is written to the sensor either (every write is I2C time on the
 * capture thread). The driver keeps whole lines, so what it kept is never quite what was asked for. */
static void case_engine_steady(void)
{
    static const float light[] = {0.002f, 0.05f, 1.0f};
    size_t i;

    for (i = 0; i < sizeof(light) / sizeof(light[0]); i++) {
        struct fake_cam *rear;
        struct q20_engine *eng;
        uint32_t f;
        int before;

        fake_reset(1, 0, &rear, NULL);
        rear->light = light[i];
        rear->line_ns = 17931;
        eng = open_engine(Q20_CARD_REAR, 0);
        if (eng == NULL)
            return;
        for (f = 0; f < 45; f++)
            q20_engine_submit(eng, &new_req(f, 640, 360, 0, 0, 0, 0)->r);
        wait_done(45, 15);
        before = rear->s_ctrls;
        for (; f < 60; f++)
            q20_engine_submit(eng, &new_req(f, 640, 360, 0, 0, 0, 0)->r);
        wait_done(60, 15);
        CHECK(g_rec.done == 60 && g_rec.res[59].ae_state == Q20_AE_STATE_CONVERGED, "light %.3f: done %d, AE state %d",
              light[i], g_rec.done, g_rec.res[59].ae_state);
        CHECK(rear->s_ctrls == before, "light %.3f: %d controls written over 15 still frames", light[i],
              rear->s_ctrls - before);
        q20_engine_free(eng);
    }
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

/* Upper and lower edge of the scene's white patch in a picture of 320x240 points, along the column at u: parts of its
 * height; an edge outside the picture is 0 or 1. */
static void white_patch(uint8_t pic[240][320], float u, float *top, float *bottom)
{
    int x = (int)(u * 320.0f), y, best = 0, half;

    for (y = 0; y < 240; y++)
        best = pic[y][x] > best ? pic[y][x] : best;
    half = best * 3 / 4; /* the ground around it is a fifth as bright, and the tone curve lifts that */
    for (y = 0; y < 240 && pic[y][x] < half; y++)
        ;
    *top = y / 240.0f;
    for (; y < 240 && pic[y][x] >= half; y++)
        ;
    *bottom = y / 240.0f;
}

/*
 * The two pairs of modes. With 4:3 outputs they show all the sensor sees, with 16:9 ones its middle rows, and in each
 * of them the photo has the frame of the preview, at any zoom. The scene's white patch is 0.10 to 0.40 of the quick
 * mode's height down, which are rows 491 to 1047 of 2464.
 */
static void case_engine_fields(void)
{
    static const struct {
        int whole, pw, ph, jw, jh, preview_mode, still_mode;
        struct q20_rect crop;
        float u, top, bottom;
    } k[] = {
        {1, 640, 480, 3280, 2464, 3, 1, {0, 0, 0, 0}, 0.56f, 0.199f, 0.425f},
        {0, 640, 360, 3280, 1852, 0, 2, {0, 0, 0, 0}, 0.56f, 0.099f, 0.400f},
        {0, 640, 360, 1280, 720, 0, 2, {0, 0, 3280, 2464}, 0.56f, 0.099f, 0.400f},
        {1, 640, 360, 1280, 720, 3, 1, {0, 0, 3280, 2464}, 0.56f, 0.099f, 0.400f},
        /* 2x zoom: rows 617 to 1847 of 4:3, 771 to 1693 of 16:9 */
        {1, 640, 480, 2048, 1536, 3, 1, {820, 616, 1640, 1232}, 0.62f, 0.0f, 0.350f},
        {0, 640, 360, 1920, 1080, 0, 2, {820, 616, 1640, 1232}, 0.62f, 0.0f, 0.299f},
    };
    struct fake_cam *rear;
    struct q20_engine *eng;
    struct treq *q;
    uint32_t f = 0;
    unsigned c;
    int i;

    fake_reset(1, 0, &rear, NULL);
    rear->light = 0.6f;
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    for (c = 0; c < sizeof(k) / sizeof(k[0]); c++) {
        float pt, pb, jt, jb;
        q20_engine_set_field(eng, k[c].whole);
        for (i = 0; i < 12; i++) {
            q = new_req(f++, k[c].pw, k[c].ph, 0, 0, i == 10 ? k[c].jw : 0, k[c].jh);
            q->r.crop = k[c].crop;
            q20_engine_submit(eng, &q->r);
        }
        wait_done((int)f, 15);
        white_patch(g_rec.pic, k[c].u, &pt, &pb);
        white_patch(q20_stub_pic, k[c].u, &jt, &jb);
        CHECK(g_rec.res[f - 3].mode == k[c].preview_mode && g_rec.res[f - 2].mode == k[c].still_mode &&
                  g_rec.res[f - 1].mode == k[c].preview_mode, "%u: modes %d %d %d", c, g_rec.res[f - 3].mode,
              g_rec.res[f - 2].mode, g_rec.res[f - 1].mode);
        CHECK(g_rec.jpeg_size[f - 2] > 0 && g_rec.status[f - 2][0] == 0 && g_rec.status[f - 2][1] == 0, "%u: the photo", c);
        CHECK(fabsf(pt - k[c].top) < 0.009f && fabsf(pb - k[c].bottom) < 0.009f, "%u: preview %.3f to %.3f, not %.3f to %.3f",
              c, pt, pb, k[c].top, k[c].bottom);
        CHECK(fabsf(jt - pt) < 0.009f && fabsf(jb - pb) < 0.009f, "%u: photo %.3f to %.3f, preview %.3f to %.3f", c, jt, jb,
              pt, pb);
        CHECK(g_rec.res[f - 1].crop.w == (k[c].crop.w ? k[c].crop.w : 3280) &&
                  g_rec.res[f - 1].crop.h == (k[c].crop.h ? k[c].crop.h : 2464), "%u: the crop reported: %dx%d", c,
              g_rec.res[f - 1].crop.w, g_rec.res[f - 1].crop.h);
    }
    /* A crop above what the quick modes see: the part that is there, not a stretched one. */
    q20_engine_set_field(eng, 0);
    q = new_req(f++, 640, 360, 0, 0, 0, 0);
    q->r.crop = (struct q20_rect){0, 0, 3280, 700};
    q20_engine_submit(eng, &q->r);
    wait_done((int)f, 5);
    CHECK(g_rec.res[f - 1].error == 0 && g_rec.status[f - 1][0] == 0, "a crop beyond the field: %d", g_rec.res[f - 1].error);
    /* The rows are read at the same pace in every mode. */
    CHECK(llabs(g_rec.res[0].readout_ns - 19940000) < 20000 && llabs(g_rec.res[f - 1].readout_ns - 14986000) < 20000,
          "readout %lld and %lld ns", (long long)g_rec.res[0].readout_ns, (long long)g_rec.res[f - 1].readout_ns);
    q20_engine_free(eng);
}

/* A preview and the same picture for the app or an encoder: drawn in one go; another size is drawn by itself. */
static void case_engine_same_size(void)
{
    struct q20_engine *eng;
    struct treq *q;

    fake_reset(1, 0, NULL, NULL);
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    q20_engine_submit(eng, &new_req(0, 640, 360, 320, 240, 0, 0)->r);
    wait_done(1, 5);
    CHECK(g_rec.locked_most == 1 && g_rec.status[0][0] == 0 && g_rec.status[0][1] == 0, "two sizes: %d locked, "
          "status %d %d", g_rec.locked_most, g_rec.status[0][0], g_rec.status[0][1]);
    q = new_req(1, 640, 360, 640, 360, 1280, 720);
    q->r.jpeg.quality = 100;
    q20_engine_submit(eng, &q->r);
    wait_done(2, 5);
    CHECK(g_rec.locked_most == 2 && g_rec.status[1][0] == 0 && g_rec.status[1][1] == 0 && g_rec.status[1][2] == 0,
          "one size: %d locked, status %d %d %d", g_rec.locked_most, g_rec.status[1][0], g_rec.status[1][1],
          g_rec.status[1][2]);
    CHECK(g_rec.nonzero[1] && g_locked == 0, "filled %d, still locked %d", g_rec.nonzero[1], g_locked);
    CHECK(q20_stub_quality == 95, "JPEG quality 100 is taken as %d", q20_stub_quality);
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
    /* The same with the whole field: the photo keeps the frame of the preview. */
    q20_engine_set_field(eng, 1);
    rear->memory = 20L << 20;
    for (f = 4; f < 7; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, f == 6 ? 3280 : 0, 2464)->r);
    wait_done(7, 10);
    CHECK(g_rec.res[6].error == 0 && g_rec.res[6].mode == 3 && g_rec.jpeg_size[6] > 0, "whole field: error %d mode %d size %d",
          g_rec.res[6].error, g_rec.res[6].mode, g_rec.jpeg_size[6]);
    /* Memory that comes free a moment later is waited for. */
    q20_engine_submit(eng, &new_req(7, 640, 480, 0, 0, 3280, 2464)->r);
    usleep(100000);
    rear->memory = 0;
    wait_done(8, 10);
    CHECK(g_rec.res[7].error == 0 && g_rec.res[7].mode == 1 && g_rec.jpeg_size[7] > 0, "a moment later: error %d mode %d size %d",
          g_rec.res[7].error, g_rec.res[7].mode, g_rec.jpeg_size[7]);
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
    CHECK(abs(rear->focus - 520) <= 10, "lens at %d, the scene is sharp at 520", rear->focus);
    CHECK(locked < 65, "locked %u frames after the trigger", locked - 5);
    q20_engine_free(eng);
}

/* The continuous mode in the engine: the lens follows the scene, and a picture waits for it. */
static void focus_follows(int whole)
{
    struct timespec from, to;
    struct fake_cam *rear;
    struct q20_engine *eng;
    struct treq *q;
    uint32_t f;
    int writes, streams, ms;

    fake_reset(1, 0, &rear, NULL);
    rear->best_focus = 520;
    eng = open_engine(Q20_CARD_REAR, 0);
    if (eng == NULL)
        return;
    q20_engine_set_field(eng, whole);
    for (f = 0; f < 80; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(80, 15);
    CHECK(g_rec.res[79].af_state == Q20_AF_STATE_PASSIVE_FOCUSED && abs(rear->focus - 520) <= 10,
          "by itself: state %d, lens at %d, the scene is sharp at 520", g_rec.res[79].af_state, rear->focus);
    CHECK(fabsf(g_rec.res[79].focus_diopters - 16.0f * (rear->focus - 316) / (744 - 316)) < 0.01f, "distance %.2f",
          g_rec.res[79].focus_diopters);
    /* The scene stays: so does the lens. */
    writes = rear->focus_writes;
    for (; f < 110; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(110, 15);
    CHECK(rear->focus_writes == writes, "%d moves in a still scene", rear->focus_writes - writes);
    /* Another scene. */
    rear->best_focus = 350;
    rear->light = 0.5f;
    for (; f < 190; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(190, 15);
    CHECK(g_rec.res[189].af_state == Q20_AF_STATE_PASSIVE_FOCUSED && abs(rear->focus - 350) <= 10,
          "another scene: state %d, lens at %d, sharp at 350", g_rec.res[189].af_state, rear->focus);
    /* And another, with a picture asked for before the focus could follow: it waits for the lens. */
    rear->best_focus = 560;
    rear->light = 1.0f;
    for (; f < 198; f++)
        q20_engine_submit(eng, &new_req(f, 640, 480, 0, 0, 0, 0)->r);
    wait_done(198, 15);
    CHECK(abs(rear->focus - 560) > 60, "too early to be there: %d", rear->focus);
    streams = rear->streamons;
    clock_gettime(CLOCK_MONOTONIC, &from);
    q = new_req(f++, 640, 480, 0, 0, 3280, 1852);
    q->r.ctl.intent = Q20_INTENT_STILL_CAPTURE;
    q20_engine_submit(eng, &q->r);
    wait_done(199, 15);
    clock_gettime(CLOCK_MONOTONIC, &to);
    ms = (int)((to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000);
    CHECK(g_rec.res[198].error == 0 && g_rec.res[198].mode == (whole ? 1 : 2) && rear->streamons == streams + 1,
          "the picture: %d, mode %d",
          g_rec.res[198].error, g_rec.res[198].mode);
    CHECK(abs(rear->focus - 560) <= 10 && g_rec.res[198].af_state == Q20_AF_STATE_PASSIVE_FOCUSED,
          "taken with the lens at %d (state %d), the scene is sharp at 560", rear->focus, g_rec.res[198].af_state);
    CHECK(ms < 3000, "it took %d ms", ms);
    q20_engine_free(eng);
}

static void case_engine_focus_follows(void)
{
    focus_follows(0);
}

static void case_engine_focus_whole_field(void)
{
    focus_follows(1);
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
    CHECK(g_rec.res[1].crop.w == 820 && g_rec.res[1].crop.h == 616, "zoom limited to 4x: %dx%d", g_rec.res[1].crop.w,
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
    {"mains_frequency", case_mains_frequency},
    {"ae_long_frames", case_ae_long_frames},
    {"awb_grey_world", case_awb_grey_world},
    {"af_search", case_af_search},
    {"af_continuous", case_af_continuous},
    {"af_triggers", case_af_triggers},
    {"af_distances", case_af_distances},
    {"nodes_and_sizes", case_nodes_and_sizes},
    {"engine_preview", case_engine_preview},
    {"engine_dark", case_engine_dark},
    {"engine_steady", case_engine_steady},
    {"engine_still", case_engine_still},
    {"engine_fields", case_engine_fields},
    {"engine_same_size", case_engine_same_size},
    {"engine_still_without_memory", case_engine_still_without_memory},
    {"engine_flash", case_engine_flash},
    {"engine_autofocus", case_engine_autofocus},
    {"engine_focus_follows", case_engine_focus_follows},
    {"engine_focus_whole_field", case_engine_focus_whole_field},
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
