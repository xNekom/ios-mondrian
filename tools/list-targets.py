"""List the next stack's render targets, largest first, from one dump's tex lines."""
import re
import sys

path = sys.argv[1] if len(sys.argv) > 1 else 'out/ring-copylog.txt'
d = open(path, 'rb').read()

rows = []
for m in re.finditer(
        rb'metal2vulkan: tex (\S+) (\d+)x(\d+) fmt (\d+) usage (.*?) (\S+) pitch (\d+) img (0x[0-9a-f]+)', d):
    w, h, fmt, usage = int(m.group(2)), int(m.group(3)), m.group(4).decode(), m.group(5).decode()
    if 'RenderTarget' not in usage:
        continue
    rows.append((w * h, w, h, fmt, m.group(6).decode(), usage, m.group(8).decode()))

rows.sort(reverse=True)
print('render targets: %d' % len(rows))
print('%5s %-4s %-11s %-50s %s' % ('px', 'fmt', 'form', 'usage', 'image'))
for px, w, h, fmt, form, usage, img in rows[:18]:
    print('%6.1fM %-3s %dx%-5d %-11s %-44s %s' % (px / 1e6, fmt, w, h, form, usage[:42], img))
