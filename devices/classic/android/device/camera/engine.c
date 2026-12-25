// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/* BlackBerry Classic (Q20): the capture engine of camera.q20. What it does and why: engine.h. */
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include <linux/videodev2.h>

#include <log/log.h>

#include "engine.h"
#include "jpeg.h"

#define HISTORY 8
/* Frame-rate cap for clients that do not ask for less. */
#define FPS_CAP 30
/* Without requests for this long the stream stops (the driver powers the sensor down 2 s later). */
#define IDLE_STOP_MS 1000
/* Requests in a row without a frame before the camera is given up. */
#define MAX_FAILURES 3
/* A precapture flash waits this many frames for its still before it goes dark. */
#define FLASH_HOLD_FRAMES 90
/* JPEG quality is not taken above this: the last steps of the scale make a file several times the size, which
 * takes a second longer and holds nothing but the sensor's noise. Some camera apps ask for 100. */
#define JPEG_QUALITY_MAX 95
/* Status of an output that was not handled yet (0 and negative numbers are results). */
#define OUT_WAITS 1
/* Priority of the capture thread: that of Android's video threads (ANDROID_PRIORITY_VIDEO), so that a software encoder,
 * which has it too, does not take the processor away from the pictures it waits for. At 0 a recording had a picture
 * every 39 ms on the phone, at 15 ms of work each. */
#define CAPTURE_NICE (-10)
/* The lens takes this long to come to rest at a new place (measured on the phone, steps of 24 and 48 codes). */
#define LENS_SETTLE_NS 8000000LL
/* A picture waits this many frames of the preview mode at most for a focus search (1.5 s). */
#define FOCUS_WAIT_FRAMES 90
/* The photo mode's buffers are asked for this many times before the photo comes from the preview mode. */
#define STILL_TRIES 4
#define STILL_RETRY_MS 80
/* STREAMON gets EBUSY while the other camera is in its 2 s idle hold: retry for this long. */
#define BUSY_RETRY_MS 2600

struct hist {
    uint32_t from;            /* first sensor frame taken with these settings */
    struct q20_exposure e;
};

struct q20_engine {
    struct q20_camera_cfg cfg;
    struct q20_engine_ops ops;
    struct q20_v4l2 *v;
    pthread_t thread;
    pthread_mutex_t lock;
    pthread_cond_t wake, space, idle;
    struct q20_req *head, *tail;
    int queued, busy, flushing, stop;

    /* Capture thread only from here on. */
    const struct q20_field *field; /* the pair of modes in use */
    struct q20_exposure_limits lim[Q20_MAX_MODES];
    int64_t readout_ns[Q20_MAX_MODES]; /* from the first row of a mode's picture to the last */
    int lim_known[Q20_MAX_MODES];
    struct q20_ae ae;
    struct q20_awb awb;
    struct q20_af af;
    struct hist hist[HISTORY];
    int nhist;
    struct q20_exposure applied;
    int32_t asked_us, asked_gain; /* exposure and gain last written; applied is what the driver made of them */
    int applied_focus, applied_pattern;
    int64_t lens_ns;          /* when the lens was last sent somewhere */
    int64_t search_ns;        /* when the focus search that runs began, 0: none runs */
    uint32_t newest_seq;
    int64_t last_ts;          /* timestamp of the last frame handed out, 0: none since streaming began */
    int flash_lit;
    int64_t flash_change_ns;  /* when the flash last changed */
    int flash_hold;
    int failures;
    int dead;
    struct q20_tone tone;
    float tone_gain[3];
    int tone_valid;
    uint8_t *thumb;
    uint8_t *exif;
};

static int64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void sleep_ms(int ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

/* ------------------------------------------------------------------ geometry */

static double aspect_of(int w, int h)
{
    return h > 0 ? (double)w / h : 0.0;
}

/* small shows the field of big: the same aspect ratio within 1 %, at a scale of 1/n. */
static int same_field(const struct q20_mode *big, const struct q20_mode *small)
{
    double ratio = aspect_of(big->width, big->height) / aspect_of(small->width, small->height);

    return ratio >= 0.99 && ratio <= 1.01 && big->width >= small->width && big->width % small->width == 0 &&
           big->height % small->height == 0;
}

static long area_of(const struct q20_mode *m)
{
    return (long)m->width * m->height;
}

int q20_engine_pick_modes(const struct q20_node_info *node, struct q20_field *quick, struct q20_field *whole)
{
    const struct q20_mode *m = node->modes;
    int i, k, p = -1, s;

    /* The quick pair's preview: the mode with the shortest frame time (ties: the smaller one). */
    for (i = 0; i < node->n_modes; i++)
        if (p < 0 || m[i].frame_ns < m[p].frame_ns ||
            (m[i].frame_ns == m[p].frame_ns && area_of(&m[i]) < area_of(&m[p])))
            p = i;
    if (p < 0)
        return -EINVAL;
    /* Its photo: the largest mode that shows the same. */
    s = p;
    for (i = 0; i < node->n_modes; i++)
        if (same_field(&m[i], &m[p]) && area_of(&m[i]) > area_of(&m[s]))
            s = i;
    *quick = (struct q20_field){p, s, 0, 0, m[s].width, m[s].height};
    *whole = *quick;
    /* A photo as wide as that one and higher shows more of the scene. It counts where a preview can show the same. */
    for (i = 0; i < node->n_modes; i++) {
        if (m[i].width != quick->w || m[i].height <= whole->h)
            continue;
        p = -1;
        for (k = 0; k < node->n_modes; k++)
            if (k != i && same_field(&m[i], &m[k]) && (p < 0 || m[k].frame_ns < m[p].frame_ns))
                p = k;
        if (p >= 0)
            *whole = (struct q20_field){p, i, 0, 0, m[i].width, m[i].height};
    }
    /* The quick pair reads the middle rows of it. */
    quick->x = (whole->w - quick->w) / 2;
    quick->y = (whole->h - quick->h) / 2;
    return 0;
}

int q20_engine_needs_whole(const struct q20_camera_cfg *cfg, int w, int h)
{
    return aspect_of(w, h) < 0.99 * aspect_of(cfg->quick.w, cfg->quick.h);
}

struct q20_rect q20_engine_fit(struct q20_rect crop, int out_w, int out_h)
{
    struct q20_rect r = crop;

    if (out_w <= 0 || out_h <= 0 || crop.w <= 0 || crop.h <= 0)
        return r;
    if ((long long)crop.w * out_h > (long long)crop.h * out_w) {
        r.w = (int)((long long)crop.h * out_w / out_h);
        r.x = crop.x + (crop.w - r.w) / 2;
    } else {
        r.h = (int)((long long)crop.w * out_h / out_w);
        r.y = crop.y + (crop.h - r.h) / 2;
    }
    return r;
}

/* The request's crop region, inside the active array, at most 4x zoom. */
static struct q20_rect request_crop(const struct q20_engine *eng, const struct q20_req *req)
{
    struct q20_rect r = req->crop;
    int aw = eng->cfg.active_w, ah = eng->cfg.active_h;

    if (r.w <= 0 || r.h <= 0) {
        r.x = r.y = 0;
        r.w = aw;
        r.h = ah;
    }
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x > aw - 2) r.x = aw - 2;
    if (r.y > ah - 2) r.y = ah - 2;
    if (r.x + r.w > aw) r.w = aw - r.x;
    if (r.y + r.h > ah) r.h = ah - r.y;
    if (r.w < aw / 4) { r.x -= (aw / 4 - r.w) / 2; r.w = aw / 4; }
    if (r.h < ah / 4) { r.y -= (ah / 4 - r.h) / 2; r.h = ah / 4; }
    if (r.x < 0) r.x = 0;
    if (r.y < 0) r.y = 0;
    if (r.x + r.w > aw) r.x = aw - r.w;
    if (r.y + r.h > ah) r.y = ah - r.h;
    return r;
}

/* What the modes in use see of the crop region. */
static struct q20_rect seen(const struct q20_engine *eng, struct q20_rect r)
{
    const struct q20_field *f = eng->field;
    int x1 = r.x + r.w < f->x + f->w ? r.x + r.w : f->x + f->w;
    int y1 = r.y + r.h < f->y + f->h ? r.y + r.h : f->y + f->h;

    r.x = r.x > f->x ? r.x : f->x;
    r.y = r.y > f->y ? r.y : f->y;
    r.w = x1 - r.x;
    r.h = y1 - r.y;
    return r;
}

/* The part of the scene an output of w x h shows of the crop region. */
static struct q20_rect part_for(const struct q20_engine *eng, struct q20_rect crop, int w, int h)
{
    return q20_engine_fit(seen(eng, crop), w, h);
}

/* Active-array rectangle -> the coordinates of one of the modes in use, inside its picture. */
static struct q20_rect to_mode(const struct q20_engine *eng, int mode, struct q20_rect r)
{
    const struct q20_mode *m = &eng->cfg.node.modes[mode];
    const struct q20_field *f = eng->field;
    double sx = (double)m->width / f->w, sy = (double)m->height / f->h;
    struct q20_rect o;

    o.x = (int)lrint((r.x - f->x) * sx);
    o.y = (int)lrint((r.y - f->y) * sy);
    o.w = (int)lrint(r.w * sx);
    o.h = (int)lrint(r.h * sy);
    if (o.w < 2) o.w = 2;
    if (o.h < 2) o.h = 2;
    if (o.w > m->width) o.w = m->width;
    if (o.h > m->height) o.h = m->height;
    if (o.x < 0) o.x = 0;
    if (o.y < 0) o.y = 0;
    if (o.x + o.w > m->width) o.x = m->width - o.w;
    if (o.y + o.h > m->height) o.y = m->height - o.h;
    return o;
}

/* ------------------------------------------------------------------ sensor controls */

static void history_reset(struct q20_engine *eng, const struct q20_exposure *e)
{
    eng->hist[0].from = 0;
    eng->hist[0].e = *e;
    eng->nhist = 1;
}

static void history_push(struct q20_engine *eng, uint32_t from, const struct q20_exposure *e)
{
    if (eng->nhist == HISTORY) {
        memmove(eng->hist, eng->hist + 1, sizeof(eng->hist[0]) * (HISTORY - 1));
        eng->nhist--;
    }
    /* A later write for the same or an earlier frame replaces what was not seen yet. */
    while (eng->nhist > 1 && eng->hist[eng->nhist - 1].from >= from)
        eng->nhist--;
    eng->hist[eng->nhist].from = from;
    eng->hist[eng->nhist].e = *e;
    eng->nhist++;
}

static struct q20_exposure history_at(const struct q20_engine *eng, uint32_t seq)
{
    int i;

    for (i = eng->nhist - 1; i > 0; i--)
        if (eng->hist[i].from <= seq)
            return eng->hist[i].e;
    return eng->hist[0].e;
}

/* Writes an exposure (only what changed, unless force); what the driver kept becomes the AE's last request. The driver
 * keeps whole lines and gain steps, so a request is new when it differs from the last one as well: in the dark the AE
 * asks for the longest exposure at every frame. */
static void write_exposure(struct q20_engine *eng, int mode, const struct q20_exposure *want, uint32_t from,
                           int force)
{
    struct q20_exposure got = eng->applied;
    struct q20_exposure_limits *lim = &eng->lim[mode];
    int32_t applied;

    if (eng->cfg.node.exposure.present) {
        int32_t us = (int32_t)((want->exp_ns + 500) / 1000);
        if (us < 1)
            us = 1;
        if (force || (us != eng->asked_us && us != (int32_t)((eng->applied.exp_ns + 500) / 1000))) {
            if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_EXPOSURE, us, &applied) == 0 && applied > 0) {
                eng->asked_us = us;
                got.exp_ns = (int64_t)applied * 1000;
                /* The driver clamps to the mode's limits: learn them. */
                if (got.exp_ns < want->exp_ns * 97 / 100) {
                    if (got.exp_ns < lim->exp_max_ns)
                        lim->exp_max_ns = got.exp_ns;
                    else if (q20_ae_frame_ns(lim, got.exp_ns) < lim->frame_max_ns)
                        lim->frame_max_ns = q20_ae_frame_ns(lim, got.exp_ns);
                }
                if (got.exp_ns > want->exp_ns * 103 / 100 + 1000 && got.exp_ns > lim->exp_min_ns)
                    lim->exp_min_ns = got.exp_ns;
            }
        }
    } else {
        got.exp_ns = want->exp_ns;
    }
    if (eng->cfg.node.gain.present) {
        int32_t code = (int32_t)lrintf(want->again * 256.0f);
        if (force || (code != eng->asked_gain && code != (int32_t)lrintf(eng->applied.again * 256.0f))) {
            if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_GAIN, code, &applied) == 0 && applied > 0) {
                eng->asked_gain = code;
                got.again = applied / 256.0f;
                if (got.again < want->again * 0.97f && got.again < lim->again_max)
                    lim->again_max = got.again;
            }
        }
    } else {
        got.again = 1.0f;
    }
    got.dgain = want->dgain;
    got.frame_ns = q20_ae_frame_ns(lim, got.exp_ns);
    if (force || got.exp_ns != eng->applied.exp_ns || got.again != eng->applied.again ||
        got.dgain != eng->applied.dgain)
        history_push(eng, from, &got);
    eng->applied = got;
    eng->ae.want = got;
}

/* Limits of a mode, from the driver's clamping (set while the mode's format is set and not streaming). */
static void probe_limits(struct q20_engine *eng, int mode)
{
    const struct q20_node_info *n = &eng->cfg.node;
    struct q20_exposure_limits *lim = &eng->lim[mode];
    int64_t frame = n->modes[mode].frame_ns;
    int32_t v;

    lim->frame_ns = frame;
    lim->frame_max_ns = frame;
    lim->mains_hz = eng->cfg.mains_hz;
    lim->exp_min_ns = 100000;
    lim->exp_max_ns = frame * 95 / 100;
    lim->again_min = 1.0f;
    lim->again_max = 1.0f;
    lim->dgain_max = eng->cfg.dgain_max > 1.0f ? eng->cfg.dgain_max : 1.0f;
    eng->readout_ns[mode] = frame * 9 / 10;
    if (q20_v4l2_get_ctrl(eng->v, Q20_CID_LINE_TIME_NS, &v) == 0 && v > 0 &&
        (int64_t)v * n->modes[mode].height < frame)
        eng->readout_ns[mode] = (int64_t)v * n->modes[mode].height;
    if (n->exposure.present) {
        if (n->stretch.present)
            q20_v4l2_set_ctrl(eng->v, V4L2_CID_EXPOSURE_AUTO_PRIORITY, 0, NULL);
        if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_EXPOSURE, n->exposure.max, &v) == 0 && v > 0 &&
            (int64_t)v * 1000 <= frame)
            lim->exp_max_ns = (int64_t)v * 1000;
        /* From here on longer exposures make longer frames; the 3A asks for them only where the request's
         * frame-rate range has room. */
        if (n->stretch.present && q20_v4l2_set_ctrl(eng->v, V4L2_CID_EXPOSURE_AUTO_PRIORITY, 1, &v) == 0 && v == 1 &&
            q20_v4l2_set_ctrl(eng->v, V4L2_CID_EXPOSURE, n->exposure.max, &v) == 0 &&
            (int64_t)v * 1000 > lim->exp_max_ns)
            lim->frame_max_ns = q20_ae_frame_ns(lim, (int64_t)v * 1000);
        if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_EXPOSURE, n->exposure.min > 0 ? n->exposure.min : 1, &v) == 0 &&
            v > 0 && (int64_t)v * 1000 < lim->exp_max_ns)
            lim->exp_min_ns = (int64_t)v * 1000;
    }
    if (n->gain.present) {
        lim->again_max = n->gain.max / 256.0f;
        if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_GAIN, n->gain.max, &v) == 0 && v >= 256)
            lim->again_max = v / 256.0f;
        if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_GAIN, n->gain.min > 256 ? n->gain.min : 256, &v) == 0 && v >= 256)
            lim->again_min = v / 256.0f;
        if (lim->again_max < lim->again_min)
            lim->again_max = lim->again_min;
    }
    eng->lim_known[mode] = 1;
    ALOGI("%s %dx%d: frame %lld..%lld us, exposure %lld..%lld us in the shortest, analogue gain %.2f..%.2f, mains %d Hz",
          n->card, n->modes[mode].width, n->modes[mode].height, (long long)(frame / 1000),
          (long long)(lim->frame_max_ns / 1000), (long long)(lim->exp_min_ns / 1000),
          (long long)(lim->exp_max_ns / 1000), lim->again_min, lim->again_max, lim->mains_hz);
}

static void write_focus(struct q20_engine *eng, int pos)
{
    int32_t applied;

    if (!eng->cfg.node.focus.present || eng->cfg.fixed_focus || pos == eng->applied_focus)
        return;
    if (q20_v4l2_set_ctrl(eng->v, V4L2_CID_FOCUS_ABSOLUTE, pos, &applied) == 0)
        eng->applied_focus = pos;
    eng->lens_ns = now_ns();
}

static void write_pattern(struct q20_engine *eng, int on)
{
    if (!eng->cfg.node.pattern.present || on == eng->applied_pattern)
        return;
    if (q20_v4l2_set_ctrl(eng->v, Q20_CID_TEST_PATTERN, on ? 1 : 0, NULL) == 0)
        eng->applied_pattern = on;
}

/* Streams in mode, with the AE's exposure carried over. 0 or a negative errno. */
static int ensure_stream(struct q20_engine *eng, int mode, const struct q20_req *req)
{
    int rc, waited = 0;

    if (q20_v4l2_streaming_mode(eng->v) == mode)
        return 0;
    q20_v4l2_stop(eng->v);
    rc = q20_v4l2_set_mode(eng->v, mode);
    if (rc < 0)
        return rc;
    if (!eng->lim_known[mode])
        probe_limits(eng, mode);
    q20_ae_resplit(&eng->ae, &req->ctl, &eng->lim[mode]);
    /* Settings written before STREAMON apply from the first frame. */
    write_exposure(eng, mode, &eng->ae.want, 0, 1);
    history_reset(eng, &eng->applied);
    eng->applied_focus = -1;
    write_focus(eng, eng->af.pos);
    eng->applied_pattern = -1;
    write_pattern(eng, req->test_pattern);
    for (;;) {
        rc = q20_v4l2_start(eng->v, mode, mode == eng->field->preview_mode ? 4 : 3);
        if (rc != -EBUSY || waited >= BUSY_RETRY_MS)
            break;
        /* The other camera is still powered (its idle hold after a close of a stream). */
        sleep_ms(100);
        waited += 100;
    }
    if (rc < 0)
        return rc;
    eng->last_ts = 0;
    eng->newest_seq = 0;
    return 0;
}

/* ------------------------------------------------------------------ frames */

static int fps_period_ns(const struct q20_req *req, int has_jpeg)
{
    int fps = req->ctl.fps_max > 0 && req->ctl.fps_max < FPS_CAP ? req->ctl.fps_max : FPS_CAP;

    return has_jpeg ? 0 : 1000000000 / fps;
}

/* The newest frame that is late enough for the frame-rate cap and, when not_before > 0, whose exposure began
 * after not_before. */
static int grab(struct q20_engine *eng, int mode, const struct q20_req *req, int has_jpeg, int64_t not_before,
                struct q20_frame *f)
{
    int64_t frame_ns = eng->cfg.node.modes[mode].frame_ns;
    int timeout = (int)(4 * (eng->applied.frame_ns > frame_ns ? eng->applied.frame_ns : frame_ns) / 1000000);
    int64_t period = fps_period_ns(req, has_jpeg);
    int rc, tries;

    if (timeout < 1000)
        timeout = 1000;
    for (tries = 0; tries < 64; tries++) {
        rc = q20_v4l2_dequeue(eng->v, timeout, f);
        if (rc < 0)
            return rc;
        if (f->sequence > eng->newest_seq)
            eng->newest_seq = f->sequence;
        {
            struct q20_exposure e = history_at(eng, f->sequence);
            int64_t start = f->timestamp_ns - e.exp_ns;
            int early = eng->last_ts > 0 && f->timestamp_ns < eng->last_ts + period - frame_ns / 2;
            if (!early && (not_before <= 0 || start > not_before))
                return 0;
        }
        q20_v4l2_requeue(eng->v, f);
    }
    return -ETIMEDOUT;
}

/* ------------------------------------------------------------------ outputs */

static void update_tone(struct q20_engine *eng, float dgain)
{
    float g[3];
    int c, same = eng->tone_valid;

    for (c = 0; c < 3; c++) {
        g[c] = eng->awb.gain[c] * dgain;
        if (fabsf(g[c] - eng->tone_gain[c]) > 0.002f * g[c])
            same = 0;
    }
    if (same)
        return;
    eng->tone.black = eng->cfg.black;
    eng->tone.white = eng->cfg.white;
    eng->tone.saturation = eng->cfg.saturation;
    for (c = 0; c < 3; c++) {
        eng->tone.gain[c] = g[c];
        eng->tone_gain[c] = g[c];
    }
    q20_tone_build(&eng->tone);
    eng->tone_valid = 1;
}

static int render_jpeg(struct q20_engine *eng, struct q20_req *req, int i, const struct q20_raw *raw,
                       const struct q20_res *res)
{
    struct q20_out *o = &req->out[i];
    struct q20_rect part = part_for(eng, res->crop, o->width, o->height);
    struct q20_image unused;
    struct q20_exif exif;
    struct q20_rowsrc *src;
    uint8_t *blob = NULL;
    size_t cap = 0;
    int rc, quality, thumb_len = 0, exif_len;

    rc = eng->ops.lock(eng->ops.ctx, req, i, &unused, &blob, &cap);
    if (rc < 0)
        return rc;

    /* Thumbnail: its own aspect ratio, cut from the picture. */
    if (req->jpeg.thumb_w > 0 && req->jpeg.thumb_h > 0) {
        struct q20_rect tc = to_mode(eng, res->mode, q20_engine_fit(part, req->jpeg.thumb_w, req->jpeg.thumb_h));
        int q = req->jpeg.thumb_quality > 0 ? req->jpeg.thumb_quality : 85;
        for (; q >= 30; q -= 25) {
            if (q20_rowsrc_new(&src, raw, &tc, &eng->tone, req->jpeg.thumb_w, req->jpeg.thumb_h, 0) < 0)
                break;
            thumb_len = q20_jpeg_encode(src, req->jpeg.thumb_w, req->jpeg.thumb_h, q, NULL, 0, eng->thumb, 60000);
            q20_rowsrc_free(src);
            if (thumb_len > 0)
                break;
        }
        if (thumb_len < 0)
            thumb_len = 0;
    }
    memset(&exif, 0, sizeof(exif));
    exif.make = eng->cfg.make;
    exif.model = eng->cfg.model;
    exif.orientation_deg = req->jpeg.orientation;
    exif.exposure_ns = res->exposure_ns;
    exif.iso = res->iso;
    exif.fnumber = eng->cfg.fnumber;
    exif.focal_mm = eng->cfg.focal_mm;
    exif.flash_fired = res->flash_state == Q20_FLASH_STATE_FIRED;
    exif.wb_manual = req->ctl.awb_mode != Q20_AWB_AUTO;
    exif.width = o->width;
    exif.height = o->height;
    exif.when = time(NULL);
    exif_len = q20_exif_build(&exif, thumb_len > 0 ? eng->thumb : NULL, (size_t)thumb_len, eng->exif, Q20_EXIF_MAX);
    if (exif_len < 0)
        exif_len = q20_exif_build(&exif, NULL, 0, eng->exif, Q20_EXIF_MAX);

    quality = req->jpeg.quality > 0 ? req->jpeg.quality : 90;
    if (quality > JPEG_QUALITY_MAX)
        quality = JPEG_QUALITY_MAX;
    rc = -ENOSPC;
    for (; quality >= 40 && rc == -ENOSPC; quality -= 20) {
        struct q20_rect jc = to_mode(eng, res->mode, part);
        rc = q20_rowsrc_new(&src, raw, &jc, &eng->tone, o->width, o->height, 1);
        if (rc < 0)
            break;
        rc = q20_jpeg_encode(src, o->width, o->height, quality, exif_len > 0 ? eng->exif : NULL,
                             exif_len > 0 ? (size_t)exif_len : 0, blob, cap);
        q20_rowsrc_free(src);
        if (rc == -ENOSPC)
            ALOGW("JPEG %dx%d at quality %d does not fit in %zu bytes", o->width, o->height, quality, cap);
    }
    if (rc > 0)
        o->jpeg_size = rc;
    eng->ops.unlock(eng->ops.ctx, req, i);
    return rc > 0 ? 0 : rc;
}

/* Draws output first and every image of its size after it that waits: one picture, several buffers (an old app's
 * preview and its callback, a preview and the video encoder). Sets their status. */
static void render_images(struct q20_engine *eng, struct q20_req *req, int first, const struct q20_raw *raw,
                          const struct q20_res *res)
{
    const struct q20_out *o = &req->out[first];
    struct q20_rect c = to_mode(eng, res->mode, part_for(eng, res->crop, o->width, o->height));
    struct q20_image img[Q20_MAX_OUTPUTS];
    int which[Q20_MAX_OUTPUTS], n = 0, i, rc;

    for (i = first; i < req->n_out; i++) {
        struct q20_out *p = &req->out[i];
        uint8_t *blob = NULL;
        size_t cap = 0;
        if (p->status != OUT_WAITS || p->kind != Q20_OUT_IMAGE || p->width != o->width || p->height != o->height)
            continue;
        memset(&img[n], 0, sizeof(img[n]));
        rc = eng->ops.lock(eng->ops.ctx, req, i, &img[n], &blob, &cap);
        if (rc < 0) {
            p->status = rc;
            continue;
        }
        img[n].width = p->width;
        img[n].height = p->height;
        which[n++] = i;
    }
    if (n == 0)
        return;
    rc = q20_preview_render(raw, &c, &eng->tone, img, n);
    for (i = 0; i < n; i++) {
        eng->ops.unlock(eng->ops.ctx, req, which[i]);
        req->out[which[i]].status = rc;
    }
}

/* ------------------------------------------------------------------ requests */

static void finish_failed(struct q20_engine *eng, struct q20_req *req, int error)
{
    struct q20_res res;
    int i;

    memset(&res, 0, sizeof(res));
    res.error = error;
    for (i = 0; i < req->n_out; i++)
        req->out[i].status = -EIO;
    eng->ops.done(eng->ops.ctx, req, &res);
}

static int is_flushing(struct q20_engine *eng)
{
    int f;

    pthread_mutex_lock(&eng->lock);
    f = eng->flushing;
    pthread_mutex_unlock(&eng->lock);
    return f;
}

static void set_flash(struct q20_engine *eng, int on)
{
    if (eng->ops.flash == NULL || !eng->cfg.has_flash || on == eng->flash_lit)
        return;
    if (eng->ops.flash(eng->ops.ctx, on) == 0 || !on) {
        eng->flash_lit = on;
        eng->flash_change_ns = now_ns();
    } else {
        ALOGW("flash: the LED did not light (the kernel refused: battery, temperature)");
    }
}

/* Where the focus looks: the region the app chose, else the centre third of what the picture shows. */
static struct q20_rect focus_window(const struct q20_engine *eng, int mode, const struct q20_ctl *ctl,
                                    struct q20_rect crop)
{
    struct q20_rect r = ctl->af_region;

    if (r.w <= 0) {
        crop = seen(eng, crop);
        r.w = crop.w / 3;
        r.h = crop.h / 3;
        r.x = crop.x + (crop.w - r.w) / 2;
        r.y = crop.y + (crop.h - r.h) / 2;
    }
    return to_mode(eng, mode, r);
}

/* The focus's share of a frame. A frame of the still mode is not one to compare with those of the preview; one whose
 * focus window was exposed before the lens came to rest says nothing about the place it is at. */
static void focus_frame(struct q20_engine *eng, int mode, const struct q20_ctl *ctl, const struct q20_frame *f,
                        const struct q20_exposure *got, const struct q20_stats *st, const struct q20_rect *win)
{
    const struct q20_mode *m = &eng->cfg.node.modes[mode];
    int64_t start = f->timestamp_ns - got->exp_ns + eng->readout_ns[mode] * win->y / m->height;
    struct q20_af_view v;

    v.contrast = st->contrast;
    v.light = st->luma / ((double)(got->exp_ns > 0 ? got->exp_ns : 1) * 1e-6 * got->again);
    v.settled = mode == eng->field->preview_mode && eng->applied_focus == eng->af.pos &&
                start - eng->lens_ns >= LENS_SETTLE_NS;
    v.steady = ctl->mode == Q20_MODE_OFF || ctl->ae_mode == Q20_AE_OFF || eng->ae.state == Q20_AE_STATE_CONVERGED ||
               eng->ae.state == Q20_AE_STATE_LOCKED || eng->ae.state == Q20_AE_STATE_FLASH_REQUIRED;
    v.lit = f->timestamp_ns - got->exp_ns > eng->flash_change_ns ? eng->flash_lit : !eng->flash_lit;
    q20_af_frame(&eng->af, ctl, &v, eng->cfg.min_focus_diopters);
    write_focus(eng, eng->af.pos);
    if (eng->af.search && eng->search_ns == 0)
        eng->search_ns = now_ns();
    if (!eng->af.search && eng->search_ns != 0) {
        const struct q20_af *af = &eng->af;
        if (af->n > 0)
            ALOGD("focus: lens %d from %d, %d places in %d ms, measure %.1f to %.1f, state %d", af->pos, af->at[0], af->n,
                  (int)((now_ns() - eng->search_ns) / 1000000), af->value[0], af->value[af->best], af->state);
        eng->search_ns = 0;
    }
}

/* A picture waits for the focus where that looks for a new place for the lens, or was about to. */
static void focus_first(struct q20_engine *eng, const struct q20_req *req)
{
    int mode = eng->field->preview_mode, n;

    if (q20_v4l2_streaming_mode(eng->v) != mode || req->ctl.mode == Q20_MODE_OFF || req->ctl.af_mode != eng->af.mode ||
        req->ctl.af_trigger != Q20_TRIGGER_IDLE || !q20_af_hurry(&eng->af))
        return;
    for (n = 0; n < FOCUS_WAIT_FRAMES && !is_flushing(eng); n++) {
        struct q20_frame f;
        struct q20_raw raw;
        struct q20_stats st;
        struct q20_exposure got;
        struct q20_rect win;
        if (grab(eng, mode, req, 1, 0, &f) < 0)
            return;
        raw = (struct q20_raw){f.data, f.width, f.height, f.stride, eng->cfg.node.order, eng->cfg.node.packing};
        got = history_at(eng, f.sequence);
        win = focus_window(eng, mode, &req->ctl, request_crop(eng, req));
        q20_isp_stats(&raw, eng->cfg.black, eng->cfg.white, &win, &st);
        q20_v4l2_requeue(eng->v, &f);
        focus_frame(eng, mode, &req->ctl, &f, &got, &st, &win);
        if (!q20_af_hurry(&eng->af))
            return;
    }
}

/* Streams in the photo mode. Its buffers are large, and lie in memory the system uses meanwhile: what cannot be moved
 * out of there at once often can a moment later. 0 or a negative errno. */
static int ensure_still(struct q20_engine *eng, const struct q20_req *req)
{
    int rc, tries;

    for (tries = 1;; tries++) {
        rc = ensure_stream(eng, eng->field->still_mode, req);
        if (rc != -ENOMEM || tries >= STILL_TRIES || is_flushing(eng))
            return rc;
        sleep_ms(STILL_RETRY_MS);
    }
}

static void process(struct q20_engine *eng, struct q20_req *req)
{
    const struct q20_field *field = eng->field;
    const struct q20_ctl *ctl = &req->ctl;
    struct q20_frame f;
    struct q20_raw raw;
    struct q20_stats st;
    struct q20_res res;
    struct q20_exposure got;
    struct q20_rect crop, afwin;
    int has_jpeg = 0, mode, rc, i, attempt, lit;
    int ae_on = ctl->mode != Q20_MODE_OFF && ctl->ae_mode != Q20_AE_OFF;
    int64_t not_before = 0;

    if (eng->dead) {
        finish_failed(eng, req, Q20_RES_NO_FRAME);
        return;
    }
    for (i = 0; i < req->n_out; i++)
        if (req->out[i].kind == Q20_OUT_JPEG)
            has_jpeg = 1;
    mode = has_jpeg ? field->still_mode : field->preview_mode;

    /* Flash: torch mode, a precapture that asked for it, or a still that needs it. */
    if (eng->cfg.has_flash) {
        int torch = ctl->flash_mode == Q20_FLASH_TORCH && (!ae_on || ctl->ae_mode == Q20_AE_ON);
        int still = has_jpeg && ae_on &&
                    (eng->ae.flash_wanted || ctl->ae_mode == Q20_AE_ON_ALWAYS_FLASH ||
                     ((ctl->ae_mode == Q20_AE_ON_AUTO_FLASH || ctl->ae_mode == Q20_AE_ON_AUTO_FLASH_REDEYE) &&
                      eng->ae.dark));
        int single = has_jpeg && ctl->flash_mode == Q20_FLASH_SINGLE && (!ae_on || ctl->ae_mode == Q20_AE_ON);
        int want = torch || still || single || eng->ae.flash_wanted;
        int was = eng->flash_lit;
        set_flash(eng, want);
        /* A still lit only now must not take a frame exposed before the LED came on. */
        if (eng->flash_lit && !was && has_jpeg)
            not_before = eng->flash_change_ns;
    }
    if (has_jpeg) {
        focus_first(eng, req);
        if (eng->lens_ns > 0 && eng->lens_ns + LENS_SETTLE_NS > not_before)
            not_before = eng->lens_ns + LENS_SETTLE_NS;
    }

    for (attempt = 0;; attempt++) {
        rc = mode == field->preview_mode ? ensure_stream(eng, mode, req) : ensure_still(eng, req);
        if (rc < 0 && mode != field->preview_mode) {
            /* No memory for the still mode's buffers: a still from the preview mode is better than none. */
            ALOGW("still mode %dx%d unavailable (%s): the still comes from the preview mode",
                  eng->cfg.node.modes[mode].width, eng->cfg.node.modes[mode].height, strerror(-rc));
            mode = field->preview_mode;
            continue;
        }
        if (rc == 0) {
            if (is_flushing(eng)) {
                finish_failed(eng, req, Q20_RES_FLUSHED);
                return;
            }
            rc = grab(eng, mode, req, has_jpeg, not_before, &f);
        }
        if (rc == 0)
            break;
        ALOGE("frame %u: no frame from %s (%s)%s", req->frame_number, eng->cfg.node.card, strerror(-rc),
              attempt == 0 ? ", restarting the stream" : "");
        q20_v4l2_stop(eng->v);
        if (attempt >= 1) {
            if (++eng->failures >= MAX_FAILURES && !eng->dead) {
                eng->dead = 1;
                ALOGE("%s: %d requests in a row without a frame: giving up on this camera", eng->cfg.node.card,
                      eng->failures);
                if (eng->ops.device_error)
                    eng->ops.device_error(eng->ops.ctx);
            }
            finish_failed(eng, req, Q20_RES_NO_FRAME);
            return;
        }
    }
    eng->failures = 0;

    raw.data = f.data;
    raw.width = f.width;
    raw.height = f.height;
    raw.stride = f.stride;
    raw.order = eng->cfg.node.order;
    raw.packing = eng->cfg.node.packing;
    got = history_at(eng, f.sequence);
    lit = eng->flash_lit && f.timestamp_ns - got.exp_ns > eng->flash_change_ns;

    /* 3A on this frame. */
    crop = request_crop(eng, req);
    afwin = focus_window(eng, mode, ctl, crop);
    q20_isp_stats(&raw, eng->cfg.black, eng->cfg.white, &afwin, &st);
    q20_ae_frame(&eng->ae, ctl, &eng->lim[mode], &got, &st, eng->cfg.white - eng->cfg.black, eng->cfg.has_flash);
    q20_awb_frame(&eng->awb, ctl, &st);
    focus_frame(eng, mode, ctl, &f, &got, &st, &afwin);
    if (eng->ae.state != Q20_AE_STATE_LOCKED)
        write_exposure(eng, mode, &eng->ae.want, eng->newest_seq + (uint32_t)eng->cfg.latency, 0);
    write_pattern(eng, req->test_pattern);

    memset(&res, 0, sizeof(res));
    res.timestamp_ns = f.timestamp_ns - got.exp_ns;
    res.exposure_ns = got.exp_ns;
    res.frame_ns = got.frame_ns;
    res.iso = q20_ae_iso(&got);
    res.ae_state = eng->ae.state;
    res.af_state = eng->af.state;
    res.awb_state = eng->awb.state;
    res.flash_state = !eng->cfg.has_flash ? Q20_FLASH_STATE_UNAVAILABLE
                                          : lit ? Q20_FLASH_STATE_FIRED : Q20_FLASH_STATE_READY;
    res.lens_state = q20_af_lens_state(&eng->af);
    res.focus_diopters = q20_af_diopters(&eng->af, eng->cfg.min_focus_diopters);
    res.wb_gains[0] = eng->awb.gain[0];
    res.wb_gains[1] = eng->awb.gain[1];
    res.wb_gains[2] = eng->awb.gain[1];
    res.wb_gains[3] = eng->awb.gain[2];
    res.crop = crop;
    res.sequence = f.sequence;
    res.mode = mode;
    res.readout_ns = eng->readout_ns[mode];
    eng->last_ts = f.timestamp_ns;

    eng->ops.shutter(eng->ops.ctx, req, res.timestamp_ns);

    update_tone(eng, got.dgain);
    for (i = 0; i < req->n_out; i++)
        req->out[i].status = OUT_WAITS;
    for (i = 0; i < req->n_out; i++) {
        struct q20_out *o = &req->out[i];
        if (o->status == OUT_WAITS && is_flushing(eng)) {
            o->status = -EINTR;
            continue;
        }
        if (o->status == OUT_WAITS && o->kind == Q20_OUT_JPEG)
            o->status = render_jpeg(eng, req, i, &raw, &res);
        else if (o->status == OUT_WAITS)
            render_images(eng, req, i, &raw, &res);
        if (o->status < 0)
            ALOGE("frame %u: output %d (%dx%d) not filled: %s", req->frame_number, i, o->width, o->height,
                  strerror(-o->status));
    }
    q20_v4l2_requeue(eng->v, &f);

    /* The precapture flash is used up by the still, or goes dark after a while without one. */
    if (has_jpeg) {
        eng->ae.flash_wanted = 0;
        eng->flash_hold = 0;
    } else if (eng->ae.flash_wanted && ++eng->flash_hold > FLASH_HOLD_FRAMES) {
        eng->ae.flash_wanted = 0;
        eng->flash_hold = 0;
    }
    if (eng->flash_lit && !(ctl->flash_mode == Q20_FLASH_TORCH) && !eng->ae.flash_wanted)
        set_flash(eng, 0);

    eng->ops.done(eng->ops.ctx, req, &res);
}

/* ------------------------------------------------------------------ thread and queue */

static void *capture_thread(void *arg)
{
    struct q20_engine *eng = arg;
    struct q20_req *req;
    int flushing;

    if (setpriority(PRIO_PROCESS, 0, CAPTURE_NICE) != 0) /* on Linux: of this thread alone */
        ALOGW("the capture thread keeps its priority: %s", strerror(errno));
    pthread_mutex_lock(&eng->lock);
    for (;;) {
        if (eng->head == NULL && !eng->stop) {
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_sec += IDLE_STOP_MS / 1000;
            ts.tv_nsec += (long)(IDLE_STOP_MS % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000L;
            }
            if (pthread_cond_timedwait(&eng->wake, &eng->lock, &ts) == ETIMEDOUT && eng->head == NULL &&
                q20_v4l2_streaming_mode(eng->v) >= 0) {
                /* Nobody wants frames: stop streaming (the precapture flash goes dark too). */
                pthread_mutex_unlock(&eng->lock);
                q20_v4l2_stop(eng->v);
                set_flash(eng, 0);
                eng->ae.flash_wanted = 0;
                pthread_mutex_lock(&eng->lock);
            }
            continue;
        }
        if (eng->head == NULL && eng->stop)
            break;
        req = eng->head;
        eng->head = req->next;
        if (eng->head == NULL)
            eng->tail = NULL;
        eng->queued--;
        eng->busy = 1;
        flushing = eng->flushing || eng->stop;
        pthread_cond_broadcast(&eng->space);
        pthread_mutex_unlock(&eng->lock);

        req->next = NULL;
        if (flushing)
            finish_failed(eng, req, Q20_RES_FLUSHED);
        else
            process(eng, req);

        pthread_mutex_lock(&eng->lock);
        eng->busy = 0;
        pthread_cond_broadcast(&eng->idle);
    }
    pthread_mutex_unlock(&eng->lock);
    q20_v4l2_stop(eng->v);
    set_flash(eng, 0);
    return NULL;
}

static int usable(const struct q20_camera_cfg *cfg, const struct q20_field *f)
{
    return f->preview_mode >= 0 && f->preview_mode < cfg->node.n_modes && f->still_mode >= 0 &&
           f->still_mode < cfg->node.n_modes && f->w > 0 && f->h > 0;
}

int q20_engine_new(const struct q20_camera_cfg *cfg, const struct q20_engine_ops *ops, struct q20_engine **out)
{
    struct q20_engine *eng;
    pthread_condattr_t attr;
    int rc;

    *out = NULL;
    if (!usable(cfg, &cfg->quick) || !usable(cfg, &cfg->whole) || ops->lock == NULL || ops->unlock == NULL ||
        ops->shutter == NULL || ops->done == NULL)
        return -EINVAL;
    eng = calloc(1, sizeof(*eng));
    if (eng == NULL)
        return -ENOMEM;
    eng->cfg = *cfg;
    eng->field = &eng->cfg.quick;
    eng->ops = *ops;
    eng->thumb = malloc(65536);
    eng->exif = malloc(Q20_EXIF_MAX);
    if (eng->thumb == NULL || eng->exif == NULL) {
        rc = -ENOMEM;
        goto fail;
    }
    rc = q20_v4l2_open(cfg->sys, &cfg->node, &eng->v);
    if (rc < 0) {
        ALOGE("%s: cannot open %s: %s", cfg->node.card, cfg->node.path, strerror(-rc));
        goto fail;
    }
    /* Starting limits until the driver's clamping is read at the first stream. */
    {
        int m;
        for (m = 0; m < cfg->node.n_modes; m++) {
            struct q20_exposure_limits *l = &eng->lim[m];
            l->frame_ns = l->frame_max_ns = cfg->node.modes[m].frame_ns;
            l->exp_min_ns = 100000;
            l->exp_max_ns = l->frame_ns * 95 / 100;
            l->again_min = 1.0f;
            l->again_max = cfg->node.gain.present ? cfg->node.gain.max / 256.0f : 1.0f;
            l->dgain_max = cfg->dgain_max > 1.0f ? cfg->dgain_max : 1.0f;
            l->mains_hz = cfg->mains_hz;
            eng->readout_ns[m] = l->frame_ns * 9 / 10;
        }
    }
    q20_ae_init(&eng->ae, &eng->lim[cfg->quick.preview_mode]);
    q20_awb_init(&eng->awb);
    q20_af_init(&eng->af, cfg->fixed_focus || !cfg->node.focus.present, cfg->focus_min, cfg->focus_max, cfg->focus_far,
                cfg->hyperfocal);
    eng->applied = eng->ae.want;
    history_reset(eng, &eng->applied);
    eng->applied_focus = -1;
    eng->applied_pattern = -1;
    pthread_mutex_init(&eng->lock, NULL);
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&eng->wake, &attr);
    pthread_condattr_destroy(&attr);
    pthread_cond_init(&eng->space, NULL);
    pthread_cond_init(&eng->idle, NULL);
    rc = pthread_create(&eng->thread, NULL, capture_thread, eng);
    if (rc != 0) {
        rc = -rc;
        q20_v4l2_close(eng->v);
        pthread_cond_destroy(&eng->wake);
        pthread_cond_destroy(&eng->space);
        pthread_cond_destroy(&eng->idle);
        pthread_mutex_destroy(&eng->lock);
        goto fail;
    }
    *out = eng;
    return 0;
fail:
    free(eng->thumb);
    free(eng->exif);
    free(eng);
    return rc;
}

int q20_engine_submit(struct q20_engine *eng, struct q20_req *req)
{
    pthread_mutex_lock(&eng->lock);
    while (eng->queued >= Q20_PIPELINE_DEPTH && !eng->flushing && !eng->stop)
        pthread_cond_wait(&eng->space, &eng->lock);
    if (eng->stop) {
        pthread_mutex_unlock(&eng->lock);
        return -ENODEV;
    }
    req->next = NULL;
    if (eng->tail)
        eng->tail->next = req;
    else
        eng->head = req;
    eng->tail = req;
    eng->queued++;
    pthread_cond_signal(&eng->wake);
    pthread_mutex_unlock(&eng->lock);
    return 0;
}

void q20_engine_set_field(struct q20_engine *eng, int whole)
{
    pthread_mutex_lock(&eng->lock);
    eng->field = whole ? &eng->cfg.whole : &eng->cfg.quick;
    pthread_mutex_unlock(&eng->lock);
}

void q20_engine_flush(struct q20_engine *eng)
{
    /* The capture thread hands back everything queued, in order, as flushed (results stay in frame order);
     * the request in progress drops its remaining outputs. */
    pthread_mutex_lock(&eng->lock);
    eng->flushing++;
    pthread_cond_broadcast(&eng->space);
    pthread_cond_signal(&eng->wake);
    while (eng->busy || eng->head != NULL)
        pthread_cond_wait(&eng->idle, &eng->lock);
    eng->flushing--;
    pthread_mutex_unlock(&eng->lock);
}

void q20_engine_free(struct q20_engine *eng)
{
    if (eng == NULL)
        return;
    q20_engine_flush(eng);
    pthread_mutex_lock(&eng->lock);
    eng->stop = 1;
    pthread_cond_broadcast(&eng->wake);
    pthread_cond_broadcast(&eng->space);
    pthread_mutex_unlock(&eng->lock);
    pthread_join(eng->thread, NULL);
    q20_v4l2_close(eng->v);
    pthread_cond_destroy(&eng->wake);
    pthread_cond_destroy(&eng->space);
    pthread_cond_destroy(&eng->idle);
    pthread_mutex_destroy(&eng->lock);
    free(eng->thumb);
    free(eng->exif);
    free(eng);
}
