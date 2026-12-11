// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

package org.bb2droid.camtest;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ImageFormat;
import android.graphics.Matrix;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureFailure;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.TotalCaptureResult;
import android.hardware.camera2.params.OutputConfiguration;
import android.hardware.camera2.params.SessionConfiguration;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.ExifInterface;
import android.media.Image;
import android.media.ImageReader;
import android.os.Environment;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Size;
import android.view.Surface;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.TimeUnit;

/**
 * The camera side: opens one camera, streams the preview into the TextureView's SurfaceTexture and takes
 * JPEG stills through an ImageReader. After start() everything runs on one HandlerThread. The activity reads
 * the volatile fields for its info panel and hears of changes through Listener, called on that thread.
 * Every failure ends up as text in state or last; nothing is logged.
 */
final class Rig {
    interface Listener {
        /** Camera, sizes, state or last still changed. */
        void changed();

        /** A still arrived: the image as a viewer shows it (EXIF orientation applied), or null. */
        void photo(Bitmap shown);
    }

    static final long STILL_TIMEOUT_MS = 15000;

    private final Context app;
    private final Listener listener;
    private final CameraManager cm;
    private final Runnable timeout = this::stillTimedOut;
    private final Executor exec = this::post;
    private HandlerThread thread;
    private volatile Handler bg;

    // Camera thread only.
    private int gen;
    private CameraDevice device;
    private CameraCaptureSession streams;
    private ImageReader reader;
    private Surface previewSurface;
    private SurfaceTexture texture;
    private long shotAt;
    private long shotResultMs;
    private int shotOrientation;
    private boolean opening;           // openCamera called, no callback yet
    private Runnable again;            // open to run once that callback came
    private CountDownLatch stopped;    // stop() waits on it while an open is on its way

    // Read by the activity.
    volatile int count;
    volatile int index;
    volatile String id = "-";
    volatile boolean front;
    volatile String facing = "?";
    volatile int sensor;
    volatile int level = -1;
    volatile int pw;
    volatile int ph;
    volatile int jw;
    volatile int jh;
    volatile String previewSizes = "";
    volatile int stillSizes;
    volatile boolean small;
    volatile boolean ready;
    volatile boolean busy;
    volatile int results;
    volatile int previewFailures;
    volatile String state = "starting";
    volatile String last = "none yet";

    Rig(Context c, Listener l) {
        app = c.getApplicationContext();
        listener = l;
        cm = c.getSystemService(CameraManager.class);
    }

    // ----- called on the UI thread --------------------------------------------------------------

    void start() {
        if (thread != null) return;
        thread = new HandlerThread("camera");
        thread.start();
        bg = new Handler(thread.getLooper());
    }

    /**
     * Closes the camera and ends the thread, so that the camera is free when onPause returns. When openCamera
     * has not answered yet, waits (up to 3 s) for its callback, which closes the device it brings.
     */
    void stop() {
        HandlerThread t = thread;
        if (t == null) return;
        CountDownLatch closed = new CountDownLatch(1);
        post(() -> {
            closeNow();
            if (opening) {
                stopped = closed;
            } else {
                closed.countDown();
            }
        });
        try {
            closed.await(3, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        t.quitSafely();
        try {
            t.join(2000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        thread = null;
        bg = null;
    }

    void open(SurfaceTexture st, int which, boolean smallStill) {
        post(() -> doOpen(st, which, smallStill));
    }

    void close() {
        post(this::closeNow);
    }

    void capture(int orientation) {
        post(() -> doCapture(orientation));
    }

    private void post(Runnable r) {
        Handler h = bg;
        if (h != null) h.post(r);
    }

    // ----- camera thread ------------------------------------------------------------------------

    private void set(String s) {
        state = s;
        listener.changed();
    }

    private void doOpen(SurfaceTexture st, int which, boolean smallStill) {
        closeNow();
        if (opening) {
            // The last openCamera has not answered: its callback closes that device, then this open runs.
            again = () -> doOpen(st, which, smallStill);
            return;
        }
        int g = gen;
        texture = st;
        small = smallStill;
        results = 0;
        previewFailures = 0;
        try {
            String[] ids = cm.getCameraIdList();
            count = ids.length;
            if (ids.length == 0) {
                set("FAIL the camera service reports no camera");
                return;
            }
            int i = Math.floorMod(which, ids.length);
            index = i;
            id = ids[i];
            CameraCharacteristics cc = cm.getCameraCharacteristics(ids[i]);
            Integer f = cc.get(CameraCharacteristics.LENS_FACING);
            front = f != null && f == CameraCharacteristics.LENS_FACING_FRONT;
            facing = f == null ? "?" : f == CameraCharacteristics.LENS_FACING_FRONT ? "front"
                    : f == CameraCharacteristics.LENS_FACING_BACK ? "back" : "external";
            Integer so = cc.get(CameraCharacteristics.SENSOR_ORIENTATION);
            sensor = so == null ? 0 : so;
            Integer lv = cc.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL);
            level = lv == null ? -1 : lv;
            StreamConfigurationMap map = cc.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
            if (map == null) {
                set("FAIL no stream configuration map");
                return;
            }
            int[][] stills = pairs(map.getOutputSizes(ImageFormat.JPEG));
            int[][] previews = pairs(map.getOutputSizes(SurfaceTexture.class));
            stillSizes = stills.length;
            previewSizes = list(previews);
            int si = smallStill ? Calc.nearest(stills, 1280, 720) : Calc.largest(stills);
            if (si < 0) {
                set("FAIL no JPEG output size");
                return;
            }
            jw = stills[si][0];
            jh = stills[si][1];
            int pi = Calc.preview(previews, jw, jh);
            if (pi < 0) {
                set("FAIL no preview (SurfaceTexture) output size");
                return;
            }
            pw = previews[pi][0];
            ph = previews[pi][1];
            set("opening camera " + id);
            opening = true;
            cm.openCamera(ids[i], new DeviceCallback(g), bg);
        } catch (CameraAccessException e) {
            opening = false;
            set("FAIL open: " + describe(e));
        } catch (RuntimeException e) {
            opening = false;
            set("FAIL open: " + describe(e));
        }
    }

    /** The answer to openCamera came (and a stale device is closed): let stop() go on, or run the next open. */
    private void settle() {
        opening = false;
        if (stopped != null) {
            stopped.countDown();
            stopped = null;
        }
        Runnable r = again;
        again = null;
        if (r != null) post(r);
    }

    private void configure(int g) {
        try {
            reader = ImageReader.newInstance(jw, jh, ImageFormat.JPEG, 2);
            reader.setOnImageAvailableListener(this::onStill, bg);
            texture.setDefaultBufferSize(pw, ph);
            previewSurface = new Surface(texture);
            SessionConfiguration sc = new SessionConfiguration(SessionConfiguration.SESSION_REGULAR,
                    Arrays.asList(new OutputConfiguration(previewSurface), new OutputConfiguration(reader.getSurface())),
                    exec, new SessionCallback(g));
            set("configuring: preview " + pw + "x" + ph + " + JPEG " + jw + "x" + jh);
            device.createCaptureSession(sc);
        } catch (CameraAccessException e) {
            set("FAIL configure: " + describe(e));
        } catch (RuntimeException e) {
            set("FAIL configure: " + describe(e));
        } catch (OutOfMemoryError e) {
            set("FAIL configure: out of memory");
        }
    }

    private void doCapture(int orientation) {
        if (busy) {
            last = "busy: the previous still has not arrived";
            listener.changed();
            return;
        }
        if (!ready || streams == null || device == null || reader == null) {
            last = "FAIL not ready: " + state;
            listener.changed();
            return;
        }
        try {
            CaptureRequest.Builder b = device.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
            b.addTarget(reader.getSurface());
            b.set(CaptureRequest.CONTROL_CAPTURE_INTENT, CaptureRequest.CONTROL_CAPTURE_INTENT_STILL_CAPTURE);
            b.set(CaptureRequest.JPEG_ORIENTATION, orientation);
            b.set(CaptureRequest.JPEG_QUALITY, (byte) 92);
            busy = true;
            shotAt = SystemClock.elapsedRealtime();
            shotResultMs = -1;
            shotOrientation = orientation;
            last = "capturing " + jw + "x" + jh + ", JPEG_ORIENTATION " + orientation + " ...";
            streams.capture(b.build(), new StillCallback(gen), bg);
            bg.postDelayed(timeout, STILL_TIMEOUT_MS);
        } catch (CameraAccessException e) {
            busy = false;
            last = "FAIL capture: " + describe(e);
        } catch (RuntimeException e) {
            busy = false;
            last = "FAIL capture: " + describe(e);
        }
        listener.changed();
    }

    private void stillTimedOut() {
        if (!busy) return;
        busy = false;
        last = "FAIL no JPEG within " + STILL_TIMEOUT_MS / 1000 + " s (capture result "
                + (shotResultMs >= 0 ? "after " + shotResultMs + " ms)" : "never came)");
        listener.changed();
    }

    private void onStill(ImageReader r) {
        if (r != reader) return;  // a reader closed since: its images are gone
        Image img = null;
        byte[] data;
        int w;
        int h;
        try {
            img = r.acquireNextImage();
            if (img == null) return;
            ByteBuffer buf = img.getPlanes()[0].getBuffer();
            data = new byte[buf.remaining()];
            buf.get(data);
            w = img.getWidth();
            h = img.getHeight();
        } catch (RuntimeException e) {
            finishStill("FAIL reading the JPEG: " + describe(e), null);
            return;
        } catch (OutOfMemoryError e) {
            finishStill("FAIL reading the JPEG: out of memory", null);
            return;
        } finally {
            if (img != null) img.close();
        }
        long ms = SystemClock.elapsedRealtime() - shotAt;
        boolean soi = data.length > 3 && (data[0] & 0xFF) == 0xFF && (data[1] & 0xFF) == 0xD8;
        String saved = save(data);
        int tag = exifTag(data);
        Bitmap shown = null;
        String decoded;
        try {
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeByteArray(data, 0, data.length, o);
            if (o.outWidth > 0 && o.outHeight > 0) {
                BitmapFactory.Options p = new BitmapFactory.Options();
                p.inSampleSize = Calc.sample(o.outWidth, o.outHeight, 900);
                p.inPreferredConfig = Bitmap.Config.RGB_565;
                Bitmap b = BitmapFactory.decodeByteArray(data, 0, data.length, p);
                if (b != null) shown = exifApplied(b, tag);
                decoded = o.outWidth + "x" + o.outHeight + (shown == null ? " but no image" : "");
            } else {
                decoded = "nothing";
            }
        } catch (OutOfMemoryError e) {
            decoded = "out of memory";
        } catch (RuntimeException e) {
            decoded = describe(e);
        }
        String verdict = soi && shown != null ? "OK" : "BAD JPEG";
        finishStill(verdict + " " + w + "x" + h + " " + data.length / 1024 + " KB in " + ms + " ms (result "
                + (shotResultMs >= 0 ? shotResultMs + " ms" : "-") + ")\n  decoded " + decoded + ", EXIF orientation "
                + tag + " for JPEG_ORIENTATION " + shotOrientation + "\n  " + saved, shown);
    }

    private void finishStill(String line, Bitmap shown) {
        busy = false;
        Handler h = bg;
        if (h != null) h.removeCallbacks(timeout);
        last = line;
        listener.photo(shown);
        listener.changed();
    }

    /** Writes the still into the app's own Pictures folder (no storage permission needed). */
    private String save(byte[] data) {
        File dir = app.getExternalFilesDir(Environment.DIRECTORY_PICTURES);
        if (dir == null) return "not saved: no external files folder";
        String name = "cam" + id + "-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".jpg";
        try (FileOutputStream out = new FileOutputStream(new File(dir, name))) {
            out.write(data);
        } catch (IOException | RuntimeException e) {
            return "not saved: " + describe(e);
        }
        return "saved Pictures/" + name;
    }

    private static int exifTag(byte[] data) {
        try {
            return new ExifInterface(new ByteArrayInputStream(data)).getAttributeInt(ExifInterface.TAG_ORIENTATION, 0);
        } catch (IOException | RuntimeException e) {
            return -1;
        }
    }

    private static Bitmap exifApplied(Bitmap b, int tag) {
        int rot = Calc.exifRotation(tag);
        boolean mirror = Calc.exifMirror(tag);
        if (rot == 0 && !mirror) return b;
        Matrix m = new Matrix();
        m.setRotate(rot);
        if (mirror) m.postScale(-1, 1);
        return Bitmap.createBitmap(b, 0, 0, b.getWidth(), b.getHeight(), m, true);
    }

    private void closeNow() {
        gen++;
        ready = false;
        again = null;
        if (busy) {
            busy = false;
            last = "still cancelled: camera closed";
        }
        Handler h = bg;
        if (h != null) h.removeCallbacks(timeout);
        if (streams != null) {
            streams.close();
            streams = null;
        }
        if (device != null) {
            device.close();
            device = null;
        }
        if (reader != null) {
            reader.close();
            reader = null;
        }
        if (previewSurface != null) {
            previewSurface.release();
            previewSurface = null;
        }
        set("closed");
    }

    private final class DeviceCallback extends CameraDevice.StateCallback {
        private final int g;
        private boolean answered;

        DeviceCallback(int g) {
            this.g = g;
        }

        /** Only the first callback answers openCamera; a later error of the same device does not. */
        private void answer() {
            if (answered) return;
            answered = true;
            settle();
        }

        @Override
        public void onOpened(CameraDevice d) {
            if (g != gen) {
                d.close();
                answer();
                return;
            }
            device = d;
            answer();
            configure(g);
        }

        @Override
        public void onDisconnected(CameraDevice d) {
            d.close();
            if (g == gen) {
                closeNow();
                set("FAIL disconnected (another app took the camera, or the camera service restarted)");
            }
            answer();
        }

        @Override
        public void onError(CameraDevice d, int error) {
            d.close();
            if (g == gen) {
                closeNow();
                set("FAIL device error " + error + " " + deviceError(error));
            }
            answer();
        }
    }

    private final class SessionCallback extends CameraCaptureSession.StateCallback {
        private final int g;

        SessionCallback(int g) {
            this.g = g;
        }

        @Override
        public void onConfigured(CameraCaptureSession s) {
            if (g != gen) {
                s.close();
                return;
            }
            streams = s;
            try {
                CaptureRequest.Builder b = device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
                b.addTarget(previewSurface);
                s.setRepeatingRequest(b.build(), previewResults, bg);
                ready = true;
                set("streaming");
            } catch (CameraAccessException e) {
                set("FAIL preview request: " + describe(e));
            } catch (RuntimeException e) {
                set("FAIL preview request: " + describe(e));
            }
        }

        @Override
        public void onConfigureFailed(CameraCaptureSession s) {
            if (g != gen) return;
            set("FAIL CameraCaptureSession onConfigureFailed: preview " + pw + "x" + ph + " + JPEG " + jw + "x" + jh
                    + (small ? "" : " (S: try the small still)"));
        }
    }

    private final CameraCaptureSession.CaptureCallback previewResults = new CameraCaptureSession.CaptureCallback() {
        @Override
        public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest r, TotalCaptureResult t) {
            results++;
        }

        @Override
        public void onCaptureFailed(CameraCaptureSession s, CaptureRequest r, CaptureFailure f) {
            previewFailures++;
        }
    };

    private final class StillCallback extends CameraCaptureSession.CaptureCallback {
        private final int g;

        StillCallback(int g) {
            this.g = g;
        }

        @Override
        public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest r, TotalCaptureResult t) {
            if (g == gen) shotResultMs = SystemClock.elapsedRealtime() - shotAt;
        }

        @Override
        public void onCaptureFailed(CameraCaptureSession s, CaptureRequest r, CaptureFailure f) {
            if (g != gen || !busy) return;
            // The image may still come (wasImageCaptured); onStill then reports it.
            if (f.wasImageCaptured()) return;
            finishStill("FAIL capture failed: reason " + f.getReason()
                    + (f.getReason() == CaptureFailure.REASON_FLUSHED ? " FLUSHED" : " ERROR")
                    + ", frame " + f.getFrameNumber(), null);
        }
    }

    // ----- text ---------------------------------------------------------------------------------

    private static int[][] pairs(Size[] sizes) {
        if (sizes == null) return new int[0][];
        int[][] p = new int[sizes.length][];
        for (int i = 0; i < sizes.length; i++) p[i] = new int[] {sizes[i].getWidth(), sizes[i].getHeight()};
        return p;
    }

    private static String list(int[][] sizes) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < sizes.length && i < 4; i++) b.append(i == 0 ? "" : " ").append(sizes[i][0]).append('x').append(sizes[i][1]);
        if (sizes.length > 4) b.append(" +").append(sizes.length - 4);
        return b.toString();
    }

    static String describe(Throwable e) {
        String s = e.getClass().getSimpleName();
        if (e instanceof CameraAccessException) s += " reason " + ((CameraAccessException) e).getReason();
        return e.getMessage() == null ? s : s + ": " + e.getMessage();
    }

    static String deviceError(int e) {
        switch (e) {
            case CameraDevice.StateCallback.ERROR_CAMERA_IN_USE: return "CAMERA_IN_USE";
            case CameraDevice.StateCallback.ERROR_MAX_CAMERAS_IN_USE: return "MAX_CAMERAS_IN_USE";
            case CameraDevice.StateCallback.ERROR_CAMERA_DISABLED: return "CAMERA_DISABLED";
            case CameraDevice.StateCallback.ERROR_CAMERA_DEVICE: return "CAMERA_DEVICE";
            case CameraDevice.StateCallback.ERROR_CAMERA_SERVICE: return "CAMERA_SERVICE";
            default: return "?";
        }
    }

    static String levelName(int l) {
        switch (l) {
            case CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED: return "LIMITED";
            case CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_FULL: return "FULL";
            case CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY: return "LEGACY";
            case CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_3: return "LEVEL_3";
            case CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL_EXTERNAL: return "EXTERNAL";
            default: return "?";
        }
    }
}
