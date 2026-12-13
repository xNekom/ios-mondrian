#!/usr/bin/env python3
"""Fetch the pinned wpa_supplicant archive the donor's crypto providers need.

  tools/wifi/fetch-supplicant.py [SRC]

Reads tools/source-lock.json's supplicant entry (url, directory, sha256 when
present), downloads to /root, verifies the digest and extracts under deps/.
Idempotent: an already extracted tree is left alone.
"""
import hashlib
import json
import subprocess
import sys
import tarfile
from pathlib import Path

SRC = Path(sys.argv[1] if len(sys.argv) > 1 else "/root/ath12kwifi")
lock = json.loads((SRC / "tools/source-lock.json").read_text())["supplicant"]
directory = SRC / "deps" / lock["directory"]
if directory.is_dir():
    print("already extracted:", directory)
    sys.exit(0)

archive = Path("/root") / Path(lock["url"]).name
if not archive.is_file():
    subprocess.run(["curl", "-fsSL", "-o", str(archive), lock["url"]], check=True)
digest = hashlib.sha256(archive.read_bytes()).hexdigest()
expected = lock.get("sha256")
if expected and digest != expected:
    raise SystemExit("sha256 %s, expected %s" % (digest, expected))
print("archive", archive.name, digest)
directory.parent.mkdir(parents=True, exist_ok=True)
with tarfile.open(archive) as tar:
    tar.extractall(directory.parent)
print("extracted:", directory)
