// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the Android side of camera.q20 (module: camera.c, device: hal3.c, metadata:
 * metadata.c). The capture work is in engine.h and below, which use no Android header.
 */
#pragma once

#include <hardware/camera3.h>
#include <system/camera_metadata.h>

#include "engine.h"
#include "streams.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Sensor orientation (android.sensor.orientation): the clockwise rotation that shows a camera's picture upright on
 * the screen in the phone's natural orientation (keyboard below the screen, display rotation 0). Measured on the
 * phone with tools/camera-test-app (its rotation override): both cameras' pictures are upright with no rotation,
 * so both report 0; the framework still mirrors the front picture, as for every front camera. The torch-only
 * camera stands for the rear camera and reports the rear value.
 */
#define Q20_REAR_ORIENTATION 0
#define Q20_FRONT_ORIENTATION 0

/* One camera as the module offers it. */
struct q20_cam {
    int id;
    int facing;             /* CAMERA_FACING_BACK or CAMERA_FACING_FRONT */
    int orientation;        /* degrees */
    int capture;            /* 1: a capture node; 0: the rear torch only (no image capture, as before) */
    int has_flash;
    struct q20_camera_cfg cfg;
    struct q20_stream_cfg streams;
    float physical_w, physical_h;   /* mm, of the active array */
    float hyperfocal_diopters;
    camera_metadata_t *chars;
    int resource_cost;
    char *conflicting[2];
    size_t n_conflicting;
};

/* metadata.c */
camera_metadata_t *q20_meta_characteristics(const struct q20_cam *cam);
camera_metadata_t *q20_meta_torch_only(void);
/* A default request for a template type, or NULL for one this camera does not offer (ZSL, manual). */
camera_metadata_t *q20_meta_template(const struct q20_cam *cam, int type);
/* Reads the settings of a request into req (controls, crop region, JPEG settings, test pattern). */
void q20_meta_parse(const struct q20_cam *cam, const camera_metadata_t *settings, struct q20_req *req);
/* The result: the request's settings with what the frame was taken with. NULL when out of memory. */
camera_metadata_t *q20_meta_result(const struct q20_cam *cam, const camera_metadata_t *settings,
                                   const struct q20_res *res, int pipeline_depth);

/* hal3.c: opens a capture camera. */
int q20_hal3_open(struct q20_cam *cam, const hw_module_t *module, hw_device_t **device);

/* camera.c, for hal3.c */
/* Lights or darkens the torch LED as the rear camera's flash (no torch status report while it is open). */
int q20_module_flash(int on);
/* The device of cam was closed. */
void q20_module_closed(struct q20_cam *cam);

#ifdef __cplusplus
}
#endif
