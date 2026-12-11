#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""The two image flavours, standard and dev, and the folder of signing keys.

devices/classic/android/flavours.json is the one definition of what each flavour is. This module
reads it for android/build/build.sh (inside the build container) and for tools/release/assemble.py
(on the computer). Python 3.8 or later, standard library only.

  flavour.py names                           the flavour names, one per line
  flavour.py get FLAVOUR KEY                 one string value of a flavour (e.g. ramdisk)
  flavour.py switches FLAVOUR                check the Q20_* build switches in the environment
                                             against the flavour; print NAME=value lines to export
  flavour.py check-keys FLAVOUR KEYS --root SOURCE
                                             check a signing key folder for the flavour; print
                                             what was found as NAME=value lines
  flavour.py link-aosp-test-keys --root SOURCE
                                             make the folder of links to the AOSP test keys that
                                             KEYS=aosp-test uses (dev only)
  flavour.py record --flavour F --root SOURCE --product-out DIR --keys KEYS --lunch L
                    --targets "T ..." --out FILE
                                             write the build record (see below)
  flavour.py tree-state FOLDER               hash of an installed device tree

KEYS is a folder relative to the source tree root, the word "aosp-test" (links to the AOSP test
keys under another name, so that the signing path runs as it does with real keys), or empty (the
build's default, the AOSP test keys). A key folder holds <name>.x509.pem and <name>.pk8 for every
name in signing.key_names of flavours.json, as development/tools/make_key writes them.

Of a key folder only the certificates (*.x509.pem) are read; of the private keys (*.pk8) only
their presence is checked.

The build record (bb2droid-build.json next to the images) says which flavour, switches and keys an
image was built with, the SHA-256 of each image built, the file lists of those images, the
certificate of every app and the state of the device tree. tools/release/assemble.py compares it
with the images it is given.

Exit status: 0, 3 when a check refuses (the reason on standard error), 2 for a usage error.
"""
import base64
import hashlib
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPOSITORY = os.path.dirname(os.path.dirname(HERE))
DEFINITION = os.path.join('devices', 'classic', 'android', 'flavours.json')
# What install-device-tree.sh puts into device/blackberry/classic of the source tree besides the
# device folder itself: two files of devices/classic/android/graphics, in graphics/, and the files
# of tools/hwtest-app that the build compiles into the hardware test app (folders whole), in
# hwtest-app/ (HWTEST_FILES of install-device-tree.sh).
GRAPHICS_FILES = ('BoardConfigGraphics.mk', 'proprietary-files-graphics.txt')
HWTEST_APP_FILES = ('Android.bp', 'AndroidManifest.xml', 'res', 'src')
HWTEST_APP_FOLDER = 'hwtest-app'
# The camera test app: the same files of tools/camera-test-app, in camera-test-app/ (CAMTEST_DIR of
# install-device-tree.sh).
CAMTEST_APP_FOLDER = 'camera-test-app'
# Repository folder under tools/ -> folder of the device tree, for each app the build compiles.
APP_FOLDERS = (('hwtest-app', HWTEST_APP_FOLDER), ('camera-test-app', CAMTEST_APP_FOLDER))
# Which image each build goal makes, and the file list the build writes next to it.
IMAGE_GOALS = {'systemimage': ('system.img',), 'vendorimage': ('vendor.img',), 'ramdisk': ('ramdisk.img',),
               'droid': ('system.img', 'vendor.img', 'ramdisk.img'),
               'droidcore': ('system.img', 'vendor.img', 'ramdisk.img')}
FILE_LISTS = {'system.img': 'installed-files.txt', 'vendor.img': 'installed-files-vendor.txt',
              'ramdisk.img': 'installed-files-ramdisk.txt'}
SHA256 = re.compile(r'[0-9a-f]{64}\Z')
NAME = re.compile(r'[a-z][a-z0-9_]{0,31}\Z')
BLOCK = 1 << 24


class Refused(Exception):
    pass


# ---------------------------------------------------------------- the definition

def load(path=None):
    """flavours.json, checked for form. Raises Refused when it is malformed."""
    path = path or os.path.join(REPOSITORY, DEFINITION)
    try:
        with open(path, encoding='utf-8') as source:
            data = json.load(source)
    except (OSError, ValueError) as problem:
        raise Refused('cannot read %s: %s' % (path, problem))
    if not isinstance(data, dict) or data.get('schema') != 1:
        raise Refused('%s: schema 1 expected' % path)
    flavours = data.get('flavours')
    if not isinstance(flavours, dict) or not flavours:
        raise Refused('%s: no flavours' % path)
    for name, flavour in flavours.items():
        where = '%s: flavour %s' % (path, name)
        if not NAME.match(name) or not isinstance(flavour, dict):
            raise Refused('%s: bad name or entry' % where)
        for key in ('summary', 'boot_config'):
            if not isinstance(flavour.get(key), str) or not flavour[key]:
                raise Refused('%s: %s must be a text' % (where, key))
        if flavour.get('ramdisk') not in ('plain', 'debug'):
            raise Refused('%s: ramdisk must be plain or debug' % where)
        if flavour.get('signing') not in ('own-keys', 'any'):
            raise Refused('%s: signing must be own-keys or any' % where)
        if flavour.get('build_record') not in ('required', 'optional'):
            raise Refused('%s: build_record must be required or optional' % where)
        if not isinstance(flavour.get('release_kernel'), bool):
            raise Refused('%s: release_kernel must be true or false' % where)
        for key in ('fixed_switches', 'image_properties', 'init_defaults', 'on_the_phone'):
            value = flavour.get(key)
            if not isinstance(value, dict) or not all(isinstance(k, str) and isinstance(v, str) for k, v in value.items()):
                raise Refused('%s: %s must map names to texts' % (where, key))
        for key, fields in (('forbidden_files', ('path',)), ('forbidden_command_line', ('pattern',)),
                            ('kernel_config', ('option', 'want'))):
            entries = flavour.get(key)
            if not isinstance(entries, list) or not all(
                    isinstance(entry, dict) and set(entry) == set(fields + ('why',)) and all(isinstance(v, str) and v
                                                                                            for v in entry.values())
                    for entry in entries):
                raise Refused('%s: %s must be a list of {%s, why}' % (where, key, ', '.join(fields)))
            if key == 'forbidden_command_line':
                for entry in entries:
                    try:
                        re.compile(entry['pattern'])
                    except re.error:
                        raise Refused('%s: bad pattern %r' % (where, entry['pattern']))
    signing = data.get('signing')
    if not isinstance(signing, dict):
        raise Refused('%s: no signing section' % path)
    names = signing.get('key_names')
    if not isinstance(names, list) or not names or not all(isinstance(n, str) and NAME.match(n) for n in names) \
            or signing.get('default_key') not in names or 'platform' not in names:
        raise Refused('%s: signing.key_names must name the keys, default_key and platform among them' % path)
    for key in ('folder_in_source_tree', 'aosp_test_folder', 'aosp_test_link_folder'):
        if not isinstance(signing.get(key), str) or not relative_and_inside(signing[key]):
            raise Refused('%s: signing.%s must be a path inside the source tree' % (path, key))
    certificates = signing.get('aosp_test_certificates')
    if not isinstance(certificates, dict) or 'platform' not in certificates or \
            not all(isinstance(v, str) and SHA256.match(v) for v in certificates.values()):
        raise Refused('%s: signing.aosp_test_certificates must map key names to SHA-256 values' % path)
    entries = data.get('not_for_publication')
    if not isinstance(entries, list) or not all(isinstance(e, dict) and set(e) == {'path', 'why'} for e in entries):
        raise Refused('%s: not_for_publication must be a list of {path, why}' % path)
    return data


def flavour(definition, name):
    if name not in definition['flavours']:
        raise Refused('unknown flavour %r (one of: %s)' % (name, ', '.join(sorted(definition['flavours']))))
    return definition['flavours'][name]


def relative_and_inside(path):
    clean = os.path.normpath(path)
    return bool(path) and not os.path.isabs(path) and clean != '..' and not clean.startswith('..' + os.sep)


# ---------------------------------------------------------------- build switches

def switches(definition, name, environ):
    """The switches to export for a flavour. Refuses a switch the flavour fixes to another value."""
    fixed = flavour(definition, name)['fixed_switches']
    for key, value in sorted(fixed.items()):
        if key in environ and environ[key] != value:
            raise Refused('the %s flavour builds with %s=%s; the environment has %s=%s' % (name, key, value, key, environ[key]))
    return dict(fixed)


# ---------------------------------------------------------------- keys

def certificate_sha256(path):
    """SHA-256 of the DER form of a certificate file (PEM with one certificate, or DER)."""
    try:
        with open(path, 'rb') as source:
            data = source.read()
    except OSError:
        raise Refused('cannot read the certificate %s' % path)
    found = re.search(rb'-----BEGIN CERTIFICATE-----([A-Za-z0-9+/=\s]+)-----END CERTIFICATE-----', data)
    if found:
        try:
            data = base64.b64decode(b''.join(found.group(1).split()), validate=True)
        except ValueError:
            raise Refused('%s: the PEM block does not decode' % path)
    if data[:1] != b'\x30' or len(data) < 64:
        raise Refused('%s is not a certificate (PEM or DER)' % path)
    return hashlib.sha256(data).hexdigest()


def key_files(definition, keys, root):
    """(kind, folder the build signs from, {name: (certificate path, private key path)}) for KEYS.

    For aosp-test the files are those of the AOSP folder that the links point at, so that the
    check can run before the links exist."""
    signing = definition['signing']
    if keys in ('', 'aosp-test'):
        source = signing['aosp_test_folder']
        folder = source if keys == '' else signing['aosp_test_link_folder']
        kind = 'build-default' if keys == '' else 'aosp-test'
        # The AOSP folder calls its default key testkey.
        names = dict((name, 'testkey' if name == signing['default_key'] else name) for name in signing['key_names'])
    else:
        if not relative_and_inside(keys):
            raise Refused('the key folder must be given relative to the source tree root, inside it (got %s)' % keys)
        source = folder = keys
        kind = 'folder'
        names = dict((name, name) for name in signing['key_names'])
    base = os.path.join(root, source)
    if not os.path.isdir(base):
        raise Refused('the key folder %s does not exist in the source tree' % source)
    files = dict((name, (os.path.join(base, stem + '.x509.pem'), os.path.join(base, stem + '.pk8')))
                 for name, stem in names.items())
    return kind, folder, files


def check_keys(definition, name, keys, root):
    """What a key folder holds, checked for the flavour. Never opens a private key."""
    policy = flavour(definition, name)['signing']
    signing = definition['signing']
    if policy == 'own-keys' and keys in ('', 'aosp-test'):
        raise Refused('the %s flavour is signed with your own keys: give the key folder (BB2DROID_SIGNING_KEYS). '
                      'android/README.md says how to make one' % name)
    kind, folder, files = key_files(definition, keys, root)
    missing = sorted(os.path.basename(path) for pair in files.values() for path in pair if not os.path.isfile(path))
    if missing:
        raise Refused('the key folder %s lacks %s (key names: %s; each as .x509.pem and .pk8)'
                      % (folder, ', '.join(missing), ', '.join(signing['key_names'])))
    certificates = dict((key, certificate_sha256(pair[0])) for key, pair in files.items())
    known = set(signing['aosp_test_certificates'].values())
    public = sorted(key for key, value in certificates.items() if value in known)
    if policy == 'own-keys':
        if public:
            raise Refused('the %s flavour must not be signed with the public AOSP test keys; the certificate of %s in %s '
                          'is one of them' % (name, ', '.join(public), folder))
        seen = {}
        for key in sorted(certificates):
            if certificates[key] in seen:
                raise Refused('%s and %s in %s are the same certificate; every key of the set must be its own '
                              '(an app signed with the default key would otherwise get the rights of %s)'
                              % (seen[certificates[key]], key, folder, seen[certificates[key]]))
            seen[certificates[key]] = key
    return {'kind': kind, 'folder': folder, 'certificates': certificates,
            'platform_cert_sha256': certificates['platform'], 'aosp_test': bool(public)}


def link_aosp_test_keys(definition, root):
    """The folder of relative links named like a key folder that point at the AOSP test keys."""
    signing = definition['signing']
    target = os.path.join(root, signing['aosp_test_link_folder'])
    _, _, files = key_files(definition, 'aosp-test', root)
    if os.path.lexists(target):
        if not os.path.isdir(target) or os.path.islink(target) or any(
                not os.path.islink(os.path.join(target, entry)) for entry in os.listdir(target)):
            raise Refused('%s exists and holds something other than links; not touching it' % target)
        for entry in os.listdir(target):
            os.unlink(os.path.join(target, entry))
    else:
        os.makedirs(target)
    for name, pair in sorted(files.items()):
        for path, suffix in zip(pair, ('.x509.pem', '.pk8')):
            os.symlink(os.path.relpath(path, target), os.path.join(target, name + suffix))
    return signing['aosp_test_link_folder']


# ---------------------------------------------------------------- device tree state

def tree_state(entries):
    """SHA-256 over (relative path, content) pairs, in path order."""
    digest = hashlib.sha256()
    for relative, path in sorted(entries):
        with open(path, 'rb') as source:
            digest.update(relative.replace(os.sep, '/').encode() + b'\0' +
                          hashlib.sha256(source.read()).hexdigest().encode() + b'\n')
    return digest.hexdigest()


def installed_tree_entries(folder):
    """Every file of an installed device tree (device/blackberry/classic of the source tree)."""
    entries = []
    for top, folders, names in os.walk(folder):
        folders.sort()
        for entry in names:
            path = os.path.join(top, entry)
            if os.path.isfile(path):
                entries.append((os.path.relpath(path, folder), path))
    if not entries:
        raise Refused('no device tree at %s' % folder)
    return entries


def repository_tree_entries(repository=REPOSITORY):
    """The same files as install-device-tree.sh would install them from this repository."""
    entries = installed_tree_entries(os.path.join(repository, 'devices', 'classic', 'android', 'device'))
    graphics = os.path.join(repository, 'devices', 'classic', 'android', 'graphics')
    entries += [(os.path.join('graphics', entry), os.path.join(graphics, entry)) for entry in GRAPHICS_FILES]
    for tools_folder, tree_folder in APP_FOLDERS:
        app = os.path.join(repository, 'tools', tools_folder)
        for entry in HWTEST_APP_FILES:
            path = os.path.join(app, entry)
            if os.path.isdir(path):
                entries += [(os.path.join(tree_folder, entry, relative), source)
                            for relative, source in installed_tree_entries(path)]
            else:
                entries.append((os.path.join(tree_folder, entry), path))
    return entries


# ---------------------------------------------------------------- build record

def read_properties(path):
    values = {}
    if os.path.isfile(path):
        with open(path, encoding='utf-8', errors='replace') as source:
            for line in source:
                line = line.strip()
                if '=' in line and not line.startswith('#'):
                    key, value = line.split('=', 1)
                    values[key] = value
    return values


def file_hash(path):
    digest, size = hashlib.sha256(), 0
    with open(path, 'rb') as source:
        while True:
            block = source.read(BLOCK)
            if not block:
                return digest.hexdigest(), size
            digest.update(block)
            size += len(block)


def file_list(path):
    """Paths of an installed-files*.txt ("<size>  <path>" per line), sorted."""
    paths = []
    with open(path, encoding='utf-8', errors='replace') as source:
        for line in source:
            parts = line.split(None, 1)
            if len(parts) == 2 and parts[0].isdigit():
                paths.append(parts[1].strip())
    return sorted(paths)


def apk_certificates(product_out, installed=None):
    """{app file name: certificate} from the newest APK certificate list of the build.

    The list names every app module the build knows, test apps included; with installed (a set of
    file names) only those are kept."""
    folder = os.path.join(product_out, 'obj', 'PACKAGING', 'apkcerts_intermediates')
    lists = sorted((os.path.getmtime(os.path.join(folder, entry)), entry)
                   for entry in (os.listdir(folder) if os.path.isdir(folder) else []) if '-apkcerts' in entry)
    if not lists:
        return None
    result = {}
    with open(os.path.join(folder, lists[-1][1]), encoding='utf-8', errors='replace') as source:
        for line in source:
            name = re.search(r'\bname="([^"]+)"', line)
            certificate = re.search(r'\bcertificate="([^"]*)"', line)
            if name and certificate and (installed is None or name.group(1) in installed):
                result[name.group(1)] = certificate.group(1)
    return result


def installed_apks(images):
    """File names of the apps in the file lists of the images."""
    return set(os.path.basename(path) for entry in images.values() for path in (entry['files'] or [])
               if path.endswith('.apk'))


def record(definition, name, root, product_out, keys, lunch, targets, environ):
    flavour(definition, name)
    signing = check_keys(definition, name, keys, root)
    images = {}
    for goal in targets:
        for image in IMAGE_GOALS.get(goal, ()):
            path = os.path.join(product_out, image)
            if image not in images and os.path.isfile(path):
                sha256, size = file_hash(path)
                listed = os.path.join(product_out, FILE_LISTS[image])
                images[image] = {'sha256': sha256, 'size': size,
                                 'files': file_list(listed) if os.path.isfile(listed) else None}
    system = read_properties(os.path.join(product_out, 'system', 'build.prop'))
    vendor = read_properties(os.path.join(product_out, 'vendor', 'build.prop'))
    properties = dict((key, system[key]) for key in ('ro.build.type', 'ro.build.tags') if key in system)
    for key in sorted(flavour(definition, name)['image_properties']):
        if key in vendor or key in system:
            properties[key] = vendor.get(key, system.get(key))
    switches_used = dict((key, value) for key, value in environ.items()
                         if key.startswith('Q20_') or key in ('BB2DROID_FLAVOUR', 'BB2DROID_SIGNING_KEYS'))
    tree = os.path.join(root, 'device', 'blackberry', 'classic')
    return {
        'schema': 1,
        'flavour': name,
        'lunch': lunch,
        'targets': list(targets),
        'switches': dict(sorted(switches_used.items())),
        'signing': signing,
        'properties': properties,
        'device_tree_sha256': tree_state(installed_tree_entries(tree)) if os.path.isdir(tree) else None,
        'images': images,
        'apk_certificates': apk_certificates(product_out, installed_apks(images)),
    }


def read_record(path):
    """A build record, checked for form. Raises Refused."""
    try:
        with open(path, encoding='utf-8') as source:
            data = json.load(source)
    except (OSError, ValueError) as problem:
        raise Refused('cannot read the build record %s: %s' % (path, problem))
    if not isinstance(data, dict) or data.get('schema') != 1 or not isinstance(data.get('images'), dict) \
            or not isinstance(data.get('signing'), dict) or not isinstance(data.get('flavour'), str):
        raise Refused('%s is not a build record (schema 1)' % path)
    for image, entry in data['images'].items():
        if not isinstance(entry, dict) or not SHA256.match(str(entry.get('sha256', ''))) \
                or not isinstance(entry.get('size'), int):
            raise Refused('the build record %s has a malformed entry for %s' % (path, image))
    return data


# ---------------------------------------------------------------- command line

def main(arguments=None):
    arguments = list(sys.argv[1:] if arguments is None else arguments)

    def option(flag, default=None):
        if flag in arguments:
            at = arguments.index(flag)
            if at + 1 >= len(arguments):
                raise SystemExit(2)
            value = arguments[at + 1]
            del arguments[at:at + 2]
            return value
        return default

    try:
        if not arguments:
            sys.stderr.write(__doc__)
            return 2
        command = arguments.pop(0)
        definition_path = option('--definition')
        definition = load(definition_path)
        root = option('--root', '/lineage')
        if command == 'names' and not arguments:
            print('\n'.join(sorted(definition['flavours'])))
        elif command == 'get' and len(arguments) == 2:
            value = flavour(definition, arguments[0]).get(arguments[1])
            if not isinstance(value, str):
                raise Refused('%s is not a text value of a flavour' % arguments[1])
            print(value)
        elif command == 'switches' and len(arguments) == 1:
            for key, value in sorted(switches(definition, arguments[0], os.environ).items()):
                print('%s=%s' % (key, value))
        elif command == 'check-keys' and len(arguments) == 2:
            found = check_keys(definition, arguments[0], arguments[1], root)
            print('kind=%s' % found['kind'])
            print('folder=%s' % found['folder'])
            print('platform_cert_sha256=%s' % found['platform_cert_sha256'])
            print('aosp_test=%d' % found['aosp_test'])
        elif command == 'link-aosp-test-keys' and not arguments:
            print(link_aosp_test_keys(definition, root))
        elif command == 'tree-state' and len(arguments) == 1:
            print(tree_state(installed_tree_entries(arguments[0])))
        elif command == 'record':
            name, out = option('--flavour'), option('--out')
            product_out, keys = option('--product-out'), option('--keys', '')
            lunch, targets = option('--lunch', ''), option('--targets', '').split()
            if arguments or not (name and out and product_out):
                sys.stderr.write('record needs --flavour, --product-out and --out\n')
                return 2
            data = record(definition, name, root, product_out, keys, lunch, targets, os.environ)
            with open(out + '.part', 'w', encoding='utf-8') as target:
                json.dump(data, target, indent=1, sort_keys=True)
                target.write('\n')
            os.replace(out + '.part', out)
            print('build record: %s (%s, %d images)' % (out, name, len(data['images'])))
        else:
            sys.stderr.write('usage error; run without arguments for the usage\n')
            return 2
    except Refused as problem:
        sys.stderr.write('REFUSED: %s\n' % problem)
        return 3
    return 0


if __name__ == '__main__':
    sys.exit(main())
