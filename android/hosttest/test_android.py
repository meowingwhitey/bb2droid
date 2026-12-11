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
bash): "q20-boot.sh firmware-import" against card images with a firmware area made here, and
q20-bt-addr.sh. A copy of each script has its device paths pointed into a scratch folder; setprop,
getprop and log are stand-ins. The files in the firmware area are made-up bytes with a pin list of
their own; no BlackBerry file is used. Also runs install-device-tree.sh against a fake source tree.

No sleeps, no timeouts, nothing from the clock.
"""
import base64
import gzip
import hashlib
import io
import json
import os
import re
import shutil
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


class Implementation(unittest.TestCase):
    rc = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.rc')
    usb_rc = os.path.join(DEVICE, 'rootdir', 'etc', 'init.classic.usb.rc')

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
        blocks = dict(rc_blocks(self.rc), **rc_blocks(self.usb_rc))
        starts = {'q20-acm-shell': 0, 'q20-acm-guard': 0, 'q20-logkmsg': 0, 'q20-gltest': 0}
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


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def stand_in(slot, variant=''):
    """Made-up bytes in place of BB10's file of a slot (sizes of the order of the real ones)."""
    return noise('stand-in %s%s' % (slot, variant),
                 {'wifi-fw': 40000, 'wifi-cal': 1831, 'bt-patch': 5529, 'gpu-pm4p5': 9220}[slot])


def firmware_area(files, lines=None, first='bb2droid-firmware-area 1'):
    """MiB 1-3 of a card as installer/phone/firmware.sh composes them: a text header, each file at a 4 KiB boundary."""
    body, header, at = bytearray(3 << 20), [], 4096
    for slot in SLOTS:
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


def made_up(first, rest='11'):
    """A made-up address of six pairs (put together here, so that the file holds no address-shaped text)."""
    return ':'.join([first] + [rest] * 5)


class BluetoothAddress(unittest.TestCase):
    """bluetooth/q20-bt-addr.sh: the local address made once on this phone (rule B), the command-line one (rule A)."""

    def phone(self):
        root = scratch('bt-%s-%d' % (self.id().rsplit('.', 1)[-1], len(os.listdir(W['work']))))
        os.makedirs(os.path.join(root, 'data'))
        tool(os.path.join(root, 'bin'), 'getprop', 'sed -n "s/^$1=//p" %s/props 2>/dev/null\n' % root)
        tool(os.path.join(root, 'bin'), 'log', 'shift 4; echo "$*" >> %s/log\n' % root)
        local_copy(BT_ADDR_SH, root, {'/data/vendor/bluetooth': root + '/data',
                                      'PATH=/vendor/bin:/vendor/xbin': 'PATH=%s/bin:%s' % (root, os.environ['PATH'])},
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
    """tools/hwtest-app as the build takes it: in every image, an ordinary app, nothing written or logged."""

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
        self.assertIn('vendor: true', bp)
        # Signed with the build's default key; nothing that widens what the app may do.
        for word in ('certificate', 'privileged', 'platform_apis', 'presigned', 'android_app_import'):
            self.assertNotIn(word, bp)

    def test_manifest(self):
        import xml.etree.ElementTree as ElementTree
        ns = '{http://schemas.android.com/apk/res/android}'
        manifest = ElementTree.fromstring(self.text('AndroidManifest.xml'))
        self.assertEqual(manifest.get('package'), 'org.bb2droid.hwtest')
        self.assertIsNone(manifest.get(ns + 'sharedUserId'))
        self.assertEqual(sorted(element.get(ns + 'name') for element in manifest.iter('uses-permission')),
                         ['android.permission.ACCESS_NETWORK_STATE', 'android.permission.ACCESS_WIFI_STATE',
                          'android.permission.HIGH_SAMPLING_RATE_SENSORS', 'android.permission.RECORD_AUDIO',
                          'android.permission.VIBRATE'])
        application = manifest.find('application')
        self.assertEqual(application.get(ns + 'allowBackup'), 'false')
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
            'mount tmpfs tmpfs %s nosuid nodev noexec mode=0755,uid=0,gid=0,size=8m,context=u:object_r:firmware_file:s0' % TMPFS,
            'exec u:r:su:s0 root root -- /system/bin/sh /vendor/bin/q20-boot.sh firmware-import',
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
        # Both boot configurations register the UART the HAL needs.
        for name in ('default.json', 'development.json'):
            with open(os.path.join(ROOT, 'devices', 'classic', 'boot', name), encoding='utf-8') as source:
                words = [word for word in json.load(source)['cmdline'].split() if word.startswith('q20_bt=')]
            self.assertEqual(words[-1:], ['q20_bt=on'], name)

    def test_sensor_features(self):
        device = self.text('device.mk')
        start = device.index('ifeq ($(Q20_WITH_SENSORS),true)')
        block = device[start:device.index('\nendif', start)]
        for feature in ('accelerometer', 'compass', 'gyroscope', 'light', 'proximity'):
            self.assertIn('frameworks/native/data/etc/android.hardware.sensor.%s.xml:$(TARGET_COPY_OUT_VENDOR)/etc/'
                          'permissions/android.hardware.sensor.%s.xml' % (feature, feature), block, feature)


if __name__ == '__main__':
    unittest.main(verbosity=1)
