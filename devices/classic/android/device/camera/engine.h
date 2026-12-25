// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the capture engine of camera.q20, below the Android glue (hal3.c) and above the
 * V4L2 node (v4l2.h), the image pipeline (isp.h), the 3A (aaa.h) and the JPEG encoder (jpeg.h).
 *
 * One capture thread per open camera takes the requests in order. For each request it makes sure the sensor
 * streams in the right mode (preview mode for requests without a JPEG output, still mode with one), takes
 * the newest frame (frames older than the frame-rate cap allows are passed over: the rear sensor runs at
 * 60 fps in its preview mode and the clients get at most the request's fps maximum, 30 by default; in the
 * dark its frames grow with the exposure, down to the request's fps minimum), runs
 * the 3A on that frame, writes the new exposure, gain and lens position, reports the shutter, renders every
 * output into the buffers the glue maps, and hands the request back with what the frame was taken with.
 *
 * Coordinates: the "active array" is all the camera can show, at the scale of its photos (rear 3280x2464,
 * front 1612x1208). Crop regions are in active-array coordinates; each output gets the largest centred part
 * of the crop region with its own aspect ratio.
 *
 * Fields: the rear sensor's quick modes (1640x926 binned at 60 fps, 3280x1852 for the photo) show the 16:9
 * middle of the active array, another pair (1640x1232 at 30 fps, 3280x2464) all of it. Outputs of which one
 * is less wide than 16:9 come from the second pair, any others from the first. Preview and photo always
 * come from the same pair, so they frame the same picture. A kernel before patch 0160 has no
 * 1640x1232: then the 16:9 middle is the active array and there is one pair, as for the front camera.
 *
 * Failures never end the process: no frame -> the request fails as a whole (Q20_RES_NO_FRAME), a buffer
 * that could not be filled -> that output fails; three requests in a row without a frame -> the device
 * error callback (the framework then closes the camera). No Android header.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "aaa.h"
#include "isp.h"
#include "v4l2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define Q20_MAX_OUTPUTS 4
/* Requests the engine holds at once (android.request.pipelineMaxDepth). */
#define Q20_PIPELINE_DEPTH 4

enum q20_out_kind {
    Q20_OUT_IMAGE, /* preview, YUV and RGB outputs */
    Q20_OUT_JPEG,
};

struct q20_out {
    int kind;
    int width, height;
    void *cookie;      /* the glue's */
    int status;        /* result: 0 filled, < 0 failed */
    int jpeg_size;     /* result, JPEG outputs */
};

struct q20_jpeg_ctl {
    int quality, thumb_quality;
    int thumb_w, thumb_h;   /* 0x0: no thumbnail */
    int orientation;
};

struct q20_req {
    uint32_t frame_number;
    struct q20_ctl ctl;
    struct q20_rect crop;   /* android.scaler.cropRegion (active array); w == 0: all of it */
    struct q20_jpeg_ctl jpeg;
    int test_pattern;       /* 1: the sensor's colour bars */
    int n_out;
    struct q20_out out[Q20_MAX_OUTPUTS];
    void *priv;             /* the glue's */
    struct q20_req *next;   /* the engine's queue */
};

enum {
    Q20_RES_OK = 0,
    Q20_RES_NO_FRAME = 1,  /* no frame for this request: no shutter, no metadata, every output failed */
    Q20_RES_FLUSHED = 2,   /* dropped by a flush before it was started: as NO_FRAME */
};

struct q20_res {
    int error;
    int64_t timestamp_ns;   /* start of exposure, CLOCK_MONOTONIC */
    int64_t exposure_ns, frame_ns;
    int32_t iso;
    int ae_state, af_state, awb_state, flash_state, lens_state;
    float focus_diopters;
    float wb_gains[4];      /* R, G even, G odd, B */
    struct q20_rect crop;   /* the crop region applied (active array) */
    uint32_t sequence;      /* sensor frame number */
    int mode;               /* sensor mode the frame came from */
    int64_t readout_ns;     /* from the first row of the picture to the last */
};

struct q20_engine_ops {
    void *ctx;
    /* Waits for the output buffer's fence and maps it: an image (img) for Q20_OUT_IMAGE, or bytes for a JPEG
     * (*blob, *cap: room for the JPEG, the glue keeps its own trailer out of it). 0 or a negative errno. */
    int (*lock)(void *ctx, struct q20_req *req, int i, struct q20_image *img, uint8_t **blob, size_t *cap);
    void (*unlock)(void *ctx, struct q20_req *req, int i);
    /* Start of exposure of the frame the request got; before any output of it is handed back. */
    void (*shutter)(void *ctx, struct q20_req *req, int64_t timestamp_ns);
    /* The request is finished; the engine does not touch it again. */
    void (*done)(void *ctx, struct q20_req *req, const struct q20_res *res);
    /* Lights (1) or darkens (0) the flash unit. NULL: no flash. Returns 0 when the LED did as told. */
    int (*flash)(void *ctx, int on);
    /* The camera cannot deliver frames any more. */
    void (*device_error)(void *ctx);
};

/* Two modes that show the same part of the scene: one for the preview, one for photos. */
struct q20_field {
    int preview_mode, still_mode;   /* indices into node.modes */
    int x, y, w, h;                 /* that part, in active-array coordinates */
};

/* What does not change while a camera is open. */
struct q20_camera_cfg {
    const struct q20_sys *sys;
    struct q20_node_info node;
    struct q20_field quick;         /* the pair with the shortest frames */
    struct q20_field whole;         /* the pair that shows the whole active array; may be the same one */
    int active_w, active_h;         /* = whole.w, whole.h */
    int black, white;               /* raw levels, 10-bit */
    int has_flash;
    int fixed_focus;
    float min_focus_diopters;       /* focus distance at the far end of the codes, focus_max */
    int focus_min, focus_max;       /* lens DAC codes the focus searches */
    int focus_far, hyperfocal;      /* those of infinity and of the hyperfocal distance */
    float fnumber, focal_mm;
    const char *make, *model;
    int latency;                    /* frames from a control write to the first frame taken with it */
    float dgain_max;
    float saturation;
    int mains_hz;                   /* 50 or 60, for anti-banding AUTO (q20_mains_hz()) */
};

/* Chooses a node's two pairs of modes (see the top of this file). 0, or -EINVAL when it has no usable mode. */
int q20_engine_pick_modes(const struct q20_node_info *node, struct q20_field *quick, struct q20_field *whole);
/* 1 when an output of w x h shows more of the scene than the quick pair can. */
int q20_engine_needs_whole(const struct q20_camera_cfg *cfg, int w, int h);

struct q20_engine;

/* Opens the V4L2 node and starts the capture thread (the sensor powers up at the first request). */
int q20_engine_new(const struct q20_camera_cfg *cfg, const struct q20_engine_ops *ops, struct q20_engine **out);
/* Queues a request; blocks while Q20_PIPELINE_DEPTH requests are queued. 0 or a negative errno. */
int q20_engine_submit(struct q20_engine *eng, struct q20_req *req);
/* Which pair of modes the requests from here on run on (none may be in progress); the quick one at first. */
void q20_engine_set_field(struct q20_engine *eng, int whole);
/* Hands back every queued request as Q20_RES_FLUSHED and waits for the one in progress (its remaining
 * outputs fail when the flush comes before them). */
void q20_engine_flush(struct q20_engine *eng);
/* Flushes, stops the thread, darkens the flash, closes the node (the driver powers the camera down). */
void q20_engine_free(struct q20_engine *eng);

/* For the host test: the largest centred rectangle of aspect out_w:out_h inside crop. */
struct q20_rect q20_engine_fit(struct q20_rect crop, int out_w, int out_h);

#ifdef __cplusplus
}
#endif
