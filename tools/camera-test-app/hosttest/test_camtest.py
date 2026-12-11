#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of tools/camera-test-app (Q20 Camera Test). Run by run.sh.

Static checks, as android/hosttest does for tools/hwtest-app: the manifest asks for the camera permission
and nothing else, has one launcher activity and no backup; the module is an ordinary app; the source has no
logging, network, process or settings call, and writes exactly one kind of file, the still, into the app's
own Pictures folder; Calc.java uses no Android class; build.sh mounts the source volume read-only, does not
create, remove or prune volumes or images, and treats every compiler warning as an error.

Then, when the computer has a JDK, compiles Calc.java with CalcCheck.java and runs the check (build.sh runs
the same check inside the build container on every build). No container, no phone, no network.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ElementTree

HERE = os.path.dirname(os.path.abspath(__file__))
APP = os.path.dirname(HERE)
SRC = os.path.join(APP, 'src')
NS = '{http://schemas.android.com/apk/res/android}'
sys.dont_write_bytecode = True


def text(*path):
    with open(os.path.join(APP, *path), encoding='utf-8') as source:
        return source.read()


def java_sources():
    found = {}
    for top, _, names in os.walk(SRC):
        for name in names:
            if name.endswith('.java'):
                with open(os.path.join(top, name), encoding='utf-8') as source:
                    found[name] = source.read()
    return found


def code(source):
    """Java source without comments, so that a word in a comment does not count."""
    source = re.sub(r'/\*.*?\*/', '', source, flags=re.S)
    return re.sub(r'//[^\n]*', '', source)


class Manifest(unittest.TestCase):
    def test_manifest(self):
        manifest = ElementTree.fromstring(text('AndroidManifest.xml'))
        self.assertEqual(manifest.get('package'), 'org.bb2droid.camtest')
        self.assertIsNone(manifest.get(NS + 'sharedUserId'))
        self.assertIsNone(manifest.get(NS + 'sharedUserLabel'))
        sdk = manifest.find('uses-sdk')
        self.assertEqual((sdk.get(NS + 'minSdkVersion'), sdk.get(NS + 'targetSdkVersion')), ('31', '32'))
        self.assertEqual([element.get(NS + 'name') for element in manifest.iter('uses-permission')],
                         ['android.permission.CAMERA'])
        self.assertEqual(list(manifest.iter('permission')), [])
        application = manifest.find('application')
        self.assertEqual(application.get(NS + 'label'), 'Q20 Camera Test')
        self.assertEqual(application.get(NS + 'allowBackup'), 'false')
        self.assertIsNone(application.get(NS + 'requestLegacyExternalStorage'))
        self.assertEqual([child.tag for child in application], ['activity'])
        activity = application.find('activity')
        self.assertEqual(activity.get(NS + 'name'), '.MainActivity')
        actions = [action.get(NS + 'name') for action in application.iter('action')]
        categories = [category.get(NS + 'name') for category in application.iter('category')]
        self.assertEqual((actions, categories), (['android.intent.action.MAIN'], ['android.intent.category.LAUNCHER']))


class Module(unittest.TestCase):
    def test_module(self):
        bp = re.sub(r'//[^\n]*', '', text('Android.bp'))
        self.assertIn('android_app {', bp)
        self.assertIn('name: "Q20CamTest"', bp)
        self.assertIn('srcs: ["src/**/*.java"]', bp)
        # Signed with the build's default key; nothing that widens what the app may do.
        for word in ('certificate', 'privileged', 'platform_apis', 'presigned', 'android_app_import', 'static_libs'):
            self.assertNotIn(word, bp)

    def test_small_resources(self):
        total = 0
        for top, _, names in os.walk(os.path.join(APP, 'res')):
            for name in names:
                self.assertTrue(name.endswith('.xml'), name)
                total += os.path.getsize(os.path.join(top, name))
        self.assertLess(total, 8192)


class Sources(unittest.TestCase):
    def test_no_logging_network_process_or_settings(self):
        found = []
        for name, source in java_sources().items():
            body = code(source)
            for word in ('android.util.Log', 'Log.', 'System.out', 'System.err', 'printStackTrace', 'FileWriter',
                         'openFileOutput', 'SharedPreferences', 'Runtime.getRuntime', 'ProcessBuilder', 'getIntent',
                         'getSerial', 'ANDROID_ID', 'getMacAddress', 'Socket', 'java.net', 'HttpURLConnection',
                         'Settings.', 'MediaStore', 'getExternalStorageDirectory', 'getExternalStoragePublicDirectory',
                         'RandomAccessFile', 'Files.write', 'Files.newOutputStream', 'putInt', 'putString',
                         'sendBroadcast', 'startService', 'ContentResolver', 'getContentResolver'):
                if word in body:
                    found.append((name, word))
        self.assertEqual(found, [])

    def test_one_file_write_into_the_own_pictures_folder(self):
        writes = [(name, body.count('new FileOutputStream(')) for name, body in
                  ((name, code(source)) for name, source in java_sources().items())]
        self.assertEqual([entry for entry in writes if entry[1]], [('Rig.java', 1)])
        rig = code(text('src', 'org', 'bb2droid', 'camtest', 'Rig.java'))
        self.assertEqual(rig.count('getExternalFilesDir(Environment.DIRECTORY_PICTURES)'), 1)
        self.assertEqual(re.findall(r'getExternal\w*', rig), ['getExternalFilesDir'])
        self.assertIn('new FileOutputStream(new File(dir, name))', rig)

    def test_only_the_camera_permission_is_asked_for(self):
        main = code(text('src', 'org', 'bb2droid', 'camtest', 'MainActivity.java'))
        asked = re.findall(r'requestPermissions\(new String\[\] \{([^}]*)\}', main)
        self.assertTrue(asked)
        self.assertEqual(set(asked), {'Manifest.permission.CAMERA'})

    def test_camera_closed_on_pause(self):
        main = code(text('src', 'org', 'bb2droid', 'camtest', 'MainActivity.java'))
        pause = re.search(r'void onPause\(\) \{(.*?)\n    \}', main, re.S).group(1)
        self.assertIn('rig.stop();', pause)
        rig = code(text('src', 'org', 'bb2droid', 'camtest', 'Rig.java'))
        stop = re.search(r'void stop\(\) \{(.*?)\n    \}', rig, re.S).group(1)
        for step in ('closeNow();', 'closed.await(', 't.quitSafely();', 't.join('):
            self.assertIn(step, stop)
        close = re.search(r'void closeNow\(\) \{(.*?)\n    \}', rig, re.S).group(1)
        for step in ('streams.close();', 'device.close();', 'reader.close();', 'previewSurface.release();'):
            self.assertIn(step, close)

    def test_calc_uses_no_android_class(self):
        calc = text('src', 'org', 'bb2droid', 'camtest', 'Calc.java')
        self.assertEqual(re.findall(r'^import .*$', calc, re.M), [])
        self.assertNotIn('android.', code(calc))


class BuildScript(unittest.TestCase):
    def test_volume_read_only_nothing_created_or_removed(self):
        script = text('build.sh')
        self.assertIn('-v "$VOLUME":/lineage:ro \\\n', script)
        self.assertIn('-v "$HERE":/src:ro \\\n', script)
        self.assertIn('docker volume inspect "$VOLUME"', script)
        for word in ('docker volume rm', 'docker volume create', 'docker volume prune', 'docker system prune',
                     'docker image rm', 'docker image prune', 'docker rmi', 'docker build', 'docker pull'):
            self.assertNotIn(word, script)
        # Every docker command is one of these.
        self.assertEqual(sorted(set(re.findall(r'\bdocker (volume \w+|image \w+|\w+)', re.sub(r'#[^\n]*', '', script)))),
                         ['image inspect', 'run', 'volume inspect'])

    def test_warnings_are_errors(self):
        script = text('build.sh')
        self.assertEqual(len(re.findall(r'^\s*javac .*-Xlint:all -Werror', script, re.M)), 2)
        self.assertIn('org.bb2droid.camtest.CalcCheck', script)

    def test_shell_syntax(self):
        result = subprocess.run(['bash', '-n', os.path.join(APP, 'build.sh')], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)


class Arithmetic(unittest.TestCase):
    def test_calc_check(self):
        javac, java = shutil.which('javac'), shutil.which('java')
        if not javac or not java:
            self.skipTest('no JDK on this computer (build.sh runs the check in the build container)')
        if subprocess.run([javac, '-version'], capture_output=True).returncode != 0:
            self.skipTest('javac does not run on this computer')
        with tempfile.TemporaryDirectory() as out:
            built = subprocess.run([javac, '-encoding', 'UTF-8', '-d', out,
                                    os.path.join(SRC, 'org', 'bb2droid', 'camtest', 'Calc.java'),
                                    os.path.join(HERE, 'CalcCheck.java')], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([java, '-ea', '-cp', out, 'org.bb2droid.camtest.CalcCheck'],
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertRegex(run.stdout, r'CalcCheck: \d+ checks, 0 failed')


if __name__ == '__main__':
    unittest.main(verbosity=2)
