#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of the flavour definition, android/build/flavour.py and android/ramdisk/mk-q20-ramdisk.py.
Run by run.sh.

Nothing here builds Android or needs the source tree. Key folders are made of made-up certificate
files (a few hundred bytes that only look like DER) and empty private key files: no real key is
generated or read. The ramdisks are small cpio archives made here.

Also checks that the files that implement the flavours agree with devices/classic/android/flavours.json:
the init scripts, device.mk, the overlays and android/build/run.sh.

Checks the hardware test app as the build takes it (tools/hwtest-app): its module, its manifest, that device.mk
adds it outside any condition, and that its source has no logging, file, process or network calls. The camera test
app (tools/camera-test-app) goes into the device tree the same way (its own checks are in its hosttest/).

Runs boot scripts of the device tree on the computer, under every POSIX shell found (sh, dash, ksh, mksh,
bash): "q20-boot.sh firmware-import" against card images with a firmware area made here, "q20-boot.sh
data-prep", "data-fstab" and "data-check" against small userdata partition images made here (an ext4
superblock or a crypto footer of a few made-up fields; nothing is formatted, mounted or encrypted), and
q20-bt-addr.sh, and "q20-boot.sh gpu-rate" and "cpu-rate" against a made-up /proc/q20_gpu and
/proc/q20_cpufreq (files that a stand-in for the kernel rewrites when the script writes a rate; sleep is a
stand-in that returns at once), and "q20-boot.sh acm-adb" and "acm-guard" against a folder of files for the USB
gadget's sysfs nodes and stand-ins for setprop, getprop and adbd (class UsbSerialAdb). Checks that the services
of the su domain are defined only in init.classic.dev.rc and that device.mk copies that file for the dev flavour alone
(Implementation.test_root_helpers_are_only_in_the_dev_image). Checks the tuner app (tunerapp/) as text: its lists of rates against the
helpers' and the kernel's, its manifest, its strings in both languages and its policy. A copy of
each script has its device paths pointed into a scratch folder; setprop,
getprop and log are stand-ins. The files in the firmware area are made-up bytes with a pin list of
their own; no BlackBerry file is used. Also runs install-device-tree.sh against a fake source tree.

Checks what the device tree does to keep full-screen layers and passes away from the GPU (class FillRate): the
overlay values SystemUI and the framework read, the renderer property of the GPU path, and that the two source
patches of android/patches are listed, name the files they change and agree with perf/product.prop.
Checks the display density and what was sized for it (class SquareScreen): the same value in vendor.prop and
BoardConfig.mk, the launcher grid and its default layout, the launcher patch, the lock screen values of the overlay.
No sleeps, no timeouts, nothing from the clock.
"""
import base64
import gzip
import hashlib
import io
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ANDROID = os.path.dirname(HERE)
ROOT = os.path.dirname(ANDROID)
DEVICE = os.path.join(ROOT, 'devices', 'classic', 'android', 'device')
HWTEST_APP = os.path.join(ROOT, 'tools', 'hwtest-app')
CAMTEST_APP = os.path.join(ROOT, 'tools', 'camera-test-app')
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ANDROID, 'build'))
import flavour  # noqa: E402

FLAVOUR_PY = os.path.join(ANDROID, 'build', 'flavour.py')
RAMDISK_PY = os.path.join(ANDROID, 'ramdisk', 'mk-q20-ramdisk.py')
W = {}


def noise(label, size):
    return hashlib.shake_256(label.encode()).digest(size)


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as target:
        target.write(data if isinstance(data, bytes) else data.encode())
    return path


def fake_certificate(label):
    """PEM text around bytes that start like DER. Not a certificate; enough for the fingerprint code."""
    der = b'\x30\x82\x01\x00' + noise(label, 300)
    return der, ('-----BEGIN CERTIFICATE-----\n%s\n-----END CERTIFICATE-----\n'
                 % base64.encodebytes(der).decode().strip()).encode()


def key_folder(folder, names, label='own', same=None, skip=()):
    """A folder with <name>.x509.pem (made-up) and an empty <name>.pk8 per name. Returns {name: sha256}."""
    hashes = {}
    for name in names:
        der, pem = fake_certificate('%s-%s' % (label, same if name in (same or ()) else name))
        write(os.path.join(folder, name + '.x509.pem'), pem)
        if name + '.pk8' not in skip:
            write(os.path.join(folder, name + '.pk8'), b'')
        hashes[name] = hashlib.sha256(der).hexdigest()
    return hashes


def definition_with_test_certificates(hashes):
    data = flavour.load()
    data['signing']['aosp_test_certificates'] = dict(hashes)
    return data


def cpio(entries):
    archive = b''
    for number, (name, mode, body) in enumerate(entries + [('TRAILER!!!', 0, b'')]):
        encoded = name.encode() + b'\0'
        head = '070701' + ''.join('%08X' % value for value in (
            300 + number, mode, 0, 0, 1, 1234567, len(body), 0, 0, 0, 0, len(encoded), 0))
        archive += head.encode() + encoded
        archive += bytes(-len(archive) % 4) + body
        archive += bytes(-len(archive) % 4)
    packed = io.BytesIO()
    with gzip.GzipFile(fileobj=packed, mode='wb', mtime=0, filename='') as target:
        target.write(archive + bytes(-len(archive) % 512))
    return packed.getvalue()


def ramdisk_entries(more=()):
    with open(os.path.join(DEVICE, 'rootdir', 'etc', 'fstab.classic'), 'rb') as fstab:
        entries = [('debug_ramdisk', 0o040755, b''), ('dev', 0o040755, b''), ('fstab.classic', 0o100644, fstab.read()),
                   ('init', 0o100755, noise('init', 900)), ('proc', 0o040755, b''), ('sys', 0o040755, b''),
                   ('system/etc/ramdisk/build.prop', 0o100644, b'ro.build.tags=test-keys\n')]
    return entries + [(name, 0o100644, b'') for name in more]


def cpio_listing(packed):
    data, names, at = gzip.decompress(packed), [], 0
    while True:
        fields = [int(data[at + 6 + 8 * i:at + 14 + 8 * i], 16) for i in range(13)]
        size, name_size = fields[6], fields[11]
        name = data[at + 110:at + 110 + name_size - 1].decode()
        at = (at + 110 + name_size + 3) & ~3
        body = data[at:at + size]
        at = (at + size + 3) & ~3
        if name == 'TRAILER!!!':
            return names
        names.append((name, fields[1], body))


def run(arguments, environment=None):
    done = subprocess.run([sys.executable, '-B'] + arguments, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          env=dict(os.environ, **(environment or {})))
    return done.returncode, done.stdout.decode('utf-8', 'replace')


def setUpModule():
    W['work'] = tempfile.mkdtemp(prefix='b2d-android-')


def tearDownModule():
    shutil.rmtree(W['work'], ignore_errors=True)


def scratch(name):
    path = os.path.join(W['work'], name)
    os.makedirs(path)
    return path


# ---------------------------------------------------------------- the definition

class Definition(unittest.TestCase):
    def test_repository_definition(self):
        data = flavour.load()
        self.assertEqual(sorted(data['flavours']), ['dev', 'standard'])
        standard, dev = data['flavours']['standard'], data['flavours']['dev']
        self.assertEqual((standard['ramdisk'], standard['signing'], standard['build_record']), ('plain', 'own-keys', 'required'))
        self.assertTrue(standard['release_kernel'])
        self.assertEqual(standard['fixed_switches'], {'Q20_AUDIO_HAL': 'stub', 'Q20_CAMERA_HAL': 'none',
                                                      'Q20_FIRMWARE_IN_IMAGE': 'false',
                                                      'Q20_WITH_TELEPHONY': 'false'})
        self.assertEqual((dev['ramdisk'], dev['signing']), ('debug', 'any'))
        for name in data['flavours']:
            self.assertTrue(os.path.isfile(os.path.join(ROOT, data['flavours'][name]['boot_config'])), name)
        signing = data['signing']
        self.assertIn(signing['default_key'], signing['key_names'])
        self.assertTrue(set(signing['aosp_test_certificates']) <= set(signing['key_names']))

    def test_malformed_definitions(self):
        good = flavour.load()
        changes = [
            lambda d: d['flavours']['standard'].update(ramdisk='maybe'),
            lambda d: d['flavours']['standard'].update(signing='none'),
            lambda d: d['flavours']['standard'].update(build_record='later'),
            lambda d: d['flavours']['standard'].update(release_kernel='yes'),
            lambda d: d['flavours']['standard'].pop('boot_config'),
            lambda d: d['flavours']['standard']['forbidden_command_line'].append({'pattern': '(', 'why': 'x'}),
            lambda d: d['flavours']['standard']['forbidden_files'].append({'path': '/x'}),
            lambda d: d['flavours']['standard']['kernel_config'].append({'option': 'CONFIG_X', 'why': 'x'}),
            lambda d: d['flavours']['dev'].update(release_kernel='false'),
            lambda d: d['signing'].update(default_key='nothere'),
            lambda d: d['signing'].update(folder_in_source_tree='/abs'),
            lambda d: d['signing'].update(aosp_test_link_folder='../out'),
            lambda d: d['signing']['aosp_test_certificates'].update(platform='12'),
            lambda d: d.update(schema=2),
        ]
        for number, change in enumerate(changes):
            data = json.loads(json.dumps(good))
            change(data)
            path = write(os.path.join(W['work'], 'definitions', '%d.json' % number), json.dumps(data))
            with self.assertRaises(flavour.Refused, msg='change %d' % number):
                flavour.load(path)
        with self.assertRaises(flavour.Refused):
            flavour.load(write(os.path.join(W['work'], 'definitions', 'broken.json'), '{'))

    def test_switches(self):
        data = flavour.load()
        fixed = {'Q20_AUDIO_HAL': 'stub', 'Q20_CAMERA_HAL': 'none', 'Q20_FIRMWARE_IN_IMAGE': 'false',
                 'Q20_WITH_TELEPHONY': 'false'}
        self.assertEqual(flavour.switches(data, 'standard', {}), fixed)
        self.assertEqual(flavour.switches(data, 'standard', {'Q20_FIRMWARE_IN_IMAGE': 'false'}), fixed)
        self.assertEqual(flavour.switches(data, 'standard', {'Q20_AUDIO_HAL': 'stub'}), fixed)
        with self.assertRaises(flavour.Refused):
            flavour.switches(data, 'standard', {'Q20_FIRMWARE_IN_IMAGE': 'true'})
        # The release kernel has no sound card: a standard image carries the stub audio HAL.
        with self.assertRaises(flavour.Refused):
            flavour.switches(data, 'standard', {'Q20_AUDIO_HAL': 'caf'})
        # Nor a torch: a standard image carries no camera HAL.
        with self.assertRaises(flavour.Refused):
            flavour.switches(data, 'standard', {'Q20_CAMERA_HAL': 'camera'})
        # Nor telephony until the maintainer decides: the RIL needs the test kernel's QMUX devices.
        with self.assertRaises(flavour.Refused):
            flavour.switches(data, 'standard', {'Q20_WITH_TELEPHONY': 'true'})
        self.assertEqual(flavour.switches(data, 'dev', {'Q20_FIRMWARE_IN_IMAGE': 'true'}), {})
        self.assertEqual(flavour.switches(data, 'dev', {'Q20_WITH_TELEPHONY': 'true'}), {})
        self.assertEqual(flavour.switches(data, 'dev', {'Q20_AUDIO_HAL': 'caf'}), {})
        self.assertEqual(flavour.switches(data, 'dev', {'Q20_CAMERA_HAL': 'camera'}), {})
        with self.assertRaises(flavour.Refused):
            flavour.switches(data, 'beta', {})

    def test_command_line(self):
        status, output = run([FLAVOUR_PY, 'switches', 'standard'], {'Q20_FIRMWARE_IN_IMAGE': 'false'})
        self.assertEqual((status, output), (0, 'Q20_AUDIO_HAL=stub\nQ20_CAMERA_HAL=none\nQ20_FIRMWARE_IN_IMAGE=false\n'
                                               'Q20_WITH_TELEPHONY=false\n'))
        status, output = run([FLAVOUR_PY, 'switches', 'standard'], {'Q20_FIRMWARE_IN_IMAGE': 'true'})
        self.assertEqual(status, 3, output)
        self.assertIn('Q20_FIRMWARE_IN_IMAGE', output)
        status, output = run([FLAVOUR_PY, 'switches', 'standard'], {'Q20_AUDIO_HAL': 'caf'})
        self.assertEqual(status, 3, output)
        self.assertIn('Q20_AUDIO_HAL', output)
        status, output = run([FLAVOUR_PY, 'switches', 'standard'], {'Q20_CAMERA_HAL': 'camera'})
        self.assertEqual(status, 3, output)
        self.assertIn('Q20_CAMERA_HAL', output)
        status, output = run([FLAVOUR_PY, 'switches', 'standard'], {'Q20_WITH_TELEPHONY': 'true'})
        self.assertEqual(status, 3, output)
        self.assertIn('Q20_WITH_TELEPHONY', output)
        self.assertEqual(run([FLAVOUR_PY, 'get', 'dev', 'ramdisk']), (0, 'debug\n'))
        self.assertEqual(run([FLAVOUR_PY, 'names']), (0, 'dev\nstandard\n'))
        self.assertEqual(run([FLAVOUR_PY, 'get', 'dev', 'fixed_switches'])[0], 3)
        self.assertEqual(run([FLAVOUR_PY, 'no-such-command'])[0], 2)
        self.assertEqual(run([FLAVOUR_PY])[0], 2)


# ---------------------------------------------------------------- keys

class Keys(unittest.TestCase):
    def setUp(self):
        self.root = scratch('root-%s' % self.id().rsplit('.', 1)[-1])
        self.names = flavour.load()['signing']['key_names']

    def test_own_folder(self):
        hashes = key_folder(os.path.join(self.root, 'vendor', 'keys'), self.names)
        found = flavour.check_keys(flavour.load(), 'standard', 'vendor/keys', self.root)
        self.assertEqual(found, {'kind': 'folder', 'folder': 'vendor/keys', 'certificates': hashes,
                                 'platform_cert_sha256': hashes['platform'], 'aosp_test': False})
        status, output = run([FLAVOUR_PY, 'check-keys', 'standard', 'vendor/keys', '--root', self.root])
        self.assertEqual(status, 0, output)
        self.assertIn('platform_cert_sha256=%s\n' % hashes['platform'], output)
        self.assertIn('aosp_test=0\n', output)

    def test_der_certificate_files(self):
        folder = os.path.join(self.root, 'keys')
        key_folder(folder, self.names)
        der, _ = fake_certificate('der form')
        write(os.path.join(folder, 'platform.x509.pem'), der)
        found = flavour.check_keys(flavour.load(), 'standard', 'keys', self.root)
        self.assertEqual(found['platform_cert_sha256'], hashlib.sha256(der).hexdigest())
        write(os.path.join(folder, 'platform.x509.pem'), b'not a certificate at all')
        with self.assertRaises(flavour.Refused):
            flavour.check_keys(flavour.load(), 'standard', 'keys', self.root)

    def test_missing_private_key(self):
        key_folder(os.path.join(self.root, 'keys'), self.names, skip=('media.pk8',))
        with self.assertRaisesRegex(flavour.Refused, 'lacks media.pk8'):
            flavour.check_keys(flavour.load(), 'dev', 'keys', self.root)

    def test_standard_needs_a_folder(self):
        for keys in ('', 'aosp-test'):
            with self.assertRaisesRegex(flavour.Refused, 'your own keys'):
                flavour.check_keys(flavour.load(), 'standard', keys, self.root)
        with self.assertRaisesRegex(flavour.Refused, 'does not exist'):
            flavour.check_keys(flavour.load(), 'standard', 'vendor/none', self.root)
        for keys in ('/abs/keys', '../keys', 'vendor/../../keys'):
            with self.assertRaisesRegex(flavour.Refused, 'relative to the source tree'):
                flavour.check_keys(flavour.load(), 'standard', keys, self.root)

    def test_standard_refuses_public_test_certificates(self):
        hashes = key_folder(os.path.join(self.root, 'keys'), self.names)
        data = definition_with_test_certificates({'platform': hashes['shared']})
        with self.assertRaisesRegex(flavour.Refused, 'public AOSP test keys.*shared'):
            flavour.check_keys(data, 'standard', 'keys', self.root)
        found = flavour.check_keys(data, 'dev', 'keys', self.root)
        self.assertTrue(found['aosp_test'])

    def test_standard_refuses_a_shared_certificate(self):
        key_folder(os.path.join(self.root, 'keys'), self.names, same=('platform', 'releasekey'))
        with self.assertRaisesRegex(flavour.Refused, 'same certificate'):
            flavour.check_keys(flavour.load(), 'standard', 'keys', self.root)
        self.assertEqual(flavour.check_keys(flavour.load(), 'dev', 'keys', self.root)['kind'], 'folder')

    def aosp_folder(self):
        data = flavour.load()
        stems = ['testkey' if name == data['signing']['default_key'] else name for name in self.names]
        hashes = key_folder(os.path.join(self.root, data['signing']['aosp_test_folder']), sorted(set(stems)), 'aosp')
        return definition_with_test_certificates(hashes), hashes

    def test_dev_default_and_aosp_test(self):
        data, hashes = self.aosp_folder()
        found = flavour.check_keys(data, 'dev', '', self.root)
        self.assertEqual((found['kind'], found['folder'], found['aosp_test']),
                         ('build-default', data['signing']['aosp_test_folder'], True))
        self.assertEqual(found['certificates']['releasekey'], hashes['testkey'])
        found = flavour.check_keys(data, 'dev', 'aosp-test', self.root)
        self.assertEqual((found['kind'], found['folder']), ('aosp-test', data['signing']['aosp_test_link_folder']))

    def test_links_to_the_aosp_test_keys(self):
        data, hashes = self.aosp_folder()
        folder = flavour.link_aosp_test_keys(data, self.root)
        self.assertEqual(folder, data['signing']['aosp_test_link_folder'])
        target = os.path.join(self.root, folder)
        for _ in range(2):
            entries = sorted(os.listdir(target))
            self.assertEqual(entries, sorted(n + s for n in self.names for s in ('.pk8', '.x509.pem')))
            for entry in entries:
                link = os.path.join(target, entry)
                self.assertTrue(os.path.islink(link) and not os.path.isabs(os.readlink(link)))
            self.assertEqual(flavour.certificate_sha256(os.path.join(target, 'releasekey.x509.pem')), hashes['testkey'])
            flavour.link_aosp_test_keys(data, self.root)
        found = flavour.check_keys(data, 'dev', folder, self.root)
        self.assertTrue(found['aosp_test'])
        write(os.path.join(target, 'stray'), b'x')
        with self.assertRaisesRegex(flavour.Refused, 'other than links'):
            flavour.link_aosp_test_keys(data, self.root)


# ---------------------------------------------------------------- device tree state and build record

def installed_copy(target):
    """What install-device-tree.sh --tree-only makes of the repository's device tree."""
    shutil.copytree(DEVICE, target)
    os.makedirs(os.path.join(target, 'graphics'))
    for name in flavour.GRAPHICS_FILES:
        shutil.copyfile(os.path.join(ROOT, 'devices', 'classic', 'android', 'graphics', name),
                        os.path.join(target, 'graphics', name))
    for app, folder in ((HWTEST_APP, flavour.HWTEST_APP_FOLDER), (CAMTEST_APP, flavour.CAMTEST_APP_FOLDER)):
        for name in flavour.HWTEST_APP_FILES:
            source, copy = os.path.join(app, name), os.path.join(target, folder, name)
            if os.path.isdir(source):
                shutil.copytree(source, copy)
            else:
                os.makedirs(os.path.dirname(copy), exist_ok=True)
                shutil.copyfile(source, copy)


class Record(unittest.TestCase):
    def test_tree_state_of_an_installed_copy(self):
        target = os.path.join(scratch('tree'), 'classic')
        installed_copy(target)
        repository = flavour.tree_state(flavour.repository_tree_entries(ROOT))
        self.assertEqual(flavour.tree_state(flavour.installed_tree_entries(target)), repository)
        with open(os.path.join(target, 'device.mk'), 'ab') as changed:
            changed.write(b'\n')
        self.assertNotEqual(flavour.tree_state(flavour.installed_tree_entries(target)), repository)

    def product(self, root, flavour_name='dev'):
        out = os.path.join(root, 'out', 'target', 'product', 'classic')
        for image, listing, paths in (('system.img', 'installed-files.txt', ['/system/app/A/A.apk', '/system/app/B/B.apk',
                                                                             '/system/bin/sh']),
                                      ('vendor.img', 'installed-files-vendor.txt', ['/vendor/bin/q20-boot.sh']),
                                      ('ramdisk.img', 'installed-files-ramdisk.txt', ['/ramdisk/init'])):
            write(os.path.join(out, image), noise(image, 5000))
            write(os.path.join(out, listing), ''.join('%12d  %s\n' % (100, path) for path in reversed(paths)))
        write(os.path.join(out, 'system', 'build.prop'), '# x\nro.build.type=userdebug\nro.build.tags=dev-keys\n')
        write(os.path.join(out, 'vendor', 'build.prop'), 'ro.vendor.q20.flavour=%s\nro.build.tags=x\n' % flavour_name)
        write(os.path.join(out, 'obj', 'PACKAGING', 'apkcerts_intermediates', 'lineage_classic-apkcerts-eng.txt'),
              'name="A.apk" certificate="keys/platform.x509.pem" private_key="keys/platform.pk8" partition="system"\n'
              'name="B.apk" certificate="PRESIGNED" private_key="" partition="system"\n'
              'name="CtsTest.apk" certificate="cts/certs/x.x509.pem" private_key="cts/certs/x.pk8" partition="data"\n')
        installed_copy(os.path.join(root, 'device', 'blackberry', 'classic'))
        return out

    def test_record(self):
        root = scratch('record')
        out = self.product(root, 'standard')
        hashes = key_folder(os.path.join(root, 'keys'), flavour.load()['signing']['key_names'])
        record_path = os.path.join(root, 'record.json')
        status, output = run([FLAVOUR_PY, 'record', '--flavour', 'standard', '--root', root, '--product-out', out,
                              '--keys', 'keys', '--lunch', 'lineage_classic-userdebug', '--targets',
                              'systemimage vendorimage ramdisk', '--out', record_path],
                             {'Q20_FIRMWARE_IN_IMAGE': 'false', 'Q20_WITH_GMS': 'false'})
        self.assertEqual(status, 0, output)
        record = flavour.read_record(record_path)
        self.assertEqual(record['flavour'], 'standard')
        self.assertEqual(sorted(record['images']), ['ramdisk.img', 'system.img', 'vendor.img'])
        self.assertEqual(record['images']['system.img']['sha256'], hashlib.sha256(noise('system.img', 5000)).hexdigest())
        self.assertEqual(record['images']['system.img']['files'], ['/system/app/A/A.apk', '/system/app/B/B.apk',
                                                                   '/system/bin/sh'])
        self.assertEqual(record['signing']['platform_cert_sha256'], hashes['platform'])
        self.assertEqual(record['properties'], {'ro.build.type': 'userdebug', 'ro.build.tags': 'dev-keys',
                                                'ro.vendor.q20.flavour': 'standard'})
        self.assertEqual(record['switches']['Q20_FIRMWARE_IN_IMAGE'], 'false')
        self.assertEqual(record['apk_certificates'], {'A.apk': 'keys/platform.x509.pem', 'B.apk': 'PRESIGNED'})
        self.assertEqual(record['device_tree_sha256'], flavour.tree_state(flavour.repository_tree_entries(ROOT)))
        with open(record_path, encoding='utf-8') as written:
            self.assertNotIn(root, written.read())

    def test_record_names_only_the_images_built(self):
        root = scratch('record-vendor')
        out = self.product(root)
        key_folder(os.path.join(root, 'keys'), flavour.load()['signing']['key_names'])
        data = flavour.record(flavour.load(), 'dev', root, out, 'keys', 'l', ['vendorimage'], {})
        self.assertEqual(sorted(data['images']), ['vendor.img'])
        data = flavour.record(flavour.load(), 'dev', root, out, 'keys', 'l', ['droid'], {})
        self.assertEqual(sorted(data['images']), ['ramdisk.img', 'system.img', 'vendor.img'])

    def test_record_refuses_test_keys_for_standard(self):
        root = scratch('record-test-keys')
        out = self.product(root)
        with self.assertRaises(flavour.Refused):
            flavour.record(flavour.load(), 'standard', root, out, '', 'l', ['systemimage'], {})

    def test_malformed_records(self):
        folder = scratch('records')
        for number, data in enumerate([{}, {'schema': 1}, {'schema': 1, 'flavour': 'dev', 'signing': {}, 'images': {
                'system.img': {'sha256': 'x', 'size': 1}}}, [1]]):
            with self.assertRaises(flavour.Refused):
                flavour.read_record(write(os.path.join(folder, '%d.json' % number), json.dumps(data)))


# ---------------------------------------------------------------- ramdisk tool

class Ramdisk(unittest.TestCase):
    def make(self, arguments, entries=None, name='out.img'):
        folder = scratch('ramdisk-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        source = write(os.path.join(folder, 'ramdisk.img'), cpio(entries or ramdisk_entries()))
        target = os.path.join(folder, name)
        status, output = run([RAMDISK_PY, source, '-o', target] + arguments)
        return status, output, source, target

    def test_plain_by_default(self):
        status, output, source, target = self.make([])
        self.assertEqual(status, 0, output)
        self.assertIn('plain ramdisk', output)
        with open(source, 'rb') as a, open(target, 'rb') as b:
            before, after = cpio_listing(a.read()), cpio_listing(b.read())
        self.assertEqual(sorted(before), after)
        self.assertFalse({'force_debuggable', 'adb_debug.prop'} & set(name for name, _, _ in after))
        with open(target + '.txt') as listing:
            self.assertTrue(listing.read().startswith('mode   plain\n'))
        status, listing = run([RAMDISK_PY, target, '--list'])
        self.assertEqual(status, 0)
        self.assertNotIn('force_debuggable', listing)
        self.assertNotIn('adb_debug.prop', listing)

    def test_debug(self):
        status, output, _, target = self.make(['--debug', '--headless', '--prop', 'a.b=c'])
        self.assertEqual(status, 0, output)
        self.assertIn('DEBUG ramdisk', output)
        with open(target, 'rb') as packed:
            entries = dict((name, body) for name, _, body in cpio_listing(packed.read()))
        self.assertEqual(entries['force_debuggable'], b'')
        prop = entries['adb_debug.prop'].decode()
        for line in ('ro.adb.secure=0', 'ro.debuggable=1', 'persist.sys.usb.config=adb',
                     'ro.zygote.disable_gl_preload=true', 'a.b=c'):
            self.assertIn('\n' + line + '\n', prop)
        status, listing = run([RAMDISK_PY, target, '--list'])
        self.assertIn('force_debuggable', listing)

    def test_same_input_same_bytes(self):
        first, second = self.make([])[3], self.make([])[3]
        with open(first, 'rb') as a, open(second, 'rb') as b:
            self.assertEqual(a.read(), b.read())

    def test_refusals(self):
        for arguments in (['--headless'], ['--prop', 'a=b'], ['--debug', '--no-debug']):
            self.assertEqual(self.make(arguments)[0], 1, arguments)
        self.assertEqual(self.make(['--no-debug'])[0], 0)
        for debug_file in ('force_debuggable', 'adb_debug.prop', 'userdebug_plat_sepolicy.cil'):
            status, output, _, _ = self.make([], ramdisk_entries([debug_file]))
            self.assertEqual(status, 1, debug_file)
            self.assertIn('debug file', output)
        self.assertEqual(self.make(['--expect-fstab', os.path.join(DEVICE, 'rootdir', 'etc', 'fstab.classic.ram')])[0], 1)


# ---------------------------------------------------------------- the files that implement the flavours

def rc_blocks(path):
    """{trigger line: [command lines]} of an init script."""
    blocks, current = {}, None
    with open(path, encoding='utf-8') as source:
        for line in source:
            if line.startswith('on ') or line.startswith('service '):
                current = blocks.setdefault(line.strip(), [])
            elif current is not None and line.startswith('    ') and not line.strip().startswith('#'):
                current.append(line.strip())
            elif not line.strip():
                current = None
    return blocks


def rc_sections(path):
    """[(section line, [command lines])] of an init script in file order, as init reads it: a section runs to
    the next "on", "service" or "import" line, across empty lines (where rc_blocks ends a block)."""
    sections = []
    with open(path, encoding='utf-8') as source:
        for line in source:
            words = line.split()
            if not words or words[0].startswith('#'):
                continue
            if line[0] not in ' \t' and words[0] in ('on', 'service', 'import'):
                sections.append((line.strip(), []))
            elif sections:
                sections[-1][1].append(line.strip())
    return sections


# The dev flavour's rc file and the services it defines: all that run as root in the su domain.
DEV_RC = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.dev.rc')
ROOT_HELPERS = ('vendor.q20-acm-shell', 'q20-acm-adb', 'q20-acm-guard', 'q20-logkmsg', 'q20-gltest')
SU_LABEL = 'seclabel u:r:su:s0'


def copied_by_device_mk(name):
    """{file of the device tree: where it goes in the image} for the PRODUCT_COPY_FILES lines of device.mk that
    a build of the flavour <name> can reach. Only conditions on BB2DROID_FLAVOUR are decided; a condition on
    any other switch counts as possible both ways, so the result is every file the flavour may get."""
    def decide(line):
        found = re.match(r'(ifeq|ifneq) \((.*),(.*)\)$', line)
        if not found:
            return None
        left, right = (side.replace('$(or $(BB2DROID_FLAVOUR),dev)', name).replace('$(BB2DROID_FLAVOUR)', name)
                       for side in found.group(2, 3))
        if '$' in left + right:
            return None
        return (left.strip() == right.strip()) == (found.group(1) == 'ifeq')

    copied, stack = {}, []
    with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
        for line in source:
            line = line.strip()
            if line.startswith('#'):
                continue
            if line.startswith(('ifeq ', 'ifneq ', 'ifdef ', 'ifndef ')):
                value = decide(line)
                stack.append({'live': value is not False, 'rest': value is not True})
            elif line == 'else' or line.startswith('else '):
                value = decide(line[5:]) if line != 'else' else True
                stack[-1] = {'live': stack[-1]['rest'] and value is not False,
                             'rest': stack[-1]['rest'] and value is not True}
            elif line == 'endif':
                stack.pop()
            elif all(level['live'] for level in stack):
                for local, target in re.findall(r'\$\(LOCAL_PATH\)/([^\s:]+):(\S+)', line):
                    copied[local] = target
    assert not stack
    return copied


class Implementation(unittest.TestCase):
    rc = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc')
    usb_rc = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.usb.rc')
    dev_rc = DEV_RC

    def test_init_defaults_follow_the_definition(self):
        data, blocks = flavour.load(), rc_blocks(self.rc)
        for name, entry in data['flavours'].items():
            block = blocks['on early-init && property:ro.vendor.q20.flavour=%s' % name]
            for prop, value in entry['init_defaults'].items():
                boot = 'ro.boot.' + prop.split('.', 1)[1]
                self.assertIn('setprop %s ${%s:-%s}' % (prop, boot, value), block, (name, prop))
        unconditional = blocks['on early-init']
        self.assertFalse([line for line in unconditional if 'debugfs' in line or 'stayon' in line or 'suw' in line])

    def test_dev_only_services(self):
        blocks = dict(rc_blocks(self.rc), **rc_blocks(self.usb_rc), **rc_blocks(self.dev_rc))
        starts = {'vendor.q20-acm-shell': 0, 'q20-acm-adb': 0, 'q20-acm-guard': 0, 'q20-logkmsg': 0, 'q20-gltest': 0,
                  'q20-gpu-rate': 0, 'q20-cpu-rate': 0}
        for trigger, commands in blocks.items():
            if not trigger.startswith('on '):
                continue
            for service in starts:
                if 'start %s' % service in commands:
                    starts[service] += 1
                    self.assertIn('property:ro.vendor.q20.flavour=dev', trigger, service)
            if any(command.startswith('mount debugfs') for command in commands):
                self.assertIn('property:ro.vendor.q20.flavour=dev', trigger)
        self.assertTrue(all(starts.values()), starts)

    def test_root_helpers_are_only_in_the_dev_image(self):
        # The services that run as root in the su domain. A condition on the action that starts one is not
        # enough: while the phone boots permissive, a service that is defined can be asked for by name
        # (ctl.start). So the definitions are in a file that only the dev flavour installs.
        dev_blocks = rc_blocks(self.dev_rc)
        defined = {trigger.split()[1]: commands for trigger, commands in dev_blocks.items()
                   if trigger.startswith('service ')}
        self.assertEqual(sorted(defined), sorted(ROOT_HELPERS))
        for service, commands in defined.items():
            self.assertIn(SU_LABEL, commands, service)
            self.assertIn('disabled', commands, service)
        # nothing else of the device tree has the label: no other rc file, whoever installs it
        labelled = []
        for top, _, names in os.walk(DEVICE):
            for name in names:
                with open(os.path.join(top, name), 'rb') as source:
                    lines = source.read().decode('utf-8', 'replace').splitlines()
                if any('u:r:su:s0' in line and not line.strip().startswith('#') for line in lines):
                    labelled.append(os.path.relpath(os.path.join(top, name), DEVICE))
        self.assertEqual(labelled, [os.path.join('rootdir', 'etc', 'init.classic.dev.rc')])
        # device.mk copies that file for the dev flavour alone, to the place init.classic.rc imports it from
        local, target = 'rootdir/etc/init.classic.dev.rc', '$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.classic.dev.rc'
        standard, dev = copied_by_device_mk('standard'), copied_by_device_mk('dev')
        self.assertNotIn(local, standard)
        self.assertNotIn(target, standard.values())
        self.assertEqual(dev.get(local), target)
        self.assertEqual({key: value for key, value in dev.items() if key in standard and standard[key] != value}, {})
        imports = [trigger.split()[1] for trigger, _ in rc_sections(self.rc) if trigger.startswith('import ')]
        self.assertEqual(imports, ['/vendor/etc/init/hw/init.classic.usb.rc', '/vendor/etc/init/hw/init.classic.dev.rc'])
        for other in (self.usb_rc, self.dev_rc):
            self.assertFalse([trigger for trigger, _ in rc_sections(other) if trigger.startswith('import ')], other)
        for name in os.listdir(DEVICE):
            if name.endswith('.mk') and name != 'device.mk':
                with open(os.path.join(DEVICE, name), encoding='utf-8') as source:
                    self.assertNotIn('init.classic.dev.rc', source.read(), name)
        # what a standard image may get: no file with the label, and no rc file that defines, starts or
        # otherwise names one of the services outside a comment
        self.assertIn('rootdir/etc/init.classic.rc', standard)
        self.assertIn('rootdir/etc/init.classic.usb.rc', standard)
        self.assertIn('rootdir/bin/q20-boot.sh', standard)
        read = 0
        for local in sorted(standard):
            path = os.path.join(DEVICE, local)
            if not os.path.isfile(path):
                continue
            with open(path, 'rb') as source:
                text = source.read().decode('utf-8', 'replace')
            read += 1
            self.assertNotIn(SU_LABEL, text, local)
            if local.endswith('.rc'):
                for line in text.splitlines():
                    if not line.strip().startswith('#'):
                        self.assertFalse([service for service in ROOT_HELPERS if service in line], (local, line))
        self.assertGreater(read, 10)
        # the dev image has all five, each started by an action of the same file under the flavour's condition
        self.assertEqual(dev.get('rootdir/etc/init.classic.rc'), standard['rootdir/etc/init.classic.rc'])
        for service in ROOT_HELPERS:
            starting = [trigger for trigger, commands in dev_blocks.items()
                        if trigger.startswith('on ') and 'start %s' % service in commands]
            self.assertTrue(starting, service)
            for trigger in starting:
                self.assertIn('property:ro.vendor.q20.flavour=dev', trigger)

    def test_dev_rc_keeps_the_order_of_its_actions(self):
        # init runs the actions of one trigger in the order it read them: the watcher before the logcat copy on
        # post-fs, the restart of the serial shell before adb on zygote-start, as when they were in the two
        # shared files.
        triggers = [trigger for trigger, _ in rc_sections(self.dev_rc) if trigger.startswith('on ')]
        dev = ' && property:ro.vendor.q20.flavour=dev'
        self.assertEqual(triggers, [
            'on init && property:ro.boot.q20.usb=acm' + dev,
            'on zygote-start && property:ro.boot.q20.usb=acm' + dev,
            'on property:sys.usb.config=* && property:sys.usb.configfs=2',
            'on zygote-start && property:ro.boot.q20.usb=acm && property:vendor.q20.acmadb=1' + dev,
            'on property:init.svc.vendor.q20-acm-shell=stopped && property:ro.boot.q20.usb=acm' + dev,
            'on post-fs && property:ro.boot.q20.usb=acm && property:vendor.q20.acmguard=1' + dev,
            'on post-fs && property:ro.boot.q20.logkmsg=1' + dev,
            'on early-boot && property:ro.boot.q20.gltest=1' + dev])
        # the one action without the flavour in its condition only answers a property and starts nothing; the
        # value it waits for is set by the first action of this file alone
        blocks = rc_blocks(self.dev_rc)
        self.assertEqual(blocks['on property:sys.usb.config=* && property:sys.usb.configfs=2'],
                         ['setprop sys.usb.state ${sys.usb.config}'])
        setters = [trigger for path in (self.rc, self.usb_rc, self.dev_rc) for trigger, commands in rc_sections(path)
                   if 'setprop sys.usb.configfs 2' in commands]
        self.assertEqual(setters, [triggers[0]])

    def test_logcat_copy_has_the_decryption_tags(self):
        # The copy of logcat lines into the kernel log is the only record of a boot whose password prompt
        # ended in "Decryption unsuccessful": adb is not authorised before /data is open. So the tags of
        # vold, keystore2, the software KeyMint and the Java side of the password check are in its filter.
        # It must outlive the class_reset of vold.decrypt=trigger_shutdown_framework: no class (init's
        # "default"), not oneshot, started before /data is mounted.
        blocks = rc_blocks(self.dev_rc)
        (line, commands), = [(trigger, commands) for trigger, commands in blocks.items()
                             if trigger.startswith('service q20-logkmsg ')]
        words = line.split()
        self.assertEqual(words[2:8], ['/system/bin/logcat', '-b', 'main,system,crash,events', '-v', 'brief', '-f'])
        self.assertEqual(words[8], '/dev/kmsg')
        filters = dict(word.rsplit(':', 1) for word in words[9:])
        self.assertEqual(len(filters), len(words[9:]))
        for tag, level in (('vold', 'D'), ('Cryptfs', 'D'), ('keystore2', 'I'), ('SoftKeymaster', 'I'),
                           ('android.hardware.security.keymint-impl', 'I'),
                           ('android.hardware.security.keymint-service', 'I'),
                           ('StorageManagerService', 'W'), ('CryptKeeper', 'D'),
                           ('Zygote', 'D'), ('AndroidRuntime', 'E'), ('*', 'F')):
            self.assertEqual(filters.get(tag), level, tag)
        # everything that is not named stays out: the last filter is the catch-all at "fatal"
        self.assertEqual(words[-1], '*:F')
        self.assertFalse([command for command in commands if command.startswith(('class ', 'oneshot'))])
        self.assertIn('start q20-logkmsg', blocks['on post-fs && property:ro.boot.q20.logkmsg=1'
                                                  ' && property:ro.vendor.q20.flavour=dev'])

    def test_process_group_hierarchy_before_the_services(self):
        # 12L's init, zygote and system_server keep process groups under /sys/fs/cgroup and kill through them;
        # the 3.4 kernel has no cgroup v2, so a cgroup v1 hierarchy without controllers is mounted there. It has
        # to be there before a service of this file starts: a service started earlier has no group and a stop
        # sends it no signal.
        sections, usb = rc_sections(self.rc), rc_sections(self.usb_rc) + rc_sections(self.dev_rc)
        mount = 'mount cgroup none /sys/fs/cgroup nodev noexec nosuid none,name=q20procgroup'
        # the unconditional early-init action is the first action of the file that init.rc imports
        actions = [(trigger, commands) for trigger, commands in sections if trigger.startswith('on ')]
        self.assertEqual(actions[0][0], 'on early-init')
        early = actions[0][1]
        self.assertEqual(early.count(mount), 1)
        # owner as cgroups.json of AOSP has it: a new group takes it over, and system_server removes groups
        self.assertEqual(early.index('chown system system /sys/fs/cgroup'), early.index(mount) + 1)
        # nowhere else, and under no condition
        everywhere = [(trigger, command) for trigger, commands in sections + usb for command in commands
                      if '/sys/fs/cgroup' in command]
        self.assertEqual(everywhere, [('on early-init', mount), ('on early-init', early[early.index(mount) + 1])])
        # no early-init action of the device starts anything, so the first start of these files comes later
        starting = ('start ', 'restart ', 'exec ', 'exec_start ', 'exec_background ', 'class_start ')
        seen = 0
        for trigger, commands in sections + usb:
            if trigger.startswith('on early-init'):
                seen += 1
                self.assertFalse([command for command in commands if command.startswith(starting)], trigger)
        self.assertGreater(seen, 1)
        blocks = rc_blocks(self.rc)
        # the type of that hierarchy's files is cgroup; system_server makes groups there for the children of
        # the WebView and app zygotes, which AOSP's policy allows on cgroup_v2 only
        rules = self.policy_rules(os.path.join('..', 'vendor', 'hal.te'))
        self.assertIn('allow system_server cgroup:dir create_dir_perms;', rules)
        self.assertIn('allow system_server cgroup:file setattr;', rules)
        # the key daemon's own stop does not depend on init's and is still there
        self.assertIn('service q20-keys-stop /vendor/bin/q20-keys.sh stop', blocks)

    def test_service_state_triggers_use_vendor_names(self):
        # init accepts "property:init.svc.<service>" in an rc file of the vendor image without asking the policy
        # only for a service named vendor.* (system/core/init/action_parser.cpp, IsActionableProperty). Any other
        # name is a read of a platform-private property type by vendor_init: logged while permissive, and the
        # action is dropped when the phone enforces.
        blocks = dict(rc_blocks(self.rc), **rc_blocks(self.usb_rc), **rc_blocks(self.dev_rc))
        names = [name for trigger in blocks for name in re.findall(r'property:(init\.svc\.[^= ]+)=', trigger)]
        self.assertEqual(names, ['init.svc.vendor.q20-acm-shell'])
        self.assertIn('service vendor.q20-acm-shell /system/bin/sh', blocks)
        self.assertFalse([trigger for trigger in blocks if trigger.startswith('service q20-acm-shell')])

    def test_policy_labels_from_the_first_phone_run(self):
        # The nodes whose denials the first boot with the device policy showed, and the label each gets.
        policy = os.path.join(DEVICE, 'sepolicy', 'vendor')
        expressions, genfs = [], {}
        with open(os.path.join(policy, 'file_contexts'), encoding='utf-8') as source:
            for line in source:
                fields = line.split()
                if len(fields) == 2 and fields[0].startswith('/'):
                    expressions.append((re.compile(fields[0]), fields[1].split(':')[2]))
        with open(os.path.join(policy, 'genfs_contexts'), encoding='utf-8') as source:
            for line in source:
                fields = line.split()
                if fields[:1] == ['genfscon']:
                    genfs[(fields[1], fields[2])] = fields[3].split(':')[2]

        def types(path):
            return {name for expression, name in expressions if expression.fullmatch(path)}
        card = '/sys/devices/platform/msm_sdcc.3/mmc_host/mmc1/mmc1:0001'
        self.assertEqual(types(card + '/block/mmcblk0/mmcblk0p4/size'), {'q20_sysfs_data_size'})
        self.assertEqual(types(card + '/block/mmcblk0/mmcblk0p3/size'), set())
        self.assertEqual(types(card + '/block/mmcblk0/size'), set())
        for path in ('/sys/devices/virtual/input/input3/name', '/sys/devices/platform/q20-keypad/input/input0/name'):
            self.assertEqual(types(path), {'q20_sysfs_input_name'}, path)
        self.assertEqual(types('/sys/devices/i2c-12/12-001d/input/input6/name'),
                         {'q20_sysfs_input_name', 'q20_sysfs_sensors'})
        self.assertEqual(types('/sys/devices/virtual/input/input3/uevent'), set())
        for name in ('q20-nvram_net.txt', 'q20-nvram_net.txt.tmp'):
            self.assertEqual(types('/data/vendor/wifi/' + name), {'q20_wifi_nvram_file'}, name)
        self.assertEqual(types('/data/vendor/wifi/wpa/wpa_supplicant.conf'), set())
        self.assertEqual(genfs[('proc', '/last_kmsg')], 'q20_proc_last_kmsg')
        for gadget in ('/devices/platform/msm_otg/msm_hsusb/gadget', '/devices/platform/msm_hsusb/gadget'):
            self.assertEqual(genfs[('sysfs', gadget + '/lun')], 'sysfs_android_usb', gadget)
        # The copy "wifi-mac" writes is the file the policy names, and the helper makes it with that type.
        with open(os.path.join(DEVICE, 'rootdir', 'bin', 'q20-boot.sh'), encoding='utf-8') as source:
            script = source.read()
        self.assertIn('dir=/data/vendor/wifi\n\tdst=$dir/q20-nvram_net.txt\n', script)
        self.assertIn('> "$dst.tmp"', script)
        self.assertIn('cat /sys/class/block/mmcblk0p4/size', script)
        with open(os.path.join(policy, 'q20_boot.te'), encoding='utf-8') as source:
            self.assertIn('type_transition q20_firmware wifi_vendor_data_file:file q20_wifi_nvram_file;', source.read())
        with open(os.path.join(policy, 'property_contexts'), encoding='utf-8') as source:
            self.assertIn(['ro.bluetooth.library_name', 'u:object_r:exported_default_prop:s0', 'exact', 'string'],
                          [line.split() for line in source])

    def test_random_seed_helper_files(self):
        # q20-entropy: the seed is loaded right after data-check, in the two actions that run it, which is before
        # init.rc's post-fs-data and its "vdc keymaster earlyBootEnded"; it is saved after boot and at shutdown.
        blocks = rc_blocks(self.rc)
        tool = 'u:r:q20_entropy:s0 root root -- /vendor/bin/q20-entropy '
        check = 'exec u:r:q20_data:s0 root root -- /system/bin/sh /vendor/bin/q20-boot.sh data-check'
        loading = sorted(trigger for trigger, commands in blocks.items() if 'exec ' + tool + 'load' in commands)
        self.assertEqual(loading, [
            'on late-fs && property:vendor.q20.data=sd',
            'on property:vold.decrypt=trigger_post_fs_data && property:vendor.q20.data_state=encrypted-pending'])
        for trigger in loading:
            # last, after data-check; between the two only init's own mount commands of the fallback
            self.assertEqual(blocks[trigger][-1], 'exec ' + tool + 'load', trigger)
            between = blocks[trigger][blocks[trigger].index(check) + 1:-1]
            self.assertTrue(all(command.split()[0] in ('mount', 'umount') for command in between), trigger)
        self.assertIn('exec_background ' + tool + 'save', blocks['on property:sys.boot_completed=1'])
        self.assertEqual(blocks['on shutdown'], ['exec ' + tool + 'save'])
        made = [trigger for trigger, commands in rc_sections(self.rc)
                if 'mkdir /data/vendor/q20-entropy 0700 root root' in commands]
        self.assertEqual(made, ['on post-fs-data'])
        # The tool, the folder init makes and the names the policy labels are the same.
        with open(os.path.join(DEVICE, 'entropy', 'q20-entropy.c'), encoding='utf-8') as source:
            code = source.read()
        self.assertIn('#define SEED_DIR "/data/vendor/q20-entropy"\n', code)
        self.assertIn('__system_property_get("vendor.q20.data_state", value);', code)
        self.assertIn('return !strcmp(value, "sd") || !strcmp(value, "sd-encrypted");', code)
        policy = os.path.join(DEVICE, 'sepolicy', 'vendor')
        with open(os.path.join(policy, 'file_contexts'), encoding='utf-8') as source:
            labels = {tuple(line.split()) for line in source if 'q20-entropy' in line and not line.startswith('#')}
        self.assertEqual(labels, {
            ('/(vendor|system/vendor)/bin/q20-entropy', 'u:object_r:q20_entropy_exec:s0'),
            ('/data/vendor/q20-entropy(/.*)?', 'u:object_r:q20_entropy_data_file:s0')})
        # The domain: the one ioctl that counts entropy, the capability the kernel asks for it, its own files, and
        # nothing else. It is not permissive.
        self.assertEqual(self.policy_rules(os.path.join('..', 'vendor', 'q20_entropy.te')), [
            'type q20_entropy, domain;',
            'type q20_entropy_exec, exec_type, vendor_file_type, file_type;',
            'init_daemon_domain(q20_entropy)',
            'allow q20_entropy kmsg_device:chr_file w_file_perms;',
            'get_prop(q20_entropy, q20_state_prop)',
            'allow q20_entropy self:capability sys_admin;',
            'allowxperm q20_entropy random_device:chr_file ioctl RNDADDENTROPY;',
            'allow q20_entropy vendor_data_file:dir search;',
            'allow q20_entropy q20_entropy_data_file:dir rw_dir_perms;',
            'allow q20_entropy q20_entropy_data_file:file create_file_perms;'])
        with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
            self.assertIn('PRODUCT_PACKAGES += \\\n    q20-entropy\n', source.read())

    def test_gpu_rate_helper_files(self):
        # The service, its two triggers, and the dev flavour's policy for it: the node labels are the paths
        # the script uses, the mark has the helper's type and the request the type the tuner app may set, and
        # the domain is not permissive.
        blocks = rc_blocks(self.rc)
        self.assertEqual(blocks['service q20-gpu-rate /system/bin/sh /vendor/bin/q20-boot.sh gpu-rate'],
                         ['disabled', 'oneshot', 'user root', 'group root', 'seclabel u:r:q20_gpu_rate:s0'])
        triggers = sorted(trigger for trigger, commands in blocks.items() if 'start q20-gpu-rate' in commands)
        self.assertEqual(triggers, [
            'on property:persist.vendor.q20.gpu_mhz=* && property:sys.boot_completed=1 && '
            'property:ro.vendor.q20.flavour=dev',
            'on property:sys.boot_completed=1 && property:ro.vendor.q20.flavour=dev'])
        dev = os.path.join(DEVICE, 'sepolicy', 'dev')
        with open(BOOT_SH, encoding='utf-8') as source:
            script = source.read()
        genfs = {}
        with open(os.path.join(dev, 'genfs_contexts'), encoding='utf-8') as source:
            for line in source:
                fields = line.split()
                if fields[:1] == ['genfscon']:
                    genfs['/%s%s' % ({'proc': 'proc', 'sysfs': 'sys'}[fields[1]], fields[2])] = fields[3]
        self.assertEqual(genfs, {
            '/proc/q20_gpu': 'u:object_r:q20_proc_gpu:s0',
            '/sys/devices/platform/kgsl-3d0.0/kgsl/kgsl-3d0/snapshot/timestamp': 'u:object_r:q20_sysfs_gpu_snapshot:s0',
            # No line for /sys/devices/virtual/thermal: the legacy Qualcomm policy has one already, and
            # checkpolicy refuses a second ("duplicate entry for genfs entry").
            '/proc/q20_cpufreq': 'u:object_r:q20_proc_cpufreq:s0'})
        action = script[script.index('\ngpu-rate)\n'):script.index('\n*)\n\techo "usage:')]
        helpers = script[script.index('# --- gpu-rate:'):script.index('\ncase "$1" in\n')]
        used = set(re.findall(r'/(?:proc|sys)/[\w./-]+', re.sub(r'(?m)^\s*#.*$', '', helpers + action)))
        self.assertEqual(used, {'/proc/q20_gpu', '/sys/devices/platform/kgsl-3d0.0/kgsl/kgsl-3d0/snapshot/timestamp'})
        self.assertIn('echo "rate $want" > /proc/q20_gpu 2>/dev/null', action)
        # every write: the rate asked for (one of the list), the rate from before a try, the rate of the boot
        self.assertEqual(sorted(set(re.findall(r'echo "?([^>|"]*)"? > /proc/q20_gpu', helpers + action))),
                         ['rate $before', 'rate $gpu_boot', 'rate $want'])
        self.assertIn('\nGPU_RATES="192 200 228 266 320 400"\n', helpers)
        self.assertEqual(self.property_contexts()[:2], [
            ['persist.vendor.q20.gpu_mhz', 'u:object_r:q20_tuner_gpu_prop:s0', 'exact', 'uint'],
            ['persist.vendor.q20.gpu_mhz_trying', 'u:object_r:q20_gpu_rate_prop:s0', 'exact', 'uint']])
        self.assertIn('GPU_RATE_PROP=persist.vendor.q20.gpu_mhz\nGPU_RATE_MARK=persist.vendor.q20.gpu_mhz_trying\n',
                      helpers)
        with open(os.path.join(dev, 'q20_gpu_rate.te'), encoding='utf-8') as source:
            rules = [line.strip() for line in source if line.strip() and not line.startswith('#')]
        self.assertEqual(rules, [
            'type q20_proc_gpu, fs_type, proc_type;',
            'type q20_sysfs_gpu_snapshot, sysfs_type, fs_type;',
            'vendor_internal_prop(q20_gpu_rate_prop)',
            'vendor_internal_prop(q20_tuner_gpu_prop)',
            'type q20_gpu_rate, domain;',
            'domain_trans(init, shell_exec, q20_gpu_rate)',
            'allow q20_gpu_rate vendor_file:file r_file_perms;',
            'allow q20_gpu_rate shell_exec:file rx_file_perms;',
            'allow q20_gpu_rate toolbox_exec:file rx_file_perms;',
            'allow q20_gpu_rate kmsg_device:chr_file w_file_perms;',
            'allow q20_gpu_rate q20_proc_gpu:file rw_file_perms;',
            'allow q20_gpu_rate q20_sysfs_gpu_snapshot:file r_file_perms;',
            'set_prop(q20_gpu_rate, q20_gpu_rate_prop)',
            'set_prop(q20_gpu_rate, q20_tuner_gpu_prop)',
            'get_prop(vendor_init, q20_tuner_gpu_prop)'])
        # The standard flavour's policy has none of it: the directory is added for the dev flavour alone.
        with open(os.path.join(DEVICE, 'BoardConfig.mk'), encoding='utf-8') as source:
            self.assertIn('ifeq ($(BB2DROID_FLAVOUR),dev)\nBOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/dev\nendif\n',
                          source.read())
        for name in os.listdir(os.path.join(DEVICE, 'sepolicy', 'vendor')):
            with open(os.path.join(DEVICE, 'sepolicy', 'vendor', name), encoding='utf-8') as source:
                text = source.read()
            for word in ('q20_gpu_rate', 'q20_cpu_rate', 'q20_tuner'):
                self.assertNotIn(word, text, name)
        for name, entry in flavour.load()['flavours'].items():
            self.assertEqual(entry['on_the_phone']['gpu_clock_rate_property'].startswith('never'), name != 'dev', name)
            self.assertEqual(entry['on_the_phone']['clock_tuner_app'].startswith('not in the image'), name != 'dev', name)

    def property_contexts(self):
        with open(os.path.join(DEVICE, 'sepolicy', 'dev', 'property_contexts'), encoding='utf-8') as source:
            return [line.split() for line in source if line.strip() and not line.startswith('#')]

    def policy_rules(self, name):
        with open(os.path.join(DEVICE, 'sepolicy', 'dev', name), encoding='utf-8') as source:
            return [line.strip() for line in source if line.strip() and not line.startswith('#')]

    def test_cpu_rate_helper_files(self):
        # The CPU clock helper: service, triggers, the one node it touches, its properties and its domain.
        blocks = rc_blocks(self.rc)
        self.assertEqual(blocks['service q20-cpu-rate /system/bin/sh /vendor/bin/q20-boot.sh cpu-rate'],
                         ['disabled', 'oneshot', 'user root', 'group root', 'seclabel u:r:q20_cpu_rate:s0'])
        triggers = sorted(trigger for trigger, commands in blocks.items() if 'start q20-cpu-rate' in commands)
        self.assertEqual(triggers, [
            'on property:persist.vendor.q20.cpu_mhz=* && property:sys.boot_completed=1 && '
            'property:ro.vendor.q20.flavour=dev',
            'on property:sys.boot_completed=1 && property:ro.vendor.q20.flavour=dev'])
        with open(BOOT_SH, encoding='utf-8') as source:
            script = source.read()
        action = script[script.index('\ncpu-rate)\n'):script.index('\ngpu-rate)\n')]
        helpers = script[script.index('# --- cpu-rate:'):script.index('# --- gpu-rate:')]
        used = set(re.findall(r'/(?:proc|sys)/[\w./-]+', re.sub(r'(?m)^\s*#.*$', '', helpers + action)))
        self.assertEqual(used, {'/proc/q20_cpufreq'})
        # every write is a clock of the list or the clock of the boot
        self.assertEqual(sorted(set(re.findall(r'echo "?([^>|"]*)"? > /proc/q20_cpufreq', action))),
                         ['$CPU_RATE_BOOT', '$want'])
        self.assertIn('\nCPU_RATES="384 756 1512"\nCPU_RATE_BOOT=1512\n', helpers)
        self.assertIn('CPU_RATE_PROP=persist.vendor.q20.cpu_mhz\nCPU_RATE_MARK=persist.vendor.q20.cpu_mhz_trying\n'
                      'CPU_RATE_NOW=vendor.q20.tuner.cpu_mhz\nCPU_RATE_STATE=vendor.q20.tuner.cpu_state\n', helpers)
        # the clocks are the kernel's (patch 0102), and its file is for root only: hence the published state
        patch = [name for name in os.listdir(os.path.join(ROOT, 'kernel', 'msm8960', 'patches'))
                 if name.startswith('0102-')]
        with open(os.path.join(ROOT, 'kernel', 'msm8960', 'patches', patch[0]), encoding='utf-8') as source:
            kernel = source.read()
        self.assertIn('switches allowed (echo 384|756|1512)', kernel)
        self.assertIn('proc_create("q20_cpufreq", S_IRUSR | S_IWUSR, NULL', kernel)
        self.assertEqual(self.property_contexts()[2:], [
            ['persist.vendor.q20.cpu_mhz', 'u:object_r:q20_tuner_cpu_prop:s0', 'exact', 'uint'],
            ['persist.vendor.q20.cpu_mhz_trying', 'u:object_r:q20_cpu_rate_prop:s0', 'exact', 'uint'],
            ['vendor.q20.tuner.cpu_mhz', 'u:object_r:q20_cpu_rate_prop:s0', 'exact', 'uint'],
            ['vendor.q20.tuner.cpu_state', 'u:object_r:q20_cpu_rate_prop:s0', 'exact', 'enum', 'ok', 'locked', 'none']])
        self.assertEqual(self.policy_rules('q20_cpu_rate.te'), [
            'type q20_proc_cpufreq, fs_type, proc_type;',
            'vendor_internal_prop(q20_cpu_rate_prop)',
            'vendor_internal_prop(q20_tuner_cpu_prop)',
            'type q20_cpu_rate, domain;',
            'domain_trans(init, shell_exec, q20_cpu_rate)',
            'allow q20_cpu_rate vendor_file:file r_file_perms;',
            'allow q20_cpu_rate shell_exec:file rx_file_perms;',
            'allow q20_cpu_rate toolbox_exec:file rx_file_perms;',
            'allow q20_cpu_rate kmsg_device:chr_file w_file_perms;',
            'allow q20_cpu_rate q20_proc_cpufreq:file rw_file_perms;',
            'set_prop(q20_cpu_rate, q20_cpu_rate_prop)',
            'set_prop(q20_cpu_rate, q20_tuner_cpu_prop)',
            'get_prop(vendor_init, q20_tuner_cpu_prop)'])

    def test_tuner_app(self):
        app = os.path.join(DEVICE, 'tunerapp')

        def text(*parts):
            with open(os.path.join(app, *parts), encoding='utf-8') as source:
                return source.read()

        # Its lists are the helpers' lists and its properties the helpers' properties.
        status = text('src', 'org', 'q20', 'tuner', 'Status.java')
        with open(BOOT_SH, encoding='utf-8') as source:
            script = source.read()

        def java_list(name):
            return re.search(r'static final int\[\] %s = \{([\d, ]+)\};' % name, status).group(1).replace(',', '')

        def shell(name):
            return re.search(r'^%s="?([^"\n]*)"?$' % name, script, re.M).group(1)

        self.assertEqual(java_list('GPU_RATES'), shell('GPU_RATES'))
        self.assertEqual(java_list('CPU_RATES'), shell('CPU_RATES'))
        self.assertIn('static final int CPU_BOOT = %s;' % shell('CPU_RATE_BOOT'), status)
        strings = dict(re.findall(r'static final String (\w+) = "([^"]*)";', status))
        self.assertEqual({strings[name] for name in ('GPU_PROP', 'GPU_MARK', 'CPU_PROP', 'CPU_MARK', 'CPU_NOW', 'CPU_STATE')},
                         {shell(name) for name in ('GPU_RATE_PROP', 'GPU_RATE_MARK', 'CPU_RATE_PROP', 'CPU_RATE_MARK',
                                                   'CPU_RATE_NOW', 'CPU_RATE_STATE')})
        # The GPU rates are rows of the kernel's table (patch 0146 names them in its refusal).
        patch = [name for name in os.listdir(os.path.join(ROOT, 'kernel', 'msm8960', 'patches'))
                 if name.startswith('0146-')]
        with open(os.path.join(ROOT, 'kernel', 'msm8960', 'patches', patch[0]), encoding='utf-8') as source:
            rows = re.search(r'is not a row: ([\d, or]+)\\n', source.read()).group(1)
        self.assertEqual(re.findall(r'\d+', rows), ['128'] + shell('GPU_RATES').split())
        # What it reads, all of it: the GPU file, the thermal zones, the CPU files of every kernel. It writes no
        # file, starts no program and uses no network; the only thing it sets is one of the two requests.
        sources = ''.join(text('src', 'org', 'q20', 'tuner', name)
                          for name in sorted(os.listdir(os.path.join(app, 'src', 'org', 'q20', 'tuner'))))
        code = re.sub(r'(?s)/\*.*?\*/|//[^\n]*', '', sources)
        self.assertEqual(sorted(set(re.findall(r'"(/[\w./-]*)"', code))),
                         ['/proc/q20_gpu', '/sys/devices/system/cpu/', '/sys/devices/virtual/thermal/thermal_zone',
                          '/temp', '/type'])
        for word in ('FileWriter', 'OutputStream', 'RandomAccessFile', 'Runtime', 'ProcessBuilder', 'java.net',
                     'Socket', 'telephony', 'android.util.Log', 'System.out', 'SharedPreferences'):
            self.assertNotIn(word, code, word)
        self.assertEqual(re.findall(r'Props\.set\(([^)]*)\)', code), ['prop, value'])
        self.assertEqual(sorted(set(re.findall(r'\bask\((Status\.\w+|prop), ', code))), ['prop'])
        self.assertEqual(sorted(set(re.findall(r'Status\.(\w+_PROP)\b', code))), ['CPU_PROP', 'GPU_PROP'])
        # An ordinary app: no shared UID, no permission, not privileged; the platform key only selects the domain.
        manifest = text('AndroidManifest.xml')
        self.assertIn('package="org.q20.tuner"', manifest)
        for word in ('sharedUserId', 'uses-permission', 'android:persistent', '<service', '<receiver', '<provider'):
            self.assertNotIn(word, re.sub(r'(?s)<!--.*?-->', '', manifest), word)
        module = re.sub(r'(?m)^//.*$', '', text('Android.bp'))
        self.assertIn('name: "Q20Tuner"', module)
        self.assertIn('certificate: "platform"', module)
        self.assertIn('vendor: true', module)
        self.assertIn('sdk_version: "current"', module)
        for word in ('privileged', 'static_libs', 'libs:', 'platform_apis'):
            self.assertNotIn(word, module, word)
        # In the dev image only.
        with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
            makefile = source.read()
        self.assertEqual(makefile.count('Q20Tuner\n'), 1)
        self.assertIn('ifeq ($(BB2DROID_FLAVOUR),dev)\nPRODUCT_PACKAGES += \\\n    Q20Tuner\nendif\n', makefile)
        # Its domain: the package with the platform signature, and exactly these rules.
        with open(os.path.join(DEVICE, 'sepolicy', 'dev', 'seapp_contexts'), encoding='utf-8') as source:
            contexts = [line.strip() for line in source if line.strip() and not line.startswith('#')]
        self.assertEqual(contexts, ['user=_app seinfo=platform name=org.q20.tuner domain=q20_tuner_app '
                                    'type=app_data_file levelFrom=all'])
        self.assertEqual(self.policy_rules('q20_tuner_app.te'), [
            'type q20_tuner_app, domain;',
            'app_domain(q20_tuner_app)',
            'allow q20_tuner_app app_api_service:service_manager find;',
            'set_prop(q20_tuner_app, q20_tuner_gpu_prop)',
            'set_prop(q20_tuner_app, q20_tuner_cpu_prop)',
            'get_prop(q20_tuner_app, q20_gpu_rate_prop)',
            'get_prop(q20_tuner_app, q20_cpu_rate_prop)',
            'allow q20_tuner_app q20_proc_gpu:file r_file_perms;',
            'allow q20_tuner_app sysfs_thermal:dir search;',
            'allow q20_tuner_app sysfs_thermal:file r_file_perms;'])
        # No other domain of the dev policy may set a request, apart from the helper that clears it.
        setters = []
        for name in sorted(os.listdir(os.path.join(DEVICE, 'sepolicy', 'dev'))):
            if name.endswith('.te'):
                setters += re.findall(r'set_prop\((\w+), q20_tuner_(?:gpu|cpu)_prop\)', '\n'.join(self.policy_rules(name)))
        self.assertEqual(sorted(setters), ['q20_cpu_rate', 'q20_gpu_rate', 'q20_tuner_app', 'q20_tuner_app'])
        # Both languages have every string, with the same arguments, and one hint per rate.
        def resources(folder):
            xml = re.sub(r'(?s)<!--.*?-->', '', text('res', folder, 'strings.xml'))
            plain = dict(re.findall(r'<string name="(\w+)">(.*?)</string>', xml))
            arrays = {name: re.findall(r'<item>(.*?)</item>', body)
                      for name, body in re.findall(r'(?s)<string-array name="(\w+)">(.*?)</string-array>', xml)}
            return plain, arrays
        english, english_arrays = resources('values')
        korean, korean_arrays = resources('values-ko')
        self.assertEqual(sorted(english), sorted(korean))
        for name in english:
            self.assertEqual(sorted(re.findall(r'%\d\$[ds]', english[name])),
                             sorted(re.findall(r'%\d\$[ds]', korean[name])), name)
            self.assertTrue(re.search(r'[\uac00-\ud7a3]', korean[name]) or name in ('choice_mhz', 'choice_mhz_hint'), name)
        self.assertEqual(sorted(set(re.findall(r'(?<!android\.)R\.(?:string|array)\.(\w+)', code)) | {'app_name'}),
                         sorted(list(english) + list(english_arrays)))
        self.assertIn('android:label="@string/app_name"', manifest)
        for arrays in (english_arrays, korean_arrays):
            self.assertEqual({name: len(items) for name, items in arrays.items()},
                             {'gpu_hints': len(shell('GPU_RATES').split()), 'cpu_hints': len(shell('CPU_RATES').split())})

    def test_notification_led_nodes(self):
        # What lights.msm8960 (hardware/qcom-caf/msm8960/display/liblight/lights.c) opens for the RGB LED,
        # and where the kernel driver (board-q20-led.c) puts each file below /sys/devices.
        group = ['lock', 'grpfreq', 'grppwm', 'blink']
        nodes = ['/sys/class/leds/%s/brightness' % colour for colour in ('red', 'green', 'blue')]
        nodes += ['/sys/class/leds/red/device/%s' % name for name in group]
        real = ['/devices/platform/q20-led/leds/%s/brightness' % colour for colour in ('red', 'green', 'blue')]
        real += ['/devices/platform/q20-led/%s' % name for name in group]
        with open(self.rc, encoding='utf-8') as source:  # every command of the file, whatever its trigger
            commands = [line.strip() for line in source if not line.strip().startswith('#')]
        touched = [line for line in commands if re.search(r' /sys/class/leds/(red|green|blue|white)/', line)]
        self.assertEqual(touched, ['chown system system %s' % node for node in nodes])
        labels = {}
        with open(os.path.join(DEVICE, 'sepolicy', 'vendor', 'genfs_contexts'), encoding='utf-8') as source:
            for line in source:
                fields = line.split()
                if fields[:2] == ['genfscon', 'sysfs']:
                    labels[fields[2]] = fields[3]

        def label(path):  # the kernel takes the longest genfscon path that is a prefix
            hits = [prefix for prefix in labels if path.startswith(prefix)]
            return labels[max(hits, key=len)] if hits else None
        for path in real:
            self.assertEqual(label(path), 'u:object_r:sysfs_leds:s0', path)
        for name in ('state', 'regs', 'uevent', 'power/control'):
            self.assertIsNone(label('/devices/platform/q20-led/' + name), name)
        patches = os.path.join(ROOT, 'kernel', 'msm8960', 'patches')
        for patch in [name for name in os.listdir(patches) if name.startswith('0142-') and 'notification-LED' in name]:
            with open(os.path.join(patches, patch), encoding='utf-8') as source:
                driver = source.read()
            self.assertIn('platform_device_register_simple("q20-led", -1, NULL, 0)', driver)
            self.assertIn('led_classdev_register(&q20l_pdev->dev, ', driver)
            for name in group:
                self.assertIn('__ATTR(%s, S_IRUGO | S_IWUSR, ' % name, driver)

    def test_device_makefile(self):
        with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
            text = source.read()
        data = flavour.load()
        for name, entry in data['flavours'].items():
            with open(os.path.join(DEVICE, 'flavour', name + '.prop'), encoding='utf-8') as source:
                lines = [line.strip() for line in source if line.strip() and not line.startswith('#')]
            self.assertEqual(lines, ['%s=%s' % kv for kv in sorted(entry['image_properties'].items())])
        with open(os.path.join(DEVICE, 'BoardConfig.mk'), encoding='utf-8') as source:
            self.assertIn('TARGET_VENDOR_PROP += $(DEVICE_PATH)/flavour/$(or $(BB2DROID_FLAVOUR),dev).prop', source.read())
        self.assertIn('PRODUCT_DEFAULT_DEV_CERTIFICATE := $(BB2DROID_SIGNING_KEYS)/%s' % data['signing']['default_key'], text)
        self.assertRegex(text, r'ifeq \(\$\(BB2DROID_FLAVOUR\),dev\)\nDEVICE_PACKAGE_OVERLAYS \+= \$\(LOCAL_PATH\)/overlay-dev')
        # The audio HAL: CAF for dev by default, the stub for standard, which the definition fixes (the release
        # kernel has no sound card); the dev default is the only place caf is chosen.
        self.assertIn('ifeq ($(BB2DROID_FLAVOUR),dev)\nQ20_AUDIO_HAL ?= caf\nelse\nQ20_AUDIO_HAL ?= stub\nendif\n', text)
        self.assertEqual(data['flavours']['standard']['fixed_switches']['Q20_AUDIO_HAL'], 'stub')
        self.assertNotIn('Q20_AUDIO_HAL', data['flavours']['dev']['fixed_switches'])
        # The camera HAL: dev by default, none for standard, which the definition fixes (the release kernel has
        # neither the torch nor the capture driver); device.mk and BoardConfig.mk compute the same default.
        camera = 'ifeq ($(BB2DROID_FLAVOUR),dev)\nQ20_CAMERA_HAL ?= camera\nelse\nQ20_CAMERA_HAL ?= none\nendif\n'
        self.assertIn(camera, text)
        with open(os.path.join(DEVICE, 'BoardConfig.mk'), encoding='utf-8') as source:
            self.assertIn(camera, source.read())
        self.assertEqual(data['flavours']['standard']['fixed_switches']['Q20_CAMERA_HAL'], 'none')
        self.assertNotIn('Q20_CAMERA_HAL', data['flavours']['dev']['fixed_switches'])

    def test_optional_libraries_of_the_compiled_apps(self):
        # An app compiled in the image against an optional library that the image lacks loses its compiled
        # code at run time. Settings is the one app of the speed list that names optional libraries.
        with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
            text = re.sub(r'(?m)^#.*$', '', source.read())
        speed = re.search(r'PRODUCT_DEXPREOPT_SPEED_APPS \+= \\\n((?:.*\\\n)*.*)\n', text).group(1).replace('\\', '').split()
        self.assertIn('Settings', speed)
        self.assertIn('PRODUCT_PACKAGES += \\\n    androidx.window.extensions \\\n    androidx.window.sidecar\n', text)
        # The phone must name the jars as the build records them in Settings.odex: system_ext is a folder of
        # the system image (no partition of its own in BoardConfig.mk), and ART compares the paths as strings.
        with open(os.path.join(DEVICE, 'BoardConfig.mk'), encoding='utf-8') as source:
            self.assertNotIn('TARGET_COPY_OUT_SYSTEM_EXT', source.read())
        with open(os.path.join(ANDROID, 'patches', 'frameworks_base-q20-window-library-paths.patch'), encoding='utf-8') as source:
            patch = source.read()
        self.assertEqual(re.findall(r'^\+ +file="(\S+)"/>$', patch, re.M),
                         ['/system/system_ext/framework/androidx.window.extensions.jar',
                          '/system/system_ext/framework/androidx.window.sidecar.jar'])

    def test_lock_screen_overlay_is_dev_only(self):
        found = []
        for top, _, names in os.walk(DEVICE):
            for name in names:
                if name.endswith('.xml'):
                    with open(os.path.join(top, name), encoding='utf-8') as source:
                        if re.search(r'<bool name="config_disableLockscreenByDefault">', source.read()):
                            found.append(os.path.relpath(os.path.join(top, name), DEVICE))
        self.assertEqual(found, ['overlay-dev/frameworks/base/core/res/res/values/config.xml'])

    def test_run_script_mounts_where_the_definition_says(self):
        with open(os.path.join(ANDROID, 'build', 'run.sh'), encoding='utf-8') as source:
            found = re.search(r'^KEYS_IN_TREE=(\S+)$', source.read(), re.M)
        self.assertEqual(found.group(1), flavour.load()['signing']['folder_in_source_tree'])

    def test_shell_syntax(self):
        for name in ('build.sh', 'run.sh', 'export.sh', 'sync.sh'):
            done = subprocess.run(['bash', '-n', os.path.join(ANDROID, 'build', name)], stderr=subprocess.PIPE)
            self.assertEqual(done.returncode, 0, (name, done.stderr))



# ---------------------------------------------------------------- boot scripts on the computer

SHELLS = []
for _name in ('sh', 'dash', 'ksh', 'mksh', 'bash'):
    _path = shutil.which(_name)
    if _path and os.path.realpath(_path) not in [os.path.realpath(other) for other in SHELLS]:
        SHELLS.append(_path)
BOOT_SH = os.path.join(DEVICE, 'rootdir', 'bin', 'q20-boot.sh')
BT_ADDR_SH = os.path.join(DEVICE, 'bluetooth', 'q20-bt-addr.sh')
SLOTS = ('wifi-fw', 'wifi-cal', 'bt-patch', 'gpu-pm4p5')
SLOT_NAMES = {'wifi-fw': ('bcmdhd_sta.bin', 'bcmdhd_apsta.bin'), 'wifi-cal': ('nvram_net.txt',),
              'bt-patch': ('BCM4334B0.hcd',), 'gpu-pm4p5': ('a225p5_pm4.fw',)}
# Where a development image keeps its own copy (Q20_FIRMWARE_IN_IMAGE=true), relative to /vendor.
IMAGE_COPY = {'wifi-fw': 'etc/wifi/bcmdhd_sta.bin', 'wifi-cal': 'etc/wifi/nvram_net.txt',
              'bt-patch': 'firmware/BCM4334B0.hcd', 'gpu-pm4p5': 'firmware/a225p5_pm4.fw'}
TMPFS = '/mnt/vendor/q20-firmware'
# The area's last slot: the boot chooser's marker key (64 hex digits and a line end), which firmware-import leaves
# alone and marker-key-import takes.
KEY_SLOT = 'marker-key'


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def stand_in(slot, variant=''):
    """Made-up bytes in place of BB10's file of a slot (sizes of the order of the real ones)."""
    return noise('stand-in %s%s' % (slot, variant),
                 {'wifi-fw': 40000, 'wifi-cal': 1831, 'bt-patch': 5529, 'gpu-pm4p5': 9220}[slot])


def firmware_area(files, lines=None, first='bb2droid-firmware-area 1'):
    """MiB 1-3 of a card as installer/phone/firmware.sh composes them: a text header, each file at a 4 KiB boundary."""
    body, header, at = bytearray(3 << 20), [], 4096
    for slot in SLOTS + (KEY_SLOT,):
        if slot in files:
            body[at:at + len(files[slot])] = files[slot]
            header.append('%s %d %d %s' % (slot, at, len(files[slot]), sha256(files[slot])))
            at += -(-len(files[slot]) // 4096) * 4096
    text = '\n'.join([first] + (header if lines is None else lines) + ['end']) + '\n'
    body[:len(text)] = text.encode()
    return bytes(body)


def local_copy(script, root, paths, out):
    """The script with the device paths named in paths (one pass, longest first) moved under root."""
    with open(script, encoding='utf-8') as source:
        text = source.read()
    keys = sorted(paths, key=len, reverse=True)
    text = re.sub('|'.join(re.escape(key) for key in keys), lambda found: paths[found.group(0)], text)
    return write(out, text)


def tool(folder, name, body):
    path = write(os.path.join(folder, name), '#!/bin/sh\n' + body)
    os.chmod(path, 0o755)


class FirmwareImport(unittest.TestCase):
    """q20-boot.sh firmware-import: what lands in the tmpfs, the properties, the driver paths."""

    def phone(self, card=None, image=None, pins=None, tmpfs=True):
        root = scratch('fw-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        if card is not None:
            write(os.path.join(root, 'card.img'), bytes(1 << 20) + card)
        if pins is None:
            pins = ''.join('%s %s %d\n' % (slot, sha256(stand_in(slot)), len(stand_in(slot))) for slot in SLOTS)
        if pins is not False:
            write(os.path.join(root, 'vendor', 'etc', 'q20-firmware.txt'), '# pins\n' + pins)
        for slot, data in (image or {}).items():
            write(os.path.join(root, 'vendor', IMAGE_COPY[slot]), data)
        if tmpfs:
            os.makedirs(os.path.join(root, 'tmpfs'))
        for name, value in (('firmware_path', '/vendor/etc/wifi/bcmdhd_sta.bin'), ('nvram_path', '/vendor/etc/wifi/nvram_net.txt')):
            write(os.path.join(root, 'sys', name), value + '\n')
        tool(os.path.join(root, 'bin'), 'setprop', 'echo "$1=$2" >> %s/props\n' % root)
        if not shutil.which('sha256sum'):
            tool(os.path.join(root, 'bin'), 'sha256sum', 'shasum -a 256 "$@"\n')
        local_copy(BOOT_SH, root, {
            # each write to /dev/kmsg is a record of its own; to a file it has to append
            '/dev/block/mmcblk0': root + '/card.img', '> /dev/kmsg': '>> ' + root + '/kmsg',
            '/vendor/etc/q20-firmware.txt': root + '/vendor/etc/q20-firmware.txt', TMPFS: root + '/tmpfs',
            '/vendor/etc/wifi/': root + '/vendor/etc/wifi/', '/vendor/firmware/': root + '/vendor/firmware/',
            '/sys/module/bcmdhd/parameters': root + '/sys'}, os.path.join(root, 'q20-boot.sh'))
        return root

    def run_import(self, root, shell):
        for name in ('props', 'kmsg'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        done = subprocess.run([shell, os.path.join(root, 'q20-boot.sh'), 'firmware-import'], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        props, kmsg, placed = {}, '', {}
        if os.path.exists(os.path.join(root, 'props')):
            with open(os.path.join(root, 'props')) as source:
                props = dict(line.strip().split('=', 1) for line in source if line.strip())
        if os.path.exists(os.path.join(root, 'kmsg')):
            with open(os.path.join(root, 'kmsg')) as source:
                kmsg = source.read()
        if os.path.isdir(os.path.join(root, 'tmpfs')):
            for name in os.listdir(os.path.join(root, 'tmpfs')):
                with open(os.path.join(root, 'tmpfs', name), 'rb') as source:
                    placed[name] = (source.read(), os.stat(os.path.join(root, 'tmpfs', name)).st_mode & 0o777)
        return done.returncode, done.stdout.decode('utf-8', 'replace'), props, kmsg, placed

    def expect(self, root, states, files=None):
        """Every shell: exit 0, the property and kernel line of each slot, exactly the files of the slots that are
        ok (read-only, the given bytes), the driver paths pointing into the tmpfs."""
        for shell in SHELLS:
            for name in os.listdir(os.path.join(root, 'tmpfs')):
                os.remove(os.path.join(root, 'tmpfs', name))
            status, output, props, kmsg, placed = self.run_import(root, shell)
            where = '%s: %s' % (shell, output)
            self.assertEqual(status, 0, where)
            self.assertEqual(output, '', where)
            want_props, want_files = {}, {}
            for slot, state in zip(SLOTS, states):
                want_props['vendor.q20.firmware.' + slot.replace('-', '_')] = state
                self.assertIn('q20-firmware: %s %s\n' % (slot, state), kmsg, where)
                if state == 'ok':
                    for name in SLOT_NAMES[slot]:
                        want_files[name] = ((files or {}).get(slot, stand_in(slot)), 0o444)
            self.assertEqual(props, want_props, where)
            self.assertEqual(placed, want_files, where)
            for name, value in (('firmware_path', 'bcmdhd_sta.bin'), ('nvram_path', 'nvram_net.txt')):
                with open(os.path.join(root, 'sys', name)) as source:
                    self.assertEqual(source.read(), '%s/tmpfs/%s\n' % (root, value), (shell, name))
        return kmsg

    def all_files(self):
        return dict((slot, stand_in(slot)) for slot in SLOTS)

    def test_shells(self):
        self.assertTrue(SHELLS, 'no POSIX shell found')

    def test_good_area(self):
        kmsg = self.expect(self.phone(firmware_area(self.all_files())), ('ok', 'ok', 'ok', 'ok'))
        self.assertNotIn('no firmware area', kmsg)

    def test_an_area_with_the_marker_key(self):
        # The key's slot is not this step's: the four files as without it, and nothing of the key in the tmpfs
        # (expect() compares the whole folder) or in the kernel log.
        key = sha256(b'made-up marker key')
        files = dict(self.all_files(), **{KEY_SLOT: (key + '\n').encode()})
        kmsg = self.expect(self.phone(firmware_area(files)), ('ok', 'ok', 'ok', 'ok'))
        self.assertNotIn(key, kmsg)
        self.assertNotIn(KEY_SLOT, kmsg)
        # While the copy of the area exists it is for root alone.
        with open(BOOT_SH, encoding='utf-8') as source:
            self.assertIn('if ! (umask 077; dd if="$disk" of="$area" bs=1048576 skip=1 count=3 2>/dev/null) ||', source.read())

    def test_a_changed_byte(self):
        files = self.all_files()
        files['bt-patch'] = files['bt-patch'][:100] + bytes([files['bt-patch'][100] ^ 1]) + files['bt-patch'][101:]
        self.expect(self.phone(firmware_area(files)), ('ok', 'ok', 'differs', 'ok'))

    def test_gpu_microcode_alone_differs_or_is_absent(self):
        """The GPU slot is the last of the area: a changed byte in it, or no line for it, touches no other slot."""
        files = self.all_files()
        data = files['gpu-pm4p5']
        files['gpu-pm4p5'] = data[:9000] + bytes([data[9000] ^ 0x80]) + data[9001:]
        self.expect(self.phone(firmware_area(files)), ('ok', 'ok', 'ok', 'differs'))
        del files['gpu-pm4p5']
        self.expect(self.phone(firmware_area(files)), ('ok', 'ok', 'ok', 'absent'))

    def test_another_file_of_the_right_size_or_a_longer_one(self):
        files = self.all_files()
        files['wifi-cal'] = stand_in('wifi-cal', ' other variant')
        files['wifi-fw'] = files['wifi-fw'] + b'\0'
        self.expect(self.phone(firmware_area(files)), ('differs', 'differs', 'ok', 'ok'))

    def test_no_area(self):
        for card in (bytes(3 << 20), firmware_area(self.all_files(), first='bb2droid-firmware-area 2'), None):
            kmsg = self.expect(self.phone(card), ('absent', 'absent', 'absent', 'absent'))
            self.assertIn('no firmware area on the card', kmsg)

    def test_slot_not_in_the_header(self):
        files = self.all_files()
        del files['wifi-cal']
        self.expect(self.phone(firmware_area(files)), ('ok', 'absent', 'ok', 'ok'))

    def test_bad_header_lines(self):
        data = stand_in('bt-patch')
        good = 'bt-patch 4096 %d %s' % (len(data), sha256(data))
        for line, state in (('bt-patch 4100 %d %s' % (len(data), sha256(data)), 'differs'),       # not on a 4 KiB boundary
                            ('bt-patch 3141632 %d %s' % (len(data), sha256(data)), 'differs'),    # past the end of the area
                            ('bt-patch 4096 3145728 %s' % sha256(data), 'differs'),               # larger than the area
                            ('bt-patch 04096 %d %s' % (len(data), sha256(data)), 'absent'),       # leading zero
                            ('bt-patch 4096 %d %s' % (len(data), sha256(data)[:63]), 'absent'),   # short hash
                            ('bt-patch 4096 -1 %s' % sha256(data), 'absent'),
                            (good.replace('bt-patch', 'bt-patch2'), 'absent')):
            card = bytearray(firmware_area({}, lines=[line]))
            card[4096:4096 + len(data)] = data
            self.expect(self.phone(bytes(card)), ('absent', 'absent', state, 'absent'))
        card = bytearray(firmware_area({}, lines=[good]))
        card[4096:4096 + len(data)] = data
        self.expect(self.phone(bytes(card)), ('absent', 'absent', 'ok', 'absent'))

    def test_copies_of_a_development_image(self):
        files = self.all_files()
        self.expect(self.phone(bytes(3 << 20), image=files), ('ok', 'ok', 'ok', 'ok'))
        # The card wins over the image; an image copy that differs is not taken.
        image = dict(files, **{'wifi-cal': stand_in('wifi-cal', ' changed'), 'gpu-pm4p5': stand_in('gpu-pm4p5', ' changed')})
        self.expect(self.phone(firmware_area({'wifi-fw': files['wifi-fw']}), image=image),
                    ('ok', 'differs', 'ok', 'differs'))

    def test_a_second_pinned_variant(self):
        other = stand_in('wifi-cal', ' second variant')
        pins = ''.join('%s %s %d\n' % (slot, sha256(stand_in(slot)), len(stand_in(slot))) for slot in SLOTS)
        pins += 'wifi-cal %s %d\n' % (sha256(other), len(other))
        files = dict(self.all_files(), **{'wifi-cal': other})
        self.expect(self.phone(firmware_area(files), pins=pins), ('ok', 'ok', 'ok', 'ok'), files)

    def test_a_copy_that_fails_leaves_no_name_of_its_slot(self):
        root = self.phone(firmware_area(self.all_files()))
        # The second name of the Wi-Fi firmware cannot be written (a cp that fails for it, the same for root).
        tool(os.path.join(root, 'bin'), 'cp', 'case "$2" in *bcmdhd_apsta.bin) exit 1 ;; esac\nexec %s "$@"\n'
             % shutil.which('cp'))
        for shell in SHELLS:
            for name in os.listdir(os.path.join(root, 'tmpfs')):
                os.remove(os.path.join(root, 'tmpfs', name))
            status, output, props, kmsg, placed = self.run_import(root, shell)
            self.assertEqual(status, 0, (shell, output))
            self.assertEqual(props['vendor.q20.firmware.wifi_fw'], 'differs', shell)
            self.assertEqual(sorted(placed), ['BCM4334B0.hcd', 'a225p5_pm4.fw', 'nvram_net.txt'], shell)
            self.assertFalse(os.path.lexists(os.path.join(root, 'tmpfs', 'bcmdhd_apsta.bin')), shell)

    def test_missing_pieces(self):
        for arguments, why in (({'pins': False}, 'no %s/vendor/etc/q20-firmware.txt'), ({'tmpfs': False}, 'no %s/tmpfs')):
            root = self.phone(firmware_area(self.all_files()), **arguments)
            for shell in SHELLS:
                status, output, props, kmsg, placed = self.run_import(root, shell)
                self.assertEqual(status, 1, shell)
                self.assertEqual((props, placed), ({}, {}), shell)
                self.assertIn(why % root, kmsg, shell)

    def test_the_lists_of_the_device_tree(self):
        """wifi/q20-firmware.txt: one known file per slot, the same hashes as the lists of the files a development
        image may carry (wifi/proprietary-files-wifi.txt; for the GPU microcode graphics/proprietary-files-graphics.txt,
        and kernel/msm8960/gpu-fw.sha256 does not list it: it is never built into the kernel)."""
        with open(os.path.join(DEVICE, 'wifi', 'q20-firmware.txt'), encoding='utf-8') as source:
            pins = [line.split() for line in source if line.strip() and not line.startswith('#')]
        image = {}
        for path in (os.path.join(DEVICE, 'wifi', 'proprietary-files-wifi.txt'),
                     os.path.join(os.path.dirname(DEVICE), 'graphics', 'proprietary-files-graphics.txt')):
            with open(path, encoding='utf-8') as source:
                image.update(line.strip().split('|') for line in source if '|' in line and not line.startswith('#'))
        self.assertEqual(sorted(set(slot for slot, _, _ in pins)), sorted(SLOTS))
        for slot, digest, size in pins:
            self.assertRegex(digest, r'\A[0-9a-f]{64}\Z')
            self.assertRegex(size, r'\A[1-9][0-9]{0,6}\Z')
            listed = 'etc/firmware/a225p5_pm4.fw' if slot == 'gpu-pm4p5' else 'vendor/' + IMAGE_COPY[slot]
            self.assertEqual(image[listed], digest, slot)
        with open(os.path.join(ROOT, 'kernel', 'msm8960', 'gpu-fw.sha256'), encoding='utf-8') as source:
            built_in = source.read()
        self.assertIn('  a225_pm4.fw\n', built_in)
        self.assertNotIn('a225p5_pm4.fw', built_in)
        self.assertNotIn(dict((slot, digest) for slot, digest, _ in pins)['gpu-pm4p5'], built_in)


P4_SECTORS = 2048
FOOTER = 16384


def ext4_head(blocks, log_block_size=2, incompat=0x2c2, blocks_hi=0):
    """The first 4 KiB of a partition with an ext4 superblock: only the fields q20-boot.sh reads (the block
    count, the block size, the magic, the incompatible features, the high half of the count)."""
    superblock = bytearray(1024)
    superblock[0x04:0x08] = struct.pack('<I', blocks)
    superblock[0x18:0x1c] = struct.pack('<I', log_block_size)
    superblock[0x38:0x3a] = b'\x53\xef'
    superblock[0x60:0x64] = struct.pack('<I', incompat)
    superblock[0x150:0x154] = struct.pack('<I', blocks_hi)
    return bytes(1024) + bytes(superblock) + bytes(2048)


def crypto_footer(magic=0xD0B5B1C4, major=1, minor=3):
    """The start of vold's crypt_mnt_ftr (magic, major and minor version, little-endian), then made-up bytes."""
    return struct.pack('<IHH', magic, major, minor) + noise('footer', 200)


def partition(head=b'', footer=b'', sectors=P4_SECTORS, fill=False):
    """A partition image: head at its start, footer 16 KiB before its end, zeros or made-up bytes between."""
    body = bytearray(noise('ciphertext', sectors * 512) if fill else bytes(sectors * 512))
    body[:len(head)] = head
    if footer:
        body[len(body) - FOOTER:len(body) - FOOTER + len(footer)] = footer
    return bytes(body)


class UserData(unittest.TestCase):
    """q20-boot.sh data-prep, data-fstab and data-check against partition images made here: the size given to
    mke2fs, which fstab the late mount_all gets, and that a partition with a crypto footer never gets the tmpfs
    fallback. mke2fs, e2fsdroid, mount, restorecon, setprop and getprop are stand-ins that record their arguments."""

    def phone(self, image=None, size='image', mounts='', props='', failing=()):
        root = scratch('data-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        if image is not None:
            write(os.path.join(root, 'p4.img'), image)
        if size == 'image' and image is not None:
            size = '%d\n' % (len(image) // 512)
        if size not in (None, 'image'):
            write(os.path.join(root, 'size'), size)
        write(os.path.join(root, 'mounts'), mounts.replace('P4', os.path.join(root, 'p4.img')))
        write(os.path.join(root, 'props'), props)
        # failing=('data_ram',): a property service that refuses the request for the tmpfs
        refused = '[ "$1" = vendor.q20.data_ram ] && exit 1\n' if 'data_ram' in failing else ''
        tool(os.path.join(root, 'bin'), 'setprop', refused + 'echo "$1=$2" >> %s/props\n' % root)
        tool(os.path.join(root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props | tail -n 1\n' % root)
        for name in ('mke2fs', 'e2fsdroid', 'mount', 'restorecon'):
            tool(os.path.join(root, 'bin'), name, 'echo "%s $*" >> %s/calls\nexit %d\n' % (name, root, name in failing))
        local_copy(BOOT_SH, root, {
            '/dev/block/mmcblk0p4': root + '/p4.img', '/sys/class/block/mmcblk0p4/size': root + '/size',
            '> /dev/kmsg': '>> ' + root + '/kmsg', '/proc/mounts': root + '/mounts',
            '/system/bin/mke2fs': root + '/bin/mke2fs', '/system/bin/e2fsdroid': root + '/bin/e2fsdroid',
            # the stand-in for the block device is a file
            '[ -b "$dev" ]': '[ -f "$dev" ]', '[ ! -b "$Q20_DATA_DEV" ]': '[ ! -f "$Q20_DATA_DEV" ]'},
            os.path.join(root, 'q20-boot.sh'))
        with open(os.path.join(root, 'q20-boot.sh'), encoding='utf-8') as source:
            self.assertNotIn('-b "$', source.read())
        return root

    def read(self, root, name, binary=False):
        path = os.path.join(root, name)
        if not os.path.exists(path):
            return b'' if binary else ''
        with open(path, 'rb') as source:
            data = source.read()
        return data if binary else data.decode()

    def role(self, root, shell, role, image=None, props=''):
        """One run from the same start: the image, the properties, no calls and no kernel lines."""
        for name in ('calls', 'kmsg'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        write(os.path.join(root, 'props'), props)
        if image is not None:
            write(os.path.join(root, 'p4.img'), image)
        done = subprocess.run([shell, os.path.join(root, 'q20-boot.sh'), role], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        where = '%s %s: %s' % (shell, role, done.stdout.decode('utf-8', 'replace'))
        self.assertEqual(done.stdout, b'', where)
        after = self.read(root, 'props')
        self.assertTrue(after.startswith(props), where)
        set_now = after[len(props):].splitlines()
        self.assertEqual(len(set_now), len(set(set_now)), where)
        return done.returncode, self.read(root, 'calls').splitlines(), dict(line.split('=', 1) for line in set_now), \
            self.read(root, 'kmsg'), where

    # ---- data-prep

    def test_prep_formats_a_blank_partition_with_room_for_the_footer(self):
        for sectors in (P4_SECTORS, P4_SECTORS + 5, 2 * P4_SECTORS + 7):
            # A footer of an earlier use is in the image: it is zeroed, and nothing else is written.
            image = partition(footer=crypto_footer(), sectors=sectors)
            root = self.phone(image)
            blocks = (sectors * 512 - FOOTER) // 4096
            for shell in SHELLS:
                status, calls, props, kmsg, where = self.role(root, shell, 'data-prep', image)
                self.assertEqual(status, 0, where)
                self.assertEqual(calls, ['mke2fs -t ext4 -b 4096 -E nodiscard %s/p4.img %d' % (root, blocks),
                                         'e2fsdroid -e -a /data %s/p4.img' % root], where)
                self.assertEqual(self.read(root, 'p4.img', True), bytes(sectors * 512), where)
                self.assertEqual(props, {}, where)
                self.assertIn('%d blocks of 4 KiB (16 KiB left for a crypto footer)' % blocks, kmsg, where)
                self.assertLessEqual(blocks * 4096 + FOOTER, sectors * 512)
                self.assertGreater((blocks + 1) * 4096 + FOOTER, sectors * 512)

    def test_prep_leaves_a_partition_that_is_not_blank(self):
        full = P4_SECTORS // 8
        for image in (partition(ext4_head(full)), partition(ext4_head(full - 4)),
                      partition(noise('head', 4096), crypto_footer(), fill=True),
                      partition(bytes(4095) + b'\x01'), partition(b'\x01')):
            root = self.phone(image)
            for shell in SHELLS:
                status, calls, props, kmsg, where = self.role(root, shell, 'data-prep')
                self.assertEqual((status, calls, props, kmsg), (0, [], {}, ''), where)
                self.assertEqual(self.read(root, 'p4.img', True), image, where)

    def test_prep_without_a_usable_size_formats_as_before(self):
        image = partition(footer=crypto_footer())
        for size in (None, '', 'x\n', '0\n', '64\n', '2140000000\n', '4294967296\n', '08192\n'):
            root = self.phone(image, size=size)
            for shell in SHELLS:
                status, calls, _, kmsg, where = self.role(root, shell, 'data-prep', image)
                self.assertEqual(status, 0, where)
                self.assertEqual(calls, ['mke2fs -t ext4 -b 4096 -E nodiscard %s/p4.img' % root,
                                         'e2fsdroid -e -a /data %s/p4.img' % root], where)
                self.assertEqual(self.read(root, 'p4.img', True), image, where)
                self.assertIn('no room for a crypto footer', kmsg, where)

    def test_prep_failures(self):
        root = self.phone(partition(), failing=('mke2fs',))
        for shell in SHELLS:
            status, calls, _, kmsg, where = self.role(root, shell, 'data-prep')
            self.assertEqual(status, 1, where)
            self.assertEqual(len(calls), 1, where)
            self.assertIn('q20-data-prep: mke2fs failed\n', kmsg, where)
        root = self.phone(None)
        for shell in SHELLS:
            status, calls, props, kmsg, where = self.role(root, shell, 'data-prep')
            self.assertEqual((status, calls, props, kmsg), (0, [], {}, ''), where)

    # ---- data-fstab

    def fstab(self, image, want, size='image'):
        root = self.phone(image, size=size)
        for shell in SHELLS:
            status, calls, props, kmsg, where = self.role(root, shell, 'data-fstab')
            self.assertEqual(status, 0, where)
            self.assertEqual(calls, [], where)
            self.assertEqual(props, {'vendor.q20.data_fstab': want}, where)
            self.assertIn('q20-data-fstab: %s (' % want, kmsg, where)
            if image is not None:
                self.assertEqual(self.read(root, 'p4.img', True), image, where)

    def test_fstab_of_a_file_system_that_fills_the_partition(self):
        """Every install made before data-prep left the room: the fstab without the flag, as before."""
        full = P4_SECTORS // 8
        for blocks in (full, full - 1, full - 3):
            self.fstab(partition(ext4_head(blocks)), 'fstab.classic.plain')
        self.fstab(partition(ext4_head(full * 4, log_block_size=0)), 'fstab.classic.plain')
        self.fstab(partition(ext4_head(full * 4 - 15, log_block_size=0)), 'fstab.classic.plain')

    def test_fstab_of_a_file_system_with_room(self):
        full = P4_SECTORS // 8
        for blocks in (full - 4, full - 5, 1):
            self.fstab(partition(ext4_head(blocks)), 'fstab.classic')
        self.fstab(partition(ext4_head(full * 4 - 16, log_block_size=0)), 'fstab.classic')
        self.fstab(partition(ext4_head(full * 2 - 8, log_block_size=1)), 'fstab.classic')
        # the 64bit feature: the high half of the count is read
        self.fstab(partition(ext4_head(full - 4, incompat=0x2c2 | 0x80)), 'fstab.classic')
        self.fstab(partition(ext4_head(full - 4, incompat=0x2c2 | 0x80, blocks_hi=1)), 'fstab.classic.plain')
        # a partition whose size is not a multiple of 4 KiB
        self.fstab(partition(ext4_head(full - 3), sectors=P4_SECTORS + 8), 'fstab.classic')
        self.fstab(partition(ext4_head(full - 3), sectors=P4_SECTORS + 7), 'fstab.classic.plain')

    def test_fstab_with_a_crypto_footer_or_a_blank_partition(self):
        self.fstab(partition(noise('head', 4096), crypto_footer(), fill=True), 'fstab.classic')
        self.fstab(partition(noise('head', 4096), crypto_footer(minor=0), fill=True), 'fstab.classic')
        # the footer of an encryption that was asked for and has not run yet: the file system is still plain
        self.fstab(partition(ext4_head(P4_SECTORS // 8 - 4), crypto_footer()), 'fstab.classic')
        self.fstab(partition(), 'fstab.classic')
        self.fstab(partition(footer=b'\x01'), 'fstab.classic')

    def test_fstab_of_anything_else(self):
        self.fstab(partition(noise('head', 4096), fill=True), 'fstab.classic.plain')
        self.fstab(partition(noise('head', 4096), crypto_footer(magic=0xD0B5B1C5), fill=True), 'fstab.classic.plain')
        self.fstab(partition(noise('head', 4096), crypto_footer(major=2), fill=True), 'fstab.classic.plain')
        self.fstab(partition(noise('head', 4096), bytes(8) + crypto_footer(), fill=True), 'fstab.classic.plain')
        head = bytearray(ext4_head(P4_SECTORS // 8 - 4))
        for change in ((0x438, b'\x53\xee'), (0x418, b'\x03'), (0x404, struct.pack('<I', 0)),
                       (0x404, struct.pack('<I', 0x80000000)), (0x404, struct.pack('<I', 0xffffffff))):
            damaged = bytearray(head)
            damaged[change[0]:change[0] + len(change[1])] = change[1]
            self.fstab(partition(bytes(damaged)), 'fstab.classic.plain')
        self.fstab(None, 'fstab.classic.plain')
        # Without a usable size neither the footer nor the room can be told. (A blank partition still gets
        # the flag: fs_mgr formats it.)
        for size in (None, 'x\n', '2140000000\n'):
            self.fstab(partition(ext4_head(P4_SECTORS // 8 - 4), crypto_footer()), 'fstab.classic.plain', size=size)
            self.fstab(partition(), 'fstab.classic', size=size)

    # ---- data-check

    def check(self, image, mounts, props, want_status, want_props, asked, size='image', failing=()):
        """asked: the step asks init for the tmpfs (vendor.q20.data_ram=/data). It never mounts and never
        relabels itself: init's next command does (init.classic.rc), so no stand-in is ever called."""
        root = self.phone(image, size=size, mounts=mounts, failing=failing)
        if asked and 'data_ram' not in failing:
            want_props = dict(want_props, **{'vendor.q20.data_ram': '/data'})
        for shell in SHELLS:
            status, calls, set_props, kmsg, where = self.role(root, shell, 'data-check', props=props)
            self.assertEqual(status, want_status, where)
            self.assertEqual(set_props, want_props, where)
            self.assertEqual(calls, [], where)
            self.assertEqual('fallback asked of init (vendor.q20.data_ram=/data)' in kmsg,
                             asked and 'data_ram' not in failing, where)
            self.assertIn('q20-data-check: ', kmsg, where)
            if image is not None:
                self.assertEqual(self.read(root, 'p4.img', True), image, where)
        return kmsg

    def test_check_card_mounted(self):
        plain = partition(ext4_head(P4_SECTORS // 8))
        for state in ('unsupported', 'unencrypted'):
            self.check(plain, 'tmpfs /dev tmpfs rw 0 0\nP4 /data ext4 rw,nosuid,nodev,noatime 0 0\n',
                       'ro.crypto.state=%s\n' % state, 0, {'vendor.q20.data_state': 'sd'}, False)
        # A footer that is there while the plain file system mounts changes nothing.
        self.check(partition(ext4_head(P4_SECTORS // 8 - 4), crypto_footer()), 'P4 /data ext4 rw,noatime 0 0\n',
                   'ro.crypto.state=unencrypted\n', 0, {'vendor.q20.data_state': 'sd'}, False)

    def test_check_decrypted_device_mounted(self):
        encrypted = partition(noise('head', 4096), crypto_footer(), fill=True)
        for name in ('dm-0', 'dm-12'):
            kmsg = self.check(encrypted, 'tmpfs /data tmpfs rw 0 0\n/dev/block/%s /data ext4 rw,noatime 0 0\n' % name,
                              'ro.crypto.state=encrypted\nvendor.q20.data_state=encrypted-pending\n', 0,
                              {'vendor.q20.data_state': 'sd-encrypted'}, False)
            self.assertIn('/data = /dev/block/%s ext4 rw (dm-crypt over ' % name, kmsg)

    def test_check_never_covers_an_encrypted_partition(self):
        encrypted = partition(noise('head', 4096), crypto_footer(), fill=True)
        pending = {'vendor.q20.data_state': 'encrypted-pending'}
        # the tmpfs of fs_mgr or vold is on /data while vold maps the device or waits for the password
        self.check(encrypted, 'tmpfs /data tmpfs rw,nosuid,nodev,noexec,noatime,size=524288k 0 0\n',
                   'ro.crypto.state=encrypted\nro.crypto.type=block\n', 0, pending, False)
        # nothing on /data and no state: the boot that encrypts (fs_mgr unmounted /data for vold), or a mount
        # error on a partition that has a footer
        self.check(encrypted, '', '', 0, pending, False)
        self.check(partition(ext4_head(P4_SECTORS // 8 - 4), crypto_footer()), '', '', 0, pending, False)
        # The second run, which vold's request for post-fs-data starts, while the tmpfs is still there (the
        # boot that encrypts): the value is not written again, so the init action is not woken again.
        self.check(encrypted, 'tmpfs /data tmpfs rw,noexec 0 0\n',
                   'ro.crypto.state=encrypted\nvendor.q20.data_state=encrypted-pending\n', 0, {}, False)
        # mounted read-only, a dm device mounted read-only, another device on /data
        for mounts in ('P4 /data ext4 ro,noatime 0 0\n', '/dev/block/dm-0 /data ext4 ro,noatime 0 0\n',
                       '/dev/block/loop0 /data ext4 rw 0 0\n'):
            self.check(encrypted, mounts, 'ro.crypto.state=unsupported\n', 0, pending, False)

    def test_check_taken_for_encrypted_without_a_footer(self):
        kmsg = self.check(partition(ext4_head(P4_SECTORS // 8 - 4)), 'tmpfs /data tmpfs rw,noexec 0 0\n',
                          'ro.crypto.state=encrypted\nro.crypto.type=block\n', 1,
                          {'vendor.q20.data_state': 'encrypted-no-footer'}, False)
        self.assertIn('no fallback is possible in this boot', kmsg)

    def test_check_falls_back_to_tmpfs_without_a_footer(self):
        """The cases the fallback exists for, unchanged: no card mount, and no crypto footer on the partition."""
        full = partition(ext4_head(P4_SECTORS // 8))
        trigger = {'ro.crypto.state': 'unsupported', 'vendor.q20.data_state': 'ram-fallback-trigger'}
        for image, size in ((full, 'image'), (partition(noise('head', 4096), fill=True), 'image'), (None, None),
                            (partition(noise('head', 4096), crypto_footer(magic=1), fill=True), 'image'),
                            (full, None)):
            for mounts in ('', 'P4 /data ext4 ro,noatime 0 0\n', 'tmpfs /dev tmpfs rw 0 0\n'):
                self.check(image, mounts, '', 0, trigger, True, size=size)
                self.check(image, mounts, 'ro.crypto.state=unsupported\n', 0, {'vendor.q20.data_state': 'ram-fallback'},
                           True, size=size)
        # The request is refused (a policy without the rule for the property): status 1, and neither
        # ro.crypto.state nor a state that would let init go on as if /data were there.
        kmsg = self.check(full, '', '', 1, {}, True, failing=('data_ram',))
        self.assertIn('could not ask init for the tmpfs', kmsg)


# The stand-in for the kernel behind the made-up /proc/q20_gpu: the script's "echo rate <MHz> >" is a pipe
# into this. It takes the rows up to the number in the file "top" and rewrites the file as the kernel's
# "switch:" line would read; the word in the file "kernel" makes it fail in one of two other ways.
GPU_KERNEL = r"""
read -r word mhz
echo "write $word $mhz" >> ROOT/journal
[ "$word" = rate ] || exit 1
case $mhz in
128) hz=128000000 ;; 192) hz=192000000 ;; 200) hz=200000000 ;; 228) hz=228571428 ;;
266) hz=266666666 ;; 320) hz=320000000 ;; 400) hz=400000000 ;;
*) exit 1 ;;
esac
case $(cat ROOT/kernel 2>/dev/null) in
deaf) exit 0 ;;
esac
if [ "$mhz" -gt "$(cat ROOT/top)" ]; then
	sed -i.bak "s/last_mhz=[0-9]* last_rc=[-0-9]*/last_mhz=$mhz last_rc=-1/" ROOT/q20_gpu
	exit 1
fi
printf 'mode: kgsl\nrate: q20_gpu_mhz=192, gfx3d_clk is programmed for 192000000 Hz (as asked); refused: nothing\nswitch: bank=1 hz=%s done=1 same=0 refused=0 failed=0 busy=0 last_mhz=%s last_rc=0 last: ok: bank switched, hz=7 last_rc=5 in 14 us\nbus: stock_khz=128000 fabric_khz=222000 (enough): hz=1 last_rc=9\n' "$hz" "$mhz" > ROOT/q20_gpu
"""


class GpuRate(unittest.TestCase):
    """q20-boot.sh gpu-rate: the rate of persist.vendor.q20.gpu_mhz written to /proc/q20_gpu, and the mark
    persist.vendor.q20.gpu_mhz_trying that keeps a rate the phone did not survive from being written again.
    The journal has every setprop, every write to the node and every sleep, in order."""
    WANT, MARK = 'persist.vendor.q20.gpu_mhz', 'persist.vendor.q20.gpu_mhz_trying'
    HZ = {192: 192000000, 228: 228571428, 266: 266666666}

    def phone(self, switch=True, top=400):
        root = scratch('gpu-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        tool(os.path.join(root, 'bin'), 'setprop',
             'echo "set $1=$2" >> %(r)s/journal\n[ -e %(r)s/readonly ] || echo "$1=$2" >> %(r)s/props\n' % {'r': root})
        tool(os.path.join(root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props 2>/dev/null | tail -n 1\n' % root)
        # sleep returns at once; the file "on_sleep" is run with the number of sleeps so far in n
        tool(os.path.join(root, 'bin'), 'sleep',
             'echo "sleep $*" >> %(r)s/journal\nn=$(grep -c "^sleep " %(r)s/journal)\n'
             '[ ! -e %(r)s/on_sleep ] || . %(r)s/on_sleep\n' % {'r': root})
        tool(os.path.join(root, 'bin'), 'q20-gpu-kernel', GPU_KERNEL.replace('ROOT', root))
        write(os.path.join(root, 'top'), '%d\n' % top)
        self.clock(root, 192, switch)
        write(os.path.join(root, 'snapshot'), '0\n')
        local_copy(BOOT_SH, root, {
            '> /proc/q20_gpu': '| ' + root + '/bin/q20-gpu-kernel', '/proc/q20_gpu': root + '/q20_gpu',
            '/sys/devices/platform/kgsl-3d0.0/kgsl/kgsl-3d0/snapshot/timestamp': root + '/snapshot',
            '> /dev/kmsg': '>> ' + root + '/kmsg',
            # by its path: sleep is built into some shells (ksh93), which would really wait
            'sleep $GPU_RATE_STEP': root + '/bin/sleep $GPU_RATE_STEP'}, os.path.join(root, 'q20-boot.sh'))
        return root

    def clock(self, root, mhz, switch=True):
        """/proc/q20_gpu as after a boot at this rate; without the "switch:" line it is the release kernel's."""
        text = 'mode: kgsl\nrate: q20_gpu_mhz=%d, gfx3d_clk is programmed for %d Hz (as asked); refused: nothing\n' % (
            mhz, self.HZ[mhz])
        if switch:
            text += ('switch: bank=0 hz=%d done=0 same=0 refused=0 failed=0 busy=0 last_mhz=0 last_rc=0 last: none yet\n'
                     'bank0: in use, source PLL8, N-M field 0xe, MD0 0x1d, mode 2, counter on, reset 0: %d Hz\n'
                     % (self.HZ[mhz], self.HZ[mhz]))
        write(os.path.join(root, 'q20_gpu'), text + 'state: idle, last step register rc 0, aborts 0\n')

    def text(self, root, name):
        path = os.path.join(root, name)
        if not os.path.exists(path):
            return ''
        with open(path, encoding='utf-8') as source:
            return source.read()

    def boot(self, root, shell, props, expect_rc=0):
        """One start of the helper with these persistent properties. Returns (journal lines, the properties
        as they are afterwards, kernel log lines, the rate of the "switch:" line)."""
        for name in ('journal', 'kmsg'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        write(os.path.join(root, 'props'), ''.join('%s=%s\n' % item for item in props.items()))
        done = subprocess.run([shell, os.path.join(root, 'q20-boot.sh'), 'gpu-rate'], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        where = '%s: %s' % (shell, done.stdout.decode('utf-8', 'replace'))
        self.assertEqual(done.returncode, expect_rc, where)
        if expect_rc == 0:
            self.assertEqual(done.stdout, b'', where)
        after = dict(line.split('=', 1) for line in self.text(root, 'props').splitlines())
        kmsg = self.text(root, 'kmsg').splitlines()
        self.assertTrue(all(line.startswith('q20-gpu-rate: ') for line in kmsg), kmsg)
        found = re.search(r'^switch: bank=\d hz=(\d+) ', self.text(root, 'q20_gpu'), re.M)
        return self.text(root, 'journal').splitlines(), after, kmsg, int(found.group(1)) // 1000000 if found else None

    def every_shell(self, **phone):
        """(shell, a new made-up phone) for every shell found."""
        return [(shell, self.phone(**phone)) for shell in SHELLS]

    def test_shells(self):
        self.assertTrue(SHELLS)

    def test_no_request(self):
        for shell, root in self.every_shell():
            self.assertEqual(self.boot(root, shell, {}), ([], {}, [], 192))
            # a request taken back earlier
            self.assertEqual(self.boot(root, shell, {self.WANT: '', self.MARK: ''}),
                             ([], {self.WANT: '', self.MARK: ''}, [], 192))

    def test_a_rate_that_holds(self):
        for shell, root in self.every_shell():
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            # the mark before the write, 120 seconds in steps of ten, the mark cleared last
            self.assertEqual(journal, ['set %s=266' % self.MARK, 'write rate 266'] + ['sleep 2'] * 60
                             + ['set %s=' % self.MARK])
            self.assertEqual((props, mhz), ({self.WANT: '266', self.MARK: ''}, 266))
            self.assertEqual(len(kmsg), 2, kmsg)
            self.assertIn('trying 266 MHz (was 192 MHz)', kmsg[0])
            self.assertIn('266 MHz ran 120 s: kept', kmsg[1])
            # started again in the same boot (a framework restart sets sys.boot_completed again): nothing to do
            journal, props, kmsg, mhz = self.boot(root, shell, props)
            self.assertEqual((journal, props, mhz), ([], {self.WANT: '266', self.MARK: ''}, 266))
            self.assertEqual(kmsg, ['q20-gpu-rate: the clock already runs at 266 MHz: nothing written'])
            # the next boot: the kernel starts at the bundle's rate and the request is tried again
            self.clock(root, 192)
            journal, props, kmsg, mhz = self.boot(root, shell, props)
            self.assertEqual(journal[:2], ['set %s=266' % self.MARK, 'write rate 266'])
            self.assertEqual((props, mhz), ({self.WANT: '266', self.MARK: ''}, 266))

    def test_a_228_mhz_row(self):
        # 228.571 MHz reads as 228
        for shell, root in self.every_shell():
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '228'})
            self.assertEqual((props, mhz, len(journal)), ({self.WANT: '228', self.MARK: ''}, 228, 63))

    def test_the_phone_dies_during_the_try(self):
        for shell, root in self.every_shell():
            # the third sleep never returns: the helper is killed as a hang or a restart would end it
            write(os.path.join(root, 'on_sleep'), '[ "$n" -lt 3 ] || kill -9 $PPID\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '320'}, expect_rc=-9)
            self.assertEqual(journal, ['set %s=320' % self.MARK, 'write rate 320'] + ['sleep 2'] * 3)
            self.assertEqual(props, {self.WANT: '320', self.MARK: '320'})
            # the boot after it: nothing is written, the request is gone, one line
            os.remove(os.path.join(root, 'on_sleep'))
            self.clock(root, 192)
            journal, props, kmsg, mhz = self.boot(root, shell, props)
            self.assertEqual(journal, ['set %s=' % self.WANT, 'set %s=' % self.MARK])
            self.assertEqual((props, mhz), ({self.WANT: '', self.MARK: ''}, 192))
            self.assertEqual(len(kmsg), 1, kmsg)
            self.assertIn('the try of 320 MHz did not finish', kmsg[0])
            self.assertIn('persist.vendor.q20.gpu_mhz cleared', kmsg[0])
            # and the boot after that one is quiet
            self.assertEqual(self.boot(root, shell, props), ([], props, [], 192))

    def test_a_mark_without_a_request(self):
        # the request was taken back during a try that the phone did not survive
        for shell, root in self.every_shell():
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '', self.MARK: '400'})
            self.assertEqual((props, mhz, len(kmsg)), ({self.WANT: '', self.MARK: ''}, 192, 1))
            self.assertFalse([line for line in journal if line.startswith('write')])

    def test_a_kernel_without_the_switch(self):
        for shell, root in self.every_shell(switch=False):
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual((journal, props), ([], {self.WANT: '266'}))
            self.assertEqual(kmsg, ['q20-gpu-rate: no rate switch in /proc/q20_gpu (not the test kernel): '
                                    'persist.vendor.q20.gpu_mhz=266 not applied'.replace('/proc/q20_gpu', root + '/q20_gpu')])
            # no file at all
            os.remove(os.path.join(root, 'q20_gpu'))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual((journal, props, len(kmsg)), ([], {self.WANT: '266'}, 1))

    def test_a_rate_the_kernel_refuses(self):
        for shell, root in self.every_shell(top=228):
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual(journal, ['set %s=266' % self.MARK, 'write rate 266', 'set %s=' % self.WANT,
                                       'set %s=' % self.MARK])
            self.assertEqual((props, mhz), ({self.WANT: '', self.MARK: ''}, 192))
            self.assertEqual(len(kmsg), 1, kmsg)
            self.assertIn('the kernel did not take 266 MHz (write status 1, last_rc=-1, the clock runs at 192 MHz)', kmsg[0])
            # a write that succeeds and changes nothing
            write(os.path.join(root, 'kernel'), 'deaf\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '200'})
            self.assertEqual((props, mhz, len(kmsg)), ({self.WANT: '', self.MARK: ''}, 192, 1))
            self.assertIn('write status 0', kmsg[0])
            self.assertFalse([line for line in journal if line.startswith('sleep')])

    def test_values_that_are_no_rate(self):
        for shell, root in self.every_shell():
            # also numbers that are no row of the kernel's table, and 128, a row no request may name
            for value in ('fast', '266MHz', '0266', '12345', '-1', '2 66', '0', '250', '128', '999', '192 200'):
                journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: value})
                self.assertEqual(journal, ['set %s=' % self.WANT], value)
                self.assertEqual((props, mhz), ({self.WANT: ''}, 192), value)
                # the value itself is not put into the log
                self.assertEqual(kmsg, ['q20-gpu-rate: persist.vendor.q20.gpu_mhz is not one of 192 200 228 266 320 '
                                        '400: cleared, nothing written'], value)

    def test_every_rate_of_the_list(self):
        shell, root = self.every_shell()[0]
        for rate in (192, 200, 228, 266, 320, 400):
            self.clock(root, 192 if rate != 192 else 266)
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: str(rate)})
            self.assertEqual((journal[:2], mhz), (['set %s=%d' % (self.MARK, rate), 'write rate %d' % rate], rate))

    def test_a_request_taken_back(self):
        # "Rate of the boot" in the tuner app: the property is emptied, and the clock goes back at once.
        for shell, root in self.every_shell():
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual(mhz, 266)
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '', self.MARK: ''})
            self.assertEqual((journal, props, mhz), (['write rate 192'], {self.WANT: '', self.MARK: ''}, 192))
            self.assertEqual(kmsg, ['q20-gpu-rate: no request in persist.vendor.q20.gpu_mhz: back from 266 MHz to the '
                                    'rate of the boot, 192 MHz'])
            # the clock is there already: quiet
            self.assertEqual(self.boot(root, shell, props), ([], props, [], 192))
            # a kernel that does not take the write
            self.boot(root, shell, {self.WANT: '266'})
            write(os.path.join(root, 'kernel'), 'deaf\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {})
            self.assertEqual((journal, mhz, len(kmsg)), (['write rate 192'], 266, 1))
            self.assertIn('the kernel did not take the rate of the boot', kmsg[0])
            self.assertIn('the clock runs at 266 MHz until the next boot', kmsg[0])
            os.remove(os.path.join(root, 'kernel'))
            # the boot's own rate was refused by the kernel: it is not known, nothing is written
            text = self.text(root, 'q20_gpu').replace('(as asked)', '(the rate asked for REFUSED)')
            write(os.path.join(root, 'q20_gpu'), text)
            self.assertEqual(self.boot(root, shell, {}), ([], {}, [], 266))
            # a boot at 128 MHz (no q20_gpu_mhz= on the command line)
            write(os.path.join(root, 'q20_gpu'), text.replace('(the rate asked for REFUSED)', '(as asked)')
                  .replace('q20_gpu_mhz=192,', 'q20_gpu_mhz=128,'))
            journal, props, kmsg, mhz = self.boot(root, shell, {})
            self.assertEqual((journal, mhz), (['write rate 128'], 128))

    def test_the_mark_cannot_be_kept(self):
        # without the mark there is no guard, so nothing is written
        for shell, root in self.every_shell():
            write(os.path.join(root, 'readonly'), '')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual((journal, props, mhz), (['set %s=266' % self.MARK], {self.WANT: '266'}, 192))
            self.assertEqual(len(kmsg), 1, kmsg)
            self.assertIn('cannot record the try', kmsg[0])

    def test_the_gpu_hangs_during_the_hold_time(self):
        for shell, root in self.every_shell():
            write(os.path.join(root, 'on_sleep'), '[ "$n" != 4 ] || echo 1797300000 > %s/snapshot\n' % root)
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual(journal, ['set %s=266' % self.MARK, 'write rate 266'] + ['sleep 2'] * 4
                             + ['write rate 192', 'set %s=' % self.WANT, 'set %s=' % self.MARK])
            self.assertEqual((props, mhz), ({self.WANT: '', self.MARK: ''}, 192))
            self.assertIn('the GPU hung at 266 MHz', kmsg[-1])
            self.assertIn('192 MHz, written', kmsg[-1])

    def test_the_request_changes_during_the_hold_time(self):
        for shell, root in self.every_shell():
            write(os.path.join(root, 'on_sleep'), '[ "$n" != 2 ] || echo "%s=228" >> %s/props\n' % (self.WANT, root))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual(journal, ['set %s=266' % self.MARK, 'write rate 266'] + ['sleep 2'] * 2
                             + ['set %s=' % self.MARK, 'set %s=228' % self.MARK, 'write rate 228'] + ['sleep 2'] * 60
                             + ['set %s=' % self.MARK])
            self.assertEqual((props, mhz), ({self.WANT: '228', self.MARK: ''}, 228))
            # taken back during the hold time: the try ends and the clock goes back to the rate of the boot
            self.clock(root, 192)
            write(os.path.join(root, 'on_sleep'), '[ "$n" != 1 ] || echo "%s=" >> %s/props\n' % (self.WANT, root))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual(journal, ['set %s=266' % self.MARK, 'write rate 266', 'sleep 2', 'set %s=' % self.MARK,
                                       'write rate 192'])
            self.assertEqual((props, mhz), ({self.WANT: '', self.MARK: ''}, 192))
            self.assertIn('back from 266 MHz to the rate of the boot, 192 MHz', kmsg[-1])

    def test_another_writer_during_the_hold_time(self):
        # a rate sweep of tools/perf at the same time: neither kept nor dropped
        for shell, root in self.every_shell():
            write(os.path.join(root, 'on_sleep'),
                  '[ "$n" != 5 ] || echo "rate 200" | %s/bin/q20-gpu-kernel\n' % root)
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '266'})
            self.assertEqual(len([line for line in journal if line == 'sleep 2']), 60)
            self.assertEqual(journal[-1], 'set %s=' % self.MARK)
            self.assertEqual((props, mhz), ({self.WANT: '266', self.MARK: ''}, 200))
            self.assertIn('not confirmed', kmsg[-1])


def cpufreq_text(mhz, other=None, state='switches allowed (echo 384|756|1512)', second='online'):
    """/proc/q20_cpufreq as board-q20-cpufreq.c prints it, with core 0 at mhz and core 1 at other (default: the same)."""
    names = {384: ('0x00000008', '0 secondary, secondary 2 AUX'), 756: ('0x0000000a', '2 HFPLL/2, secondary 2 AUX'),
             1512: ('0x00000001', '1 HFPLL, secondary 0 QSB')}
    lines = ['state: %s' % state, 'last refusal: none']
    for cpu, rate in ((0, mhz), (1, mhz if other is None else other)):
        if cpu == 1 and second == 'not read':
            lines.append('cpu1: offline, not read')
            continue
        lines.append('cpu%d: L2CPMR %s (boot 0x00000001): primary %s, div2 bits 0, SECCLKAGD 0 -> %s MHz%s' % (
            cpu, names.get(rate, ('0x00000000', '0 secondary, secondary 0 QSB'))[0],
            names.get(rate, ('', '0 secondary, secondary 0 QSB'))[1], 'NOT PLL8, 384' if rate == 'odd' else rate,
            ' (offline: as last read)' if cpu == 1 and second == 'offline' else ''))
        lines.append('cpu%d: AUX_CLK_SEL 0x3, HFPLL MODE 0x7 L 0x38, SAW2 VCTL 0xa4; switches 2 (to 384: 1, 1512: 1, '
                     '756: 0); ms at 384 1000, 1512 90000, 756 0' % cpu)
    lines += ['l2: HFPLL MODE 0x7 L 0x38 (read only, never switched)',
              'pll8: BB_PLL8_STATUS 0x00010000 (running 1), apps vote 1',
              'counters: requests 2 refused 0 switches 4 writes 6 verify_fail 0',
              'switch at 60000 ms: cpu0 1512 -> 384 MHz: ok, L2CPMR 0x00000008',
              'switch at 61000 ms: cpu0 384 -> 1512 MHz: ok, L2CPMR 0x00000001']
    return '\n'.join(lines) + '\n'


# The kernel's side of a write to /proc/q20_cpufreq: every core at the clock written. The file "kernel" changes
# that: "deaf" takes the write and changes nothing, "locked" refuses it as after a read-back that differed.
CPU_KERNEL = r"""
read -r mhz
echo "write $mhz" >> ROOT/journal
case $mhz in
384 | 756 | 1512) ;;
*) exit 1 ;;
esac
case $(cat ROOT/kernel 2>/dev/null) in
deaf) exit 0 ;;
locked)
	sed -i.bak "s/^state: .*/state: NO SWITCH until the next boot (a read-back differed)/" ROOT/q20_cpufreq
	exit 1
	;;
esac
sed -i.bak "s/ -> [0-9]* MHz/ -> $mhz MHz/" ROOT/q20_cpufreq
"""


class CpuRate(unittest.TestCase):
    """q20-boot.sh cpu-rate: the clock of persist.vendor.q20.cpu_mhz written to /proc/q20_cpufreq, the mark
    persist.vendor.q20.cpu_mhz_trying, and the state published for the tuner app at every start.
    The journal has every setprop, every write to the node and every sleep, in order."""
    WANT, MARK = 'persist.vendor.q20.cpu_mhz', 'persist.vendor.q20.cpu_mhz_trying'
    NOW, STATE = 'vendor.q20.tuner.cpu_mhz', 'vendor.q20.tuner.cpu_state'

    def phone(self, text=None):
        root = scratch('cpu-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        tool(os.path.join(root, 'bin'), 'setprop',
             'echo "set $1=$2" >> %(r)s/journal\n[ -e %(r)s/readonly ] || echo "$1=$2" >> %(r)s/props\n' % {'r': root})
        tool(os.path.join(root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props 2>/dev/null | tail -n 1\n' % root)
        tool(os.path.join(root, 'bin'), 'sleep',
             'echo "sleep $*" >> %(r)s/journal\nn=$(grep -c "^sleep " %(r)s/journal)\n'
             '[ ! -e %(r)s/on_sleep ] || . %(r)s/on_sleep\n' % {'r': root})
        tool(os.path.join(root, 'bin'), 'q20-cpu-kernel', CPU_KERNEL.replace('ROOT', root))
        if text is not False:
            write(os.path.join(root, 'q20_cpufreq'), cpufreq_text(1512) if text is None else text)
        local_copy(BOOT_SH, root, {
            '> /proc/q20_cpufreq': '| ' + root + '/bin/q20-cpu-kernel', '/proc/q20_cpufreq': root + '/q20_cpufreq',
            '> /dev/kmsg': '>> ' + root + '/kmsg',
            'sleep $CPU_RATE_STEP': root + '/bin/sleep $CPU_RATE_STEP'}, os.path.join(root, 'q20-boot.sh'))
        return root

    def text(self, root, name):
        path = os.path.join(root, name)
        if not os.path.exists(path):
            return ''
        with open(path, encoding='utf-8') as source:
            return source.read()

    def boot(self, root, shell, props, expect_rc=0):
        """One start of the helper with these properties. Returns (journal lines, the properties as they are
        afterwards, kernel log lines, the clock of core 0 in the made-up file)."""
        for name in ('journal', 'kmsg'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        write(os.path.join(root, 'props'), ''.join('%s=%s\n' % item for item in props.items()))
        done = subprocess.run([shell, os.path.join(root, 'q20-boot.sh'), 'cpu-rate'], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        where = '%s: %s' % (shell, done.stdout.decode('utf-8', 'replace'))
        self.assertEqual(done.returncode, expect_rc, where)
        if expect_rc == 0:
            self.assertEqual(done.stdout, b'', where)
        after = dict(line.split('=', 1) for line in self.text(root, 'props').splitlines())
        kmsg = self.text(root, 'kmsg').splitlines()
        self.assertTrue(all(line.startswith('q20-cpu-rate: ') for line in kmsg), kmsg)
        found = re.search(r'^cpu0: L2CPMR .* -> (\d+) MHz', self.text(root, 'q20_cpufreq'), re.M)
        return self.text(root, 'journal').splitlines(), after, kmsg, int(found.group(1)) if found else None

    def published(self, mhz, state='ok'):
        return ['set %s=%s' % (self.NOW, mhz), 'set %s=%s' % (self.STATE, state)]

    def every_shell(self, **phone):
        return [(shell, self.phone(**phone)) for shell in SHELLS]

    def test_no_request(self):
        # every boot: the state is published, nothing is written, nothing is logged
        for shell, root in self.every_shell():
            journal, props, kmsg, mhz = self.boot(root, shell, {})
            self.assertEqual((journal, kmsg, mhz), (self.published(1512), [], 1512))
            self.assertEqual(props, {self.NOW: '1512', self.STATE: 'ok'})

    def test_a_kernel_without_the_switch(self):
        for shell, root in self.every_shell(text=False):
            journal, props, kmsg, mhz = self.boot(root, shell, {})
            self.assertEqual((journal, kmsg), (self.published('', 'none'), []))
            # a request stays and is not applied; one line
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '384'})
            self.assertEqual(journal, self.published('', 'none'))
            self.assertEqual(props[self.WANT], '384')
            self.assertEqual(len(kmsg), 1, kmsg)
            self.assertIn('persist.vendor.q20.cpu_mhz=384 not applied', kmsg[0])
        # a file without the "state:" line is not the switch either
        shell, root = SHELLS[0], self.phone(text='something else\n')
        self.assertEqual(self.boot(root, shell, {})[0], self.published('', 'none'))

    def test_a_clock_that_holds(self):
        for shell, root in self.every_shell():
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '384'})
            # the mark before the write, 120 seconds in steps of ten, the mark cleared last
            self.assertEqual(journal, self.published(1512) + ['set %s=384' % self.MARK, 'write 384']
                             + self.published(384) + ['sleep 2'] * 60 + self.published(384) + ['set %s=' % self.MARK])
            self.assertEqual((props[self.WANT], props[self.MARK], props[self.NOW], mhz), ('384', '', '384', 384))
            self.assertEqual(len(kmsg), 2, kmsg)
            self.assertIn('trying 384 MHz (was 1512 MHz)', kmsg[0])
            self.assertIn('384 MHz ran 120 s: kept', kmsg[1])
            # started again in the same boot: nothing to do
            journal, props, kmsg, mhz = self.boot(root, shell, props)
            self.assertEqual((journal, mhz), (self.published(384), 384))
            self.assertEqual(kmsg, ['q20-cpu-rate: the cores already run at 384 MHz: nothing written'])
            # the next boot starts at 1512 MHz and the request is tried again
            write(os.path.join(root, 'q20_cpufreq'), cpufreq_text(1512))
            journal, props, kmsg, mhz = self.boot(root, shell, props)
            self.assertEqual(journal[2:4], ['set %s=384' % self.MARK, 'write 384'])
            self.assertEqual(mhz, 384)

    def test_every_clock_of_the_list(self):
        shell = SHELLS[0]
        for rate, start in ((384, 1512), (756, 1512), (1512, 384)):
            root = self.phone(text=cpufreq_text(start))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: str(rate)})
            self.assertEqual((journal[2:4], mhz), (['set %s=%d' % (self.MARK, rate), 'write %d' % rate], rate))

    def test_a_request_taken_back(self):
        # "Clock of the boot" in the tuner app: back to 1512 MHz at once, without a mark or a hold time
        for shell, root in self.every_shell(text=cpufreq_text(384)):
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '', self.MARK: ''})
            self.assertEqual(journal, self.published(384) + ['write 1512'] + self.published(1512))
            self.assertEqual(kmsg, ['q20-cpu-rate: no request in persist.vendor.q20.cpu_mhz: back from 384 MHz to the '
                                    'clock of the boot, 1512 MHz'])
            self.assertEqual(mhz, 1512)
            # a kernel that does not take it
            write(os.path.join(root, 'q20_cpufreq'), cpufreq_text(756))
            write(os.path.join(root, 'kernel'), 'locked\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {})
            self.assertEqual(journal, self.published(756) + ['write 1512'] + self.published(756, 'locked'))
            self.assertIn('the kernel did not take 1512 MHz (write status 1, switch state locked)', kmsg[0])

    def test_the_phone_dies_during_the_try(self):
        for shell, root in self.every_shell():
            write(os.path.join(root, 'on_sleep'), '[ "$n" -lt 3 ] || kill -9 $PPID\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '756'}, expect_rc=-9)
            self.assertEqual(journal[2:], ['set %s=756' % self.MARK, 'write 756'] + self.published(756) + ['sleep 2'] * 3)
            self.assertEqual((props[self.WANT], props[self.MARK]), ('756', '756'))
            # the boot after it: nothing is written, the request is gone, one line
            os.remove(os.path.join(root, 'on_sleep'))
            write(os.path.join(root, 'q20_cpufreq'), cpufreq_text(1512))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '756', self.MARK: '756'})
            self.assertEqual(journal, self.published(1512) + ['set %s=' % self.WANT, 'set %s=' % self.MARK])
            self.assertEqual((props[self.WANT], props[self.MARK], mhz), ('', '', 1512))
            self.assertEqual(len(kmsg), 1, kmsg)
            self.assertIn('the try of 756 MHz did not finish', kmsg[0])
            # and the boot after that one is quiet
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '', self.MARK: ''})
            self.assertEqual((journal, kmsg), (self.published(1512), []))

    def test_a_clock_the_kernel_refuses(self):
        for shell, root in self.every_shell():
            write(os.path.join(root, 'kernel'), 'locked\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '384'})
            self.assertEqual(journal, self.published(1512) + ['set %s=384' % self.MARK, 'write 384']
                             + self.published(1512, 'locked') + ['set %s=' % self.WANT, 'set %s=' % self.MARK])
            self.assertEqual((props[self.WANT], props[self.MARK], props[self.STATE], mhz), ('', '', 'locked', 1512))
            self.assertEqual(len(kmsg), 1, kmsg)
            self.assertIn('the kernel did not take 384 MHz (write status 1, switch state locked, the cores run at 1512 MHz)',
                          kmsg[0])
            # a write that succeeds and changes nothing
            write(os.path.join(root, 'q20_cpufreq'), cpufreq_text(1512))
            write(os.path.join(root, 'kernel'), 'deaf\n')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '756'})
            self.assertEqual((props[self.WANT], props[self.MARK], mhz, len(kmsg)), ('', '', 1512, 1))
            self.assertIn('write status 0', kmsg[0])
            self.assertFalse([line for line in journal if line.startswith('sleep')])

    def test_values_that_are_no_clock(self):
        for shell, root in self.every_shell():
            for value in ('fast', '384MHz', '0384', '1000', '-1', '38 4', '0', '192', '384 756', '15120'):
                journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: value})
                self.assertEqual(journal, self.published(1512) + ['set %s=' % self.WANT], value)
                self.assertEqual((props[self.WANT], mhz), ('', 1512), value)
                # the value itself is not put into the log
                self.assertEqual(kmsg, ['q20-cpu-rate: persist.vendor.q20.cpu_mhz is not one of 384 756 1512: cleared, '
                                        'nothing written'], value)

    def test_the_mark_cannot_be_kept(self):
        for shell, root in self.every_shell():
            write(os.path.join(root, 'readonly'), '')
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '384'})
            self.assertEqual((journal, props, mhz), (self.published(1512) + ['set %s=384' % self.MARK],
                                                     {self.WANT: '384'}, 1512))
            self.assertIn('cannot record the try', kmsg[0])

    def test_the_request_changes_during_the_hold_time(self):
        for shell, root in self.every_shell():
            write(os.path.join(root, 'on_sleep'), '[ "$n" != 2 ] || echo "%s=756" >> %s/props\n' % (self.WANT, root))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '384'})
            self.assertEqual([line for line in journal if not line.startswith('set vendor.')],
                             ['set %s=384' % self.MARK, 'write 384'] + ['sleep 2'] * 2
                             + ['set %s=' % self.MARK, 'set %s=756' % self.MARK, 'write 756'] + ['sleep 2'] * 60
                             + ['set %s=' % self.MARK])
            self.assertEqual((props[self.WANT], props[self.MARK], props[self.NOW], mhz), ('756', '', '756', 756))
            # taken back during the hold time: back to 1512 MHz
            write(os.path.join(root, 'q20_cpufreq'), cpufreq_text(1512))
            write(os.path.join(root, 'on_sleep'), '[ "$n" != 1 ] || echo "%s=" >> %s/props\n' % (self.WANT, root))
            journal, props, kmsg, mhz = self.boot(root, shell, {self.WANT: '384'})
            self.assertEqual([line for line in journal if not line.startswith('set vendor.')],
                             ['set %s=384' % self.MARK, 'write 384', 'sleep 2', 'set %s=' % self.MARK, 'write 1512'])
            self.assertEqual((props[self.WANT], props[self.NOW], mhz), ('', '1512', 1512))

    def test_cores_that_cannot_be_read_as_one_clock(self):
        shell = SHELLS[0]
        # two clocks, or a secondary source that is not PLL8: no clock is published, and without a request
        # nothing is written
        for text in (cpufreq_text(1512, 384), cpufreq_text(384, 'odd'), cpufreq_text('odd')):
            root = self.phone(text=text)
            journal, props, kmsg, mhz = self.boot(root, shell, {})
            self.assertEqual((journal, kmsg), (self.published(''), []))
        # a core that is offline does not count
        for second in ('offline', 'not read'):
            root = self.phone(text=cpufreq_text(1512, 384, second=second))
            self.assertEqual(self.boot(root, shell, {})[0], self.published(1512), second)
        # the kernel refuses every switch until the next boot: published as such
        root = self.phone(text=cpufreq_text(1512, state='NO SWITCH until the next boot (a read-back differed)'))
        self.assertEqual(self.boot(root, shell, {})[0], self.published(1512, 'locked'))


ACM_SETPROP = """echo "set $1=$2" >> ROOT/journal
case "$1=$2" in
ctl.start=adbd)
    [ ! -e ROOT/adbd_starts ] || printf 'init.svc.adbd=running\\nsys.usb.ffs.ready=1\\n' >> ROOT/props ;;
ctl.stop=adbd)
    printf 'init.svc.adbd=stopped\\nsys.usb.ffs.ready=0\\n' >> ROOT/props ;;
*)
    echo "$1=$2" >> ROOT/props ;;
esac
"""
# What the kernel does with a function list: "adb" is listed under the name of its function, ffs.
ACM_GADGET_PUT = """gadget_put() {
	echo "put $1=$2" >> ROOT/journal
	if [ "$1" = functions ]; then echo "$2" | sed 's/adb/ffs/' > "$Q20_GADGET/$1"; else echo "$2" > "$Q20_GADGET/$1"; fi
}"""


class UsbSerialAdb(unittest.TestCase):
    """The USB serial shell mode of the dev flavour (androidboot.q20.usb=acm): the init rules that put adb beside
    the serial port, "q20-boot.sh acm-adb" that switches the gadget, and "q20-boot.sh acm-guard" that keeps the
    configuration that is meant. The gadget is a folder of files; a stand-in for the kernel's function list turns
    "adb" into "ffs". The journal has every write to the gadget, every setprop and every sleep, in order.
    The switch was typed into a phone's serial shell once (2026-12-17); the rules and the script ran only here."""
    rc = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc')
    usb_rc = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.usb.rc')
    dev_rc = DEV_RC
    STATE = 'vendor.q20.usb_gadget'
    # what the helper asks before it does anything: a dev image, booted with the serial switch
    MODE = {'ro.vendor.q20.flavour': 'dev', 'ro.boot.q20.usb': 'acm'}
    ACM = ['put enable=0', 'put idVendor=0525', 'put idProduct=a4a7', 'put bDeviceClass=2', 'put bDeviceSubClass=0',
           'put bDeviceProtocol=0', 'put f_acm/acm_transports=tty', 'put functions=acm']
    BOTH = ['put enable=0', 'put idVendor=0525', 'put idProduct=a4ab', 'put bDeviceClass=0', 'put bDeviceSubClass=0',
            'put bDeviceProtocol=0', 'put f_acm/acm_transports=tty', 'put f_ffs/aliases=adb', 'put functions=acm,adb']
    ACM_ON = ACM + ['put enable=1', 'set vendor.q20.usb_gadget=acm']
    BOTH_ON = BOTH + ['put enable=1']
    RUNNING = {'init.svc.adbd': 'running', 'sys.usb.ffs.ready': '1'}

    # ---- the init rules

    def test_rules_only_for_the_dev_flavour_with_the_serial_switch(self):
        blocks = rc_blocks(self.dev_rc)
        service = blocks['service q20-acm-adb /system/bin/sh /vendor/bin/q20-boot.sh acm-adb']
        self.assertEqual(service, ['disabled', 'oneshot', 'user root', 'group root', 'seclabel u:r:su:s0'])
        starts = [trigger for trigger, commands in blocks.items() if 'start q20-acm-adb' in commands]
        self.assertEqual(starts, ['on zygote-start && property:ro.boot.q20.usb=acm && property:vendor.q20.acmadb=1'
                                  ' && property:ro.vendor.q20.flavour=dev'])
        # the serial shell is started again by the action before it, in the same trigger
        triggers = [trigger for trigger in blocks if trigger.startswith('on zygote-start')]
        self.assertEqual(triggers.index(starts[0]), 1, triggers)
        self.assertEqual(blocks[triggers[0]], ['restart vendor.q20-acm-shell'])
        # everything that touches the serial gadget, the shell or adbd for this mode has both conditions
        everything = dict(rc_blocks(self.rc), **rc_blocks(self.usb_rc), **blocks)
        for trigger, commands in everything.items():
            if trigger.startswith('on ') and any('q20-acm' in command or 'functions acm' in command
                                                 for command in commands):
                self.assertIn('property:ro.boot.q20.usb=acm', trigger)
                self.assertIn('property:ro.vendor.q20.flavour=dev', trigger)
        # the early port stays as it was: the serial port alone, at "on init"
        early = blocks['on init && property:ro.boot.q20.usb=acm && property:ro.vendor.q20.flavour=dev']
        self.assertIn('write /sys/class/android_usb/android0/functions acm', early)
        self.assertIn('write /sys/class/android_usb/android0/idProduct a4a7', early)
        self.assertFalse([command for command in early if 'adb' in command])

    def test_the_switch_off_and_what_init_leaves_to_the_helper(self):
        blocks = dict(rc_blocks(self.rc), **rc_blocks(self.usb_rc), **rc_blocks(self.dev_rc))
        # on by default, off with androidboot.q20.acmadb=0
        self.assertIn('setprop vendor.q20.acmadb ${ro.boot.q20.acmadb:-1}', blocks['on early-init'])
        # vendor_init may not set service.adb.root (shell_prop), and only the helper knows whether adbd is ready
        commands = [command for trigger, lines in blocks.items() if trigger.startswith('on ') for command in lines]
        self.assertFalse([command for command in commands if 'service.adb.root' in command])
        self.assertFalse([command for command in commands if 'functions acm,' in command or 'a4ab' in command])
        with open(BOOT_SH, encoding='utf-8') as source:
            text = source.read()
        self.assertIn('setprop service.adb.root 1', text)
        # no boot configuration of the repository switches it off, and the standard one does not have the mode
        boot = os.path.join(ROOT, 'devices', 'classic', 'boot')
        with open(os.path.join(boot, 'development.json'), encoding='utf-8') as source:
            words = json.load(source)['cmdline'].split()
        self.assertIn('androidboot.q20.usb=acm', words)
        self.assertFalse([word for word in words if word.startswith('androidboot.q20.acmadb')])
        with open(os.path.join(boot, 'default.json'), encoding='utf-8') as source:
            self.assertFalse([word for word in json.load(source)['cmdline'].split()
                              if word.startswith(('androidboot.q20.usb', 'androidboot.q20.acmadb'))])

    # ---- the helper

    def phone(self, functions='acm', enable='1', adbd_starts=True):
        root = scratch('usb-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        tool(os.path.join(root, 'bin'), 'setprop', ACM_SETPROP.replace('ROOT', root))
        tool(os.path.join(root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props 2>/dev/null | tail -n 1\n' % root)
        # sleep <poll|step>: recorded, then the test's events for that sleep (n counts the sleeps of its kind)
        tool(os.path.join(root, 'bin'), 'sleep',
             'echo "sleep $1" >> %(r)s/journal\nn=$(grep -c "^sleep $1" %(r)s/journal)\ng=%(r)s/gadget\n'
             'prop() { echo "$1" >> %(r)s/props; }\n[ ! -e %(r)s/on_sleep ] || . %(r)s/on_sleep\n' % {'r': root})
        for name, value in (('functions', functions), ('enable', enable), ('f_acm/acm_transports', 'tty'),
                            ('f_ffs/aliases', '')):
            if value is not None:
                write(os.path.join(root, 'gadget', name), value + '\n')
        if adbd_starts:
            write(os.path.join(root, 'adbd_starts'), '')
        with open(BOOT_SH, encoding='utf-8') as source:
            self.assertEqual(source.read().count('gadget_put() { echo "$2" > "$Q20_GADGET/$1"; }'), 1)
        local_copy(BOOT_SH, root, {
            'gadget_put() { echo "$2" > "$Q20_GADGET/$1"; }': ACM_GADGET_PUT.replace('ROOT', root),
            '/sys/class/android_usb/android0': root + '/gadget', '> /dev/kmsg': '>> ' + root + '/kmsg',
            'sleep $ACM_POLL': root + '/bin/sleep poll', 'sleep $ACM_STEP': root + '/bin/sleep step'},
            os.path.join(root, 'q20-boot.sh'))
        return root

    def text(self, root, name):
        path = os.path.join(root, name)
        if not os.path.exists(path):
            return ''
        with open(path, encoding='utf-8') as source:
            return source.read()

    def start(self, root, shell, action, props, on_sleep='', ends=0, mode=None):
        """One start of the helper. on_sleep is shell text the stand-in for sleep runs: $1 is poll or step, $n the
        number of that sleep, $g the gadget folder, "prop name=value" sets a property. mode is the two read-only
        properties the helper asks first (MODE when not given). Returns (the journal without the guard's own
        polls, the properties afterwards without those two, the kernel log lines, the number of polls)."""
        mode = self.MODE if mode is None else mode
        props = dict(mode, **props)
        for name in ('journal', 'kmsg'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        write(os.path.join(root, 'props'), ''.join('%s=%s\n' % item for item in props.items()))
        write(os.path.join(root, 'on_sleep'), on_sleep)
        done = subprocess.run([shell, os.path.join(root, 'q20-boot.sh'), action], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        where = '%s: %s' % (shell, done.stdout.decode('utf-8', 'replace'))
        self.assertEqual((done.returncode, done.stdout), (ends, b''), where)
        journal = self.text(root, 'journal').splitlines()
        after = dict(line.split('=', 1) for line in self.text(root, 'props').splitlines())
        for name, value in mode.items():
            self.assertEqual(after.pop(name), value)
        kmsg = self.text(root, 'kmsg').splitlines()
        self.assertTrue(all(line.startswith('q20-%s: ' % action) for line in kmsg), kmsg)
        return [line for line in journal if line != 'sleep poll'], after, kmsg, journal.count('sleep poll')

    def gadget(self, root):
        return self.text(root, 'gadget/functions').strip(), self.text(root, 'gadget/enable').strip()

    def every_shell(self, **phone):
        return [(shell, self.phone(**phone)) for shell in SHELLS]

    def test_helpers_do_nothing_outside_the_dev_serial_mode(self):
        # The second check, in the script: both actions end before the first write unless the image is dev and
        # the boot has the serial switch. One line in the kernel log, status 1, the gadget and adbd untouched.
        refused = ({}, {'ro.vendor.q20.flavour': 'standard', 'ro.boot.q20.usb': 'acm'},
                   {'ro.vendor.q20.flavour': 'dev'}, {'ro.boot.q20.usb': 'acm'},
                   {'ro.vendor.q20.flavour': 'dev', 'ro.boot.q20.usb': 'adb'},
                   {'ro.vendor.q20.flavour': 'developer', 'ro.boot.q20.usb': 'acm'})
        for shell, root in self.every_shell(functions='adb', enable='0'):
            for action in ('acm-adb', 'acm-guard'):
                for mode in refused:
                    journal, props, kmsg, polls = self.start(root, shell, action, {}, ends=1, mode=mode)
                    self.assertEqual((journal, props, polls), ([], {}, 0), (shell, action, mode))
                    self.assertEqual(kmsg, ['q20-%s: not a dev image booted with androidboot.q20.usb=acm, '
                                            'nothing done' % action])
                    self.assertEqual(self.gadget(root), ('adb', '0'))
        with open(BOOT_SH, encoding='utf-8') as source:
            text = source.read()
        # the check is the first command of each action, and no other action of the script uses the su domain
        for action in ('acm-adb', 'acm-guard'):
            body = re.search(r'\n%s\)\n((?:\t.*\n)*?)\t;;\n' % action, text).group(1)
            commands = [line.strip() for line in body.splitlines() if not line.strip().startswith('#')]
            self.assertEqual(commands[0], 'if ! acm_mode; then', action)
        self.assertIn('acm_mode() {\n\t[ "$(getprop ro.vendor.q20.flavour)" = dev ] && '
                      '[ "$(getprop ro.boot.q20.usb)" = acm ]\n}\n', text)
        helpers = [trigger.split()[-1] for trigger in rc_blocks(self.dev_rc)
                   if trigger.startswith('service ') and 'q20-boot.sh' in trigger]
        self.assertEqual(sorted(helpers), ['acm-adb', 'acm-guard'])

    def test_adb_joins_the_serial_port(self):
        for shell, root in self.every_shell():
            journal, props, kmsg, polls = self.start(root, shell, 'acm-adb', {})
            # the mark for the guard first; root before adbd starts; adb in the list before adbd starts; the
            # gadget enabled only with adbd ready
            self.assertEqual(journal, ['set %s=switching' % self.STATE, 'set service.adb.root=1'] + self.BOTH
                             + ['set ctl.start=adbd', 'put enable=1', 'set %s=acm,adb' % self.STATE])
            self.assertEqual(self.gadget(root), ('acm,ffs', '1'))
            self.assertEqual((props[self.STATE], props['service.adb.root']), ('acm,adb', '1'))
            self.assertEqual(kmsg, ['q20-acm-adb: adbd ready after 0 s, gadget is acm,adb (0525:a4ab)'])

    def test_adbd_that_takes_a_while(self):
        for shell, root in self.every_shell(adbd_starts=False):
            journal, props, kmsg, polls = self.start(
                root, shell, 'acm-adb', {},
                on_sleep='[ "$n" != 4 ] || { prop init.svc.adbd=running; prop sys.usb.ffs.ready=1; }\n')
            self.assertEqual(journal[-7:], ['set ctl.start=adbd'] + ['sleep step'] * 4
                             + ['put enable=1', 'set %s=acm,adb' % self.STATE])
            self.assertEqual(self.gadget(root), ('acm,ffs', '1'))
            self.assertIn('adbd ready after 4 s', kmsg[0])
        # running without its descriptors written is not ready
        shell, root = SHELLS[0], self.phone(adbd_starts=False)
        journal, props, kmsg, polls = self.start(root, shell, 'acm-adb', {},
                                                 on_sleep='[ "$n" != 1 ] || prop init.svc.adbd=running\n')
        self.assertEqual(journal[-len(self.ACM_ON) - 16:], ['sleep step'] * 15 + ['set ctl.stop=adbd'] + self.ACM_ON)
        self.assertEqual(self.gadget(root), ('acm', '1'))

    def test_adbd_that_never_comes_falls_back_to_the_serial_port(self):
        for shell, root in self.every_shell(adbd_starts=False):
            journal, props, kmsg, polls = self.start(root, shell, 'acm-adb', {})
            # fifteen seconds, then the serial port alone, enabled: the gadget is never left disabled
            self.assertEqual(journal, ['set %s=switching' % self.STATE, 'set service.adb.root=1'] + self.BOTH
                             + ['set ctl.start=adbd'] + ['sleep step'] * 15 + self.ACM_ON)
            self.assertEqual(self.gadget(root), ('acm', '1'))
            self.assertEqual(props[self.STATE], 'acm')
            self.assertEqual(kmsg, ['q20-acm-adb: adbd not ready after 15 s, back to acm alone'])

    # ---- the guard. "kill $PPID" in the events ends a guard that would otherwise watch for ever (status -15).

    def watch(self, root, shell, props, events, polls):
        return self.start(root, shell, 'acm-guard', props,
                          on_sleep='[ "$1" = poll ] || return 0\n%s[ "$n" -le %d ] || kill $PPID\n' % (events, polls),
                          ends=-15)

    def test_guard_leaves_the_serial_port_alone(self):
        for shell, root in self.every_shell():
            for state in ({}, {self.STATE: 'acm'}):
                journal, props, kmsg, polls = self.watch(root, shell, state, '', 3)
                self.assertEqual((journal, kmsg, self.gadget(root)), ([], [], ('acm', '1')))
        # a node that cannot be read is left alone
        shell, root = SHELLS[0], self.phone(functions=None)
        self.assertEqual(self.watch(root, shell, {}, '', 3)[:3], ([], {}, []))

    def test_guard_restores_the_serial_port(self):
        for shell, root in self.every_shell(enable='0'):
            journal, props, kmsg, polls = self.watch(root, shell, {}, '', 3)
            self.assertEqual(journal, self.ACM_ON)
            self.assertEqual(kmsg, ["q20-acm-guard: gadget functions='acm' enable=0, meant 'acm', restoring acm (1/5)"])
            self.assertEqual(self.gadget(root), ('acm', '1'))
        # another function list; and adb in the list without the helper's mark (typed by hand): adbd is stopped
        # before the list without adb is written
        for functions, running in (('mtp', False), ('acm,ffs', True)):
            shell, root = SHELLS[0], self.phone(functions=functions)
            journal, props, kmsg, polls = self.watch(root, shell, self.RUNNING if running else {}, '', 3)
            self.assertEqual(journal, (['set ctl.stop=adbd'] if running else []) + self.ACM_ON, functions)
            self.assertEqual(self.gadget(root), ('acm', '1'))
            self.assertEqual(props.get('init.svc.adbd'), 'stopped' if running else None)

    def test_guard_accepts_the_serial_port_with_adb(self):
        for shell, root in self.every_shell(functions='acm,ffs'):
            journal, props, kmsg, polls = self.watch(root, shell, dict(self.RUNNING, **{self.STATE: 'acm,adb'}), '', 4)
            self.assertEqual((journal, kmsg, self.gadget(root)), ([], [], ('acm,ffs', '1')))

    def test_guard_restores_the_serial_port_with_adb(self):
        for functions, enable in (('acm,ffs', '0'), ('acm', '1'), ('mtp,ffs', '1')):
            for shell, root in self.every_shell(functions=functions, enable=enable):
                journal, props, kmsg, polls = self.watch(root, shell, dict(self.RUNNING, **{self.STATE: 'acm,adb'}),
                                                         '', 3)
                # adbd keeps running: nothing is started or stopped
                self.assertEqual(journal, self.BOTH_ON, (functions, enable))
                self.assertEqual(kmsg, ["q20-acm-guard: gadget functions='%s' enable=%s, meant 'acm,adb', "
                                        "restoring acm,adb (1/5)" % (functions, enable)])
                self.assertEqual(self.gadget(root), ('acm,ffs', '1'))

    def test_guard_without_adbd_goes_back_to_the_serial_port(self):
        gone = {'init.svc.adbd': 'stopped', 'sys.usb.ffs.ready': '0', self.STATE: 'acm,adb'}
        for shell, root in self.every_shell(functions='acm,ffs'):
            # the configuration is whole and adbd is away: one poll of patience, then the serial port alone
            journal, props, kmsg, polls = self.watch(root, shell, gone, '', 4)
            self.assertEqual(journal, self.ACM_ON)
            self.assertEqual(kmsg, ["q20-acm-guard: gadget functions='acm,ffs' enable=1, meant 'acm,adb', "
                                    "restoring acm (1/5)"])
            self.assertEqual((self.gadget(root), props[self.STATE]), (('acm', '1'), 'acm'))
        # ... written at the second poll, not the first
        shell, root = SHELLS[0], self.phone(functions='acm,ffs')
        self.assertEqual(self.watch(root, shell, gone, '', 1)[0], [])
        # adbd restarting ("adb unroot"): back at the second poll, nothing is written; and the patience is new
        # for the next time
        root = self.phone(functions='acm,ffs')
        back = ('case "$n" in 2|5) prop init.svc.adbd=running; prop sys.usb.ffs.ready=1 ;;\n'
                '4) prop init.svc.adbd=restarting; prop sys.usb.ffs.ready=0 ;; esac\n')
        journal, props, kmsg, polls = self.watch(root, shell, gone, back, 6)
        self.assertEqual((journal, kmsg, self.gadget(root)), ([], [], ('acm,ffs', '1')))
        # running, but its descriptors are not written: not ready either
        root = self.phone(functions='acm,ffs')
        journal, props, kmsg, polls = self.watch(root, shell, dict(gone, **{'init.svc.adbd': 'running'}), '', 3)
        self.assertEqual(journal, ['set ctl.stop=adbd'] + self.ACM_ON)
        # the gadget disabled as well: no patience, the serial port at the first poll
        root = self.phone(functions='acm,ffs', enable='0')
        journal, props, kmsg, polls = self.watch(root, shell, gone, '', 1)
        self.assertEqual(journal, self.ACM_ON)
        self.assertEqual(self.gadget(root), ('acm', '1'))

    def test_guard_waits_for_the_switch(self):
        for shell, root in self.every_shell(functions='acm,ffs', enable='0'):
            # the helper is at work (gadget disabled, adb in the list): three polls untouched, the fourth restores
            journal, props, kmsg, polls = self.watch(root, shell, {self.STATE: 'switching'}, '', 3)
            self.assertEqual((journal, kmsg, self.gadget(root)), ([], [], ('acm,ffs', '0')))
            journal, props, kmsg, polls = self.watch(root, shell, {self.STATE: 'switching'}, '', 5)
            self.assertEqual(journal, self.ACM_ON)
            self.assertEqual(kmsg, ["q20-acm-guard: gadget functions='acm,ffs' enable=0, meant 'switching', "
                                    "restoring acm (1/5)"])
            self.assertEqual((self.gadget(root), props[self.STATE]), (('acm', '1'), 'acm'))
        # the helper finishes in between
        shell, root = SHELLS[0], self.phone(functions='acm,ffs', enable='0')
        done = ('[ "$n" != 2 ] || { echo 1 > $g/enable; prop init.svc.adbd=running; prop sys.usb.ffs.ready=1; '
                'prop %s=acm,adb; }\n' % self.STATE)
        journal, props, kmsg, polls = self.watch(root, shell, {self.STATE: 'switching'}, done, 6)
        self.assertEqual((journal, kmsg, self.gadget(root)), ([], [], ('acm,ffs', '1')))

    def test_guard_gives_up_after_five_restores(self):
        # something disables the gadget again and again
        for state, running, wanted in (({}, False, self.ACM_ON), ({self.STATE: 'acm,adb'}, True, self.BOTH_ON)):
            for shell, root in self.every_shell(functions='acm,ffs' if running else 'acm'):
                props = dict(self.RUNNING if running else {}, **state)
                journal, props, kmsg, polls = self.start(root, shell, 'acm-guard', props,
                                                         on_sleep='[ "$1" != poll ] || echo 0 > $g/enable\n')
                self.assertEqual(journal, wanted * 5)
                self.assertEqual(polls, 5)
                self.assertEqual(len(kmsg), 6, kmsg)
                self.assertIn('(5/5)', kmsg[4])
                self.assertEqual(kmsg[5], 'q20-acm-guard: gave up after 5 restores')


def made_up(first, rest='11'):
    """A made-up address of six pairs (put together here, so that the file holds no address-shaped text)."""
    return ':'.join([first] + [rest] * 5)


class SuccessMarker(unittest.TestCase):
    """q20-boot.sh boot-ok-check and boot-ok: the answer to the boot chooser's attempt marker on the card's first
    partition. The partition is a folder here, /proc/mounts a file, setprop and sync stand-ins that record."""

    KEY = sha256(b'made-up marker key')
    NONCE = sha256(b'made-up nonce')
    FROM_CARD = '/dev/block/mmcblk0p3 /vendor ext4 ro,seclabel,relatime 0 0\n'

    def token(self, nonce=None, key=None, purpose='ok'):
        """bb10/boot-chooser/README.md, "Card markers": sha256("<K>:<purpose>:<nonce>")."""
        return sha256(('%s:%s:%s' % (key or self.KEY, purpose, nonce or self.NONCE)).encode())

    def phone(self, key='default', attempt='default', mounted='rw', from_card=True, name='B2DTRY.TXT'):
        root = scratch('marker-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        os.makedirs(os.path.join(root, 'card'))
        os.makedirs(os.path.join(root, 'data'))
        if key == 'default':
            key = self.KEY + '\n'
        if key is not None:
            write(os.path.join(root, 'data', 'marker.key'), key)
        if attempt == 'default':
            attempt = 'b2dtry v1 n=%s\n' % self.NONCE
        if attempt is not None:
            write(os.path.join(root, 'card', name), attempt)
        mounts = self.FROM_CARD if from_card else '/dev/block/mmcblk1p3 /vendor ext4 ro 0 0\n'
        if mounted:
            mounts += '%s/p1 %s/card vfat %s,nosuid,nodev,noexec,uid=0,gid=0,fmask=0177,dmask=0077 0 0\n' % (root, root, mounted)
        write(os.path.join(root, 'mounts'), mounts)
        tool(os.path.join(root, 'bin'), 'setprop', 'echo "$1=$2" >> %s/props\n' % root)
        tool(os.path.join(root, 'bin'), 'sync', 'echo sync >> %s/calls\n' % root)
        if not shutil.which('sha256sum'):
            tool(os.path.join(root, 'bin'), 'sha256sum', 'shasum -a 256 "$@"\n')
        local_copy(BOOT_SH, root, {
            '/data/vendor/q20-marker/marker.key': root + '/data/marker.key', '/mnt/vendor/q20-card': root + '/card',
            '/dev/block/mmcblk0p1': root + '/p1', '/proc/mounts': root + '/mounts',
            '> /dev/kmsg': '>> ' + root + '/kmsg'}, os.path.join(root, 'q20-boot.sh'))
        return root

    def read(self, root, name):
        path = os.path.join(root, name)
        if not os.path.exists(path):
            return ''
        with open(path) as source:
            return source.read()

    def card(self, root):
        return dict((name, self.read(root, os.path.join('card', name))) for name in os.listdir(os.path.join(root, 'card')))

    def role(self, root, shell, role, trace=False):
        for name in ('props', 'kmsg', 'calls'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        done = subprocess.run([shell] + (['-x'] if trace else []) + [os.path.join(root, 'q20-boot.sh'), role],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        output = done.stdout.decode('utf-8', 'replace')
        where = '%s %s: %s' % (shell, role, output)
        self.assertEqual(done.returncode, 0, where)
        if not trace:
            self.assertEqual(output, '', where)
        states = [line.split('=', 1) for line in self.read(root, 'props').splitlines()]
        self.assertEqual([name for name, _ in states], ['vendor.q20.boot_ok'], where)
        kmsg = self.read(root, 'kmsg')
        self.assertEqual(len(kmsg.splitlines()), 0 if states[0][1] == 'mount' else 1, where)
        for secret in (self.KEY, self.token()):
            self.assertNotIn(secret, kmsg, where)
        return states[0][1], kmsg, output, where

    def refused(self, root, state, said, role='boot-ok'):
        """Every shell: that state, that kernel line, and the card as it was."""
        before = self.card(root)
        for shell in SHELLS:
            got, kmsg, _, where = self.role(root, shell, role)
            self.assertEqual(got, state, where)
            self.assertIn(said, kmsg, where)
            self.assertEqual(self.card(root), before, where)
            self.assertEqual(self.read(root, 'calls'), '', where)

    # ---- boot-ok-check

    def test_check_with_a_key_on_the_card(self):
        root = self.phone()
        for shell in SHELLS:
            got, _, _, where = self.role(root, shell, 'boot-ok-check')
            self.assertEqual(got, 'mount', where)
            self.assertEqual(sorted(self.card(root)), ['B2DTRY.TXT'], where)

    def test_check_without_a_usable_key(self):
        self.refused(self.phone(key=None), 'no-key', 'no usable marker key', 'boot-ok-check')
        for key in ('', self.KEY[:63] + '\n', self.KEY[:63] + 'g\n', self.KEY.upper() + '\n', self.KEY[:32] + '\n' + self.KEY[:32],
                    ' ' + self.KEY + '\n'):
            self.refused(self.phone(key=key), 'no-key', 'no usable marker key', 'boot-ok-check')
        root = self.phone(key=None)
        write(os.path.join(root, 'elsewhere'), self.KEY + '\n')
        os.symlink(os.path.join(root, 'elsewhere'), os.path.join(root, 'data', 'marker.key'))
        self.refused(root, 'no-key', 'no usable marker key', 'boot-ok-check')

    def test_check_when_android_does_not_run_from_the_card(self):
        self.refused(self.phone(from_card=False), 'no-card', "the card's first partition is left alone", 'boot-ok-check')

    # ---- boot-ok

    def test_answer(self):
        want = 'b2dok v1 n=%s t=%s\n' % (self.NONCE, self.token())
        for old in (None, 'b2dok v1 n=%s t=%s\n' % (sha256(b'older'), self.token(sha256(b'older')))):
            root = self.phone()
            for shell in SHELLS:
                if old:
                    write(os.path.join(root, 'card', 'B2DOK.TXT'), old)
                elif os.path.exists(os.path.join(root, 'card', 'B2DOK.TXT')):
                    os.remove(os.path.join(root, 'card', 'B2DOK.TXT'))
                got, kmsg, _, where = self.role(root, shell, 'boot-ok')
                self.assertEqual(got, 'written', where)
                self.assertEqual(self.card(root), {'B2DTRY.TXT': 'b2dtry v1 n=%s\n' % self.NONCE, 'B2DOK.TXT': want}, where)
                self.assertEqual(self.read(root, 'calls'), 'sync\n', where)
                self.assertIn('wrote B2DOK.TXT for the attempt %s...\n' % self.NONCE[:8], kmsg, where)
                self.assertNotIn(self.NONCE[:9], kmsg, where)

    def test_answer_to_a_lower_case_name_and_a_key_file_without_a_line_end(self):
        root = self.phone(key=self.KEY, name='b2dtry.txt')
        for shell in SHELLS:
            got, _, _, where = self.role(root, shell, 'boot-ok')
            self.assertEqual(got, 'written', where)
            self.assertEqual(self.read(root, 'card/B2DOK.TXT'), 'b2dok v1 n=%s t=%s\n' % (self.NONCE, self.token()), where)

    def test_the_key_is_not_in_the_trace_of_the_shell(self):
        # What a shell prints with -x is what it holds in variables and passes as arguments.
        root = self.phone()
        for shell in SHELLS:
            got, _, output, where = self.role(root, shell, 'boot-ok', trace=True)
            self.assertEqual(got, 'written', where)
            self.assertIn(self.NONCE, output, where)
            self.assertNotIn(self.KEY, output, where)

    def test_nothing_written_without_a_read_write_mount(self):
        self.refused(self.phone(mounted=None), 'not-mounted', 'is not mounted on')
        self.refused(self.phone(mounted='ro'), 'read-only', 'is mounted read-only')
        self.refused(self.phone(mounted='ro,rw'), 'read-only', 'is mounted read-only')

    def test_nothing_written_without_a_key_or_an_attempt(self):
        self.refused(self.phone(key=None), 'no-key', 'no usable marker key')
        self.refused(self.phone(attempt=None), 'no-attempt', 'no B2DTRY.TXT on the card')
        for attempt in ('', 'ok\n', 'b2dtry v1 n=%s\n' % self.NONCE[:63], 'b2dtry v1 n=%sa\n' % self.NONCE,
                        'b2dtry v1 n=%s\n' % self.NONCE.upper(), 'b2dtry v2 n=%s\n' % self.NONCE, 'b2dtry v1 n=%s x\n' % self.NONCE,
                        ' b2dtry v1 n=%s\n' % self.NONCE, 'b2dtry v1 n=%s\r\n' % self.NONCE, '\nb2dtry v1 n=%s\n' % self.NONCE,
                        'b2dtry v1 n=%s; echo x\n' % self.NONCE[:56], 'b2dtry v1 n=$(echo x)\n', 'x' * 5000):
            self.refused(self.phone(attempt=attempt), 'bad-attempt', 'B2DTRY.TXT is not a b2dtry v1 line with a nonce of 64 hex digits')

    @unittest.skipIf(os.geteuid() == 0, 'root writes to a read-only folder')
    def test_a_card_that_cannot_be_written(self):
        root = self.phone()
        os.chmod(os.path.join(root, 'card'), 0o555)
        try:
            for shell in SHELLS:
                got, kmsg, _, where = self.role(root, shell, 'boot-ok')
                self.assertEqual(got, 'failed', where)
                self.assertIn('could not write B2DOK.TXT', kmsg, where)
                self.assertEqual(sorted(self.card(root)), ['B2DTRY.TXT'], where)
        finally:
            os.chmod(os.path.join(root, 'card'), 0o755)

    # ---- the files around the helper

    def text(self, *parts):
        with open(os.path.join(DEVICE, *parts), encoding='utf-8') as source:
            return source.read()

    def test_init_script(self):
        helper = 'exec u:r:q20_marker:s0 root root -- /system/bin/sh /vendor/bin/q20-boot.sh '
        blocks = rc_blocks(os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc'))
        self.assertIn(helper + 'boot-ok-check', blocks['on property:sys.boot_completed=1'])
        # p1 is mounted only on the helper's word, for root alone, under its own label, and unmounted right after.
        self.assertEqual(blocks['on property:vendor.q20.boot_ok=mount'], [
            'mount vfat /dev/block/mmcblk0p1 /mnt/vendor/q20-card nosuid nodev noexec '
            'uid=0,gid=0,fmask=0177,dmask=0077,context=u:object_r:q20_card_file:s0',
            helper + 'boot-ok',
            'umount /mnt/vendor/q20-card'])
        rc = self.text('rootdir', 'etc', 'init.classic.rc')
        self.assertEqual(len(re.findall(r'^\s*mount\s.*mmcblk0p1', rc, re.M)), 1)
        self.assertEqual(len(re.findall(r'q20-boot\.sh boot-ok\b', rc.replace('boot-ok-check', ''))), 2)  # one comment, one exec
        self.assertIn('mkdir /mnt/vendor/q20-card 0700 root root', blocks['on post-fs'])
        action = re.search(r'\non post-fs-data\n((?:(?: .*)?\n)*)', rc).group(1)
        # The key's folder, then the step that fills it from the card's firmware area; both before boot-ok-check.
        self.assertIn('\n    mkdir /data/vendor/q20-marker 0700 root root\n'
                      '    exec u:r:q20_firmware:s0 root root -- /system/bin/sh /vendor/bin/q20-boot.sh marker-key-import\n',
                      action)
        self.assertEqual(len(re.findall(r'^\s*exec .*marker-key-import', rc, re.M)), 1)
        self.assertNotIn('by hand', '\n'.join(line for line in rc.splitlines() if 'marker' in line.lower()))
        # No fstab names p1: nothing else mounts it.
        for name in ('fstab.classic', 'fstab.classic.plain', 'fstab.classic.ram'):
            self.assertFalse([line for line in self.text('rootdir', 'etc', name).splitlines()
                              if line.strip() and not line.startswith('#') and 'mmcblk0p1' in line], name)

    def test_the_helper_writes_one_file_and_opens_no_device(self):
        script = self.text('rootdir', 'bin', 'q20-boot.sh')
        start = script.index('\nboot-ok)\n')
        # up to the next action (the dev flavour's cpu-rate follows boot-ok)
        action = script[start:script.index('\ncpu-rate)\n', start)]
        code = '\n'.join(line for line in action.splitlines() if not line.strip().startswith('#'))
        # every redirection to a file: the kernel log (say), nothing, or the marker
        targets = set(re.findall(r'(?<![0-9&])>>?\s*(\S+)', code))
        self.assertEqual(targets, {'/dev/kmsg;', '"$mnt/B2DOK.TXT";'})
        self.assertEqual(set(re.findall(r'\brm -f (\S+)', code)), {'"$f";', '"$mnt/B2DOK.TXT"'})
        self.assertIn('for f in "$mnt/B2DOK.TXT" "$mnt/b2dok.txt"; do', code)
        for word in ('dd ', 'mount ', 'umount', 'mke2fs', '/dev/block/', 'Q20_DATA_DEV', 'mkdir', 'mv ', 'cp '):
            self.assertNotIn(word, code, word)
        # The only use of the device name is the comparison with /proc/mounts.
        self.assertEqual(code.count('Q20_CARD_DEV'), 3)
        self.assertEqual(len(re.findall(r'Q20_CARD_DEV', script)), 4)
        # The key file is only ever read by head. marker-key-import, the step that writes it, names it as the
        # file to check and to replace (its own reads are head's as well: slot_ok, in MarkerKeyImport).
        uses = [line.strip() for line in script.splitlines() if '$Q20_MARKER_KEY' in line and not line.strip().startswith('#')]
        writer = ['new=$Q20_MARKER_KEY.new',
                  'if slot_ok "$Q20_MARKER_KEY" "$4"; then',
                  'if ! chmod 0600 "$new" || ! mv -f "$new" "$Q20_MARKER_KEY"; then']
        self.assertEqual([line for line in uses if 'head -c' not in line],
                         ['[ -f "$Q20_MARKER_KEY" ] && [ ! -L "$Q20_MARKER_KEY" ] || return 1'] + writer)
        readers = [line for line in uses if 'head -c' in line]
        self.assertEqual(len(readers), 3)
        for line in readers:
            self.assertIn('head -c 64 "$Q20_MARKER_KEY"', line)

    def test_policy_and_images(self):
        policy = dict((name, self.text('sepolicy', 'vendor', name))
                      for name in ('q20_boot.te', 'file.te', 'file_contexts', 'init.te', 'property_contexts'))
        self.assertIn('\nq20_boot_domain(q20_marker)\n', policy['q20_boot.te'])
        # No helper domain is permissive, in the macro or by a line of its own.
        self.assertNotIn('permissive $1', policy['q20_boot.te'])
        self.assertEqual(re.findall(r'^[^#\n]*\bpermissive\b.*$', policy['q20_boot.te'], re.M), [])
        self.assertNotIn('\nuserdebug_or_eng(`permissive', self.text('sepolicy', 'vendor', 'q20_keys.te'))
        rules = [line for line in policy['q20_boot.te'].splitlines() if 'q20_marker' in line
                 and not line.startswith(('#', 'allow q20_firmware '))]
        self.assertEqual(rules, [
            'q20_boot_domain(q20_marker)',
            'allow q20_marker vendor_data_file:dir search;',
            'allow q20_marker q20_marker_data_file:dir search;',
            'allow q20_marker q20_marker_data_file:file r_file_perms;',
            'allow q20_marker proc_mounts:file r_file_perms;',
            'allow q20_marker mnt_vendor_file:dir search;',
            'allow q20_marker q20_card_file:dir rw_dir_perms;',
            'allow q20_marker q20_card_file:file create_file_perms;',
            'set_prop(q20_marker, q20_state_prop)'])
        # Nobody else is given the key or the mounted partition.
        for top, _, names in os.walk(DEVICE):
            for name in names:
                if name.endswith('.te') and name != 'file.te':
                    for line in self.text(os.path.relpath(os.path.join(top, name), DEVICE)).splitlines():
                        if ('q20_marker_data_file' in line or 'q20_card_file' in line) and not line.startswith('#'):
                            # The one line that is no allow rule gives nothing: it keeps what the root shell of a
                            # userdebug build asks the file system (mount, df) out of the audit log.
                            if (name, line) == ('q20_dev.te', '  dontaudit su { q20_firmware_file q20_card_file }:filesystem *;'):
                                continue
                            # q20_firmware, which reads the card's firmware area, puts the key file there.
                            if name == 'q20_boot.te' and line in (
                                    'allow q20_firmware q20_marker_data_file:dir rw_dir_perms;',
                                    'allow q20_firmware q20_marker_data_file:file create_file_perms;'):
                                continue
                            self.assertRegex(line, r'^allow (q20_marker q20_|init q20_card_file:filesystem )', name)
        # What q20_firmware has for marker-key-import, and that it got no part of the marker helper's card access.
        firmware = [line for line in policy['q20_boot.te'].splitlines()
                    if line.startswith('allow q20_firmware ') or 'set_prop(q20_firmware' in line]
        for line in ('allow q20_firmware vendor_data_file:dir search;',
                     'allow q20_firmware q20_marker_data_file:dir rw_dir_perms;',
                     'allow q20_firmware q20_marker_data_file:file create_file_perms;',
                     'allow q20_firmware proc_mounts:file r_file_perms;',
                     'allow q20_firmware root_block_device:blk_file r_file_perms;',
                     'set_prop(q20_firmware, q20_state_prop)'):
            self.assertEqual(firmware.count(line), 1, line)
        self.assertFalse([line for line in firmware if 'q20_card_file' in line or 'userdata_block_device' in line])
        self.assertRegex(policy['property_contexts'], r'\nvendor\.q20\.marker_key\s+u:object_r:q20_state_prop:s0 exact string\n')
        self.assertIn('\ntype q20_marker_data_file, file_type, data_file_type;\n', policy['file.te'])
        self.assertIn('\ntype q20_card_file, file_type;\nallow q20_card_file self:filesystem associate;\n', policy['file.te'])
        self.assertRegex(policy['file_contexts'], r'\n/data/vendor/q20-marker\(/\.\*\)\?\s+u:object_r:q20_marker_data_file:s0\n')
        self.assertIn('\nallow init q20_card_file:filesystem { mount unmount relabelfrom relabelto };\n', policy['init.te'])
        self.assertRegex(policy['property_contexts'], r'\nvendor\.q20\.boot_ok\s+u:object_r:q20_state_prop:s0 exact string\n')
        # The key is in no image: nothing that is built or copied names its file.
        for top, _, names in os.walk(DEVICE):
            for name in names:
                if name.endswith(('.mk', '.bp', '.prop')):
                    self.assertNotIn('marker.key', self.text(os.path.relpath(os.path.join(top, name), DEVICE)), name)


class MarkerKeyImport(unittest.TestCase):
    """q20-boot.sh marker-key-import: the boot chooser's marker key from the last slot of the card's firmware area
    into Android's data. The card is a file here, /proc/mounts a file, /data's folder a folder; setprop and sync are
    stand-ins that record."""

    KEY = sha256(b'made-up marker key')
    OTHER = sha256(b'another made-up marker key')
    ON_CARD = 'P4 /data ext4 rw,seclabel,nosuid,nodev,noatime 0 0\n'

    def slot(self, key=None):
        return ((key or self.KEY) + '\n').encode()

    def area(self, key='default', **more):
        files = dict((slot, stand_in(slot)) for slot in SLOTS)
        if key is not None:
            files[KEY_SLOT] = self.slot() if key == 'default' else key
        return firmware_area(files, **more)

    def phone(self, card='default', key=None, mounts=None, folder=True):
        root = scratch('key-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        if card == 'default':
            card = self.area()
        if card is not None:
            write(os.path.join(root, 'card.img'), bytes(1 << 20) + card)
        if folder:
            os.makedirs(os.path.join(root, 'data'))
        if key is not None:
            write(os.path.join(root, 'data', 'marker.key'), key)
        write(os.path.join(root, 'mounts'), (self.ON_CARD if mounts is None else mounts).replace('P4', root + '/p4'))
        tool(os.path.join(root, 'bin'), 'setprop', 'echo "$1=$2" >> %s/props\n' % root)
        tool(os.path.join(root, 'bin'), 'sync', 'echo sync >> %s/calls\n' % root)
        if not shutil.which('sha256sum'):
            tool(os.path.join(root, 'bin'), 'sha256sum', 'shasum -a 256 "$@"\n')
        local_copy(BOOT_SH, root, {
            '/data/vendor/q20-marker/marker.key': root + '/data/marker.key', '/dev/block/mmcblk0p4': root + '/p4',
            '/dev/block/mmcblk0': root + '/card.img', '/proc/mounts': root + '/mounts',
            '> /dev/kmsg': '>> ' + root + '/kmsg'}, os.path.join(root, 'q20-boot.sh'))
        return root

    def read(self, root, name):
        path = os.path.join(root, name)
        if not os.path.exists(path):
            return None
        with open(path, 'rb') as source:
            return source.read()

    def role(self, root, shell, trace=False):
        for name in ('props', 'kmsg', 'calls'):
            if os.path.exists(os.path.join(root, name)):
                os.remove(os.path.join(root, name))
        done = subprocess.run([shell] + (['-x'] if trace else []) + [os.path.join(root, 'q20-boot.sh'), 'marker-key-import'],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        output = done.stdout.decode('utf-8', 'replace')
        where = '%s: %s' % (shell, output)
        self.assertEqual(done.returncode, 0, where)
        if not trace:
            self.assertEqual(output, '', where)
        states = [line.split('=', 1) for line in (self.read(root, 'props') or b'').decode().splitlines()]
        self.assertEqual([name for name, _ in states], ['vendor.q20.marker_key'], where)
        kmsg = (self.read(root, 'kmsg') or b'').decode()
        self.assertEqual(len(kmsg.splitlines()), 1, where)
        self.assertTrue(kmsg.startswith('q20-marker-key: '), where)
        for secret in (self.KEY, self.OTHER, sha256(self.slot()), sha256(self.slot(self.OTHER))):
            self.assertNotIn(secret, kmsg, where)
        # no temporary file is left
        if os.path.isdir(os.path.join(root, 'data')):
            self.assertIn(sorted(os.listdir(os.path.join(root, 'data'))), ([], ['marker.key']), where)
        return states[0][1], kmsg, output, where

    def placed(self, root, key=None):
        """Every shell, each from the same start: the key file is written, for root alone, and synced."""
        path = os.path.join(root, 'data', 'marker.key')
        link = os.readlink(path) if os.path.islink(path) else None
        start = self.read(root, 'data/marker.key')
        for shell in SHELLS:
            if os.path.lexists(path):
                os.remove(path)
            if link:
                os.symlink(link, path)
            elif start is not None:
                write(path, start)
            got, kmsg, _, where = self.role(root, shell)
            self.assertEqual(got, 'placed', where)
            self.assertIn('was put into /data', kmsg, where)
            self.assertFalse(os.path.islink(path), where)
            self.assertEqual(self.read(root, 'data/marker.key'), self.slot(key), where)
            self.assertEqual(os.stat(path).st_mode & 0o777, 0o600, where)
            self.assertEqual(self.read(root, 'calls'), b'sync\n', where)

    def left(self, root, state, said):
        """Every shell: that state, that kernel line, and the folder of the key as it was."""
        folder = os.path.join(root, 'data')
        before = dict((name, self.read(root, 'data/' + name)) for name in os.listdir(folder)) if os.path.isdir(folder) else None
        for shell in SHELLS:
            got, kmsg, _, where = self.role(root, shell)
            self.assertEqual(got, state, where)
            self.assertIn(said, kmsg, where)
            after = dict((name, self.read(root, 'data/' + name)) for name in os.listdir(folder)) if os.path.isdir(folder) else None
            self.assertEqual(after, before, where)
            self.assertIsNone(self.read(root, 'calls'), where)

    def test_a_new_data_partition_gets_the_key(self):
        # the first boot after an installation, and every boot after Android's data was reset or formatted
        self.placed(self.phone())

    def test_the_key_file_already_holds_it(self):
        root = self.phone(key=self.KEY + '\n')
        path = os.path.join(root, 'data', 'marker.key')
        os.chmod(path, 0o600)
        before = os.stat(path)
        self.left(root, 'kept', 'is the one of the card\'s firmware area')
        after = os.stat(path)
        self.assertEqual((before.st_ino, before.st_mtime_ns), (after.st_ino, after.st_mtime_ns), 'not written again')

    def test_a_key_file_that_holds_something_else_is_replaced(self):
        # another key (BB10's side was installed anew), the same key in another form, rubbish, a link
        for old in (self.OTHER + '\n', self.KEY, self.KEY + '\n\n', self.KEY + '\nmore\n', '', 'x' * 5000):
            self.placed(self.phone(key=old))
        root = self.phone()
        write(os.path.join(root, 'elsewhere'), self.KEY + '\n')
        os.symlink(os.path.join(root, 'elsewhere'), os.path.join(root, 'data', 'marker.key'))
        self.placed(root)
        self.assertEqual(self.read(root, 'elsewhere'), self.slot(), 'the link was replaced, not followed')
        self.placed(self.phone(card=self.area(self.slot(self.OTHER)), key=self.KEY + '\n'), self.OTHER)

    def test_the_answer_uses_the_key_that_was_placed(self):
        # what boot-ok-check asks of the file (SuccessMarker) holds for the file this step writes
        root = self.phone()
        self.placed(root)
        with open(os.path.join(root, 'q20-boot.sh'), encoding='utf-8') as source:
            self.assertIn('marker_key_ok() {', source.read())
        write(os.path.join(root, 'mounts'), SuccessMarker.FROM_CARD.replace('/dev/block/mmcblk0', root + '/card.img'))
        done = subprocess.run([SHELLS[0], os.path.join(root, 'q20-boot.sh'), 'boot-ok-check'], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        self.assertEqual((done.returncode, done.stdout), (0, b''))
        self.assertEqual(self.read(root, 'props').decode().splitlines()[-1], 'vendor.q20.boot_ok=mount')

    def test_only_into_the_data_partition_of_the_card(self):
        said = "/data is not the card's partition read-write"
        for mounts in ('', 'tmpfs /data tmpfs rw,seclabel,nosuid,nodev,size=1048576k 0 0\n',
                       'P4 /data ext4 ro,seclabel 0 0\n', 'P4 /data f2fs rw 0 0\n', 'P4 /database ext4 rw 0 0\n',
                       '/dev/block/mmcblk1p4 /data ext4 rw 0 0\n', '/dev/block/dm-x /data ext4 rw 0 0\n',
                       # the card's partition under vold's tmpfs: the last mount on /data counts
                       self.ON_CARD + 'tmpfs /data tmpfs rw 0 0\n'):
            self.left(self.phone(mounts=mounts), 'no-data', said)
            self.left(self.phone(mounts=mounts, key=self.OTHER + '\n'), 'no-data', said)
        # an encrypted /data that vold has opened
        self.placed(self.phone(mounts='/dev/block/dm-0 /data ext4 rw,seclabel,noatime 0 0\n'))

    def test_without_the_folder(self):
        self.left(self.phone(folder=False), 'failed', 'no folder for the marker key')

    def test_a_card_without_the_key(self):
        self.left(self.phone(card=None), 'no-area', 'no firmware area on the card')
        self.left(self.phone(card=bytes(3 << 20)), 'no-area', 'no firmware area on the card')
        self.left(self.phone(card=self.area(first='bb2droid-firmware-area 2')), 'no-area', 'no firmware area on the card')
        # an area from before the slot existed; the key file of an earlier installation by hand stays
        self.left(self.phone(card=self.area(None)), 'no-slot', 'holds no marker key')
        self.left(self.phone(card=self.area(None), key=self.OTHER + '\n'), 'no-slot', 'holds no marker key')

    def test_a_slot_that_is_not_as_it_should_be(self):
        good = self.area()
        line = [text for text in good[:4096].decode('ascii', 'replace').splitlines() if text.startswith(KEY_SLOT)][0]
        _, at, size, digest = line.split()
        at = int(at)
        self.assertEqual((size, digest), ('65', sha256(self.slot())))

        def with_line(text):
            head = good[:4096].decode('ascii', 'replace').replace(line, text).rstrip('\0').encode()
            return head + bytes(4096 - len(head)) + good[4096:]

        def with_bytes(data, digest=None):
            area = good[:at] + data + bytes(4096 - len(data)) + good[at + 4096:]
            if digest is None:
                return area
            head = area[:4096].decode('ascii', 'replace').replace(line, '%s %d 65 %s' % (KEY_SLOT, at, digest)).rstrip('\0').encode()
            return head + bytes(4096 - len(head)) + area[4096:]

        said = 'is not in the known format'
        for text in ('%s %d 64 %s' % (KEY_SLOT, at, digest), '%s %d 66 %s' % (KEY_SLOT, at, digest),
                     '%s %d 65 %s' % (KEY_SLOT, at, digest.upper()), '%s %d 65 %s' % (KEY_SLOT, at, digest[:63]),
                     '%s 0%d 65 %s' % (KEY_SLOT, at, digest), '%s %d 65 %s x' % (KEY_SLOT, at, digest),
                     '%s  %d 65 %s' % (KEY_SLOT, at, digest), '%s 0 65 %s' % (KEY_SLOT, digest),
                     '%s $(echo 4096) 65 %s' % (KEY_SLOT, digest), '%s 99999999 65 %s' % (KEY_SLOT, digest)):
            self.left(self.phone(card=with_line(text)), 'bad-slot', said)
        said = 'place in the card\'s firmware area is not valid'
        for text in ('%s %d 65 %s' % (KEY_SLOT, at + 1, digest), '%s %d 65 %s' % (KEY_SLOT, 3 << 20, digest),
                     '%s %d 65 %s' % (KEY_SLOT, 4096 * 2000, digest)):
            self.left(self.phone(card=with_line(text)), 'bad-slot', said)
        said = 'does not have its recorded hash or is not 64 hex digits'
        flipped = bytearray(self.slot())
        flipped[10] ^= 1
        upper, short, no_end, spaced = (self.KEY.upper() + '\n').encode(), (self.KEY[:63] + '\n\n').encode(), \
            (self.KEY + 'a').encode(), (' ' + self.KEY[:63] + '\n').encode()
        for area in (with_bytes(bytes(flipped)), with_bytes(bytes(65)), with_line('%s %d 65 %s' % (KEY_SLOT, at, sha256(b'x'))),
                     # bytes that have the hash of the line but are no key
                     with_bytes(upper, sha256(upper)), with_bytes(short, sha256(short)), with_bytes(no_end, sha256(no_end)),
                     with_bytes(spaced, sha256(spaced)), with_bytes(b'x' * 65, sha256(b'x' * 65))):
            self.left(self.phone(card=area), 'bad-slot', said)
            self.left(self.phone(card=area, key=self.OTHER + '\n'), 'bad-slot', said)
        # a slot at the end of the area is taken
        last = (3 << 20) - 4096
        moved = with_line('%s %d 65 %s' % (KEY_SLOT, last, digest))
        self.placed(self.phone(card=moved[:last] + self.slot() + bytes(4096 - 65)))

    def test_the_key_is_not_in_the_trace_of_the_shell(self):
        # What a shell prints with -x is what it holds in variables and passes as arguments.
        for key in (None, self.OTHER + '\n', self.KEY + '\n'):
            root = self.phone(key=key)
            for shell in SHELLS:
                got, _, output, where = self.role(root, shell, trace=True)
                self.assertIn(got, ('placed', 'kept'), where)
                self.assertIn('marker-key', output, where)
                self.assertNotIn(self.KEY, output, where)
                self.assertNotIn(self.OTHER, output, where)

    def test_the_step_reads_the_card_and_writes_the_key_file_only(self):
        with open(BOOT_SH, encoding='utf-8') as source:
            script = source.read()
        start = script.index('\nmarker-key-import)\n')
        action = script[start:script.index('\nboot-ok-check)\n', start)]
        code = '\n'.join(line for line in action.splitlines() if not line.strip().startswith('#'))
        targets = set(re.findall(r'(?<![0-9&])>>?\s*(\S+)', code))
        self.assertEqual(targets, {'/dev/kmsg;', '"$new";'})
        self.assertEqual(set(re.findall(r'\brm -f (\S+)', code)), {'"$new"'})
        self.assertEqual(re.findall(r'\bmv .*', code), ['mv -f "$new" "$Q20_MARKER_KEY"; then'])
        # the card is only read, with dd, at the area's place; no command substitution holds key bytes
        self.assertEqual(re.findall(r'\bdd .*?2>/dev/null', code),
                         ['dd if="$disk" bs=4096 skip=256 count=1 2>/dev/null',
                          'dd if="$disk" bs=4096 skip=$((256 + $2 / 4096)) count=1 2>/dev/null'])
        for word in ('of=', 'mount ', 'umount', 'mke2fs', 'mkdir', 'cp ', 'cat ', 'echo "$line"', '$4"; }', 'say "$'):
            self.assertNotIn(word, code, word)
        for found in re.findall(r'\$\(([^()]*(?:\([^()]*\)[^()]*)*)\)', code):
            if 'head -c' in found:
                self.assertRegex(found, r'\| (wc -[cl] \| tr -d \' \'|sha256sum \| cut -c1-64)$', found)
        usage = script[script.rindex('echo "usage: q20-boot.sh'):]
        self.assertIn('|marker-key-import|', usage)


class BluetoothAddress(unittest.TestCase):
    """bluetooth/q20-bt-addr.sh: the local address made once on this phone (rule B), the command-line one (rule A)."""

    def phone(self):
        root = scratch('bt-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        os.makedirs(os.path.join(root, 'data'))
        tool(os.path.join(root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props 2>/dev/null\n' % root)
        tool(os.path.join(root, 'bin'), 'log', 'shift 4; echo "$*" >> %s/log\n' % root)
        local_copy(BT_ADDR_SH, root, {'/data/vendor/bluetooth': root + '/data',
                                      'PATH=/vendor/bin:/vendor/xbin':
                                      'PATH=' + shlex.quote('%s/bin:%s' % (root, os.environ['PATH']))},
                   os.path.join(root, 'q20-bt-addr.sh'))
        return root

    def run_script(self, root, shell, btmacaddr=None):
        write(os.path.join(root, 'props'), '' if btmacaddr is None else 'ro.boot.btmacaddr=%s\n' % btmacaddr)
        if os.path.exists(os.path.join(root, 'log')):
            os.remove(os.path.join(root, 'log'))
        done = subprocess.run([shell, os.path.join(root, 'q20-bt-addr.sh')], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = ''
        if os.path.exists(os.path.join(root, 'log')):
            with open(os.path.join(root, 'log')) as source:
                log = source.read()
        return done.returncode, done.stdout.decode('utf-8', 'replace'), log

    def address(self, root, name='bdaddr'):
        path = os.path.join(root, 'data', name)
        with open(path) as source:
            value = source.read()
        self.assertEqual(os.stat(path).st_mode & 0o777, 0o440)
        self.assertRegex(value, r'\A[0-9a-f]{2}(:[0-9a-f]{2}){5}\n\Z')
        first = int(value[:2], 16)
        self.assertEqual(first & 3, 2, 'locally administered, individual')
        return value

    def test_local_address_made_once_and_kept(self):
        for shell in SHELLS:
            root = self.phone()
            status, output, log = self.run_script(root, shell)
            self.assertEqual((status, output), (0, ''), shell)
            made = self.address(root)
            self.assertEqual(self.address(root, 'bdaddr.local'), made, shell)
            self.assertEqual(log, 'locally administered address (new)\n', shell)
            self.assertNotIn(made.strip(), log)
            status, output, log = self.run_script(root, shell)
            self.assertEqual((status, log), (0, 'locally administered address (kept)\n'), shell)
            self.assertEqual(self.address(root), made, shell)

    def test_command_line_address(self):
        for shell in SHELLS:
            root = self.phone()
            self.run_script(root, shell)
            made = self.address(root)
            status, output, log = self.run_script(root, shell, made_up('02'))
            self.assertEqual((status, log), (0, 'androidboot.btmacaddr is set, the HAL reads it\n'), shell)
            self.assertFalse(os.path.exists(os.path.join(root, 'data', 'bdaddr')), shell)
            # A malformed one is ignored, and the local address comes back.
            for bad in (made_up('01'), made_up('02')[:-3], made_up('00', '00'), made_up('zz')):
                status, output, log = self.run_script(root, shell, bad)
                self.assertEqual(status, 0, (shell, bad))
                self.assertIn('androidboot.btmacaddr is malformed, ignored\n', log, (shell, bad))
                self.assertEqual(self.address(root), made, (shell, bad))

    def test_damaged_local_address_and_no_folder(self):
        for shell in SHELLS:
            root = self.phone()
            write(os.path.join(root, 'data', 'bdaddr.local'), made_up('01') + '\n')
            status, output, log = self.run_script(root, shell)
            self.assertEqual((status, log), (0, 'locally administered address (new)\n'), shell)
            self.assertNotEqual(self.address(root), made_up('01') + '\n')
            shutil.rmtree(os.path.join(root, 'data'))
            status, output, log = self.run_script(root, shell)
            self.assertEqual(status, 1, shell)
            self.assertIn('no %s/data' % root, log, shell)


class ApplyPatches(unittest.TestCase):
    """android/patches/apply-patches.sh, with a list of its own, against a project of a source tree."""

    def test_a_patch_that_is_there_is_seen_however_slow_git_is(self):
        """The commit looked for is the newest, and git writes the older ones a moment later, as on a busy computer."""
        root = scratch('patched-tree')
        project = os.path.join(root, 'project')
        os.makedirs(project)

        def git(*words):
            subprocess.run(('git', '-C', project, '-c', 'user.name=test', '-c', 'user.email=test@localhost') + words, check=True)
        git('init', '-q')
        for number, subject in enumerate(('Base', 'An older change', 'The newest change')):
            write(os.path.join(project, 'file'), '%d\n' % number)
            git('add', 'file')
            git('commit', '-q', '-m', subject)
            if not number:
                git('tag', 'q20-base')
        # The script takes the list and the patches from its own folder. The patch itself is not opened when it is there.
        script = write(os.path.join(root, 'patches', 'apply-patches.sh'), '')
        shutil.copyfile(os.path.join(ANDROID, 'patches', 'apply-patches.sh'), script)
        write(os.path.join(root, 'patches', 'newest.patch'), 'not a patch\n')
        write(os.path.join(root, 'patches', 'series.txt'), 'required | project | patch | (own) | newest.patch | The newest change\n')
        tool(os.path.join(root, 'bin'), 'git', 'case " $* " in *" log "*) ;; *) exec %s "$@" ;; esac\n'
             '%s "$@" | { IFS= read -r line; echo "$line"; sleep 0.3; cat; }\n' % ((shutil.which('git'),) * 2))
        done = subprocess.run(['bash', script, root, '--dry-run'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=dict(os.environ, PATH=root + '/bin:' + os.environ['PATH']))
        output = done.stdout.decode('utf-8', 'replace')
        self.assertEqual(done.returncode, 0, output)
        self.assertIn('already applied', output)


class InstallDeviceTree(unittest.TestCase):
    """android/install-device-tree.sh --tree-only against a fake source tree: Q20_FIRMWARE_IN_IMAGE decides whether
    the Wi-Fi and Bluetooth files are staged."""

    def source_tree(self):
        root = scratch('lineage-%d' % len(os.listdir(W['work'])))
        os.makedirs(os.path.join(root, '.repo'))
        stale = write(os.path.join(root, 'vendor', 'blackberry', 'q20', 'proprietary-wifi', 'vendor', 'etc', 'wifi',
                                   'nvram_net.txt'), 'left from an earlier build\n')
        return root, stale

    def run_install(self, root, environment):
        bin_folder = os.path.join(root, 'bin')
        if not shutil.which('sha256sum'):
            tool(bin_folder, 'sha256sum', 'shasum -a 256 "$@"\n')
        environment = dict(environment, BB2DROID_WITHOUT_GPU_DRIVER='1', PATH=bin_folder + ':' + os.environ['PATH'])
        done = subprocess.run(['bash', os.path.join(ANDROID, 'install-device-tree.sh'), root, '--tree-only'],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=dict(os.environ, **environment))
        return done.returncode, done.stdout.decode('utf-8', 'replace')

    def test_without_the_switch_the_files_are_removed(self):
        root, stale = self.source_tree()
        status, output = self.run_install(root, {})
        self.assertEqual(status, 0, output)
        self.assertIn('not in the image (Q20_FIRMWARE_IN_IMAGE is not true)', output)
        self.assertFalse(os.path.exists(os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(stale))))))
        self.assertTrue(os.path.isfile(os.path.join(root, 'device', 'blackberry', 'classic', 'wifi', 'q20-firmware.txt')))

    def test_hardware_test_app_sources(self):
        """Every install places the app's sources (nothing else of its folder) and removes a prebuilt second module."""
        root, _ = self.source_tree()
        prebuilt = write(os.path.join(root, 'vendor', 'blackberry', 'q20', 'hwtest', 'Android.bp'),
                         'android_app_import { name: "Q20HwTest" }\n')
        status, output = self.run_install(root, {})
        self.assertEqual(status, 0, output)
        app = os.path.join(root, 'device', 'blackberry', 'classic', flavour.HWTEST_APP_FOLDER)
        self.assertEqual(sorted(os.listdir(app)), sorted(flavour.HWTEST_APP_FILES))
        camera_app = os.path.join(root, 'device', 'blackberry', 'classic', flavour.CAMTEST_APP_FOLDER)
        self.assertEqual(sorted(os.listdir(camera_app)), sorted(flavour.HWTEST_APP_FILES))
        self.assertFalse(os.path.exists(os.path.dirname(prebuilt)))
        self.assertIn('removed the prebuilt copy', output)
        self.assertEqual(flavour.tree_state(flavour.installed_tree_entries(os.path.dirname(app))),
                         flavour.tree_state(flavour.repository_tree_entries(ROOT)))

    def test_with_the_switch_the_files_are_checked_and_staged(self):
        root, stale = self.source_tree()
        source = scratch('staged-%d' % len(os.listdir(W['work'])))
        with open(os.path.join(DEVICE, 'wifi', 'proprietary-files-wifi.txt'), encoding='utf-8') as listing:
            paths = [line.split('|')[0] for line in listing if '|' in line and not line.startswith('#')]
        for path in paths:
            write(os.path.join(source, path), 'not the real file\n')
        status, output = self.run_install(root, {'Q20_FIRMWARE_IN_IMAGE': 'true', 'BB2DROID_WIFI_BLOBS_SRC': source})
        self.assertEqual(status, 1, output)
        self.assertIn('sha256 mismatch', output)
        status, output = self.run_install(root, {'Q20_FIRMWARE_IN_IMAGE': 'true',
                                                 'BB2DROID_WIFI_BLOBS_SRC': os.path.join(source, 'absent')})
        self.assertEqual(status, 0, output)
        self.assertIn('Q20_FIRMWARE_IN_IMAGE=true but no Wi-Fi firmware folder', output)


class HardwareTestApp(unittest.TestCase):
    """tools/hwtest-app as the build takes it: in every image, privileged for the one permission of its LED
    screen and nothing else, nothing written or logged."""

    def text(self, *path):
        with open(os.path.join(HWTEST_APP, *path), encoding='utf-8') as source:
            return source.read()

    def test_install_script_and_build_record_name_the_same_files(self):
        with open(os.path.join(ANDROID, 'install-device-tree.sh'), encoding='utf-8') as source:
            script = source.read()
        self.assertEqual(re.search(r'^HWTEST_FILES="([^"]*)"$', script, re.M).group(1).split(),
                         list(flavour.HWTEST_APP_FILES))
        self.assertEqual(re.search(r'^HWTEST_DIR=(\S+)$', script, re.M).group(1), flavour.HWTEST_APP_FOLDER)
        self.assertEqual(re.search(r'^CAMTEST_FILES="([^"]*)"$', script, re.M).group(1), '$HWTEST_FILES')
        self.assertEqual(re.search(r'^CAMTEST_DIR=(\S+)$', script, re.M).group(1), flavour.CAMTEST_APP_FOLDER)
        self.assertIn('CAMTEST_SRC="$REPO/tools/camera-test-app"\n', script)
        with open(os.path.join(ANDROID, 'build', 'run.sh'), encoding='utf-8') as source:
            run = source.read()
        self.assertIn('-v "$REPO/tools/hwtest-app":/bb2droid/tools/hwtest-app:ro\n', run)
        self.assertIn('-v "$REPO/tools/camera-test-app":/bb2droid/tools/camera-test-app:ro\n', run)

    def test_in_every_image(self):
        """device.mk adds the module outside any condition."""
        depth, found = 0, []
        with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
            for line in source:
                word = line.split(None, 1)[0] if line.strip() else ''
                if word in ('ifeq', 'ifneq', 'ifdef', 'ifndef'):
                    depth += 1
                elif word == 'endif':
                    depth -= 1
                elif line.strip() in ('Q20HwTest', 'Q20CamTest'):
                    found.append((line.strip(), depth))
        self.assertEqual(found, [('Q20HwTest', 0), ('Q20CamTest', 0)])
        self.assertNotIn('Q20_WITH_HWTEST', json.dumps(flavour.load()))

    def test_module(self):
        bp = re.sub(r'//[^\n]*', '', self.text('Android.bp'))
        self.assertIn('android_app {', bp)
        self.assertIn('name: "Q20HwTest"', bp)
        # A privileged app of system_ext: a privileged app of the vendor image gets only vendorPrivileged
        # permissions (PermissionManagerService), and CONTROL_DEVICE_LIGHTS is not one.
        self.assertIn('system_ext_specific: true', bp)
        self.assertIn('privileged: true', bp)
        self.assertNotIn('vendor: true', bp)
        self.assertIn('sdk_version: "current"', bp)
        # Signed with the build's default key; nothing else that widens what the app may do.
        for word in ('certificate', 'platform_apis', 'presigned', 'android_app_import', 'static_libs', 'libs:'):
            self.assertNotIn(word, bp)

    def test_privileged_for_one_permission(self):
        """The allow-list names the LED permission alone, device.mk installs it where the system reads the list
        of a system_ext app, and the manifest asks for no other permission that needs the list."""
        import xml.etree.ElementTree as ElementTree
        name = 'privapp-permissions-org.bb2droid.hwtest.xml'
        with open(os.path.join(DEVICE, 'configs', name), encoding='utf-8') as source:
            root = ElementTree.fromstring(source.read())
        self.assertEqual(root.tag, 'permissions')
        self.assertEqual([(child.tag, child.get('package')) for child in root],
                         [('privapp-permissions', 'org.bb2droid.hwtest')])
        self.assertEqual([(entry.tag, entry.get('name')) for entry in root[0]],
                         [('permission', 'android.permission.CONTROL_DEVICE_LIGHTS')])
        with open(os.path.join(DEVICE, 'device.mk'), encoding='utf-8') as source:
            device = source.read()
        self.assertEqual(device.count(name), 2)
        self.assertIn('    $(LOCAL_PATH)/configs/%s:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/%s\n' % (name, name),
                      device)
        # Nothing switches LineageOS' enforcement of the list off.
        for folder, _, names in os.walk(DEVICE):
            for entry in names:
                if entry.endswith(('.mk', '.prop')):
                    with open(os.path.join(folder, entry), encoding='utf-8') as source:
                        self.assertNotIn('control_privapp_permissions=', re.sub(r'(?m)^\s*#.*$', '', source.read()), entry)
        ns = '{http://schemas.android.com/apk/res/android}'
        manifest = ElementTree.fromstring(self.text('AndroidManifest.xml'))
        asked = {element.get(ns + 'name') for element in manifest.iter('uses-permission')}
        # normal and runtime permissions, which need no list
        ordinary = {'android.permission.ACCESS_NETWORK_STATE', 'android.permission.ACCESS_WIFI_STATE',
                    'android.permission.HIGH_SAMPLING_RATE_SENSORS', 'android.permission.RECORD_AUDIO',
                    'android.permission.VIBRATE'}
        self.assertEqual(asked - ordinary, {'android.permission.CONTROL_DEVICE_LIGHTS'})

    def test_manifest(self):
        import xml.etree.ElementTree as ElementTree
        ns = '{http://schemas.android.com/apk/res/android}'
        manifest = ElementTree.fromstring(self.text('AndroidManifest.xml'))
        self.assertEqual(manifest.get('package'), 'org.bb2droid.hwtest')
        self.assertIsNone(manifest.get(ns + 'sharedUserId'))
        self.assertEqual(sorted(element.get(ns + 'name') for element in manifest.iter('uses-permission')),
                         ['android.permission.ACCESS_NETWORK_STATE', 'android.permission.ACCESS_WIFI_STATE',
                          'android.permission.CONTROL_DEVICE_LIGHTS', 'android.permission.HIGH_SAMPLING_RATE_SENSORS',
                          'android.permission.RECORD_AUDIO', 'android.permission.VIBRATE'])
        self.assertGreaterEqual(int(manifest.get(ns + 'versionCode')), 3)
        application = manifest.find('application')
        self.assertEqual(application.get(ns + 'allowBackup'), 'false')
        self.assertIsNone(application.get(ns + 'persistent'))
        self.assertEqual([child.tag for child in application], ['activity'])
        actions = [action.get(ns + 'name') for action in application.iter('action')]
        categories = [category.get(ns + 'name') for category in application.iter('category')]
        self.assertEqual((actions, categories), (['android.intent.action.MAIN'], ['android.intent.category.LAUNCHER']))

    def test_sources_write_and_log_nothing(self):
        found = []
        folder = os.path.join(HWTEST_APP, 'src')
        for top, _, names in os.walk(folder):
            for name in names:
                with open(os.path.join(top, name), encoding='utf-8') as source:
                    text = source.read()
                for word in ('android.util.Log', 'Log.', 'System.out', 'System.err', 'printStackTrace', 'FileOutputStream',
                             'FileWriter', 'openFileOutput', 'SharedPreferences', 'Runtime.getRuntime().exec',
                             'ProcessBuilder', 'getIntent', 'getSerial', 'ANDROID_ID', 'getMacAddress', 'getSSID',
                             'getBSSID', 'getIpAddress', 'Socket', 'putInt', 'putString'):
                    if word in text:
                        found.append((name, word))
        self.assertEqual(found, [])


class DeviceTree(unittest.TestCase):
    """The pieces of the firmware area, Bluetooth and the sensors that live in several files agree."""

    def text(self, *path):
        with open(os.path.join(DEVICE, *path), encoding='utf-8') as source:
            return source.read()

    def test_telephony_only_when_asked(self):
        # Telephony (rild and the QMI RIL) is off unless the environment says Q20_WITH_TELEPHONY=true, and the
        # standard flavour fixes it off: lineage_classic.mk, device.mk and BoardConfig.mk test the same switch,
        # and the RIL's files are reached only from inside those tests.
        data = flavour.load()
        self.assertEqual(data['flavours']['standard']['fixed_switches']['Q20_WITH_TELEPHONY'], 'false')
        self.assertNotIn('Q20_WITH_TELEPHONY', data['flavours']['dev']['fixed_switches'])
        product = self.text('lineage_classic.mk')
        self.assertIn('Q20_WITH_TELEPHONY ?= false\n', product)
        before = product.split('ifeq ($(Q20_WITH_TELEPHONY),true)')[0]
        self.assertFalse([l for l in before.splitlines() if 'telephony' in l and not l.startswith('#')
                          and 'Q20_WITH_TELEPHONY ?=' not in l])
        for name, line in (('device.mk', '$(call inherit-product, $(LOCAL_PATH)/modem/ril/telephony.mk)'),
                           ('BoardConfig.mk', 'include $(DEVICE_PATH)/modem/ril/BoardConfigRil.mk')):
            text = self.text(name)
            self.assertIn('ifeq ($(Q20_WITH_TELEPHONY),true)\n%s\nendif\n' % line, text)
            uses = [l for l in text.splitlines() if 'modem/ril' in l and not l.lstrip().startswith('#')]
            self.assertEqual(uses, [line], name)
        for name in os.listdir(DEVICE):
            if name.endswith('.mk') and name not in ('device.mk', 'BoardConfig.mk'):
                self.assertNotIn('modem/ril', self.text(name), name)

    def test_ril_sms_and_calls_dev_only(self):
        # The RIL's SMS and call control switches, config_sms_capable=true and config_voice_capable=true reach the dev
        # flavour only (and only with telephony, which the standard flavour fixes off); elsewhere all stay off.
        board = self.text('modem', 'ril', 'BoardConfigRil.mk')
        self.assertIn('ifeq ($(or $(BB2DROID_FLAVOUR),dev),dev)\nTARGET_VENDOR_PROP += $(DEVICE_PATH)/modem/ril/ril-dev.prop\n'
                      'endif\n', board)
        self.assertEqual(board.count('ril-dev.prop'), 2)                       # the comment and the guarded line
        dev = [l for l in self.text('modem', 'ril', 'ril-dev.prop').splitlines() if l and not l.startswith('#')]
        self.assertEqual(dev, ['ro.vendor.q20.ril.sms=on', 'ro.vendor.q20.ril.voice=on'])
        for name in ('ril.prop',):
            self.assertNotRegex(self.text('modem', 'ril', name), r'(?m)^ro\.vendor\.q20\.ril\.(sms|voice)=')
        for name in os.listdir(os.path.join(DEVICE, 'flavour')):
            self.assertNotIn('ro.vendor.q20.ril.', self.text('flavour', name))
        # Put first by device.mk itself (an inherited makefile's overlays would come after overlay/, which wins).
        product = self.text('device.mk')
        self.assertIn('ifeq ($(Q20_WITH_TELEPHONY),true)\nifeq ($(BB2DROID_FLAVOUR),dev)\n'
                      'DEVICE_PACKAGE_OVERLAYS := $(LOCAL_PATH)/overlay-telephony-dev $(DEVICE_PACKAGE_OVERLAYS)\n'
                      'endif\nendif\n', product)
        self.assertEqual(product.count('overlay-telephony-dev $('), 1)
        self.assertNotIn('DEVICE_PACKAGE_OVERLAYS', self.text('modem', 'ril', 'telephony.mk'))
        values = {}
        for top, _, names in os.walk(DEVICE):
            for name in names:
                if name.endswith('.xml'):
                    text = self.text(os.path.relpath(os.path.join(top, name), DEVICE))
                    for key, value in re.findall(r'<bool name="(config_(?:sms|voice)_capable)">(\w+)</bool>', text):
                        values[(os.path.relpath(os.path.join(top, name), DEVICE), key)] = value
        base, dev = ('overlay/frameworks/base/core/res/res/values/config.xml',
                     'overlay-telephony-dev/frameworks/base/core/res/res/values/config.xml')
        self.assertEqual(values, {(base, 'config_sms_capable'): 'false', (base, 'config_voice_capable'): 'false',
                                  (dev, 'config_sms_capable'): 'true', (dev, 'config_voice_capable'): 'true'})

    def test_tmpfs_path_everywhere(self):
        self.assertIn('FW_PATCHFILE_LOCATION = "%s/"' % TMPFS, self.text('bluetooth', 'vnd_classic.txt'))
        board = self.text('BoardConfig.mk')
        self.assertIn('WIFI_DRIVER_FW_PATH_STA := "%s/bcmdhd_sta.bin"' % TMPFS, board)
        self.assertIn('WIFI_DRIVER_FW_PATH_AP := "%s/bcmdhd_apsta.bin"' % TMPFS, board)
        self.assertIn('\tdst=%s\n' % TMPFS, self.text('rootdir', 'bin', 'q20-boot.sh'))
        self.assertIn('\tsrc=%s/nvram_net.txt\n' % TMPFS, self.text('rootdir', 'bin', 'q20-boot.sh'))
        block = rc_blocks(os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc'))['on post-fs']
        self.assertEqual(block[:4], [
            'mkdir %s 0755 root root' % TMPFS,
            'mount tmpfs tmpfs %s nosuid nodev noexec mode=0755,uid=0,gid=0,size=8m,context=u:object_r:q20_firmware_file:s0' % TMPFS,
            'exec u:r:q20_firmware:s0 root root -- /system/bin/sh /vendor/bin/q20-boot.sh firmware-import',
            'mount tmpfs tmpfs %s remount nosuid nodev noexec ro' % TMPFS])

    def test_firmware_in_the_image_only_with_its_switch(self):
        device = self.text('device.mk')
        self.assertIn('Q20_FIRMWARE_IN_IMAGE ?= false\n', device)
        self.assertIn('$(LOCAL_PATH)/wifi/q20-firmware.txt:$(TARGET_COPY_OUT_VENDOR)/etc/q20-firmware.txt', device)
        # Every copy rule of a BB10 file sits inside "ifeq ($(Q20_FIRMWARE_IN_IMAGE),true)".
        depth, inside = [], 0
        for line in device.splitlines():
            if line.startswith('ifeq') or line.startswith('ifneq'):
                depth.append('Q20_FIRMWARE_IN_IMAGE),true)' in line)
            elif line.startswith('endif'):
                depth.pop()
            elif '$(Q20_WIFI_BLOBS)/vendor/' in line and ':$(TARGET_COPY_OUT_VENDOR)' in line:
                self.assertTrue(any(depth), line)
                inside += 1
        self.assertEqual(inside, 4)

    def test_gpu_microcode_from_the_firmware_area(self):
        """ueventd serves the tmpfs to the kernel; a225p5_pm4.fw reaches an image only with the switch, and the
        standard flavour refuses it."""
        ueventd = self.text('rootdir', 'etc', 'ueventd.classic.rc')
        self.assertEqual(re.findall(r'(?m)^firmware_directories .*$', ueventd), ['firmware_directories %s/' % TMPFS])
        graphics = self.text('gfx-sw.mk')
        depth, inside = [], 0
        for line in graphics.splitlines():
            if line.startswith('ifeq') or line.startswith('ifneq'):
                depth.append('Q20_FIRMWARE_IN_IMAGE),true)' in line)
            elif line.startswith('endif'):
                depth.pop()
            elif '.fw:$(TARGET_COPY_OUT_VENDOR)' in line:
                self.assertTrue(any(depth), line)
                self.assertIn('/etc/firmware/a225p5_pm4.fw:$(TARGET_COPY_OUT_VENDOR)/firmware/a225p5_pm4.fw', line)
                inside += 1
        self.assertEqual(inside, 1)
        data = flavour.load()
        path = '/vendor/firmware/a225p5_pm4.fw'
        self.assertIn(path, [entry['path'] for entry in data['flavours']['standard']['forbidden_files']])
        self.assertIn(path, [entry['path'] for entry in data['not_for_publication']])
        self.assertEqual(data['flavours']['standard']['fixed_switches']['Q20_FIRMWARE_IN_IMAGE'], 'false')

    def test_bluetooth_on_by_default_radio_off(self):
        for name in ('device.mk', 'BoardConfig.mk'):
            self.assertIn('Q20_WITH_BLUETOOTH ?= true\n', self.text(name), name)
        overlay = self.text('overlay', 'frameworks', 'base', 'packages', 'SettingsProvider', 'res', 'values', 'defaults.xml')
        self.assertIn('<bool name="def_bluetooth_on">false</bool>', overlay)
        sys.path.insert(0, os.path.join(ROOT, 'tools', 'release'))
        try:
            import assemble
        finally:
            sys.path.pop(0)
        self.assertIn('\n%s=1\n' % assemble.BLUETOOTH_PROPERTY, self.text('bluetooth', 'bluetooth.prop'))
        board = self.text('BoardConfig.mk')
        self.assertRegex(board, r'ifeq \(\$\(Q20_WITH_BLUETOOTH\),true\)\nBOARD_VENDOR_SEPOLICY_DIRS \+= '
                                r'\$\(DEVICE_PATH\)/bluetooth/sepolicy\nTARGET_VENDOR_PROP \+= \$\(DEVICE_PATH\)/bluetooth/bluetooth.prop')
        # Every boot configuration registers the UART the HAL needs.
        for name in ('default.json', 'development.json', 'hardened.json'):
            with open(os.path.join(ROOT, 'devices', 'classic', 'boot', name), encoding='utf-8') as source:
                words = [word for word in json.load(source)['cmdline'].split() if word.startswith('q20_bt=')]
            self.assertEqual(words[-1:], ['q20_bt=on'], name)

    def test_userdata_encryption_is_opt_in(self):
        """fstab.classic offers encryption of /data and forces none; fstab.classic.plain is the same file without
        the flag; init.classic.rc lets "q20-boot.sh data-fstab" choose between them and never falls back to tmpfs
        on its own."""
        def lines(name):
            return [' '.join(line.split()) for line in self.text('rootdir', 'etc', name).splitlines()
                    if line.strip() and not line.startswith('# ') and line != '#']
        flagged, plain = lines('fstab.classic'), lines('fstab.classic.plain')
        data = [line for line in flagged if ' /data ' in line]
        self.assertEqual(data, [
            '/dev/block/mmcblk0p4 /data ext4 noatime,nosuid,nodev,barrier=1,data=ordered,noauto_da_alloc,'
            'errors=remount-ro latemount,wait,check,formattable,encryptable=footer',
            '#/dev/block/mmcblk0p4 /data f2fs rw,nosuid,nodev,noatime,inline_xattr '
            'latemount,wait,check,formattable,encryptable=footer'])
        self.assertEqual([line.replace(',encryptable=footer', '') for line in flagged], plain)
        for name in ('fstab.classic', 'fstab.classic.plain', 'fstab.classic.ram'):
            for line in lines(name):
                for word in ('forceencrypt', 'forcefdeorfbe', 'fileencryption', 'metadata_encryption', 'keydirectory'):
                    self.assertNotIn(word, line, name)
        self.assertNotIn('encrypt', ' '.join(plain + lines('fstab.classic.ram')))
        device = self.text('device.mk')
        for name in ('fstab.classic', 'fstab.classic.plain', 'fstab.classic.ram'):
            self.assertIn('$(LOCAL_PATH)/rootdir/etc/%s:$(TARGET_COPY_OUT_VENDOR)/etc/%s \\\n' % (name, name), device)
        # vold's defaults are kept: the kernel has neither Adiantum nor the sector-size option of dm-crypt.
        for top, _, names in os.walk(DEVICE):
            for name in names:
                if name.endswith(('.mk', '.prop', '.rc')):
                    text = self.text(os.path.relpath(os.path.join(top, name), DEVICE))
                    for word in ('ro.crypto.fde_algorithm', 'ro.crypto.fde_sector_size', 'ro.vold.forceencryption'):
                        self.assertNotIn(word, text, name)
        helper = 'exec u:r:q20_data:s0 root root -- /system/bin/sh /vendor/bin/q20-boot.sh '
        # after data-check, in both actions: the random seed, which is on /data (test_random_seed_helper_files)
        seed = 'exec u:r:q20_entropy:s0 root root -- /vendor/bin/q20-entropy load'
        blocks = rc_blocks(os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc'))
        self.assertEqual(blocks['on late-fs && property:vendor.q20.data=sd'], [
            helper + 'data-fstab',
            'mount_all /vendor/etc/${vendor.q20.data_fstab:-fstab.classic.plain} --late',
            helper + 'data-check',
            # the fallback's tmpfs: on /data when data-check named it, else on the idle folder and off again
            'mount tmpfs tmpfs ${vendor.q20.data_ram:-/dev/q20-data-idle} nosuid nodev noatime '
            'mode=0771,uid=1000,gid=1000,size=640m',
            'umount /dev/q20-data-idle',
            seed])
        rc_text = self.text('rootdir', 'etc', 'init.classic.rc')
        # the same options as the tmpfs of data=ram, and the idle folder made before late-fs
        self.assertIn('\n    mount tmpfs tmpfs /data nosuid nodev noatime mode=0771,uid=1000,gid=1000,size=640m\n', rc_text)
        self.assertIn('\non init\n    mkdir /dev/q20-data-idle 0000 root root\n', rc_text)
        # the helper mounts nothing itself, and the only place it names is /data
        boot_sh = self.text('rootdir', 'bin', 'q20-boot.sh')
        self.assertNotRegex(boot_sh, r'(?m)^\s*(mount|umount|restorecon)\s')
        self.assertEqual(re.findall(r'setprop vendor\.q20\.data_ram (\S+)', boot_sh), ['/data'])
        policy = {name: self.text('sepolicy', 'vendor', name) for name in ('q20_boot.te', 'property.te', 'property_contexts')}
        self.assertRegex(policy['property_contexts'], r'\nvendor\.q20\.data_ram\s+u:object_r:q20_data_mount_prop:s0 exact string\n')
        self.assertIn('\nvendor_internal_prop(q20_data_mount_prop)\n', policy['property.te'])
        self.assertEqual(re.findall(r'(?m)^\w+\((\w+), q20_data_mount_prop\)', '\n'.join(policy.values())), ['q20_data'])
        data_rules = policy['q20_boot.te'].split('q20_boot_domain(q20_data)')[1].split('# --- q20_firmware')[0]
        for word in ('sys_admin', 'mounton', 'relabel', 'filesystem', 'selinuxfs', 'permissive'):
            self.assertNotIn(word, re.sub(r'(?m)^#.*$', '', data_rules), word)
        self.assertEqual(blocks['on late-fs && property:vendor.q20.data=sd && property:vendor.q20.mkfs=nodiscard'],
                         [helper + 'data-prep'])
        order = list(blocks)
        self.assertLess(order.index('on late-fs && property:vendor.q20.data=sd && property:vendor.q20.mkfs=nodiscard'),
                        order.index('on late-fs && property:vendor.q20.data=sd'))
        self.assertEqual(blocks['on property:vold.decrypt=trigger_post_fs_data && '
                                'property:vendor.q20.data_state=encrypted-pending'], [helper + 'data-check', seed])
        # vold waits for this value once it has mounted a decrypted /data: the last command of the action.
        action = re.search(r'\non post-fs-data\n((?:(?: .*)?\n)*)', self.text('rootdir', 'etc', 'init.classic.rc')).group(1)
        commands = [line.strip() for line in action.splitlines() if line.strip() and not line.strip().startswith('#')]
        self.assertEqual(commands[-1], 'setprop vold.post_fs_data_done 1')
        self.assertEqual(commands[0], 'mkdir /data/vendor/wifi 0770 wifi wifi')
        self.assertEqual(blocks['on property:vendor.q20.data_state=ram-fallback-trigger'], ['trigger nonencrypted'])
        # The names the helper can set are the names of installed files.
        script = self.text('rootdir', 'bin', 'q20-boot.sh')
        self.assertEqual(sorted(set(re.findall(r'pick=(\S+)', script))), ['fstab.classic', 'fstab.classic.plain'])

    def test_sensor_features(self):
        device = self.text('device.mk')
        start = device.index('ifeq ($(Q20_WITH_SENSORS),true)')
        block = device[start:device.index('\nendif', start)]
        for feature in ('accelerometer', 'compass', 'gyroscope', 'light', 'proximity'):
            self.assertIn('frameworks/native/data/etc/android.hardware.sensor.%s.xml:$(TARGET_COPY_OUT_VENDOR)/etc/'
                          'permissions/android.hardware.sensor.%s.xml' % (feature, feature), block, feature)


def overlay_values(root):
    """{(resource type, name): [(file relative to root, text), ...]} of the values files under root."""
    import xml.etree.ElementTree as ElementTree
    found = {}
    for top, _, names in os.walk(root):
        if not os.path.basename(top).startswith('values'):
            continue
        for name in sorted(names):
            if not name.endswith('.xml'):
                continue
            path = os.path.join(top, name)
            for element in ElementTree.parse(path).getroot():
                kind = element.get('type') if element.tag == 'item' else element.tag
                found.setdefault((kind, element.get('name')), []).append(
                    (os.path.relpath(path, root), (element.text or '').strip()))
    return found


def series_lines(text):
    """The entries of a patch series: lists of the six fields, in order."""
    lines = []
    for line in text.split('\n'):
        if line.strip() and not line.lstrip().startswith('#'):
            lines.append([field.strip() for field in line.split('|')])
    return lines


class Lights(unittest.TestCase):
    """The LED above the screen: the lights HAL of the device tree and the files around it name the same things,
    the key-settings app asks for the camera and microphone light the way the framework allows, and the hardware
    test app has its LED screen."""

    def text(self, *path):
        with open(os.path.join(DEVICE, *path), encoding='utf-8') as source:
            return source.read()

    def test_hal_choice(self):
        # device.mk and BoardConfig.mk test the same two switches; each choice has its packages and its fragment.
        product = self.text('device.mk')
        self.assertIn('Q20_WITH_LIGHTS ?= true\nQ20_LIGHTS_HAL ?= q20\nifeq ($(Q20_WITH_LIGHTS),true)\n'
                      'ifeq ($(Q20_LIGHTS_HAL),caf)\nPRODUCT_PACKAGES += \\\n    android.hardware.light@2.0-impl \\\n'
                      '    android.hardware.light@2.0-service \\\n    lights.msm8960\nelse\nPRODUCT_PACKAGES += \\\n'
                      '    android.hardware.light-service.q20\nendif\n', product)
        self.assertIn('Q20_WITH_LIGHTS ?= true\nQ20_LIGHTS_HAL ?= q20\nifeq ($(Q20_WITH_LIGHTS),true)\n'
                      'ifeq ($(Q20_LIGHTS_HAL),caf)\nDEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_lights.xml\nelse\n'
                      'DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_lights_q20.xml\nendif\nendif\n',
                      self.text('BoardConfig.mk'))
        import xml.etree.ElementTree as ElementTree
        hal = ElementTree.fromstring(self.text('manifest_lights_q20.xml')).find('hal')
        self.assertEqual((hal.get('format'), hal.findtext('name'), hal.findtext('fqname')),
                         ('aidl', 'android.hardware.light', 'ILights/default'))
        hal = ElementTree.fromstring(self.text('manifest_lights.xml')).find('hal')
        self.assertEqual((hal.get('format'), hal.findtext('name'), hal.findtext('version')),
                         ('hidl', 'android.hardware.light', '2.0'))

    def test_hal_module_service_and_label(self):
        # One name in the module, the init file, the policy label and device.mk; the service runs as the user
        # init.classic.rc gives the nodes to.
        name = 'android.hardware.light-service.q20'
        bp = re.sub(r'//[^\n]*', '', self.text('lights', 'Android.bp'))
        self.assertIn('cc_binary {\n    name: "%s",\n    vendor: true,\n    relative_install_path: "hw",\n'
                      '    init_rc: ["%s.rc"],' % (name, name), bp)
        self.assertEqual(re.search(r'srcs: \[([^\]]*)\]', bp).group(1).split(),
                         ['"Lights.cpp",', '"q20_lights.c",', '"service.cpp",'])
        # The interface library is linked in: the device has no separate VNDK, and a vendor image built alone
        # must not need a library the system image on the phone lacks (seen on a phone: Android stayed at its
        # boot animation).
        self.assertIn('"android.hardware.light-V1-ndk_platform"',
                      re.search(r'static_libs: \[([^\]]*)\]', bp).group(1))
        self.assertNotIn('android.hardware.light', re.search(r'shared_libs: \[([^\]]*)\]', bp).group(1))
        self.assertEqual(rc_blocks(os.path.join(DEVICE, 'lights', name + '.rc')),
                         {'service vendor.light-q20 /vendor/bin/hw/%s' % name:
                          ['class hal', 'interface aidl android.hardware.light.ILights/default', 'user system',
                           'group system', 'shutdown critical']})
        labels = [line.split() for line in self.text('sepolicy', 'vendor', 'file_contexts').splitlines()
                  if 'light' in line and not line.startswith('#')]
        self.assertEqual(len(labels), 1)
        self.assertTrue(re.fullmatch(labels[0][0], '/vendor/bin/hw/' + name))
        self.assertEqual(labels[0][1], 'u:object_r:hal_light_default_exec:s0')
        # Nothing of the device policy gives the HAL's domain more than AOSP does.
        for policy in os.listdir(os.path.join(DEVICE, 'sepolicy', 'vendor')):
            if policy.endswith('.te'):
                rules = [line for line in self.text('sepolicy', 'vendor', policy).splitlines()
                         if not line.startswith('#') and 'hal_light' in line]
                self.assertEqual(rules, [], policy)

    def test_hal_nodes_and_order(self):
        # The HAL writes the nodes init.classic.rc hands to user system and the policy labels sysfs_leds (see
        # Implementation.test_notification_led_nodes for those two and the kernel driver), plus the backlight.
        source = self.text('lights', 'q20_lights.c')
        self.assertIn('#define Q20_LEDS_DIR "/sys/class/leds"\n', source)
        nodes = re.findall(r'\[N_\w+\] = Q20_LEDS_DIR "([^"]+)",', source)
        led = ['/red/brightness', '/green/brightness', '/blue/brightness', '/red/device/lock', '/red/device/blink',
               '/red/device/grpfreq', '/red/device/grppwm']
        self.assertEqual(nodes, ['/lcd-backlight/brightness'] + led)
        rc = self.text('rootdir', 'etc', 'init.classic.rc')
        for node in nodes:
            self.assertIn('    chown system system /sys/class/leds%s\n' % node, rc)
        self.assertEqual(source.count('open('), 1)
        self.assertIn('open(k_node[node], O_WRONLY | O_CLOEXEC)', source)
        # Which light the LED shows: camera or microphone in use, then notifications, attention, battery.
        header = self.text('lights', 'q20_lights.h')
        numbers = dict((name, int(value)) for name, value in re.findall(r'Q20_LIGHT_(\w+) = (\d+),', header))
        self.assertEqual(numbers, {'BACKLIGHT': 0, 'BATTERY': 3, 'NOTIFICATIONS': 4, 'ATTENTION': 5, 'INDICATOR': 8})
        order = re.search(r'k_order\[\] = \{([^}]*)\}', source).group(1).replace('Q20_LIGHT_', '').replace(',', ' ').split()
        self.assertEqual(order, ['INDICATOR', 'NOTIFICATIONS', 'ATTENTION', 'BATTERY'])
        # The ids the binder side reports are those numbers (LightsService finds the system lights by id).
        binder = self.text('lights', 'Lights.cpp')
        self.assertIn('light.id = q20_lights_types[i];', binder)
        self.assertIn('light.type = static_cast<LightType>(q20_lights_types[i]);', binder)

    def test_framework_values(self):
        self.assertIn('<bool name="config_intrusiveNotificationLed">true</bool>',
                      self.text('overlay', 'frameworks', 'base', 'core', 'res', 'res', 'values', 'config.xml'))
        # RGB notification 1, RGB battery 2, blinking 8, battery light 64
        self.assertIn('<integer name="config_deviceLightCapabilities">75</integer>',
                      self.text('overlay-lineage', 'lineage-sdk', 'lineage', 'res', 'res', 'values', 'config.xml'))

    def test_key_settings_app_indicator(self):
        import xml.etree.ElementTree as ElementTree
        ns = '{http://schemas.android.com/apk/res/android}'
        manifest = ElementTree.fromstring(self.text('keysapp', 'AndroidManifest.xml'))
        self.assertEqual(manifest.get(ns + 'sharedUserId'), 'android.uid.system')
        self.assertEqual(sorted(element.get(ns + 'name') for element in manifest.iter('uses-permission')),
                         ['android.permission.CONTROL_DEVICE_LIGHTS', 'android.permission.QUERY_ALL_PACKAGES',
                          'android.permission.WATCH_APPOPS'])
        application = manifest.find('application')
        self.assertEqual([application.get(ns + name) for name in ('name', 'persistent', 'directBootAware')],
                         ['.KeysApp', 'true', 'true'])
        # Still one activity and the one receiver only the system side can reach; no service, no provider.
        self.assertEqual([child.tag for child in application], ['activity', 'receiver'])
        self.assertEqual(application.find('receiver').get(ns + 'permission'), 'android.permission.STATUS_BAR_SERVICE')
        self.assertIn('certificate: "platform"', self.text('keysapp', 'Android.bp'))
        self.assertIn('Indicator.start(this);', self.text('keysapp', 'src', 'org', 'q20', 'keys', 'KeysApp.java'))
        code = self.text('keysapp', 'src', 'org', 'q20', 'keys', 'Indicator.java')
        # The public API only: the app-ops watch for the two operations and a request to LightsManager for the
        # light of the type the HAL reports as its number 8. No file of the LED, no hidden call.
        self.assertIn('new String[] {AppOpsManager.OPSTR_CAMERA, AppOpsManager.OPSTR_RECORD_AUDIO}', code)
        self.assertIn('candidate.getType() == Light.LIGHT_TYPE_MICROPHONE', code)
        for word in ('/sys/', 'java.io', 'java.lang.reflect', 'Class.forName', 'Runtime.getRuntime', 'ProcessBuilder'):
            self.assertNotIn(word, code, word)
        # Which app uses the camera or the microphone is not logged.
        self.assertEqual([line for line in code.splitlines() if 'Log.' in line and re.search(r'user|uid|packageName', line)], [])
        colours = dict(re.findall(r'static final int COLOR_(\w+) = (0x[0-9A-F]{8});', code))
        self.assertEqual(sorted(colours), ['BOTH', 'CAMERA', 'MIC'])
        self.assertEqual(len(set(colours.values())), 3)
        for name, value in colours.items():     # lit, and never one of the battery light's red, yellow, green
            self.assertTrue(int(value, 16) & 0xFF, (name, 'has no blue'))
        # The two switches: properties of the type the app's domain may set, named in the settings screen in
        # both languages.
        properties = re.findall(r'static final String PROP_\w+ = "([^"]+)";', code)
        self.assertEqual(properties, ['persist.q20.led.camera', 'persist.q20.led.mic'])
        self.assertRegex(self.text('sepolicy', 'vendor', 'property_contexts'),
                         r'\npersist\.q20\.led\.\s+u:object_r:q20_keys_prop:s0\n')
        self.assertIn('\nset_prop(system_app, q20_keys_prop)\n', self.text('sepolicy', 'vendor', 'property.te'))
        self.assertIn('SWITCHES = {"on", "off"};', code)
        activity = self.text('keysapp', 'src', 'org', 'q20', 'keys', 'MainActivity.java')
        self.assertIn('static final int ROWS = KEYS.length + 4;', activity)
        for row, prop in (('ROW_LED_CAMERA', 'PROP_CAMERA'), ('ROW_LED_MIC', 'PROP_MIC')):
            self.assertEqual(activity.count('Indicator.%s, Indicator.SWITCHES, mLedSwitches' % prop), 2, row)
        self.assertIn('Indicator.refresh();', activity)
        for folder in ('values', 'values-ko'):
            strings = self.text('keysapp', 'res', folder, 'strings.xml')
            for name in ('led_rows', 'led_switch_names'):
                array = re.search(r'<string-array name="%s">(.*?)</string-array>' % name, strings, re.S).group(1)
                self.assertEqual(array.count('<item>'), 2, (folder, name))

    def test_hardware_test_app_led_screen(self):
        def app(*path):
            with open(os.path.join(HWTEST_APP, *path), encoding='utf-8') as source:
                return source.read()
        main = app('src', 'org', 'bb2droid', 'hwtest', 'MainActivity.java')
        items = re.findall(r'^        \{"([^"]+)", "[^"]+"\},$', main, re.M)
        self.assertEqual(len(items), 11)
        self.assertEqual(items[-1], 'LED')
        self.assertIn('default: s = new LedScreen(this); break;', main)
        screen = app('src', 'org', 'bb2droid', 'hwtest', 'LedScreen.java')
        names = re.search(r'NAMES = \{([^}]*)\};', screen).group(1).replace('"', '').replace(',', ' ').split()
        colours = re.search(r'COLORS = \{([^}]*)\};', screen, re.S).group(1).replace(',', ' ').split()
        self.assertEqual(dict(zip(names, colours)),
                         {'Red': '0xFFFF0000', 'Green': '0xFF00FF00', 'Blue': '0xFF0000FF', 'White': '0xFFFFFFFF',
                          'Yellow': '0xFFFFFF00', 'Cyan': '0xFF00FFFF', 'Magenta': '0xFFFF00FF'})
        # Steady, directly: the public LightsManager API on the light the HAL reports as its number 8, in a
        # LightsSession. Off asks for nothing (black would hold the light dark). Without the permission the screen
        # says so before it touches the service.
        for line in ('private static final String PERMISSION = "android.permission.CONTROL_DEVICE_LIGHTS";',
                     'if (act.checkSelfPermission(PERMISSION) != PackageManager.PERMISSION_GRANTED) {',
                     'candidate.getType() == Light.LIGHT_TYPE_MICROPHONE',
                     'if (held == null) held = lights.openSession();',
                     'request.clearLight(light);',
                     'request.addLight(light, new LightState.Builder().setColor(COLORS[i]).build());'):
            self.assertIn(line, screen)
        self.assertLess(screen.index('checkSelfPermission(PERMISSION)'), screen.index('act.getSystemService(LightsManager.class)'))
        # The LightsSession ends when the screen is left and when the app leaves the foreground, and before the
        # notification blink (the HAL shows this light in place of the notification light).
        body = lambda name: re.search(r'    (?:private )?void %s\(\) \{\n(.*?)\n    \}\n' % name, screen, re.S).group(1)
        self.assertIn('s.close();', body('release'))
        for name in ('onHide', 'onPause', 'blink'):
            self.assertIn('release();', body(name), name)
        self.assertLess(body('blink').index('release();'), body('blink').index('nm.notify(NOTE_ID, note);'))
        # Blinking stays the notification's: silent, labelled as such, taken back on leaving.
        for line in ('channel.enableLights(true);', 'channel.setLightColor(COLORS[i]);', 'channel.setSound(null, null);',
                     'channel.enableVibration(false);', 'if (nm != null) nm.cancel(NOTE_ID);',
                     'Ui.section(act, "Notification blink, screen off")'):
            self.assertIn(line, screen)
        # No file of the LED, no hidden call (a priority for the LightsSession is one), nothing behind the notification.
        for word in ('/sys/', 'java.io', 'java.lang.reflect', 'Class.forName', 'openSession(1', 'PendingIntent',
                     'setContentIntent'):
            self.assertNotIn(word, screen)
        # The indicator of the Q20 keys app opens its LightsSession when its process starts, so it is the older one.
        indicator = self.text('keysapp', 'src', 'org', 'q20', 'keys', 'Indicator.java')
        start = indicator[indicator.index('static void start(Context context)'):indicator.index('static void refresh()')]
        self.assertIn('indicator.mSession = lights.openSession();', start)
        readme = app('README.md')
        self.assertIn('a grid of eleven tiles', readme)
        self.assertIn('| · | LED |', readme)


class FillRate(unittest.TestCase):
    """What keeps full-screen layers and passes away from a GPU that composes everything itself: the overlay
    values, the renderer property of the GPU path and the two source patches, each in the place its reader has."""

    SYSTEMUI = os.path.join('overlay', 'frameworks', 'base', 'packages', 'SystemUI', 'res', 'values')
    FRAMEWORK = os.path.join('overlay', 'frameworks', 'base', 'core', 'res', 'res', 'values', 'config.xml')
    PATCHES = os.path.join(ANDROID, 'patches')
    # What makes SystemUI's ScreenDecorations create its two full-screen windows, besides the privacy dot
    # (ScreenDecorations.java hasRoundedCorners, shouldDrawCutout, DisplayCutout.java): none may be overlaid.
    DECORATION_NAMES = ('rounded_corner_radius', 'rounded_corner_radius_top', 'rounded_corner_radius_bottom',
                        'config_roundedCornerMultipleRadius', 'config_roundedCornerMultipleRadiusArray',
                        'config_roundedCornerRadiusArray', 'config_roundedCornerTopRadiusArray',
                        'config_roundedCornerBottomRadiusArray', 'config_fillMainBuiltInDisplayCutout',
                        'config_fillBuiltInDisplayCutoutArray', 'config_mainBuiltInDisplayCutout',
                        'config_displayCutoutPathArray')

    def text(self, *path):
        with open(os.path.join(DEVICE, *path), encoding='utf-8') as source:
            return source.read()

    def test_overlay_reader_finds_every_kind(self):
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(os.path.join(root, 'a', 'res', 'values'))
            os.makedirs(os.path.join(root, 'a', 'res', 'xml'))
            write(os.path.join(root, 'a', 'res', 'values', 'x.xml'),
                  b'<resources><bool name="b">false</bool><dimen name="d"> 0dp </dimen>'
                  b'<item name="f" format="float" type="dimen">1</item></resources>')
            write(os.path.join(root, 'a', 'res', 'xml', 'y.xml'), b'<resources><bool name="no">true</bool></resources>')
            found = overlay_values(root)
        where = os.path.join('a', 'res', 'values', 'x.xml')
        self.assertEqual(found, {('bool', 'b'): [(where, 'false')], ('dimen', 'd'): [(where, '0dp')],
                                 ('dimen', 'f'): [(where, '1')]})

    def test_no_screen_decoration_windows(self):
        values = overlay_values(DEVICE)
        self.assertEqual(values.get(('bool', 'config_enablePrivacyDot')),
                         [(os.path.join(self.SYSTEMUI, 'config.xml'), 'false')])
        overlaid = sorted(name for _, name in values if name in self.DECORATION_NAMES)
        self.assertEqual(overlaid, [], 'a value that brings the ScreenDecorations windows back')
        # A SystemUI overlay reaches SystemUI only as a static overlay: the folder is among the package
        # overlays of every flavour, and SystemUI is not turned into a runtime overlay that might not load.
        device = self.text('device.mk')
        self.assertIn('DEVICE_PACKAGE_OVERLAYS += \\\n    $(LOCAL_PATH)/overlay \\\n', device)
        self.assertEqual(re.findall(r'^PRODUCT_ENFORCE_RRO_TARGETS\s*[:+]?=\s*(.*)$', device, re.M), ['framework-res'])

    def test_wallpaper_is_never_scaled(self):
        values = overlay_values(DEVICE)
        self.assertEqual(values.get(('dimen', 'config_wallpaperMaxScale')), [(self.FRAMEWORK, '1')])
        self.assertIn('<item name="config_wallpaperMaxScale" format="float" type="dimen">1</item>',
                      self.text(self.FRAMEWORK))

    def test_task_snapshots_are_written_once(self):
        # 0 is the value TaskSnapshotPersister takes as "no low-resolution copy"; the full-size scale is
        # left alone, so the recents screen still has a sharp picture.
        values = overlay_values(DEVICE)
        self.assertEqual(values.get(('dimen', 'config_lowResTaskSnapshotScale')), [(self.FRAMEWORK, '0')])
        self.assertIn('<item name="config_lowResTaskSnapshotScale" format="float" type="dimen">0</item>',
                      self.text(self.FRAMEWORK))
        self.assertNotIn(('dimen', 'config_highResTaskSnapshotScale'), values)
        # RGB 565 snapshots need a 16-bit render target from this phone's allocator: not shown to work.
        self.assertNotIn(('bool', 'config_use16BitTaskSnapshotPixelFormat'), values)

    def test_notification_panel_clip_is_a_rectangle(self):
        values = overlay_values(DEVICE)
        self.assertEqual(values.get(('dimen', 'notification_scrim_corner_radius')),
                         [(os.path.join(self.SYSTEMUI, 'dimens.xml'), '0dp')])
        # SystemUI divides by this one (NotificationShelf, NotificationRoundnessManager): never zero it.
        self.assertNotIn(('dimen', 'notification_corner_radius'), values)

    def test_whole_window_redraw_on_the_gpu_path_only(self):
        blocks = rc_blocks(os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc'))
        key = 'debug.hwui.use_partial_updates'
        setters = {header: [command for command in commands if command.split()[:2] == ['setprop', key]]
                   for header, commands in blocks.items()}
        setters = {header: commands for header, commands in setters.items() if commands}
        self.assertEqual(setters, {'on init && property:ro.boot.q20.gfx=adreno': ['setprop %s false' % key]})
        for name in sorted(os.listdir(DEVICE)):
            if name.endswith('.prop'):
                self.assertNotIn(key, [line.split('=')[0] for line in self.text(name).split('\n')
                                       if not line.startswith('#')], name)

    def test_source_patches(self):
        with open(os.path.join(self.PATCHES, 'series.txt'), encoding='utf-8') as source:
            lines = series_lines(source.read())
        self.assertTrue(all(len(line) == 6 for line in lines), 'a series line without six fields')
        position = {line[4]: index for index, line in enumerate(lines)}
        expected = {
            'frameworks_base-q20-opaque-shade-scrim.patch':
                ('frameworks/base', ['packages/SystemUI/src/com/android/systemui/statusbar/phone/ScrimController.java']),
            'frameworks_base-q20-window-library-paths.patch':
                ('frameworks/base', ['libs/WindowManager/Jetpack/androidx.window.extensions.xml',
                                     'libs/WindowManager/Jetpack/androidx.window.sidecar.xml']),
            'packages_apps_Trebuchet-q20-opaque-surface-without-blur.patch':
                ('packages/apps/Trebuchet', ['quickstep/src/com/android/launcher3/statehandlers/DepthController.java']),
            'packages_apps_Trebuchet-q20-square-display-is-portrait.patch':
                ('packages/apps/Trebuchet', ['src/com/android/launcher3/util/WindowBounds.java']),
            'system_vold-q20-fde-password-check-holds.patch': ('system/vold', ['cryptfs.cpp']),
        }
        for name, (project, files) in expected.items():
            with self.subTest(patch=name):
                self.assertIn(name, position)
                line = lines[position[name]]
                self.assertEqual(line[:4], ['recommended', project, 'patch', '(own)'])
                with open(os.path.join(self.PATCHES, name), encoding='utf-8') as source:
                    patch = source.read()
                # apply-patches.sh knows an applied patch by its subject.
                self.assertIn('\nSubject: [PATCH] %s\n' % line[5], patch)
                self.assertNotIn('Signed-off-by', patch)
                self.assertEqual(re.findall(r'^diff --git a/(\S+) b/\S+$', patch, re.M), files)
                self.assertEqual(re.findall(r'^\+\+\+ b/(\S+)$', patch, re.M), files)
        # The vold patch: every path it adds says so under the tag the logcat copy of the dev flavour
        # carries into the kernel log (Cryptfs, test_logcat_copy_has_the_decryption_tags), and it prints
        # neither the password nor a key.
        with open(os.path.join(self.PATCHES, 'system_vold-q20-fde-password-check-holds.patch'), encoding='utf-8') as source:
            added = [line[1:] for line in source.read().split('\n') if line.startswith('+') and not line.startswith('+++')]
        logged = ' '.join(added)
        for words in ('exists before the password check', 'Leftover dm-crypt device %s removed',
                      'Leftover dm-crypt device %s could not be removed', 'after 10 s: removing the device',
                      'could not be removed after the wait', 'of a failed password check stays behind',
                      'Signing failed, trying once more', 'Signing succeeded at the second try'):
            self.assertIn(words, logged, words)
        self.assertIn('WaitForFile(crypto_blk_name->c_str(), 10s)', logged)
        self.assertFalse([line for line in added if 'SLOG' in line and re.search(r'passwd|master_key|ikey', line)])
        # The framework patch was made against the merged tree.
        merge = [index for index, line in enumerate(lines) if line[1] == 'frameworks/base' and line[2] == 'merge']
        self.assertEqual(len(merge), 1)
        self.assertGreater(position['frameworks_base-q20-opaque-shade-scrim.patch'], merge[0])

    def test_shade_switch_has_one_name(self):
        with open(os.path.join(self.PATCHES, 'frameworks_base-q20-opaque-shade-scrim.patch'), encoding='utf-8') as source:
            patch = source.read()
        read = re.findall(r'^\+.*SystemProperties\.getBoolean\("([^"]+)", (\w+)\)', patch, re.M)
        self.assertEqual(read, [('persist.sysui.opaque_shade_scrim', 'false')])
        product = [line for line in self.text('perf', 'product.prop').split('\n') if line.startswith(read[0][0] + '=')]
        self.assertEqual(product, ['persist.sysui.opaque_shade_scrim=true'])
        # The comment of the property names the patch that reads it.
        self.assertIn('android/patches/frameworks_base-q20-opaque-shade-scrim.patch', self.text('perf', 'product.prop'))


class Trackpad(unittest.TestCase):
    """The trackpad's two modes (kernel patch 0151): "q20-keys.sh trackpad" against a folder that stands for
    /sys/devices/platform/q20-trackpad, with stand-ins for getprop and log, under every shell found; and that the
    key layout, the device configurations, the policy, the init script, the app and the kernel patch use the
    same names."""
    KEYS_SH = os.path.join(DEVICE, 'rootdir', 'bin', 'q20-keys.sh')
    FILES = ('threshold', 'flick', 'guard_ms', 'mode')

    root = None

    def apply(self, shell, props, files=FILES, expect_rc=0):
        """One start of the action. Returns (what each file of the folder holds afterwards, the log lines)."""
        if Trackpad.root is None:  # the stand-ins are made once: the first run of a new program file is slow
            Trackpad.root = scratch('tpad')
            tool(os.path.join(Trackpad.root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props\n' % Trackpad.root)
            tool(os.path.join(Trackpad.root, 'bin'), 'log', 'shift 2\necho "$*" >> %s/log\n' % Trackpad.root)
        root = Trackpad.root
        shutil.rmtree(os.path.join(root, 'sys'), ignore_errors=True)
        if os.path.exists(os.path.join(root, 'log')):
            os.remove(os.path.join(root, 'log'))
        write(os.path.join(root, 'props'), ''.join('persist.q20.trackpad.%s=%s\n' % item for item in props.items()))
        os.makedirs(os.path.join(root, 'sys'))
        for name in files:
            write(os.path.join(root, 'sys', name), 'as found\n')
        done = subprocess.run([shell, self.KEYS_SH, 'trackpad'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              env=dict(os.environ, Q20_KEYS_PATH=root + '/bin:' + os.environ['PATH'],
                                       Q20_KEYS_TRACKPAD=root + '/sys'))
        where = '%s: %s' % (shell, done.stdout.decode('utf-8', 'replace'))
        self.assertEqual((done.returncode, done.stdout), (expect_rc, b''), where)
        held = {}
        for name in sorted(os.listdir(os.path.join(root, 'sys'))):
            with open(os.path.join(root, 'sys', name), encoding='utf-8') as source:
                held[name] = source.read().strip()
        log = []
        if os.path.exists(os.path.join(root, 'log')):
            with open(os.path.join(root, 'log'), encoding='utf-8') as source:
                log = source.read().splitlines()
        return held, log

    def test_defaults_and_choices(self):
        default = {'mode': 'keys', 'threshold': '26', 'flick': '0', 'guard_ms': '150'}
        for shell in SHELLS:
            held, log = self.apply(shell, {})
            self.assertEqual(held, default, shell)
            self.assertEqual(log, ['trackpad threshold <- 26', 'trackpad flick <- 0', 'trackpad guard_ms <- 150',
                                   'trackpad mode <- keys'], shell)
            # the app's word for the second mode is pointer, the kernel's is mouse
            held, log = self.apply(shell, {'mode': 'pointer', 'threshold': '40', 'flick': '3', 'guard_ms': '0'})
            self.assertEqual(held, {'mode': 'mouse', 'threshold': '40', 'flick': '3', 'guard_ms': '0'}, shell)
            self.assertEqual(self.apply(shell, {'mode': 'keys', 'threshold': '4', 'guard_ms': '1000'})[0],
                             dict(default, threshold='4', guard_ms='1000'), shell)
            self.assertEqual(self.apply(shell, {'threshold': '255', 'flick': '10'})[0],
                             dict(default, threshold='255', flick='10'), shell)

    def test_values_that_are_not_allowed(self):
        default = {'mode': 'keys', 'threshold': '26', 'flick': '0', 'guard_ms': '150'}
        for shell in SHELLS:
            for name, values in (('mode', ('mouse', 'Keys', 'keys;reboot', 'pointer x')),
                                 ('threshold', ('3', '256', '026', '-5', '2 6', '26x', '$(reboot)', '99999')),
                                 ('flick', ('1', '11', '03', 'on')),
                                 ('guard_ms', ('1001', '15o', '00'))):
                for value in values:
                    held, log = self.apply(shell, {name: value})
                    self.assertEqual(held, default, (shell, name, value))
                    self.assertEqual(log[0], 'persist.q20.trackpad.%s: value not allowed, using default %s'
                                     % (name, default[name]), (shell, name, value))

    def test_a_kernel_without_the_files(self):
        for shell in SHELLS:
            # no mode file: an older kernel, or a trackpad that did not start; nothing is written
            self.assertEqual(self.apply(shell, {'mode': 'pointer'}, files=()), ({}, []), shell)
            self.assertEqual(self.apply(shell, {'mode': 'pointer'}, files=('threshold',)),
                             ({'threshold': 'as found'}, []), shell)
            # a file that is missing is skipped
            held, log = self.apply(shell, {'mode': 'pointer'}, files=('mode', 'threshold'))
            self.assertEqual(held, {'mode': 'mouse', 'threshold': '26'}, shell)
            self.assertEqual(log, ['trackpad threshold <- 26', 'trackpad mode <- mouse'], shell)

    def test_names_agree(self):
        def text(*path):
            with open(os.path.join(*path), encoding='utf-8') as source:
                return source.read()
        patches = os.path.join(ROOT, 'kernel', 'msm8960', 'patches')
        found = [name for name in os.listdir(patches) if name.startswith('0151-')]
        self.assertEqual(len(found), 1, found)
        driver = text(patches, found[0])
        # the key device, the words of the mode, the files of the platform device q20-trackpad and the defaults
        # the script repeats (not assertIn: a failure would print the whole patch)
        wanted = ['+\t\tin->name = "q20-trackpad-keys";',
                  '+static const char * const q20_oj_mode_names[] = { "keys", "mouse" };',
                  '+#define Q20_OJ_THR_DEF\t\t26\n+#define Q20_OJ_THR_MIN\t\t4\n+#define Q20_OJ_THR_MAX\t\t255\n',
                  '+static unsigned int q20_oj_guard_ms = 150;']
        wanted += ['+\t__ATTR(%s, S_IRUGO | S_IWUSR, ' % name for name in self.FILES]
        self.assertEqual([line for line in wanted if line not in driver], [])
        # the keys the driver sends and the one it only declares, by their numbers in linux/input.h
        codes = {'KEY_UP': 103, 'KEY_PAGEUP': 104, 'KEY_LEFT': 105, 'KEY_RIGHT': 106, 'KEY_DOWN': 108,
                 'KEY_PAGEDOWN': 109, 'KEY_SELECT': 353}
        self.assertEqual(sorted(re.findall(r'^\+\t\t__set_bit\((KEY_\w+), in->keybit\);$', driver, re.M)), sorted(codes))
        layout = dict(re.findall(r'^key (\d+)\s+(\w+)$', text(DEVICE, 'keylayout', 'q20-trackpad-keys.kl'), re.M))
        self.assertEqual(layout, {'103': 'DPAD_UP', '108': 'DPAD_DOWN', '105': 'DPAD_LEFT', '106': 'DPAD_RIGHT',
                                  '104': 'PAGE_UP', '109': 'PAGE_DOWN', '353': 'DPAD_CENTER'})
        self.assertEqual(sorted(int(code) for code in layout), sorted(codes.values()))
        # one configuration per device, each under the device's name; the pointer side draws an arrow
        def settings(name):
            return [line for line in text(DEVICE, 'idc', name).splitlines() if line and not line.startswith('#')]
        self.assertEqual(settings('BlackBerry_Classic_Trackpad.idc'), ['cursor.mode = pointer', 'device.internal = 1'])
        self.assertEqual(settings('q20-trackpad-keys.idc'), ['device.internal = 1'])
        makefile = text(DEVICE, 'device.mk')
        for source, target in (('idc/BlackBerry_Classic_Trackpad.idc', 'usr/idc/BlackBerry_Classic_Trackpad.idc'),
                               ('idc/q20-trackpad-keys.idc', 'usr/idc/q20-trackpad-keys.idc'),
                               ('keylayout/q20-trackpad-keys.kl', 'usr/keylayout/q20-trackpad-keys.kl')):
            self.assertIn('    $(LOCAL_PATH)/%s:$(TARGET_COPY_OUT_VENDOR)/%s' % (source, target), makefile)
        # policy: the four files have the type the key helper may write, and the properties the type the app sets
        policy = os.path.join(DEVICE, 'sepolicy', 'vendor')
        labels = dict(re.findall(r'^genfscon sysfs /devices/platform/q20-trackpad/(\S+)\s+u:object_r:(\w+):s0$',
                                 text(policy, 'genfs_contexts'), re.M))
        self.assertEqual(labels, dict.fromkeys(self.FILES, 'q20_sysfs_trackpad'))
        self.assertIn('\ntype q20_sysfs_trackpad, sysfs_type, fs_type;\n', text(policy, 'file.te'))
        self.assertIn('\nallow q20_keys q20_sysfs_trackpad:file rw_file_perms;\n', text(policy, 'q20_keys.te'))
        self.assertRegex(text(policy, 'property_contexts'), r'\npersist\.q20\.trackpad\.\s+u:object_r:q20_keys_prop:s0\n')
        # init: one service in the key helper's domain, started at boot and by each property
        blocks = rc_blocks(os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc'))
        self.assertEqual(blocks['service q20-trackpad-apply /vendor/bin/q20-keys.sh trackpad'],
                         ['disabled', 'oneshot', 'user root', 'group root', 'seclabel u:r:q20_keys:s0'])
        for name in self.FILES:
            self.assertEqual(blocks['on property:persist.q20.trackpad.%s=*' % name], ['start q20-trackpad-apply'])
        script = text(self.KEYS_SH)
        self.assertIn('TRACKPAD=${Q20_KEYS_TRACKPAD:-/sys/devices/platform/q20-trackpad}\n', script)
        # the app: the values it stores are ones the script takes, and both languages name every choice
        app = text(DEVICE, 'keysapp', 'src', 'org', 'q20', 'keys', 'MainActivity.java')
        self.assertIn('TRACKPAD_MODE = "persist.q20.trackpad.mode";', app)
        self.assertIn('TRACKPAD_MODES = {"keys", "pointer"};', app)
        self.assertIn('TRACKPAD_THRESHOLD = "persist.q20.trackpad.threshold";', app)
        steps = re.search(r'TRACKPAD_THRESHOLDS = \{([^}]*)\};', app).group(1).replace('"', '').split(', ')
        self.assertEqual(len(steps), 5)
        self.assertTrue(all(4 <= int(step) <= 255 for step in steps), steps)
        self.assertEqual(steps[int(re.search(r'TRACKPAD_THRESHOLD_DEFAULT = (\d);', app).group(1))], '26')
        for folder in ('values', 'values-ko'):
            strings = text(DEVICE, 'keysapp', 'res', folder, 'strings.xml')
            for name, count in (('trackpad_rows', 2), ('trackpad_mode_names', 2), ('trackpad_threshold_names', len(steps))):
                array = re.search(r'<string-array name="%s">(.*?)</string-array>' % name, strings, re.S).group(1)
                self.assertEqual(array.count('<item>'), count, (folder, name))


class SquareScreen(unittest.TestCase):
    """The display density and what was sized for it: the launcher grid, the launcher patch that lays a square
    screen out as portrait, and the lock screen values of the SystemUI overlay."""

    PIXELS = 720
    LAUNCHER = os.path.join(DEVICE, 'overlay', 'packages', 'apps', 'Trebuchet', 'res', 'xml')
    NS = '{http://schemas.android.com/apk/res-auto}'
    PATCH = 'packages_apps_Trebuchet-q20-square-display-is-portrait.patch'

    def text(self, *path):
        with open(os.path.join(DEVICE, *path), encoding='utf-8') as source:
            return source.read()

    def density(self):
        values = re.findall(r'^ro\.sf\.lcd_density=(\d+)$', self.text('vendor.prop'), re.M)
        self.assertEqual(len(values), 1)
        return int(values[0])

    def grids(self):
        import xml.etree.ElementTree as ElementTree
        return ElementTree.parse(os.path.join(self.LAUNCHER, 'device_profiles.xml')).getroot().findall('grid-option')

    def test_one_density_below_the_tablet_layouts(self):
        density = self.density()
        self.assertEqual(density, 193)
        # The build writes TARGET_SCREEN_DENSITY to /system/build.prop; vendor.prop is read after it.
        self.assertEqual(re.findall(r'^TARGET_SCREEN_DENSITY\s*:=\s*(\d+)\s*$', self.text('BoardConfig.mk'), re.M),
                         [str(density)])
        # From sw600dp on, the framework and the apps take their tablet layouts.
        self.assertLess(self.PIXELS * 160 / density, 600)
        self.assertGreaterEqual(self.PIXELS * 160 / (density - 1), 600, 'not the largest screen below sw600dp')
        # No file of the tree sets the density a second time.
        for name in sorted(os.listdir(DEVICE)):
            if name.endswith('.prop') and name != 'vendor.prop':
                self.assertNotIn('ro.sf.lcd_density', [line.split('=')[0] for line in self.text(name).split('\n')], name)
        self.assertIn('Default %d (ro.sf.lcd_density in vendor.prop)' % density,
                      self.text('rootdir', 'etc', 'init.classic.rc'))

    def test_resources_of_the_next_bucket_up(self):
        device = self.text('device.mk')
        self.assertEqual(re.findall(r'^PRODUCT_AAPT_PREF_CONFIG\s*:=\s*(.*)$', device, re.M), ['hdpi'])
        self.assertEqual(re.findall(r'^PRODUCT_AAPT_PREBUILT_DPI\s*:=\s*(.*)$', device, re.M), ['hdpi xhdpi'])
        buckets = {'mdpi': 160, 'hdpi': 240, 'xhdpi': 320}
        self.assertEqual(min((value, name) for name, value in buckets.items() if value >= self.density())[1], 'hdpi')

    def test_launcher_grid_is_the_nearest_default(self):
        density = self.density()
        width = self.PIXELS * 160 / density
        height = (self.PIXELS - round(24 * density / 160)) * 160 / density      # under the 24 dp status bar
        options = []
        for grid in self.grids():
            for option in grid.findall('display-option'):
                if option.get(self.NS + 'canBeDefault') == 'true' and 'phone' in grid.get(self.NS + 'deviceCategory'):
                    far = ((float(option.get(self.NS + 'minWidthDps')) - width) ** 2
                           + (float(option.get(self.NS + 'minHeightDps')) - height) ** 2) ** 0.5
                    options.append((far, grid.get(self.NS + 'name'), option.get(self.NS + 'name')))
        options.sort()
        self.assertEqual(options[0][1:], ('5_by_4', 'Q20 Square'))
        self.assertLess(options[0][0], 1, 'the display-option is not at the size of the screen')
        # InvariantDeviceProfile weights by distance ** -5: the next entry must be far enough to count for nothing.
        self.assertGreater(options[1][0], 100)

    def test_launcher_grid_fits_and_has_its_own_names(self):
        grids = self.grids()
        names = [grid.get(self.NS + 'name') for grid in grids]
        self.assertEqual(len(names), len(set(names)))
        # A phone that stored the earlier grid's name must not find it again (the head of device_profiles.xml).
        self.assertNotIn('4_by_4', names)
        files = [grid.get(self.NS + 'dbFile') for grid in grids]
        self.assertEqual(len(files), len(set(files)), 'two grids that share a database file')
        grid = grids[names.index('5_by_4')]
        columns, rows = int(grid.get(self.NS + 'numColumns')), int(grid.get(self.NS + 'numRows'))
        self.assertEqual((columns, rows, int(grid.get(self.NS + 'numHotseatIcons'))), (5, 4, 5))
        self.assertIsNone(grid.get(self.NS + 'numAllAppsColumns'), 'All apps no longer follows the workspace columns')
        # The default layout is the overlay's own file, and nothing in it lies outside the grid.
        layout = grid.get(self.NS + 'defaultLayoutId')
        self.assertEqual(layout, '@xml/default_workspace_5x4')
        import xml.etree.ElementTree as ElementTree
        prefix = '{http://schemas.android.com/apk/res-auto/com.android.launcher3}'
        items = list(ElementTree.parse(os.path.join(self.LAUNCHER, 'default_workspace_5x4.xml')).getroot())
        self.assertGreater(len(items), 8)
        for item in items:
            x, y = int(item.get(prefix + 'x')), int(item.get(prefix + 'y'))
            if item.get(prefix + 'container') == '-101':
                self.assertEqual((int(item.get(prefix + 'screen')), y), (x, 0))
                self.assertLess(x, columns)
                continue
            self.assertLessEqual(x + int(item.get(prefix + 'spanX', '1')), columns, item.attrib)
            self.assertLessEqual(max(y, 0) + int(item.get(prefix + 'spanY', '1')), rows, item.attrib)   # -1: last row

    def test_launcher_patch(self):
        with open(os.path.join(ANDROID, 'patches', self.PATCH), encoding='utf-8') as source:
            patch = source.read()
        self.assertIn('\nSubject: [PATCH] Launcher: a square display is not landscape\n', patch)
        self.assertNotIn('Signed-off-by', patch)
        files = ['src/com/android/launcher3/util/WindowBounds.java']
        self.assertEqual(re.findall(r'^diff --git a/(\S+) b/\S+$', patch, re.M), files)
        self.assertEqual(re.findall(r'^\+\+\+ b/(\S+)$', patch, re.M), files)
        added = [line[1:].strip() for line in patch.split('\n') if line.startswith('+') and not line.startswith('+++')]
        self.assertIn('if (bounds.width() == bounds.height()) {', added)
        # The grid's comment names the patch its numbers depend on.
        with open(os.path.join(self.LAUNCHER, 'device_profiles.xml'), encoding='utf-8') as source:
            self.assertIn('android/patches/' + self.PATCH, source.read())

    def test_lock_screen_values(self):
        values = overlay_values(DEVICE)
        where = os.path.join('overlay', 'frameworks', 'base', 'packages', 'SystemUI', 'res', 'values', 'dimens.xml')
        expected = {'lock_icon_padding': '22px', 'keyguard_security_view_top_margin': '0dp',
                    'keyguard_password_height': '40dp', 'num_pad_entry_row_margin_bottom': '6dp',
                    'keyguard_eca_top_margin': '6dp', 'keyguard_eca_bottom_margin': '6dp'}
        for name, value in expected.items():
            self.assertEqual(values.get(('dimen', name)), [(where, value)], name)
        # The lock icon's box is 2 x 36 dp at the display's density (LockIconViewController); the padding, in
        # pixels, must leave an icon inside it.
        box = 2 * int(self.density() / 160 * 36)
        self.assertGreaterEqual(box - 2 * 22, box * 0.4)
        # Names of the later Android the values were taken from, which 12L does not have.
        for name in ('keyguard_security_container_padding_top', 'keyguard_security_view_bottom_margin'):
            self.assertNotIn(('dimen', name), values)
        # The PIN pad in dp, bottom to top: the emergency call area between its margins, the pad's bottom margin,
        # four rows of keys with three gaps, the PIN box with its gap (keyguard_pin_view.xml).
        gap = 6
        used = (6 + 87 + 6) + 8 + (4 * 84 + 3 * gap) + (40 + gap)
        self.assertLessEqual(used + 48, int(self.PIXELS * 160 / self.density()) - 24, 'no room for the message line')


class VendorProperties(unittest.TestCase):
    """Every property a file of the device tree puts into /vendor/build.prop has a type vendor_init may set.

    init reads /vendor/build.prop with the rights of vendor_init. When SELinux enforces, a line whose type that
    domain may not set is dropped with one line in the kernel log ("Do not have permissions to set ...") and
    nothing else: the reader of the property sees it unset. A permissive phone sets them all, so the fault shows
    only on the first boot that enforces, and only in a build with the option that adds the file.

    The device tree's own contexts and rules are read from its files. What the rest of the policy says cannot be
    read on this computer; the two tables hold it for the names in use, as the policy built on 2026-12-18 gave
    it (LineageOS 19.1 with device/qcom/sepolicy-legacy). A new property outside them fails here: look its name
    up in the built plat_property_contexts and vendor_property_contexts, and its type among the "set" rules of
    vendor_init in the built policy, before adding a line.
    """

    # type -> None: system/sepolicy/public/vendor_init.te lets vendor_init set it. The other types need a
    # set_prop(vendor_init, ...) of this device tree, which the test looks for.
    PLATFORM = {'bluetooth_audio_hal_prop': None, 'debug_prop': None, 'exported_bluetooth_prop': None,
                'exported_default_prop': None, 'graphics_config_prop': None, 'keyguard_config_prop': None,
                'qemu_hw_prop': None, 'surfaceflinger_prop': None, 'telephony_config_prop': None,
                'vendor_default_prop': None, 'wifi_hal_prop': None}
    # name (or prefix, ending in a dot) -> type, outside the device tree's own property_contexts files
    NAMES = {
        'debug.': 'debug_prop', 'ro.vendor.': 'vendor_default_prop', 'vendor.': 'vendor_default_prop',
        'persist.vendor.': 'vendor_default_prop', 'ro.surface_flinger.': 'surfaceflinger_prop',
        'ro.sf.lcd_density': 'surfaceflinger_prop', 'ro.opengles.version': 'graphics_config_prop',
        'ro.hardware.camera': 'exported_default_prop', 'ro.hardware.egl': 'exported_default_prop',
        'ro.hardware.sensors': 'exported_default_prop', 'ro.bt.bdaddr_path': 'exported_bluetooth_prop',
        'persist.bluetooth.bluetooth_audio_hal.disabled': 'bluetooth_audio_hal_prop',
        'keyguard.no_require_sim': 'keyguard_config_prop', 'qemu.hw.mainkeys': 'qemu_hw_prop',
        'ro.com.android.dataroaming': 'telephony_config_prop',
        'ro.telephony.call_ring.multiple': 'telephony_config_prop',
        'ro.telephony.default_network': 'telephony_config_prop', 'wifi.interface': 'wifi_hal_prop',
        # device/qcom/sepolicy-legacy: types of its own, which only this tree lets vendor_init set
        'debug.sf.nobootanimation': 'boot_animation_prop', 'vendor.rild.libpath': 'vendor_rild_libpath_prop',
    }
    NOT_VENDOR = ('system.prop', os.path.join('perf', 'product.prop'))

    def files(self):
        found = []
        for top, _, names in os.walk(DEVICE):
            found += [os.path.relpath(os.path.join(top, name), DEVICE) for name in names if name.endswith('.prop')]
        return sorted(name for name in found if name not in self.NOT_VENDOR)

    def tree_policy(self):
        contexts, rules = [], set()
        for top, _, names in os.walk(DEVICE):
            for name in names:
                if name == 'property_contexts' or name.endswith('.te'):
                    with open(os.path.join(top, name), encoding='utf-8') as source:
                        lines = [line.split('#')[0].strip() for line in source]
                    if name.endswith('.te'):
                        rules.update(re.findall(r'^set_prop\(vendor_init, (\w+)\)', '\n'.join(lines), re.M))
                    else:
                        for words in (line.split() for line in lines if line):
                            contexts.append((words[0], words[1].split(':')[2], 'exact' in words[2:]))
        return contexts, rules

    def label(self, name, contexts):
        """The type of a property: an exact name before a prefix, the longest prefix first, the device tree's
        contexts and the table together (the build refuses a name that two files label)."""
        table = [(key, kind, not key.endswith('.')) for key, kind in self.NAMES.items()]
        exact = [kind for key, kind, whole in contexts + table if whole and key == name]
        if exact:
            return exact[0]
        prefixes = sorted(((key, kind) for key, kind, whole in contexts + table if not whole and name.startswith(key)),
                          key=lambda pair: -len(pair[0]))
        return prefixes[0][1] if prefixes else None

    def refusals(self, properties, contexts, rules):
        bad = []
        for where, name in properties:
            kind = self.label(name, contexts)
            if kind is None:
                bad.append('%s: %s has no known type (default_prop, unless the built policy says otherwise)' % (where, name))
            elif kind not in self.PLATFORM and kind not in rules:
                bad.append('%s: %s is %s, which vendor_init may not set' % (where, name, kind))
        return bad

    def properties(self):
        found = []
        for name in self.files():
            with open(os.path.join(DEVICE, name), encoding='utf-8') as source:
                for line in source:
                    if line.strip() and not line.startswith('#'):
                        self.assertIn('=', line, name)
                        found.append((name, line.split('=', 1)[0].strip()))
        return found

    def test_every_file_is_known(self):
        """The files the makefiles add to TARGET_VENDOR_PROP are the .prop files this test reads."""
        named = []
        for makefile in ('BoardConfig.mk', os.path.join('modem', 'ril', 'BoardConfigRil.mk')):
            with open(os.path.join(DEVICE, makefile), encoding='utf-8') as source:
                named += re.findall(r'^TARGET_VENDOR_PROP \+= \$\(DEVICE_PATH\)/(.+)$', source.read(), re.M)
        flavour = 'flavour/$(or $(BB2DROID_FLAVOUR),dev).prop'
        self.assertIn(flavour, named)
        named.remove(flavour)
        named += ['flavour/dev.prop', 'flavour/standard.prop']
        self.assertEqual(sorted(os.path.normpath(name) for name in named), self.files())
        with open(os.path.join(DEVICE, 'BoardConfig.mk'), encoding='utf-8') as source:
            board = source.read()
        self.assertIn('TARGET_SYSTEM_PROP += $(DEVICE_PATH)/system.prop\n', board)
        self.assertIn('TARGET_PRODUCT_PROP += $(DEVICE_PATH)/perf/product.prop\n', board)

    def test_vendor_init_may_set_each(self):
        contexts, rules = self.tree_policy()
        properties = self.properties()
        self.assertGreater(len(properties), 30)
        self.assertEqual(self.refusals(properties, contexts, rules), [])
        # What the first enforcing boot refused (2026-12-18) is refused here in the form it then had.
        self.assertEqual(len(self.refusals([('vendor.prop', 'audio.offload.disable'),
                                            ('vendor.prop', 'ro.kernel.ebpf.supported')], contexts, rules)), 2)
        self.assertEqual(self.refusals([('ril.prop', 'vendor.rild.libpath')], contexts,
                                       rules - {'vendor_rild_libpath_prop'}),
                         ['ril.prop: vendor.rild.libpath is vendor_rild_libpath_prop, which vendor_init may not set'])
        self.assertEqual(len(self.refusals([('camera.prop', 'ro.vendor.camera.req.fmq.size')], contexts,
                                           rules - {'q20_camera_prop'})), 1)
        # The two that moved are where their readers are, and nowhere else.
        with open(os.path.join(DEVICE, 'system.prop'), encoding='utf-8') as source:
            system = source.read()
        self.assertIn('\nro.kernel.ebpf.supported=false\n', system)
        self.assertIn('\naudio.offload.disable=1\n', system)
        self.assertFalse([name for _, name in properties if name in ('ro.kernel.ebpf.supported', 'audio.offload.disable')])


# ---------------------------------------------------------------- android/build/make-keys.py

MAKE_KEYS = os.path.join(ANDROID, 'build', 'make-keys.py')
PASSPHRASE = 'correct horse, battery staple'
# The stand-in for macOS's hdiutil. Its state is in the folder FAKE_HDIUTIL names: what it was called with, what
# it was given on standard input, whether the image is attached. The volume it "mounts" is a folder there, never
# anything in /Volumes. Whatever of the passphrase reaches its arguments or its environment is recorded as a leak.
FAKE_HDIUTIL = r"""
import json, os, plistlib, sys
state = os.environ['FAKE_HDIUTIL']
words = sys.argv[1:]
with open(os.path.join(state, 'calls'), 'a') as log:
    log.write(json.dumps(words) + '\n')
secret = sys.stdin.buffer.read() if '-stdinpass' in words else None
probe = os.environ['FAKE_HDIUTIL_PROBE']
if probe in ' '.join(words) or any(probe in value for name, value in os.environ.items() if name != 'FAKE_HDIUTIL_PROBE'):
    open(os.path.join(state, 'leak'), 'w').close()
volume, mark = os.path.join(state, 'volume'), os.path.join(state, 'attached')
def entities():
    return {'system-entities': [{'dev-entry': '/dev/disk9'}, {'dev-entry': '/dev/disk9s1', 'mount-point': volume}]}
if words[:2] == ['info', '-plist']:
    images = [dict(entities(), **{'image-path': open(mark).read()})] if os.path.exists(mark) else []
    sys.stdout.buffer.write(plistlib.dumps({'images': images}))
elif words[0] == 'create':
    image = words[-1]
    if os.path.exists(image):
        sys.exit('hdiutil: create failed - File exists')
    with open(image, 'wb') as target:
        target.write(b'image')
    with open(os.path.join(state, 'secret'), 'wb') as target:
        target.write(secret)
    os.makedirs(volume)
elif words[0] == 'attach':
    with open(os.path.join(state, 'secret'), 'rb') as known:
        if known.read() != secret:
            sys.exit('hdiutil: attach failed - Authentication error')
    with open(mark, 'w') as target:
        target.write(words[-1])
    sys.stdout.buffer.write(plistlib.dumps(entities()))
elif words[0] == 'detach' and words[1] == volume and os.path.exists(mark):
    os.remove(mark)
else:
    sys.exit('hdiutil: not expected: %r' % (words,))
"""
# The stand-in for openssl: files of the right kind with contents of their own, and a record of what it made.
FAKE_OPENSSL = r"""
import base64, json, os, sys
words = sys.argv[1:]
state = os.environ['FAKE_HDIUTIL']
if words == ['version']:
    print('StandInSSL 1.0')
    sys.exit(0)
with open(os.path.join(state, 'openssl'), 'a') as log:
    log.write(json.dumps(words) + '\n')
out = words[words.index('-out') + 1]
if os.environ.get('FAKE_OPENSSL_FAILS') == words[0]:
    sys.exit('stand-in: %s fails' % words[0])
body = os.urandom(600)
with open(out, 'wb') as target:
    if words[0] == 'req':
        target.write(b'-----BEGIN CERTIFICATE-----\n' + base64.encodebytes(b'\x30\x82' + body) + b'-----END CERTIFICATE-----\n')
    else:
        target.write(b'\x30\x82' + body)
"""


class MakeKeys(unittest.TestCase):
    """android/build/make-keys.py with stand-ins for hdiutil and openssl, in a home folder made here; and once with
    the real openssl, into a folder made here. No disk image is made and nothing outside the work folder is touched."""

    def home(self, name):
        root = scratch('keys-%s-%d' % (name, len(os.listdir(W['work']))))
        for folder in ('home', 'bin', 'state'):
            os.makedirs(os.path.join(root, folder))
        for program, text in (('hdiutil', FAKE_HDIUTIL), ('openssl', FAKE_OPENSSL)):
            path = write(os.path.join(root, 'bin', program), '#!%s -B\n%s' % (sys.executable, text))
            os.chmod(path, 0o755)
        return root

    def run_it(self, root, words=(), said=PASSPHRASE + '\n', **more):
        env = dict(os.environ, HOME=os.path.join(root, 'home'), PATH=os.path.join(root, 'bin') + os.pathsep + os.environ['PATH'],
                   FAKE_HDIUTIL=os.path.join(root, 'state'), FAKE_HDIUTIL_PROBE=PASSPHRASE[:12], **more)
        done = subprocess.run([sys.executable, '-B', MAKE_KEYS] + list(words), input=said.encode(), env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text = done.stdout.decode()
        self.assertNotIn(PASSPHRASE[:12], text, 'the passphrase is never said')
        self.assertFalse(os.path.exists(os.path.join(root, 'state', 'leak')), 'the passphrase in an argument or the environment')
        return done.returncode, text

    def calls(self, root, name='calls'):
        path = os.path.join(root, 'state', name)
        if not os.path.exists(path):
            return []
        with open(path) as log:
            return [json.loads(line) for line in log]

    def keys(self, root):
        folder = os.path.join(root, 'state', 'volume', 'keys')
        found = {}
        for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
            with open(os.path.join(folder, name), 'rb') as source:
                found[name] = source.read()
        return found

    def test_a_new_image_with_six_pairs(self):
        root = self.home('new')
        image = os.path.join(root, 'home', '.bb2droid-private', 'bb2droid-keys.dmg')
        status, text = self.run_it(root)
        self.assertEqual(status, 0, text)
        self.assertEqual(os.stat(os.path.dirname(image)).st_mode & 0o777, 0o700)
        self.assertEqual(os.stat(image).st_mode & 0o777, 0o600)
        self.assertEqual(self.calls(root), [
            ['create', '-size', '64m', '-fs', 'APFS', '-encryption', 'AES-256', '-volname', 'bb2droid-keys', '-stdinpass', image],
            ['attach', '-stdinpass', '-plist', image],
            ['detach', os.path.join(root, 'state', 'volume')]])
        with open(os.path.join(root, 'state', 'secret'), 'rb') as given:
            self.assertEqual(given.read(), PASSPHRASE.encode() + b'\0', 'on standard input, ended by a zero byte')
        names = ('releasekey', 'platform', 'shared', 'media', 'networkstack', 'testkey')
        keys = self.keys(root)
        self.assertEqual(sorted(keys), sorted(name + end for name in names for end in ('.pk8', '.x509.pem')),
                         'the pairs and no working file')
        self.assertEqual(os.stat(os.path.join(root, 'state', 'volume', 'keys')).st_mode & 0o777, 0o700)
        self.assertEqual(os.stat(os.path.join(root, 'state', 'volume', 'keys', 'platform.pk8')).st_mode & 0o777, 0o600)
        # what the build's check says is passed on, the platform certificate's SHA-256 among it
        sha = flavour.certificate_sha256(os.path.join(root, 'state', 'volume', 'keys', 'platform.x509.pem'))
        self.assertIn('platform_cert_sha256=%s\n' % sha, text)
        self.assertIn('aosp_test=0\n', text)
        self.assertIn('The volume is detached again.', text)
        self.assertTrue(text.rstrip().endswith('Keep two copies of the image on separate offline media.'))
        # the calls of openssl: per pair a key of RSA 2048 with 65537, a self-signed certificate, the key as PKCS#8 DER
        made = self.calls(root, 'openssl')
        self.assertEqual([words[0] for words in made], ['genpkey', 'req', 'pkcs8'] * 6)
        self.assertEqual(made[0][:7], ['genpkey', '-algorithm', 'RSA', '-pkeyopt', 'rsa_keygen_bits:2048', '-pkeyopt',
                                       'rsa_keygen_pubexp:65537'])
        self.assertEqual([word for word in made[1] if not word.startswith('/') or word.startswith('/CN')],
                         ['req', '-new', '-x509', '-sha256', '-config', '-key', '-out', '-days', '10000', '-subj',
                          '/CN=bb2droid/O=bb2droid'])
        self.assertEqual([word for word in made[2] if not word.startswith('/')],
                         ['pkcs8', '-topk8', '-nocrypt', '-inform', 'PEM', '-outform', 'DER', '-in', '-out'])
        # every working copy of a private key was on the volume
        volume = os.path.join(root, 'state', 'volume') + os.sep
        self.assertTrue(all(word.startswith(volume) for words in made for word in words if word.startswith('/') and not word.startswith('/CN')))

        # A second run: the image is not made again, no key is replaced, and --leave-attached leaves the volume.
        status, text = self.run_it(root, ['--leave-attached'])
        self.assertEqual(status, 0, text)
        self.assertEqual([words[0] for words in self.calls(root)[3:]], ['info', 'attach'])
        self.assertEqual(self.keys(root), keys)
        self.assertIn('no key was missing; nothing was made', text)
        self.assertIn('The volume stays attached at %s.' % volume.rstrip(os.sep), text)
        # A third run finds it attached: no passphrase is read, missing pairs are made, and it stays as it was found.
        for name in ('media.pk8', 'media.x509.pem'):
            os.remove(os.path.join(volume, 'keys', name))
        status, text = self.run_it(root, said='')
        self.assertEqual(status, 0, text)
        self.assertEqual([words[0] for words in self.calls(root)[5:]], ['info'])
        self.assertIn('made media.x509.pem and media.pk8', text)
        self.assertIn('kept as they are: releasekey, platform, shared, networkstack, testkey', text)
        after = self.keys(root)
        self.assertEqual(dict((name, data) for name, data in after.items() if not name.startswith('media.')),
                         dict((name, data) for name, data in keys.items() if not name.startswith('media.')))
        self.assertNotEqual(after['media.pk8'], keys['media.pk8'])
        self.assertIn('The volume stays attached', text)

    def test_what_is_refused(self):
        root = self.home('refused')
        image = os.path.join(root, 'home', '.bb2droid-private', 'bb2droid-keys.dmg')
        for words, said, why in (([], '\n', 'no passphrase was given'), ([], 'short\n', 'at least 8 characters'),
                                 (['--image', os.path.join(root, 'home', 'keys.img')], PASSPHRASE + '\n', 'must be named *.dmg')):
            status, text = self.run_it(root, words, said)
            self.assertEqual(status, 1, text)
            self.assertIn('REFUSED: ', text)
            self.assertIn(why, text)
        self.assertEqual(self.calls(root), [], 'hdiutil was not asked for anything')
        self.assertFalse(os.path.exists(os.path.dirname(image)))
        self.assertEqual(self.run_it(root, ['--keys-folder', root, '--leave-attached'])[0], 2)
        self.assertEqual(self.run_it(root, ['--passphrase', PASSPHRASE])[0], 2, 'no option takes the passphrase')
        # an image that is there is never made again, and the wrong passphrase changes nothing
        self.assertEqual(self.run_it(root)[0], 0)
        keys, calls = self.keys(root), len(self.calls(root))
        status, text = self.run_it(root, said='another passphrase\n')
        self.assertEqual(status, 1, text)
        self.assertIn('REFUSED: hdiutil could not attach the image (is the passphrase right?)', text)
        self.assertNotIn('another passphrase', text)
        self.assertEqual([words[0] for words in self.calls(root)[calls:]], ['info', 'attach'])
        self.assertEqual(self.keys(root), keys)
        # one file of a pair: nothing is made and nothing replaced; the volume is detached again
        folder = os.path.join(root, 'state', 'volume', 'keys')
        os.remove(os.path.join(folder, 'shared.pk8'))
        os.remove(os.path.join(folder, 'testkey.pk8'))
        os.remove(os.path.join(folder, 'testkey.x509.pem'))
        status, text = self.run_it(root)
        self.assertEqual(status, 1, text)
        self.assertIn('holds one file of the pair shared and not the other', text)
        self.assertNotIn('testkey.pk8', self.keys(root))
        self.assertEqual(self.calls(root)[-1][0], 'detach')
        # openssl fails in the middle of a pair: no file of that pair stays, no working copy of the key either
        os.remove(os.path.join(folder, 'shared.x509.pem'))
        status, text = self.run_it(root, FAKE_OPENSSL_FAILS='pkcs8')
        self.assertEqual(status, 1, text)
        self.assertIn('REFUSED: openssl could not write the key shared as PKCS#8: stand-in: pkcs8 fails', text)
        self.assertEqual(sorted(self.keys(root)), sorted(name for name in keys if not name.startswith(('shared.', 'testkey.'))))
        self.assertEqual(self.calls(root)[-1][0], 'detach')

    def test_the_real_openssl_writes_what_the_build_reads(self):
        program = shutil.which('openssl')
        if not program:
            self.skipTest('no openssl here')
        root = scratch('keys-real-%d' % len(os.listdir(W['work'])))
        folder = os.path.join(root, 'keys')
        os.makedirs(folder)
        done = subprocess.run([sys.executable, '-B', MAKE_KEYS, '--keys-folder', folder], stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text = done.stdout.decode()
        self.assertEqual(done.returncode, 0, text)
        self.assertEqual(len(os.listdir(folder)), 12, os.listdir(folder))
        found = flavour.check_keys(flavour.load(), 'standard', 'keys', root)
        self.assertEqual((found['kind'], found['aosp_test'], len(set(found['certificates'].values()))), ('folder', False, 6))
        self.assertIn('platform_cert_sha256=%s\n' % found['platform_cert_sha256'], text)
        for name in found['certificates']:
            with open(os.path.join(folder, name + '.x509.pem'), 'rb') as source:
                pem = source.read()
            self.assertEqual(len(re.findall(rb'-----BEGIN CERTIFICATE-----', pem)), 1, name)
            self.assertNotIn(b'PRIVATE KEY', pem, name)
            der = base64.b64decode(b''.join(pem.split(b'-----')[2].split()))
            # sha256WithRSAEncryption, an RSA key, and the subject's two names
            for part in (bytes.fromhex('06092a864886f70d01010b'), bytes.fromhex('06092a864886f70d010101'), b'bb2droid'):
                self.assertIn(part, der, name)
            self.assertEqual(der.count(b'bb2droid'), 4, 'issuer and subject: CN and O')
            with open(os.path.join(folder, name + '.pk8'), 'rb') as source:
                key = source.read()
            # PKCS#8, not encrypted: SEQUENCE { version 0, AlgorithmIdentifier { rsaEncryption, NULL }, OCTET STRING }
            self.assertEqual((key[:2], key[4:7]), (b'\x30\x82', b'\x02\x01\x00'), name)
            self.assertEqual(key[7:24], bytes.fromhex('300d06092a864886f70d0101010500') + b'\x04\x82', name)
            self.assertEqual(int.from_bytes(key[2:4], 'big'), len(key) - 4, name)
            self.assertTrue(1190 <= len(key) <= 1225, 'an RSA key of 2048 bits (%d bytes)' % len(key))
            self.assertIn(bytes.fromhex('0203010001'), key, 'the exponent 65537')
            self.assertEqual(os.stat(os.path.join(folder, name + '.pk8')).st_mode & 0o077, 0, name)
            # the certificate holds the public half of this key: its modulus is in both
            start = key.index(bytes.fromhex('02820101 00'.replace(' ', ''))) + 5
            self.assertIn(key[start:start + 256], der, name)


if __name__ == '__main__':
    unittest.main(verbosity=1)
