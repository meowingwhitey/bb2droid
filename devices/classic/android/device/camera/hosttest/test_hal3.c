// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * Host test of the Android side of camera.q20: the static metadata (../metadata.c) for the level it claims and
 * the clients' needs, and the camera3 device (../hal3.c) driven as the camera provider's legacy wrapper drives
 * it, on top of the capture engine and the stand-in driver (fake_v4l2.c) and a stand-in gralloc module with the
 * msm8960 buffer handle. Builds against the real camera_metadata library of AOSP (system/media/camera/src) and
 * the AOSP headers, which run.sh takes from BB2DROID_AOSP_HEADERS (a folder holding hardware/libhardware/include,
 * system/media/camera/{include,src}, system/media/private/camera/include, system/core/libcutils/include,
 * system/core/libsystem/include). Without them this test is skipped (run.sh says so).
 *
 *   test_hal3 [case ...]
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <hardware/camera3.h>
#include <hardware/gralloc.h>
#include <system/camera_metadata.h>
#include <system/graphics.h>

#include "fake_v4l2.h"
#include "hal3.h"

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

/* camera_metadata.c logs a security event through liblog; the stand-in log header has no liblog behind it. */
int android_errorWriteLog(int tag, const char *subtag);
int android_errorWriteLog(int tag, const char *subtag)
{
    (void)tag;
    (void)subtag;
    return 0;
}

/* ------------------------------------------------------------------ stand-ins of the module (camera.c) */

static int g_flash_calls;
int q20_module_flash(int on)
{
    (void)on;
    g_flash_calls++;
    return 0;
}

static int g_closed;
void q20_module_closed(struct q20_cam *cam)
{
    (void)cam;
    g_closed++;
}

/* ------------------------------------------------------------------ stand-in gralloc */

#define MAX_BUFS 64
struct fbuf {
    native_handle_t nh;
    int data[14];
};
static struct {
    struct fbuf h;
    uint8_t *mem;
    size_t size;
    int locked;
} g_bufs[MAX_BUFS];
static int g_nbufs, g_locks, g_unlocks;

static int find_buf(buffer_handle_t h)
{
    int i;
    for (i = 0; i < g_nbufs; i++)
        if ((const native_handle_t *)&g_bufs[i].h == h)
            return i;
    return -1;
}

static int fg_lock(const struct gralloc_module_t *m, buffer_handle_t h, int usage, int l, int t, int w, int hh,
                   void **vaddr)
{
    int i = find_buf(h);
    (void)m; (void)usage; (void)l; (void)t; (void)w; (void)hh;
    if (i < 0)
        return -EINVAL;
    g_bufs[i].locked++;
    g_locks++;
    *vaddr = g_bufs[i].mem;
    return 0;
}

static int fg_unlock(const struct gralloc_module_t *m, buffer_handle_t h)
{
    int i = find_buf(h);
    (void)m;
    if (i < 0 || g_bufs[i].locked <= 0)
        return -EINVAL;
    g_bufs[i].locked--;
    g_unlocks++;
    return 0;
}

static int fg_lock_ycbcr(const struct gralloc_module_t *m, buffer_handle_t h, int usage, int l, int t, int w, int hh,
                         struct android_ycbcr *y)
{
    int i = find_buf(h);
    size_t stride, lines;
    (void)m; (void)usage; (void)l; (void)t; (void)w; (void)hh;
    if (i < 0 || g_bufs[i].h.data[10] != HAL_PIXEL_FORMAT_YCbCr_420_888)
        return -EINVAL;
    stride = (size_t)g_bufs[i].h.data[11];
    lines = (size_t)g_bufs[i].h.data[12];
    g_bufs[i].locked++;
    g_locks++;
    memset(y, 0, sizeof(*y));
    y->y = g_bufs[i].mem;
    y->cr = g_bufs[i].mem + stride * lines;
    y->cb = g_bufs[i].mem + stride * lines + 1;
    y->ystride = stride;
    y->cstride = stride;
    y->chroma_step = 2;
    return 0;
}

static gralloc_module_t g_gralloc;

int hw_get_module(const char *id, const struct hw_module_t **module)
{
    if (strcmp(id, GRALLOC_HARDWARE_MODULE_ID))
        return -ENOENT;
    g_gralloc.lock = fg_lock;
    g_gralloc.unlock = fg_unlock;
    g_gralloc.lock_ycbcr = fg_lock_ycbcr;
    *module = &g_gralloc.common;
    return 0;
}

/* A buffer as gralloc.q20ion would give it: BLOB width = size; images with a padded stride. */
static buffer_handle_t *new_buf(int format, int w, int h)
{
    struct fbuf *b = &g_bufs[g_nbufs].h;
    int stride = format == HAL_PIXEL_FORMAT_BLOB ? w : (w + 31) & ~31;
    size_t size = format == HAL_PIXEL_FORMAT_BLOB ? (size_t)w
                  : format == HAL_PIXEL_FORMAT_YCbCr_420_888 ? (size_t)stride * h * 3 / 2 + stride
                                                             : (size_t)stride * h * 4;
    static buffer_handle_t handles[MAX_BUFS];

    memset(b, 0, sizeof(*b));
    b->nh.version = sizeof(native_handle_t);
    b->nh.numFds = 2;
    b->nh.numInts = 12;
    b->data[2] = 0x676d736d;
    b->data[10] = format;
    b->data[11] = stride;
    b->data[12] = h;
    g_bufs[g_nbufs].mem = calloc(1, size + 64);
    g_bufs[g_nbufs].size = size;
    handles[g_nbufs] = (buffer_handle_t)b;
    return &handles[g_nbufs++];
}

/* ------------------------------------------------------------------ the framework side */

#define MAX_FRAMES 128
static struct {
    pthread_mutex_t lock;
    int results, shutters, errors_request, errors_buffer, errors_device, errors_result, order_bad;
    int64_t shutter_ts[MAX_FRAMES];
    int64_t result_ts[MAX_FRAMES];
    int have_result[MAX_FRAMES];
    int buf_status[MAX_FRAMES][4];
    int release_fence[MAX_FRAMES][4];
    int nbufs[MAX_FRAMES];
    int partial[MAX_FRAMES];
    int shutter_before_result_bad;
    uint8_t ae_state[MAX_FRAMES];
    int has_keys[MAX_FRAMES];
    int last_frame;
    int jpeg_ok[MAX_FRAMES];
} g_fw;

static buffer_handle_t *g_jpeg_handle[MAX_FRAMES];

static void fw_result(const struct camera3_callback_ops *ops, const camera3_capture_result_t *r)
{
    uint32_t f = r->frame_number;
    uint32_t i;

    (void)ops;
    pthread_mutex_lock(&g_fw.lock);
    g_fw.results++;
    if (f < MAX_FRAMES) {
        if (r->result != NULL) {
            camera_metadata_ro_entry_t e;
            static const uint32_t keys[] = {ANDROID_CONTROL_AE_STATE, ANDROID_CONTROL_AF_STATE,
                                            ANDROID_CONTROL_AWB_STATE, ANDROID_CONTROL_AE_MODE,
                                            ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AWB_MODE,
                                            ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, ANDROID_FLASH_STATE,
                                            ANDROID_SENSOR_EXPOSURE_TIME, ANDROID_SCALER_CROP_REGION,
                                            ANDROID_LENS_STATE, ANDROID_REQUEST_PIPELINE_DEPTH};
            size_t k, have = 0;
            g_fw.have_result[f] = 1;
            if (find_camera_metadata_ro_entry(r->result, ANDROID_SENSOR_TIMESTAMP, &e) == 0)
                g_fw.result_ts[f] = e.data.i64[0];
            if (find_camera_metadata_ro_entry(r->result, ANDROID_CONTROL_AE_STATE, &e) == 0)
                g_fw.ae_state[f] = e.data.u8[0];
            for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
                have += find_camera_metadata_ro_entry(r->result, keys[k], &e) == 0;
            g_fw.has_keys[f] = have == sizeof(keys) / sizeof(keys[0]);
            if (!g_fw.shutter_ts[f])
                g_fw.shutter_before_result_bad++;
            if ((int)f <= g_fw.last_frame)
                g_fw.order_bad++;
            g_fw.last_frame = (int)f;
        }
        g_fw.partial[f] = (int)r->partial_result;
        for (i = 0; i < r->num_output_buffers && i < 4; i++) {
            const camera3_stream_buffer_t *b = &r->output_buffers[i];
            g_fw.buf_status[f][i] = b->status;
            g_fw.release_fence[f][i] = b->release_fence;
            if (b->stream->format == HAL_PIXEL_FORMAT_BLOB && b->status == CAMERA3_BUFFER_STATUS_OK) {
                int k = find_buf(*b->buffer);
                if (k >= 0) {
                    camera3_jpeg_blob_t t;
                    memcpy(&t, g_bufs[k].mem + g_bufs[k].size - sizeof(t), sizeof(t));
                    g_fw.jpeg_ok[f] = t.jpeg_blob_id == CAMERA3_JPEG_BLOB_ID && t.jpeg_size > 0 &&
                                      g_bufs[k].mem[0] == 0xFF && g_bufs[k].mem[1] == 0xD8;
                }
            }
        }
        g_fw.nbufs[f] += (int)r->num_output_buffers;
    }
    pthread_mutex_unlock(&g_fw.lock);
}

static void fw_notify(const struct camera3_callback_ops *ops, const camera3_notify_msg_t *m)
{
    (void)ops;
    pthread_mutex_lock(&g_fw.lock);
    if (m->type == CAMERA3_MSG_SHUTTER) {
        g_fw.shutters++;
        if (m->message.shutter.frame_number < MAX_FRAMES)
            g_fw.shutter_ts[m->message.shutter.frame_number] = (int64_t)m->message.shutter.timestamp;
    } else if (m->type == CAMERA3_MSG_ERROR) {
        switch (m->message.error.error_code) {
        case CAMERA3_MSG_ERROR_REQUEST: g_fw.errors_request++; break;
        case CAMERA3_MSG_ERROR_BUFFER: g_fw.errors_buffer++; break;
        case CAMERA3_MSG_ERROR_RESULT: g_fw.errors_result++; break;
        case CAMERA3_MSG_ERROR_DEVICE: g_fw.errors_device++; break;
        default: break;
        }
    }
    pthread_mutex_unlock(&g_fw.lock);
}

static camera3_callback_ops_t g_ops = {.process_capture_result = fw_result, .notify = fw_notify};

static void wait_results(int n, int seconds)
{
    int i;
    for (i = 0; i < seconds * 100; i++) {
        int r;
        pthread_mutex_lock(&g_fw.lock);
        r = g_fw.results;
        pthread_mutex_unlock(&g_fw.lock);
        if (r >= n)
            return;
        usleep(10000);
    }
}

/* ------------------------------------------------------------------ the camera as camera.c builds it */

static struct q20_cam g_cam;

static int make_cam(int rear)
{
    struct q20_cam *cam = &g_cam;

    memset(cam, 0, sizeof(*cam));
    if (q20_v4l2_find(&fake_sys, rear ? Q20_CARD_REAR : Q20_CARD_FRONT, &cam->cfg.node) < 0)
        return -1;
    q20_engine_pick_modes(&cam->cfg.node, &cam->cfg.quick, &cam->cfg.whole);
    cam->id = rear ? 0 : 1;
    cam->facing = rear ? CAMERA_FACING_BACK : CAMERA_FACING_FRONT;
    cam->orientation = rear ? Q20_REAR_ORIENTATION : Q20_FRONT_ORIENTATION;
    cam->capture = 1;
    cam->has_flash = rear;
    cam->cfg.sys = &fake_sys;
    cam->cfg.active_w = cam->cfg.whole.w;
    cam->cfg.active_h = cam->cfg.whole.h;
    cam->cfg.black = rear ? 64 : 42;
    cam->cfg.white = 1023;
    cam->cfg.has_flash = rear;
    cam->cfg.fixed_focus = !cam->cfg.node.focus.present;
    cam->cfg.min_focus_diopters = cam->cfg.fixed_focus ? 0.0f : 16.0f;
    cam->cfg.focus_min = 220;
    cam->cfg.focus_max = cam->cfg.node.focus.max;
    cam->cfg.focus_far = 316;
    cam->cfg.hyperfocal = 325;
    cam->cfg.fnumber = 2.2f;
    cam->cfg.focal_mm = 3.5f;
    cam->cfg.make = "BlackBerry";
    cam->cfg.model = "test";
    cam->cfg.latency = 2;
    cam->cfg.dgain_max = 2.0f;
    cam->cfg.saturation = 1.25f;
    cam->physical_w = 3.674f;
    cam->physical_h = 3.674f * cam->cfg.active_h / cam->cfg.active_w;
    cam->hyperfocal_diopters = 0.5f;
    if (q20_streams_build(&cam->cfg.node, &cam->cfg.quick, &cam->cfg.whole, &cam->streams) < 0)
        return -1;
    cam->chars = q20_meta_characteristics(cam);
    return cam->chars ? 0 : -1;
}

/* ------------------------------------------------------------------ static metadata */

static int count_of(const camera_metadata_t *m, uint32_t tag)
{
    camera_metadata_ro_entry_t e;
    return find_camera_metadata_ro_entry(m, tag, &e) == 0 ? (int)e.count : -1;
}

/* Keys every BACKWARD_COMPATIBLE camera needs (LEGACY level), plus what the old camera API, the Camera2 app,
 * CameraX and Open Camera read without a check (research notes), with the least count each must have. */
static const struct {
    uint32_t tag;
    int min;
} k_required[] = {
    {ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES, 1},
    {ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, 1},
    {ANDROID_CONTROL_AE_AVAILABLE_MODES, 1},
    {ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, 2},
    {ANDROID_CONTROL_AE_COMPENSATION_RANGE, 2},
    {ANDROID_CONTROL_AE_COMPENSATION_STEP, 1},
    {ANDROID_CONTROL_AE_LOCK_AVAILABLE, 1},
    {ANDROID_CONTROL_AF_AVAILABLE_MODES, 1},
    {ANDROID_CONTROL_AVAILABLE_EFFECTS, 1},
    {ANDROID_CONTROL_AVAILABLE_MODES, 1},
    {ANDROID_CONTROL_AVAILABLE_SCENE_MODES, 1},
    {ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, 1},
    {ANDROID_CONTROL_AWB_AVAILABLE_MODES, 1},
    {ANDROID_CONTROL_AWB_LOCK_AVAILABLE, 1},
    {ANDROID_CONTROL_MAX_REGIONS, 3},
    {ANDROID_EDGE_AVAILABLE_EDGE_MODES, 1},
    {ANDROID_FLASH_INFO_AVAILABLE, 1},
    {ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, 1},
    {ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, 4},
    {ANDROID_JPEG_MAX_SIZE, 1},
    {ANDROID_LENS_FACING, 1},
    {ANDROID_LENS_INFO_AVAILABLE_APERTURES, 1},
    {ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES, 1},
    {ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, 1},
    {ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION, 1},
    {ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, 1},
    {ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, 1},
    {ANDROID_REQUEST_AVAILABLE_CAPABILITIES, 1},
    {ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, 1},
    {ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, 1},
    {ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, 1},
    {ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, 3},
    {ANDROID_REQUEST_PARTIAL_RESULT_COUNT, 1},
    {ANDROID_REQUEST_PIPELINE_MAX_DEPTH, 1},
    {ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, 1},
    {ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, 4},
    {ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, 4},
    {ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, 4},
    {ANDROID_SCALER_CROPPING_TYPE, 1},
    {ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES, 1},
    {ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, 4},
    {ANDROID_SENSOR_INFO_PHYSICAL_SIZE, 2},
    {ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, 2},
    {ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, 1},
    {ANDROID_SENSOR_INFO_WHITE_LEVEL, 1},
    {ANDROID_SENSOR_ORIENTATION, 1},
    {ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, 1},
    {ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES, 1},
    {ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, 1},
    {ANDROID_SYNC_MAX_LATENCY, 1},
};

static void check_chars(const camera_metadata_t *m, int rear)
{
    camera_metadata_ro_entry_t e, keys, mins, stalls;
    size_t i, k;
    int found;

    CHECK(validate_camera_metadata_structure(m, NULL) == 0, "metadata structure");
    for (i = 0; i < sizeof(k_required) / sizeof(k_required[0]); i++)
        CHECK(count_of(m, k_required[i].tag) >= k_required[i].min, "%s: %d values",
              get_camera_metadata_tag_name(k_required[i].tag), count_of(m, k_required[i].tag));
    find_camera_metadata_ro_entry(m, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &e);
    CHECK(e.data.u8[0] == ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY, "level %d", e.data.u8[0]);
    find_camera_metadata_ro_entry(m, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, &e);
    CHECK(e.count == 1 && e.data.u8[0] == ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE,
          "capabilities: BACKWARD_COMPATIBLE alone");
    /* Every key present is listed, and every listed key is present. */
    find_camera_metadata_ro_entry(m, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, &keys);
    CHECK(keys.count == get_camera_metadata_entry_count(m), "%zu keys listed, %zu present", keys.count,
          get_camera_metadata_entry_count(m));
    for (k = 0; k < keys.count; k++)
        CHECK(count_of(m, (uint32_t)keys.data.i32[k]) >= 0, "listed but absent: %s",
              get_camera_metadata_tag_name((uint32_t)keys.data.i32[k]));
    /* Stream map: an IMPLEMENTATION_DEFINED output at 30 fps no larger than 1920x1080 and one within 352x288
     * (the old camera API's video limit without profiles), YUV_420_888 and BLOB outputs; both duration tables
     * cover every configuration. */
    find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e);
    find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, &mins);
    find_camera_metadata_ro_entry(m, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, &stalls);
    CHECK(e.count % 4 == 0 && mins.count == e.count && stalls.count == e.count, "stream map %zu %zu %zu", e.count,
          mins.count, stalls.count);
    {
        int priv30 = 0, small = 0, yuv = 0, blob = 0;
        for (i = 0; i + 4 <= e.count; i += 4) {
            int32_t f = e.data.i32[i], w = e.data.i32[i + 1], h = e.data.i32[i + 2];
            found = 0;
            for (k = 0; k + 4 <= mins.count; k += 4)
                if (mins.data.i64[k] == f && mins.data.i64[k + 1] == w && mins.data.i64[k + 2] == h) {
                    found = 1;
                    if (f == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED && mins.data.i64[k + 3] <= 33370000 &&
                        (long)w * h <= 1920 * 1080)
                        priv30 = 1;
                    if (f == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED && mins.data.i64[k + 3] <= 33370000 &&
                        (long)w * h <= 352 * 288)
                        small = 1;
                }
            CHECK(found, "no min frame duration for 0x%x %dx%d", f, w, h);
            CHECK(e.data.i32[i + 3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT, "outputs only");
            yuv |= f == HAL_PIXEL_FORMAT_YCbCr_420_888;
            blob |= f == HAL_PIXEL_FORMAT_BLOB;
        }
        CHECK(priv30 && small && yuv && blob, "preview at 30 fps %d, small preview %d, YUV %d, JPEG %d", priv30, small,
              yuv, blob);
    }
    /* Every fps range ends at 30 at most (the old camera API's preview range). */
    find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e);
    for (i = 0; i + 2 <= e.count; i += 2)
        CHECK(e.data.i32[i] <= e.data.i32[i + 1] && e.data.i32[i + 1] <= 30, "fps range %d-%d", e.data.i32[i],
              e.data.i32[i + 1]);
    find_camera_metadata_ro_entry(m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &e);
    CHECK(rear ? (e.count == 1 && e.data.f[0] > 0.0f) : (e.count == 1 && e.data.f[0] == 0.0f),
          "minimum focus distance (0: fixed focus)");
    find_camera_metadata_ro_entry(m, ANDROID_FLASH_INFO_AVAILABLE, &e);
    CHECK(e.data.u8[0] == (rear ? 1 : 0), "flash unit");
    /* As measured on the phone: both pictures upright with no rotation. */
    find_camera_metadata_ro_entry(m, ANDROID_SENSOR_ORIENTATION, &e);
    CHECK(e.count == 1 && e.data.i32[0] == 0, "sensor orientation 0: %d", e.count ? e.data.i32[0] : -1);
    find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_AVAILABLE_MODES, &e);
    CHECK(rear ? e.count == 3 : e.count == 1, "AE modes: with the flash ON, AUTO_FLASH, ALWAYS_FLASH; else ON");
}

static void check_templates(void)
{
    camera_metadata_ro_entry_t req;
    int t;
    size_t k, n;

    find_camera_metadata_ro_entry(g_cam.chars, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, &req);
    for (t = CAMERA3_TEMPLATE_PREVIEW; t < CAMERA3_TEMPLATE_COUNT; t++) {
        camera_metadata_t *m = q20_meta_template(&g_cam, t);
        if (t == CAMERA3_TEMPLATE_ZERO_SHUTTER_LAG || t == CAMERA3_TEMPLATE_MANUAL) {
            CHECK(m == NULL, "template %d not offered", t);
            continue;
        }
        CHECK(m != NULL, "template %d", t);
        if (m == NULL)
            continue;
        for (n = 0; n < get_camera_metadata_entry_count(m); n++) {
            camera_metadata_ro_entry_t e;
            int listed = 0;
            get_camera_metadata_ro_entry(m, n, &e);
            for (k = 0; k < req.count; k++)
                listed |= req.data.i32[k] == (int32_t)e.tag;
            CHECK(listed, "template %d key %s is not a request key", t, get_camera_metadata_tag_name(e.tag));
        }
        free_camera_metadata(m);
    }
}

static void case_static_rear(void)
{
    fake_reset(1, 1, NULL, NULL);
    CHECK(make_cam(1) == 0, "rear camera");
    if (g_cam.chars == NULL)
        return;
    check_chars(g_cam.chars, 1);
    check_templates();
}

static void case_static_front(void)
{
    fake_reset(1, 1, NULL, NULL);
    CHECK(make_cam(0) == 0, "front camera");
    if (g_cam.chars == NULL)
        return;
    check_chars(g_cam.chars, 0);
    check_templates();
}

static void case_static_torch_only(void)
{
    camera_metadata_t *m = q20_meta_torch_only();
    camera_metadata_ro_entry_t e;

    CHECK(m != NULL && validate_camera_metadata_structure(m, NULL) == 0, "torch-only metadata");
    if (m == NULL)
        return;
    CHECK(count_of(m, ANDROID_REQUEST_AVAILABLE_CAPABILITIES) == 0, "no capability (as before)");
    find_camera_metadata_ro_entry(m, ANDROID_FLASH_INFO_AVAILABLE, &e);
    CHECK(e.data.u8[0] == 1, "flash unit");
    find_camera_metadata_ro_entry(m, ANDROID_SENSOR_ORIENTATION, &e);
    CHECK(e.count == 1 && e.data.i32[0] == Q20_REAR_ORIENTATION, "the rear camera's orientation: %d",
          e.count ? e.data.i32[0] : -1);
    find_camera_metadata_ro_entry(m, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, &e);
    CHECK(e.count == 11, "11 keys listed as before: %zu", e.count);
    free_camera_metadata(m);
}

/* ------------------------------------------------------------------ the device, driven as the wrapper does */

static camera3_device_t *open_dev(void)
{
    hw_device_t *d = NULL;
    static hw_module_t module;
    int rc;

    memset(&g_fw, 0, sizeof(g_fw));
    g_fw.last_frame = -1;
    pthread_mutex_init(&g_fw.lock, NULL);
    rc = q20_hal3_open(&g_cam, &module, &d);
    CHECK(rc == 0 && d != NULL, "open: %d", rc);
    if (d == NULL)
        return NULL;
    CHECK(d->version == CAMERA_DEVICE_API_VERSION_3_3, "device API 3.3");
    CHECK(((camera3_device_t *)d)->ops->initialize((camera3_device_t *)d, &g_ops) == 0, "initialize");
    return (camera3_device_t *)d;
}

static camera3_stream_t g_preview, g_yuv, g_jpeg;

static int configure(camera3_device_t *dev, int with_jpeg)
{
    camera3_stream_t *list[3];
    camera3_stream_configuration_t c;

    memset(&g_preview, 0, sizeof(g_preview));
    g_preview.stream_type = CAMERA3_STREAM_OUTPUT;
    g_preview.width = 960;
    g_preview.height = 720;
    g_preview.format = HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
    g_preview.usage = GRALLOC_USAGE_HW_TEXTURE;
    g_yuv = g_preview;
    g_yuv.width = 320;
    g_yuv.height = 240;
    g_yuv.format = HAL_PIXEL_FORMAT_YCbCr_420_888;
    g_yuv.usage = GRALLOC_USAGE_SW_READ_OFTEN;
    g_jpeg = g_preview;
    g_jpeg.width = (uint32_t)g_cam.streams.jpeg[0].w;
    g_jpeg.height = (uint32_t)g_cam.streams.jpeg[0].h;
    g_jpeg.format = HAL_PIXEL_FORMAT_BLOB;
    g_jpeg.data_space = HAL_DATASPACE_V0_JFIF;
    list[0] = &g_preview;
    list[1] = &g_yuv;
    list[2] = &g_jpeg;
    memset(&c, 0, sizeof(c));
    c.num_streams = with_jpeg ? 3 : 2;
    c.streams = list;
    c.operation_mode = CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE;
    return dev->ops->configure_streams(dev, &c);
}

static int submit(camera3_device_t *dev, uint32_t frame, const camera_metadata_t *settings, int with_jpeg,
                  int fence)
{
    camera3_stream_buffer_t b[3];
    camera3_capture_request_t r;
    int n = 0;

    memset(b, 0, sizeof(b));
    b[n].stream = &g_preview;
    b[n].buffer = new_buf(HAL_PIXEL_FORMAT_RGBA_8888, g_preview.width, g_preview.height);
    b[n].acquire_fence = fence;
    b[n++].release_fence = -1;
    if (g_yuv.width != 0) {
        b[n].stream = &g_yuv;
        b[n].buffer = new_buf(HAL_PIXEL_FORMAT_YCbCr_420_888, g_yuv.width, g_yuv.height);
        b[n].acquire_fence = -1;
        b[n++].release_fence = -1;
    }
    if (with_jpeg) {
        b[n].stream = &g_jpeg;
        b[n].buffer = new_buf(HAL_PIXEL_FORMAT_BLOB, g_cam.streams.jpeg_max_bytes, 1);
        g_jpeg_handle[frame] = b[n].buffer;
        b[n].acquire_fence = -1;
        b[n++].release_fence = -1;
    }
    memset(&r, 0, sizeof(r));
    r.frame_number = frame;
    r.settings = settings;
    r.num_output_buffers = (uint32_t)n;
    r.output_buffers = b;
    return dev->ops->process_capture_request(dev, &r);
}

static void case_device_flow(void)
{
    camera3_device_t *dev;
    const camera_metadata_t *preview, *still;
    uint32_t f;
    int p[2];

    fake_reset(1, 1, NULL, NULL);
    if (make_cam(1) < 0)
        return;
    dev = open_dev();
    if (dev == NULL)
        return;
    preview = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    still = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_STILL_CAPTURE);
    CHECK(preview && still, "templates");
    CHECK(dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_ZERO_SHUTTER_LAG) == NULL, "no ZSL");
    CHECK(configure(dev, 1) == 0, "configure preview + YUV + JPEG");
    CHECK(g_preview.format == HAL_PIXEL_FORMAT_RGBA_8888, "IMPLEMENTATION_DEFINED becomes RGBA_8888: 0x%x",
          g_preview.format);
    CHECK(g_preview.max_buffers >= 1 && g_yuv.max_buffers >= 1 && g_jpeg.max_buffers >= 1, "max_buffers");
    CHECK((g_preview.usage & GRALLOC_USAGE_SW_WRITE_OFTEN) && (g_jpeg.usage & GRALLOC_USAGE_SW_WRITE_OFTEN),
          "CPU write usage");
    /* A fence that has signalled (a pipe with a byte in it), on the first request. */
    CHECK(pipe(p) == 0 && write(p[1], "x", 1) == 1, "pipe");
    CHECK(submit(dev, 0, preview, 0, p[0]) == 0, "request 0");
    for (f = 1; f < 20; f++)
        CHECK(submit(dev, f, NULL, 0, -1) == 0, "request %u", f);
    CHECK(submit(dev, 20, still, 1, -1) == 0, "still request");
    CHECK(submit(dev, 21, preview, 0, -1) == 0, "request 21");
    wait_results(22, 15);
    CHECK(g_fw.results == 22 && g_fw.shutters == 22, "results %d shutters %d", g_fw.results, g_fw.shutters);
    CHECK(g_fw.order_bad == 0 && g_fw.shutter_before_result_bad == 0, "order %d, shutter late %d", g_fw.order_bad,
          g_fw.shutter_before_result_bad);
    for (f = 0; f < 22; f++) {
        int nb = f == 20 ? 3 : 2, i;
        CHECK(g_fw.have_result[f] && g_fw.partial[f] == 1 && g_fw.nbufs[f] == nb, "frame %u: result %d partial %d "
              "buffers %d", f, g_fw.have_result[f], g_fw.partial[f], g_fw.nbufs[f]);
        CHECK(g_fw.result_ts[f] == g_fw.shutter_ts[f] && g_fw.result_ts[f] > 0, "frame %u: sensor timestamp equals "
              "the shutter's", f);
        CHECK(g_fw.has_keys[f], "frame %u: result keys the clients wait on", f);
        for (i = 0; i < nb; i++)
            CHECK(g_fw.buf_status[f][i] == CAMERA3_BUFFER_STATUS_OK && g_fw.release_fence[f][i] == -1,
                  "frame %u buffer %d: status %d fence %d", f, i, g_fw.buf_status[f][i], g_fw.release_fence[f][i]);
    }
    CHECK(g_fw.jpeg_ok[20], "JPEG with the blob trailer at the end of the buffer");
    CHECK(fcntl(p[0], F_GETFD) < 0, "the waited acquire fence was closed by the HAL");
    CHECK(g_locks == g_unlocks, "every lock unlocked: %d %d", g_locks, g_unlocks);
    CHECK(g_fw.errors_request + g_fw.errors_buffer + g_fw.errors_device == 0, "no error");
    close(p[1]);
    dev->common.close(&dev->common);
    CHECK(g_closed == 1, "the module heard of the close");
}

/*
 * The camera API of old apps (the camera service's Camera2Client) opens the preview alone and adds the JPEG stream
 * when a photo is taken: the preview comes back as the wrapper of a 3.3 device keeps it, with the format this HAL
 * gave it and not the one it was asked for.
 */
static void case_device_add_jpeg(void)
{
    camera3_device_t *dev;
    const camera_metadata_t *preview, *still;
    camera3_stream_t *list[2] = {&g_preview, &g_jpeg};
    camera3_stream_configuration_t c;
    camera3_stream_t other;

    fake_reset(1, 1, NULL, NULL);
    if (make_cam(1) < 0)
        return;
    dev = open_dev();
    if (dev == NULL)
        return;
    preview = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    still = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_STILL_CAPTURE);
    CHECK(configure(dev, 0) == 0, "configure preview + YUV");
    CHECK(submit(dev, 0, preview, 0, -1) == 0, "request 0");
    wait_results(1, 10);
    CHECK(g_preview.format == HAL_PIXEL_FORMAT_RGBA_8888, "format 0x%x", g_preview.format);
    /* Without the YUV stream, with a JPEG one; then once more, as every later photo does. */
    memset(&c, 0, sizeof(c));
    c.num_streams = 2;
    c.streams = list;
    c.operation_mode = CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE;
    CHECK(dev->ops->configure_streams(dev, &c) == 0, "the preview stream, kept, and a JPEG stream");
    CHECK(dev->ops->configure_streams(dev, &c) == 0, "both kept");
    CHECK(g_preview.format == HAL_PIXEL_FORMAT_RGBA_8888 && g_preview.max_buffers >= 1, "preview: format 0x%x",
          g_preview.format);
    CHECK(configure(dev, 1) == 0, "all three");
    CHECK(submit(dev, 1, still, 1, -1) == 0, "still request");
    wait_results(2, 15);
    CHECK(g_fw.results == 2 && g_fw.jpeg_ok[1], "results %d, JPEG %d", g_fw.results, g_fw.jpeg_ok[1]);
    /* A new stream that asks for RGBA_8888 by itself is still not one of ours. */
    memset(&other, 0, sizeof(other));
    other.stream_type = CAMERA3_STREAM_OUTPUT;
    other.width = 960;
    other.height = 720;
    other.format = HAL_PIXEL_FORMAT_RGBA_8888;
    list[0] = &other;
    c.num_streams = 1;
    CHECK(dev->ops->configure_streams(dev, &c) == -EINVAL, "a new RGBA_8888 stream is refused");
    dev->common.close(&dev->common);
}

/* Outputs with a 4:3, square or upright picture come from the whole height of the sensor, a 16:9 one from the
 * quick mode; new sizes in an open camera change from one to the other. */
static void case_device_field(void)
{
    static const struct {
        uint32_t pw, ph, jw, jh;
        int mode;
    } s[] = {
        {1280, 720, 3280, 1852, 0}, {960, 720, 3280, 2464, 3}, {720, 720, 2464, 2464, 3},
        {1280, 720, 1920, 1080, 0}, {540, 720, 1848, 2464, 3},
    };
    struct fake_cam *rear;
    camera3_device_t *dev;
    const camera_metadata_t *preview, *still;
    camera3_stream_t *list[2] = {&g_preview, &g_jpeg};
    camera3_stream_configuration_t c;
    uint32_t f = 0;
    size_t i;

    fake_reset(1, 1, &rear, NULL);
    if (make_cam(1) < 0)
        return;
    dev = open_dev();
    if (dev == NULL)
        return;
    preview = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    still = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_STILL_CAPTURE);
    for (i = 0; i < sizeof(s) / sizeof(s[0]); i++) {
        CHECK(configure(dev, 1) == 0, "fresh streams");
        g_preview.format = HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
        g_preview.width = s[i].pw;
        g_preview.height = s[i].ph;
        g_jpeg.width = s[i].jw;
        g_jpeg.height = s[i].jh;
        g_yuv.width = 0;
        memset(&c, 0, sizeof(c));
        c.num_streams = 2;
        c.streams = list;
        c.operation_mode = CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE;
        CHECK(dev->ops->configure_streams(dev, &c) == 0, "preview %ux%u, photo %ux%u", s[i].pw, s[i].ph, s[i].jw,
              s[i].jh);
        CHECK(submit(dev, f++, preview, 0, -1) == 0, "a preview request");
        wait_results((int)f, 10);
        CHECK(rear->mode == s[i].mode, "preview %ux%u: mode %d, not %d", s[i].pw, s[i].ph, rear->mode, s[i].mode);
        CHECK(submit(dev, f++, still, 1, -1) == 0, "a photo request");
        CHECK(submit(dev, f++, preview, 0, -1) == 0, "a preview request after it");
        wait_results((int)f, 15);
        CHECK(g_fw.jpeg_ok[f - 2], "photo %ux%u", s[i].jw, s[i].jh);
        CHECK(rear->mode == s[i].mode, "after the photo: mode %d, not %d", rear->mode, s[i].mode);
    }
    CHECK(g_fw.errors_request + g_fw.errors_buffer + g_fw.errors_device == 0, "no error");
    dev->common.close(&dev->common);
}

static void case_device_flush_and_errors(void)
{
    camera3_device_t *dev;
    const camera_metadata_t *preview;
    uint32_t f;
    int p[2], flushed = 0;
    camera3_capture_request_t r;

    fake_reset(1, 1, NULL, NULL);
    if (make_cam(1) < 0)
        return;
    dev = open_dev();
    if (dev == NULL)
        return;
    preview = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    /* Bad configurations are refused. */
    {
        camera3_stream_t s, *l[1] = {&s};
        memset(&s, 0, sizeof(s));
        camera3_stream_configuration_t c;
        memset(&c, 0, sizeof(c));
        c.num_streams = 1;
        c.streams = l;
        c.operation_mode = CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE;
        s.stream_type = CAMERA3_STREAM_OUTPUT;
        s.format = HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
        s.width = 1234;
        s.height = 567;
        CHECK(dev->ops->configure_streams(dev, &c) == -EINVAL, "unknown size refused");
        s.width = 640;
        s.height = 480;
        s.stream_type = CAMERA3_STREAM_INPUT;
        CHECK(dev->ops->configure_streams(dev, &c) == -EINVAL, "input stream refused");
    }
    CHECK(configure(dev, 0) == 0, "configure");
    memset(&r, 0, sizeof(r));
    r.frame_number = 0;
    CHECK(dev->ops->process_capture_request(dev, &r) == -EINVAL, "a request without buffers is refused");
    /* An acquire fence that never signals: the buffer comes back failed with the fence as release fence. */
    CHECK(pipe(p) == 0, "pipe");
    CHECK(submit(dev, 0, preview, 0, p[0]) == 0, "request with a stuck fence");
    wait_results(1, 10);
    CHECK(g_fw.buf_status[0][0] == CAMERA3_BUFFER_STATUS_ERROR && g_fw.release_fence[0][0] == p[0],
          "stuck fence: status %d release fence %d (want %d)", g_fw.buf_status[0][0], g_fw.release_fence[0][0], p[0]);
    CHECK(g_fw.buf_status[0][1] == CAMERA3_BUFFER_STATUS_OK, "the other buffer of that request is fine");
    CHECK(g_fw.errors_buffer == 1, "ERROR_BUFFER for it: %d", g_fw.errors_buffer);
    /* Flush with requests queued: every one back, in order. */
    for (f = 1; f < 6; f++)
        submit(dev, f, NULL, 0, -1);
    CHECK(dev->ops->flush(dev) == 0, "flush");
    CHECK(g_fw.results == 6, "every request back when flush returns: %d", g_fw.results);
    /* Not started: ERROR_REQUEST, no metadata. The one in progress may come back with metadata and failed
     * buffers instead (its outputs after the flush are dropped). */
    for (f = 1; f < 6; f++)
        flushed += g_fw.buf_status[f][0] == CAMERA3_BUFFER_STATUS_ERROR && !g_fw.have_result[f];
    CHECK(g_fw.errors_request == flushed && flushed >= 3, "ERROR_REQUEST for each flushed one: %d %d",
          g_fw.errors_request, flushed);
    CHECK(g_fw.order_bad == 0, "in order");
    close(p[1]);
    dev->common.close(&dev->common);
}

static void case_device_dead_camera(void)
{
    camera3_device_t *dev;
    const camera_metadata_t *preview;
    struct fake_cam *rear;
    uint32_t f;

    fake_reset(1, 1, &rear, NULL);
    if (make_cam(1) < 0)
        return;
    rear->streamon_eio = 1000;
    dev = open_dev();
    if (dev == NULL)
        return;
    preview = dev->ops->construct_default_request_settings(dev, CAMERA3_TEMPLATE_PREVIEW);
    CHECK(configure(dev, 0) == 0, "configure");
    for (f = 0; f < 4; f++)
        submit(dev, f, f ? NULL : preview, 0, -1);
    wait_results(4, 15);
    CHECK(g_fw.results == 4 && g_fw.errors_request == 4 && g_fw.shutters == 0, "results %d, ERROR_REQUEST %d, "
          "shutters %d", g_fw.results, g_fw.errors_request, g_fw.shutters);
    CHECK(g_fw.errors_device == 1, "ERROR_DEVICE once: %d", g_fw.errors_device);
    CHECK(g_fw.buf_status[3][0] == CAMERA3_BUFFER_STATUS_ERROR && !g_fw.have_result[3], "no metadata, buffers failed");
    dev->common.close(&dev->common);
}

/* ------------------------------------------------------------------ runner */

static const struct {
    const char *name;
    void (*run)(void);
} k_cases[] = {
    {"static_rear", case_static_rear},
    {"static_front", case_static_front},
    {"static_torch_only", case_static_torch_only},
    {"device_flow", case_device_flow},
    {"device_add_jpeg", case_device_add_jpeg},
    {"device_field", case_device_field},
    {"device_flush_and_errors", case_device_flush_and_errors},
    {"device_dead_camera", case_device_dead_camera},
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
