// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

package org.bb2droid.camtest;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.Matrix;
import android.graphics.SurfaceTexture;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.hardware.display.DisplayManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Display;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.Locale;

/**
 * Q20 Camera Test: one screen with the preview, an info panel and five buttons. Keyboard first: F/1 switch
 * camera, R/2 rotation override, Space/Enter/3 still, S/4 still size, I info panel, Back leaves.
 * Privacy: no Log call; the only file written is each still, into the app's own Pictures folder.
 */
public final class MainActivity extends Activity
        implements TextureView.SurfaceTextureListener, Rig.Listener, DisplayManager.DisplayListener {
    private static final int SWITCH = 1;
    private static final int ROTATE = 2;
    private static final int SHOOT = 3;
    private static final int SIZE = 4;
    private static final int INFO = 5;
    private static final int[] OVERRIDES = {-1, 0, 90, 180, 270};
    private static final long PHOTO_MS = 4000;
    private static final int TEXT = 0xFFECEFF1;

    private final Handler ui = new Handler(Looper.getMainLooper());
    private final Runnable tick = this::tick;
    private final Runnable hidePhoto = this::hidePhoto;
    private final Runnable update = this::update;
    private final float[] tex = new float[16];
    private Rig rig;
    private DisplayManager displays;
    private TextureView view;
    private ImageView photo;
    private TextView info;
    private boolean resumed;
    private boolean asked;
    private int want;
    private boolean small;
    private int override = -1;
    private int infoMode;
    private int applied;
    private int seen = -1;
    private long frames;
    private long tickFrames;
    private long tickAt;
    private int tickResults;
    private float fps;
    private float rps;

    // Alt on the Q20 is usually tapped, then the letter: the latch of the hardware test app.
    private boolean altHeld;
    private boolean altUsed;
    private boolean altLatched;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        rig = new Rig(this, this);
        displays = getSystemService(DisplayManager.class);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(0xFF000000);

        FrameLayout stage = new FrameLayout(this);
        view = new TextureView(this);
        view.setSurfaceTextureListener(this);
        view.setKeepScreenOn(true);
        stage.addView(view, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        photo = new ImageView(this);
        photo.setScaleType(ImageView.ScaleType.FIT_CENTER);
        photo.setBackgroundColor(0xFF000000);
        photo.setVisibility(View.GONE);
        stage.addView(photo, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        info = new TextView(this);
        info.setTypeface(Typeface.MONOSPACE);
        info.setTextSize(11);
        info.setTextColor(TEXT);
        info.setBackgroundColor(0xA0000000);
        info.setPadding(px(4), px(2), px(4), px(2));
        stage.addView(info, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.START));
        root.addView(stage, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(px(2), px(2), px(2), px(2));
        TextView shoot = button("Shoot", "Space 3", SHOOT);
        row.addView(button("Switch", "F 1", SWITCH), cell());
        row.addView(button("Rotate", "R 2", ROTATE), cell());
        row.addView(shoot, cell());
        row.addView(button("Size", "S 4", SIZE), cell());
        row.addView(button("Info", "I", INFO), cell());
        root.addView(row, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        setContentView(root);
        shoot.setFocusedByDefault(true);
        shoot.requestFocus();
    }

    // ----- lifecycle ----------------------------------------------------------------------------

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        WindowInsetsController c = getWindow().getInsetsController();
        if (c != null) {
            c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            c.hide(WindowInsets.Type.systemBars());
        }
        rig.start();
        displays.registerDisplayListener(this, ui);
        tickAt = SystemClock.elapsedRealtime();
        tickFrames = frames;
        tickResults = 0;
        ui.post(tick);
        if (granted()) {
            open();
        } else if (!asked) {
            asked = true;
            requestPermissions(new String[] {Manifest.permission.CAMERA}, 1);
        }
        update();
    }

    @Override
    protected void onPause() {
        resumed = false;
        ui.removeCallbacks(tick);
        displays.unregisterDisplayListener(this);
        rig.stop();
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        ui.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] permissions, int[] results) {
        open();
        update();
    }

    @Override
    public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        update();
    }

    private boolean granted() {
        return checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED;
    }

    /** (Re)opens camera number want once the activity runs, the permission is there and the view has its texture. */
    private void open() {
        if (!resumed || !granted() || !view.isAvailable()) return;
        seen = -1;
        rig.open(view.getSurfaceTexture(), want, small);
    }

    // ----- preview ------------------------------------------------------------------------------

    @Override
    public void onSurfaceTextureAvailable(SurfaceTexture st, int w, int h) {
        open();
        update();
    }

    @Override
    public void onSurfaceTextureSizeChanged(SurfaceTexture st, int w, int h) {
        update();
    }

    @Override
    public boolean onSurfaceTextureDestroyed(SurfaceTexture st) {
        rig.close();
        return true;
    }

    @Override
    public void onSurfaceTextureUpdated(SurfaceTexture st) {
        frames++;
        if (seen < 0 || frames % 60 == 0) {
            st.getTransformMatrix(tex);
            seen = Calc.flagsFromMatrix(tex);
        }
    }

    @Override
    public void onDisplayAdded(int id) {}

    @Override
    public void onDisplayRemoved(int id) {}

    @Override
    public void onDisplayChanged(int id) {
        update();
    }

    private int displayDegrees() {
        Display d = getDisplay();
        return d == null ? 0 : d.getRotation() * 90;
    }

    private int total(int display) {
        return override >= 0 ? override : Calc.total(rig.front, rig.sensor, display);
    }

    /** TextureView matrix: undo the stretch of the service-rotated buffer, turn it, fit it in the view. */
    private void transform() {
        int w = view.getWidth();
        int h = view.getHeight();
        boolean front = rig.front;
        int s = rig.sensor;
        int r = Calc.viewRotation(front, s, total(displayDegrees()));
        float[] f = Calc.fit(w, h, rig.pw, rig.ph, Calc.serviceFlags(front, s), r);
        if (f == null) return;
        float cx = w / 2f;
        float cy = h / 2f;
        Matrix m = new Matrix();
        m.postScale(f[0], f[1], cx, cy);
        m.postRotate(r, cx, cy);
        m.postScale(f[2], f[2], cx, cy);
        view.setTransform(m);
        applied = r;
    }

    // ----- camera events (camera thread) --------------------------------------------------------

    @Override
    public void changed() {
        ui.post(update);
    }

    @Override
    public void photo(Bitmap shown) {
        if (shown != null) ui.post(() -> showPhoto(shown));
    }

    private void showPhoto(Bitmap b) {
        photo.setImageBitmap(b);
        photo.setVisibility(View.VISIBLE);
        ui.removeCallbacks(hidePhoto);
        ui.postDelayed(hidePhoto, PHOTO_MS);
    }

    private void hidePhoto() {
        ui.removeCallbacks(hidePhoto);
        if (photo.getVisibility() != View.VISIBLE) return;
        photo.setVisibility(View.GONE);
        photo.setImageBitmap(null);
    }

    // ----- actions and keys ---------------------------------------------------------------------

    private void act(int a) {
        hidePhoto();
        switch (a) {
            case SWITCH:
                want = rig.count > 0 ? (rig.index + 1) % rig.count : want + 1;
                override = -1;
                open();
                break;
            case ROTATE:
                int i = 0;
                while (i < OVERRIDES.length && OVERRIDES[i] != override) i++;
                override = OVERRIDES[(i + 1) % OVERRIDES.length];
                break;
            case SHOOT:
                if (!granted()) {
                    requestPermissions(new String[] {Manifest.permission.CAMERA}, 1);
                    break;
                }
                // JPEG_ORIENTATION follows the reported sensor orientation; the override is for the preview only.
                rig.capture(Calc.total(rig.front, rig.sensor, displayDegrees()));
                break;
            case SIZE:
                small = !small;
                open();
                break;
            case INFO:
                infoMode = (infoMode + 1) % 3;
                break;
            default:
                break;
        }
        update();
    }

    private static int action(int typed) {
        switch (typed) {
            case 'f': case 'F': case '1': return SWITCH;
            case 'r': case 'R': case '2': return ROTATE;
            case '3': return SHOOT;
            case 's': case 'S': case '4': return SIZE;
            case 'i': case 'I': return INFO;
            default: return 0;
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        int k = e.getKeyCode();
        int typed = trackAlt(e);
        boolean first = e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0;
        // Space and Enter would click the focused button: they always shoot. The trackpad press (DPAD_CENTER) clicks.
        if (k == KeyEvent.KEYCODE_SPACE || k == KeyEvent.KEYCODE_ENTER || k == KeyEvent.KEYCODE_NUMPAD_ENTER
                || k == KeyEvent.KEYCODE_CAMERA) {
            if (first) act(SHOOT);
            return true;
        }
        int a = e.getAction() == KeyEvent.ACTION_DOWN ? action(typed) : 0;
        if (a != 0) {
            if (first) act(a);
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    /** Character of a key press with the Alt latch applied; 0 for other events. */
    private int trackAlt(KeyEvent e) {
        int k = e.getKeyCode();
        if (k == KeyEvent.KEYCODE_ALT_LEFT || k == KeyEvent.KEYCODE_ALT_RIGHT) {
            if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) {
                altHeld = true;
                altUsed = false;
            } else if (e.getAction() == KeyEvent.ACTION_UP) {
                altHeld = false;
                if (!altUsed) altLatched = !altLatched;
            }
            return 0;
        }
        if (e.getAction() != KeyEvent.ACTION_DOWN) return 0;
        int meta = e.getMetaState();
        if (altLatched) meta |= KeyEvent.META_ALT_ON | KeyEvent.META_ALT_LEFT_ON;
        int typed = e.getUnicodeChar(meta);
        if (altHeld) altUsed = true;
        if (e.getRepeatCount() == 0 && !KeyEvent.isModifierKey(k)) altLatched = false;
        return typed;
    }

    // ----- info panel ---------------------------------------------------------------------------

    private void tick() {
        long now = SystemClock.elapsedRealtime();
        long dt = now - tickAt;
        if (dt >= 1000) {
            int r = rig.results;
            fps = (frames - tickFrames) * 1000f / dt;
            rps = Math.max(0, r - tickResults) * 1000f / dt;
            tickFrames = frames;
            tickResults = r;
            tickAt = now;
        }
        refresh();
        ui.postDelayed(tick, 500);
    }

    private void update() {
        transform();
        refresh();
    }

    private void refresh() {
        if (infoMode == 2) {
            info.setVisibility(View.GONE);
            return;
        }
        info.setVisibility(View.VISIBLE);
        Rig c = rig;
        int d = displayDegrees();
        boolean front = c.front;
        int s = c.sensor;
        int auto = Calc.total(front, s, d);
        int total = total(d);
        String how = override >= 0 ? "OVERRIDE" : "auto";
        String st = granted() ? c.state : "no camera permission: Shoot asks again";
        if (infoMode == 1) {
            info.setText(f("cam %s %s · sensor %d · total %d %s · %.1f fps\n%s", c.id, c.facing, s, total, how, fps,
                    c.last.split("\n", 2)[0]));
            return;
        }
        int expect = Calc.serviceFlags(front, s);
        StringBuilder b = new StringBuilder();
        b.append(f("Q20 Camera Test · camera %s (%d of %d) %s\n", c.id, c.index + 1, c.count, c.facing));
        b.append(f("level %s · SENSOR_ORIENTATION %d\n", Rig.levelName(c.level), s));
        b.append(f("preview %dx%d of [%s]\n", c.pw, c.ph, c.previewSizes));
        b.append(f("JPEG %dx%d, %s of %d sizes\n", c.jw, c.jh, c.small ? "small" : "largest", c.stillSizes));
        b.append(f("display rotation %d · view %dx%d\n", d, view.getWidth(), view.getHeight()));
        b.append(f("sensor->screen %d %s (auto %d)\n", total, how, auto));
        b.append(f("service transform %s, read back %s\n", Calc.flagsName(expect),
                seen < 0 ? "-" : Calc.flagsName(seen) + (seen == expect ? " (same)" : " (DIFFERENT)")));
        b.append(f("app turns view %d · JPEG_ORIENTATION %d\n", applied, auto));
        b.append(f("if upright: SENSOR_ORIENTATION should be %d\n", Calc.sensorFor(front, total, d)));
        b.append(f("frames %d %.1f fps · results %d %.1f/s · failed %d\n", frames, fps, c.results, rps, c.previewFailures));
        b.append("state ").append(st).append('\n');
        b.append("last ").append(c.last);
        info.setText(b);
    }

    // ----- views --------------------------------------------------------------------------------

    private TextView button(String label, String keys, int a) {
        TextView b = new TextView(this);
        b.setText(label + "\n" + keys);
        b.setTextSize(13);
        b.setTextColor(TEXT);
        b.setGravity(Gravity.CENTER);
        b.setMaxLines(2);
        b.setPadding(0, px(3), 0, px(3));
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[] {android.R.attr.state_pressed}, round(0xFF2E7D32, 0));
        s.addState(new int[] {android.R.attr.state_focused}, round(0xFF2C4A31, 0xFFFFC400));
        s.addState(new int[] {}, round(0xFF1F252C, 0));
        b.setBackground(s);
        b.setFocusable(true);
        b.setClickable(true);
        b.setOnClickListener(v -> act(a));
        return b;
    }

    private GradientDrawable round(int fill, int stroke) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(px(6));
        if (stroke != 0) g.setStroke(px(2), stroke);
        return g;
    }

    private LinearLayout.LayoutParams cell() {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        p.setMargins(px(2), px(2), px(2), px(2));
        return p;
    }

    private int px(float dp) {
        return Math.round(dp * getResources().getDisplayMetrics().density);
    }

    private static String f(String fmt, Object... args) {
        return String.format(Locale.ROOT, fmt, args);
    }
}
