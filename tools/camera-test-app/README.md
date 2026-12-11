<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright The bb2droid Authors -->

# camera-test-app: Q20 Camera Test

A small Android app for checking the cameras of the BlackBerry Classic by hand: package
`org.bb2droid.camtest`, label **Q20 Camera Test**. It shows what the camera service reports,
lets you find the true orientation of each camera by eye, switches between the cameras and
takes a JPEG still. Plain framework Java, no libraries, no network use; minSdk 31, targetSdk 32,
an ordinary app (not platform-signed, not privileged, no shared user id). The APK is about 30 KB,
small enough to send over a slow serial line.

The stock camera app does not suit the Classic: its square 720 x 720 screen and keyboard leave
no usable way to its options, and it does not tell you why a preview looks wrong. This app is
one screen, works from the keyboard and puts the numbers on the screen.

## Screen

The preview fills the screen above a row of five buttons. A text panel over the preview shows:

| Line | Meaning |
|---|---|
| `camera 0 (1 of 2) back` | camera id, its place in the list, `LENS_FACING` |
| `level … · SENSOR_ORIENTATION …` | `INFO_SUPPORTED_HARDWARE_LEVEL` and the reported sensor orientation |
| `preview WxH of […]` | the preview size in use and the SurfaceTexture sizes the camera offers |
| `JPEG WxH, largest of n sizes` | the still size in use (`largest` or `small`) |
| `display rotation · view` | `Display.getRotation()` in degrees and the size of the preview view |
| `sensor->screen N auto/OVERRIDE` | the rotation from the sensor image to the screen in use, and the automatic value |
| `service transform …, read back …` | see below |
| `app turns view N · JPEG_ORIENTATION N` | the rotation the app gives the preview view, and the value a still asks for |
| `if upright: SENSOR_ORIENTATION should be N` | the orientation the camera ought to report if the preview looks upright now |
| `frames … fps · results …/s · failed n` | frames drawn by the view, preview capture results, failed results |
| `state` | `streaming`, or the exact failure (`FAIL CameraCaptureSession onConfigureFailed …`, `FAIL device error 4 CAMERA_DEVICE`, …) |
| `last` | the last still: `OK WxH size in time`, decoded size, EXIF orientation, file name; or the exact failure |

## Keys

| Key | Button | Action |
|---|---|---|
| `F` or `1` | Switch | next camera (back, front, …); the override returns to auto |
| `R` or `2` | Rotate | rotation override of the preview: auto, 0, 90, 180, 270, auto |
| `Space`, `Enter` or `3` | Shoot | take a JPEG still |
| `S` or `4` | Size | still size: largest, or the size nearest 1280 x 720 |
| `I` | Info | info panel: full, one line, hidden |
| Back | | leave the app |

Digits are typed with `Alt` held, or with `Alt` tapped first, as on the rest of the phone. The
trackpad moves between the buttons and its press clicks the focused one; `Space` and `Enter`
always shoot, whichever button has the focus.

## Finding the true orientation

On Android the camera service rotates every preview frame by the reported `SENSOR_ORIENTATION`
(and mirrors the front camera) before the view draws it; the app then turns the view by what is
left for the current display rotation. If the reported orientation is wrong, the automatic
preview is turned by the error.

1. Hold the phone upright (keyboard at the bottom) and check that `display rotation` reads 0.
2. Press `R` until the preview looks upright.
3. Read `if upright: SENSOR_ORIENTATION should be N`. At display rotation 0 this is the override
   itself: the value the camera HAL should report for this camera.
4. Press `F` and repeat for the other camera. For the front camera, upright also means mirrored
   like a mirror: move your right hand and it moves on the right of the screen.

`service transform` is the transform the camera service sets for the reported orientation
(as `CameraUtils::getRotationTransform` computes it). `read back` is the transform decoded from
the preview's SurfaceTexture matrix while frames arrive. If it says `DIFFERENT`, frames do not
reach the view the way the app assumes, and the `should be` line is off; note both values.

Stills use `JPEG_ORIENTATION` from the reported orientation, not from the override. The camera
HAL of this project records that value as the EXIF orientation tag and does not turn the pixels,
so `last` shows the tag it wrote, and the still is shown for four seconds as a picture viewer
would show it (tag applied). If that picture is not upright, the reported orientation (or the
HAL's EXIF tag) is off by the angle it is turned.

## Stills

Each still is saved as `cam<id>-<date>-<time>.jpg` in the app's own folder,
`/sdcard/Android/data/org.bb2droid.camtest/files/Pictures/` (no storage permission is needed;
the folder goes away when the app is uninstalled). To copy them to a computer:

    adb pull /sdcard/Android/data/org.bb2droid.camtest/files/Pictures/

A failure at any step (stream configuration, device error, capture failure, no JPEG within
15 seconds, an unreadable JPEG, out of memory) is shown in `state` or `last`; the app does not
stop. If the stream configuration fails with the largest still, press `S` to try the small one.
The camera is opened in `onResume` and closed in `onPause`; `onPause` returns only after the
camera is closed, so another app can open it right away.

## What the app can do

- **Permissions.** `CAMERA` only (a runtime permission, asked for at start; `pm install -g`
  grants it). No `INTERNET`, no storage, no location.
- **Components.** One activity, exported only as the launcher entry. It reads nothing from the
  intent that starts it. No service, provider or receiver.
- **Logs and files.** No `Log` call. The only files written are the stills, in the app's own
  folder. Backup is off (`allowBackup=false`). No root, no shell command, no setting changed.

## Build

    tools/camera-test-app/build.sh

About a minute, with every compiler warning an error. Inputs: Docker, the image
`bb2droid-android-build` and the LineageOS source volume `bb2droid-android-src` that
`android/build` sets up. If your source volume has another name, give it:

    BB2DROID_ANDROID_SRC_VOLUME=<volume> tools/camera-test-app/build.sh

Only the prebuilt tools of the LineageOS tree are used (aapt2, javac 11 with
`-Xlint:all -Werror`, D8, zipalign, apksigner, the API 32 `android.jar`). The volume is mounted
read-only; the script stops if the volume or the image does not exist and never creates,
removes or prunes either. Before packaging, it compiles `Calc.java` with
`hosttest/CalcCheck.java` and runs the check of the rotation arithmetic; a failure stops the build.

Output in `out/` (not committed): `camtest.apk`, its `.sha256`, `install-serial.txt` and
`build.log`. The script prints the APK size and sha256, and warns above 60 KB. The same source
and key give the same APK.

### Signing key

| Variable | Meaning |
|---|---|
| `BB2DROID_CAMTEST_KEYSTORE` | your PKCS#12 key store |
| `BB2DROID_CAMTEST_KEYSTORE_PASS` | file holding its password |
| `BB2DROID_CAMTEST_KEY_ALIAS` | alias of the key (default `camtest`) |

Without `BB2DROID_CAMTEST_KEYSTORE` the first build creates a throw-away debug key in
`out/debug-key/` and later builds reuse it, so `pm install -r` updates an installed copy. Delete
`out/debug-key/` and the next build has a new key; uninstall the old copy first. The AOSP test
key is not used. Never commit a key or its password.

## Install

With adb:

    adb install -r -g tools/camera-test-app/out/camtest.apk

From a root shell on the phone, with the APK copied to `/data/local/tmp`:

    pm install -r -g /data/local/tmp/camtest.apk
    am start -n org.bb2droid.camtest/.MainActivity

Without adb, `out/install-serial.txt` holds the lines to send one at a time to a serial root
shell: they append base64 pieces to a file, decode it, print its md5 for comparison with the
`# expect` line, install and start the app. If long lines are cut on your serial link, rebuild
with `CHUNK=1000`. `pm uninstall org.bb2droid.camtest` removes the app and its stills.

For a new version raise `versionCode` in `AndroidManifest.xml`.

## In the Android build

`Android.bp` defines the module `Q20CamTest` (`vendor: true`, public SDK, no code shrinking,
signed with the build's default key). `android/install-device-tree.sh` copies `Android.bp`,
`AndroidManifest.xml`, `res/` and `src/` to `camera-test-app/` of the device tree, and
`device.mk` adds `Q20CamTest` to `PRODUCT_PACKAGES`, as is done for `tools/hwtest-app`; images
built after that carry it as `/vendor/app/Q20CamTest`.

## Host test

    sh tools/camera-test-app/hosttest/run.sh

Checks the manifest (the camera permission only, one launcher activity, no backup), the module,
the source (no logging, network, process or settings call; one file write, into the app's own
Pictures folder; the camera closed in `onPause`) and `build.sh` (volume read-only, nothing
created or removed, warnings as errors), and runs `CalcCheck.java` when the computer has a JDK.
Needs python3; no container, no phone.

## Files

| File | Purpose |
|---|---|
| `AndroidManifest.xml` | package, the camera permission, one activity; no INTERNET |
| `Android.bp` | the module `Q20CamTest` for an image |
| `res/` | black theme, adaptive icon (vector) |
| `src/…/MainActivity.java` | the screen, keys, preview transform, info panel |
| `src/…/Rig.java` | the camera: open, stream configuration, preview, still, save, close; one background thread |
| `src/…/Calc.java` | rotation, transform and size arithmetic, plain Java |
| `hosttest/CalcCheck.java` | check of `Calc.java`, run by `build.sh` and the host test |
| `hosttest/run.sh`, `test_camtest.py` | host test |
| `build.sh` | stand-alone build: check, build, sign, verify, write the serial install commands |

Not yet tried on a phone.
