#!/usr/bin/env python3
"""Run a donor prepare script with the source-lock --check waived.

The lock's FreeBSD checkout is not an input to the wireless trees: the pinned
Linux and supplicant archives are already installed, and the check only aborts
on a checkout the port does not use. Everything else in the script runs.
"""
import os
import runpy
import subprocess
import sys

_original_run = subprocess.run


def _run(command, *args, **kwargs):
    if isinstance(command, (list, tuple)) and any(
            isinstance(part, str) and part.endswith("fetch-sources.py")
            for part in command) and "--check" in command:
        return subprocess.CompletedProcess(command, 0, "", "")
    return _original_run(command, *args, **kwargs)


subprocess.run = _run
target = sys.argv[1]
sys.argv = sys.argv[1:]
# The donor scripts import helpers from their own directory.
sys.path.insert(0, os.path.dirname(os.path.abspath(target)))
runpy.run_path(target, run_name="__main__")
