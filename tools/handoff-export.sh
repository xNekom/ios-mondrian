#!/bin/bash
# Package this checkout, its uncommitted work and an OpenCode session so the
# work can continue on a Windows host (git checkout + tools/handoff-import.ps1).
#
#   tools/handoff-export.sh [OUTDIR]
#
# OUTDIR defaults to ~/Desktop/ios-mondrian-handoff-YYYYMMDD. The script leaves
# both the directory and OUTDIR.zip. It never touches the repository: the git
# bundle is written into OUTDIR, and the patch is a copy of `git diff`.
#
# What it takes, and why:
#   repo/ios-mondrian.bundle  every local branch and tag reachable from HEAD
#                             (git bundle, so the Windows clone needs no
#                             credentials and no network to get the commits)
#   repo/uncommitted.patch    the working-tree delta (the import re-applies it)
#   session/<id>.json         `opencode session export`, the whole transcript
#   artifacts/                binaries the Windows toolchain does not produce
#                             from a fresh tree in one step (kernel, the two
#                             audio clients, the UI hook dylib)
#   host-scripts/             /tmp/boot-*.sh ring helpers used during bring-up
#
# ABORT conditions: untracked files (commit or remove them; ALLOW_UNTRACKED=1
# tars them into repo/untracked.tar.gz), no OpenCode session id, no git repo.
#
# Environment:
#   SESSION=<id>     session to export (default: $OPENCODE_SESSION_ID)
#   NO_SESSION=1     skip the transcript (the import then skips it too)
#   ALLOW_UNTRACKED=1 tar untracked files instead of aborting
#   SKIP_ARTIFACTS=1  do not build or copy binaries (small bundle)
set -euo pipefail
cd "$(dirname "$0")/.."

say() { echo "== $*"; }
die() { echo "error: $*" >&2; exit 1; }

OUT=${1:-$HOME/Desktop/ios-mondrian-handoff-$(date +%Y%m%d)}
SESSION=${SESSION:-${OPENCODE_SESSION_ID:-}}
NO_SESSION=${NO_SESSION:-0}
SKIP_ARTIFACTS=${SKIP_ARTIFACTS:-0}

[ -d .git ] || die "run from the ios-mondrian checkout"
git rev-parse --verify HEAD >/dev/null 2>&1 || die "no commit in this checkout"

BRANCH=$(git symbolic-ref --short -q HEAD || true)
[ -n "$BRANCH" ] || die "detached HEAD: check out the branch to export"
HEAD=$(git rev-parse HEAD)
[ -n "$SESSION" ] || [ "$NO_SESSION" = 1 ] || \
	die "no session id: pass SESSION=<ses_...> or set OPENCODE_SESSION_ID"

if [ -e "$OUT" ]; then
	[ "${FORCE:-0}" = 1 ] || die "$OUT exists (FORCE=1 to replace it)"
	rm -rf "$OUT" "$OUT.zip"
fi
mkdir -p "$OUT/repo" "$OUT/session" "$OUT/artifacts" "$OUT/host-scripts"

# The importer runs before the checkout exists, so it travels in the bundle.
cp tools/handoff-import.ps1 "$OUT/handoff-import.ps1"
cp tools/wsl/handoff-wsl-verify.sh "$OUT/handoff-wsl-verify.sh"

say "exporting $BRANCH ($HEAD) to $OUT"

# ------------------------------------------------------------- repository
# Untracked files are work that a bundle + patch would silently drop.
UNTRACKED=$(git ls-files --others --exclude-standard)
if [ -n "$UNTRACKED" ]; then
	if [ "${ALLOW_UNTRACKED:-0}" = 1 ]; then
		git ls-files --others --exclude-standard -z |
			tar -czf "$OUT/repo/untracked.tar.gz" --null -T -
		say "untracked files went to repo/untracked.tar.gz"
	else
		echo "$UNTRACKED" | sed 's/^/  /' >&2
		die "untracked files above: commit them, or ALLOW_UNTRACKED=1 to tar them"
	fi
fi

git diff --binary --no-color > "$OUT/repo/uncommitted.patch"
printf '%s\n' "$BRANCH" > "$OUT/repo/branch.txt"
printf '%s\n' "$HEAD" > "$OUT/repo/head.txt"
{
	echo "branch $BRANCH"
	echo "head $HEAD"
	echo "exported $(date +%Y-%m-%d)"
	echo "host $(uname -srm)"
	command -v opencode >/dev/null && echo "opencode $(opencode --version 2>/dev/null)"
	echo "tags: $(git tag --points-at HEAD | tr '\n' ' ')"
} > "$OUT/repo/state.txt"
git status --porcelain > "$OUT/repo/status.txt"

say "writing the git bundle (all local branches and tags)"
git bundle create "$OUT/repo/ios-mondrian.bundle" --branches --tags HEAD >/dev/null
git bundle verify "$OUT/repo/ios-mondrian.bundle" >/dev/null ||
	die "the bundle does not verify"

# -------------------------------------------------------------- transcript
if [ "$NO_SESSION" != 1 ]; then
	say "exporting OpenCode session $SESSION"
	opencode session export "$SESSION" > "$OUT/session/$SESSION.json"
	python3 - "$OUT/session/$SESSION.json" <<'PY'
import json, os, sys

p = sys.argv[1]
d = json.load(open(p))
assert d.get("info") and d.get("messages"), "session export is empty"
# opencode 2.0.29 exports compaction entries without `recent`, and its own
# importer rejects the file for that missing string key. Fill it so the export
# round-trips; the key carries the recent-context text, not the summary.
for m in d["messages"]:
    if m.get("type") == "compaction" and "recent" not in m:
        m["recent"] = ""
with open(p, "w") as f:
    json.dump(d, f, separators=(",", ":"))
with open(os.path.join(os.path.dirname(p), "id.txt"), "w") as f:
    f.write(d["info"]["id"] + "\n")
print("   %d messages, session %s" % (len(d["messages"]), d["info"]["id"]))
PY
else
	say "NO_SESSION=1: no transcript in this bundle"
fi

# --------------------------------------------------------------- artifacts
# The Windows toolchain builds the kernel and the dylibs, but the hook dylib
# needs the iOS SDK and the two audio clients are quick one-off builds; carrying
# the last good binaries makes the first Windows boot immediate.
if [ "$SKIP_ARTIFACTS" != 1 ]; then
	say "collecting artifacts"

	KERNEL=xnu/out/kernel.development.mondrian
	if [ -f "$KERNEL" ]; then
		cp "$KERNEL" "$OUT/artifacts/"
	else
		say "warning: $KERNEL absent (build one before relying on this bundle)"
	fi

	# The iOS clients build against the iPhoneOS SDK, so only a Mac (or the
	# Linux iOS toolchain) can make them; fall back to the cached binaries.
	sdk=$(xcrun --sdk iphoneos --show-sdk-path 2>/dev/null || true)
	if [ -n "$sdk" ] && [ -d "$sdk" ]; then
		for c in mondrian-audio-play mondrian-audio-aggregate; do
			xcrun --sdk iphoneos clang -target arm64-apple-ios16.0 \
				-isysroot "$sdk" -O1 -g -framework CoreFoundation \
				-framework AudioToolbox -o "$OUT/artifacts/$c" \
				"tools/$c.c" 2>"$OUT/artifacts/$c.build.log" ||
				say "warning: $c did not build (see artifacts/$c.build.log)"
		done
	else
		say "warning: no iPhoneOS SDK here; copying cached audio clients"
		for c in mondrian-audio-play mondrian-audio-aggregate; do
			cp "$HOME/Library/Caches/ios-mondrian/$c" "$OUT/artifacts/" \
				2>/dev/null || true
		done
	fi

	# The hook is built from the working tree, so the bundle carries the
	# uncommitted version the patch restores.
	if bash tools/build-mondrian-ui-hook.sh "$OUT/artifacts/mondrian-ui-hook.dylib" \
		>"$OUT/artifacts/hook.build.log" 2>&1; then
		:
	else
		say "warning: the hook did not build (see artifacts/hook.build.log)"
	fi
fi

for f in /tmp/boot-*.sh; do
	[ -f "$f" ] && cp "$f" "$OUT/host-scripts/"
done

# ---------------------------------------------------------------- manifest
(
	cd "$OUT"
	find . -type f ! -name manifest.sha256 -print0 |
		sort -z | xargs -0 shasum -a 256
) > "$OUT/manifest.sha256"

# ------------------------------------------------------------------- README
cat > "$OUT/IMPORT.md" <<EOF
# ios-mondrian handoff to Windows

Exported $(date +%Y-%m-%d) from \`$(git config user.name || echo macOS)\`:
branch **$BRANCH**, commit \`$HEAD\`, $(git rev-list --count "$HEAD") commits.

Copy this directory (or \`$(basename "$OUT").zip\`) to the Windows machine and
run, in PowerShell from this directory:

    powershell -ExecutionPolicy Bypass -File .\handoff-import.ps1

The importer takes the repository from the bundle, checks out \`$BRANCH\`,
re-applies \`repo/uncommitted.patch\`, copies \`artifacts/\` (and
\`host-scripts/\` when present) to \`out\\handoff\`, and imports the OpenCode
session with \`opencode session import\`. It refuses to run on a dirty checkout:
commit or stash there first, nothing is deleted.

If the Windows clone has its own commits on \`$BRANCH\`, the importer stops
instead of resetting them; move that work to a branch and run it again.

Next commands on Windows (see \`docs/BUILD_LINUX.md\`):

    wsl --install -d Ubuntu-24.04              # once
    # in WSL, from the repository:
    sudo tools/wsl/apt-deps.sh                 # once
    tools/wsl/bootstrap-toolchain.sh           # once, ~10 min (kernel)
    tools/wsl/bootstrap-ios-toolchain.sh       # once, ~15 min (iOS dylibs)
    tools/wsl/build-kernel.sh                  # ~15 min

The session is imported into the Windows OpenCode data directory; open it with
\`opencode session list\` from the repository, then \`opencode --session <id>\`.
EOF

( cd "$(dirname "$OUT")" && rm -f "$(basename "$OUT").zip" &&
	zip -q -r "$(basename "$OUT").zip" "$(basename "$OUT")" )

say "bundle: $OUT"
say "zip:    $OUT.zip ($(du -sh "$OUT.zip" | awk '{print $1}'))"
say "files:"
( cd "$OUT" && find . -type f ! -name manifest.sha256 -exec ls -lh {} + |
	awk '{ printf "   %6s  %s\n", $5, $9 }' | sort -k2 )
