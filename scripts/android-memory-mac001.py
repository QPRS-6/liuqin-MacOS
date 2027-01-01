"""Compare exported Android iomem/meminfo with liuqin candidate ranges.

Linux resource membership is evidence, not permission to map pages in XNU.
"""
import argparse
import re
from pathlib import Path

MiB = 1 << 20
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('iomem', type=Path)
parser.add_argument('meminfo', type=Path)
args = parser.parse_args()
mem = {k: int(v) for k, v in re.findall(r'^(\w+):\s+(\d+) kB', args.meminfo.read_text(), re.M)}
ram, children = [], []
inside = False
for line in args.iomem.read_text().splitlines():
    match = re.fullmatch(r'(\s*)([0-9a-fA-F]+)-([0-9a-fA-F]+) : (.+)', line)
    if not match:
        continue
    indent, a, b, label = match.groups()
    a, b = int(a, 16), int(b, 16) + 1
    if not indent:
        inside = label == 'System RAM'
        if inside:
            ram.append((a, b))
    elif inside:
        children.append((a, b))
if not ram or max(b for a, b in ram) <= 1:
    parser.error('missing or redacted physical addresses')

print(f"Android MemTotal={mem['MemTotal']/1024:.3f} MiB ({mem['MemTotal']/1048576:.3f} GiB)")
print(f"System RAM parents={sum(b-a for a,b in ram)/MiB:.3f} MiB; CMA={mem.get('CmaTotal',0)/1024:.3f} MiB (not additive)")
print('Ranges inside System RAM without named child resources (end exclusive):')
for name, lo, hi in [
    ('MPSS', 0x8bc00000, 0x9ee00000),
    ('Kernel load', 0xa8000000, 0xb8000000),
    ('OEM VM', 0xbb000000, 0xc0000000),
    ('MTE', 0xc0000000, 0xe0000000),
    ('VM PIL', 0xe0b00000, 0xe5500000),
    ('low A', 0xe5700000, 0xe8800000),
    ('low B', 0xf1400000, 0xf8000000),
]:
    runs = [(max(a,lo), min(b,hi)) for a,b in ram if a < hi and b > lo]
    for left, right in children:
        runs = [(x,y) for a,b in runs for x,y in ((a,min(b,left)),(max(a,right),b)) if x < y]
    for a,b in runs:
        print(f'{name:12} {a:#x}..{b:#x} {(b-a)/MiB:.3f} MiB')
