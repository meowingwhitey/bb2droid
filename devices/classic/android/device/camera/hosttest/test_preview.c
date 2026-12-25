// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * Test of the preview picture of camera.q20 (../preview.c), for a computer and for the phone.
 *   picture   against the row source of ../isp.c at quality 0, for every Bayer order, two layouts of the raw frame,
 *             crops and output sizes (odd ones too): no byte differs by more than 3
 *   outputs   RGBX, BGRA, RGB888 and YUV 4:2:0 hold the picture of RGBA; nothing is written past a picture
 *   several   images of one size drawn in one go hold what each gets alone; bad and unequal ones are refused
 *   focus     the focus measure against the pixel by pixel sum it stands for
 *   neon      the NEON loops against the plain ones, every byte, on random frames, crops, sizes and colours. Only
 *             where NEON is built in (the phone, or an ARM computer); one line says so elsewhere
 *   speed     milliseconds per frame of the sizes the phone uses (no limit is checked)
 *
 *   test_preview [case ...]     all cases when none is named; exit status 0 when every case passed
 *
 * On the phone: built with the tree's clang for the vendor module's target (-mfpu=neon), pushed to
 * /data/local/tmp and run there.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "isp.h"

static int g_failed;
static const char *g_case;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (!(cond)) {                                                \
            fprintf(stderr, "FAIL %s line %d: ", g_case, __LINE__);   \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
            g_failed++;                                               \
        }                                                             \
    } while (0)

/* A small generator of its own: the same numbers on every computer and on the phone. */
static uint32_t g_seed = 1;
static uint32_t rnd(void)
{
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}
static int between(int lo, int hi)
{
    return lo + (int)(rnd() % (uint32_t)(hi - lo + 1));
}

/* A raw frame. kind 0: noise over the whole range; 1: a soft scene with edges and some noise. */
static struct q20_raw frame(int w, int h, enum q20_bayer order, enum q20_packing packing, int kind)
{
    struct q20_raw r;
    int stride = packing == Q20_RAW10_QCOM ? ((w + 5) / 6 * 8 + 15) & ~15 : (((w * 10 + 7) / 8) + 7) & ~7;
    uint8_t *data = calloc((size_t)stride, (size_t)h);
    int x, y, k;

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint8_t *line = data + (size_t)y * stride;
            int v;
            if (kind == 0) {
                v = (int)(rnd() & 1023);
            } else {
                double s = sin(x * 0.021) * cos(y * 0.017);
                v = 64 + (int)(300.0 + 220.0 * s) + ((x / 37 + y / 29) & 1 ? 180 : 0) + between(-12, 12);
                v += ((x ^ y) & 1) ? 60 : (y & 1) ? -40 : 10;
                v = v < 0 ? 0 : v > 1023 ? 1023 : v;
            }
            if (packing == Q20_RAW10_QCOM) {
                uint8_t *word = line + (x / 6) * 8;
                uint64_t all = 0;
                for (k = 0; k < 8; k++)
                    all |= (uint64_t)word[k] << (8 * k);
                all |= (uint64_t)v << (10 * (x % 6));
                for (k = 0; k < 8; k++)
                    word[k] = (uint8_t)(all >> (8 * k));
            } else {
                uint8_t *g = line + (x >> 2) * 5;
                g[x & 3] = (uint8_t)(v >> 2);
                g[4] |= (uint8_t)((v & 3) << (2 * (x & 3)));
            }
        }
    r.data = data;
    r.width = w;
    r.height = h;
    r.stride = stride;
    r.order = order;
    r.packing = packing;
    return r;
}

static void tone(struct q20_tone *t, float r, float b, float gain, float saturation)
{
    memset(t, 0, sizeof(*t));
    t->black = 64;
    t->white = 1023;
    t->gain[0] = r * gain;
    t->gain[1] = gain;
    t->gain[2] = b * gain;
    t->saturation = saturation;
    q20_tone_build(t);
}

/* The largest difference between two pictures of R G B x and R G B. */
static int apart(const uint8_t *rgbx, const uint8_t *rgb, int n)
{
    int i, c, max = 0;

    for (i = 0; i < n; i++)
        for (c = 0; c < 3; c++)
            if (abs(rgbx[4 * i + c] - rgb[3 * i + c]) > max)
                max = abs(rgbx[4 * i + c] - rgb[3 * i + c]);
    return max;
}

static void case_picture(void)
{
    static const int k_sizes[][2] = {{205, 116}, {160, 120}, {320, 240}, {410, 232}, {77, 51}, {33, 200}, {1, 1}, {640, 360}};
    static const int k_crops[][4] = {{0, 0, 410, 232}, {8, 2, 300, 180}, {14, 4, 290, 170}, {101, 57, 111, 93}, {408, 230, 2, 2}};
    int order, packing;
    unsigned s, c;

    for (order = Q20_BAYER_RGGB; order <= Q20_BAYER_BGGR; order++)
        for (packing = 0; packing < 2; packing++) {
            struct q20_raw r = frame(410, 232, (enum q20_bayer)order, packing ? Q20_RAW10_QCOM : Q20_RAW10_MIPI, 1);
            struct q20_tone t;
            tone(&t, 1.4f, 2.2f, 1.3f, 1.25f);
            for (s = 0; s < sizeof(k_sizes) / sizeof(k_sizes[0]); s++)
                for (c = 0; c < sizeof(k_crops) / sizeof(k_crops[0]); c++) {
                    int w = k_sizes[s][0], h = k_sizes[s][1], y, d;
                    struct q20_rect crop = {k_crops[c][0], k_crops[c][1], k_crops[c][2], k_crops[c][3]};
                    uint8_t *a = calloc((size_t)w * h, 4), *b = calloc((size_t)w * h, 3);
                    struct q20_image img = {Q20_IMG_RGBA, w, h, a, w * 4, NULL, NULL, NULL, 0, 0, 0};
                    struct q20_rowsrc *src = NULL;
                    CHECK(q20_isp_render(&r, &crop, &t, &img, 0) == 0, "render %dx%d", w, h);
                    CHECK(q20_rowsrc_new(&src, &r, &crop, &t, w, h, 0) == 0, "row source %dx%d", w, h);
                    for (y = 0; y < h && src != NULL; y++)
                        memcpy(b + (size_t)y * w * 3, q20_rowsrc_next(src), (size_t)w * 3);
                    q20_rowsrc_free(src);
                    d = apart(a, b, w * h);
                    CHECK(d <= 3, "order %d, layout %d, %dx%d from crop %u: %d levels apart", order, packing, w, h, c, d);
                    free(a);
                    free(b);
                }
            free((void *)r.data);
        }
}

/* The YUV planes of a picture, checked against its RGBA one with isp.h's formula. */
static void check_yuv(const uint8_t *rgba, int w, int h, const struct q20_image *y, const char *what)
{
    int x, j, bad = 0;

    for (j = 0; j < h; j++)
        for (x = 0; x < w; x++) {
            const uint8_t *p = rgba + 4 * ((size_t)j * w + x);
            if (y->y[(size_t)j * y->ystride + x] != ((77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8))
                bad++;
        }
    CHECK(bad == 0, "%s %dx%d: %d luma bytes", what, w, h, bad);
    bad = 0;
    for (j = 0; j < h; j += 2)
        for (x = 0; x < w; x += 2) {
            int r = 0, g = 0, b = 0, n = 0, dx, dy, u, v;
            for (dy = 0; dy < 2 && j + dy < h; dy++)
                for (dx = 0; dx < 2 && x + dx < w; dx++, n++) {
                    const uint8_t *p = rgba + 4 * ((size_t)(j + dy) * w + x + dx);
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            if (n == 4) {
                r = (r + 2) >> 2;
                g = (g + 2) >> 2;
                b = (b + 2) >> 2;
            } else {
                r /= n;
                g /= n;
                b /= n;
            }
            u = (-43 * r - 85 * g + 128 * b + 32768 + 128) >> 8;
            v = (128 * r - 107 * g - 21 * b + 32768 + 128) >> 8;
            u = u < 0 ? 0 : u > 255 ? 255 : u;
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            if (y->cb[(size_t)(j / 2) * y->cstride + (x / 2) * y->cstep] != u ||
                y->cr[(size_t)(j / 2) * y->cstride + (x / 2) * y->cstep] != v)
                bad++;
        }
    CHECK(bad == 0, "%s %dx%d: %d chroma pairs", what, w, h, bad);
}

static void outputs_of(int w, int h)
{
    struct q20_raw r = frame(410, 232, Q20_BAYER_BGGR, Q20_RAW10_QCOM, 0);
    struct q20_rect crop = {6, 4, 380, 220};
    struct q20_tone t;
    size_t n = (size_t)w * h, k;
    int kind, step, pad = 24, bad;
    uint8_t *rgba = calloc(n, 4);
    struct q20_image img = {Q20_IMG_RGBA, w, h, rgba, w * 4, NULL, NULL, NULL, 0, 0, 0};

    tone(&t, 1.2f, 1.9f, 1.0f, 1.25f);
    CHECK(q20_isp_render(&r, &crop, &t, &img, 0) == 0, "RGBA %dx%d", w, h);
    for (kind = Q20_IMG_RGBX; kind <= Q20_IMG_RGB888; kind++) {
        int bpp = kind == Q20_IMG_RGB888 ? 3 : 4, stride = w * bpp + pad, x, y, c;
        uint8_t *buf = malloc((size_t)stride * h);
        struct q20_image o = {(enum q20_img_kind)kind, w, h, buf, stride, NULL, NULL, NULL, 0, 0, 0};
        memset(buf, 0xA5, (size_t)stride * h);
        CHECK(q20_isp_render(&r, &crop, &t, &o, 0) == 0, "kind %d %dx%d", kind, w, h);
        for (y = 0, bad = 0; y < h; y++) {
            for (x = 0; x < w; x++)
                for (c = 0; c < bpp; c++) {
                    int from = kind == Q20_IMG_BGRA && c < 3 ? 2 - c : c;
                    bad += buf[(size_t)y * stride + x * bpp + c] != rgba[4 * ((size_t)y * w + x) + from];
                }
            for (x = w * bpp; x < stride; x++)
                bad += buf[(size_t)y * stride + x] != 0xA5;
        }
        CHECK(bad == 0, "kind %d %dx%d: %d bytes", kind, w, h, bad);
        free(buf);
    }
    for (step = 0; step < 4; step++) {
        /* Planar, Cr first, Cb first, and a step no NEON loop knows. */
        int cw = (w + 1) / 2, ch = (h + 1) / 2, cstep = step == 0 ? 1 : step == 3 ? 3 : 2;
        int ys = w + pad, cs = cw * cstep + pad;
        size_t ysz = (size_t)ys * h, csz = (size_t)cs * ch;
        uint8_t *buf = malloc(ysz + 2 * csz + 16);
        struct q20_image o = {Q20_IMG_YUV420, w, h, NULL, 0, buf, NULL, NULL, ys, cs, cstep};
        memset(buf, 0xA5, ysz + 2 * csz + 16);
        o.cr = buf + ysz + (step == 2 ? 1 : 0);
        o.cb = step == 1 || step == 3 ? buf + ysz + 1 : step == 2 ? buf + ysz : buf + ysz + csz;
        CHECK(q20_isp_render(&r, &crop, &t, &o, 0) == 0, "YUV %d %dx%d", step, w, h);
        check_yuv(rgba, w, h, &o, step == 0 ? "planar" : step == 1 ? "Cr first" : step == 2 ? "Cb first" : "step 3");
        for (k = 0, bad = 0; k < (size_t)h; k++)
            bad += memcmp(buf + k * ys + w, "\xA5\xA5\xA5\xA5\xA5\xA5\xA5\xA5", 8) != 0;
        for (k = 0; k < (size_t)ch && step != 0; k++)
            bad += memcmp(buf + ysz + k * cs + cw * cstep, "\xA5\xA5\xA5\xA5\xA5\xA5\xA5\xA5", 8) != 0;
        CHECK(bad == 0, "YUV %d %dx%d: written past %d lines", step, w, h, bad);
        free(buf);
    }
    free(rgba);
    free((void *)r.data);
}

static void case_outputs(void)
{
    static const int k_sizes[][2] = {{320, 240}, {176, 144}, {355, 201}, {18, 17}, {2, 2}, {1, 1}, {5, 3}};
    unsigned s;

    for (s = 0; s < sizeof(k_sizes) / sizeof(k_sizes[0]); s++)
        outputs_of(k_sizes[s][0], k_sizes[s][1]);
}

static void case_several(void)
{
    static const int k_sizes[][2] = {{320, 240}, {355, 201}, {1, 1}, {190, 110}};
    struct q20_raw r = frame(410, 232, Q20_BAYER_BGGR, Q20_RAW10_QCOM, 0);
    struct q20_rect crop = {6, 4, 380, 220};
    struct q20_tone t;
    unsigned s;
    int i;

    tone(&t, 1.2f, 1.9f, 1.0f, 1.25f);
    for (s = 0; s < sizeof(k_sizes) / sizeof(k_sizes[0]); s++) {
        int w = k_sizes[s][0], h = k_sizes[s][1], cw = (w + 1) / 2, ch = (h + 1) / 2;
        size_t size = (size_t)w * h * 4 + 2 * (size_t)cw * ch + 16;
        uint8_t *one[4], *all[4];
        struct q20_image a[4], b[4];
        for (i = 0; i < 4; i++) {
            struct q20_image m = {Q20_IMG_RGBA, w, h, NULL, w * 4, NULL, NULL, NULL, w, 2 * cw, 2};
            one[i] = calloc(1, size);
            all[i] = calloc(1, size);
            m.kind = i == 0 ? Q20_IMG_RGBA : i == 1 ? Q20_IMG_YUV420 : i == 2 ? Q20_IMG_BGRA : Q20_IMG_RGBX;
            a[i] = b[i] = m;
            a[i].data = a[i].y = one[i];
            b[i].data = b[i].y = all[i];
            a[i].cr = one[i] + (size_t)w * h;
            b[i].cr = all[i] + (size_t)w * h;
            a[i].cb = a[i].cr + 1;
            b[i].cb = b[i].cr + 1;
            CHECK(q20_preview_render(&r, &crop, &t, &a[i], 1) == 0, "one %d", i);
        }
        CHECK(q20_preview_render(&r, &crop, &t, b, 4) == 0, "four of %dx%d", w, h);
        for (i = 0; i < 4; i++)
            CHECK(!memcmp(one[i], all[i], size), "%dx%d: image %d differs from the one drawn alone", w, h, i);
        b[2].height++;
        CHECK(q20_preview_render(&r, &crop, &t, b, 4) == -EINVAL, "another size among them");
        b[2].height--;
        b[1].cb = NULL;
        CHECK(q20_preview_render(&r, &crop, &t, b, 4) == -EINVAL, "an image without a plane");
        CHECK(q20_preview_render(&r, &crop, &t, b, 0) == -EINVAL, "no image");
        for (i = 0; i < 4; i++) {
            free(one[i]);
            free(all[i]);
        }
    }
    free((void *)r.data);
}

/* What q20_preview_contrast() stands for, pixel by pixel. */
static double contrast_slowly(const struct q20_raw *raw, int black, struct q20_rect f)
{
    static const int k_green_x[4][2] = {{1, 0}, {0, 1}, {0, 1}, {1, 0}}; /* [order][y & 1] */
    int x0 = f.x < 0 ? 0 : f.x > raw->width - 1 ? raw->width - 1 : f.x;
    int y0 = f.y < 0 ? 0 : f.y > raw->height - 1 ? raw->height - 1 : f.y;
    int x1 = f.x + f.w, y1 = f.y + f.h, step, x, y;
    double d = 0.0, s = 0.0, g;
    long n = 0;

    if (x1 < x0 + 1) x1 = x0 + 1;
    if (x1 > raw->width - 2) x1 = raw->width - 2;
    if (y1 < y0 + 1) y1 = y0 + 1;
    if (y1 > raw->height - 2) y1 = raw->height - 2;
    step = (y1 - y0) / 200 > 1 ? (y1 - y0) / 200 : 1;
    for (y = y0; y < y1; y += step) {
        int first = ((x0 & 1) == k_green_x[raw->order][y & 1] ? x0 : x0 + 1) + 2;
        for (x = first; x < x1; x += 2) {
            /* In blocks of 8 greens (16 pixels): nothing of a block with a burnt-out green in it, in this line or in
             * the one below, and nothing of the blocks on its two sides. */
            int block = (x - first) / 16, k, v = q20_raw_pixel(raw, x, y), burnt = 0, l, u;
            for (k = first + (block - 1) * 16; k < first + (block + 2) * 16; k += 2)
                if (k >= first && k < x1 && (q20_raw_pixel(raw, k, y) >= 1000 || q20_raw_pixel(raw, k, y + 2) >= 1000))
                    burnt = 1;
            if (burnt)
                continue;
            l = v - q20_raw_pixel(raw, x - 2, y);
            u = v - q20_raw_pixel(raw, x, y + 2);
            d += (double)(l * l + u * u);
            s += v;
            n++;
        }
    }
    if (n == 0)
        return 0.0;
    g = s / n - black;
    g = g > 16.0 ? g : 16.0;
    return d / n / (g * g) * 1000.0;
}

static void case_focus(void)
{
    int i;

    for (i = 0; i < 40; i++) {
        struct q20_raw r = frame(between(20, 420), between(20, 260), (enum q20_bayer)(i & 3),
                                 i & 4 ? Q20_RAW10_QCOM : Q20_RAW10_MIPI, i & 8 ? 1 : 0);
        struct q20_rect f = {between(0, r.width - 1), between(0, r.height - 1), between(1, r.width), between(1, r.height)};
        double a = q20_preview_contrast(&r, 64, f), b = contrast_slowly(&r, 64, f);
        CHECK(fabs(a - b) <= 1e-9 * (1.0 + b), "frame %d (%dx%d, window %d,%d %dx%d): %f, not %f", i, r.width, r.height,
              f.x, f.y, f.w, f.h, a, b);
        free((void *)r.data);
    }
}

static void case_neon(void)
{
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    int i, tried = 0;

    for (i = 0; i < 400 && g_failed < 5; i++) {
        struct q20_raw r = frame(between(8, 420), between(8, 90), (enum q20_bayer)between(0, 3),
                                 between(0, 3) ? Q20_RAW10_QCOM : Q20_RAW10_MIPI, between(0, 1));
        struct q20_rect crop = {between(0, r.width - 2), between(0, r.height - 2), between(2, r.width),
                                between(2, r.height)};
        int w = between(0, 3) ? between(1, 500) : (crop.w & ~1) / 2, h = between(1, 80), kind = between(0, 4);
        int cw = (w + 1) / 2, ch = (h + 1) / 2, step = between(1, 2), on;
        size_t size = kind == Q20_IMG_YUV420 ? (size_t)w * h + 2 * (size_t)cw * step * ch : (size_t)w * h * 4;
        uint8_t *buf[2] = {malloc(size + 32), malloc(size + 32)};
        double focus[2];
        struct q20_tone t;
        tone(&t, between(6, 40) / 10.0f, between(6, 40) / 10.0f, between(10, 20) / 10.0f, between(0, 30) / 10.0f);
        for (on = 0; on < 2; on++) {
            struct q20_image o = {(enum q20_img_kind)kind, w, h, buf[on], w * 4, buf[on], NULL, NULL, w, cw * step, step};
            int first = (i & 1) && step == 2;
            memset(buf[on], 0x5A, size + 32);
            o.cr = buf[on] + (size_t)w * h + (first ? 1 : 0);
            o.cb = step == 2 ? buf[on] + (size_t)w * h + (first ? 0 : 1) : o.cr + (size_t)cw * ch;
            q20_preview_neon(on);
            CHECK(q20_isp_render(&r, &crop, &t, &o, 0) == 0, "render");
            focus[on] = q20_preview_contrast(&r, 64, crop);
        }
        CHECK(!memcmp(buf[0], buf[1], size + 32),
              "try %d: %dx%d (layout %d, order %d), crop %d,%d %dx%d to %dx%d kind %d step %d: the loops differ", i, r.width,
              r.height, r.packing, r.order, crop.x, crop.y, crop.w, crop.h, w, h, kind, step);
        CHECK(focus[0] == focus[1], "try %d: focus %f and %f", i, focus[0], focus[1]);
        tried++;
        free(buf[0]);
        free(buf[1]);
        free((void *)r.data);
    }
    printf("neon: %d random pictures the same from both loops\n", g_failed ? 0 : tried);
#else
    printf("skipped: neon (no NEON in this build: run this test on the phone)\n");
#endif
}

static double now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
}

static void case_speed(void)
{
    static const struct {
        const char *what;
        int rw, rh, w, h, yuv; /* yuv: 0 RGBA, 1 YUV, 2 both in one go */
    } k[] = {
        {"rear, 1280x720 RGBA", 1640, 926, 1280, 720, 0}, {"rear, 960x720 RGBA", 1640, 926, 960, 720, 0},
        {"rear, 1280x960 RGBA", 1640, 926, 1280, 960, 0}, {"rear, 1280x720 YUV", 1640, 926, 1280, 720, 1},
        {"rear, 1280x720 both", 1640, 926, 1280, 720, 2}, {"front, 1280x960 both", 1612, 1208, 1280, 960, 2},
        {"front, 1280x960 RGBA", 1612, 1208, 1280, 960, 0}, {"front, 1280x720 YUV", 1612, 1208, 1280, 720, 1},
    };
    unsigned i;

    for (i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        struct q20_raw r = frame(k[i].rw, k[i].rh, Q20_BAYER_BGGR, Q20_RAW10_QCOM, 1);
        int cw = k[i].rw, ch = k[i].rh, on, n;
        struct q20_rect crop, third = {k[i].rw / 3, k[i].rh / 3, k[i].rw / 3, k[i].rh / 3};
        uint8_t *buf = calloc((size_t)k[i].w * k[i].h, 4), *yuv = calloc((size_t)k[i].w * k[i].h, 2);
        struct q20_image o[2] = {{Q20_IMG_RGBA, k[i].w, k[i].h, buf, k[i].w * 4, NULL, NULL, NULL, 0, 0, 0},
                                 {Q20_IMG_YUV420, k[i].w, k[i].h, NULL, 0, yuv, yuv + k[i].w * k[i].h + 1,
                                  yuv + k[i].w * k[i].h, k[i].w, k[i].w, 2}};
        const struct q20_image *first = &o[k[i].yuv == 1];
        int images = k[i].yuv == 2 ? 2 : 1;
        struct q20_tone t;
        double ms[2], start;
        tone(&t, 1.4f, 2.2f, 1.3f, 1.25f);
        if (cw * k[i].h > ch * k[i].w)
            cw = ch * k[i].w / k[i].h;
        else
            ch = cw * k[i].h / k[i].w;
        crop = (struct q20_rect){(k[i].rw - cw) / 2, (k[i].rh - ch) / 2, cw, ch};
        for (on = 0; on < 2; on++) {
            q20_preview_neon(on);
            q20_preview_render(&r, &crop, &t, first, images);
            start = now_ms();
            for (n = 0; n < 8; n++)
                q20_preview_render(&r, &crop, &t, first, images);
            ms[on] = (now_ms() - start) / n;
        }
        start = now_ms();
        for (n = 0; n < 8; n++)
            q20_preview_contrast(&r, 64, third);
        printf("speed: %-22s %5.1f ms per frame (plain loops %5.1f), focus measure %.1f\n", k[i].what, ms[1], ms[0],
               (now_ms() - start) / n);
        free(buf);
        free(yuv);
        free((void *)r.data);
    }
}

static const struct {
    const char *name;
    void (*fn)(void);
} k_cases[] = {
    {"picture", case_picture}, {"outputs", case_outputs}, {"several", case_several},
    {"focus", case_focus},     {"neon", case_neon},       {"speed", case_speed},
};

int main(int argc, char **argv)
{
    int pass = 0, fail = 0;
    unsigned i;

    for (i = 0; i < sizeof(k_cases) / sizeof(k_cases[0]); i++) {
        int k, wanted = argc < 2;
        for (k = 1; k < argc; k++)
            wanted |= strcmp(argv[k], k_cases[i].name) == 0;
        if (!wanted)
            continue;
        g_case = k_cases[i].name;
        g_failed = 0;
        g_seed = 0x2545F491;
        q20_preview_neon(1);
        k_cases[i].fn();
        printf("%s preview %s\n", g_failed ? "FAIL" : "ok", k_cases[i].name);
        if (g_failed)
            fail++;
        else
            pass++;
    }
    printf("CAMERA-HOSTTEST pass=%d fail=%d\n", pass, fail);
    return fail ? 1 : 0;
}
