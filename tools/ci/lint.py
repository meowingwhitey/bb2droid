#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Lint of the tracked shell and Python scripts.

    python3 -I tools/ci/lint.py [--list]

Shell scripts (a `.sh` name, or a first line `#!...sh`, `#!...bash`, `#!...ksh`):
  - `bash -n` for bash scripts, `sh -n` for the others;
  - ShellCheck at severity `error` (`shellcheck -S error -f gcc`). A script without a
    `#!` line needs a `# shellcheck shell=...` directive.
Python scripts (a `.py` name, or a first line `#!...python...`):
  - they compile with the Python that runs this script;
  - ruff reports nothing under the pyflakes rules of ruff.toml (unused imports and
    names, undefined names).

The level is deliberately the one the tree passes today; warnings and style are not gated.
ShellCheck and ruff must be installed (tools/ci/setup.sh); a missing tool is a failure,
not a skip. --list prints the scripts found and their kind.
"""

import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cilib  # noqa: E402


def kind_of(path):
    first = cilib.read(path).split(b'\n', 1)[0].decode('latin-1')
    program = ''
    if first.startswith('#!'):
        words = first[2:].split()
        if words:
            program = os.path.basename(words[0])
            if program == 'env' and len(words) > 1:
                program = words[1]
    if program.startswith('python') or (not program and path.endswith('.py')):
        return 'python'
    if program == 'bash':
        return 'bash'
    if program in ('sh', 'ksh', 'dash') or (not program and path.endswith('.sh')):
        return 'sh'
    return None


def run(command):
    done = subprocess.run(command, cwd=cilib.ROOT, capture_output=True, text=True)
    return done.returncode, (done.stdout + done.stderr).strip()


def main():
    scripts = {}
    for path in cilib.tracked_files():
        kind = kind_of(path)
        if kind:
            scripts.setdefault(kind, []).append(path)
    if '--list' in sys.argv[1:]:
        for kind in sorted(scripts):
            for path in scripts[kind]:
                print(kind, path)
        return
    result = cilib.Result('lint')
    shell = scripts.get('sh', []) + scripts.get('bash', [])
    python = scripts.get('python', [])

    for kind in ('sh', 'bash'):
        for path in scripts.get(kind, []):
            code, output = run([kind, '-n', path])
            if code:
                result.fail('%s: %s -n: %s' % (path, kind, output.replace('\n', ' | ')))

    if shutil.which('shellcheck') is None:
        result.fail('shellcheck is not installed')
    elif shell:
        code, output = run(['shellcheck', '-S', 'error', '-f', 'gcc'] + shell)
        for line in output.splitlines():
            result.fail(line)
        if code and not output:
            result.fail('shellcheck ended with status %d' % code)

    for path in python:
        try:
            compile(cilib.read(path), path, 'exec', dont_inherit=True)
        except (SyntaxError, ValueError) as error:
            result.fail('%s:%s: does not compile: %s'
                        % (path, getattr(error, 'lineno', '?'), getattr(error, 'msg', error)))
    # ruff is a binary package: setup.sh puts it in the venv beside the Python that
    # runs this script, and run.sh also puts that folder first in PATH.
    ruff = shutil.which('ruff') or os.path.join(
        os.path.dirname(os.path.abspath(sys.executable)), 'ruff')
    if not os.path.exists(ruff):
        result.fail('ruff is not installed (run tools/ci/setup.sh)')
    elif python:
        code, output = run([ruff, 'check', '--no-cache', '--output-format=concise']
                           + python)
        findings = [line for line in output.splitlines()
                    if line.split(':', 1)[0] in python and ':' in line]
        for line in findings:
            result.fail(line)
        if code and not findings:
            result.fail('ruff ended with status %d: %s' % (code, output.replace('\n', ' | ')))
    result.finish('%d shell scripts, %d Python scripts' % (len(shell), len(python)))


if __name__ == '__main__':
    main()
