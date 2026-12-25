// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the preview picture of camera.q20. Same picture as the row source of isp.c
 * with quality 0 (one pixel per 2x2 Bayer cell, tone tables, saturation, bilinear resampling), made for speed:
 * it runs for every preview and video frame, on a CPU that also draws the app.
 *
 *   raw line pair -> even and odd pixels of both lines (16 bit)       cells()
 *                 -> one R G B x word per cell through the tables     colour()
 *                 -> saturation around the luma                       saturate()
 *                 -> output width (bilinear, once per source line)    hscale()
 *   two such lines -> output line (bilinear)                          vblend()
 *                 -> RGBA straight into the buffer; YUV 4:2:0 and
 *                    pictures for several buffers from cached lines   put_row()
 *
 * Every step works in whole numbers, and its NEON version gives the same bytes as the plain one;
 * hosttest/test_preview.c checks that on the phone (q20_preview_neon() switches them), and the picture against
 * isp.c's row source on any computer.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define Q20_NEON 1
#endif

#include "isp.h"

enum { C_R, C_G, C_B };

/* Weights of the resampling: 0..128. */
#define W_ONE 128
/* Cells taken through unpacking, tables and saturation at a time: their numbers stay in the first-level cache
 * (16 KiB, with the tables). A multiple of 3, the cells in a word of the QCOM layout. */
#define CHUNK 192

static int use_neon = 1;

void q20_preview_neon(int on)
{
    use_neon = on;
}

static inline int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static inline uint8_t sat8(int v)
{
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* ------------------------------------------------------------------ raw line -> cells */

/*
 * The even and the odd pixels of n cells (2 pixels each) of a raw line, from cell first on. The arrays need 4
 * elements of room beyond n + 2. Returns how many cells were written before the first one asked for (the QCOM
 * layout is read from the start of a word).
 */
static int cells(const struct q20_raw *raw, int y, int first, int n, uint16_t *even, uint16_t *odd)
{
    const uint8_t *line = raw->data + (size_t)y * raw->stride;
    int i;

    if (raw->packing == Q20_RAW10_QCOM) {
        /* 3 cells per 64-bit word: pixel k in bits 10k+9..10k. */
        int skip = first % 3, words = (skip + n + 2) / 3;
        const uint8_t *w = line + (size_t)(first / 3) * 8;
        i = 0;
#ifdef Q20_NEON
        if (use_neon) {
            static const uint8_t ie[8] = {0, 1, 2, 3, 5, 6, 255, 255}, io[8] = {1, 2, 3, 4, 6, 7, 255, 255};
            static const int16_t se[4] = {0, -4, 0, 0}, so[4] = {-2, -6, -2, 0};
            const uint8x8_t xe = vld1_u8(ie), xo = vld1_u8(io);
            const int16x4_t he = vld1_s16(se), ho = vld1_s16(so);
            const uint16x4_t mask = vdup_n_u16(0x3FF);
            for (; i < words; i++, w += 8) {
                uint8x8_t v = vld1_u8(w);
                vst1_u16(even + 3 * i, vand_u16(vshl_u16(vreinterpret_u16_u8(vtbl1_u8(v, xe)), he), mask));
                vst1_u16(odd + 3 * i, vand_u16(vshl_u16(vreinterpret_u16_u8(vtbl1_u8(v, xo)), ho), mask));
            }
        }
#endif
        for (; i < words; i++, w += 8) {
            uint32_t lo = w[0] | w[1] << 8 | w[2] << 16 | (uint32_t)w[3] << 24;
            uint32_t hi = w[4] | w[5] << 8 | w[6] << 16 | (uint32_t)w[7] << 24;
            even[3 * i] = (uint16_t)(lo & 0x3FF);
            odd[3 * i] = (uint16_t)((lo >> 10) & 0x3FF);
            even[3 * i + 1] = (uint16_t)((lo >> 20) & 0x3FF);
            odd[3 * i + 1] = (uint16_t)(((lo >> 30) | (hi << 2)) & 0x3FF);
            even[3 * i + 2] = (uint16_t)((hi >> 8) & 0x3FF);
            odd[3 * i + 2] = (uint16_t)((hi >> 18) & 0x3FF);
        }
        return skip;
    }
    /* The other layouts are not what this phone's driver delivers: pixel by pixel. */
    for (i = 0; i < n; i++) {
        even[i] = (uint16_t)q20_raw_pixel(raw, 2 * (first + i), y);
        odd[i] = (uint16_t)q20_raw_pixel(raw, 2 * (first + i) + 1, y);
    }
    return 0;
}

/* ------------------------------------------------------------------ cells -> R G B x */

struct pick {
    int line[4]; /* 0: the upper line of the cell, 1: the lower one; for R, G, G, B */
    int odd[4];
};

/* Where the colours sit inside a cell. */
static struct pick pick_of(enum q20_bayer order)
{
    /* R, first green, second green, B as y * 2 + x. */
    static const uint8_t at[4][4] = {
        [Q20_BAYER_RGGB] = {0, 1, 2, 3},
        [Q20_BAYER_GRBG] = {1, 0, 3, 2},
        [Q20_BAYER_GBRG] = {2, 0, 3, 1},
        [Q20_BAYER_BGGR] = {3, 1, 2, 0},
    };
    struct pick p;
    int k;

    for (k = 0; k < 4; k++) {
        p.line[k] = at[order][k] >> 1;
        p.odd[k] = at[order][k] & 1;
    }
    return p;
}

/* The tables of the frame: green is looked up by the sum of the two greens. */
struct tables {
    uint8_t r[1024], g[2048], b[1024];
};

static void tables_of(const struct q20_tone *t, struct tables *o)
{
    int i;

    memcpy(o->r, t->lut[C_R], sizeof(o->r));
    memcpy(o->b, t->lut[C_B], sizeof(o->b));
    for (i = 0; i < 2047; i++)
        o->g[i] = t->lut[C_G][(i + 1) >> 1];
    o->g[2047] = o->g[2046];
}

static void colour(const uint16_t *r, const uint16_t *g0, const uint16_t *g1, const uint16_t *b, int n,
                   const struct tables *t, uint8_t *dst)
{
    int i;

    for (i = 0; i < n; i++, dst += 4) {
        uint32_t v = t->r[r[i]] | (uint32_t)t->g[g0[i] + g1[i]] << 8 | (uint32_t)t->b[b[i]] << 16 | 0xFF000000u;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        v = __builtin_bswap32(v);
#endif
        memcpy(dst, &v, 4);
    }
}

/* Saturation in 1/32 around the luma of each pixel. */
static void saturate(uint8_t *d, int n, int sat)
{
    int x = 0;

#ifdef Q20_NEON
    if (use_neon) {
        const uint8x8_t cr = vdup_n_u8(77), cg = vdup_n_u8(150), cb = vdup_n_u8(29);
        for (; x + 8 <= n; x += 8, d += 32) {
            uint8x8x4_t p = vld4_u8(d);
            uint16x8_t l = vmlal_u8(vmlal_u8(vmull_u8(p.val[0], cr), p.val[1], cg), p.val[2], cb);
            uint8x8_t y = vrshrn_n_u16(l, 8);
            int16x8_t ys = vreinterpretq_s16_u16(vmovl_u8(y));
            int c;
            for (c = 0; c < 3; c++) {
                int16x8_t diff = vreinterpretq_s16_u16(vsubl_u8(p.val[c], y));
                p.val[c] = vqmovun_s16(vaddq_s16(ys, vshrq_n_s16(vmulq_n_s16(diff, (int16_t)sat), 5)));
            }
            vst4_u8(d, p);
        }
    }
#endif
    for (; x < n; x++, d += 4) {
        int r = d[0], g = d[1], b = d[2];
        int y = (77 * r + 150 * g + 29 * b + 128) >> 8;
        d[0] = sat8(y + (((r - y) * sat) >> 5));
        d[1] = sat8(y + (((g - y) * sat) >> 5));
        d[2] = sat8(y + (((b - y) * sat) >> 5));
    }
}

/* ------------------------------------------------------------------ resampling */

/* One line of src pixels to n output pixels: at[i] = the left source pixel, w[i] = the weight of the right one. */
static void hscale(const uint8_t *src, const uint16_t *at, const uint8_t *w, int n, uint8_t *d)
{
    int x = 0;

#ifdef Q20_NEON
    if (use_neon) {
        const uint8x8_t one = vdup_n_u8(W_ONE);
        for (; x + 4 <= n; x += 4, d += 16) {
            uint32x2x2_t a = vtrn_u32(vreinterpret_u32_u8(vld1_u8(src + 4 * at[x])),
                                      vreinterpret_u32_u8(vld1_u8(src + 4 * at[x + 1])));
            uint32x2x2_t b = vtrn_u32(vreinterpret_u32_u8(vld1_u8(src + 4 * at[x + 2])),
                                      vreinterpret_u32_u8(vld1_u8(src + 4 * at[x + 3])));
            uint32_t four;
            uint8x8_t ws, wa, wb;
            uint16x4x2_t wz;
            uint16x8_t qa, qb;
            memcpy(&four, w + x, 4);
            ws = vreinterpret_u8_u32(vdup_n_u32(four));
            ws = vzip_u8(ws, ws).val[0];                                         /* 0 0 1 1 2 2 3 3 */
            wz = vzip_u16(vreinterpret_u16_u8(ws), vreinterpret_u16_u8(ws));     /* 0000 1111 | 2222 3333 */
            wa = vreinterpret_u8_u16(wz.val[0]);
            wb = vreinterpret_u8_u16(wz.val[1]);
            qa = vmull_u8(vreinterpret_u8_u32(a.val[0]), vsub_u8(one, wa));
            qa = vmlal_u8(qa, vreinterpret_u8_u32(a.val[1]), wa);
            qb = vmull_u8(vreinterpret_u8_u32(b.val[0]), vsub_u8(one, wb));
            qb = vmlal_u8(qb, vreinterpret_u8_u32(b.val[1]), wb);
            vst1q_u8(d, vcombine_u8(vrshrn_n_u16(qa, 7), vrshrn_n_u16(qb, 7)));
        }
    }
#endif
    for (; x < n; x++, d += 4) {
        const uint8_t *p = src + 4 * at[x];
        int v = w[x], u = W_ONE - v, c;
        for (c = 0; c < 4; c++)
            d[c] = (uint8_t)((p[c] * u + p[c + 4] * v + W_ONE / 2) >> 7);
    }
}

/* bytes of line a and line b, weight w (0..128) for b. */
static void vblend(const uint8_t *a, const uint8_t *b, int w, int bytes, uint8_t *d)
{
    int x = 0, u = W_ONE - w;

    if (w == 0) {
        memcpy(d, a, (size_t)bytes);
        return;
    }
#ifdef Q20_NEON
    if (use_neon) {
        const uint8x8_t wa = vdup_n_u8((uint8_t)u), wb = vdup_n_u8((uint8_t)w);
        for (; x + 16 <= bytes; x += 16) {
            uint8x16_t va = vld1q_u8(a + x), vb = vld1q_u8(b + x);
            uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(va), wa), vget_low_u8(vb), wb);
            uint16x8_t hi = vmlal_u8(vmull_u8(vget_high_u8(va), wa), vget_high_u8(vb), wb);
            vst1q_u8(d + x, vcombine_u8(vrshrn_n_u16(lo, 7), vrshrn_n_u16(hi, 7)));
        }
    }
#endif
    for (; x < bytes; x++)
        d[x] = (uint8_t)((a[x] * u + b[x] * w + W_ONE / 2) >> 7);
}

/* ------------------------------------------------------------------ output formats */

static inline uint8_t luma(const uint8_t *p)
{
    return (uint8_t)((77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8);
}

/* JFIF (full-range BT.601), as isp.c writes it. a: line 2k, b: line 2k + 1 or NULL. */
static void yuv_rows(const struct q20_image *img, int y, const uint8_t *a, const uint8_t *b)
{
    uint8_t *ya = img->y + (size_t)y * img->ystride, *yb = b ? ya + img->ystride : NULL;
    uint8_t *cb = img->cb + (size_t)(y / 2) * img->cstride, *cr = img->cr + (size_t)(y / 2) * img->cstride;
    int x = 0, w = img->width, step = img->cstep;

#ifdef Q20_NEON
    /* Planar, or interleaved with Cr first (cb = cr + 1) or Cb first (cr = cb + 1). */
    if (use_neon && b != NULL && (step == 1 || (step == 2 && (cb == cr + 1 || cr == cb + 1)))) {
        const uint8x8_t kr = vdup_n_u8(77), kg = vdup_n_u8(150), kb = vdup_n_u8(29);
        const int16x8_t half = vdupq_n_s16(128);
        for (; x + 16 <= w; x += 16) {
            uint16x4_t sum[3][2];
            uint8x8_t vcb, vcr;
            int16x8_t r, g, bl, u, v;
            int k, c;
            for (k = 0; k < 2; k++) {
                uint8x8x4_t p = vld4_u8(a + 4 * (x + 8 * k)), q = vld4_u8(b + 4 * (x + 8 * k));
                vst1_u8(ya + x + 8 * k,
                        vrshrn_n_u16(vmlal_u8(vmlal_u8(vmull_u8(p.val[0], kr), p.val[1], kg), p.val[2], kb), 8));
                vst1_u8(yb + x + 8 * k,
                        vrshrn_n_u16(vmlal_u8(vmlal_u8(vmull_u8(q.val[0], kr), q.val[1], kg), q.val[2], kb), 8));
                for (c = 0; c < 3; c++)
                    sum[c][k] = vrshr_n_u16(vpadal_u8(vpaddl_u8(p.val[c]), q.val[c]), 2);
            }
            r = vreinterpretq_s16_u16(vcombine_u16(sum[0][0], sum[0][1]));
            g = vreinterpretq_s16_u16(vcombine_u16(sum[1][0], sum[1][1]));
            bl = vreinterpretq_s16_u16(vcombine_u16(sum[2][0], sum[2][1]));
            u = vmlsq_n_s16(vmlsq_n_s16(vshlq_n_s16(bl, 7), r, 43), g, 85);
            v = vmlsq_n_s16(vmlsq_n_s16(vshlq_n_s16(r, 7), g, 107), bl, 21);
            vcb = vqmovun_s16(vaddq_s16(vrshrq_n_s16(u, 8), half));
            vcr = vqmovun_s16(vaddq_s16(vrshrq_n_s16(v, 8), half));
            if (step == 1) {
                vst1_u8(cb + x / 2, vcb);
                vst1_u8(cr + x / 2, vcr);
            } else {
                uint8x8x2_t o;
                o.val[0] = cr < cb ? vcr : vcb;
                o.val[1] = cr < cb ? vcb : vcr;
                vst2_u8((cr < cb ? cr : cb) + x, o);
            }
        }
    }
#endif
    for (; x < w; x += 2) {
        int two = x + 1 < w, r, g, bl, n = 1;
        ya[x] = luma(a + 4 * x);
        r = a[4 * x]; g = a[4 * x + 1]; bl = a[4 * x + 2];
        if (two) {
            ya[x + 1] = luma(a + 4 * x + 4);
            r += a[4 * x + 4]; g += a[4 * x + 5]; bl += a[4 * x + 6]; n++;
        }
        if (b) {
            yb[x] = luma(b + 4 * x);
            r += b[4 * x]; g += b[4 * x + 1]; bl += b[4 * x + 2]; n++;
            if (two) {
                yb[x + 1] = luma(b + 4 * x + 4);
                r += b[4 * x + 4]; g += b[4 * x + 5]; bl += b[4 * x + 6]; n++;
            }
        }
        if (n == 4) {
            r = (r + 2) >> 2; g = (g + 2) >> 2; bl = (bl + 2) >> 2;
        } else {
            r /= n; g /= n; bl /= n;
        }
        cb[(x / 2) * step] = sat8(((128 * bl - 43 * r - 85 * g + 128) >> 8) + 128);
        cr[(x / 2) * step] = sat8(((128 * r - 107 * g - 21 * bl + 128) >> 8) + 128);
    }
}

/* Line y of the picture, R G B x in row[y & 1] (row[0] still holds the line before an odd one), into img. */
static void put_row(const struct q20_image *img, int y, uint8_t *const row[2])
{
    const uint8_t *s = row[y & 1];
    uint8_t *d;
    int x;

    if (img->kind == Q20_IMG_YUV420) {
        if (y & 1)
            yuv_rows(img, y - 1, row[0], row[1]);
        else if (y + 1 == img->height)
            yuv_rows(img, y, row[0], NULL);
        return;
    }
    d = img->data + (size_t)y * img->stride;
    if (img->kind == Q20_IMG_RGBA || img->kind == Q20_IMG_RGBX) {
        memcpy(d, s, (size_t)img->width * 4);
    } else if (img->kind == Q20_IMG_RGB888) {
        for (x = 0; x < img->width; x++, d += 3, s += 4) {
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
        }
    } else { /* Q20_IMG_BGRA */
        for (x = 0; x < img->width; x++, d += 4, s += 4) {
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255;
        }
    }
}

/* ------------------------------------------------------------------ the picture */

struct work {
    const struct q20_raw *raw;
    struct q20_rect cell;       /* the crop in cells */
    struct pick pick;
    struct tables tables;
    int sat;                    /* 1/32; 32 = as it is */
    int ow;
    uint16_t px[2][2][CHUNK + 8]; /* [line of the cell][odd] */
    uint8_t *narrow;            /* one source line, R G B x, one pixel of margin */
    uint8_t *wide[2];           /* two source lines at the output width */
    int tag[2];
    uint16_t *at;
    uint8_t *w;
};

/* Source line j at the output width; the other slot keeps line keep. */
static const uint8_t *source_line(struct work *k, int j, int keep)
{
    int slot = k->tag[0] == j ? 0 : k->tag[1] == j ? 1 : -1;
    int x, n = k->cell.w, copy = n == k->ow;
    uint8_t *dst;

    if (slot >= 0)
        return k->wide[slot];
    slot = k->tag[0] == keep ? 1 : 0;
    dst = copy ? k->wide[slot] : k->narrow;
    for (x = 0; x < n; x += CHUNK) {
        int y = 2 * (k->cell.y + j), m = n - x < CHUNK ? n - x : CHUNK, skip, i;
        const uint16_t *c[4];
        skip = cells(k->raw, y, k->cell.x + x, m, k->px[0][0], k->px[0][1]);
        cells(k->raw, y + 1, k->cell.x + x, m, k->px[1][0], k->px[1][1]);
        for (i = 0; i < 4; i++)
            c[i] = k->px[k->pick.line[i]][k->pick.odd[i]] + skip;
        colour(c[0], c[1], c[2], c[3], m, &k->tables, dst + 4 * x);
        if (k->sat != 32)
            saturate(dst + 4 * x, m, k->sat);
    }
    if (!copy) {
        memcpy(dst + 4 * n, dst + 4 * (n - 1), 4);
        hscale(dst, k->at, k->w, k->ow, k->wide[slot]);
    }
    k->tag[slot] = j;
    return k->wide[slot];
}

/* Output sample i of out on a source of n: the left (upper) source sample and the weight of the next one. */
static int sample(int i, int out, int n, int *w)
{
    /* Pixel centres: (i + 0.5) * n / out - 0.5, in 1/256. */
    int64_t pos = (((int64_t)2 * i + 1) * n * 128) / out - 128;
    int at;

    if (pos < 0)
        pos = 0;
    at = (int)(pos >> 8);
    if (at >= n - 1) {
        *w = 0;
        return n - 1;
    }
    *w = ((int)(pos & 255) + 1) >> 1;
    return at;
}

int q20_preview_render(const struct q20_raw *raw, const struct q20_rect *crop, const struct q20_tone *tone,
                       const struct q20_image *out, int n)
{
    struct work k;
    struct q20_rect c = *crop;
    uint8_t *mem, *p, *row[2];
    size_t cell, wide;
    int i, y, direct = n == 1 && (out->kind == Q20_IMG_RGBA || out->kind == Q20_IMG_RGBX);

    if (raw->data == NULL || raw->width < 2 || raw->height < 2 || (unsigned)raw->order > Q20_BAYER_BGGR || n < 1)
        return -EINVAL;
    for (i = 0; i < n; i++)
        if (q20_isp_check(&out[i]) < 0 || out[i].width != out->width || out[i].height != out->height)
            return -EINVAL;
    /* Whole Bayer cells inside the frame, as the row source cuts them. */
    c.x = clamp_int(c.x, 0, raw->width - 2) & ~1;
    c.y = clamp_int(c.y, 0, raw->height - 2) & ~1;
    c.w = clamp_int(c.w, 2, raw->width - c.x) & ~1;
    c.h = clamp_int(c.h, 2, raw->height - c.y) & ~1;

    memset(&k, 0, sizeof(k));
    k.raw = raw;
    k.cell.x = c.x / 2;
    k.cell.y = c.y / 2;
    k.cell.w = c.w / 2;
    k.cell.h = c.h / 2;
    k.pick = pick_of(raw->order);
    k.ow = out->width;
    k.sat = clamp_int((tone->sat_q8 + 4) >> 3, 0, 96);
    k.tag[0] = k.tag[1] = -1;
    tables_of(tone, &k.tables);

    /* One block: a source line, two wide lines, two output lines, the map; each 16-byte aligned. */
    cell = (((size_t)k.cell.w + 2) * 4 + 15) & ~(size_t)15;
    wide = (((size_t)(k.ow > k.cell.w ? k.ow : k.cell.w) + 2) * 4 + 15) & ~(size_t)15;
    mem = malloc(cell + 4 * wide + (size_t)k.ow * 3 + 64);
    if (mem == NULL)
        return -ENOMEM;
    p = (uint8_t *)(((uintptr_t)mem + 15) & ~(uintptr_t)15);
    k.narrow = p;
    p += cell;
    for (i = 0; i < 2; i++, p += wide)
        k.wide[i] = p;
    for (i = 0; i < 2; i++, p += wide)
        row[i] = p;
    k.at = (uint16_t *)(void *)p;
    k.w = p + (size_t)k.ow * 2;
    for (i = 0; i < k.ow; i++) {
        int w;
        k.at[i] = (uint16_t)sample(i, k.ow, k.cell.w, &w);
        k.w[i] = (uint8_t)w;
    }

    for (y = 0; y < out->height; y++) {
        int w, j = sample(y, out->height, k.cell.h, &w), next = w ? j + 1 : j;
        const uint8_t *a = source_line(&k, j, next), *b = w ? source_line(&k, next, j) : a;
        uint8_t *d = direct ? out->data + (size_t)y * out->stride : row[y & 1];

        vblend(a, b, w, k.ow * 4, d);
        for (i = 0; i < n && !direct; i++)
            put_row(&out[i], y, row);
    }
    free(mem);
    return 0;
}

/* ------------------------------------------------------------------ focus measure */

/* Greens of a line that are counted or left out together. */
#define FOCUS_BLOCK 8
/* A green at this level is as good as burnt out (10-bit). */
#define FOCUS_BURNT 1000

/* The squares of the differences of n greens to the one before and to the one of the other line; their sum; whether one
 * of them is burnt out. */
static uint32_t focus_block(const uint16_t *a, const uint16_t *b, int n, uint32_t *sum, uint8_t *burnt)
{
    uint32_t d = 0, s = 0;
    int i, top = 0;

    for (i = 0; i < n; i++) {
        int x = a[i] - a[i - 1], y = a[i] - b[i];
        d += (uint32_t)(x * x + y * y);
        s += a[i];
        top = a[i] > top ? a[i] : top;
        top = b[i] > top ? b[i] : top;
    }
    *sum = s;
    *burnt = top >= FOCUS_BURNT;
    return d;
}

#ifdef Q20_NEON
static uint32_t focus_block_neon(const uint16_t *a, const uint16_t *b, uint32_t *sum, uint8_t *burnt)
{
    uint16x8_t v = vld1q_u16(a), u = vld1q_u16(b), x = vabdq_u16(v, vld1q_u16(a - 1)), y = vabdq_u16(v, u);
    uint16x8_t m = vmaxq_u16(v, u);
    uint32x4_t d = vmull_u16(vget_low_u16(x), vget_low_u16(x)), s = vpaddlq_u16(v);
    uint32x2_t both;
    uint16x4_t top = vpmax_u16(vget_low_u16(m), vget_high_u16(m));

    d = vmlal_u16(d, vget_high_u16(x), vget_high_u16(x));
    d = vmlal_u16(d, vget_low_u16(y), vget_low_u16(y));
    d = vmlal_u16(d, vget_high_u16(y), vget_high_u16(y));
    both = vpadd_u32(vadd_u32(vget_low_u32(d), vget_high_u32(d)), vadd_u32(vget_low_u32(s), vget_high_u32(s)));
    top = vpmax_u16(top, top);
    top = vpmax_u16(top, top);
    *sum = vget_lane_u32(both, 1);
    *burnt = vget_lane_u16(top, 0) >= FOCUS_BURNT;
    return vget_lane_u32(both, 0);
}
#endif

double q20_preview_contrast(const struct q20_raw *raw, int black, struct q20_rect f)
{
    static const uint8_t green_first[4] = {
        [Q20_BAYER_RGGB] = 0, [Q20_BAYER_GRBG] = 1, [Q20_BAYER_GBRG] = 1, [Q20_BAYER_BGGR] = 0};
    int x0 = clamp_int(f.x, 0, raw->width - 1), y0 = clamp_int(f.y, 0, raw->height - 1);
    int x1 = clamp_int(f.x + f.w, x0 + 1, raw->width - 2), y1 = clamp_int(f.y + f.h, y0 + 1, raw->height - 2);
    /* At most about 200 lines of the window. */
    int step = (y1 - y0) / 200 > 1 ? (y1 - y0) / 200 : 1;
    size_t room = ((size_t)(x1 - x0) / 2 + 12) * sizeof(uint16_t), blocks = (size_t)(x1 - x0) / (2 * FOCUS_BLOCK) + 2;
    uint32_t *part = malloc(blocks * (2 * sizeof(uint32_t) + 1) + 4 * room), *level;
    uint16_t *mem;
    uint8_t *burnt;
    uint64_t diff = 0, sum = 0;
    uint32_t n = 0;
    double g;
    int y;

    if (part == NULL)
        return 0.0;
    level = part + blocks;
    mem = (uint16_t *)(void *)(level + blocks);
    burnt = (uint8_t *)mem + 4 * room;
    for (y = y0; y < y1; y += step) {
        /* The greens of the line are its even or its odd pixels. */
        int odd = (green_first[raw->order] ^ (y & 1)) ? 0 : 1;
        int gx = (x0 & 1) == odd ? x0 : x0 + 1, count = (x1 - gx + 1) / 2, last = (count - 2) / FOCUS_BLOCK, k, skip;
        uint16_t *cur[2] = {mem, mem + room / 2}, *low[2] = {mem + room, mem + room / 2 * 3};
        const uint16_t *a, *b;
        if (count < 2)
            continue;
        skip = cells(raw, y, gx / 2, count, cur[0], cur[1]);
        cells(raw, y + 2 < raw->height ? y + 2 : y, gx / 2, count, low[0], low[1]);
        a = cur[odd] + skip;
        b = low[odd] + skip;
        for (k = 0; k <= last; k++) {
            int i = 1 + k * FOCUS_BLOCK, many = k < last ? FOCUS_BLOCK : count - i;
#ifdef Q20_NEON
            if (use_neon && many == FOCUS_BLOCK) {
                part[k] = focus_block_neon(a + i, b + i, &level[k], &burnt[k]);
                continue;
            }
#endif
            part[k] = focus_block(a + i, b + i, many, &level[k], &burnt[k]);
        }
        /* The edge of a burnt-out spot is a sharp one at any focus, so what touches such a spot does not count. */
        for (k = 0; k <= last; k++) {
            if (burnt[k] || (k > 0 && burnt[k - 1]) || (k < last && burnt[k + 1]))
                continue;
            diff += part[k];
            sum += level[k];
            n += (uint32_t)(k < last ? FOCUS_BLOCK : count - 1 - k * FOCUS_BLOCK);
        }
    }
    free(part);
    if (n == 0)
        return 0.0;
    g = (double)sum / n - black;
    g = g > 16.0 ? g : 16.0;
    return (double)diff / n / (g * g) * 1000.0;
}
