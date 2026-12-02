# Moving the workspace to Windows/WSL

The Mac is not needed to build or boot this port: `docs/BUILD_LINUX.md` builds
the kernel and the iOS dylibs in WSL2, and the device loop already runs through
`tools/wsl/`. This page moves a working checkout and its OpenCode session to
that machine without losing the uncommitted work.

## What travels

`tools/handoff-export.sh` writes one directory (and a zip next to it):

| path | what it is |
| --- | --- |
| `repo/ios-mondrian.bundle` | `git bundle` of every local branch and tag; the Windows clone needs no credentials or network to get the commits |
| `repo/uncommitted.patch` | `git diff --binary` of the working tree, re-applied by the importer |
| `repo/branch.txt`, `head.txt`, `state.txt` | the branch, commit and OpenCode version the bundle was taken from |
| `session/<id>.json` | `opencode session export` of the current transcript |
| `artifacts/` | kernel, both audio clients and the UI hook dylib, so the first Windows boot does not need a build |
| `host-scripts/` | the `/tmp/boot-*.sh` ring helpers, when they still exist; copied to `out/handoff` on import |
| `handoff-import.ps1`, `handoff-wsl-verify.sh` | the importer, duplicated here because it runs before the checkout exists |

Credentials, device dumps, `backup/`, `out/` and the build caches stay behind.
The tracker token and the git credentials are configured on the Windows host.

## On the Mac

    SESSION=$OPENCODE_SESSION_ID tools/handoff-export.sh
    # -> ~/Desktop/ios-mondrian-handoff-YYYYMMDD/ and .zip

The script refuses an untracked file (a bundle plus patch would drop it) and a
detached HEAD. `ALLOW_UNTRACKED=1` tars untracked files into the bundle instead.
Copy the zip to the Windows machine.

## On Windows

From the unpacked bundle:

    powershell -ExecutionPolicy Bypass -File .\handoff-import.ps1

`-Repo` selects the existing clone (default `~/Documents/GitHub/ios-mondrian`).
The importer verifies `manifest.sha256`, refuses a dirty checkout, fetches the
bundle into `refs/remotes/handoff/*`, and checks out the exported branch. A
local branch with commits the bundle does not have stops it instead of being
rewound. It then re-applies `uncommitted.patch`, imports the session with
`opencode session import`, copies the artifacts to `out\handoff`, and runs
`handoff-wsl-verify.sh` in WSL (tracked CRLF, both toolchains, `check-agent`).

`git` runs on Windows because that is where the credentials are; the WSL git
cannot read them. After the import, keep using the Windows git for `fetch` and
`push`, and the WSL shell only for builds and the ring.

The OpenCode session lands in the Windows OpenCode data directory. It is a
snapshot: messages after the export are not in it, and continuing on both
machines produces two histories. OpenCode 2.0.29 exports compaction entries
without the `recent` string its own importer requires, so the exporter fills
that key before writing the file; without it the import stops at the first
compaction with `SchemaError: Missing key`.

## One-time setup on the new machine

    wsl --install -d Ubuntu-24.04
    # in WSL, from the checkout
    sudo tools/wsl/apt-deps.sh
    tools/wsl/bootstrap-toolchain.sh        # kernel, ~10 min
    tools/wsl/bootstrap-ios-toolchain.sh    # iOS dylibs, ~15 min
    source tools/wsl/env.sh
    tools/wsl/build-kernel.sh               # ~15 min

The checkout must be LF: `git config core.autocrlf false` (the importer sets
it). A CRLF tree makes `set -euo pipefail` fail as `invalid option name` and no
numbered patch applies; `docs/BUILD_LINUX.md` has the re-checkout command.

The UI hook builds on either side: `tools/build-mondrian-ui-hook.sh` uses
`xcrun`/`codesign` on macOS and the cctools `ld64` plus the iPhoneOS SDK from
`tools/wsl/bootstrap-ios-toolchain.sh` on Linux, skipping the signature because
the kernel loads the hook from `/private/var/vm` through its own path.

## Moving back

The same pair works in reverse: the branch is also pushed to `origin`, so on
the Mac `git fetch origin && git checkout <branch>` and
`opencode session import` are enough; the bundle is the offline fallback.
