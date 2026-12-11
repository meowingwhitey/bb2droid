// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the camera metadata of camera.q20: static characteristics, default requests,
 * reading a request, writing a result.
 *
 * Hardware level LEGACY with the BACKWARD_COMPATIBLE capability. LEGACY is what this HAL is: no per-frame
 * control (settings reach the sensor a few frames late), and stills need a sensor mode switch. It also picks
 * the paths that work on this phone: the AOSP Camera2 app takes stills through a JPEG reader on LEGACY (on
 * LIMITED it wants a YUV_420_888 reader as large as the picture), CameraX turns on its LEGACY workarounds,
 * and Open Camera keeps to the old camera API, which goes through the camera service's own layer on top
 * of this HAL. No manual sensor control is offered (no sensitivity or exposure-time range, no control mode
 * OFF), so apps show none.
 *
 * What the clients need, from reading their sources (notes: research for the camera HAL):
 *   camera service    4-int active array (else every result is a device error), a sensor timestamp in every
 *                     result equal to the shutter time, partial result count 1, max_buffers >= 1
 *   old camera API    focal lengths, physical and pixel array size, AE compensation range and step, max
 *                     regions (3 ints), max digital zoom, a JPEG size, >= 2 thumbnail sizes, an fps range with
 *                     max <= 30, a min frame duration for every preview size, one preview size <= 33.37 ms
 *                     and one inside the media profiles' video limit
 *   Camera2 app       orientation, facing, max zoom, flash info, scene modes, hardware level, face detect
 *                     modes, AE compensation, AF modes, active array; AE state in every result (a flash still
 *                     waits for it without a timeout)
 *   CameraX           facing, orientation, level, timestamp source, active array, the stream map; aeMode,
 *                     awbMode, afMode and aeExposureCompensation echoed in results; ACTIVE_SCAN before a locked
 *                     AF state for tap-to-focus; EXIF orientation honoured
 */
#include <errno.h>
#include <math.h>
#include <string.h>

#include <hardware/camera3.h>
#include <log/log.h>
#include <system/camera_metadata.h>
#include <system/graphics.h>

#include "hal3.h"

/* The 3A unit's values are Android's. */
_Static_assert((int)Q20_AE_STATE_CONVERGED == (int)ANDROID_CONTROL_AE_STATE_CONVERGED, "aeState");
_Static_assert((int)Q20_AE_STATE_PRECAPTURE == (int)ANDROID_CONTROL_AE_STATE_PRECAPTURE, "aeState");
_Static_assert((int)Q20_AE_STATE_FLASH_REQUIRED == (int)ANDROID_CONTROL_AE_STATE_FLASH_REQUIRED, "aeState");
_Static_assert((int)Q20_AE_STATE_LOCKED == (int)ANDROID_CONTROL_AE_STATE_LOCKED, "aeState");
_Static_assert((int)Q20_AF_STATE_PASSIVE_FOCUSED == (int)ANDROID_CONTROL_AF_STATE_PASSIVE_FOCUSED, "afState");
_Static_assert((int)Q20_AF_STATE_ACTIVE_SCAN == (int)ANDROID_CONTROL_AF_STATE_ACTIVE_SCAN, "afState");
_Static_assert((int)Q20_AF_STATE_FOCUSED_LOCKED == (int)ANDROID_CONTROL_AF_STATE_FOCUSED_LOCKED, "afState");
_Static_assert((int)Q20_AF_STATE_NOT_FOCUSED_LOCKED == (int)ANDROID_CONTROL_AF_STATE_NOT_FOCUSED_LOCKED, "afState");
_Static_assert((int)Q20_AF_STATE_PASSIVE_SCAN == (int)ANDROID_CONTROL_AF_STATE_PASSIVE_SCAN, "afState");
_Static_assert((int)Q20_AWB_STATE_CONVERGED == (int)ANDROID_CONTROL_AWB_STATE_CONVERGED, "awbState");
_Static_assert((int)Q20_AWB_STATE_LOCKED == (int)ANDROID_CONTROL_AWB_STATE_LOCKED, "awbState");
_Static_assert((int)Q20_AE_ON_ALWAYS_FLASH == (int)ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH, "aeMode");
_Static_assert((int)Q20_AE_ON_AUTO_FLASH_REDEYE == (int)ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH_REDEYE, "aeMode");
_Static_assert((int)Q20_AF_CONTINUOUS_PICTURE == (int)ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE, "afMode");
_Static_assert((int)Q20_AF_CONTINUOUS_VIDEO == (int)ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO, "afMode");
_Static_assert((int)Q20_AF_EDOF == (int)ANDROID_CONTROL_AF_MODE_EDOF, "afMode");
_Static_assert((int)Q20_AWB_CLOUDY_DAYLIGHT == (int)ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT, "awbMode");
_Static_assert((int)Q20_AWB_SHADE == (int)ANDROID_CONTROL_AWB_MODE_SHADE, "awbMode");
_Static_assert((int)Q20_TRIGGER_CANCEL == (int)ANDROID_CONTROL_AF_TRIGGER_CANCEL, "afTrigger");
_Static_assert((int)Q20_TRIGGER_CANCEL == (int)ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL, "aePrecaptureTrigger");
_Static_assert((int)Q20_ANTIBANDING_AUTO == (int)ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO, "antibanding");
_Static_assert((int)Q20_FLASH_TORCH == (int)ANDROID_FLASH_MODE_TORCH, "flashMode");
_Static_assert((int)Q20_FLASH_STATE_FIRED == (int)ANDROID_FLASH_STATE_FIRED, "flashState");
_Static_assert((int)Q20_FLASH_STATE_READY == (int)ANDROID_FLASH_STATE_READY, "flashState");
_Static_assert((int)Q20_FLASH_STATE_UNAVAILABLE == (int)ANDROID_FLASH_STATE_UNAVAILABLE, "flashState");
_Static_assert((int)Q20_MODE_USE_SCENE_MODE == (int)ANDROID_CONTROL_MODE_USE_SCENE_MODE, "controlMode");
_Static_assert((int)Q20_INTENT_MANUAL == (int)ANDROID_CONTROL_CAPTURE_INTENT_MANUAL, "captureIntent");
_Static_assert((int)Q20_LENS_MOVING == (int)ANDROID_LENS_STATE_MOVING, "lensState");

/* ------------------------------------------------------------------ fixed values */

static const uint8_t k_aberration_modes[] = {ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF,
                                             ANDROID_COLOR_CORRECTION_ABERRATION_MODE_FAST};
static const uint8_t k_antibanding_modes[] = {
    ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF, ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ,
    ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ, ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO};
static const uint8_t k_ae_modes_flash[] = {ANDROID_CONTROL_AE_MODE_ON, ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH,
                                           ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH};
static const uint8_t k_ae_modes[] = {ANDROID_CONTROL_AE_MODE_ON};
static const int32_t k_ae_comp_range[] = {-Q20_EV_COMP_MAX, Q20_EV_COMP_MAX};
static const camera_metadata_rational_t k_ae_comp_step[] = {{1, Q20_EV_STEP_DEN}};
static const uint8_t k_af_modes_lens[] = {ANDROID_CONTROL_AF_MODE_OFF, ANDROID_CONTROL_AF_MODE_AUTO,
                                          ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
                                          ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE};
static const uint8_t k_af_modes_fixed[] = {ANDROID_CONTROL_AF_MODE_OFF};
static const uint8_t k_effects[] = {ANDROID_CONTROL_EFFECT_MODE_OFF};
static const uint8_t k_scene_modes[] = {ANDROID_CONTROL_SCENE_MODE_DISABLED};
static const uint8_t k_stabilization[] = {ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF};
static const uint8_t k_awb_modes[] = {ANDROID_CONTROL_AWB_MODE_AUTO, ANDROID_CONTROL_AWB_MODE_INCANDESCENT,
                                      ANDROID_CONTROL_AWB_MODE_FLUORESCENT, ANDROID_CONTROL_AWB_MODE_DAYLIGHT,
                                      ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT};
/* AE, AWB, AF regions: one AF region (the contrast window) on a lens that focuses. */
static const int32_t k_max_regions_lens[] = {0, 0, 1};
static const int32_t k_max_regions_fixed[] = {0, 0, 0};
static const uint8_t k_true[] = {ANDROID_CONTROL_AE_LOCK_AVAILABLE_TRUE};
static const uint8_t k_control_modes[] = {ANDROID_CONTROL_MODE_AUTO};
static const uint8_t k_edge_modes[] = {ANDROID_EDGE_MODE_OFF, ANDROID_EDGE_MODE_FAST};
static const uint8_t k_nr_modes[] = {ANDROID_NOISE_REDUCTION_MODE_OFF, ANDROID_NOISE_REDUCTION_MODE_FAST};
static const int32_t k_thumbnail_sizes[] = {0, 0, 160, 120, 320, 240};
static const float k_filter_densities[] = {0.0f};
static const uint8_t k_ois_modes[] = {ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF};
static const uint8_t k_capabilities[] = {ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE};
/* Raw, processed (non-stalling), JPEG. */
static const int32_t k_max_streams[] = {0, 3, 1};
static const uint8_t k_pipeline_depth[] = {Q20_PIPELINE_DEPTH};
static const int32_t k_partial_results[] = {1};
static const float k_max_zoom[] = {4.0f};
static const uint8_t k_cropping[] = {ANDROID_SCALER_CROPPING_TYPE_CENTER_ONLY};
static const uint8_t k_timestamp_source[] = {ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN};
static const int32_t k_test_patterns[] = {ANDROID_SENSOR_TEST_PATTERN_MODE_OFF,
                                          ANDROID_SENSOR_TEST_PATTERN_MODE_COLOR_BARS};
static const uint8_t k_face_modes[] = {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF};
static const int32_t k_max_faces[] = {0};
static const uint8_t k_hot_pixel_map_modes[] = {ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF};
static const uint8_t k_shading_map_modes[] = {ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF};
static const uint8_t k_level[] = {ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY};
static const int32_t k_sync_latency[] = {ANDROID_SYNC_MAX_LATENCY_UNKNOWN};
static const uint8_t k_calibration[] = {ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED};

/* Keys a request may carry (all read or echoed). */
static const int32_t k_request_keys[] = {
    ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
    ANDROID_CONTROL_AE_ANTIBANDING_MODE,
    ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
    ANDROID_CONTROL_AE_LOCK,
    ANDROID_CONTROL_AE_MODE,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
    ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
    ANDROID_CONTROL_AF_MODE,
    ANDROID_CONTROL_AF_REGIONS,
    ANDROID_CONTROL_AF_TRIGGER,
    ANDROID_CONTROL_AWB_LOCK,
    ANDROID_CONTROL_AWB_MODE,
    ANDROID_CONTROL_CAPTURE_INTENT,
    ANDROID_CONTROL_EFFECT_MODE,
    ANDROID_CONTROL_MODE,
    ANDROID_CONTROL_SCENE_MODE,
    ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
    ANDROID_EDGE_MODE,
    ANDROID_FLASH_MODE,
    ANDROID_JPEG_GPS_COORDINATES,
    ANDROID_JPEG_GPS_PROCESSING_METHOD,
    ANDROID_JPEG_GPS_TIMESTAMP,
    ANDROID_JPEG_ORIENTATION,
    ANDROID_JPEG_QUALITY,
    ANDROID_JPEG_THUMBNAIL_QUALITY,
    ANDROID_JPEG_THUMBNAIL_SIZE,
    ANDROID_LENS_APERTURE,
    ANDROID_LENS_FILTER_DENSITY,
    ANDROID_LENS_FOCAL_LENGTH,
    ANDROID_LENS_FOCUS_DISTANCE,
    ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
    ANDROID_NOISE_REDUCTION_MODE,
    ANDROID_REQUEST_ID,
    ANDROID_SCALER_CROP_REGION,
    ANDROID_SENSOR_TEST_PATTERN_MODE,
    ANDROID_STATISTICS_FACE_DETECT_MODE,
    ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
    ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
};

/* Keys a result carries: the request's own, echoed, and these. */
static const int32_t k_result_keys[] = {
    ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
    ANDROID_COLOR_CORRECTION_GAINS,
    ANDROID_CONTROL_AE_ANTIBANDING_MODE,
    ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
    ANDROID_CONTROL_AE_LOCK,
    ANDROID_CONTROL_AE_MODE,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
    ANDROID_CONTROL_AE_STATE,
    ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
    ANDROID_CONTROL_AF_MODE,
    ANDROID_CONTROL_AF_REGIONS,
    ANDROID_CONTROL_AF_STATE,
    ANDROID_CONTROL_AF_TRIGGER,
    ANDROID_CONTROL_AWB_LOCK,
    ANDROID_CONTROL_AWB_MODE,
    ANDROID_CONTROL_AWB_STATE,
    ANDROID_CONTROL_CAPTURE_INTENT,
    ANDROID_CONTROL_EFFECT_MODE,
    ANDROID_CONTROL_MODE,
    ANDROID_CONTROL_SCENE_MODE,
    ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
    ANDROID_EDGE_MODE,
    ANDROID_FLASH_MODE,
    ANDROID_FLASH_STATE,
    ANDROID_JPEG_GPS_COORDINATES,
    ANDROID_JPEG_GPS_PROCESSING_METHOD,
    ANDROID_JPEG_GPS_TIMESTAMP,
    ANDROID_JPEG_ORIENTATION,
    ANDROID_JPEG_QUALITY,
    ANDROID_JPEG_THUMBNAIL_QUALITY,
    ANDROID_JPEG_THUMBNAIL_SIZE,
    ANDROID_LENS_APERTURE,
    ANDROID_LENS_FILTER_DENSITY,
    ANDROID_LENS_FOCAL_LENGTH,
    ANDROID_LENS_FOCUS_DISTANCE,
    ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
    ANDROID_LENS_STATE,
    ANDROID_NOISE_REDUCTION_MODE,
    ANDROID_REQUEST_ID,
    ANDROID_REQUEST_PIPELINE_DEPTH,
    ANDROID_SCALER_CROP_REGION,
    ANDROID_SENSOR_EXPOSURE_TIME,
    ANDROID_SENSOR_FRAME_DURATION,
    ANDROID_SENSOR_ROLLING_SHUTTER_SKEW,
    ANDROID_SENSOR_SENSITIVITY,
    ANDROID_SENSOR_TEST_PATTERN_MODE,
    ANDROID_SENSOR_TIMESTAMP,
    ANDROID_STATISTICS_FACE_DETECT_MODE,
    ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
    ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
    ANDROID_STATISTICS_SCENE_FLICKER,
};

#define N(a) (sizeof(a) / sizeof((a)[0]))

/* ------------------------------------------------------------------ building */

struct builder {
    camera_metadata_t *m;
    int32_t tags[96];
    size_t ntags;
    int failed;
};

static void put(struct builder *b, uint32_t tag, const void *data, size_t count)
{
    if (b->failed)
        return;
    if (add_camera_metadata_entry(b->m, tag, data, count) != 0 || b->ntags >= N(b->tags)) {
        ALOGE("cannot add %s", get_camera_metadata_tag_name(tag));
        b->failed = 1;
        return;
    }
    b->tags[b->ntags++] = (int32_t)tag;
}

static void put_u8(struct builder *b, uint32_t tag, uint8_t v)
{
    put(b, tag, &v, 1);
}

static void put_i32(struct builder *b, uint32_t tag, int32_t v)
{
    put(b, tag, &v, 1);
}

static void put_f(struct builder *b, uint32_t tag, float v)
{
    put(b, tag, &v, 1);
}

static void put_i64(struct builder *b, uint32_t tag, int64_t v)
{
    put(b, tag, &v, 1);
}

static camera_metadata_t *finish(struct builder *b)
{
    camera_metadata_t *out;

    if (b->failed) {
        free_camera_metadata(b->m);
        return NULL;
    }
    sort_camera_metadata(b->m);
    out = clone_camera_metadata(b->m);
    free_camera_metadata(b->m);
    return out;
}

camera_metadata_t *q20_meta_characteristics(const struct q20_cam *cam)
{
    const struct q20_stream_cfg *s = &cam->streams;
    const struct q20_camera_cfg *c = &cam->cfg;
    struct builder b;
    int32_t streams[(Q20_MAX_SIZES * 3) * 4];
    int64_t mins[(Q20_MAX_SIZES * 3) * 4], stalls[(Q20_MAX_SIZES * 3) * 4];
    int32_t fps[8], active[4], pixel[2], black[4];
    float physical[2], aperture = c->fnumber, focal = c->focal_mm;
    size_t n = 0;
    int i, f;
    static const int32_t proc_formats[] = {HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, HAL_PIXEL_FORMAT_YCbCr_420_888};

    memset(&b, 0, sizeof(b));
    b.m = allocate_camera_metadata(96, 16384);
    if (b.m == NULL)
        return NULL;

    /* Stream map: processed sizes in both processed formats, JPEG sizes as BLOB. */
    for (f = 0; f < 2; f++) {
        for (i = 0; i < s->n_proc; i++, n++) {
            streams[4 * n] = proc_formats[f];
            streams[4 * n + 1] = s->proc[i].w;
            streams[4 * n + 2] = s->proc[i].h;
            streams[4 * n + 3] = ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT;
            mins[4 * n] = stalls[4 * n] = proc_formats[f];
            mins[4 * n + 1] = stalls[4 * n + 1] = s->proc[i].w;
            mins[4 * n + 2] = stalls[4 * n + 2] = s->proc[i].h;
            /* 1/30 s for every processed size (the old camera API wants one <= 33.37 ms; the front
             * sensor's own frame is 33.6 ms, so it shows 29.8 fps). */
            mins[4 * n + 3] = 33333333;
            stalls[4 * n + 3] = 0;
        }
    }
    for (i = 0; i < s->n_jpeg; i++, n++) {
        streams[4 * n] = HAL_PIXEL_FORMAT_BLOB;
        streams[4 * n + 1] = s->jpeg[i].w;
        streams[4 * n + 2] = s->jpeg[i].h;
        streams[4 * n + 3] = ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT;
        mins[4 * n] = stalls[4 * n] = HAL_PIXEL_FORMAT_BLOB;
        mins[4 * n + 1] = stalls[4 * n + 1] = s->jpeg[i].w;
        mins[4 * n + 2] = stalls[4 * n + 2] = s->jpeg[i].h;
        mins[4 * n + 3] = s->jpeg_min_ns[i];
        stalls[4 * n + 3] = s->jpeg_stall_ns[i];
    }
    for (i = 0; i < s->n_fps; i++) {
        fps[2 * i] = s->fps[i][0];
        fps[2 * i + 1] = s->fps[i][1];
    }
    active[0] = 0;
    active[1] = 0;
    active[2] = s->active_w;
    active[3] = s->active_h;
    pixel[0] = s->active_w;
    pixel[1] = s->active_h;
    physical[0] = cam->physical_w;
    physical[1] = cam->physical_h;
    black[0] = black[1] = black[2] = black[3] = c->black;

    put(&b, ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, k_aberration_modes, N(k_aberration_modes));
    put(&b, ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, k_antibanding_modes, N(k_antibanding_modes));
    if (cam->has_flash)
        put(&b, ANDROID_CONTROL_AE_AVAILABLE_MODES, k_ae_modes_flash, N(k_ae_modes_flash));
    else
        put(&b, ANDROID_CONTROL_AE_AVAILABLE_MODES, k_ae_modes, N(k_ae_modes));
    put(&b, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, fps, (size_t)s->n_fps * 2);
    put(&b, ANDROID_CONTROL_AE_COMPENSATION_RANGE, k_ae_comp_range, N(k_ae_comp_range));
    put(&b, ANDROID_CONTROL_AE_COMPENSATION_STEP, k_ae_comp_step, N(k_ae_comp_step));
    put(&b, ANDROID_CONTROL_AE_LOCK_AVAILABLE, k_true, N(k_true));
    if (c->fixed_focus)
        put(&b, ANDROID_CONTROL_AF_AVAILABLE_MODES, k_af_modes_fixed, N(k_af_modes_fixed));
    else
        put(&b, ANDROID_CONTROL_AF_AVAILABLE_MODES, k_af_modes_lens, N(k_af_modes_lens));
    put(&b, ANDROID_CONTROL_AVAILABLE_EFFECTS, k_effects, N(k_effects));
    put(&b, ANDROID_CONTROL_AVAILABLE_MODES, k_control_modes, N(k_control_modes));
    put(&b, ANDROID_CONTROL_AVAILABLE_SCENE_MODES, k_scene_modes, N(k_scene_modes));
    put(&b, ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, k_stabilization, N(k_stabilization));
    put(&b, ANDROID_CONTROL_AWB_AVAILABLE_MODES, k_awb_modes, N(k_awb_modes));
    put(&b, ANDROID_CONTROL_AWB_LOCK_AVAILABLE, k_true, N(k_true));
    if (c->fixed_focus)
        put(&b, ANDROID_CONTROL_MAX_REGIONS, k_max_regions_fixed, N(k_max_regions_fixed));
    else
        put(&b, ANDROID_CONTROL_MAX_REGIONS, k_max_regions_lens, N(k_max_regions_lens));
    put(&b, ANDROID_EDGE_AVAILABLE_EDGE_MODES, k_edge_modes, N(k_edge_modes));
    put_u8(&b, ANDROID_FLASH_INFO_AVAILABLE,
           cam->has_flash ? ANDROID_FLASH_INFO_AVAILABLE_TRUE : ANDROID_FLASH_INFO_AVAILABLE_FALSE);
    put(&b, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, k_level, N(k_level));
    put(&b, ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, k_thumbnail_sizes, N(k_thumbnail_sizes));
    put_i32(&b, ANDROID_JPEG_MAX_SIZE, s->jpeg_max_bytes);
    put_u8(&b, ANDROID_LENS_FACING, cam->facing == CAMERA_FACING_FRONT ? ANDROID_LENS_FACING_FRONT
                                                                       : ANDROID_LENS_FACING_BACK);
    put(&b, ANDROID_LENS_INFO_AVAILABLE_APERTURES, &aperture, 1);
    put(&b, ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES, k_filter_densities, N(k_filter_densities));
    put(&b, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &focal, 1);
    put(&b, ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, k_ois_modes, N(k_ois_modes));
    put(&b, ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, k_calibration, N(k_calibration));
    put_f(&b, ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, c->fixed_focus ? 0.0f : cam->hyperfocal_diopters);
    /* 0: fixed focus (the old camera API then sends AF OFF and answers autoFocus() at once). */
    put_f(&b, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, c->fixed_focus ? 0.0f : c->min_focus_diopters);
    put(&b, ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, k_nr_modes, N(k_nr_modes));
    put(&b, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, k_capabilities, N(k_capabilities));
    put(&b, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, k_request_keys, N(k_request_keys));
    put(&b, ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, k_result_keys, N(k_result_keys));
    put(&b, ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, k_max_streams, N(k_max_streams));
    put(&b, ANDROID_REQUEST_PARTIAL_RESULT_COUNT, k_partial_results, N(k_partial_results));
    put(&b, ANDROID_REQUEST_PIPELINE_MAX_DEPTH, k_pipeline_depth, N(k_pipeline_depth));
    put(&b, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, k_max_zoom, N(k_max_zoom));
    put(&b, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, mins, n * 4);
    put(&b, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stalls, n * 4);
    put(&b, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, streams, n * 4);
    put(&b, ANDROID_SCALER_CROPPING_TYPE, k_cropping, N(k_cropping));
    put(&b, ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES, k_test_patterns,
        c->node.pattern.present ? N(k_test_patterns) : 1);
    put(&b, ANDROID_SENSOR_BLACK_LEVEL_PATTERN, black, 4);
    put_u8(&b, ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,
           c->node.order == Q20_BAYER_RGGB ? ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB
           : c->node.order == Q20_BAYER_GRBG ? ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG
           : c->node.order == Q20_BAYER_GBRG ? ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GBRG
                                             : ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_BGGR);
    put(&b, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, active, 4);
    put_i64(&b, ANDROID_SENSOR_INFO_MAX_FRAME_DURATION, s->max_frame_ns);
    put(&b, ANDROID_SENSOR_INFO_PHYSICAL_SIZE, physical, 2);
    put(&b, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixel, 2);
    put(&b, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, k_timestamp_source, N(k_timestamp_source));
    put_i32(&b, ANDROID_SENSOR_INFO_WHITE_LEVEL, c->white);
    put_i32(&b, ANDROID_SENSOR_ORIENTATION, cam->orientation);
    put(&b, ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, k_face_modes, N(k_face_modes));
    put(&b, ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, k_hot_pixel_map_modes, N(k_hot_pixel_map_modes));
    put(&b, ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES, k_shading_map_modes, N(k_shading_map_modes));
    put(&b, ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, k_max_faces, N(k_max_faces));
    put(&b, ANDROID_SYNC_MAX_LATENCY, k_sync_latency, N(k_sync_latency));
    /* Every key above, as CameraCharacteristics.getKeys() lists them (written last, so it is complete). */
    {
        int32_t keys[96];
        size_t k = b.ntags;
        memcpy(keys, b.tags, k * sizeof(int32_t));
        keys[k++] = ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS;
        put(&b, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, keys, k);
    }
    return finish(&b);
}

/* The torch-only camera of a phone without a capture node: what camera.q20 offered before (one back camera
 * with a flash unit, no capability, so the old camera API and CameraX list no camera; open fails). */
camera_metadata_t *q20_meta_torch_only(void)
{
    static const int32_t active[] = {0, 0, 640, 480}, pixel[] = {640, 480};
    static const int32_t streams[] = {
        HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
        HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
    };
    static const int64_t mins[] = {
        HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, 33333333,
        HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, 33333333,
    };
    static const int64_t stalls[] = {
        HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, 0,
        HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, 0,
    };
    static const uint8_t level[] = {ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED};
    struct builder b;

    memset(&b, 0, sizeof(b));
    b.m = allocate_camera_metadata(32, 1024);
    if (b.m == NULL)
        return NULL;
    put_u8(&b, ANDROID_LENS_FACING, ANDROID_LENS_FACING_BACK);
    put_i32(&b, ANDROID_SENSOR_ORIENTATION, Q20_REAR_ORIENTATION);
    put_u8(&b, ANDROID_FLASH_INFO_AVAILABLE, ANDROID_FLASH_INFO_AVAILABLE_TRUE);
    put(&b, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, level, 1);
    put(&b, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, NULL, 0);
    put(&b, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, active, 4);
    put(&b, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixel, 2);
    put_f(&b, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, 1.0f);
    put(&b, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, streams, N(streams));
    put(&b, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, mins, N(mins));
    put(&b, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stalls, N(stalls));
    put(&b, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, NULL, 0);
    put(&b, ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, NULL, 0);
    {
        int32_t keys[32];
        size_t k = 0, i;
        for (i = 0; i < b.ntags; i++)
            if (b.tags[i] != ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS && b.tags[i] != ANDROID_REQUEST_AVAILABLE_RESULT_KEYS)
                keys[k++] = b.tags[i];
        put(&b, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, keys, k);
    }
    return finish(&b);
}

/* ------------------------------------------------------------------ default requests */

camera_metadata_t *q20_meta_template(const struct q20_cam *cam, int type)
{
    const struct q20_camera_cfg *c = &cam->cfg;
    struct builder b;
    uint8_t intent, af_mode;
    int32_t fps[2], crop[4], thumb[2] = {320, 240};
    float focal = c->focal_mm, aperture = c->fnumber;

    switch (type) {
    case CAMERA3_TEMPLATE_PREVIEW:
        intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
        break;
    case CAMERA3_TEMPLATE_STILL_CAPTURE:
        intent = ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
        break;
    case CAMERA3_TEMPLATE_VIDEO_RECORD:
        intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
        break;
    case CAMERA3_TEMPLATE_VIDEO_SNAPSHOT:
        intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
        break;
    default:
        return NULL; /* zero shutter lag and manual: not offered */
    }
    if (c->fixed_focus)
        af_mode = ANDROID_CONTROL_AF_MODE_OFF;
    else if (intent == ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD ||
             intent == ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT)
        af_mode = ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
    else
        af_mode = ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE;
    /* Video: a steady 30; otherwise as low as 15 in the dark. */
    fps[0] = intent == ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD ? 30 : 15;
    fps[1] = 30;
    crop[0] = crop[1] = 0;
    crop[2] = cam->streams.active_w;
    crop[3] = cam->streams.active_h;

    memset(&b, 0, sizeof(b));
    b.m = allocate_camera_metadata(64, 1024);
    if (b.m == NULL)
        return NULL;
    put_u8(&b, ANDROID_COLOR_CORRECTION_ABERRATION_MODE, ANDROID_COLOR_CORRECTION_ABERRATION_MODE_FAST);
    put_u8(&b, ANDROID_CONTROL_AE_ANTIBANDING_MODE, ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    put_i32(&b, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, 0);
    put_u8(&b, ANDROID_CONTROL_AE_LOCK, ANDROID_CONTROL_AE_LOCK_OFF);
    put_u8(&b, ANDROID_CONTROL_AE_MODE, ANDROID_CONTROL_AE_MODE_ON);
    put_u8(&b, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
    put(&b, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, fps, 2);
    put_u8(&b, ANDROID_CONTROL_AF_MODE, af_mode);
    put_u8(&b, ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AF_TRIGGER_IDLE);
    put_u8(&b, ANDROID_CONTROL_AWB_LOCK, ANDROID_CONTROL_AWB_LOCK_OFF);
    put_u8(&b, ANDROID_CONTROL_AWB_MODE, ANDROID_CONTROL_AWB_MODE_AUTO);
    put_u8(&b, ANDROID_CONTROL_CAPTURE_INTENT, intent);
    put_u8(&b, ANDROID_CONTROL_EFFECT_MODE, ANDROID_CONTROL_EFFECT_MODE_OFF);
    put_u8(&b, ANDROID_CONTROL_MODE, ANDROID_CONTROL_MODE_AUTO);
    put_u8(&b, ANDROID_CONTROL_SCENE_MODE, ANDROID_CONTROL_SCENE_MODE_DISABLED);
    put_u8(&b, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF);
    put_u8(&b, ANDROID_EDGE_MODE, ANDROID_EDGE_MODE_FAST);
    put_u8(&b, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF);
    put_i32(&b, ANDROID_JPEG_ORIENTATION, 0);
    put_u8(&b, ANDROID_JPEG_QUALITY, 90);
    put_u8(&b, ANDROID_JPEG_THUMBNAIL_QUALITY, 85);
    put(&b, ANDROID_JPEG_THUMBNAIL_SIZE, thumb, 2);
    put(&b, ANDROID_LENS_APERTURE, &aperture, 1);
    put_f(&b, ANDROID_LENS_FILTER_DENSITY, 0.0f);
    put(&b, ANDROID_LENS_FOCAL_LENGTH, &focal, 1);
    put_f(&b, ANDROID_LENS_FOCUS_DISTANCE, 0.0f);
    put_u8(&b, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF);
    put_u8(&b, ANDROID_NOISE_REDUCTION_MODE, ANDROID_NOISE_REDUCTION_MODE_FAST);
    put_i32(&b, ANDROID_REQUEST_ID, 0);
    put(&b, ANDROID_SCALER_CROP_REGION, crop, 4);
    put_i32(&b, ANDROID_SENSOR_TEST_PATTERN_MODE, ANDROID_SENSOR_TEST_PATTERN_MODE_OFF);
    put_u8(&b, ANDROID_STATISTICS_FACE_DETECT_MODE, ANDROID_STATISTICS_FACE_DETECT_MODE_OFF);
    put_u8(&b, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF);
    put_u8(&b, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    return finish(&b);
}

/* ------------------------------------------------------------------ requests */

static int find(const camera_metadata_t *s, uint32_t tag, camera_metadata_ro_entry_t *e)
{
    return s != NULL && find_camera_metadata_ro_entry(s, tag, e) == 0 && e->count > 0;
}

static uint8_t get_u8(const camera_metadata_t *s, uint32_t tag, uint8_t def)
{
    camera_metadata_ro_entry_t e;

    return find(s, tag, &e) && e.type == TYPE_BYTE ? e.data.u8[0] : def;
}

static int32_t get_i32(const camera_metadata_t *s, uint32_t tag, int32_t def)
{
    camera_metadata_ro_entry_t e;

    return find(s, tag, &e) && e.type == TYPE_INT32 ? e.data.i32[0] : def;
}

void q20_meta_parse(const struct q20_cam *cam, const camera_metadata_t *s, struct q20_req *req)
{
    struct q20_ctl *ctl = &req->ctl;
    camera_metadata_ro_entry_t e;

    memset(ctl, 0, sizeof(*ctl));
    ctl->mode = get_u8(s, ANDROID_CONTROL_MODE, ANDROID_CONTROL_MODE_AUTO);
    if (ctl->mode == ANDROID_CONTROL_MODE_USE_SCENE_MODE)
        ctl->mode = ANDROID_CONTROL_MODE_AUTO; /* the only scene mode is DISABLED */
    ctl->ae_mode = get_u8(s, ANDROID_CONTROL_AE_MODE, ANDROID_CONTROL_AE_MODE_ON);
    if (!cam->has_flash && ctl->ae_mode > ANDROID_CONTROL_AE_MODE_ON)
        ctl->ae_mode = ANDROID_CONTROL_AE_MODE_ON;
    ctl->ae_lock = get_u8(s, ANDROID_CONTROL_AE_LOCK, ANDROID_CONTROL_AE_LOCK_OFF) == ANDROID_CONTROL_AE_LOCK_ON;
    ctl->ae_trigger = get_u8(s, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
    ctl->antibanding = get_u8(s, ANDROID_CONTROL_AE_ANTIBANDING_MODE, ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    ctl->ae_comp = get_i32(s, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, 0);
    if (ctl->ae_comp < -Q20_EV_COMP_MAX)
        ctl->ae_comp = -Q20_EV_COMP_MAX;
    if (ctl->ae_comp > Q20_EV_COMP_MAX)
        ctl->ae_comp = Q20_EV_COMP_MAX;
    if (find(s, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &e) && e.type == TYPE_INT32 && e.count >= 2) {
        ctl->fps_min = e.data.i32[0];
        ctl->fps_max = e.data.i32[1];
    }
    if (find(s, ANDROID_SENSOR_EXPOSURE_TIME, &e) && e.type == TYPE_INT64)
        ctl->exposure_ns = e.data.i64[0];
    ctl->iso = get_i32(s, ANDROID_SENSOR_SENSITIVITY, 100);
    ctl->awb_mode = get_u8(s, ANDROID_CONTROL_AWB_MODE, ANDROID_CONTROL_AWB_MODE_AUTO);
    ctl->awb_lock = get_u8(s, ANDROID_CONTROL_AWB_LOCK, ANDROID_CONTROL_AWB_LOCK_OFF) == ANDROID_CONTROL_AWB_LOCK_ON;
    ctl->af_mode = get_u8(s, ANDROID_CONTROL_AF_MODE, cam->cfg.fixed_focus ? ANDROID_CONTROL_AF_MODE_OFF
                                                                          : ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE);
    if (ctl->af_mode == ANDROID_CONTROL_AF_MODE_MACRO)
        ctl->af_mode = ANDROID_CONTROL_AF_MODE_AUTO;
    ctl->af_trigger = get_u8(s, ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AF_TRIGGER_IDLE);
    if (find(s, ANDROID_LENS_FOCUS_DISTANCE, &e) && e.type == TYPE_FLOAT)
        ctl->focus_diopters = e.data.f[0];
    /* AF regions: (xmin, ymin, xmax, ymax, weight) each; the first with a weight is the contrast window. */
    if (find(s, ANDROID_CONTROL_AF_REGIONS, &e) && e.type == TYPE_INT32) {
        size_t i;
        for (i = 0; i + 5 <= e.count; i += 5) {
            const int32_t *r = e.data.i32 + i;
            if (r[4] > 0 && r[2] > r[0] && r[3] > r[1]) {
                ctl->af_region.x = r[0];
                ctl->af_region.y = r[1];
                ctl->af_region.w = r[2] - r[0];
                ctl->af_region.h = r[3] - r[1];
                break;
            }
        }
    }
    ctl->flash_mode = cam->has_flash ? get_u8(s, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF) : ANDROID_FLASH_MODE_OFF;
    ctl->intent = get_u8(s, ANDROID_CONTROL_CAPTURE_INTENT, ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW);

    memset(&req->crop, 0, sizeof(req->crop));
    if (find(s, ANDROID_SCALER_CROP_REGION, &e) && e.type == TYPE_INT32 && e.count >= 4) {
        req->crop.x = e.data.i32[0];
        req->crop.y = e.data.i32[1];
        req->crop.w = e.data.i32[2];
        req->crop.h = e.data.i32[3];
    }
    req->jpeg.quality = get_u8(s, ANDROID_JPEG_QUALITY, 90);
    req->jpeg.thumb_quality = get_u8(s, ANDROID_JPEG_THUMBNAIL_QUALITY, 85);
    req->jpeg.thumb_w = req->jpeg.thumb_h = 0;
    if (find(s, ANDROID_JPEG_THUMBNAIL_SIZE, &e) && e.type == TYPE_INT32 && e.count >= 2) {
        /* Only the sizes on offer (the thumbnail must stay well inside the 64 KiB of EXIF). */
        int32_t w = e.data.i32[0], h = e.data.i32[1];
        if ((w == 160 && h == 120) || (w == 320 && h == 240)) {
            req->jpeg.thumb_w = w;
            req->jpeg.thumb_h = h;
        } else if (w > 0 && h > 0 && w <= 320 && h <= 240) {
            req->jpeg.thumb_w = w & ~1;
            req->jpeg.thumb_h = h & ~1;
        }
    }
    req->jpeg.orientation = get_i32(s, ANDROID_JPEG_ORIENTATION, 0);
    req->test_pattern = get_i32(s, ANDROID_SENSOR_TEST_PATTERN_MODE, ANDROID_SENSOR_TEST_PATTERN_MODE_OFF) ==
                        ANDROID_SENSOR_TEST_PATTERN_MODE_COLOR_BARS;
}

/* ------------------------------------------------------------------ results */

static void set(camera_metadata_t *m, uint32_t tag, const void *data, size_t count)
{
    camera_metadata_entry_t e;

    if (find_camera_metadata_entry(m, tag, &e) == 0) {
        if (update_camera_metadata_entry(m, e.index, data, count, NULL) != 0)
            ALOGE("result: cannot update %s", get_camera_metadata_tag_name(tag));
    } else if (add_camera_metadata_entry(m, tag, data, count) != 0) {
        ALOGE("result: cannot add %s", get_camera_metadata_tag_name(tag));
    }
}

static void set_u8(camera_metadata_t *m, uint32_t tag, uint8_t v)
{
    set(m, tag, &v, 1);
}

camera_metadata_t *q20_meta_result(const struct q20_cam *cam, const camera_metadata_t *settings,
                                   const struct q20_res *res, int pipeline_depth)
{
    size_t entries = settings ? get_camera_metadata_entry_count(settings) : 0;
    size_t data = settings ? get_camera_metadata_data_count(settings) : 0;
    camera_metadata_t *m = allocate_camera_metadata(entries + 32, data + 512);
    int32_t crop[4];
    int64_t skew;
    float focus = res->focus_diopters;

    if (m == NULL)
        return NULL;
    if (settings != NULL && append_camera_metadata(m, settings) != 0) {
        free_camera_metadata(m);
        return NULL;
    }
    set(m, ANDROID_SENSOR_TIMESTAMP, &res->timestamp_ns, 1);
    set(m, ANDROID_SENSOR_EXPOSURE_TIME, &res->exposure_ns, 1);
    set(m, ANDROID_SENSOR_SENSITIVITY, &res->iso, 1);
    set(m, ANDROID_SENSOR_FRAME_DURATION, &res->frame_ns, 1);
    /* Readout of the active lines: about 90 % of the frame time in every mode of these sensors. */
    skew = res->frame_ns / 10 * 9;
    set(m, ANDROID_SENSOR_ROLLING_SHUTTER_SKEW, &skew, 1);
    set_u8(m, ANDROID_CONTROL_AE_STATE, (uint8_t)res->ae_state);
    set_u8(m, ANDROID_CONTROL_AF_STATE, (uint8_t)res->af_state);
    set_u8(m, ANDROID_CONTROL_AWB_STATE, (uint8_t)res->awb_state);
    set_u8(m, ANDROID_FLASH_STATE, (uint8_t)res->flash_state);
    set_u8(m, ANDROID_LENS_STATE, (uint8_t)res->lens_state);
    set(m, ANDROID_LENS_FOCUS_DISTANCE, &focus, 1);
    set(m, ANDROID_COLOR_CORRECTION_GAINS, res->wb_gains, 4);
    crop[0] = res->crop.x;
    crop[1] = res->crop.y;
    crop[2] = res->crop.w;
    crop[3] = res->crop.h;
    set(m, ANDROID_SCALER_CROP_REGION, crop, 4);
    set_u8(m, ANDROID_REQUEST_PIPELINE_DEPTH, (uint8_t)(pipeline_depth > 0 ? pipeline_depth : 1));
    set_u8(m, ANDROID_STATISTICS_SCENE_FLICKER, ANDROID_STATISTICS_SCENE_FLICKER_NONE);
    /* The modes the HAL used, where it changes what was asked (e.g. a focus mode on a fixed lens). */
    if (cam->cfg.fixed_focus)
        set_u8(m, ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AF_MODE_OFF);
    if (!cam->has_flash)
        set_u8(m, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF);
    /* Triggers are reported back only on the frame that carried them, which the echo does already. */
    return m;
}
