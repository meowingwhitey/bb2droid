// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/* BlackBerry Classic (Q20): the small 3A of camera.q20. What it does and why: aaa.h. */
#include <math.h>
#include <string.h>

#include "aaa.h"

/* Mean luma the AE aims for, as a share of the raw range (linear): middle grey lands near sRGB 115. */
#define AE_TARGET 0.15
/* |log2(target / measured)| below this counts as converged (about 12 %). */
#define AE_TOLERANCE 0.17
/* Share of the ratio applied per step (log space), when the error is small. */
#define AE_DAMPING 0.75
/* Longest exposure before the gain is raised: 1/30 s, against camera shake and for a smooth preview. */
#define AE_FAST_EXPOSURE_NS 33333333LL
/* The one of a sensor that gives two frames per 1/30 s: longer ones would leave less than 30 frames, so the
 * exposure goes from here straight to 1/30 s, once there is light enough for that at 1x. */
#define AE_HALF_EXPOSURE_NS 16666667LL
/* Next step in the dark, then what the frame-rate range allows. */
#define AE_SLOW_EXPOSURE_NS 50000000LL
/* Gains above which each of the two goes longer: the preview would rather be smooth, a still clean. */
#define AE_FAST_GAIN_PREVIEW 8.0
#define AE_SLOW_GAIN_PREVIEW 16.0
#define AE_FAST_GAIN_STILL 4.0
#define AE_SLOW_GAIN_STILL 12.0
/* Precapture gives up after this many frames and reports what it has. */
#define AE_PRECAPTURE_MAX 30
/* Frames a precapture with the flash runs at least: one to light the LED, the exposure latency, two to settle. */
#define AE_PRECAPTURE_FLASH_MIN 6

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* Lamps flicker at twice the mains frequency. */
static int64_t flicker_period_ns(int antibanding, int mains_hz)
{
    if (antibanding == Q20_ANTIBANDING_AUTO)
        antibanding = mains_hz == 60 ? Q20_ANTIBANDING_60HZ : Q20_ANTIBANDING_50HZ;
    switch (antibanding) {
    case Q20_ANTIBANDING_50HZ:
        return 10000000LL;
    case Q20_ANTIBANDING_60HZ:
        return 8333333LL;
    default:
        return 0;
    }
}

int q20_mains_hz(const char *tz)
{
    /* 60 Hz: the Americas but for these places, and the places of the second list. Not in it: Pacific/Midway, where
     * nobody lives. It is the first zone of Android's list, and a phone that was never told its zone can have it. */
    static const char *const americas_50[] = {
        "Argentina/", "Asuncion", "Barbados", "Buenos_Aires", "Catamarca", "Cayenne", "Cordoba", "Coyhaique",
        "Curacao", "Danmarkshavn", "Dominica", "Godthab", "Grenada", "Guadeloupe", "Jamaica", "Jujuy", "Kralendijk",
        "La_Paz", "Martinique", "Mendoza", "Miquelon", "Montevideo", "Nuuk", "Punta_Arenas", "Rosario", "Santiago",
        "Scoresbysund", "St_Lucia", "St_Vincent",
    };
    static const char *const others_60[] = {
        "Asia/Manila", "Asia/Riyadh", "Asia/Seoul", "Asia/Taipei", "Canada/", "Pacific/Chuuk", "Pacific/Guam",
        "Pacific/Honolulu", "Pacific/Johnston", "Pacific/Kosrae", "Pacific/Kwajalein", "Pacific/Majuro",
        "Pacific/Pago_Pago", "Pacific/Palau", "Pacific/Pohnpei", "Pacific/Saipan", "Pacific/Truk", "Pacific/Wake",
        "Pacific/Yap", "US/",
    };
    unsigned i;

    if (tz == NULL)
        return 50;
    if (strncmp(tz, "America/", 8) == 0) {
        for (i = 0; i < sizeof(americas_50) / sizeof(americas_50[0]); i++)
            if (strncmp(tz + 8, americas_50[i], strlen(americas_50[i])) == 0)
                return 50;
        return 60;
    }
    for (i = 0; i < sizeof(others_60) / sizeof(others_60[0]); i++)
        if (strncmp(tz, others_60[i], strlen(others_60[i])) == 0)
            return 60;
    return 50;
}

/* Longest frame time the request's frame-rate range allows, within what the sensor can do. */
static int64_t frame_cap_ns(const struct q20_ctl *ctl, const struct q20_exposure_limits *lim)
{
    int64_t cap = lim->frame_ns;

    if (ctl != NULL && ctl->fps_min > 0) {
        int64_t want = 1000000000LL / ctl->fps_min;
        if (want > cap)
            cap = want;
    }
    if (cap > lim->frame_max_ns)
        cap = lim->frame_max_ns > lim->frame_ns ? lim->frame_max_ns : lim->frame_ns;
    return cap;
}

/* Exposure time limit for a frame time: the sensor keeps the same margin below the frame time. */
static int64_t exposure_cap_ns(const struct q20_exposure_limits *lim, int64_t frame_ns)
{
    int64_t margin = lim->frame_ns - lim->exp_max_ns;
    int64_t cap = frame_ns - (margin > 0 ? margin : 0);

    return cap > lim->exp_min_ns ? cap : lim->exp_min_ns;
}

static void split_gain(double gain, const struct q20_exposure_limits *lim, struct q20_exposure *e)
{
    double again = clampd(gain, lim->again_min, lim->again_max);
    double dgain = clampd(gain / again, 1.0, lim->dgain_max > 1.0f ? lim->dgain_max : 1.0);

    e->again = (float)again;
    e->dgain = (float)dgain;
}

int64_t q20_ae_frame_ns(const struct q20_exposure_limits *lim, int64_t exp_ns)
{
    int64_t margin = lim->frame_ns - lim->exp_max_ns;
    int64_t frame = exp_ns + (margin > 0 ? margin : 0);

    return frame > lim->frame_ns ? frame : lim->frame_ns;
}

/* The longest whole number of flicker periods in an exposure time (the time itself below one period). */
static double whole_periods(double exp, int64_t period, const struct q20_exposure_limits *lim)
{
    double whole;

    if (period <= 0 || exp < (double)period)
        return exp;
    whole = floor(exp / (double)period) * (double)period;
    return whole >= (double)lim->exp_min_ns ? whole : exp;
}

/* Total exposure (ns x gain) into exposure time and gains. */
static void split(double total, const struct q20_ctl *ctl, const struct q20_exposure_limits *lim,
                  struct q20_exposure *e)
{
    int64_t frame_cap = frame_cap_ns(ctl, lim);
    double cap = (double)exposure_cap_ns(lim, frame_cap);
    double fast = cap < (double)AE_FAST_EXPOSURE_NS ? cap : (double)AE_FAST_EXPOSURE_NS;
    double slow = cap < (double)AE_SLOW_EXPOSURE_NS ? cap : (double)AE_SLOW_EXPOSURE_NS;
    double half = fast < (double)AE_HALF_EXPOSURE_NS ? fast : (double)AE_HALF_EXPOSURE_NS;
    int64_t period = flicker_period_ns(ctl ? ctl->antibanding : Q20_ANTIBANDING_AUTO, lim->mains_hz);
    int still = ctl != NULL && ctl->intent == Q20_INTENT_STILL_CAPTURE;
    double fast_gain = still ? AE_FAST_GAIN_STILL : AE_FAST_GAIN_PREVIEW;
    double slow_gain = still ? AE_SLOW_GAIN_STILL : AE_SLOW_GAIN_PREVIEW;
    double exp;

    /* What fits in the mode's own frame needs no longer one. */
    if ((double)lim->exp_max_ns > half)
        half = (double)lim->exp_max_ns < fast ? (double)lim->exp_max_ns : fast;
    fast = whole_periods(fast, period, lim);
    half = whole_periods(half, period, lim);
    if (total < fast) {
        exp = total < half ? whole_periods(total, period, lim) : half;
    } else if (total <= fast * fast_gain || slow <= fast) {
        exp = fast;
    } else {
        /* Dark: a longer exposure (fewer frames per second, within the range) before more gain. */
        exp = clampd(total / fast_gain, fast, slow);
        if (total > slow * slow_gain && cap > slow)
            exp = clampd(total / slow_gain, slow, cap);
        exp = whole_periods(exp, period, lim);
    }
    if (exp < (double)lim->exp_min_ns)
        exp = (double)lim->exp_min_ns;
    e->exp_ns = (int64_t)exp;
    split_gain(total / exp, lim, e);
    e->frame_ns = q20_ae_frame_ns(lim, e->exp_ns);
    if (e->frame_ns > frame_cap)
        e->frame_ns = frame_cap;
}

static double total_of(const struct q20_exposure *e)
{
    return (double)e->exp_ns * e->again * e->dgain;
}

void q20_ae_init(struct q20_ae *ae, const struct q20_exposure_limits *lim)
{
    struct q20_ctl ctl;

    memset(ae, 0, sizeof(*ae));
    memset(&ctl, 0, sizeof(ctl));
    ctl.antibanding = Q20_ANTIBANDING_AUTO;
    /* Indoors-ish start: 1/30 s at 2x. */
    split(AE_FAST_EXPOSURE_NS * 2.0, &ctl, lim, &ae->want);
    ae->state = Q20_AE_STATE_INACTIVE;
    ae->last_ratio = 1.0;
}

void q20_ae_resplit(struct q20_ae *ae, const struct q20_ctl *ctl, const struct q20_exposure_limits *lim)
{
    double total = total_of(&ae->want);

    split(total > 0.0 ? total : AE_FAST_EXPOSURE_NS, ctl, lim, &ae->want);
}

int32_t q20_ae_iso(const struct q20_exposure *e)
{
    return (int32_t)lrint(100.0 * e->again * e->dgain);
}

void q20_ae_manual(const struct q20_ctl *ctl, const struct q20_exposure_limits *lim, struct q20_exposure *out)
{
    int64_t frame_cap = lim->frame_max_ns > lim->frame_ns ? lim->frame_max_ns : lim->frame_ns;
    int64_t exp = ctl->exposure_ns > 0 ? ctl->exposure_ns : AE_FAST_EXPOSURE_NS;
    int64_t cap = exposure_cap_ns(lim, frame_cap);

    if (exp < lim->exp_min_ns)
        exp = lim->exp_min_ns;
    if (exp > cap)
        exp = cap;
    out->exp_ns = exp;
    split_gain(ctl->iso > 0 ? ctl->iso / 100.0 : 1.0, lim, out);
    out->frame_ns = q20_ae_frame_ns(lim, exp);
}

void q20_ae_frame(struct q20_ae *ae, const struct q20_ctl *ctl, const struct q20_exposure_limits *lim,
                  const struct q20_exposure *got, const struct q20_stats *st, int range, int has_flash)
{
    double target, measured, ratio, err, total, max_total, min_total;
    int arrived, converged;
    int flash_mode = ctl->ae_mode == Q20_AE_ON_ALWAYS_FLASH || ctl->ae_mode == Q20_AE_ON_AUTO_FLASH ||
                     ctl->ae_mode == Q20_AE_ON_AUTO_FLASH_REDEYE;

    if (ctl->mode == Q20_MODE_OFF || ctl->ae_mode == Q20_AE_OFF) {
        q20_ae_manual(ctl, lim, &ae->want);
        ae->state = Q20_AE_STATE_INACTIVE;
        ae->precapture = 0;
        ae->flash_wanted = 0;
        ae->converged_frames = 0;
        return;
    }
    if (ctl->ae_trigger == Q20_TRIGGER_CANCEL) {
        ae->precapture = 0;
        ae->flash_wanted = 0;
    } else if (ctl->ae_trigger == Q20_TRIGGER_START && !ctl->ae_lock) {
        ae->precapture = 1;
        ae->converged_frames = 0;
        ae->flash_wanted = has_flash && flash_mode &&
                           (ctl->ae_mode == Q20_AE_ON_ALWAYS_FLASH || ae->dark);
    }
    if (ctl->ae_lock) {
        ae->state = Q20_AE_STATE_LOCKED;
        ae->precapture = 0;
        return;
    }

    if (range < 16)
        range = 16;
    target = AE_TARGET * range * pow(2.0, (double)ctl->ae_comp / Q20_EV_STEP_DEN);
    if (st->clipped > 0.05)
        target *= 0.85;
    measured = st->luma > 0.5 ? st->luma : 0.5;
    ratio = target / measured;
    err = log2(ratio);
    ae->last_ratio = ratio;
    converged = fabs(err) < AE_TOLERANCE;

    /* The frame shows the last step once its exposure time and analogue gain match (the digital gain is
     * applied here, not in the sensor, so it always matches). */
    arrived = fabs((double)got->exp_ns - (double)ae->want.exp_ns) <= 0.03 * (double)ae->want.exp_ns + 20000.0 &&
              fabs(got->again - ae->want.again) <= 0.03f * ae->want.again;

    {
        struct q20_exposure lo, hi;
        lo.exp_ns = lim->exp_min_ns;
        lo.again = lim->again_min > 0.0f ? lim->again_min : 1.0f;
        lo.dgain = 1.0f;
        min_total = total_of(&lo);
        /* What split() can reach: the longest exposure of whole flicker periods, not the longest one. */
        split(1e15, ctl, lim, &hi);
        max_total = total_of(&hi);
    }
    total = total_of(got);
    if (arrived && !converged) {
        double step = clampd(ratio, 1.0 / 8.0, 8.0);
        if (fabs(err) < 2.0)
            step = pow(step, AE_DAMPING);
        split(clampd(total * step, min_total, max_total), ctl, lim, &ae->want);
    }
    ae->dark = total >= max_total * 0.97 && ratio > 1.4;
    ae->converged_frames = converged ? ae->converged_frames + 1 : 0;
    /* At a limit and still off target: nothing more can be done, report converged. */
    if (!converged && arrived && ((total >= max_total * 0.97 && ratio > 1.0) || (total <= min_total * 1.03 && ratio < 1.0)))
        converged = 1;

    if (ae->precapture) {
        /* At least the trigger frame and the next one in PRECAPTURE; with the flash lit, enough frames for the
         * LED to come on and its exposure change to reach the sensor. */
        int min_frames = ae->flash_wanted ? AE_PRECAPTURE_FLASH_MIN : 2;
        ae->precapture++;
        if ((converged && arrived && ae->precapture > min_frames) || ae->precapture > AE_PRECAPTURE_MAX) {
            ae->precapture = 0;
            ae->state = (!ae->flash_wanted && ae->dark && flash_mode && has_flash &&
                         ctl->ae_mode != Q20_AE_ON_ALWAYS_FLASH) ? Q20_AE_STATE_FLASH_REQUIRED
                                                                 : Q20_AE_STATE_CONVERGED;
        } else {
            ae->state = Q20_AE_STATE_PRECAPTURE;
        }
        return;
    }
    if (converged)
        ae->state = (ae->dark && has_flash && (ctl->ae_mode == Q20_AE_ON_AUTO_FLASH ||
                                               ctl->ae_mode == Q20_AE_ON_AUTO_FLASH_REDEYE))
                        ? Q20_AE_STATE_FLASH_REQUIRED : Q20_AE_STATE_CONVERGED;
    else
        ae->state = Q20_AE_STATE_SEARCHING;
}

/* ------------------------------------------------------------------ AWB */

/* R and B gains for the presets (G = 1). Typical for small Bayer sensors; no calibration exists. */
static void preset_gains(int mode, float g[3])
{
    float r = 1.9f, b = 1.6f;

    switch (mode) {
    case Q20_AWB_INCANDESCENT: r = 1.25f; b = 2.6f; break;
    case Q20_AWB_FLUORESCENT: r = 1.6f; b = 2.15f; break;
    case Q20_AWB_WARM_FLUORESCENT: r = 1.4f; b = 2.35f; break;
    case Q20_AWB_DAYLIGHT: r = 1.9f; b = 1.55f; break;
    case Q20_AWB_CLOUDY_DAYLIGHT: r = 2.05f; b = 1.4f; break;
    case Q20_AWB_TWILIGHT: r = 1.5f; b = 2.0f; break;
    case Q20_AWB_SHADE: r = 2.2f; b = 1.3f; break;
    default: break;
    }
    g[0] = r;
    g[1] = 1.0f;
    g[2] = b;
}

void q20_awb_init(struct q20_awb *awb)
{
    memset(awb, 0, sizeof(*awb));
    preset_gains(Q20_AWB_DAYLIGHT, awb->gain);
    awb->state = Q20_AWB_STATE_INACTIVE;
    awb->mode = Q20_AWB_AUTO;
}

void q20_awb_frame(struct q20_awb *awb, const struct q20_ctl *ctl, const struct q20_stats *st)
{
    double tr, tb, nr, nb;

    if (ctl->awb_mode != awb->mode) {
        awb->mode = ctl->awb_mode;
        awb->state = Q20_AWB_STATE_INACTIVE;
    }
    if (ctl->mode == Q20_MODE_OFF || ctl->awb_mode == Q20_AWB_OFF) {
        awb->state = Q20_AWB_STATE_INACTIVE;
        return;
    }
    if (ctl->awb_mode != Q20_AWB_AUTO) {
        preset_gains(ctl->awb_mode, awb->gain);
        awb->state = Q20_AWB_STATE_INACTIVE;
        return;
    }
    if (ctl->awb_lock) {
        awb->state = Q20_AWB_STATE_LOCKED;
        return;
    }
    /* Grey world: the means of the cells that are neither clipped nor near black. Too little light: keep. */
    if (st->mean[0] < 4.0 || st->mean[1] < 4.0 || st->mean[2] < 4.0) {
        if (awb->state == Q20_AWB_STATE_INACTIVE || awb->state == Q20_AWB_STATE_LOCKED)
            awb->state = Q20_AWB_STATE_SEARCHING;
        return;
    }
    tr = clampd(st->mean[1] / st->mean[0], 0.6, 4.0);
    tb = clampd(st->mean[1] / st->mean[2], 0.6, 4.0);
    /* 30 % of the way per frame, in log space. */
    nr = exp(log(awb->gain[0]) + 0.3 * (log(tr) - log(awb->gain[0])));
    nb = exp(log(awb->gain[2]) + 0.3 * (log(tb) - log(awb->gain[2])));
    awb->gain[0] = (float)nr;
    awb->gain[1] = 1.0f;
    awb->gain[2] = (float)nb;
    awb->state = fabs(tr / nr - 1.0) < 0.03 && fabs(tb / nb - 1.0) < 0.03 ? Q20_AWB_STATE_CONVERGED
                                                                           : Q20_AWB_STATE_SEARCHING;
}

/* ------------------------------------------------------------------ AF */

/* Distance of two places of a search. The sharpness of fine detail falls to half within 24 codes on either side of its
 * peak (measured on the phone), so three places always stand on the peak. */
#define AF_STEP 24
/* On each side the walk ends where the measure is below this share of the best: soon when the focus searches by itself,
 * which should not be seen much; a search that was asked for looks past small peaks (something behind the subject). */
#define AF_PAST_PASSIVE 0.85
#define AF_PAST_ACTIVE 0.5
/* The walk changes sides where the place reached is worse than the last one of the other side by these factors: after
 * the first step, which shows where it goes up, and later, when a change costs more time. */
#define AF_TURN_FIRST 0.98
#define AF_TURN 0.8
/* The best place must beat the worst by this factor, else there is nothing to focus on. */
#define AF_MIN_GAIN 1.15
/* A search ends after this many frames with what it has. */
#define AF_MAX_FRAMES 150
/* The watch: frames that make the picture of a scene; factors in contrast and light that make it another scene, and
 * for how many frames in a row; how little two frames differ when nothing moves, and for how many frames that has to
 * last; the longest wait for it. A film would rather keep its focus. */
#define AF_KNOWN 4
#define AF_OTHER 1.8
#define AF_OTHER_VIDEO 2.5
#define AF_OTHER_LIGHT 1.4
#define AF_OTHER_LIGHT_VIDEO 1.8
#define AF_UNLIKE 4
#define AF_CALM_CONTRAST 1.25
#define AF_CALM_LIGHT 1.1
#define AF_CALM 3
#define AF_CALM_VIDEO 8
#define AF_WAIT 60
/* A search is repeated, this often at most, when the picture stays below this share of the best it had measured (the
 * hand moved). */
#define AF_KEPT 0.6
#define AF_TRIES 2

void q20_af_init(struct q20_af *af, int fixed, int min, int max, int far, int rest)
{
    memset(af, 0, sizeof(*af));
    af->fixed = fixed || max <= min;
    af->min = min;
    af->max = max > min ? max : min;
    af->far = far < af->min ? af->min : far > af->max ? af->max : far;
    af->rest = rest < af->min ? af->min : rest > af->max ? af->max : rest;
    af->pos = af->rest;
    af->state = Q20_AF_STATE_INACTIVE;
    af->mode = -1;
    af->settled = 1;
}

static void move_to(struct q20_af *af, int pos)
{
    af->pos = pos < af->min ? af->min : pos > af->max ? af->max : pos;
}

/* The factor between two measures. */
static double apart(double a, double b)
{
    a = a > 1e-9 ? a : 1e-9;
    b = b > 1e-9 ? b : 1e-9;
    return a > b ? a / b : b / a;
}

/* From where the lens is, first to the side with more room. */
static void search_from_here(struct q20_af *af)
{
    af->up = af->pos < (af->far + af->max) / 2;
    af->n = 0;
}

static void search_start(struct q20_af *af, int active)
{
    af->search = 1;
    af->active = active;
    af->frames = 0;
    af->known = 0;
    search_from_here(af);
}

/* The place after the last one on a side; -1: the lens goes no further. */
static int next_place(const struct q20_af *af, int up)
{
    int from = af->at[up ? af->high : af->low], pos = from + (up ? AF_STEP : -AF_STEP);

    if (pos > af->max)
        pos = af->max - from >= AF_STEP / 2 ? af->max : -1;
    else if (pos < af->min)
        pos = from - af->min >= AF_STEP / 2 ? af->min : -1;
    return pos;
}

/* Whether there is nothing left to look for on a side. */
static int side_done(const struct q20_af *af, int up)
{
    return af->value[up ? af->high : af->low] <
               af->value[af->best] * (af->active ? AF_PAST_ACTIVE : AF_PAST_PASSIVE) || next_place(af, up) < 0;
}

/* Whether one of the places measured stands out. */
static int found(const struct q20_af *af)
{
    double least;
    int i;

    if (af->n == 0)
        return 0;
    least = af->value[0];
    for (i = 1; i < af->n; i++)
        if (af->value[i] < least)
            least = af->value[i];
    return af->value[af->best] > 0.0 && af->value[af->best] >= least * AF_MIN_GAIN;
}

/* The top of the parabola through the logarithms of the best value and of its two neighbours. */
static int peak(const struct q20_af *af)
{
    int at = af->at[af->best], lo = -1, hi = -1, i;
    double x0, x2, s0, s2, bend, top;

    for (i = 0; i < af->n; i++) {
        if (af->at[i] < at && (lo < 0 || af->at[i] > af->at[lo]))
            lo = i;
        if (af->at[i] > at && (hi < 0 || af->at[i] < af->at[hi]))
            hi = i;
    }
    if (lo < 0 || hi < 0 || af->value[lo] <= 0.0 || af->value[hi] <= 0.0)
        return at;
    x0 = af->at[lo] - at;
    x2 = af->at[hi] - at;
    s0 = log(af->value[lo] / af->value[af->best]) / x0;
    s2 = log(af->value[hi] / af->value[af->best]) / x2;
    bend = (s0 - s2) / (x0 - x2);
    if (bend >= 0.0)
        return at;
    top = -(s0 - bend * x0) / (2.0 * bend);
    return at + (int)lrint(clampd(top, x0 / 2.0, x2 / 2.0));
}

/* The end of a search: 1 with the lens sent to the sharpest place, -1 when there is none (the hyperfocal distance).
 * Below the code the lens starts to move at, the places are all the same: the last of them is no peak. */
static int search_end(struct q20_af *af)
{
    int ok = found(af) && af->at[af->best] > af->min;

    af->search = 0;
    move_to(af, ok ? peak(af) : af->rest);
    return ok ? 1 : -1;
}

/* One frame of a search. 0 while it runs, then as search_end(). */
static int search_frame(struct q20_af *af, const struct q20_af_view *v)
{
    int k, done, other;

    if (++af->frames > AF_MAX_FRAMES)
        return search_end(af);
    if (!v->settled)
        return 0;
    if (af->n > 0 && apart(v->light, af->light) > AF_OTHER_LIGHT)
        search_from_here(af); /* this is not the scene it began with */
    k = af->n++;
    if (k == 0) {
        af->light = v->light;
        af->low = af->high = af->best = 0;
    } else if (af->up) {
        af->high = k;
    } else {
        af->low = k;
    }
    af->at[k] = af->pos;
    af->value[k] = v->contrast;
    if (v->contrast > af->value[af->best])
        af->best = k;
    done = side_done(af, af->up);
    other = side_done(af, !af->up);
    if ((done && other) || af->n == Q20_AF_MAX_STEPS)
        return search_end(af);
    if (done || (!other && v->contrast < af->value[af->up ? af->low : af->high] * (k == 1 ? AF_TURN_FIRST : AF_TURN)))
        af->up = !af->up;
    move_to(af, next_place(af, af->up));
    return 0;
}

/* The scene is not known (any more): a search is due as soon as the picture is calm. */
static void scene_lost(struct q20_af *af)
{
    af->stale = 1;
    af->waited = 0;
    af->calm = 0;
    af->unlike = 0;
    af->alike = 0;
}

/* A frame of a continuous mode while no search runs. Returns 1 when one should start. */
static int watch(struct q20_af *af, const struct q20_af_view *v)
{
    int video = af->mode == Q20_AF_CONTINUOUS_VIDEO, calm, unlike;

    if (!v->settled)
        return 0;
    calm = apart(v->contrast, af->last_contrast) < AF_CALM_CONTRAST && apart(v->light, af->last_light) < AF_CALM_LIGHT;
    af->last_contrast = v->contrast;
    af->last_light = v->light;
    af->calm = calm ? af->calm + 1 : 0;
    if (v->lit != af->lit) {
        /* The LED makes another picture of the same scene. Where nothing could be seen before, it is worth a look. */
        af->lit = v->lit;
        af->known = 0;
        if (af->focused <= 0)
            scene_lost(af);
    }
    if (!af->stale && af->known < AF_KNOWN) {
        af->contrast = (af->contrast * af->known + v->contrast) / (af->known + 1);
        af->light = (af->light * af->known + v->light) / (af->known + 1);
        af->known++;
        if (af->known == AF_KNOWN && af->focused > 0 && af->contrast < af->value[af->best] * AF_KEPT &&
            af->tries < AF_TRIES) {
            af->tries++;
            af->known = 0;
            scene_lost(af);
        }
        return 0;
    }
    if (af->known == AF_KNOWN) {
        unlike = apart(v->contrast, af->contrast) > (video ? AF_OTHER_VIDEO : AF_OTHER) ||
                 apart(v->light, af->light) > (video ? AF_OTHER_LIGHT_VIDEO : AF_OTHER_LIGHT);
        af->unlike = unlike ? af->unlike + 1 : 0;
        af->alike = unlike ? 0 : af->alike + 1;
        if (!af->stale && af->unlike >= AF_UNLIKE) {
            int calm_for = af->calm;
            scene_lost(af);
            af->calm = calm_for;
            af->tries = 0;
        } else if (af->stale && af->alike >= AF_UNLIKE) {
            af->stale = 0; /* it was only somebody passing by */
        }
    }
    if (!af->stale)
        return 0;
    return ++af->waited > AF_WAIT || (v->steady && af->calm >= (video ? AF_CALM_VIDEO : AF_CALM));
}

int q20_af_hurry(struct q20_af *af)
{
    int locked = af->state == Q20_AF_STATE_FOCUSED_LOCKED || af->state == Q20_AF_STATE_NOT_FOCUSED_LOCKED;

    if (!af->fixed && !af->search && af->stale && !locked &&
        (af->mode == Q20_AF_CONTINUOUS_PICTURE || af->mode == Q20_AF_CONTINUOUS_VIDEO)) {
        search_start(af, 0);
        af->state = Q20_AF_STATE_PASSIVE_SCAN;
    }
    return af->search;
}

void q20_af_frame(struct q20_af *af, const struct q20_ctl *ctl, const struct q20_af_view *v, float min_focus)
{
    int mode = ctl->mode == Q20_MODE_OFF ? Q20_AF_OFF : ctl->af_mode;
    int done;

    af->settled = v->settled;
    if (af->fixed) {
        af->mode = mode;
        af->state = Q20_AF_STATE_INACTIVE;
        return;
    }
    if (mode != af->mode) {
        af->mode = mode;
        af->search = 0;
        af->lock = 0;
        af->state = Q20_AF_STATE_INACTIVE;
        af->focused = 0;
        af->known = 0;
        af->tries = 0;
        scene_lost(af);
    }
    switch (mode) {
    case Q20_AF_OFF:
    case Q20_AF_EDOF: {
        double d = min_focus > 0.0f ? clampd(ctl->focus_diopters / min_focus, 0.0, 1.0) : 0.0;
        move_to(af, af->far + (int)lrint(d * (af->max - af->far)));
        af->state = Q20_AF_STATE_INACTIVE;
        return;
    }
    case Q20_AF_AUTO:
    case Q20_AF_MACRO:
        if (ctl->af_trigger == Q20_TRIGGER_CANCEL) {
            af->search = 0;
            af->state = Q20_AF_STATE_INACTIVE;
        } else if (ctl->af_trigger == Q20_TRIGGER_START) {
            search_start(af, 1);
            af->state = Q20_AF_STATE_ACTIVE_SCAN;
        }
        break;
    case Q20_AF_CONTINUOUS_VIDEO:
    case Q20_AF_CONTINUOUS_PICTURE:
    default:
        if (ctl->af_trigger == Q20_TRIGGER_CANCEL) {
            if (af->search) {
                af->search = 0;
                af->known = 0;
                scene_lost(af);
            }
            af->lock = 0;
            af->state = Q20_AF_STATE_INACTIVE;
            return;
        }
        if (af->state == Q20_AF_STATE_FOCUSED_LOCKED || af->state == Q20_AF_STATE_NOT_FOCUSED_LOCKED)
            return;
        if (ctl->af_trigger == Q20_TRIGGER_START) {
            if (mode == Q20_AF_CONTINUOUS_VIDEO && (af->search || af->stale)) {
                /* Locks at once, wherever the search is. */
                if (af->search && af->n > 0)
                    move_to(af, af->at[af->best]);
                af->search = 0;
                af->known = 0;
                scene_lost(af);
                af->state = Q20_AF_STATE_NOT_FOCUSED_LOCKED;
                return;
            }
            q20_af_hurry(af);
            if (!af->search) {
                af->state = af->focused > 0 ? Q20_AF_STATE_FOCUSED_LOCKED : Q20_AF_STATE_NOT_FOCUSED_LOCKED;
                return;
            }
            af->lock = 1;
        } else if (!af->search) {
            if (watch(af, v))
                search_start(af, 0);
            else if (!af->stale && af->focused)
                af->state = af->focused > 0 ? Q20_AF_STATE_PASSIVE_FOCUSED : Q20_AF_STATE_PASSIVE_UNFOCUSED;
        }
        if (af->search)
            af->state = Q20_AF_STATE_PASSIVE_SCAN;
        break;
    }
    if (!af->search)
        return;
    done = search_frame(af, v);
    if (!done)
        return;
    af->focused = done;
    af->known = 0;
    af->stale = 0;
    if (af->active || af->lock)
        af->state = done > 0 ? Q20_AF_STATE_FOCUSED_LOCKED : Q20_AF_STATE_NOT_FOCUSED_LOCKED;
    else
        af->state = done > 0 ? Q20_AF_STATE_PASSIVE_FOCUSED : Q20_AF_STATE_PASSIVE_UNFOCUSED;
    af->lock = 0;
}

int q20_af_lens_state(const struct q20_af *af)
{
    return !af->fixed && (af->search || !af->settled) ? Q20_LENS_MOVING : Q20_LENS_STATIONARY;
}

float q20_af_diopters(const struct q20_af *af, float min_focus)
{
    if (af->fixed || af->max <= af->far || af->pos <= af->far)
        return 0.0f;
    return (float)(min_focus * (double)(af->pos - af->far) / (af->max - af->far));
}
