// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the software image pipeline of camera.q20. What it does and why: isp.h.
 *
 * Cost per output pixel (2 Krait cores at 1.5 GHz, one core used per frame), roughly:
 *   quad demosaic   4 table reads + a few adds per source cell, made once per used source line
 *   bilinear demosaic  about 12 adds and 3 table reads per source pixel
 *   resampling      6 multiply-adds per output pixel (horizontal once per source line, vertical per output line)
 *   RGBA write 1 store, YUV 4:2:0 about 12 multiply-adds per output pixel
 * The report in the notes has the measured host numbers and the estimates for the phone.
 */
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define Q20_NEON 1
#endif

#include "isp.h"

enum { C_R, C_G, C_B };

/* Colour at (x & 1, y & 1) for each Bayer order: [order][y][x]. */
static const uint8_t k_cfa[4][2][2] = {
    [Q20_BAYER_RGGB] = {{C_R, C_G}, {C_G, C_B}},
    [Q20_BAYER_GRBG] = {{C_G, C_R}, {C_B, C_G}},
    [Q20_BAYER_GBRG] = {{C_G, C_B}, {C_R, C_G}},
    [Q20_BAYER_BGGR] = {{C_B, C_G}, {C_G, C_R}},
};

static inline int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static inline uint8_t sat8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* ------------------------------------------------------------------ tone tables */

/* sRGB transfer function with a gentle S-curve on top (the sensor gives a flat, linear picture). */
static double tone_curve(double x)
{
    double y;

    if (x <= 0.0)
        return 0.0;
    if (x >= 1.0)
        return 1.0;
    y = x <= 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1.0 / 2.4) - 0.055;
    /* Contrast: blend with a smoothstep of itself, 20 %. */
    return 0.8 * y + 0.2 * (y * y * (3.0 - 2.0 * y));
}

void q20_tone_build(struct q20_tone *tone)
{
    int black = clamp_int(tone->black, 0, 1000);
    int white = clamp_int(tone->white, black + 16, 1023);
    double range = (double)(white - black);
    uint8_t curve[1024];
    int c, v;

    /* The curve sampled on the linear 0..1 scale in 1024 steps, then looked up per colour with the gain. */
    for (v = 0; v < 1024; v++)
        curve[v] = (uint8_t)lrint(255.0 * tone_curve(v / 1023.0));
    for (c = 0; c < 3; c++) {
        double gain = tone->gain[c] > 0.0f ? tone->gain[c] : 1.0;
        for (v = 0; v < 1024; v++) {
            double lin = (v - black) * gain / range;
            int i = lin <= 0.0 ? 0 : lin >= 1.0 ? 1023 : (int)lrint(lin * 1023.0);
            tone->lut[c][v] = curve[i];
        }
    }
    tone->sat_q8 = clamp_int((int)lrint((tone->saturation > 0.0f ? tone->saturation : 1.0f) * 256.0), 0, 768);
}

/* ------------------------------------------------------------------ raw access */

/* Little-endian 32-bit read (QCOM words are 8-byte aligned in 16-byte aligned lines; memcpy keeps it legal). */
static inline uint32_t le32(const uint8_t *p)
{
    uint32_t v;

    memcpy(&v, p, sizeof(v));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    v = __builtin_bswap32(v);
#endif
    return v;
}

/* The 6 pixels of one QCOM word: bits 10k+9..10k, read as two 32-bit halves (cheap on a 32-bit CPU). */
static inline void qcom_word(const uint8_t *w, uint16_t *dst)
{
    uint32_t lo = le32(w), hi = le32(w + 4);

    dst[0] = (uint16_t)(lo & 0x3FF);
    dst[1] = (uint16_t)((lo >> 10) & 0x3FF);
    dst[2] = (uint16_t)((lo >> 20) & 0x3FF);
    dst[3] = (uint16_t)(((lo >> 30) | (hi << 2)) & 0x3FF);
    dst[4] = (uint16_t)((hi >> 8) & 0x3FF);
    dst[5] = (uint16_t)((hi >> 18) & 0x3FF);
}

int q20_raw_pixel(const struct q20_raw *raw, int x, int y)
{
    const uint8_t *line = raw->data + (size_t)y * raw->stride;

    switch (raw->packing) {
    case Q20_RAW8:
        return line[x] << 2;
    case Q20_RAW10_QCOM: {
        uint16_t px[6];
        qcom_word(line + (size_t)(x / 6) * 8, px);
        return px[x % 6];
    }
    case Q20_RAW10_16:
        return (line[2 * x] | (line[2 * x + 1] << 8)) & 1023;
    case Q20_RAW10_MIPI:
    default: {
        const uint8_t *g = line + (x >> 2) * 5;
        int k = x & 3;
        return (g[k] << 2) | ((g[4] >> (2 * k)) & 3);
    }
    }
}

/* Unpacks pixels [x0, x0 + n) of line y into dst (10-bit values). x0 and n may be anything inside the line. */
static void unpack_line(const struct q20_raw *raw, int y, int x0, int n, uint16_t *dst)
{
    const uint8_t *line = raw->data + (size_t)y * raw->stride;
    int x = x0, end = x0 + n;

    switch (raw->packing) {
    case Q20_RAW8:
        for (; x < end; x++)
            *dst++ = (uint16_t)(line[x] << 2);
        return;
    case Q20_RAW10_16:
        for (; x < end; x++)
            *dst++ = (uint16_t)((line[2 * x] | (line[2 * x + 1] << 8)) & 1023);
        return;
    case Q20_RAW10_QCOM: {
        uint16_t px[6];
        /* Head up to a word boundary, whole words straight into dst, tail. */
        if (x % 6) {
            int k;
            qcom_word(line + (size_t)(x / 6) * 8, px);
            for (k = x % 6; k < 6 && x < end; k++, x++)
                *dst++ = px[k];
        }
        for (; x + 6 <= end; x += 6, dst += 6)
            qcom_word(line + (size_t)(x / 6) * 8, dst);
        if (x < end) {
            int k;
            qcom_word(line + (size_t)(x / 6) * 8, px);
            for (k = 0; x < end; k++, x++)
                *dst++ = px[k];
        }
        return;
    }
    case Q20_RAW10_MIPI:
    default:
        /* Head up to a group boundary, whole groups, tail. */
        for (; x < end && (x & 3); x++)
            *dst++ = (uint16_t)q20_raw_pixel(raw, x, y);
#ifdef Q20_NEON
        for (; x + 16 <= end; x += 16) {
            /* 16 pixels = 4 groups of 5 bytes = 20 bytes. */
            const uint8_t *g = line + (x >> 2) * 5;
            uint8_t hi[16], lo[4];
            int k;
            for (k = 0; k < 4; k++) {
                memcpy(hi + 4 * k, g + 5 * k, 4);
                lo[k] = g[5 * k + 4];
            }
            uint16x8_t h0 = vshll_n_u8(vld1_u8(hi), 2), h1 = vshll_n_u8(vld1_u8(hi + 8), 2);
            uint16_t l[16];
            for (k = 0; k < 16; k++)
                l[k] = (uint16_t)((lo[k >> 2] >> (2 * (k & 3))) & 3);
            vst1q_u16(dst, vorrq_u16(h0, vld1q_u16(l)));
            vst1q_u16(dst + 8, vorrq_u16(h1, vld1q_u16(l + 8)));
            dst += 16;
        }
#endif
        for (; x + 4 <= end; x += 4) {
            const uint8_t *g = line + (x >> 2) * 5;
            uint8_t l = g[4];
            dst[0] = (uint16_t)((g[0] << 2) | (l & 3));
            dst[1] = (uint16_t)((g[1] << 2) | ((l >> 2) & 3));
            dst[2] = (uint16_t)((g[2] << 2) | ((l >> 4) & 3));
            dst[3] = (uint16_t)((g[3] << 2) | (l >> 6));
            dst += 4;
        }
        for (; x < end; x++)
            *dst++ = (uint16_t)q20_raw_pixel(raw, x, y);
        return;
    }
}

/* Mirror an index into [0, n): -1 -> 1, n -> n - 2 (keeps the Bayer parity). */
static inline int mirror(int i, int n)
{
    if (i < 0)
        i = -i;
    if (i >= n)
        i = 2 * n - 2 - i;
    return clamp_int(i, 0, n - 1);
}

/* ------------------------------------------------------------------ row source */

#define LINE_CACHE 4

struct q20_rowsrc {
    struct q20_raw raw;
    struct q20_rect crop;
    const struct q20_tone *tone;
    int full;          /* 1: bilinear demosaic, source grid = crop pixels; 0: quad, grid = crop cells */
    int sw, sh;        /* source grid size */
    int ow, oh;        /* output size */
    int next;          /* next output line */

    /* Unpacked raw lines (with one mirrored pixel on each side), tagged by raw line number. */
    uint16_t *lines[LINE_CACHE];
    int line_tag[LINE_CACHE];
    int line_victim;
    int ux0, un;       /* unpacked span: raw x of element 1, pixels */

    /* Source grid lines (RGB888, sw wide) and their horizontally resampled copies (ow wide). */
    uint8_t *srow;
    uint8_t *hrow[2];
    int hrow_tag[2];

    int *xi;           /* per output x: left source index */
    uint8_t *xw;       /* weight of the right one, 0..255 (0..256 scaled to 8 bits) */
    int hcopy;         /* sw == ow: no horizontal resampling */

    uint8_t *out;      /* the line handed out */
};

static const uint16_t *get_line(struct q20_rowsrc *s, int y)
{
    int i, slot;

    y = mirror(y, s->raw.height);
    for (i = 0; i < LINE_CACHE; i++)
        if (s->line_tag[i] == y)
            return s->lines[i];
    slot = s->line_victim;
    s->line_victim = (slot + 1) % LINE_CACHE;
    {
        uint16_t *dst = s->lines[slot];
        int x0 = s->ux0, n = s->un;
        int left = mirror(x0 - 1, s->raw.width), right = mirror(x0 + n, s->raw.width);
        unpack_line(&s->raw, y, x0, n, dst + 1);
        dst[0] = (uint16_t)q20_raw_pixel(&s->raw, left, y);
        dst[n + 1] = (uint16_t)q20_raw_pixel(&s->raw, right, y);
    }
    s->line_tag[slot] = y;
    return s->lines[slot];
}

/* Source grid line j (quad): cell (i, j) covers raw (crop.x + 2i .. +1, crop.y + 2j .. +1). */
static void make_quad_line(struct q20_rowsrc *s, int j, uint8_t *dst)
{
    int y = s->crop.y + 2 * j;
    const uint16_t *a = get_line(s, y) + 1 + (s->crop.x - s->ux0);
    const uint16_t *b = get_line(s, y + 1) + 1 + (s->crop.x - s->ux0);
    const uint8_t (*cfa)[2] = k_cfa[s->raw.order];
    const uint8_t *lr = s->tone->lut[C_R], *lg = s->tone->lut[C_G], *lb = s->tone->lut[C_B];
    int i, n = s->sw;

    /* Positions of R, B and the two greens inside a cell (y * 2 + x). */
    int pr = 0, pb = 0, pg0 = -1, pg1 = -1, p;
    for (p = 0; p < 4; p++) {
        int c = cfa[p >> 1][p & 1];
        if (c == C_R)
            pr = p;
        else if (c == C_B)
            pb = p;
        else if (pg0 < 0)
            pg0 = p;
        else
            pg1 = p;
    }
    const uint16_t *rr = (pr >> 1 ? b : a) + (pr & 1), *bb = (pb >> 1 ? b : a) + (pb & 1);
    const uint16_t *g0 = (pg0 >> 1 ? b : a) + (pg0 & 1), *g1 = (pg1 >> 1 ? b : a) + (pg1 & 1);
    for (i = 0; i < n; i++) {
        dst[0] = lr[rr[2 * i]];
        dst[1] = lg[(g0[2 * i] + g1[2 * i] + 1) >> 1];
        dst[2] = lb[bb[2 * i]];
        dst += 3;
    }
}

/* Source grid line j (bilinear): raw line crop.y + j, every pixel of the crop. */
static void make_full_line(struct q20_rowsrc *s, int j)
{
    int y = s->crop.y + j;
    int off = 1 + (s->crop.x - s->ux0);
    const uint16_t *n = get_line(s, y - 1) + off, *c = get_line(s, y) + off, *so = get_line(s, y + 1) + off;
    const uint8_t (*cfa)[2] = k_cfa[s->raw.order];
    const uint8_t *lr = s->tone->lut[C_R], *lg = s->tone->lut[C_G], *lb = s->tone->lut[C_B];
    uint8_t *dst = s->srow;
    int x, w = s->sw, py = y & 1;

    for (x = 0; x < w; x++) {
        int col = cfa[py][(s->crop.x + x) & 1];
        int ctr = c[x];
        int cross = (n[x] + so[x] + c[x - 1] + c[x + 1] + 2) >> 2;
        int diag = (n[x - 1] + n[x + 1] + so[x - 1] + so[x + 1] + 2) >> 2;
        int horiz = (c[x - 1] + c[x + 1] + 1) >> 1;
        int vert = (n[x] + so[x] + 1) >> 1;
        int r, g, b;

        if (col == C_R) {
            r = ctr; g = cross; b = diag;
        } else if (col == C_B) {
            b = ctr; g = cross; r = diag;
        } else {
            g = ctr;
            /* The other colour of this line is the one left and right of a green. */
            if (cfa[py][((s->crop.x + x) & 1) ^ 1] == C_R) {
                r = horiz; b = vert;
            } else {
                b = horiz; r = vert;
            }
        }
        dst[0] = lr[r];
        dst[1] = lg[g];
        dst[2] = lb[b];
        dst += 3;
    }
}

/* Saturation around the luma of each pixel, on a source line (fewer pixels than the output when it is upscaled). */
static void saturate(uint8_t *d, int n, int sat)
{
    int x;

    for (x = 0; x < n; x++, d += 3) {
        int r = d[0], g = d[1], b = d[2];
        int yv = (77 * r + 150 * g + 29 * b + 128) >> 8;
        d[0] = sat8(yv + (((r - yv) * sat) >> 8));
        d[1] = sat8(yv + (((g - yv) * sat) >> 8));
        d[2] = sat8(yv + (((b - yv) * sat) >> 8));
    }
}

/* Source grid line j, horizontally resampled to the output width; cached in one of two slots. */
static const uint8_t *get_hrow(struct q20_rowsrc *s, int j, int keep)
{
    int slot = s->hrow_tag[0] == j ? 0 : s->hrow_tag[1] == j ? 1 : -1;
    uint8_t *src;
    int x;

    if (slot >= 0)
        return s->hrow[slot];
    slot = s->hrow_tag[0] == keep ? 1 : 0;
    src = s->hcopy ? s->hrow[slot] : s->srow;
    if (s->full) {
        make_full_line(s, j);
        if (s->hcopy)
            memcpy(src, s->srow, (size_t)s->sw * 3);
    } else {
        make_quad_line(s, j, src);
    }
    if (s->tone->sat_q8 != 256)
        saturate(src, s->sw, s->tone->sat_q8);
    if (!s->hcopy) {
        uint8_t *d = s->hrow[slot];
        for (x = 0; x < s->ow; x++) {
            const uint8_t *p = src + 3 * s->xi[x];
            int w = s->xw[x], iw = 256 - w;
            d[0] = (uint8_t)((p[0] * iw + p[3] * w + 128) >> 8);
            d[1] = (uint8_t)((p[1] * iw + p[4] * w + 128) >> 8);
            d[2] = (uint8_t)((p[2] * iw + p[5] * w + 128) >> 8);
            d += 3;
        }
    }
    s->hrow_tag[slot] = j;
    return s->hrow[slot];
}

void q20_rowsrc_free(struct q20_rowsrc *s)
{
    int i;

    if (s == NULL)
        return;
    for (i = 0; i < LINE_CACHE; i++)
        free(s->lines[i]);
    free(s->srow);
    free(s->hrow[0]);
    free(s->hrow[1]);
    free(s->xi);
    free(s->xw);
    free(s->out);
    free(s);
}

int q20_rowsrc_new(struct q20_rowsrc **out, const struct q20_raw *raw, const struct q20_rect *crop,
                   const struct q20_tone *tone, int out_w, int out_h, int quality)
{
    struct q20_rowsrc *s;
    struct q20_rect c = *crop;
    int i;

    *out = NULL;
    if (raw->data == NULL || raw->width < 2 || raw->height < 2 || out_w <= 0 || out_h <= 0 ||
        (unsigned)raw->order > Q20_BAYER_BGGR)
        return -EINVAL;
    /* Whole Bayer cells inside the frame. */
    c.x = clamp_int(c.x, 0, raw->width - 2) & ~1;
    c.y = clamp_int(c.y, 0, raw->height - 2) & ~1;
    c.w = clamp_int(c.w, 2, raw->width - c.x) & ~1;
    c.h = clamp_int(c.h, 2, raw->height - c.y) & ~1;

    s = calloc(1, sizeof(*s));
    if (s == NULL)
        return -ENOMEM;
    s->raw = *raw;
    s->crop = c;
    s->tone = tone;
    /* Preview (quality 0): always the quad demosaic, upscaled when the output is larger than the cell grid (on
     * the rear's binned mode a 960x720 preview comes from 617x463 cells: 4 times less work than the bilinear
     * demosaic, softer). Stills (quality 1): bilinear unless the output is at most half the crop. */
    s->full = quality && (out_w * 2 > c.w + 2 || out_h * 2 > c.h + 2);
    s->sw = s->full ? c.w : c.w / 2;
    s->sh = s->full ? c.h : c.h / 2;
    s->ow = out_w;
    s->oh = out_h;
    s->ux0 = c.x;
    s->un = c.w;
    s->hcopy = s->sw == out_w;
    for (i = 0; i < LINE_CACHE; i++) {
        s->lines[i] = malloc(((size_t)c.w + 2) * sizeof(uint16_t));
        s->line_tag[i] = -1;
    }
    s->srow = malloc((size_t)s->sw * 3 + 6);
    s->hrow[0] = malloc((size_t)(s->hcopy ? s->sw : out_w) * 3 + 6);
    s->hrow[1] = malloc((size_t)(s->hcopy ? s->sw : out_w) * 3 + 6);
    s->hrow_tag[0] = s->hrow_tag[1] = -1;
    s->xi = malloc((size_t)out_w * sizeof(int));
    s->xw = malloc((size_t)out_w);
    s->out = malloc((size_t)out_w * 3);
    for (i = 0; i < LINE_CACHE; i++)
        if (s->lines[i] == NULL)
            goto nomem;
    if (s->srow == NULL || s->hrow[0] == NULL || s->hrow[1] == NULL || s->xi == NULL || s->xw == NULL ||
        s->out == NULL)
        goto nomem;
    /* Output pixel centres mapped onto the source grid. The right sample is never past the last one. */
    for (i = 0; i < out_w; i++) {
        double pos = (i + 0.5) * s->sw / out_w - 0.5;
        int i0, w;
        if (pos < 0.0)
            pos = 0.0;
        i0 = (int)pos;
        if (i0 >= s->sw - 1) {
            i0 = s->sw > 1 ? s->sw - 2 : 0;
            w = s->sw > 1 ? 256 : 0;
        } else {
            w = (int)lrint((pos - i0) * 256.0);
        }
        s->xi[i] = i0;
        s->xw[i] = (uint8_t)(w > 255 ? 255 : w);
    }
    *out = s;
    return 0;
nomem:
    q20_rowsrc_free(s);
    return -ENOMEM;
}

const uint8_t *q20_rowsrc_next(struct q20_rowsrc *s)
{
    double pos;
    int j0, j1, w, x, n;
    const uint8_t *a, *b;
    uint8_t *d = s->out;

    if (s->next >= s->oh)
        return NULL;
    pos = (s->next + 0.5) * s->sh / s->oh - 0.5;
    if (pos < 0.0)
        pos = 0.0;
    j0 = (int)pos;
    if (j0 >= s->sh - 1) {
        j0 = s->sh - 1;
        w = 0;
    } else {
        w = (int)lrint((pos - j0) * 256.0);
    }
    j1 = j0 + 1 < s->sh ? j0 + 1 : j0;
    s->next++;
    a = get_hrow(s, j0, j1);
    n = s->ow * 3;
    if (w == 0 || j1 == j0) {
        memcpy(d, a, (size_t)n);
    } else {
        b = get_hrow(s, j1, j0);
        a = get_hrow(s, j0, j1); /* still cached: j1 went into the other slot */
        if (w > 255)
            w = 255;
        x = 0;
#ifdef Q20_NEON
        {
            uint8x8_t wb = vdup_n_u8((uint8_t)w), wa = vdup_n_u8((uint8_t)(256 - w > 255 ? 255 : 256 - w));
            /* 256 - w fits in a byte only for w >= 1, which holds here. */
            for (; x + 8 <= n; x += 8) {
                uint16x8_t acc = vmull_u8(vld1_u8(a + x), wa);
                acc = vmlal_u8(acc, vld1_u8(b + x), wb);
                vst1_u8(d + x, vrshrn_n_u16(acc, 8));
            }
        }
#endif
        for (; x < n; x++)
            d[x] = (uint8_t)((a[x] * (256 - w) + b[x] * w + 128) >> 8);
    }
    return s->out;
}

/* ------------------------------------------------------------------ writers */

static void write_packed(const struct q20_image *img, int y, const uint8_t *rgb)
{
    uint8_t *d = img->data + (size_t)y * img->stride;
    int x, w = img->width;

    switch (img->kind) {
    case Q20_IMG_RGB888:
        memcpy(d, rgb, (size_t)w * 3);
        return;
    case Q20_IMG_BGRA:
        for (x = 0; x < w; x++, d += 4, rgb += 3) {
            d[0] = rgb[2]; d[1] = rgb[1]; d[2] = rgb[0]; d[3] = 255;
        }
        return;
    case Q20_IMG_RGBA:
    case Q20_IMG_RGBX:
    default:
        x = 0;
#ifdef Q20_NEON
        for (; x + 8 <= w; x += 8, d += 32, rgb += 24) {
            uint8x8x3_t v = vld3_u8(rgb);
            uint8x8x4_t o;
            o.val[0] = v.val[0];
            o.val[1] = v.val[1];
            o.val[2] = v.val[2];
            o.val[3] = vdup_n_u8(255);
            vst4_u8(d, o);
        }
#endif
        for (; x < w; x++, d += 4, rgb += 3) {
            d[0] = rgb[0]; d[1] = rgb[1]; d[2] = rgb[2]; d[3] = 255;
        }
        return;
    }
}

static inline uint8_t luma(const uint8_t *p)
{
    return (uint8_t)((77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8);
}

/* JFIF (full-range BT.601), as the camera's YUV outputs and JPEG use. a: line 2k, b: line 2k+1 or NULL. */
static void write_yuv_pair(const struct q20_image *img, int y, const uint8_t *a, const uint8_t *b)
{
    uint8_t *ya = img->y + (size_t)y * img->ystride;
    uint8_t *yb = b ? ya + img->ystride : NULL;
    uint8_t *cb = img->cb + (size_t)(y / 2) * img->cstride, *cr = img->cr + (size_t)(y / 2) * img->cstride;
    int x, w = img->width, step = img->cstep;

    for (x = 0; x < w; x += 2) {
        int two = x + 1 < w;
        int r, g, bl, n;
        ya[x] = luma(a + 3 * x);
        r = a[3 * x]; g = a[3 * x + 1]; bl = a[3 * x + 2]; n = 1;
        if (two) {
            ya[x + 1] = luma(a + 3 * x + 3);
            r += a[3 * x + 3]; g += a[3 * x + 4]; bl += a[3 * x + 5]; n++;
        }
        if (b) {
            yb[x] = luma(b + 3 * x);
            r += b[3 * x]; g += b[3 * x + 1]; bl += b[3 * x + 2]; n++;
            if (two) {
                yb[x + 1] = luma(b + 3 * x + 3);
                r += b[3 * x + 3]; g += b[3 * x + 4]; bl += b[3 * x + 5]; n++;
            }
        }
        if (n == 4) {
            r = (r + 2) >> 2; g = (g + 2) >> 2; bl = (bl + 2) >> 2;
        } else {
            r /= n; g /= n; bl /= n;
        }
        cb[(x / 2) * step] = sat8((-43 * r - 85 * g + 128 * bl + 32768 + 128) >> 8);
        cr[(x / 2) * step] = sat8((128 * r - 107 * g - 21 * bl + 32768 + 128) >> 8);
    }
}

int q20_isp_render(const struct q20_raw *raw, const struct q20_rect *crop, const struct q20_tone *tone,
                   const struct q20_image *out, int quality)
{
    struct q20_rowsrc *src;
    const uint8_t *line;
    uint8_t *prev = NULL;
    int rc, y;

    if (out->width <= 0 || out->height <= 0)
        return -EINVAL;
    if (out->kind == Q20_IMG_YUV420) {
        if (out->y == NULL || out->cb == NULL || out->cr == NULL || out->cstep < 1 || out->ystride < out->width ||
            out->cstride < (out->width + 1) / 2 * out->cstep - (out->cstep - 1))
            return -EINVAL;
    } else if (out->data == NULL ||
               out->stride < out->width * (out->kind == Q20_IMG_RGB888 ? 3 : 4)) {
        return -EINVAL;
    }
    rc = q20_rowsrc_new(&src, raw, crop, tone, out->width, out->height, quality);
    if (rc < 0)
        return rc;
    if (out->kind == Q20_IMG_YUV420) {
        prev = malloc((size_t)out->width * 3);
        if (prev == NULL) {
            q20_rowsrc_free(src);
            return -ENOMEM;
        }
    }
    for (y = 0; (line = q20_rowsrc_next(src)) != NULL; y++) {
        if (out->kind != Q20_IMG_YUV420) {
            write_packed(out, y, line);
        } else if ((y & 1) == 0) {
            if (y + 1 == out->height)
                write_yuv_pair(out, y, line, NULL);
            else
                memcpy(prev, line, (size_t)out->width * 3);
        } else {
            write_yuv_pair(out, y - 1, prev, line);
        }
    }
    free(prev);
    q20_rowsrc_free(src);
    return 0;
}

/* ------------------------------------------------------------------ statistics */

void q20_isp_stats(const struct q20_raw *raw, int black, int white, const struct q20_rect *focus,
                   struct q20_stats *st)
{
    const uint8_t (*cfa)[2] = k_cfa[raw->order];
    int qw = raw->width / 2, qh = raw->height / 2;
    int stepx = qw / 64 > 0 ? qw / 64 : 1, stepy = qh / 48 > 0 ? qh / 48 : 1;
    int range = white - black > 16 ? white - black : 16;
    double sum[3] = {0, 0, 0}, wsum = 0.0, lsum = 0.0;
    uint32_t good = 0, clipped = 0;
    int i, j, p;

    memset(st, 0, sizeof(*st));
    if (raw->data == NULL || qw < 1 || qh < 1)
        return;
    for (j = stepy / 2; j < qh; j += stepy) {
        for (i = stepx / 2; i < qw; i += stepx) {
            int v[3] = {0, 0, 0}, any_clip = 0;
            for (p = 0; p < 4; p++) {
                int c = cfa[p >> 1][p & 1];
                int raw_v = q20_raw_pixel(raw, 2 * i + (p & 1), 2 * j + (p >> 1));
                if (raw_v >= white - 2)
                    any_clip = 1;
                v[c] += raw_v - black > 0 ? raw_v - black : 0;
            }
            v[C_G] /= 2;
            int l = (v[C_R] + 2 * v[C_G] + v[C_B]) / 4;
            /* Centre half of the frame counts three times. */
            double wgt = (i > qw / 4 && i < qw * 3 / 4 && j > qh / 4 && j < qh * 3 / 4) ? 3.0 : 1.0;
            lsum += wgt * l;
            wsum += wgt;
            st->hist[clamp_int(l * Q20_HIST_BINS / range, 0, Q20_HIST_BINS - 1)]++;
            st->samples++;
            if (any_clip) {
                clipped++;
                continue;
            }
            sum[0] += v[C_R];
            sum[1] += v[C_G];
            sum[2] += v[C_B];
            good++;
        }
    }
    if (good) {
        st->mean[0] = sum[0] / good;
        st->mean[1] = sum[1] / good;
        st->mean[2] = sum[2] / good;
    }
    st->luma = wsum > 0.0 ? lsum / wsum : 0.0;
    st->clipped = st->samples ? (double)clipped / st->samples : 0.0;

    /* Focus measure: absolute differences of horizontally and vertically neighbouring greens (2 apart). */
    {
        struct q20_rect f;
        double dsum = 0.0, gsum = 0.0;
        uint32_t n = 0;
        int x, y, x0, x1, y0, y1, ystep;
        if (focus != NULL && focus->w > 8 && focus->h > 8) {
            f = *focus;
        } else {
            f.x = raw->width / 3;
            f.y = raw->height / 3;
            f.w = raw->width / 3;
            f.h = raw->height / 3;
        }
        x0 = clamp_int(f.x, 0, raw->width - 1);
        y0 = clamp_int(f.y, 0, raw->height - 1);
        x1 = clamp_int(f.x + f.w, x0 + 1, raw->width - 2);
        y1 = clamp_int(f.y + f.h, y0 + 1, raw->height - 2);
        /* At most about 200 lines of the window. */
        ystep = (y1 - y0) / 200 > 1 ? ((y1 - y0) / 200) : 1;
        for (y = y0; y < y1; y += ystep) {
            int gx = cfa[y & 1][x0 & 1] == C_G ? x0 : x0 + 1;
            int prev = q20_raw_pixel(raw, gx, y);
            for (x = gx + 2; x < x1; x += 2) {
                int cur = q20_raw_pixel(raw, x, y);
                int down = q20_raw_pixel(raw, x, y + 2 < raw->height ? y + 2 : y);
                dsum += abs(cur - prev) + abs(cur - down);
                gsum += cur;
                prev = cur;
                n++;
            }
        }
        if (n) {
            double g = gsum / n - black;
            st->contrast = (dsum / n) / (g > 16.0 ? g : 16.0) * 1000.0;
        }
    }
}
