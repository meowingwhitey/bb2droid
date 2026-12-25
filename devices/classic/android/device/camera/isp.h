// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the software image pipeline of camera.q20. The sensors deliver raw Bayer frames
 * (no ISP on this path: the kernel writes what the CSI receiver gets). This unit turns such a frame into the
 * pictures the camera clients asked for:
 *
 *   raw Bayer (8 bit, MIPI RAW10 packed, QCOM-packed 10 bit (6 pixels per 64-bit word), or 10 bit in 16-bit
 *   words)
 *     -> black level, white balance and digital gain, sRGB tone curve: one 1024-entry table per colour
 *     -> demosaic: "quad" (each 2x2 Bayer cell gives one RGB pixel, half resolution, cheap) for preview
 *        (preview.c: a loop of its own, made for speed), bilinear (every pixel, full resolution) when the
 *        output is larger than half the crop
 *     -> bilinear resampling to the output size, crop for zoom and aspect ratio
 *     -> RGBA/RGBX/BGRA 8888, RGB 888, or YUV 4:2:0 (planar or semi-planar, any plane order)
 *   and the statistics the 3A loop needs (mean colour, luma histogram, clipped share, focus contrast).
 *
 * Plain C with fixed-point inner loops; the hot loops have NEON versions where the compiler cannot do as
 * well. No Android header: the host test builds it on a computer.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Colour of the top-left pixel of the Bayer pattern, then the one to its right. */
enum q20_bayer {
    Q20_BAYER_RGGB,
    Q20_BAYER_GRBG,
    Q20_BAYER_GBRG,
    Q20_BAYER_BGGR,
};

enum q20_packing {
    Q20_RAW8,        /* one byte per pixel */
    Q20_RAW10_MIPI,  /* 4 pixels in 5 bytes: 4 high bytes, then the 2 low bits of each (MIPI CSI-2 RAW10) */
    Q20_RAW10_16,    /* one 16-bit little-endian word per pixel, value 0..1023 */
    Q20_RAW10_QCOM,  /* 6 pixels per little-endian 64-bit word, pixel k in bits 10k+9..10k (the VFE's packing) */
};

/* One raw frame. */
struct q20_raw {
    const uint8_t *data;
    int width, height; /* pixels */
    int stride;        /* bytes from one line to the next */
    enum q20_bayer order;
    enum q20_packing packing;
};

/* A rectangle in raw pixel coordinates. */
struct q20_rect {
    int x, y, w, h;
};

/* The colour settings of one frame, made into tables by q20_tone_build(). */
struct q20_tone {
    int black;         /* black level, 10-bit scale */
    int white;         /* saturation level, 10-bit scale (1023) */
    float gain[3];     /* R, G, B: white balance gains times digital gain */
    float saturation;  /* 1.0 = as demosaiced; applied when writing YUV and RGB */
    /* Filled by q20_tone_build(): raw 10-bit value -> 8-bit sRGB per colour. */
    uint8_t lut[3][1024];
    int sat_q8;        /* saturation in 1/256 */
};

void q20_tone_build(struct q20_tone *tone);

enum q20_img_kind {
    Q20_IMG_RGBA,   /* bytes R G B A */
    Q20_IMG_RGBX,   /* bytes R G B x (x written 255) */
    Q20_IMG_BGRA,   /* bytes B G R A */
    Q20_IMG_RGB888, /* bytes R G B */
    Q20_IMG_YUV420, /* Y plane, Cb and Cr subsampled 2x2: planar (cstep 1) or interleaved (cstep 2) */
};

/* An output picture in memory the caller owns. */
struct q20_image {
    enum q20_img_kind kind;
    int width, height;
    uint8_t *data;              /* packed kinds */
    int stride;                 /* packed kinds: bytes per line */
    uint8_t *y, *cb, *cr;       /* YUV420 */
    int ystride, cstride, cstep;
};

/*
 * Row source: produces the output picture one RGB888 line at a time, top to bottom. Used for every output
 * (the JPEG encoder pulls lines straight from it, so no full-size intermediate picture exists).
 *   crop: the part of the raw frame to show; x, y are made even, w, h at least 2 (whole Bayer cells)
 *   out_w, out_h: output size (> 0)
 *   quality: 0 always uses the quad demosaic, upscaled when needed (preview: cheap, a little soft),
 *            1 uses the bilinear demosaic unless the output is at most half the crop (stills)
 */
struct q20_rowsrc;
int q20_rowsrc_new(struct q20_rowsrc **out, const struct q20_raw *raw, const struct q20_rect *crop,
                   const struct q20_tone *tone, int out_w, int out_h, int quality);
/* The next output line (out_w RGB triplets), valid until the next call; NULL after the last line. */
const uint8_t *q20_rowsrc_next(struct q20_rowsrc *src);
void q20_rowsrc_free(struct q20_rowsrc *src);

/* 0 when out has a size, its pointers and wide enough lines, -EINVAL otherwise. */
int q20_isp_check(const struct q20_image *out);

/* Renders a whole output picture. 0, or a negative errno (-EINVAL for a bad image, -ENOMEM). Quality 0 goes
 * through q20_preview_render(). */
int q20_isp_render(const struct q20_raw *raw, const struct q20_rect *crop, const struct q20_tone *tone,
                   const struct q20_image *out, int quality);

/*
 * preview.c: the picture of quality 0 for the preview and video frames, within 3 levels of what the row source
 * makes with quality 0. It goes into n images of one size (the preview, and the same picture for the app or for
 * the video encoder) for little more than one costs. 0 or a negative errno, as q20_isp_render().
 */
int q20_preview_render(const struct q20_raw *raw, const struct q20_rect *crop, const struct q20_tone *tone,
                       const struct q20_image *out, int n);
/* The focus measure of q20_isp_stats() in the window f (raw coordinates); 0 where all of it is burnt out. */
double q20_preview_contrast(const struct q20_raw *raw, int black, struct q20_rect f);
/* For the test: 0 runs the plain loops where the NEON ones are built in, 1 (the start) the NEON ones. */
void q20_preview_neon(int on);

/* Statistics of one raw frame. Means are linear, black level removed, on the 10-bit scale. */
#define Q20_HIST_BINS 64
struct q20_stats {
    double mean[3];         /* R, G, B over cells that are not clipped */
    double luma;            /* centre-weighted mean of (R + 2G + B) / 4, clipped cells included */
    double clipped;         /* share of sampled cells with a clipped channel, 0..1 */
    uint32_t hist[Q20_HIST_BINS]; /* luma of the sampled cells, linear, 0..white-black */
    uint32_t samples;
    double contrast;        /* focus measure in the focus window: the mean square of the green differences over the
                             * square of the mean green, x 1000 (blur wipes out the edge of an object in the squares,
                             * in the plain differences it only wipes out texture) */
};

/*
 * focus: window for the focus measure in raw coordinates (NULL: the centre third).
 * Reads a sparse grid of Bayer cells (about 4000) and every green pair in the focus window.
 */
void q20_isp_stats(const struct q20_raw *raw, int black, int white, const struct q20_rect *focus,
                   struct q20_stats *st);

/* Value of one raw pixel (0..1023 for 10-bit packings, 0..255 << 2 for RAW8). For tests and diagnostics. */
int q20_raw_pixel(const struct q20_raw *raw, int x, int y);

#ifdef __cplusplus
}
#endif
