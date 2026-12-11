#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Static host test of the camera HAL camera.q20 (Q20_CAMERA_HAL=camera). Run by run.sh.

  camera.c          module API 2.4, device API 3.3 (3.2 crashes the wrapper without CONTROL_AVAILABLE_SCENE_MODES);
                    set_torch_mode() returns 0, -EINVAL, -EBUSY or -EUSERS only (anything else becomes an
                    IllegalArgumentException that SystemUI does not catch); the torch-only camera's open switches the
                    torch off and fails with -ENODEV; a failed open of a capture camera answers -ENODEV, -EUSERS or
                    -EINVAL; the rear camera holds the torch while open; no vendor tags, no open_legacy; the capture
                    nodes are found by their card names.
  orientation       the sensor orientation measured on the phone (hal3.h: 0 for both cameras) is what camera.c gives
                    the rear, front and torch-only cameras and what metadata.c reports for them.
  metadata.c        the static characteristics hold every key the claimed level (LEGACY, BACKWARD_COMPATIBLE alone)
                    and the clients (the old camera API, the Camera2 app, CameraX, Open Camera) need; the key list is
                    made from the keys themselves; default requests use request keys only; results carry the sensor
                    timestamp and the 3A, flash and lens states; the torch-only camera has no capability.
  hal3.c            IMPLEMENTATION_DEFINED becomes RGBA_8888 (what gralloc.q20ion gives the GPU), max_buffers set,
                    the JPEG blob trailer, acquire fences waited and closed, unwaited fences handed back, the error
                    notifications.
  sources           the only paths opened are the torch node and /dev/videoN; the torch node is never created or
                    truncated and only 0 or 1 is written; q20_torch_set() fails with -EUSERS only.
  init.q20.camera.rc, ueventd, sepolicy/, manifest_camera.xml, q20-camera.xml, media_profiles_V1_0.xml, camera.prop,
  Android.bp        the torch node's owner; the capture nodes system:camera 0660; types of their own that only the
                    camera HAL may use; ICameraProvider 2.4 legacy/0; the five camera features; camcorder profiles for
                    both cameras at sizes the HAL offers; hw_get_module finds camera.q20; every source is built.
  device.mk, BoardConfig.mk, flavours.json, the boot configurations
                    dev builds it by default, standard fixes none; product and board configuration agree; the dev boot
                    configuration switches the kernel's torch and camera on and the default one does not.

Every check is also run against altered copies, which it must refuse. No phone, no Android source tree, no network.
"""
import json
import os
import re
import sys
import unittest
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
CAMERA = os.path.dirname(HERE)
DEVICE = os.path.dirname(CAMERA)
ROOT = os.path.abspath(os.path.join(DEVICE, '..', '..', '..', '..'))
NODE = '/sys/class/leds/torch/brightness'
REAL_NODE = '/sys/devices/platform/q20-torch/leds/torch/brightness'
VIDEO = '/dev/video%d'
FEATURES = ['android.hardware.camera', 'android.hardware.camera.any', 'android.hardware.camera.autofocus',
            'android.hardware.camera.flash', 'android.hardware.camera.front']

# Static keys: BACKWARD_COMPATIBLE at LEGACY level, and what the clients read without a check (research notes of
# the camera HAL): the old camera API (Parameters.cpp), the Camera2 app (OneCameraCharacteristicsImpl), CameraX
# (Camera2CameraInfoImpl), Open Camera (CameraController2), the camera service (ZoomRatioMapper: a 4-int array).
REQUIRED = '''
ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES
ANDROID_CONTROL_AE_AVAILABLE_MODES ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES ANDROID_CONTROL_AE_COMPENSATION_RANGE
ANDROID_CONTROL_AE_COMPENSATION_STEP ANDROID_CONTROL_AE_LOCK_AVAILABLE ANDROID_CONTROL_AF_AVAILABLE_MODES
ANDROID_CONTROL_AVAILABLE_EFFECTS ANDROID_CONTROL_AVAILABLE_MODES ANDROID_CONTROL_AVAILABLE_SCENE_MODES
ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES ANDROID_CONTROL_AWB_AVAILABLE_MODES ANDROID_CONTROL_AWB_LOCK_AVAILABLE
ANDROID_CONTROL_MAX_REGIONS ANDROID_EDGE_AVAILABLE_EDGE_MODES ANDROID_FLASH_INFO_AVAILABLE
ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES ANDROID_JPEG_MAX_SIZE ANDROID_LENS_FACING
ANDROID_LENS_INFO_AVAILABLE_APERTURES ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS
ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION
ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES
ANDROID_REQUEST_AVAILABLE_CAPABILITIES ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS ANDROID_REQUEST_AVAILABLE_RESULT_KEYS
ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS ANDROID_REQUEST_PARTIAL_RESULT_COUNT ANDROID_REQUEST_PIPELINE_MAX_DEPTH
ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS
ANDROID_SCALER_AVAILABLE_STALL_DURATIONS ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS ANDROID_SCALER_CROPPING_TYPE
ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE ANDROID_SENSOR_INFO_PHYSICAL_SIZE
ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE ANDROID_SENSOR_INFO_WHITE_LEVEL
ANDROID_SENSOR_ORIENTATION ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES
ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES ANDROID_STATISTICS_INFO_MAX_FACE_COUNT ANDROID_SYNC_MAX_LATENCY
'''.split()
# Keys a result must carry (the clients wait on them, the camera service checks the timestamp).
RESULT_SET = ['ANDROID_SENSOR_TIMESTAMP', 'ANDROID_SENSOR_EXPOSURE_TIME', 'ANDROID_SENSOR_SENSITIVITY',
              'ANDROID_CONTROL_AE_STATE', 'ANDROID_CONTROL_AF_STATE', 'ANDROID_CONTROL_AWB_STATE', 'ANDROID_FLASH_STATE',
              'ANDROID_LENS_STATE', 'ANDROID_SCALER_CROP_REGION', 'ANDROID_REQUEST_PIPELINE_DEPTH']
# Capabilities that must not be claimed: BURST_CAPTURE hides slow sizes, SYSTEM_CAMERA hides the torch, the
# manual ones are not implemented.
FORBIDDEN_CAPS = ('BURST_CAPTURE', 'SYSTEM_CAMERA', 'MANUAL_SENSOR', 'MANUAL_POST_PROCESSING', 'RAW', 'DEPTH_OUTPUT',
                  'LOGICAL_MULTI_CAMERA', 'PRIVATE_REPROCESSING', 'YUV_REPROCESSING')
SOURCES = ('aaa.c', 'camera.c', 'engine.c', 'hal3.c', 'isp.c', 'jpeg.c', 'metadata.c', 'streams.c', 'torch.c',
           'torch_node.c', 'v4l2.c')


class Refused(Exception):
    pass


def text(*path):
    with open(os.path.join(*path), encoding='utf-8') as source:
        return source.read()


def strip_c_comments(source):
    return re.sub(r'//[^\n]*', '', re.sub(r'/\*.*?\*/', ' ', source, flags=re.S))


def function(source, name):
    """The body of a C function defined in source."""
    found = re.search(r'\b%s\([^)]*\)\s*\{' % re.escape(name), source)
    if not found:
        raise Refused('no function %s' % name)
    depth, i = 1, found.end()
    while depth:
        if i >= len(source):
            raise Refused('unbalanced function %s' % name)
        depth += {'{': 1, '}': -1}.get(source[i], 0)
        i += 1
    return source[found.end():i - 1]


def array(code, name):
    found = re.search(r'static const \w+ %s\[\] = \{(.*?)\};' % re.escape(name), code, re.S)
    if not found:
        raise Refused('no array %s' % name)
    return [word.strip() for word in found.group(1).replace('\n', ' ').split(',') if word.strip()]


# ---------------------------------------------------------------- camera.c

def check_module(camera_c, hal3_c):
    code = strip_c_comments(camera_c)
    if not re.search(r'\.module_api_version = CAMERA_MODULE_API_VERSION_2_4,', code):
        raise Refused('module API must be 2.4 (set_torch_mode)')
    for source in (code, strip_c_comments(hal3_c)):
        version = re.findall(r'(?:device_version|common\.version) = CAMERA_DEVICE_API_VERSION_(\d_\d);', source)
        if len(version) != 1 or version[0] != '3_3':
            raise Refused('device API %s: 3.3 (3.2 crashes the wrapper, 3.6 needs module API 2.5)' % version)
    for field in ('get_number_of_cameras', 'get_camera_info', 'set_callbacks', 'set_torch_mode'):
        if not re.search(r'\.%s = q20_\w+,' % field, code):
            raise Refused('%s must be set (the wrapper calls it without a check)' % field)
    for field in ('get_vendor_tag_ops', 'open_legacy'):
        if not re.search(r'\.%s = NULL,' % field, code):
            raise Refused('%s must be NULL' % field)
    returns = re.findall(r'return ([^;]*);', function(code, 'q20_set_torch_mode'))
    if returns != ['-EINVAL', '-EBUSY', 'q20_torch_set(g_torch, enabled) == 0 ? 0 : -EUSERS']:
        raise Refused('set_torch_mode returns %s: only 0, -EINVAL, -EBUSY and -EUSERS' % returns)
    body = function(code, 'q20_open')
    returns = re.findall(r'return ([^;]*);', body)
    if sorted(set(returns)) != ['-EINVAL', '-ENODEV', '-EUSERS', '0']:
        raise Refused('open returns %s: 0, -EINVAL, -ENODEV, -EUSERS only' % returns)
    torch_only = body[body.index('if (!cam->capture)'):body.index('pthread_mutex_lock(&g_open_lock)')]
    if 'q20_torch_set(g_torch, 0)' not in torch_only or 'return -ENODEV;' not in torch_only:
        raise Refused('the torch-only camera must switch the torch off and fail with -ENODEV')
    if 'q20_torch_hold(g_torch, 1)' not in body or 'q20_torch_hold(g_torch, 0)' not in function(code, 'q20_module_closed'):
        raise Refused('the camera with the flash unit must hold the torch while open and let go at the close')
    if not re.search(r'q20_torch_open\(&g_torch, Q20_TORCH_NODE,', code):
        raise Refused('the torch must be opened at Q20_TORCH_NODE')
    if 'Q20_CARD_REAR' not in code or 'Q20_CARD_FRONT' not in code:
        raise Refused('the capture nodes are found by their card names')
    if not re.search(r'conflicting_devices_length = cam->n_conflicting;', code):
        raise Refused('capture cameras must name each other as conflicting (one powered sensor at a time)')


# ---------------------------------------------------------------- orientation

# android.sensor.orientation as measured on the phone (natural orientation, keyboard below the screen, display
# rotation 0): both cameras' pictures are upright with no rotation.
ORIENTATION = {'Q20_REAR_ORIENTATION': '0', 'Q20_FRONT_ORIENTATION': '0'}


def check_orientation(camera_c, hal3_h, metadata_c):
    defined = dict(re.findall(r'^#define (Q20_\w+_ORIENTATION) (\S+)$', strip_c_comments(hal3_h), re.M))
    if defined != ORIENTATION:
        raise Refused('sensor orientation %s: the measured values are %s' % (defined, ORIENTATION))
    code = strip_c_comments(camera_c)
    for name, card, facing in (('k_rear', 'Q20_CARD_REAR', 'CAMERA_FACING_BACK'),
                               ('k_front', 'Q20_CARD_FRONT', 'CAMERA_FACING_FRONT')):
        found = re.search(r'static const struct sensor_facts %s = \{\s*(\w+), (\w+), (\w+),' % name, code)
        expected = (card, facing, 'Q20_%s_ORIENTATION' % ('REAR' if name == 'k_rear' else 'FRONT'))
        if not found or found.groups() != expected:
            raise Refused('%s must be %s' % (name, ', '.join(expected)))
    if re.findall(r'cam->orientation = ([^;]*);', code) != ['f->orientation', 'Q20_REAR_ORIENTATION']:
        raise Refused('the capture cameras take the table value, the torch-only camera the rear one')
    meta = strip_c_comments(metadata_c)
    if 'put_i32(&b, ANDROID_SENSOR_ORIENTATION, cam->orientation);' not in function(meta, 'q20_meta_characteristics'):
        raise Refused('the characteristics report the camera\'s orientation')
    if 'put_i32(&b, ANDROID_SENSOR_ORIENTATION, Q20_REAR_ORIENTATION);' not in function(meta, 'q20_meta_torch_only'):
        raise Refused('the torch-only camera reports the rear orientation')


# ---------------------------------------------------------------- metadata.c

def static_keys(metadata_c):
    body = function(strip_c_comments(metadata_c), 'q20_meta_characteristics')
    return body, re.findall(r'\bput(?:_u8|_i32|_f|_i64)?\(&b, (ANDROID_\w+),', body)


def check_metadata(metadata_c):
    code = strip_c_comments(metadata_c)
    body, keys = static_keys(metadata_c)
    missing = [key for key in REQUIRED if key not in keys]
    if missing:
        raise Refused('static keys missing: %s' % missing)
    if len(keys) != len(set(keys)) + keys.count('ANDROID_CONTROL_AE_AVAILABLE_MODES') - 1 + \
            keys.count('ANDROID_CONTROL_AF_AVAILABLE_MODES') - 1 + keys.count('ANDROID_CONTROL_MAX_REGIONS') - 1:
        raise Refused('a static key is given twice')
    if array(code, 'k_level') != ['ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY']:
        raise Refused('hardware level must be LEGACY (no per-frame control, stills switch the sensor mode)')
    if array(code, 'k_capabilities') != ['ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE']:
        raise Refused('capabilities: BACKWARD_COMPATIBLE alone')
    for cap in FORBIDDEN_CAPS:
        if 'ANDROID_REQUEST_AVAILABLE_CAPABILITIES_%s' % cap in code:
            raise Refused('capability %s claimed' % cap)
    if keys[-1] != 'ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS' or 'memcpy(keys, b.tags' not in body:
        raise Refused('the characteristics key list must be made from the keys given, last')
    if len(array(code, 'k_max_regions_lens')) != 3 or len(array(code, 'k_max_regions_fixed')) != 3:
        raise Refused('max regions: exactly 3 values (the old camera API)')
    if len(array(code, 'k_thumbnail_sizes')) < 4 or array(code, 'k_thumbnail_sizes')[:2] != ['0', '0']:
        raise Refused('thumbnail sizes: 0x0 and at least one more (the old camera API wants 4 values)')
    for name in ('k_request_keys', 'k_result_keys'):
        if len(set(array(code, name))) != len(array(code, name)):
            raise Refused('%s lists a key twice' % name)
    request = set(array(code, 'k_request_keys'))
    template = re.findall(r'\bput(?:_u8|_i32|_f|_i64)?\(&b, (ANDROID_\w+),', function(code, 'q20_meta_template'))
    if not set(template) <= request:
        raise Refused('default request keys that are not request keys: %s' % sorted(set(template) - request))
    results = set(array(code, 'k_result_keys'))
    result_body = function(code, 'q20_meta_result')
    for key in RESULT_SET:
        if key not in results or not re.search(r'set(?:_u8)?\(m, %s,' % key, result_body):
            raise Refused('the result must carry %s' % key)
    if 'append_camera_metadata(m, settings)' not in result_body:
        raise Refused('the result must echo the request (CameraX waits for aeMode, awbMode, afMode, the compensation)')
    torch = function(code, 'q20_meta_torch_only')
    if 'put(&b, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, NULL, 0);' not in torch:
        raise Refused('the torch-only camera declares no capability (as before)')
    # Every processed size has a 1/30 s entry (one <= 33.37 ms is what the old camera API needs).
    if 'mins[4 * n + 3] = 33333333;' not in body:
        raise Refused('processed outputs must have a 1/30 s min frame duration')


# ---------------------------------------------------------------- hal3.c

def check_hal3(hal3_c):
    code = strip_c_comments(hal3_c)
    configure = function(code, 'op_configure_streams')
    if 'if (s->format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED)\n                s->format = HAL_PIXEL_FORMAT_RGBA_8888;' \
            not in configure:
        raise Refused('IMPLEMENTATION_DEFINED outputs must become RGBA_8888')
    if not re.search(r'max_buffers = \d', configure) or not re.search(r'max_buffers = Q20_PIPELINE_DEPTH \+ 1;', configure):
        raise Refused('max_buffers must be set (0 fails the configuration)')
    if 'CAMERA3_JPEG_BLOB_ID' not in function(code, 'g_unlock'):
        raise Refused('the JPEG trailer')
    lock = function(code, 'g_lock')
    if 'close(b->acquire_fence);' not in lock:
        raise Refused('a waited acquire fence must be closed')
    done = function(code, 'g_done')
    if 'b->release_fence = q->waited[i] ? -1 : b->acquire_fence;' not in done:
        raise Refused('an unwaited acquire fence goes back as the release fence')
    for msg in ('CAMERA3_MSG_ERROR_REQUEST', 'CAMERA3_MSG_ERROR_BUFFER', 'CAMERA3_MSG_ERROR_RESULT'):
        if msg not in done:
            raise Refused('%s is not reported' % msg)
    if 'CAMERA3_MSG_ERROR_DEVICE' not in function(code, 'g_device_error'):
        raise Refused('a dead camera must be reported as a device error')


def check_sources(sources):
    """sources: file name -> text of every .c/.h of the HAL."""
    if not re.search(r'#define Q20_TORCH_NODE "%s"\n' % re.escape(NODE), sources['torch.h']):
        raise Refused('Q20_TORCH_NODE must be %s' % NODE)
    for name, source in sources.items():
        for literal in re.findall(r'"([^"\n]*)"', strip_c_comments(source)):
            if re.match(r'/(sys|dev|proc|data|vendor|system)\b', literal) and literal not in (NODE, VIDEO):
                raise Refused('%s names the path %s; the HAL opens the torch node and /dev/videoN only' % (name, literal))
        if re.search(r'\b(limit_s|q20_torch_proc|q20_cam_frame)\b', strip_c_comments(source)):
            raise Refused('%s touches limit_s or a /proc test node, which stay root\'s' % name)
    node = re.sub(r'#include [^\n]*', '', strip_c_comments(sources['torch_node.c']))
    if re.search(r'O_CREAT|O_TRUNC|O_APPEND|creat\(', node):
        raise Refused('torch_node.c may create or truncate the node')
    if re.findall(r'"([^"]*)"', node) != ['1\\n', '0\\n']:
        raise Refused('torch_node.c writes %s: only "1\\n" and "0\\n"' % re.findall(r'"([^"]*)"', node))
    body = function(strip_c_comments(sources['torch.c']), 'q20_torch_set')
    if sorted(set(re.findall(r'rc = (-E\w+);', body))) != ['-EUSERS']:
        raise Refused('q20_torch_set fails with %s: -EUSERS only' % re.findall(r'rc = (-E\w+);', body))
    if re.search(r'PROT_WRITE', strip_c_comments(sources['v4l2.c'])):
        raise Refused('v4l2.c maps the frame buffers writable; the HAL only reads them')


# ---------------------------------------------------------------- init, ueventd, SELinux, VINTF, features, media

def check_rc(source):
    lines = [line.strip() for line in source.splitlines() if line.strip() and not line.strip().startswith('#')]
    if lines != ['on early-boot', 'chown cameraserver cameraserver %s' % NODE, 'chmod 0644 %s' % NODE]:
        raise Refused('init.q20.camera.rc: %s; the owner of the torch node and mode 0644 only' % lines)


def check_ueventd(source):
    rules = [line.split() for line in source.splitlines() if line.strip().startswith('/dev/video')]
    if rules != [['/dev/video*', '0660', 'system', 'camera']]:
        raise Refused('ueventd: the capture nodes must be system:camera 0660 (the provider runs in the group camera): %s'
                      % rules)


ALLOWED_RULES = {
    'allow hal_camera_default sysfs_leds:dir search;',
    'allow hal_camera_default sysfs_leds:lnk_file read;',
    'allow hal_camera_default q20_sysfs_torch:file rw_file_perms;',
    'allow hal_camera_default q20_camera_device:chr_file rw_file_perms;',
    'get_prop(hal_camera_default, vendor_default_prop)',
}


def check_sepolicy(file_contexts, te):
    labels = [line.split() for line in file_contexts.splitlines() if line.strip() and not line.startswith('#')]
    if labels != [[REAL_NODE, 'u:object_r:q20_sysfs_torch:s0'], ['/dev/video[0-9]+', 'u:object_r:q20_camera_device:s0']]:
        raise Refused('file_contexts %s: the torch node and the capture nodes get types of their own' % labels)
    rules = [line.strip() for line in te.splitlines() if line.strip() and not line.strip().startswith('#')]
    types = [rule for rule in rules if rule.startswith('type ')]
    if types != ['type q20_sysfs_torch, sysfs_type, fs_type;', 'type q20_camera_device, dev_type;']:
        raise Refused('types %s' % types)
    for rule in rules:
        if rule.startswith('type '):
            continue
        if rule not in ALLOWED_RULES:
            raise Refused('rule %r: only the camera HAL gets the nodes and the way to them' % rule)
    for needed in ('allow hal_camera_default q20_sysfs_torch:file rw_file_perms;',
                   'allow hal_camera_default q20_camera_device:chr_file rw_file_perms;'):
        if needed not in rules:
            raise Refused('missing: %s' % needed)


def check_manifest(root):
    hals = root.findall('hal')
    if root.tag != 'manifest' or root.get('type') != 'device' or len(hals) != 1:
        raise Refused('one HAL in a device manifest fragment')
    hal = hals[0]
    got = (hal.get('format'), hal.findtext('name'), hal.findtext('transport'), hal.findtext('version'),
           hal.findtext('interface/name'), [i.text for i in hal.iter('instance')])
    if got != ('hidl', 'android.hardware.camera.provider', 'hwbinder', '2.4', 'ICameraProvider', ['legacy/0']):
        raise Refused('manifest_camera.xml declares %s' % (got,))


def check_feature(root):
    got = [(child.tag, child.get('name')) for child in root]
    if root.tag != 'permissions' or got != [('feature', name) for name in FEATURES]:
        raise Refused('q20-camera.xml must declare %s, not %s' % (FEATURES, got))


def processed_sizes(streams_c):
    found = re.search(r'k_proc\[\] = \{(.*?)\};', strip_c_comments(streams_c), re.S)
    return set((int(w), int(h)) for w, h in re.findall(r'\{(\d+), (\d+)\}', found.group(1)))


def check_media_profiles(root, sizes):
    cameras = [profiles.get('cameraId') for profiles in root.findall('CamcorderProfiles')]
    if cameras != ['0', '1']:
        raise Refused('camcorder profiles for cameras %s: both 0 and 1 (the Camera2 app asks for each)' % cameras)
    for profiles in root.findall('CamcorderProfiles'):
        qualities = [p.get('quality') for p in profiles.findall('EncoderProfile')]
        if 'qcif' not in qualities or len(qualities) != len(set(qualities)):
            raise Refused('camera %s qualities %s' % (profiles.get('cameraId'), qualities))
        for profile in profiles.findall('EncoderProfile'):
            video = profile.find('Video')
            size = (int(video.get('width')), int(video.get('height')))
            if size not in sizes:
                raise Refused('profile %s %s: the HAL offers no such output' % (profile.get('quality'), size))
    h264 = [cap for cap in root.findall('VideoEncoderCap') if cap.get('name') == 'h264']
    if len(h264) != 1 or h264[0].get('enabled') != 'true' or int(h264[0].get('maxFrameWidth')) > 720 or \
            int(h264[0].get('maxFrameHeight')) > 480:
        raise Refused('the H.264 encoder cap: on, at most 720x480 (the software encoder on two cores)')


def check_prop_and_bp(prop, bp, names):
    if [line for line in prop.splitlines() if line and not line.startswith('#')] != ['ro.hardware.camera=q20']:
        raise Refused('camera.prop must set ro.hardware.camera=q20 alone')
    for needed in ('name: "camera.q20",', 'vendor: true,', 'relative_install_path: "hw",', '"-Werror",', 'c_std: "gnu11",',
                   '"libcamera_metadata",', '"libjpeg",', '"libhardware",'):
        if needed not in bp:
            raise Refused('Android.bp lacks %s' % needed)
    srcs = re.findall(r'"(\w+\.c)"', re.search(r'srcs: \[(.*?)\]', bp, re.S).group(1))
    if sorted(srcs) != sorted(names):
        raise Refused('Android.bp builds %s, the folder has %s' % (srcs, names))


# ---------------------------------------------------------------- build switches and boot configurations

CAMERA_DEFAULT = 'ifeq ($(BB2DROID_FLAVOUR),dev)\nQ20_CAMERA_HAL ?= camera\nelse\nQ20_CAMERA_HAL ?= none\nendif\n'


def check_build(device_mk, board, flavours):
    if CAMERA_DEFAULT not in device_mk or CAMERA_DEFAULT not in board:
        raise Refused('device.mk and BoardConfig.mk must compute the same default (dev: camera, else none)')
    start = device_mk.index('ifeq ($(Q20_CAMERA_HAL),camera)\n')
    block = device_mk[start:device_mk.index('\nendif\n', start)]
    for needed in ('android.hardware.camera.provider@2.4-impl', 'android.hardware.camera.provider@2.4-service',
                   'camera.q20', '$(LOCAL_PATH)/camera/init.q20.camera.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.q20.camera.rc',
                   '$(LOCAL_PATH)/camera/q20-camera.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/q20-camera.xml',
                   '$(LOCAL_PATH)/camera/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml'):
        if needed not in block:
            raise Refused('the camera block of device.mk lacks %s' % needed)
    code = '\n'.join(line for line in device_mk.splitlines() if not line.lstrip().startswith('#'))
    if re.search(r'camera\.provider|camera\.q20|android\.hardware\.camera[\w.-]*\.xml|media_profiles',
                 code.replace(block, '')):
        raise Refused('device.mk adds camera pieces outside the camera block')
    for needed in ('DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_camera.xml',
                   'TARGET_VENDOR_PROP += $(DEVICE_PATH)/camera/camera.prop',
                   'BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/camera/sepolicy'):
        found = board.find(needed)
        if found < 0 or board.rfind('ifeq ($(Q20_CAMERA_HAL),camera)\n', 0, found) < 0 or \
                board.rfind('endif', board.rfind('ifeq ($(Q20_CAMERA_HAL),camera)\n', 0, found), found) >= 0:
            raise Refused('BoardConfig.mk must add %s under Q20_CAMERA_HAL=camera only' % needed)
    data = json.loads(flavours)
    if data['flavours']['standard']['fixed_switches'].get('Q20_CAMERA_HAL') != 'none':
        raise Refused('the standard flavour must fix Q20_CAMERA_HAL=none (the release kernel has no camera driver)')
    if 'Q20_CAMERA_HAL' in data['flavours']['dev']['fixed_switches']:
        raise Refused('the dev flavour must not fix Q20_CAMERA_HAL')


def check_boot(development, default):
    dev = json.loads(development)['cmdline'].split()
    std = json.loads(default)['cmdline'].split()
    if [w for w in dev if w.startswith('q20_torch=')] != ['q20_torch=on']:
        raise Refused('development.json must switch the torch on once (q20_torch=on)')
    cam = [w for w in dev if w.startswith('q20_cam=')]
    if len(cam) != 1 or cam[0] == 'q20_cam=off':
        raise Refused('development.json must switch the camera driver on once (q20_cam=v4l2 for capture)')
    if any(w.startswith(('q20_torch=', 'q20_cam=')) for w in std):
        raise Refused('default.json must name neither the torch nor the camera (release kernels have neither)')
    # The kernel refuses every torch switch-on without these readings.
    for prefix in ('q20_batt=on', 'q20_thermal=on', 'q20_tft=pet'):
        if not any(w == prefix or w.startswith(prefix + ',') for w in dev):
            raise Refused('development.json lacks %s, without which the kernel refuses the torch' % prefix)


# ---------------------------------------------------------------- tests

class Base(unittest.TestCase):
    def refused(self, check, args, index, old, new, count=1):
        args = list(args)
        self.assertEqual(args[index].count(old), count, old)
        args[index] = args[index].replace(old, new)
        with self.assertRaises(Refused, msg=new):
            check(*args)


class Module(Base):
    def setUp(self):
        self.args = [text(CAMERA, 'camera.c'), text(CAMERA, 'hal3.c')]

    def test_repository_files(self):
        check_module(*self.args)

    def test_versions(self):
        self.refused(check_module, self.args, 0, 'CAMERA_DEVICE_API_VERSION_3_3;', 'CAMERA_DEVICE_API_VERSION_3_2;')
        self.refused(check_module, self.args, 1, 'CAMERA_DEVICE_API_VERSION_3_3;', 'CAMERA_DEVICE_API_VERSION_3_5;')
        self.refused(check_module, self.args, 0, 'CAMERA_MODULE_API_VERSION_2_4,', 'CAMERA_MODULE_API_VERSION_2_3,')

    def test_fields(self):
        self.refused(check_module, self.args, 0, '.set_callbacks = q20_set_callbacks,', '.set_callbacks = NULL,')
        self.refused(check_module, self.args, 0, '.get_vendor_tag_ops = NULL,', '.get_vendor_tag_ops = q20_vendor_tags,')

    def test_torch_return_values(self):
        self.refused(check_module, self.args, 0, 'return q20_torch_set(g_torch, enabled) == 0 ? 0 : -EUSERS;',
                     'return q20_torch_set(g_torch, enabled) == 0 ? 0 : -EIO;')
        self.refused(check_module, self.args, 0, '        return -EBUSY;\n    return q20_torch_set',
                     '        return -ENOSYS;\n    return q20_torch_set')

    def test_open(self):
        self.refused(check_module, self.args, 0, '            q20_torch_set(g_torch, 0);\n        ALOGI("camera %s: open refused',
                     '        ALOGI("camera %s: open refused')
        self.refused(check_module, self.args, 0, '        return -ENODEV;\n    }\n    g_open = cam;',
                     '        return rc;\n    }\n    g_open = cam;')
        self.refused(check_module, self.args, 0, '            q20_torch_hold(g_torch, 1);\n', '')


class Orientation(Base):
    def setUp(self):
        self.args = [text(CAMERA, 'camera.c'), text(CAMERA, 'hal3.h'), text(CAMERA, 'metadata.c')]

    def test_repository_files(self):
        check_orientation(*self.args)

    def test_measured_values(self):
        self.refused(check_orientation, self.args, 1, '#define Q20_REAR_ORIENTATION 0\n',
                     '#define Q20_REAR_ORIENTATION 90\n')
        self.refused(check_orientation, self.args, 1, '#define Q20_FRONT_ORIENTATION 0\n',
                     '#define Q20_FRONT_ORIENTATION 270\n')

    def test_cameras(self):
        self.refused(check_orientation, self.args, 0, 'CAMERA_FACING_FRONT, Q20_FRONT_ORIENTATION,',
                     'CAMERA_FACING_FRONT, 270,')
        self.refused(check_orientation, self.args, 0, 'cam->orientation = Q20_REAR_ORIENTATION;',
                     'cam->orientation = 90;')
        self.refused(check_orientation, self.args, 2, 'ANDROID_SENSOR_ORIENTATION, Q20_REAR_ORIENTATION);',
                     'ANDROID_SENSOR_ORIENTATION, 90);')
        self.refused(check_orientation, self.args, 2, 'ANDROID_SENSOR_ORIENTATION, cam->orientation);',
                     'ANDROID_SENSOR_ORIENTATION, 90);')


class Metadata(Base):
    def setUp(self):
        self.source = text(CAMERA, 'metadata.c')

    def bad(self, old, new, count=1):
        self.refused(check_metadata, [self.source], 0, old, new, count)

    def test_repository_file(self):
        check_metadata(self.source)

    def test_required_keys(self):
        self.bad('    put(&b, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &focal, 1);\n', '')
        self.bad('    put(&b, ANDROID_SENSOR_INFO_PHYSICAL_SIZE, physical, 2);\n', '')
        self.bad('    put(&b, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, k_timestamp_source, N(k_timestamp_source));\n', '')
        self.bad('    put(&b, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stalls, n * 4);\n', '')

    def test_level_and_capabilities(self):
        self.bad('{ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY}', '{ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_FULL}')
        self.bad('{ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE}',
                 '{ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE, '
                 'ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BURST_CAPTURE}')

    def test_lists(self):
        self.bad('static const int32_t k_max_regions_lens[] = {0, 0, 1};', 'static const int32_t k_max_regions_lens[] = {0, 1};')
        self.bad('static const int32_t k_thumbnail_sizes[] = {0, 0, 160, 120, 320, 240};',
                 'static const int32_t k_thumbnail_sizes[] = {160, 120};')
        self.bad('    ANDROID_CONTROL_AE_LOCK,\n    ANDROID_CONTROL_AE_MODE,\n    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,\n'
                 '    ANDROID_CONTROL_AE_TARGET_FPS_RANGE,\n    ANDROID_CONTROL_AF_MODE,',
                 '    ANDROID_CONTROL_AE_LOCK,\n    ANDROID_CONTROL_AE_MODE,\n    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,\n'
                 '    ANDROID_CONTROL_AE_TARGET_FPS_RANGE,')

    def test_result(self):
        self.bad('    set(m, ANDROID_SENSOR_TIMESTAMP, &res->timestamp_ns, 1);\n', '')
        self.bad('    set_u8(m, ANDROID_CONTROL_AE_STATE, (uint8_t)res->ae_state);\n', '')
        self.bad('append_camera_metadata(m, settings) != 0', '0')

    def test_torch_only(self):
        self.bad('    put(&b, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, NULL, 0);\n',
                 '    put(&b, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, k_capabilities, 1);\n')


class Device(Base):
    def setUp(self):
        self.source = text(CAMERA, 'hal3.c')

    def test_repository_file(self):
        check_hal3(self.source)

    def test_changes(self):
        args = [self.source]
        self.refused(check_hal3, args, 0, '                s->format = HAL_PIXEL_FORMAT_RGBA_8888;\n', '')
        self.refused(check_hal3, args, 0, '        close(b->acquire_fence);\n', '')
        self.refused(check_hal3, args, 0, 'b->release_fence = q->waited[i] ? -1 : b->acquire_fence;',
                     'b->release_fence = -1;')
        self.refused(check_hal3, args, 0, '            s->max_buffers = Q20_PIPELINE_DEPTH + 1;\n', '')


class Sources(Base):
    def setUp(self):
        self.sources = dict((name, text(CAMERA, name)) for name in os.listdir(CAMERA) if name.endswith(('.c', '.h')))

    def bad(self, name, old, new):
        sources = dict(self.sources)
        self.assertEqual(sources[name].count(old), 1, old)
        sources[name] = sources[name].replace(old, new)
        with self.assertRaises(Refused, msg=new):
            check_sources(sources)

    def test_repository_files(self):
        check_sources(self.sources)

    def test_paths(self):
        self.bad('torch.h', '#define Q20_TORCH_NODE "%s"' % NODE, '#define Q20_TORCH_NODE "/sys/class/leds/flash/brightness"')
        self.bad('v4l2.c', 'snprintf(path, sizeof(path), "/dev/video%d", i);',
                 'snprintf(path, sizeof(path), "/dev/v4l-subdev%d", i);')
        self.bad('torch_node.c', 'int fd = open(node, O_WRONLY | O_CLOEXEC);',
                 'int fd = open(node, O_WRONLY | O_CLOEXEC | O_CREAT, 0644);')
        self.bad('torch_node.c', 'on ? "1\\n" : "0\\n";', 'on ? "255\\n" : "0\\n";')
        self.bad('torch.c', '        rc = -EUSERS;\n        goto out;', '        rc = -EIO;\n        goto out;')
        self.bad('v4l2.c', 'b.length, PROT_READ, MAP_SHARED', 'b.length, PROT_READ | PROT_WRITE, MAP_SHARED')


class Configuration(Base):
    def test_rc(self):
        source = text(CAMERA, 'init.q20.camera.rc')
        check_rc(source)
        self.refused(check_rc, [source], 0, 'chmod 0644', 'chmod 0666')
        self.refused(check_rc, [source], 0, NODE, '/sys/class/leds/torch/limit_s', count=2)

    def test_ueventd(self):
        source = text(DEVICE, 'rootdir', 'etc', 'ueventd.classic.rc')
        check_ueventd(source)
        self.refused(check_ueventd, [source], 0, '/dev/video*               0660   system     camera',
                     '/dev/video*               0666   system     camera')

    def test_sepolicy(self):
        args = [text(CAMERA, 'sepolicy', 'file_contexts'), text(CAMERA, 'sepolicy', 'q20_camera.te')]
        check_sepolicy(*args)
        self.refused(check_sepolicy, args, 0, 'u:object_r:q20_camera_device:s0', 'u:object_r:video_device:s0')
        self.refused(check_sepolicy, args, 1, 'allow hal_camera_default q20_camera_device:chr_file rw_file_perms;',
                     'allow hal_camera_default q20_camera_device:chr_file rw_file_perms;\n'
                     'allow mediaserver q20_camera_device:chr_file rw_file_perms;')
        self.refused(check_sepolicy, args, 1, 'type q20_camera_device, dev_type;', 'type q20_camera_device, file_type;')

    def test_manifest(self):
        source = text(DEVICE, 'manifest_camera.xml')
        check_manifest(ET.fromstring(source))
        self.refused(lambda s: check_manifest(ET.fromstring(s)), [source], 0, '<instance>legacy/0</instance>',
                     '<instance>external/0</instance>')

    def test_feature(self):
        source = text(CAMERA, 'q20-camera.xml')
        parse = lambda s: check_feature(ET.fromstring(s.split('?>', 1)[1]))
        parse(source)
        self.refused(parse, [source], 0, '    <feature name="android.hardware.camera.front" />\n', '')
        self.refused(parse, [source], 0, '<feature name="android.hardware.camera.flash" />',
                     '<feature name="android.hardware.camera.flash" />\n    <feature name="android.hardware.camera.level.full" />')

    def test_media_profiles(self):
        source = text(CAMERA, 'media_profiles_V1_0.xml')
        sizes = processed_sizes(text(CAMERA, 'streams.c'))
        parse = lambda s: check_media_profiles(ET.fromstring(s.split('?>', 1)[1]), sizes)
        parse(source)
        self.refused(parse, [source], 0, '<CamcorderProfiles cameraId="1">', '<CamcorderProfiles cameraId="2">')
        self.refused(parse, [source], 0, 'width="720" height="480"', 'width="1920" height="1080"', count=4)

    def test_prop_and_build_file(self):
        names = sorted(name for name in os.listdir(CAMERA) if name.endswith('.c'))
        args = [text(CAMERA, 'camera.prop'), text(CAMERA, 'Android.bp'), names]
        check_prop_and_bp(*args)
        self.refused(check_prop_and_bp, args, 0, 'ro.hardware.camera=q20', 'ro.hardware.camera=classic')
        self.refused(check_prop_and_bp, args, 1, '        "streams.c",\n', '')

    def test_build_switches(self):
        args = [text(DEVICE, 'device.mk'), text(DEVICE, 'BoardConfig.mk'), text(DEVICE, '..', 'flavours.json')]
        check_build(*args)
        self.refused(check_build, args, 0, 'Q20_CAMERA_HAL ?= none\nendif', 'Q20_CAMERA_HAL ?= camera\nendif')
        self.refused(check_build, args, 0, '    camera.q20\n', '    camera.default\n')
        self.refused(check_build, args, 2, '"Q20_CAMERA_HAL": "none",', '"Q20_CAMERA_HAL": "camera",')
        self.refused(check_build, args, 1, 'ifeq ($(Q20_CAMERA_HAL),camera)\nBOARD_VENDOR_SEPOLICY_DIRS',
                     'ifeq ($(Q20_CAMERA_HAL),camera)\nendif\nBOARD_VENDOR_SEPOLICY_DIRS')

    def test_boot_configurations(self):
        boot = os.path.join(ROOT, 'devices', 'classic', 'boot')
        args = [text(boot, 'development.json'), text(boot, 'default.json')]
        check_boot(*args)
        self.refused(check_boot, args, 0, ' q20_torch=on', '')
        self.refused(check_boot, args, 1, '"cmdline": "', '"cmdline": "q20_cam=v4l2 ')
        self.refused(check_boot, args, 0, 'q20_thermal=on ', '')


if __name__ == '__main__':
    unittest.main(verbosity=1, argv=sys.argv[:1] + sys.argv[1:])
