#!/usr/bin/env python3
"""Import vendor/foxlinne-wifi/Ath12kWifi from jebbranch/ios-port-marble.

Only the source subtree (no build outputs), fetched through the GitHub API at
the pinned commit recorded in IMPORT.json, into
research/donors/wifi/marble/Ath12kWifi. The license (BSD-2-Clause-Patent,
UPSTREAM from FoXLinne/UniXNU_marble) travels with it.

  python tools/import-marble-ath12kwifi.py
"""
import json
import os
import subprocess
import sys

REPO = "jebbranch/ios-port-marble"
PREFIX = "vendor/foxlinne-wifi/Ath12kWifi/"
DEST = "research/donors/wifi/marble/Ath12kWifi"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def api(path):
    out = subprocess.check_output([
        "curl", "-fsSL", "--max-time", "55",
        "-H", "User-Agent: opencode",
        "https://api.github.com/repos/%s/%s" % (REPO, path),
    ])
    return json.loads(out)


def main():
    head = api("git/trees/main?recursive=1")
    if head.get("truncated"):
        sys.exit("tree truncated; fetch by directory instead")
    files = [e["path"] for e in head["tree"]
             if e["type"] == "blob" and e["path"].startswith(PREFIX)]
    print("files", len(files))
    total = 0
    for path in files:
        rel = path[len(PREFIX):]
        dest = os.path.join(ROOT, DEST, rel)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        subprocess.run([
            "curl", "-fsSL", "--max-time", "55",
            "https://raw.githubusercontent.com/%s/main/%s" % (REPO, path),
            "-o", dest,
        ], check=True)
        total += os.path.getsize(dest)
    print("downloaded", total, "bytes into", DEST)


if __name__ == "__main__":
    main()
