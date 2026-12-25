// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): camera.q20, the camera HAL module. /vendor/lib/hw/camera.q20.so
 *
 * Loaded by android.hardware.camera.provider@2.4-service (legacy wrapper, instance legacy/0) through
 * hw_get_module("camera"): ro.hardware.camera=q20 (camera.prop). Module API 2.4 (set_torch_mode), device API 3.3.
 *
 * Cameras, found once when the provider starts (nothing is powered for that):
 *   "0"  rear: the capture node "q20-rear" (S5K3H7 or OV8835, boot word q20_cam=v4l2), with the torch
 *        as its flash unit when the torch node exists (q20_torch=on). Without the capture node but with the
 *        torch: the torch-only camera of before (back-facing, flash unit, no capability, open fails), so the
 *        flashlight tile keeps working.
 *   next "q20-front" (A2030), when its node exists. No flash unit.
 *   Nothing found: no camera (the provider still starts; no restart loop).
 * Only one camera can be powered at a time (the kernel refuses the second): each capture camera names the
 * other as a conflicting device, so the camera service closes one before it opens the other.
 *
 * The torch (torch.c) works as before: set_torch_mode() switches it for the camera with the flash unit and
 * every change is reported from the torch's own thread. Opening a camera switches the torch off. While the
 * rear camera is open the LED is its flash: the torch is held (no reports; the camera service shows the
 * torch as not available itself), and set_torch_mode() answers -EBUSY.
 *
 * Return values of set_torch_mode() matter: the framework turns -ENOSYS and every value it does not know
 * (also -EIO, -EACCES, -ENODEV) into an IllegalArgumentException, which neither SystemUI nor system_server
 * catches. So the only failures returned are -EINVAL (not the flash camera), -EBUSY (the camera is open) and
 * -EUSERS (the kernel refused or the node could not be written), which become a CameraAccessException.
 *
 * Properties (read when the provider starts):
 *   persist.vendor.camera.q20.hyperfocal  lens DAC code where nothing can be focused on (default 325)
 *   persist.vendor.camera.q20.latency     frames from an exposure write to its first frame (default 2)
 *   persist.vendor.camera.q20.black_rear, .black_front   raw black level, 10-bit (default 64 and 42)
 *   persist.vendor.camera.q20.capture     0: offer the torch-only camera even when capture nodes exist
 *
 * Log tag camera.q20 (logcat -s camera.q20).
 */
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cutils/properties.h>
#include <hardware/camera_common.h>
#include <hardware/hardware.h>
#include <log/log.h>
#include <system/camera_metadata.h>

#include "hal3.h"
#include "torch.h"

#define Q20_MAX_CAMERAS 2

/* -------------------------------------------------------------------- state */

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static struct q20_torch *g_torch;            /* NULL: no torch node */
static struct q20_cam g_cams[Q20_MAX_CAMERAS];
static int g_ncams;
static int g_flash_id = -1;                  /* the camera whose flash unit is the torch */
static pthread_mutex_t g_callbacks_lock = PTHREAD_MUTEX_INITIALIZER;
static const camera_module_callbacks_t *g_callbacks;
static pthread_mutex_t g_open_lock = PTHREAD_MUTEX_INITIALIZER;
static struct q20_cam *g_open;               /* the open capture camera */
static char g_ids[Q20_MAX_CAMERAS][4];

static void report(void *ctx, int on)
{
    const camera_module_callbacks_t *callbacks;
    char id[4];

    (void)ctx;
    pthread_mutex_lock(&g_callbacks_lock);
    callbacks = g_callbacks;
    pthread_mutex_unlock(&g_callbacks_lock);
    if (callbacks == NULL || callbacks->torch_mode_status_change == NULL || g_flash_id < 0) {
        ALOGW("torch %s with no framework callback to tell", on ? "on" : "off");
        return;
    }
    snprintf(id, sizeof(id), "%d", g_flash_id);
    callbacks->torch_mode_status_change(callbacks, id,
                                        on ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
}

/* -------------------------------------------------------------------- the cameras */

/*
 * What belongs to the camera slot, not to the sensor: the rear module comes from two suppliers (Samsung
 * S5K3H7 or OmniVision OV8835 behind the same lens design and the same DRV201 lens driver), so everything a
 * sensor decides (sizes, Bayer order, frame times, exposure, gain and lens ranges) is read from the V4L2 node
 * at run time. Left here: facing, mounting, the optics (the phone's specification: 8 MP f/2.2 autofocus with
 * LED flash, 2 MP fixed-focus front) and the width of the picture on the sensor for the widest mode (S5K3H7:
 * 3280 x 1.12 um; MT9D015: 1612 x 1.75 um), which gives the field of view together with the focal length.
 *
 * The lens codes come from sweeps on a Classic with the OV8835. Up to 260 the lens stays at its stop; from there on
 * it moves out by 0.6 um a code, less towards the end (seen from the picture, which grows with it). Things 3 to 4 m away
 * were sharpest at 324, so infinity is at 316, and 744, the end, is 6 cm. Modules differ by some tens of codes: a search
 * begins well before infinity, and only the place of rest and the distances reported go by these numbers.
 */
struct sensor_facts {
    const char *card;
    int facing, orientation;
    float width_mm, fnumber, focal_mm, min_focus_diopters, hyperfocal_diopters;
    int fixed_focus;
    int focus_first, focus_far, focus_rest; /* lens codes: where a search begins, infinity, the hyperfocal distance */
    int black;  /* raw black level, 10-bit (BB10's tuning, kernel interface notes section 6) */
    const char *model;
};

static const struct sensor_facts k_rear = {
    Q20_CARD_REAR, CAMERA_FACING_BACK, Q20_REAR_ORIENTATION, 3.674f, 2.2f, 3.5f, 16.0f, 0.4f, 0, 220, 316, 325, 64,
    "BlackBerry Classic",
};
static const struct sensor_facts k_front = {
    Q20_CARD_FRONT, CAMERA_FACING_FRONT, Q20_FRONT_ORIENTATION, 2.821f, 2.8f, 1.9f, 0.0f, 0.0f, 1, 0, 0, 0, 42,
    "BlackBerry Classic",
};

static int add_capture_camera(const struct sensor_facts *f, int has_flash)
{
    struct q20_cam *cam = &g_cams[g_ncams];
    struct q20_node_info node;
    struct q20_field quick, whole;
    int rc;

    rc = q20_v4l2_find(&q20_sys_libc, f->card, &node);
    if (rc < 0) {
        ALOGI("no capture node \"%s\" (a kernel without q20_cam=v4l2, or the sensor is absent)", f->card);
        return rc;
    }
    if (q20_engine_pick_modes(&node, &quick, &whole) < 0) {
        ALOGE("%s (%s): no usable sensor mode", f->card, node.path);
        return -EINVAL;
    }
    memset(cam, 0, sizeof(*cam));
    cam->id = g_ncams;
    cam->facing = f->facing;
    cam->orientation = f->orientation;
    cam->capture = 1;
    cam->has_flash = has_flash;
    cam->cfg.sys = &q20_sys_libc;
    cam->cfg.node = node;
    cam->cfg.quick = quick;
    cam->cfg.whole = whole;
    cam->cfg.active_w = whole.w;
    cam->cfg.active_h = whole.h;
    cam->cfg.black = property_get_int32(f->facing == CAMERA_FACING_BACK ? "persist.vendor.camera.q20.black_rear"
                                                                         : "persist.vendor.camera.q20.black_front",
                                        f->black);
    if (cam->cfg.black < 0 || cam->cfg.black > 255)
        cam->cfg.black = f->black;
    cam->cfg.white = 1023;
    cam->cfg.has_flash = has_flash;
    cam->cfg.fixed_focus = f->fixed_focus || !node.focus.present;
    cam->cfg.min_focus_diopters = cam->cfg.fixed_focus ? 0.0f : f->min_focus_diopters;
    cam->cfg.focus_min = f->focus_first > node.focus.min ? f->focus_first : node.focus.min;
    cam->cfg.focus_max = node.focus.max;
    cam->cfg.focus_far = f->focus_far;
    cam->cfg.hyperfocal = property_get_int32("persist.vendor.camera.q20.hyperfocal", f->focus_rest);
    cam->cfg.fnumber = f->fnumber;
    cam->cfg.focal_mm = f->focal_mm;
    cam->cfg.make = "BlackBerry";
    cam->cfg.model = f->model;
    cam->cfg.latency = property_get_int32("persist.vendor.camera.q20.latency", 2);
    if (cam->cfg.latency < 1 || cam->cfg.latency > 6)
        cam->cfg.latency = 2;
    cam->cfg.dgain_max = 2.0f;
    cam->cfg.saturation = 1.25f;
    {
        /* The active array's share of the widest mode, on the sensor width of the slot (square pixels). */
        int widest = 0, k;
        for (k = 0; k < node.n_modes; k++)
            if (node.modes[k].width > widest)
                widest = node.modes[k].width;
        cam->physical_w = f->width_mm * cam->cfg.active_w / (widest > 0 ? widest : cam->cfg.active_w);
        cam->physical_h = cam->physical_w * cam->cfg.active_h / cam->cfg.active_w;
    }
    cam->hyperfocal_diopters = cam->cfg.fixed_focus ? 0.0f : f->hyperfocal_diopters;
    cam->resource_cost = 100;
    if (q20_streams_build(&node, &quick, &whole, &cam->streams) < 0) {
        ALOGE("%s: no output size can be offered", f->card);
        return -EINVAL;
    }
    cam->chars = q20_meta_characteristics(cam);
    if (cam->chars == NULL) {
        ALOGE("%s: characteristics could not be built", f->card);
        return -ENOMEM;
    }
    ALOGI("camera %d: %s-facing %s at %s, %d modes, photos of %dx%d%s, %d JPEG sizes, flash unit %s", cam->id,
          f->facing == CAMERA_FACING_BACK ? "back" : "front", node.card, node.path, node.n_modes, whole.w, whole.h,
          whole.h > quick.h ? " and a quick 16:9 field" : "", cam->streams.n_jpeg, has_flash ? "= the torch" : "none");
    g_ncams++;
    return 0;
}

static void setup(void)
{
    int rc, i, j, capture = property_get_int32("persist.vendor.camera.q20.capture", 1) != 0;

    rc = q20_torch_open(&g_torch, Q20_TORCH_NODE, report, NULL);
    if (rc == -ENOENT)
        ALOGI("no torch node %s (a kernel without q20_torch=on)", Q20_TORCH_NODE);
    else if (rc < 0)
        ALOGE("torch node %s: %s", Q20_TORCH_NODE, strerror(-rc));

    if (!capture || add_capture_camera(&k_rear, g_torch != NULL) < 0) {
        if (g_torch != NULL) {
            struct q20_cam *cam = &g_cams[g_ncams];
            memset(cam, 0, sizeof(*cam));
            cam->id = g_ncams;
            cam->facing = CAMERA_FACING_BACK;
            cam->orientation = Q20_REAR_ORIENTATION;
            cam->has_flash = 1;
            cam->resource_cost = 100;
            cam->chars = q20_meta_torch_only();
            if (cam->chars != NULL) {
                ALOGI("camera %d: back-facing, flash unit = the torch at %s; no image capture", cam->id,
                      Q20_TORCH_NODE);
                g_ncams++;
            }
        }
    }
    if (g_ncams > 0 && g_cams[0].has_flash)
        g_flash_id = 0;
    if (capture)
        add_capture_camera(&k_front, 0);

    /* Capture cameras conflict with each other (one powered sensor at a time). */
    for (i = 0; i < g_ncams; i++)
        snprintf(g_ids[i], sizeof(g_ids[i]), "%d", i);
    for (i = 0; i < g_ncams; i++) {
        if (!g_cams[i].capture)
            continue;
        for (j = 0; j < g_ncams; j++)
            if (j != i && g_cams[j].capture)
                g_cams[i].conflicting[g_cams[i].n_conflicting++] = g_ids[j];
    }
    if (g_ncams == 0)
        ALOGI("no camera: neither a capture node nor the torch");
}

static struct q20_cam *camera_of(int id)
{
    pthread_once(&g_once, setup);
    return id >= 0 && id < g_ncams ? &g_cams[id] : NULL;
}

/* -------------------------------------------------------------------- for hal3.c */

int q20_module_flash(int on)
{
    if (g_torch == NULL)
        return -ENODEV;
    return q20_torch_set(g_torch, on) == 0 ? 0 : -EUSERS;
}

void q20_module_closed(struct q20_cam *cam)
{
    pthread_mutex_lock(&g_open_lock);
    if (cam->has_flash && g_torch != NULL) {
        if (q20_torch_is_on(g_torch))
            q20_torch_set(g_torch, 0);
        q20_torch_hold(g_torch, 0);
    }
    if (g_open == cam)
        g_open = NULL;
    pthread_mutex_unlock(&g_open_lock);
}

/* -------------------------------------------------------------------- module methods */

static int q20_get_number_of_cameras(void)
{
    pthread_once(&g_once, setup);
    return g_ncams;
}

static int q20_get_camera_info(int camera_id, struct camera_info *info)
{
    struct q20_cam *cam = camera_of(camera_id);

    if (cam == NULL || info == NULL)
        return -EINVAL;
    memset(info, 0, sizeof(*info));
    info->facing = cam->facing;
    info->orientation = cam->orientation;
    info->device_version = CAMERA_DEVICE_API_VERSION_3_3;
    info->static_camera_characteristics = cam->chars;
    info->resource_cost = cam->resource_cost;
    info->conflicting_devices = cam->n_conflicting ? cam->conflicting : NULL;
    info->conflicting_devices_length = cam->n_conflicting;
    return 0;
}

static int q20_set_callbacks(const camera_module_callbacks_t *callbacks)
{
    pthread_mutex_lock(&g_callbacks_lock);
    g_callbacks = callbacks;
    pthread_mutex_unlock(&g_callbacks_lock);
    return 0;
}

static int q20_set_torch_mode(const char *camera_id, bool enabled)
{
    int busy;

    pthread_once(&g_once, setup);
    if (g_torch == NULL || g_flash_id < 0 || camera_id == NULL || strcmp(camera_id, g_ids[g_flash_id]) != 0)
        return -EINVAL;
    pthread_mutex_lock(&g_open_lock);
    busy = g_open != NULL && g_open->has_flash;
    pthread_mutex_unlock(&g_open_lock);
    if (busy)
        return -EBUSY;
    return q20_torch_set(g_torch, enabled) == 0 ? 0 : -EUSERS;
}

static int q20_init(void)
{
    pthread_once(&g_once, setup);
    return 0;
}

static int q20_open(const hw_module_t *module, const char *id, hw_device_t **device)
{
    struct q20_cam *cam;
    char *end = NULL;
    long n;
    int rc;

    if (device != NULL)
        *device = NULL;
    if (id == NULL || device == NULL)
        return -EINVAL;
    n = strtol(id, &end, 10);
    cam = end != id && *end == '\0' ? camera_of((int)n) : NULL;
    if (cam == NULL)
        return -EINVAL;
    if (!cam->capture) {
        /* The torch-only camera: a camera that opens takes over its flash unit, so the torch goes off first
         * (the report thread tells the framework), and the open fails. */
        if (g_torch != NULL && q20_torch_is_on(g_torch))
            q20_torch_set(g_torch, 0);
        ALOGI("camera %s: open refused, this camera has no image capture (no capture node)", id);
        return -ENODEV;
    }
    pthread_mutex_lock(&g_open_lock);
    if (g_open != NULL) {
        pthread_mutex_unlock(&g_open_lock);
        ALOGW("camera %s: camera %d is open, only one sensor can run", id, g_open->id);
        return -EUSERS;
    }
    if (g_torch != NULL) {
        if (cam->has_flash) {
            q20_torch_hold(g_torch, 1);
            if (q20_torch_is_on(g_torch))
                q20_torch_set(g_torch, 0);
        } else if (q20_torch_is_on(g_torch)) {
            q20_torch_set(g_torch, 0);
        }
    }
    {
        /* Read at every open: the time zone follows the network and the settings. */
        char tz[PROPERTY_VALUE_MAX];
        property_get("persist.sys.timezone", tz, "");
        cam->cfg.mains_hz = q20_mains_hz(tz);
    }
    rc = q20_hal3_open(cam, module, device);
    if (rc < 0) {
        if (cam->has_flash && g_torch != NULL)
            q20_torch_hold(g_torch, 0);
        pthread_mutex_unlock(&g_open_lock);
        ALOGE("camera %s: open failed: %s", id, strerror(-rc));
        return -ENODEV;
    }
    g_open = cam;
    pthread_mutex_unlock(&g_open_lock);
    return 0;
}

static struct hw_module_methods_t q20_module_methods = {
    .open = q20_open,
};

camera_module_t HAL_MODULE_INFO_SYM __attribute__((visibility("default"))) = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "BlackBerry Classic cameras (V4L2 raw capture, software pipeline) and torch",
        .author = "The bb2droid Authors",
        .methods = &q20_module_methods,
    },
    .get_number_of_cameras = q20_get_number_of_cameras,
    .get_camera_info = q20_get_camera_info,
    .set_callbacks = q20_set_callbacks,
    .get_vendor_tag_ops = NULL,
    .open_legacy = NULL,
    .set_torch_mode = q20_set_torch_mode,
    .init = q20_init,
};
