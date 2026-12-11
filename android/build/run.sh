#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
#
# Enter the LineageOS 19.1 build container.
#
#   android/build/run.sh                    # interactive shell
#   android/build/run.sh 'repo --version'   # run one command
#
# Volumes (all ext4 inside the Docker VM, case-sensitive):
#   bb2droid-android-src    -> /lineage       source tree and .repo
#   bb2droid-android-out    -> /lineage/out   build output (separate so it can be dropped alone)
#   bb2droid-android-ccache -> /ccache        ccache
#
# Read-only bind mounts from this repository:
#   android/   -> /bb2droid/android    build scripts, manifests, patches, install-device-tree.sh
#   devices/   -> /bb2droid/devices    device tree and graphics pieces
#   tools/hwtest-app/ -> /bb2droid/tools/hwtest-app
#                                 sources of the hardware test app, which install-device-tree.sh
#                                 copies into the device tree (every image carries the app)
#   tools/camera-test-app/ -> /bb2droid/tools/camera-test-app
#                                 sources of the camera test app (Q20CamTest), copied the same way
#   local/     -> /bb2droid/local      user-supplied inputs that are not part of the repository
#                                 (GPU driver bundle, firmware, optional Google apps); only
#                                 mounted when the folder exists
# The repository is the master copy of the device tree. After editing it, copy it into the
# source volume again from inside the container:
#   /bb2droid/android/install-device-tree.sh /lineage --tree-only
# (--check only reports whether the volume and the repository agree).
#
# Environment:
#   BB2DROID_ANDROID_IMAGE          image name (default bb2droid-android-build)
#   BB2DROID_ANDROID_SRC_VOLUME     source volume (default bb2droid-android-src)
#   BB2DROID_ANDROID_OUT_VOLUME     output volume (default bb2droid-android-out)
#   BB2DROID_ANDROID_CCACHE_VOLUME  ccache volume (default bb2droid-android-ccache)
#   BB2DROID_ANDROID_NAME    container name (default bb2droid-android-build)
#   BB2DROID_ANDROID_MEMORY  memory limit for the container (e.g. 22g). Empty: the whole Docker VM.
#   BB2DROID_ANDROID_EXTRA   extra arguments for docker run
#   BB2DROID_ANDROID_DETACH  1: start the command in a background container and return at once
#                       (for a sync or a build that takes hours). Follow it with
#                       `docker logs -f bb2droid-android-build`; `docker ps -f name=bb2droid-android-build`
#                       shows whether it is still running. When it ends the container is
#                       removed (--rm) and the results stay in the volumes.
#                       A command that is one call of build.sh or sync.sh (optionally after
#                       VAR=value words) first has its checks run in the foreground (free
#                       space, confirmation variable; BB2DROID_PREFLIGHT=1, nothing is fetched
#                       or built): a refusal is printed here and run.sh exits with its status
#                       instead of starting a container that would vanish with the message.
#   TZ                  time zone inside the container (default UTC)
#   BB2DROID_SIGNING_KEYS   a folder of this computer holding your signing keys (releasekey,
#                       platform, shared, media, networkstack, testkey; .x509.pem and .pk8 each).
#                       It is mounted read-only at /lineage/vendor/bb2droid-keys and the container
#                       gets BB2DROID_SIGNING_KEYS=vendor/bb2droid-keys, which build.sh checks and
#                       passes to the build (the build system only takes a key folder inside the
#                       source tree). The mount point stays behind in the source volume as an empty
#                       folder. On macOS the folder must be in a place Docker Desktop shares
#                       (/Users, /Volumes, /private, /tmp by default). The word aosp-test is passed
#                       on unchanged (dev builds only; see build.sh). Nothing of the folder is read
#                       or copied on this side.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
IMAGE="${BB2DROID_ANDROID_IMAGE:-bb2droid-android-build}"
NAME="${BB2DROID_ANDROID_NAME:-bb2droid-android-build}"
SRC_VOLUME="${BB2DROID_ANDROID_SRC_VOLUME:-bb2droid-android-src}"
OUT_VOLUME="${BB2DROID_ANDROID_OUT_VOLUME:-bb2droid-android-out}"
CCACHE_VOLUME="${BB2DROID_ANDROID_CCACHE_VOLUME:-bb2droid-android-ccache}"
KEYS_HOST="${BB2DROID_SIGNING_KEYS:-}"
# signing.folder_in_source_tree of devices/classic/android/flavours.json (android/hosttest checks
# that the two agree).
KEYS_IN_TREE=vendor/bb2droid-keys
case $KEYS_HOST in
  "" | aosp-test) ;;
  /*) [ -d "$KEYS_HOST" ] || { echo "BB2DROID_SIGNING_KEYS: $KEYS_HOST is not a folder." >&2; exit 1; } ;;
  *) echo "BB2DROID_SIGNING_KEYS must be the absolute path of a folder on this computer, or aosp-test." >&2; exit 1 ;;
esac

# Docker Desktop on macOS does not always put its command-line tools on PATH.
command -v docker >/dev/null 2>&1 || export PATH="$PATH:/Applications/Docker.app/Contents/Resources/bin"
command -v docker >/dev/null 2>&1 || { echo "docker not found on PATH. Install Docker, or add the folder that holds the docker program to PATH." >&2; exit 1; }
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
  echo "Image $IMAGE does not exist. Build it first:" >&2
  echo "  docker build --platform linux/amd64 -t $IMAGE $HERE" >&2
  exit 1
fi

for v in "$SRC_VOLUME" "$OUT_VOLUME" "$CCACHE_VOLUME"; do
  docker volume inspect "$v" >/dev/null 2>&1 || docker volume create "$v" >/dev/null
done

# If the container is already running, attach to it (a second shell during a build).
if [ -n "$(docker ps -q -f "name=^${NAME}$")" ]; then
  if [ -n "$KEYS_HOST" ]; then
    echo "$NAME is already running; a key folder cannot be added to it. Wait for it to end." >&2
    exit 1
  fi
  if [ $# -gt 0 ]; then
    exec docker exec -i "$NAME" /bin/bash -lc "$*"
  fi
  exec docker exec -it "$NAME" /bin/bash -l
fi
# nsjail (the soong sandbox) fails at once with default container privileges and soong
# continues without a sandbox. To enable it, run with BB2DROID_ANDROID_EXTRA=--privileged; that
# widens the container's privileges, so it is off by default.

# The Docker virtual disk (Docker.raw) can only grow as far as the Mac host disk has free
# space. Pass that figure into the container so the scripts can check it.
RAW_DIR="$HOME/Library/Containers/com.docker.docker/Data/vms/0/data"
[ -d "$RAW_DIR" ] || RAW_DIR=/
HOST_FREE_GIB="$(df -g "$RAW_DIR" 2>/dev/null | awk 'NR==2{print $4}')"

args=(
  --rm
  --platform linux/amd64
  --hostname bb2droid-android
  --init
  --ulimit nofile=1048576:1048576
  -v "$SRC_VOLUME":/lineage
  -v "$OUT_VOLUME":/lineage/out
  -v "$CCACHE_VOLUME":/ccache
  -v "$REPO/android":/bb2droid/android:ro
  -v "$REPO/devices":/bb2droid/devices:ro
  -v "$REPO/tools/hwtest-app":/bb2droid/tools/hwtest-app:ro
  -v "$REPO/tools/camera-test-app":/bb2droid/tools/camera-test-app:ro
  -e USE_CCACHE=1
  -e CCACHE_EXEC=/usr/bin/ccache
  -e CCACHE_DIR=/ccache
  -e TZ="${TZ:-UTC}"
  -e BB2DROID_HOST_FREE_GIB="${HOST_FREE_GIB:-}"
  -w /lineage
)
# User-supplied inputs. Nothing under local/ is repository content.
[ -d "$REPO/local" ] && args+=(-v "$REPO/local":/bb2droid/local:ro)
# Signing keys: read-only, inside the source tree, for this container only.
case $KEYS_HOST in
  "") ;;
  aosp-test) args+=(-e BB2DROID_SIGNING_KEYS=aosp-test) ;;
  *) args+=(-v "$KEYS_HOST":/lineage/$KEYS_IN_TREE:ro -e BB2DROID_SIGNING_KEYS=$KEYS_IN_TREE) ;;
esac
[ -n "${BB2DROID_ANDROID_MEMORY:-}" ] && args+=(--memory "$BB2DROID_ANDROID_MEMORY" --memory-swap -1)
# shellcheck disable=SC2206
[ -n "${BB2DROID_ANDROID_EXTRA:-}" ] && args+=(${BB2DROID_ANDROID_EXTRA})

# True when the command is exactly one call of build.sh or sync.sh, optionally after VAR=value
# words: the two scripts that can refuse to start and that know BB2DROID_PREFLIGHT. Anything
# else (several commands, quoting, substitutions, other programs) is left alone, because
# running it a second time could do its work twice.
has_preflight() {
  local cmd word
  cmd=${1//\\$'\n'/ }
  case $cmd in *[!A-Za-z0-9_=./:,+@%\ $'\t'-]*) return 1 ;; esac
  for word in $cmd; do
    case $word in
      [A-Za-z_]*=*) ;;
      /bb2droid/android/build/build.sh | /bb2droid/android/build/sync.sh) return 0 ;;
      *) return 1 ;;
    esac
  done
  return 1
}

if [ $# -gt 0 ]; then
  if [ "${BB2DROID_ANDROID_DETACH:-0}" = 1 ]; then
    if has_preflight "$*"; then
      docker run --name "$NAME-preflight" "${args[@]}" -e BB2DROID_PREFLIGHT=1 "$IMAGE" /bin/bash -lc "$*" || {
        rc=$?
        echo "Not started in the background: the command refused (exit status $rc, see above)." >&2
        exit "$rc"
      }
    fi
    docker run -d --name "$NAME" "${args[@]}" "$IMAGE" /bin/bash -lc "$*" >/dev/null
    echo "Started in the background: $NAME  (follow with: docker logs -f $NAME)"
    exit 0
  fi
  tty_flag=-i; [ -t 0 ] && tty_flag=-it
  exec docker run "$tty_flag" --name "$NAME" "${args[@]}" "$IMAGE" /bin/bash -lc "$*"
fi
exec docker run -it --name "$NAME" "${args[@]}" "$IMAGE" /bin/bash -l
