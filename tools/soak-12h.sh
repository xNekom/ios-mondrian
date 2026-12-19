#!/bin/bash
# 12-hour stability soak for the mondrian daily image.
#
# Keeps the home screen awake (tap every 80 s), records thermal, ring position,
# kernel banner, Wi-Fi link state and unique crash lines every 5 minutes, and
# writes a compact progress file plus the final ring dump under out/soak12/.
# DURATION and INTERVAL are in seconds (defaults: 43200, 300).
set -u
cd "$(dirname "$0")/.." || exit 1

DURATION=${DURATION:-43200}
INTERVAL=${INTERVAL:-300}
TAP_INTERVAL=${TAP_INTERVAL:-80}
OUT=${OUT:-out/soak12}
R="python3 tools/usb-ring.py"

mkdir -p "$OUT"
LOG="$OUT/progress.txt"
SEEN="$OUT/seen-crashes.txt"
: > "$SEEN"
echo "soak start host=$(date -u +%Y-%m-%dT%H:%M:%SZ) duration=${DURATION}s interval=${INTERVAL}s" > "$LOG"

bash tools/wsl/attach.sh >/dev/null 2>&1 || true
# Wake and unlock to Home.
timeout 10 $R key 0 >/dev/null 2>&1 || true
sleep 2
timeout 10 $R swipe 720 2900 720 800 400 >/dev/null 2>&1 || true
sleep 3
timeout 10 $R key 3 >/dev/null 2>&1 || true

start=$(date +%s)
last_tap=0
last_record=0
n=0
prev_pos=""
last_banner=""

while :; do
	now=$(date +%s)
	elapsed=$((now - start))
	[ "$elapsed" -ge "$DURATION" ] && break

	if [ $((now - last_tap)) -ge "$TAP_INTERVAL" ]; then
		bash tools/wsl/attach.sh >/dev/null 2>&1 || true
		timeout 8 $R tap 720 3100 >/dev/null 2>&1 || true
		last_tap=$now
	fi

	if [ $((now - last_record)) -ge "$INTERVAL" ] || [ "$n" = 0 ]; then
		n=$((n + 1))
		last_record=$now
		bash tools/wsl/attach.sh >/dev/null 2>&1 || true
		pos=$(timeout 8 $R pos 2>/dev/null | tr -d '\r\n')
		therm=$(timeout 12 $R thermal 2>/dev/null | tr '\r\n' ' ' | tail -c 300)
		ring="$OUT/ring-$n.txt"
		timeout 120 $R dump "$ring" >/dev/null 2>&1 || true
		python3 - "$ring" "$LOG" "$SEEN" "$n" "$now" "$elapsed" "$pos" "$therm" "$prev_pos" "$last_banner" "$OUT" <<'PY'
import collections, hashlib, os, sys
ring, log, seen_path, rec, now, elapsed, pos, therm, prev_pos, last_banner, outdir = sys.argv[1:]
lines = []
if os.path.exists(ring):
    lines = open(ring, 'rb').read().replace(b'\0', b'').decode('utf-8', 'replace').splitlines()
banner = lines[0][:160] if lines else ''
crash = collections.Counter()
new = []
seen = set()
if os.path.exists(seen_path):
    for s in open(seen_path, errors='replace'):
        if s.strip():
            seen.add(s.split()[0])
for l in lines:
    if l.startswith('CRASH ') and len(l.split()) > 1:
        crash[l.split()[1].split('[')[0]] += 1
        h = hashlib.sha1(l.encode('utf-8', 'replace')).hexdigest()[:16]
        if h not in seen:
            seen.add(h)
            new.append(h + ' ' + l[:180])
if new:
    with open(seen_path, 'a') as f:
        for x in new:
            f.write(x + '\n')
link = ''
for l in lines:
    if 'wifi link=' in l:
        link = l[-180:]
reboot = ''
if last_banner and banner and banner != last_banner:
    reboot = ' BANNER_CHANGED'
if prev_pos and pos and pos.isdigit() and prev_pos.isdigit() and int(pos) < int(prev_pos):
    reboot += ' POS_RESET'
summary = ('rec %s elapsed=%ss temp=%s pos=%s%s crashes=%s new_crashes=%d link=%s' % (
    rec, elapsed, therm.strip()[:120], pos, reboot,
    dict(crash) if crash else '{}', len(new), link))
with open(log, 'a') as f:
    f.write(summary + '\n')
    for x in new:
        f.write('  NEW ' + x + '\n')
with open(os.path.join(outdir, 'last-banner.txt'), 'w') as f:
    f.write(banner + '\n')
print(summary)
PY
		prev_pos="$pos"
		[ -s "$OUT/last-banner.txt" ] && last_banner=$(cat "$OUT/last-banner.txt")
	fi
	sleep 10
done

bash tools/wsl/attach.sh >/dev/null 2>&1 || true
timeout 120 $R dump "$OUT/ring-final.txt" >/dev/null 2>&1 || true
timeout 12 $R thermal 2>/dev/null | tail -1 | sed 's/^/final thermal /' >> "$LOG"
echo "soak end host=$(date -u +%Y-%m-%dT%H:%M:%SZ) elapsed=$(( $(date +%s) - start ))s" >> "$LOG"
