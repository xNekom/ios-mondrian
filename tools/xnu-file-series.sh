#!/bin/bash
# Reconstruct one file as the patch series leaves it, without the whole XNU tree.
#
#   tools/xnu-file-series.sh iokit/Kernel/arm/MondrianFramebuffer.cpp
#
# Every patch in xnu/patches-mondrian that names the file is applied to a scratch git tree with
# `git apply --include=<path>`, in series order. The context a patch needs lives inside the file
# itself, so this reproduces the exact content the CI build will see in seconds, and a new patch
# can be validated against it with `--check`.
#
# A tree that does not carry the whole series (research/xnu-src-8796 applies 44 of 567) cannot
# answer this; this can, and it is what caught that the framebuffer's real source is not the copy
# under out/.
set -uo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
file=${1:?usage: xnu-file-series.sh PATH-INSIDE-XNU [--check NEW-PATCH]}
work=$root/out/fbsrc
mkdir -p "$work"
cd "$work" || exit 1
[ -d .git ] || git init -q .
rm -f "$file"
ok=0
bad=0
for p in "$root"/xnu/patches-mondrian/*.patch; do
	grep -q "${file##*/}" "$p" || continue
	if git apply --include="$file" -p1 --unsafe-paths "$p" 2>/dev/null; then
		ok=$((ok + 1))
	else
		bad=$((bad + 1))
		echo "failed: $(basename "$p")" >&2
	fi
done
echo "$file: $ok patches applied, $bad failed"
[ "$bad" = 0 ] || exit 1
if [ "${2:-}" = "--check" ] && [ -n "${3:-}" ]; then
	# Resolve the patch before the cd above, or a relative path is looked up in the scratch tree.
	case ${3} in
	/*) new=${3} ;;
	*) new="$root/${3}" ;;
	esac
	git apply --include="$file" -p1 --unsafe-paths --check "$new" &&
	    echo "the new patch applies"
fi
