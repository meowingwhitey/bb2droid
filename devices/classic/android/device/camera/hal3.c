// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): the camera3 device of camera.q20 (device API 3.3), between the camera provider's
 * legacy wrapper and the capture engine (engine.h).
 *
 * Streams:  IMPLEMENTATION_DEFINED outputs become RGBA_8888 (the format override of configure_streams): what
 *           gralloc.q20ion allocates for that format anyway, what the GPU composes and samples, and a layout
 *           the software video encoder can read (it cannot read an implementation-defined one). A stream kept
 *           from one configuration to the next comes back with that format: the camera service hands a device
 *           below 3.5 the format the HAL chose (an old app's photo adds the JPEG stream to its running preview).
 *           YCbCr_420_888 outputs are written through the gralloc's lock_ycbcr (CPU-only YUV buffers).
 *           BLOB outputs get a JPEG and the camera3_jpeg_blob trailer at the end of the buffer.
 *           At most 3 processed outputs and 1 JPEG; no input, no rotation, no high-speed mode.
 * Buffers:  the wrapper imports them with the mapper, so gralloc0's registerBuffer has mapped them in this
 *           process; this file waits for the acquire fence (and closes it), locks with the gralloc module,
 *           and reads the stride from the msm8960 buffer handle of gralloc.q20ion.
 * Results:  one final result per frame (partial result count 1) with the sensor timestamp equal to the
 *           shutter's, in frame order (one capture thread). No frame: ERROR_REQUEST and every buffer back with
 *           the error status (fence returned unwaited). An output not filled: ERROR_BUFFER for its stream.
 *           A camera that stopped delivering: ERROR_DEVICE (the framework closes it).
 */
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <hardware/camera3.h>
#include <hardware/gralloc.h>
#include <hardware/hardware.h>
#include <log/log.h>
#include <system/camera_metadata.h>
#include <system/graphics.h>

#include "hal3.h"

/* Our streams carry one of these in priv. */
static int k_mark_image, k_mark_jpeg;

struct hdev {
    camera3_device_t base;
    struct q20_cam *cam;
    const camera3_callback_ops_t *cb;
    const gralloc_module_t *gralloc;
    struct q20_engine *eng;
    pthread_mutex_t lock;          /* settings, counters */
    camera_metadata_t *settings;   /* the last settings a request carried */
    camera_metadata_t *templates[CAMERA3_TEMPLATE_COUNT];
    int configured;
    int in_flight;
    int device_error;
    uint32_t frames, errors;
};

struct hreq {
    struct q20_req r;              /* first: the engine hands this pointer back */
    struct hdev *dev;
    camera_metadata_t *settings;
    camera3_stream_buffer_t bufs[Q20_MAX_OUTPUTS];
    int waited[Q20_MAX_OUTPUTS];   /* acquire fence waited for and closed */
    int locked[Q20_MAX_OUTPUTS];
    size_t blob_size[Q20_MAX_OUTPUTS];
    uint8_t *blob[Q20_MAX_OUTPUTS];
    int depth;
};

static struct hdev *dev_of(const camera3_device_t *d)
{
    return d ? (struct hdev *)d->priv : NULL;
}

/* ------------------------------------------------------------------ buffers */

/* gralloc.q20ion's buffer handle: the msm8960 display HAL's layout (2 fds, 12 ints, magic 'gmsm'). */
#define MSM_MAGIC 0x676d736d
static int msm_handle(buffer_handle_t h, int *format, int *stride)
{
    const native_handle_t *n = h;

    if (n == NULL || n->version != (int)sizeof(native_handle_t) || n->numFds != 2 || n->numInts != 12 ||
        n->data[2] != MSM_MAGIC)
        return -1;
    *format = n->data[10];
    *stride = n->data[11];
    return 0;
}

static int wait_fence(int fd)
{
    struct pollfd p = {fd, POLLIN, 0};
    int rc;

    do {
        rc = poll(&p, 1, 3000);
    } while (rc < 0 && errno == EINTR);
    return rc == 1 && !(p.revents & (POLLERR | POLLNVAL)) ? 0 : -ETIMEDOUT;
}

static int g_lock(void *ctx, struct q20_req *r, int i, struct q20_image *img, uint8_t **blob, size_t *cap)
{
    struct hreq *q = (struct hreq *)r;
    struct hdev *d = q->dev;
    camera3_stream_buffer_t *b = &q->bufs[i];
    buffer_handle_t h = *b->buffer;
    int fmt = b->stream->format, stride = (int)b->stream->width, rc;
    void *p = NULL;

    (void)ctx;
    if (b->acquire_fence >= 0) {
        if (wait_fence(b->acquire_fence) < 0) {
            ALOGE("frame %u: the acquire fence of output %d did not signal", r->frame_number, i);
            return -ETIMEDOUT; /* the fence goes back as the release fence */
        }
        close(b->acquire_fence);
        b->acquire_fence = -1;
    }
    q->waited[i] = 1;
    if (d->gralloc == NULL)
        return -ENODEV;
    if (msm_handle(h, &fmt, &stride) < 0 && fmt == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED)
        fmt = HAL_PIXEL_FORMAT_RGBA_8888;

    if (r->out[i].kind == Q20_OUT_JPEG) {
        /* A BLOB buffer is "width" bytes (gralloc.q20ion keeps that in the handle; the mapping is page-rounded). */
        size_t size = msm_handle(h, &fmt, &stride) == 0 ? (size_t)stride : (size_t)d->cam->streams.jpeg_max_bytes;
        if (size < 4096)
            return -EINVAL;
        rc = d->gralloc->lock(d->gralloc, h, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, (int)size, 1, &p);
        if (rc != 0 || p == NULL)
            return rc ? rc : -EINVAL;
        q->locked[i] = 1;
        q->blob[i] = p;
        q->blob_size[i] = size;
        *blob = p;
        *cap = size - sizeof(camera3_jpeg_blob_t);
        return 0;
    }
    switch (fmt) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
    case HAL_PIXEL_FORMAT_RGBX_8888:
    case HAL_PIXEL_FORMAT_BGRA_8888:
        rc = d->gralloc->lock(d->gralloc, h, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, (int)b->stream->width,
                              (int)b->stream->height, &p);
        if (rc != 0 || p == NULL)
            return rc ? rc : -EINVAL;
        q->locked[i] = 1;
        img->kind = fmt == HAL_PIXEL_FORMAT_BGRA_8888 ? Q20_IMG_BGRA
                    : fmt == HAL_PIXEL_FORMAT_RGBX_8888 ? Q20_IMG_RGBX : Q20_IMG_RGBA;
        img->data = p;
        img->stride = (stride >= (int)b->stream->width ? stride : (int)b->stream->width) * 4;
        return 0;
    case HAL_PIXEL_FORMAT_YCbCr_420_888:
    case HAL_PIXEL_FORMAT_YCrCb_420_SP:
    case HAL_PIXEL_FORMAT_YV12: {
        struct android_ycbcr y;
        if (d->gralloc->lock_ycbcr == NULL)
            return -ENOTSUP;
        memset(&y, 0, sizeof(y));
        rc = d->gralloc->lock_ycbcr(d->gralloc, h, GRALLOC_USAGE_SW_WRITE_OFTEN, 0, 0, (int)b->stream->width,
                                    (int)b->stream->height, &y);
        if (rc != 0 || y.y == NULL || y.cb == NULL || y.cr == NULL)
            return rc ? rc : -EINVAL;
        q->locked[i] = 1;
        img->kind = Q20_IMG_YUV420;
        img->y = y.y;
        img->cb = y.cb;
        img->cr = y.cr;
        img->ystride = (int)y.ystride;
        img->cstride = (int)y.cstride;
        img->cstep = (int)y.chroma_step;
        return 0;
    }
    default:
        ALOGE("frame %u: output %d has format 0x%x, which this HAL cannot write", r->frame_number, i, fmt);
        return -ENOTSUP;
    }
}

static void g_unlock(void *ctx, struct q20_req *r, int i)
{
    struct hreq *q = (struct hreq *)r;
    struct hdev *d = q->dev;

    (void)ctx;
    if (!q->locked[i])
        return;
    if (r->out[i].kind == Q20_OUT_JPEG && q->blob[i] != NULL && r->out[i].jpeg_size > 0) {
        /* The trailer the camera service and ImageReader look for at the end of the buffer. */
        camera3_jpeg_blob_t trailer;
        trailer.jpeg_blob_id = CAMERA3_JPEG_BLOB_ID;
        trailer.jpeg_size = (uint32_t)r->out[i].jpeg_size;
        memcpy(q->blob[i] + q->blob_size[i] - sizeof(trailer), &trailer, sizeof(trailer));
    }
    d->gralloc->unlock(d->gralloc, *q->bufs[i].buffer);
    q->locked[i] = 0;
}

/* ------------------------------------------------------------------ engine callbacks */

static void g_shutter(void *ctx, struct q20_req *r, int64_t timestamp_ns)
{
    struct hdev *d = ctx;
    camera3_notify_msg_t m;

    memset(&m, 0, sizeof(m));
    m.type = CAMERA3_MSG_SHUTTER;
    m.message.shutter.frame_number = r->frame_number;
    m.message.shutter.timestamp = (uint64_t)timestamp_ns;
    d->cb->notify(d->cb, &m);
}

static void notify_error(struct hdev *d, uint32_t frame, camera3_stream_t *stream, int code)
{
    camera3_notify_msg_t m;

    memset(&m, 0, sizeof(m));
    m.type = CAMERA3_MSG_ERROR;
    m.message.error.frame_number = frame;
    m.message.error.error_stream = stream;
    m.message.error.error_code = code;
    d->cb->notify(d->cb, &m);
}

static void g_done(void *ctx, struct q20_req *r, const struct q20_res *res)
{
    struct hdev *d = ctx;
    struct hreq *q = (struct hreq *)r;
    camera3_capture_result_t result;
    camera_metadata_t *meta = NULL;
    int i;

    if (res->error != Q20_RES_OK) {
        notify_error(d, r->frame_number, NULL, CAMERA3_MSG_ERROR_REQUEST);
    } else {
        for (i = 0; i < r->n_out; i++)
            if (r->out[i].status < 0)
                notify_error(d, r->frame_number, q->bufs[i].stream, CAMERA3_MSG_ERROR_BUFFER);
        meta = q20_meta_result(d->cam, q->settings, res, q->depth);
        if (meta == NULL)
            notify_error(d, r->frame_number, NULL, CAMERA3_MSG_ERROR_RESULT);
    }
    for (i = 0; i < r->n_out; i++) {
        camera3_stream_buffer_t *b = &q->bufs[i];
        if (q->locked[i])
            g_unlock(ctx, r, i);
        b->status = res->error == Q20_RES_OK && r->out[i].status == 0 ? CAMERA3_BUFFER_STATUS_OK
                                                                       : CAMERA3_BUFFER_STATUS_ERROR;
        /* A fence never waited for goes back for the framework to wait on. */
        b->release_fence = q->waited[i] ? -1 : b->acquire_fence;
        b->acquire_fence = -1;
    }
    memset(&result, 0, sizeof(result));
    result.frame_number = r->frame_number;
    result.result = meta;
    result.num_output_buffers = (uint32_t)r->n_out;
    result.output_buffers = q->bufs;
    result.input_buffer = NULL;
    result.partial_result = meta != NULL ? 1 : 0;
    d->cb->process_capture_result(d->cb, &result);

    pthread_mutex_lock(&d->lock);
    d->in_flight--;
    d->frames++;
    if (res->error != Q20_RES_OK)
        d->errors++;
    pthread_mutex_unlock(&d->lock);
    if (meta != NULL)
        free_camera_metadata(meta);
    free_camera_metadata(q->settings);
    free(q);
}

static int g_flash(void *ctx, int on)
{
    (void)ctx;
    return q20_module_flash(on);
}

static void g_device_error(void *ctx)
{
    struct hdev *d = ctx;
    int first;

    pthread_mutex_lock(&d->lock);
    first = !d->device_error;
    d->device_error = 1;
    pthread_mutex_unlock(&d->lock);
    if (first)
        notify_error(d, 0, NULL, CAMERA3_MSG_ERROR_DEVICE);
}

/* ------------------------------------------------------------------ camera3 device operations */

static int op_initialize(const camera3_device_t *dev, const camera3_callback_ops_t *cb)
{
    struct hdev *d = dev_of(dev);

    if (d == NULL || cb == NULL)
        return -EINVAL;
    d->cb = cb;
    return 0;
}

static int op_configure_streams(const camera3_device_t *dev, camera3_stream_configuration_t *list)
{
    struct hdev *d = dev_of(dev);
    const struct q20_field *f;
    int nproc = 0, njpeg = 0, whole = 0;
    uint32_t i;

    if (d == NULL || d->cb == NULL || list == NULL || list->streams == NULL || list->num_streams < 1)
        return -EINVAL;
    if (list->operation_mode != CAMERA3_STREAM_CONFIGURATION_NORMAL_MODE)
        return -EINVAL;
    for (i = 0; i < list->num_streams; i++) {
        camera3_stream_t *s = list->streams[i];
        if (s == NULL || s->stream_type != CAMERA3_STREAM_OUTPUT || s->rotation != CAMERA3_STREAM_ROTATION_0) {
            ALOGE("configure: stream %u is not a plain output", i);
            return -EINVAL;
        }
        switch (s->format) {
        case HAL_PIXEL_FORMAT_BLOB:
            if (!q20_streams_has_jpeg(&d->cam->streams, (int)s->width, (int)s->height)) {
                ALOGE("configure: no JPEG of %ux%u", s->width, s->height);
                return -EINVAL;
            }
            njpeg++;
            break;
        case HAL_PIXEL_FORMAT_RGBA_8888:
            if (s->priv != &k_mark_image) {
                ALOGE("configure: a new stream of format 0x%x", s->format);
                return -EINVAL;
            }
            /* fall through */
        case HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED:
        case HAL_PIXEL_FORMAT_YCbCr_420_888:
            if (!q20_streams_has_proc(&d->cam->streams, (int)s->width, (int)s->height)) {
                ALOGE("configure: no output of %ux%u format 0x%x", s->width, s->height, s->format);
                return -EINVAL;
            }
            nproc++;
            break;
        default:
            ALOGE("configure: format 0x%x is not offered", s->format);
            return -EINVAL;
        }
    }
    if (nproc > 3 || njpeg > 1) {
        ALOGE("configure: %d processed and %d JPEG outputs (at most 3 and 1)", nproc, njpeg);
        return -EINVAL;
    }
    for (i = 0; i < list->num_streams; i++) {
        camera3_stream_t *s = list->streams[i];
        s->usage = GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_HW_CAMERA_WRITE;
        if (s->format == HAL_PIXEL_FORMAT_BLOB) {
            s->usage = GRALLOC_USAGE_SW_WRITE_OFTEN;
            s->max_buffers = 2;
            s->priv = &k_mark_jpeg;
        } else {
            if (s->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED)
                s->format = HAL_PIXEL_FORMAT_RGBA_8888;
            s->max_buffers = Q20_PIPELINE_DEPTH + 1;
            s->priv = &k_mark_image;
        }
        ALOGI("configure: output %ux%u format 0x%x usage 0x%x", s->width, s->height, s->format, s->usage);
        if (q20_engine_needs_whole(&d->cam->cfg, (int)s->width, (int)s->height))
            whole = 1;
    }
    q20_engine_flush(d->eng);
    q20_engine_set_field(d->eng, whole);
    f = whole ? &d->cam->cfg.whole : &d->cam->cfg.quick;
    ALOGI("configure: from %dx%d, a photo from %dx%d", d->cam->cfg.node.modes[f->preview_mode].width,
          d->cam->cfg.node.modes[f->preview_mode].height, f->w, f->h);
    d->configured = 1;
    return 0;
}

static const camera_metadata_t *op_default_settings(const camera3_device_t *dev, int type)
{
    struct hdev *d = dev_of(dev);
    camera_metadata_t *m;

    if (d == NULL || type < 1 || type >= CAMERA3_TEMPLATE_COUNT)
        return NULL;
    pthread_mutex_lock(&d->lock);
    if (d->templates[type] == NULL)
        d->templates[type] = q20_meta_template(d->cam, type);
    m = d->templates[type];
    pthread_mutex_unlock(&d->lock);
    return m;
}

static int op_process_capture_request(const camera3_device_t *dev, camera3_capture_request_t *request)
{
    struct hdev *d = dev_of(dev);
    struct hreq *q;
    uint32_t i;
    int rc;

    if (d == NULL || !d->configured || request == NULL || request->input_buffer != NULL ||
        request->num_output_buffers < 1 || request->num_output_buffers > Q20_MAX_OUTPUTS ||
        request->output_buffers == NULL)
        return -EINVAL;
    for (i = 0; i < request->num_output_buffers; i++) {
        const camera3_stream_buffer_t *b = &request->output_buffers[i];
        if (b->stream == NULL || b->buffer == NULL || *b->buffer == NULL ||
            (b->stream->priv != &k_mark_image && b->stream->priv != &k_mark_jpeg)) {
            ALOGE("frame %u: output %u is not a configured stream", request->frame_number, i);
            return -EINVAL;
        }
    }
    q = calloc(1, sizeof(*q));
    if (q == NULL)
        return -ENOMEM;
    pthread_mutex_lock(&d->lock);
    if (request->settings != NULL) {
        camera_metadata_t *copy = clone_camera_metadata(request->settings);
        if (copy == NULL) {
            pthread_mutex_unlock(&d->lock);
            free(q);
            return -ENOMEM;
        }
        if (d->settings != NULL)
            free_camera_metadata(d->settings);
        d->settings = copy;
    }
    if (d->settings == NULL) {
        pthread_mutex_unlock(&d->lock);
        free(q);
        ALOGE("frame %u: the first request carries no settings", request->frame_number);
        return -EINVAL;
    }
    q->settings = clone_camera_metadata(d->settings);
    d->in_flight++;
    q->depth = d->in_flight < Q20_PIPELINE_DEPTH ? d->in_flight : Q20_PIPELINE_DEPTH;
    pthread_mutex_unlock(&d->lock);
    if (q->settings == NULL) {
        rc = -ENOMEM;
        goto fail;
    }

    q->dev = d;
    q20_meta_parse(d->cam, q->settings, &q->r);
    q->r.frame_number = request->frame_number;
    q->r.n_out = (int)request->num_output_buffers;
    q->r.priv = q;
    for (i = 0; i < request->num_output_buffers; i++) {
        q->bufs[i] = request->output_buffers[i];
        q->r.out[i].kind = q->bufs[i].stream->priv == &k_mark_jpeg ? Q20_OUT_JPEG : Q20_OUT_IMAGE;
        q->r.out[i].width = (int)q->bufs[i].stream->width;
        q->r.out[i].height = (int)q->bufs[i].stream->height;
        q->r.out[i].cookie = &q->bufs[i];
    }
    rc = q20_engine_submit(d->eng, &q->r);
    if (rc == 0)
        return 0;
fail:
    pthread_mutex_lock(&d->lock);
    d->in_flight--;
    pthread_mutex_unlock(&d->lock);
    if (q->settings != NULL)
        free_camera_metadata(q->settings);
    free(q);
    return rc;
}

static void op_dump(const camera3_device_t *dev, int fd)
{
    struct hdev *d = dev_of(dev);

    if (d == NULL)
        return;
    pthread_mutex_lock(&d->lock);
    dprintf(fd, "camera.q20 camera %d (%s, %s): %u frames handed back, %u without a frame, %d in flight%s\n",
            d->cam->id, d->cam->cfg.node.card, d->cam->cfg.node.path, d->frames, d->errors, d->in_flight,
            d->device_error ? ", device error reported" : "");
    pthread_mutex_unlock(&d->lock);
}

static int op_flush(const camera3_device_t *dev)
{
    struct hdev *d = dev_of(dev);

    if (d == NULL)
        return -EINVAL;
    q20_engine_flush(d->eng);
    return 0;
}

static camera3_device_ops_t k_ops = {
    .initialize = op_initialize,
    .configure_streams = op_configure_streams,
    .register_stream_buffers = NULL,
    .construct_default_request_settings = op_default_settings,
    .process_capture_request = op_process_capture_request,
    .get_metadata_vendor_tag_ops = NULL,
    .dump = op_dump,
    .flush = op_flush,
};

static int op_close(hw_device_t *device)
{
    struct hdev *d = device ? dev_of((camera3_device_t *)device) : NULL;
    int i;

    if (d == NULL)
        return -EINVAL;
    q20_engine_free(d->eng);
    for (i = 0; i < CAMERA3_TEMPLATE_COUNT; i++)
        if (d->templates[i] != NULL)
            free_camera_metadata(d->templates[i]);
    if (d->settings != NULL)
        free_camera_metadata(d->settings);
    ALOGI("camera %d closed after %u frames (%u without a frame)", d->cam->id, d->frames, d->errors);
    q20_module_closed(d->cam);
    pthread_mutex_destroy(&d->lock);
    free(d);
    return 0;
}

int q20_hal3_open(struct q20_cam *cam, const hw_module_t *module, hw_device_t **device)
{
    struct q20_engine_ops ops;
    const hw_module_t *gm = NULL;
    struct hdev *d;
    int rc;

    d = calloc(1, sizeof(*d));
    if (d == NULL)
        return -ENOMEM;
    d->base.common.tag = HARDWARE_DEVICE_TAG;
    d->base.common.version = CAMERA_DEVICE_API_VERSION_3_3;
    d->base.common.module = (hw_module_t *)module;
    d->base.common.close = op_close;
    d->base.ops = &k_ops;
    d->base.priv = d;
    d->cam = cam;
    pthread_mutex_init(&d->lock, NULL);
    if (hw_get_module(GRALLOC_HARDWARE_MODULE_ID, &gm) == 0)
        d->gralloc = (const gralloc_module_t *)gm;
    else
        ALOGE("no gralloc module: no output can be written");

    memset(&ops, 0, sizeof(ops));
    ops.ctx = d;
    ops.lock = g_lock;
    ops.unlock = g_unlock;
    ops.shutter = g_shutter;
    ops.done = g_done;
    ops.flash = cam->has_flash ? g_flash : NULL;
    ops.device_error = g_device_error;
    rc = q20_engine_new(&cam->cfg, &ops, &d->eng);
    if (rc < 0) {
        pthread_mutex_destroy(&d->lock);
        free(d);
        return rc;
    }
    *device = &d->base.common;
    ALOGI("camera %d opened: %s (%s)", cam->id, cam->cfg.node.card, cam->cfg.node.path);
    return 0;
}
