#!/usr/bin/env bash
# Post-import checks for the Windows/WSL side of a handoff bundle.
#
#   handoff-wsl-verify.sh <repository>
#
# tools/handoff-import.ps1 calls this after it has fetched the bundle and
# re-applied the uncommitted patch. It never changes the checkout: a dirty tree
# here is expected (the uncommitted patch), and the kernel series is only read.
#
# It checks what silently breaks a WSL build:
#   - CRLF in a tracked text file (`set -euo pipefail` and git apply both fail);
#   - the repository gate (tools/check-agent.py);
#   - the two toolchains and the tools the build shell needs;
#   - the artifacts the import copied to out/handoff.
set -uo pipefail

repo=${1:?usage: handoff-wsl-verify.sh REPOSITORY}
cd "$repo" || { echo "error: no $repo" >&2; exit 1; }

fail=0
note() { echo "== $*"; }
bad() { echo "!! $*" >&2; fail=1; }

note "checkout: $(git rev-parse --abbrev-ref HEAD 2>/dev/null) $(git rev-parse --short HEAD 2>/dev/null)"
git config core.autocrlf false

if [ "$(git config --get core.autocrlf || true)" = true ]; then
	bad "core.autocrlf is true; run: git config core.autocrlf false"
fi

note "dirty tree (expected: the uncommitted patch)"
git status --porcelain | sed 's/^/   /'

# A CRLF working tree is the failure this repository has paid for twice: every
# numbered patch stops applying and `set -euo pipefail` dies as "invalid option
# name". Report the files; the fix (re-checkout) discards nothing tracked, but
# it is the owner's call, so it is not run here.
crlf=$(git grep -l -I -e $'\r' -- . 2>/dev/null | head -20)
if [ -n "$crlf" ]; then
	echo "$crlf" | sed 's/^/   /' >&2
	bad "CRLF in tracked text files: re-checkout them with core.autocrlf=false (docs/BUILD_LINUX.md)"
else
	echo "   no CRLF in tracked text files"
fi

note "toolchains"
[ -x "$HOME/.local/xnu-linux/bin/migcom" ] ||
	bad "kernel toolchain missing: tools/wsl/bootstrap-toolchain.sh"
[ -x "$HOME/.local/ios-tc/bin/xcrun" ] ||
	bad "iOS toolchain missing: tools/wsl/bootstrap-ios-toolchain.sh (needed for the hook and the clients)"
for t in clang cmake ninja python3; do
	command -v "$t" >/dev/null || bad "$t is not on PATH: sudo tools/wsl/apt-deps.sh"
done

note "artifacts in out/handoff"
for f in kernel.development.mondrian mondrian-ui-hook.dylib \
	mondrian-audio-play mondrian-audio-aggregate; do
	if [ -f "out/handoff/$f" ]; then
		echo "   $(du -h "out/handoff/$f" | cut -f1)  $f"
	else
		echo "   absent: $f (rebuild it here)"
	fi
done

note "repository gate"
if python3 tools/check-agent.py; then
	echo "   check-agent: every check passed"
else
	bad "tools/check-agent.py failed"
fi

if [ "$fail" -ne 0 ]; then
	echo >&2
	echo "handoff: the checkout is usable only after the items above are fixed" >&2
	exit 1
fi
echo "handoff: ready to build (tools/wsl/build-kernel.sh)"
