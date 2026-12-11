// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

package org.bb2droid.camtest;

/**
 * Rotation and size arithmetic of the preview and the still. Plain Java with no Android class, so that
 * build.sh can check it on the computer (hosttest/CalcCheck.java). Angles are clockwise degrees, multiples
 * of 90. "Display" is Display.getRotation() in degrees.
 */
final class Calc {
    /** NATIVE_WINDOW_TRANSFORM_* bits: flips are applied before the 90 degree rotation. */
    static final int FLIP_H = 1;
    static final int FLIP_V = 2;
    static final int ROT_90 = 4;

    private Calc() {}

    static int norm(int deg) {
        return ((deg % 360) + 360) % 360;
    }

    /**
     * Rotation from the sensor image to the screen. Back: sensor - display. Front: sensor + display, then
     * mirrored. The same value is the JPEG_ORIENTATION of a still (a still is not mirrored).
     */
    static int total(boolean front, int sensor, int display) {
        return front ? norm(sensor + display) : norm(sensor - display);
    }

    /** Transform bits of a rotation by 0, 90, 180 or 270. */
    static int rotFlags(int deg) {
        switch (norm(deg)) {
            case 90: return ROT_90;
            case 180: return FLIP_H | FLIP_V;
            case 270: return FLIP_H | FLIP_V | ROT_90;
            default: return 0;
        }
    }

    /**
     * Transform that the camera service puts on a preview stream (CameraUtils::getRotationTransform):
     * rotate by the sensor orientation; front: and mirror. Flips come first in the bits, so "rotate s,
     * then mirror" is FLIP_H with a rotation of 360 - s.
     */
    static int serviceFlags(boolean front, int sensor) {
        return front ? rotFlags(360 - sensor) ^ FLIP_H : rotFlags(sensor);
    }

    /**
     * Clockwise rotation the app gives the TextureView content, on top of the service transform, so that
     * the sensor image reaches the screen rotated by total (and mirrored for the front camera).
     * Back: R(v) R(s) = R(total). Front: R(v) M R(s) = M R(s - v) = M R(total).
     */
    static int viewRotation(boolean front, int sensor, int total) {
        return front ? norm(sensor - total) : norm(total - sensor);
    }

    /** SENSOR_ORIENTATION for which total would be the automatic value at this display rotation. */
    static int sensorFor(boolean front, int total, int display) {
        return front ? norm(total - display) : norm(total + display);
    }

    /**
     * Matrix steps for a TextureView of w x h that shows a bufW x bufH buffer under the given service
     * transform, turned by rot: the view stretches the transformed buffer over w x h; scale it back to its
     * own shape (sx, sy), rotate by rot, then scale by s to fit inside the view, all about the centre.
     * Returns {sx, sy, s}, or null for an empty size.
     */
    static float[] fit(int w, int h, int bufW, int bufH, int flags, int rot) {
        if (w <= 0 || h <= 0 || bufW <= 0 || bufH <= 0) return null;
        boolean swap = (flags & ROT_90) != 0;
        float cw = swap ? bufH : bufW;
        float ch = swap ? bufW : bufH;
        boolean turn = norm(rot) % 180 == 90;
        float rw = turn ? ch : cw;
        float rh = turn ? cw : ch;
        return new float[] {cw / w, ch / h, Math.min(w / rw, h / rh)};
    }

    /** Row-major 2 x 2 linear part of a transform in texture coordinates, as SurfaceTexture builds it. */
    static int[] linear(int flags) {
        int[] x = {1, 0, 0, 1};
        if ((flags & FLIP_H) != 0) x = mul(x, new int[] {-1, 0, 0, 1});
        if ((flags & FLIP_V) != 0) x = mul(x, new int[] {1, 0, 0, -1});
        if ((flags & ROT_90) != 0) x = mul(x, new int[] {0, -1, 1, 0});
        return x;
    }

    static int[] mul(int[] a, int[] b) {
        return new int[] {a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3],
                          a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3]};
    }

    /**
     * Transform bits read back from SurfaceTexture.getTransformMatrix (column-major 4 x 4), or -1.
     * The matrix is FlipV x Crop x Transform; the crop only scales the rows by positive factors, so
     * after undoing FlipV (row 1 negated) the signs are those of the transform.
     */
    static int flagsFromMatrix(float[] m) {
        if (m == null || m.length < 16) return -1;
        int[] seen = {sign(m[0]), sign(m[4]), -sign(m[1]), -sign(m[5])};
        for (int f = 0; f < 8; f++) {
            int[] x = linear(f);
            if (x[0] == seen[0] && x[1] == seen[1] && x[2] == seen[2] && x[3] == seen[3]) return f;
        }
        return -1;
    }

    private static int sign(float v) {
        return v > 1e-4f ? 1 : v < -1e-4f ? -1 : 0;
    }

    static String flagsName(int f) {
        switch (f) {
            case 0: return "none";
            case FLIP_H: return "FLIP_H";
            case FLIP_V: return "FLIP_V";
            case FLIP_H | FLIP_V: return "ROT_180";
            case ROT_90: return "ROT_90";
            case FLIP_H | ROT_90: return "FLIP_H|ROT_90";
            case FLIP_V | ROT_90: return "FLIP_V|ROT_90";
            case FLIP_H | FLIP_V | ROT_90: return "ROT_270";
            default: return "?";
        }
    }

    /** Index of the largest size ({w, h} pairs), or -1. */
    static int largest(int[][] sizes) {
        int best = -1;
        long area = -1;
        for (int i = 0; i < sizes.length; i++) {
            long a = (long) sizes[i][0] * sizes[i][1];
            if (a > area) {
                area = a;
                best = i;
            }
        }
        return best;
    }

    /** Index of the size whose area is closest to w x h (the larger one on a tie), or -1. */
    static int nearest(int[][] sizes, int w, int h) {
        int best = -1;
        long want = (long) w * h;
        long gap = Long.MAX_VALUE;
        for (int i = 0; i < sizes.length; i++) {
            long a = (long) sizes[i][0] * sizes[i][1];
            long g = Math.abs(a - want);
            if (g < gap || (g == gap && best >= 0 && a > (long) sizes[best][0] * sizes[best][1])) {
                gap = g;
                best = i;
            }
        }
        return best;
    }

    /**
     * Index of the preview size: at most 1920 x 1088, the shape closest to the still's, then the largest;
     * the smallest size when none is small enough; -1 when there is none.
     */
    static int preview(int[][] sizes, int stillW, int stillH) {
        int best = -1;
        double bestGap = Double.MAX_VALUE;
        long bestArea = -1;
        double want = stillW > 0 && stillH > 0 ? (double) stillW / stillH : 16.0 / 9.0;
        for (int i = 0; i < sizes.length; i++) {
            long a = (long) sizes[i][0] * sizes[i][1];
            if (sizes[i][0] <= 0 || sizes[i][1] <= 0 || a > 1920L * 1088) continue;
            double g = Math.abs((double) sizes[i][0] / sizes[i][1] - want);
            if (g < bestGap - 1e-3 || (Math.abs(g - bestGap) <= 1e-3 && a > bestArea)) {
                bestGap = g;
                bestArea = a;
                best = i;
            }
        }
        if (best >= 0) return best;
        long small = Long.MAX_VALUE;
        for (int i = 0; i < sizes.length; i++) {
            long a = (long) sizes[i][0] * sizes[i][1];
            if (a < small) {
                small = a;
                best = i;
            }
        }
        return best;
    }

    /** Clockwise rotation a viewer applies for an EXIF orientation tag (then mirrors, see exifMirror). */
    static int exifRotation(int tag) {
        switch (tag) {
            case 3: case 4: return 180;
            case 5: case 6: return 90;
            case 7: case 8: return 270;
            default: return 0;
        }
    }

    /** True when the EXIF orientation tag also mirrors the image (after the rotation). */
    static boolean exifMirror(int tag) {
        return tag == 2 || tag == 4 || tag == 5 || tag == 7;
    }

    /** Smallest power of two that brings the longer side of a w x h image down to max or less. */
    static int sample(int w, int h, int max) {
        int s = 1;
        while (Math.max(w, h) / s > max) s *= 2;
        return s;
    }
}
