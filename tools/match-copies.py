"""Match the next stack's copy-in images against the textures they belong to.

Reads one dump: `tex` lines (id, size, format, usage, form, pitch, image handle) and
`copies` lines (the images a copy segment carries in). For each copied-in image it
prints the texture it belongs to, so a material that is a render target can be told
from a mask that only the host writes.
"""
import re
import sys

path = sys.argv[1] if len(sys.argv) > 1 else 'out/ring-copylog.txt'
d = open(path, 'rb').read()

tex = {}
for m in re.finditer(
        rb'metal2vulkan: tex (\S+) (\d+)x(\d+) fmt (\d+) usage (.*?) (\S+) pitch (\d+) img (0x[0-9a-f]+)', d):
    tex[m.group(8).decode()] = (int(m.group(2)), int(m.group(3)), m.group(4).decode(),
                                m.group(5).decode(), m.group(6).decode(), int(m.group(7)))

ins = set()
backs = set()
for m in re.finditer(rb'metal2vulkan: copies [^\n]*', d):
    line = m.group(0)
    ins.update(h.decode() for h in re.findall(rb'in:(0x[0-9a-f]+)', line))
    backs.update(h.decode() for h in re.findall(rb'back:(0x[0-9a-f]+)', line))

print('textures %d, copied in %d, copied back %d' % (len(tex), len(ins), len(backs)))
print('%-12s %-11s %-4s %-44s %-11s %s' % ('image', 'size', 'fmt', 'usage', 'form', 'pitch'))
for h in sorted(ins):
    t = tex.get(h)
    if t:
        print('%-12s %-11s %-4s %-44s %-11s %d' % (h, '%dx%d' % (t[0], t[1]), t[2], t[3][:42], t[4], t[5]))
    else:
        print('%-12s %s' % (h, 'not in the tex log'))

print('== copied-in textures that are render targets: %d' % sum(
    1 for h in ins if h in tex and 'RenderTarget' in tex[h][3]))
print('== copied-in textures that are sampled and written: %d' % sum(
    1 for h in ins if h in tex and 'ShaderWrite' in tex[h][3]))
