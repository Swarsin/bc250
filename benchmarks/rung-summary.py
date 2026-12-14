"""Summarise clock-ladder rungs from runs/tune-*-r<MHz>-*. Usage: rung-summary.py [MHz ...]"""
import csv, sys, glob
from pathlib import Path
base = Path(__file__).resolve().parent/'runs'
def latest(tag):
    d = sorted(glob.glob(str(base/f'tune-*-{tag}')))
    return Path(d[-1]) if d else None
def bench(d):
    rows = list(csv.DictReader(open(d/'bench.csv'))) if d and (d/'bench.csv').exists() else []
    return {int(r['ctx_tokens']): (float(r['prefill_tps']), float(r['gen_tps'])) for r in rows}
def sensors(d):
    rows = list(csv.DictReader(open(d/'sensors.csv')))
    pk = lambda k: max(float(r[k]) for r in rows)
    return pk('GPU_C'), pk('CPU_C'), pk('NVMe_C'), pk('PPT_W'), min(float(r['available_GiB']) for r in rows)
ref = (latest('r1175-text'), latest('r1175-textmtp'))
print('MHz  | plain pf 2K/4K | plain dec 2K/4K | MTP dec 2K/4K | text==1175 | peak GPU/CPU/NVMe C | peak PPT W')
for mhz in (sys.argv[1:] or ['1175', '1500', '1700', '1850', '2000']):
    p, m = latest(f'r{mhz}-plain'), latest(f'r{mhz}-mtp')
    if not p: continue
    bp, bm = bench(p), bench(m)
    same = []
    for tag, r in zip(('text', 'textmtp'), ref):
        d = latest(f'r{mhz}-{tag}')
        same.append('?' if not d or not r else ('yes' if (d/'out.txt').read_bytes() == (r/'out.txt').read_bytes() else 'DIFF'))
    s = [sensors(x) for x in (p, m) if x] + [sensors(latest(f'r{mhz}-{t}')) for t in ('text', 'textmtp') if latest(f'r{mhz}-{t}')]
    g, c, n, w = (max(x[i] for x in s) for i in range(4))
    print(f"{mhz} | {bp[2048][0]:.0f}/{bp[4096][0]:.0f} | {bp[2048][1]:.2f}/{bp[4096][1]:.2f} | "
          f"{bm.get(2048,(0,0))[1]:.2f}/{bm.get(4096,(0,0))[1]:.2f} | {'/'.join(same)} | {g:.0f}/{c:.1f}/{n:.1f} | {w:.1f}")
