// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * A stand-in for the test kernel's capture driver, behind the system-call table of v4l2.h (struct q20_sys), for
 * the host tests of camera.q20. It follows the driver's contract as the kernel side wrote it down: QUERYCAP card
 * "q20-rear"/"q20-front", one 10-bit Bayer format, QCOM-packed by default (6 pixels per 64-bit word, lines padded
 * to 16 bytes) or MIPI RAW10 (fake_cam.fourcc; the order is in the fourcc), discrete sizes with one frame
 * interval each, MMAP buffers (2..6, at least 2 queued before STREAMON), the first 3 frames after STREAMON not
 * delivered, sequence numbers with gaps for dropped frames, CLOCK_MONOTONIC timestamps at the start of readout,
 * EXPOSURE in microseconds clamped to the mode, or to 250 ms with EXPOSURE_AUTO_PRIORITY at 1 (a frame is then as
 * long as its exposure needs; kernel patch 0159), GAIN in 1/256 clamped to the node's range, FOCUS_ABSOLUTE, a
 * colour-bar test pattern. Exposure and gain reach the frames two frames after they are written; the lens sets off at
 * once and is there 8 ms later: a frame whose texture was exposed meanwhile shows it blurred.
 *
 * Frames are made in real time (one per frame interval) from a synthetic scene: six colour patches, a grey
 * background and a fine texture in the centre whose contrast falls off with the distance of the lens from its
 * best position, all lit by an illuminant with its own colour and brightness, scaled by exposure and gain.
 * Faults can be injected (STREAMON failing, a stall, no memory for large buffers).
 */
#pragma once

#include <stdint.h>

#include "v4l2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The layouts and orders the driver may report (fourccs of v4l2.c). */
#define FAKE_FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define FAKE_FMT_QBGGR10 FAKE_FOURCC('Q', 'B', '1', '0')
#define FAKE_FMT_QGBRG10 FAKE_FOURCC('Q', 'G', '1', '0')
#define FAKE_FMT_QGRBG10 FAKE_FOURCC('Q', 'g', '1', '0')
#define FAKE_FMT_QRGGB10 FAKE_FOURCC('Q', 'R', '1', '0')
#define FAKE_FMT_SBGGR10P FAKE_FOURCC('p', 'B', 'A', 'A')
#define FAKE_FMT_SGBRG10P FAKE_FOURCC('p', 'G', 'A', 'A')
#define FAKE_FMT_SGRBG10P FAKE_FOURCC('p', 'g', 'A', 'A')
#define FAKE_FMT_SRGGB10P FAKE_FOURCC('p', 'R', 'A', 'A')

struct fake_mode {
    int w, h;
    int64_t frame_ns;
    int exp_max_us;
    int above, rows;        /* sensor rows of the picture: how many above the quick mode's, and how many of them there are */
};

struct fake_cam {
    /* What the node is. */
    const char *card;
    int index;              /* /dev/video<index> */
    uint32_t fourcc;        /* FAKE_FMT_*: layout and Bayer order (rear QG10, front Qg10 after a reset) */
    int nmodes;
    struct fake_mode modes[4];
    int gain_min, gain_max;
    int has_focus, focus_max, focus_def;
    int black;
    int no_stretch;         /* 1: a kernel without EXPOSURE_AUTO_PRIORITY (before patch 0159) */
    int line_ns;            /* exposures are kept in whole lines of this length, as in the driver (0: to the us) */
    /* The scene. */
    float illum[3];         /* illuminant colour */
    float light;            /* scene brightness */
    int best_focus;         /* lens position at which the texture is sharp */
    int flat;               /* 1: no texture at all (nothing to focus on) */
    /* Faults. */
    int streamon_eio;       /* STREAMON fails with EIO this many times */
    int streamon_busy;      /* STREAMON fails with EBUSY this many times */
    int stall_after;        /* after this many delivered frames, one buffer comes back flagged (0: never) */
    int stall_forever;      /* every STREAMON stalls again */
    long memory;            /* REQBUFS fails with ENOMEM above this many bytes (0: no limit) */
    int make_ms;            /* making a frame takes at least this long (a slow driver or a starved thread) */
    /* Counters the tests read. */
    int streamons, streamoffs, delivered, s_ctrls, focus_writes;
    int exp_us, gain, focus, pattern;   /* last written */
    int stretch;            /* EXPOSURE_AUTO_PRIORITY, last written */
    int exp_us_max;         /* longest exposure of a stream since the reset */
    int mode;               /* current format */
    int streaming;
};

/* The table to hand to the HAL (open, ioctl, mmap, munmap, poll, close). */
extern const struct q20_sys fake_sys;

/* Resets the driver to two nodes: rear (S5K3H7-like: QCOM-packed GRBG, 1640x926@60, 3280x2464@24, 3280x1852@30,
 * and, last, the OV8835's 1640x1232@30, which nmodes = 3 takes away; gain 1x..16x, lens 0..744) as /dev/video0 and front (A2030-like: QCOM-packed GRBG, 1612x1208@29.8, gain
 * 1.4375x..14.375x, fixed focus) as /dev/video1. rear_present/front_present 0 removes a node. Returns the two (NULL when absent). */
void fake_reset(int rear_present, int front_present, struct fake_cam **rear, struct fake_cam **front);

/* The colour of a scene patch under white light, for the colour checks: 0 red, 1 green, 2 blue, 3 white,
 * 4 grey, 5 black; and where it lies (fractions of the frame). */
void fake_patch(int patch, float rgb[3], float *x0, float *y0, float *x1, float *y1);

#ifdef __cplusplus
}
#endif
