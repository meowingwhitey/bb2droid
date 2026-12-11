#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Builds the Q20 Camera Test APK (org.bb2droid.camtest) outside the Android build, with every compiler
# warning an error. Android.bp describes the same app as a module (Q20CamTest) for an image that wants
# it; no image carries it yet.
#
# Run from anywhere:
#   tools/camera-test-app/build.sh
#   BB2DROID_ANDROID_SRC_VOLUME=<volume> tools/camera-test-app/build.sh   (source volume of another name)
#
# Tools: the LineageOS build image (bb2droid-android-build) and the prebuilts of the LineageOS source
# volume (bb2droid-android-src, mounted read-only), both set up by android/build:
#   aapt2, zipalign   prebuilts/sdk/tools/linux/bin
#   apksigner         prebuilts/sdk/tools/linux/lib/apksigner.jar
#   d8                prebuilts/r8/r8.jar
#   javac 11          prebuilts/jdk/jdk11/linux-x86
#   android.jar       prebuilts/sdk/32/public (API 32 = 12L), core-lambda-stubs.jar prebuilts/sdk/tools
#   Nothing is written to the volume, and no volume or image is created: the script stops when the
#   volume does not exist (docker would otherwise create an empty one). It takes under a minute.
#
# Before packaging it compiles src/.../Calc.java with hosttest/CalcCheck.java on the JDK and runs the
# check (rotation, transform read-back, fit, size choice); a failure stops the build.
#
# Signing key, from the environment:
#   BB2DROID_CAMTEST_KEYSTORE        PKCS#12 key store of your own
#   BB2DROID_CAMTEST_KEYSTORE_PASS   file holding its password (one line)
#   BB2DROID_CAMTEST_KEY_ALIAS       key alias in it (default camtest)
#   Without BB2DROID_CAMTEST_KEYSTORE the first build creates a throw-away debug key in out/debug-key/
#   (RSA 3072, random password beside it) and later builds reuse it. out/ is not committed, so every
#   checkout gets its own key. A newer build installs over an older one ("pm install -r") only when
#   both carry the same key. The AOSP test key is deliberately not used: it is public, and an app
#   signed with it outside the Android build shares a signature with every test-key-signed app of a
#   dev image.
#
# Output (out/, not committed):
#   camtest.apk          signed APK (the build warns above 60 KB: it may go over a slow serial line)
#   camtest.apk.sha256   sha256
#   install-serial.txt   install commands to send line by line to a serial root shell
#                        (base64 pieces + check + pm install), for when adb is not available
#   build.log            aapt2, javac, check, d8 and apksigner output
#
# Other environment: CHUNK (base64 characters per serial line, default 2000),
#   BB2DROID_ANDROID_IMAGE (default bb2droid-android-build),
#   BB2DROID_ANDROID_SRC_VOLUME (default bb2droid-android-src)
set -euo pipefail

# ---------------------------------------------------------------------------------------------------
# Inside the container: /src (this folder, read-only), /out, /key (key store folder), /lineage (read-only)
if [ "${1:-}" = "--inside" ]; then
  SDK=/lineage/prebuilts/sdk
  BIN=$SDK/tools/linux/bin
  LIB=$SDK/tools/linux/lib
  AJAR=$SDK/32/public/android.jar
  LAMBDA=$SDK/tools/core-lambda-stubs.jar   # LambdaMetafactory stubs for javac (d8 desugars lambdas)
  export PATH=/lineage/prebuilts/jdk/jdk11/linux-x86/bin:$PATH
  W=$(mktemp -d)
  trap 'rm -rf "$W"' EXIT

  echo "== tools"
  "$BIN/aapt2" version
  java -cp /lineage/prebuilts/r8/r8.jar com.android.tools.r8.D8 --version | head -1
  echo "apksigner $(java -jar "$LIB/apksigner.jar" version)"
  javac -version 2>&1

  echo "== Calc check (JDK, no Android classes)"
  mkdir "$W/check"
  javac -encoding UTF-8 --release 8 -Xlint:all -Werror -d "$W/check" \
        /src/src/org/bb2droid/camtest/Calc.java /src/hosttest/CalcCheck.java
  java -ea -cp "$W/check" org.bb2droid.camtest.CalcCheck

  echo "== aapt2 compile + link"
  "$BIN/aapt2" compile --dir /src/res -o "$W/res.zip"
  "$BIN/aapt2" link -I "$AJAR" --manifest /src/AndroidManifest.xml -o "$W/base.apk" "$W/res.zip"

  echo "== javac (-Xlint:all -Werror)"
  find /src/src -name '*.java' | sort > "$W/sources.txt"
  mkdir "$W/classes"
  javac -encoding UTF-8 -source 1.8 -target 1.8 -bootclasspath "$AJAR:$LAMBDA" -Xlint:all -Werror \
        -d "$W/classes" @"$W/sources.txt"
  echo "$(wc -l < "$W/sources.txt") sources, $(find "$W/classes" -name '*.class' | wc -l) classes"

  echo "== d8"
  mkdir "$W/dex"
  find "$W/classes" -name '*.class' | sort > "$W/classes.txt"
  mapfile -t CLASSES < "$W/classes.txt"
  java -cp /lineage/prebuilts/r8/r8.jar com.android.tools.r8.D8 --release --min-api 31 --lib "$AJAR" \
       --output "$W/dex" "${CLASSES[@]}"
  ls -l "$W/dex/classes.dex"

  echo "== package + zipalign"
  cp "$W/base.apk" "$W/unsigned.apk"
  # Fixed time stamp: the same source and key give the same APK.
  TZ=UTC touch -t 200801010000 "$W/dex/classes.dex"
  (cd "$W/dex" && TZ=UTC zip -X -9 -q "$W/unsigned.apk" classes.dex)
  "$BIN/zipalign" -f -p 4 "$W/unsigned.apk" "$W/aligned.apk"

  echo "== sign"
  # KS_NAME, PASS_NAME, KS_ALIAS and KS_DEBUG come from the host part below.
  KS=/key/$KS_NAME
  PASS=/pass/$PASS_NAME
  if [ "$KS_DEBUG" = 1 ] && [ ! -s "$KS" ]; then
    echo "no key yet: creating a throw-away debug key (RSA 3072, 30 years)"
    head -c 24 /dev/urandom | base64 | tr -d '/+=\n' > "$PASS"
    chmod 600 "$PASS"
    keytool -genkeypair -keystore "$KS" -storetype PKCS12 -storepass:file "$PASS" \
            -alias "$KS_ALIAS" -keyalg RSA -keysize 3072 -validity 10950 \
            -dname "CN=Q20 Camera Test debug key" 2>&1
    chmod 600 "$KS"
  fi
  [ -s "$KS" ] && [ -s "$PASS" ] || { echo "key store or password file missing" >&2; exit 1; }
  java -jar "$LIB/apksigner.jar" sign --ks "$KS" --ks-pass "file:$PASS" --ks-key-alias "$KS_ALIAS" \
       --v4-signing-enabled false --out /out/camtest.apk "$W/aligned.apk"

  echo "== verify"
  java -jar "$LIB/apksigner.jar" verify --verbose --print-certs /out/camtest.apk
  "$BIN/zipalign" -c -p 4 /out/camtest.apk && echo "zipalign -c: OK"
  echo "== aapt2 dump badging"
  "$BIN/aapt2" dump badging /out/camtest.apk
  echo "== contents"
  unzip -lv /out/camtest.apk
  exit 0
fi

# ---------------------------------------------------------------------------------------------------
# Host part
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$HERE/out"
ALIAS="${BB2DROID_CAMTEST_KEY_ALIAS:-camtest}"
if [ -n "${BB2DROID_CAMTEST_KEYSTORE:-}" ]; then
  KS_FILE=$BB2DROID_CAMTEST_KEYSTORE
  PASS_FILE=${BB2DROID_CAMTEST_KEYSTORE_PASS:?set BB2DROID_CAMTEST_KEYSTORE_PASS to the file holding the key store password}
  [ -s "$KS_FILE" ] || { echo "BB2DROID_CAMTEST_KEYSTORE=$KS_FILE does not exist" >&2; exit 1; }
  [ -s "$PASS_FILE" ] || { echo "BB2DROID_CAMTEST_KEYSTORE_PASS=$PASS_FILE does not exist" >&2; exit 1; }
  KEYDIR="$(cd "$(dirname "$KS_FILE")" && pwd)"; PASSDIR="$(cd "$(dirname "$PASS_FILE")" && pwd)"
  KS_DEBUG=0; KEYMODE=ro
else
  KEYDIR="$OUT/debug-key"; PASSDIR=$KEYDIR
  KS_FILE="$KEYDIR/debug.p12"; PASS_FILE="$KEYDIR/debug.pass"
  KS_DEBUG=1; KEYMODE=rw
  echo "BB2DROID_CAMTEST_KEYSTORE is not set: signing with the throw-away debug key in $KEYDIR"
fi
IMAGE="${BB2DROID_ANDROID_IMAGE:-bb2droid-android-build}"
VOLUME="${BB2DROID_ANDROID_SRC_VOLUME:-bb2droid-android-src}"
CHUNK="${CHUNK:-2000}"
LIMIT=61440
export PATH="$PATH:/Applications/Docker.app/Contents/Resources/bin"

# A missing named volume would be created empty by "docker run -v"; stop instead.
docker volume inspect "$VOLUME" > /dev/null 2>&1 || {
  echo "no Docker volume $VOLUME: set BB2DROID_ANDROID_SRC_VOLUME to the LineageOS source volume" >&2; exit 1; }
docker image inspect "$IMAGE" > /dev/null 2>&1 || {
  echo "no Docker image $IMAGE: set BB2DROID_ANDROID_IMAGE, or set it up with android/build" >&2; exit 1; }

mkdir -p "$OUT"
[ "$KS_DEBUG" = 1 ] && { mkdir -p "$KEYDIR"; chmod 700 "$KEYDIR"; }
rm -f "$OUT/camtest.apk" "$OUT/camtest.apk.idsig" "$OUT/camtest.apk.sha256" "$OUT/install-serial.txt"

docker run --rm --platform linux/amd64 \
  -v "$VOLUME":/lineage:ro \
  -v "$HERE":/src:ro \
  -v "$OUT":/out \
  -v "$KEYDIR":/key:$KEYMODE \
  -v "$PASSDIR":/pass:$KEYMODE \
  -e KS_NAME="$(basename "$KS_FILE")" -e PASS_NAME="$(basename "$PASS_FILE")" \
  -e KS_ALIAS="$ALIAS" -e KS_DEBUG="$KS_DEBUG" \
  "$IMAGE" bash /src/build.sh --inside 2>&1 | tee "$OUT/build.log"
[ "${PIPESTATUS[0]}" -eq 0 ] || { echo "build failed (see $OUT/build.log)" >&2; exit 1; }

APK="$OUT/camtest.apk"
SHA=$(shasum -a 256 "$APK" | cut -d' ' -f1)
MD5=$(md5 -q "$APK")
SIZE=$(stat -f %z "$APK")
echo "$SHA  camtest.apk" > "$APK.sha256"

# Install commands for a serial root shell: CHUNK base64 characters a line. echo -n is a
# built-in of the phone's shell, so it works whatever PATH is.
T=/data/local/tmp
{
  echo "rm -f $T/camtest.b64 $T/camtest.apk"
  { base64 -i "$APK" | tr -d '\n' | fold -w "$CHUNK"; echo; } | sed -e '/^$/d' -e "s|.*|echo -n '&' >> $T/camtest.b64|"
  echo "/system/bin/base64 -d $T/camtest.b64 > $T/camtest.apk && /system/bin/md5sum $T/camtest.apk"
  echo "# expect md5 $MD5, $SIZE bytes"
  echo "/system/bin/pm install -r -g $T/camtest.apk"
  echo "/system/bin/am start -n org.bb2droid.camtest/.MainActivity"
  echo "rm -f $T/camtest.b64 $T/camtest.apk"
} > "$OUT/install-serial.txt"

echo
echo "APK      $APK"
echo "size     $SIZE bytes"
echo "sha256   $SHA"
echo "md5      $MD5"
echo "install  $OUT/install-serial.txt ($(wc -l < "$OUT/install-serial.txt" | tr -d ' ') lines, ${CHUNK} base64 chars per chunk)"
[ "$SIZE" -le "$LIMIT" ] || echo "WARNING  the APK is over $LIMIT bytes, the budget for the serial line"
