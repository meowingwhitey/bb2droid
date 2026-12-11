#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of the modem agent's settings checks (src/org/q20/modemdata/EnvCheck.java, plain Java):
compiled with a desktop JDK together with EnvCheckTest.java and run. Skipped, with a line saying so,
when javac or java is missing. Also checks that ModemDataApp refuses the file before parsing it and
never logs an address or part of one.

    python3 -I devices/classic/android/device/modem/agent/hosttest/test_envcheck.py
"""

import os
import re
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
AGENT = os.path.dirname(HERE)
SRC = os.path.join(AGENT, 'src', 'org', 'q20', 'modemdata')


class EnvCheckTest(unittest.TestCase):
    def test_checks(self):
        javac, java = shutil.which('javac'), shutil.which('java')
        if not javac or not java:
            self.skipTest('no JDK (javac and java): EnvCheck not compiled')
        work = tempfile.mkdtemp(prefix='b2d-envcheck-')
        self.addCleanup(shutil.rmtree, work, True)
        subprocess.run([javac, '-d', work, os.path.join(SRC, 'EnvCheck.java'), os.path.join(HERE, 'EnvCheckTest.java')],
                       check=True)
        p = subprocess.run([java, '-cp', work, 'org.q20.modemdata.EnvCheckTest'], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=120)
        out = p.stdout.decode()
        self.assertEqual(p.returncode, 0, out)
        self.assertEqual(out.strip(), 'OK')

    def test_app_uses_the_checks_and_logs_no_address(self):
        with open(os.path.join(SRC, 'ModemDataApp.java'), encoding='utf-8') as f:
            app = f.read()
        body = app[app.index('private static LinkProperties linkProperties'):]
        self.assertLess(body.index('refused(env)'), body.index('parseNumericAddress'))
        for name in ('EnvCheck.iface', 'EnvCheck.ipv4', 'EnvCheck.ipv6', 'EnvCheck.dnsList', 'EnvCheck.prefix'):
            self.assertIn(name, app)
        for line in app.splitlines():
            if 'Log.' in line:
                self.assertNotRegex(line, r'getAddress\(\)\[|getHostAddress|lp\.toString|\.x\.x|"IPV4"\)|"DNS4"\)', line)
        self.assertIsNone(re.search(r'Log\.[a-z]\(TAG, [^;]*\blp\b[^.]', app))


if __name__ == '__main__':
    unittest.main(verbosity=2)
