// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

package org.bb2droid.camtest;

/**
 * Checks of Calc on the computer, with no phone and no Android class. build.sh runs it inside the build
 * container (JDK 11) before it packages the APK; hosttest/test_camtest.py runs it when the computer has a
 * JDK. Exit status 1 on any failure.
 *
 * The rotation checks use a model of their own: 2 x 2 integer matrices in screen coordinates (y down) for
 * "rotate clockwise", "mirror" and the NATIVE_WINDOW_TRANSFORM bits (flips first, then the 90 degree
 * rotation), and they check that the service transform followed by the app's view rotation shows the sensor
 * image rotated by the wanted total (mirrored for the front camera). The matrix read-back is checked against
 * a copy of SurfaceTexture::computeTransformMatrix. The fit is checked by moving the corners of the picture.
 */
public final class CalcCheck {
    private static int checks;
    private static int failures;

    private static final int[] I = {1, 0, 0, 1};
    private static final int[] H = {-1, 0, 0, 1};
    private static final int[] V = {1, 0, 0, -1};
    private static final int[] R90 = {0, -1, 1, 0};

    private CalcCheck() {}

    public static void main(String[] args) {
        rotations();
        serviceTable();
        readBack();
        fit();
        sizes();
        exif();
        System.out.println("CalcCheck: " + checks + " checks, " + failures + " failed");
        if (failures > 0) System.exit(1);
    }

    private static void check(boolean ok, String what) {
        checks++;
        if (!ok) {
            failures++;
            System.out.println("FAIL " + what);
        }
    }

    private static int[] mul(int[] a, int[] b) {
        return new int[] {a[0] * b[0] + a[1] * b[2], a[0] * b[1] + a[1] * b[3],
                          a[2] * b[0] + a[3] * b[2], a[2] * b[1] + a[3] * b[3]};
    }

    private static boolean same(int[] a, int[] b) {
        for (int i = 0; i < 4; i++) if (a[i] != b[i]) return false;
        return true;
    }

    /** Clockwise rotation on the screen: (x, y) to (-y, x) for 90 with y pointing down. */
    private static int[] rot(int deg) {
        int[] r = I;
        for (int i = 0; i < Calc.norm(deg) / 90; i++) r = mul(R90, r);
        return r;
    }

    /** What a transform does to the picture: flip H, then flip V, then rotate 90 clockwise. */
    private static int[] model(int flags) {
        int[] m = I;
        if ((flags & Calc.FLIP_H) != 0) m = mul(H, m);
        if ((flags & Calc.FLIP_V) != 0) m = mul(V, m);
        if ((flags & Calc.ROT_90) != 0) m = mul(R90, m);
        return m;
    }

    private static void rotations() {
        int[] angles = {0, 90, 180, 270};
        for (int side = 0; side < 2; side++) {
            boolean front = side == 1;
            for (int s : angles) {
                int[] service = model(Calc.serviceFlags(front, s));
                // The service transform: rotate by the sensor orientation, then mirror for the front camera.
                check(same(service, front ? mul(H, rot(s)) : rot(s)), "service transform " + (front ? "front " : "back ") + s);
                for (int d : angles) {
                    int auto = Calc.total(front, s, d);
                    check(auto == (front ? Calc.norm(s + d) : Calc.norm(s - d)), "total formula " + front + " " + s + " " + d);
                    // Automatic: the app only undoes the display rotation, for both cameras (Camera2Basic does the same).
                    check(Calc.viewRotation(front, s, auto) == Calc.norm(-d), "auto view rotation " + front + " " + s + " " + d);
                    check(Calc.sensorFor(front, auto, d) == s, "sensorFor " + front + " " + s + " " + d);
                    for (int o = -1; o < 4; o++) {
                        int total = o < 0 ? auto : o * 90;
                        int r = Calc.viewRotation(front, s, total);
                        int[] shown = mul(rot(r), service);
                        int[] wanted = front ? mul(H, rot(total)) : rot(total);
                        check(same(shown, wanted), "view after service " + front + " s=" + s + " d=" + d + " total=" + total);
                    }
                }
            }
        }
        check(Calc.norm(-90) == 270 && Calc.norm(450) == 90 && Calc.norm(0) == 0, "norm");
    }

    private static void serviceTable() {
        // frameworks/av/camera/CameraUtils.cpp getRotationTransform, Android 12.
        int[] back = {0, Calc.ROT_90, Calc.FLIP_H | Calc.FLIP_V, Calc.FLIP_H | Calc.FLIP_V | Calc.ROT_90};
        int[] front = {Calc.FLIP_H, Calc.FLIP_H ^ (Calc.FLIP_H | Calc.FLIP_V | Calc.ROT_90),
                       Calc.FLIP_H ^ (Calc.FLIP_H | Calc.FLIP_V), Calc.FLIP_H ^ Calc.ROT_90};
        for (int i = 0; i < 4; i++) {
            check(Calc.serviceFlags(false, i * 90) == back[i], "CameraUtils table back " + i * 90);
            check(Calc.serviceFlags(true, i * 90) == front[i], "CameraUtils table front " + i * 90);
        }
        check(Calc.flagsName(Calc.ROT_90).equals("ROT_90") && Calc.flagsName(7).equals("ROT_270")
                && Calc.flagsName(3).equals("ROT_180") && Calc.flagsName(0).equals("none"), "flag names");
    }

    // Column-major 4 x 4, as in SurfaceTexture.
    private static float[] mul4(float[] a, float[] b) {
        float[] o = new float[16];
        for (int c = 0; c < 4; c++) {
            for (int r = 0; r < 4; r++) {
                float v = 0;
                for (int k = 0; k < 4; k++) v += a[k * 4 + r] * b[c * 4 + k];
                o[c * 4 + r] = v;
            }
        }
        return o;
    }

    /** Copy of SurfaceTexture::computeTransformMatrix: xform = FlipV * Crop * (FlipH? * FlipV? * Rot90?). */
    private static float[] surfaceTexture(int flags, float sx, float sy, float tx, float ty) {
        float[] flipH = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1};
        float[] flipV = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1};
        float[] rot90 = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1};
        float[] xform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        if ((flags & Calc.FLIP_H) != 0) xform = mul4(xform, flipH);
        if ((flags & Calc.FLIP_V) != 0) xform = mul4(xform, flipV);
        if ((flags & Calc.ROT_90) != 0) xform = mul4(xform, rot90);
        float[] crop = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 1, 0, tx, ty, 0, 1};
        return mul4(flipV, mul4(crop, xform));
    }

    private static void readBack() {
        float[][] crops = {{1, 1, 0, 0}, {0.98f, 0.95f, 0.01f, 0.02f}, {0.5f, 0.75f, 0.25f, 0}};
        for (int f = 0; f < 8; f++) {
            for (float[] c : crops) {
                check(Calc.flagsFromMatrix(surfaceTexture(f, c[0], c[1], c[2], c[3])) == f, "read back flags " + f);
            }
            for (int g = 0; g < f; g++) check(!same(Calc.linear(f), Calc.linear(g)), "distinct transforms " + f + " " + g);
        }
        check(Calc.flagsFromMatrix(new float[3]) == -1 && Calc.flagsFromMatrix(null) == -1, "read back of a bad matrix");
    }

    private static void fit() {
        int[][] views = {{720, 600}, {600, 720}, {600, 600}, {720, 720}, {720, 560}};
        int[][] buffers = {{1640, 926}, {1612, 1208}, {640, 480}};
        int[] flagSets = {0, Calc.ROT_90, 3, 7, Calc.FLIP_H, 5, 6};
        for (int[] v : views) {
            for (int[] b : buffers) {
                for (int flags : flagSets) {
                    for (int r = 0; r < 360; r += 90) {
                        float[] f = Calc.fit(v[0], v[1], b[0], b[1], flags, r);
                        String what = "fit view " + v[0] + "x" + v[1] + " buffer " + b[0] + "x" + b[1] + " flags " + flags + " rot " + r;
                        if (f == null) {
                            check(false, what + ": null");
                            continue;
                        }
                        // The view stretches the transformed picture over the view: corner (u, v) at (u W, v H).
                        double[][] p = new double[4][];
                        int[][] uv = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
                        double cx = v[0] / 2.0;
                        double cy = v[1] / 2.0;
                        double a = Math.toRadians(r);
                        for (int i = 0; i < 4; i++) {
                            double x = (uv[i][0] * v[0] - cx) * f[0];
                            double y = (uv[i][1] * v[1] - cy) * f[1];
                            double xr = x * Math.cos(a) - y * Math.sin(a);
                            double yr = x * Math.sin(a) + y * Math.cos(a);
                            p[i] = new double[] {xr * f[2] + cx, yr * f[2] + cy};
                        }
                        double minX = 1e9;
                        double maxX = -1e9;
                        double minY = 1e9;
                        double maxY = -1e9;
                        for (double[] q : p) {
                            minX = Math.min(minX, q[0]);
                            maxX = Math.max(maxX, q[0]);
                            minY = Math.min(minY, q[1]);
                            maxY = Math.max(maxY, q[1]);
                        }
                        double e = 0.01;
                        check(minX >= -e && minY >= -e && maxX <= v[0] + e && maxY <= v[1] + e, what + ": inside the view");
                        check(Math.abs(minX - (v[0] - maxX)) < e && Math.abs(minY - (v[1] - maxY)) < e, what + ": centred");
                        check(Math.abs(maxX - minX - v[0]) < e || Math.abs(maxY - minY - v[1]) < e, what + ": fills the width or the height");
                        // Undistorted: the picture's u edge carries the buffer width (height when the transform turns it).
                        double uEdge = Math.hypot(p[1][0] - p[0][0], p[1][1] - p[0][1]);
                        double vEdge = Math.hypot(p[3][0] - p[0][0], p[3][1] - p[0][1]);
                        boolean swap = (flags & Calc.ROT_90) != 0;
                        double want = swap ? (double) b[1] / b[0] : (double) b[0] / b[1];
                        check(Math.abs(uEdge / vEdge - want) < 1e-3, what + ": aspect " + uEdge / vEdge + " want " + want);
                    }
                }
            }
        }
        check(Calc.fit(0, 600, 1640, 926, 0, 0) == null && Calc.fit(600, 600, 0, 0, 0, 0) == null, "fit of an empty size");
    }

    private static void sizes() {
        int[][] stills = {{1280, 720}, {3280, 1852}, {640, 360}, {1920, 1080}};
        check(Calc.largest(stills) == 1, "largest still");
        check(Calc.nearest(stills, 1280, 720) == 0, "small still 1280x720");
        check(Calc.nearest(new int[][] {{3280, 1852}, {1640, 926}}, 1280, 720) == 1, "small still without 1280x720");
        check(Calc.largest(new int[0][]) == -1 && Calc.nearest(new int[0][], 1280, 720) == -1, "no sizes");
        // The Q20 back camera as the HAL reports it: one preview size.
        check(Calc.preview(new int[][] {{1640, 926}}, 3280, 1852) == 0, "Q20 back preview");
        check(Calc.preview(new int[][] {{1612, 1208}}, 1612, 1208) == 0, "Q20 front preview");
        int[][] many = {{3280, 1852}, {1280, 720}, {1640, 926}, {640, 480}};
        check(Calc.preview(many, 3280, 1852) == 2, "preview with the still's shape");
        check(Calc.preview(many, 640, 480) == 3, "preview 4:3");
        check(Calc.preview(new int[][] {{3280, 1852}, {2592, 1944}}, 3280, 1852) == 1, "only large sizes: the smallest");
        check(Calc.preview(new int[0][], 3280, 1852) == -1, "no preview size");
    }

    private static void exif() {
        int[] rot = {0, 0, 0, 180, 180, 90, 90, 270, 270};
        boolean[] mirror = {false, false, true, false, true, true, false, true, false};
        for (int tag = 0; tag <= 8; tag++) {
            check(Calc.exifRotation(tag) == rot[tag] && Calc.exifMirror(tag) == mirror[tag], "EXIF orientation " + tag);
        }
        check(Calc.sample(3280, 1852, 900) == 4 && Calc.sample(1612, 1208, 900) == 2 && Calc.sample(800, 600, 900) == 1,
              "decode sample size");
    }
}
