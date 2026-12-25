// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the V4L2 capture side of camera.q20.
 *
 * The test kernel's capture driver (boot words q20_cam=v4l2) offers one node per sensor:
 *   QUERYCAP.card "q20-rear"  S5K3H7 or OV8835, 8 MP, DRV201 lens   QUERYCAP.card "q20-front"  A2030 (MT9D015), 2 MP
 * single-planar capture, MMAP buffers only (2..6, at least 2 queued before STREAMON, the hardware keeps two),
 * one format per node, 10-bit Bayer, the fourcc carrying the order: QCOM-packed from the PIX0/VFE path (the
 * default: 'QR10' 'Qg10' 'QG10' 'QB10', 6 pixels per 64-bit word, lines padded to 16 bytes) or MIPI RAW10 from
 * an RDI path ('pRAA' 'pgAA' 'pGAA' 'pBAA'); the line stride is the driver's bytesperline,
 * discrete sizes with one frame interval each, controls EXPOSURE (microseconds), GAIN (1/256 x),
 * EXPOSURE_AUTO_PRIORITY (1: an exposure longer than the mode's frame makes the frame longer; a driver without
 * it, the kernels before patch 0159, clamps the exposure to the frame),
 * FOCUS_ABSOLUTE (lens DAC code, rear), a colour-bar test pattern and two read-only values (line time, lines
 * per frame). Timestamps are CLOCK_MONOTONIC at the start of readout. The first 3 frames after STREAMON are
 * not delivered. Only one camera can be powered; closing the owning handle powers it down at once.
 * Everything that can differ is read from the driver at run time (the numbers in the notes are this build's).
 *
 * All system calls go through struct q20_sys, so that the host test can put a fake driver behind them.
 */
#pragma once

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "isp.h"

#ifdef __cplusplus
extern "C" {
#endif

struct q20_sys {
    int (*open)(const char *path, int flags);
    int (*close)(int fd);
    int (*ioctl)(int fd, unsigned long request, void *arg);
    void *(*mmap)(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
    int (*munmap)(void *addr, size_t length);
    int (*poll)(struct pollfd *fds, nfds_t nfds, int timeout_ms);
};

/* The real system calls. */
extern const struct q20_sys q20_sys_libc;

#define Q20_CARD_REAR "q20-rear"
#define Q20_CARD_FRONT "q20-front"
#define Q20_MAX_MODES 8
#define Q20_MAX_BUFFERS 6

/* Private controls of the capture driver. */
#define Q20_CID_TEST_PATTERN 0x00981f00
#define Q20_CID_LINE_TIME_NS 0x00981f01
#define Q20_CID_FRAME_LINES 0x00981f02
#define Q20_CID_SENSOR_ID 0x00981f03

struct q20_mode {
    int width, height;
    int64_t frame_ns;  /* frame interval of the mode (a long exposure can make a frame longer) */
};

struct q20_range {
    int present;
    int32_t min, max, step, def;
};

/* What a node offers, read without powering anything. */
struct q20_node_info {
    char path[32];
    char card[32];
    uint32_t fourcc;
    enum q20_bayer order;
    enum q20_packing packing;
    int n_modes;
    struct q20_mode modes[Q20_MAX_MODES];
    struct q20_range exposure;  /* microseconds */
    struct q20_range gain;      /* 1/256 x */
    struct q20_range focus;     /* DAC code */
    struct q20_range pattern;
    struct q20_range stretch;   /* EXPOSURE_AUTO_PRIORITY */
};

/* Opens the node, checks it is a streaming capture node with a raw Bayer format, and fills info.
 * 0, or a negative errno (-ENOENT: no such node, -ENODEV: the driver refused or it is not ours). */
int q20_v4l2_probe(const struct q20_sys *sys, const char *path, struct q20_node_info *info);

/* Scans /dev/video0..15 for the node whose card is card; fills info. 0 or -ENOENT. */
int q20_v4l2_find(const struct q20_sys *sys, const char *card, struct q20_node_info *info);

struct q20_frame {
    int index;
    const uint8_t *data;
    int width, height, stride;
    uint32_t sequence;
    int64_t timestamp_ns;   /* CLOCK_MONOTONIC, start of readout */
};

struct q20_v4l2;

int q20_v4l2_open(const struct q20_sys *sys, const struct q20_node_info *info, struct q20_v4l2 **out);
void q20_v4l2_close(struct q20_v4l2 *v);
/* Switches to the mode (STREAMOFF, buffers freed, S_FMT, buffers, STREAMON) when it is not already streaming
 * in it. nbuf: buffers wanted (fewer are tried down to 2 when memory is short). 0 or a negative errno. */
int q20_v4l2_start(struct q20_v4l2 *v, int mode, int nbuf);
/* Stops streaming and frees the buffers (the camera stays powered for the driver's idle hold). */
void q20_v4l2_stop(struct q20_v4l2 *v);
int q20_v4l2_streaming_mode(const struct q20_v4l2 *v); /* -1 when not streaming */
/* Sets the format of a mode without streaming (to read the mode's control limits). */
int q20_v4l2_set_mode(struct q20_v4l2 *v, int mode);
/*
 * Waits up to timeout_ms for a frame, then takes the newest one ready (older ready frames go back to the
 * driver at once). 0 and the frame, -ETIMEDOUT, -EPIPE (the driver flagged an error: it has stopped; call
 * q20_v4l2_stop and start again), or another negative errno.
 */
int q20_v4l2_dequeue(struct q20_v4l2 *v, int timeout_ms, struct q20_frame *frame);
int q20_v4l2_requeue(struct q20_v4l2 *v, const struct q20_frame *frame);
/* S_CTRL then G_CTRL: *applied gets the value the driver kept (after its clamping). 0 or a negative errno. */
int q20_v4l2_set_ctrl(struct q20_v4l2 *v, uint32_t id, int32_t value, int32_t *applied);
int q20_v4l2_get_ctrl(struct q20_v4l2 *v, uint32_t id, int32_t *value);

#ifdef __cplusplus
}
#endif
