"""Regenerate measured client metrics from the local synthetic test logs."""
from pathlib import Path
import json,statistics as st,csv
base=Path(__file__).resolve().parent
runs=base/'runs'
reports={'plain8k':'Stock · 8K · 256','mtp8k':'Stock · 8K · 256 · MTP','plain512':'Stock · 8K · 512','huihui32':'Huihui · 32K · 256'}
with (base/'MEASUREMENTS.md').open('w') as out:
    def say(s=''):print(s,file=out)
    say('# Qwen4 client measurements on the BC-250')
    say()
    say('Single local session, greedy generation, no thinking, two helper threads and a 1,175 MHz governor ceiling. Each mixed test has two rounds after one arithmetic warm-up. Client rate estimates use completion tokens after the first divided by elapsed time after the first visible text. This includes client and network overhead. Service start and model load are excluded.')
    say()
    say('| Weights · context · prompt chunk | Median generation (tokens/s) | Median short TTFT (s) | Warm lookup TTFT (s) | Second round total (s) |')
    say('|---|---:|---:|---:|---:|')
    for name,label in reports.items():
        path=runs/(name+'.jsonl')
        if not path.exists(): continue
        rows=[json.loads(t) for t in path.read_text().splitlines() if t.strip()][1:]
        if len(rows)!=8: continue
        say(f"| [{label}](runs/{path.name}) | {st.median(x['rate'] for x in rows):.2f} | {st.median(x['ttft'] for x in rows if x['key']!='lookup'):.2f} | {rows[-1]['ttft']:.2f} | {sum(x['elapsed'] for x in rows[4:]):.2f} |")
    say()
    say('TTFT means time to first visible text. The four prompts cover code, email, explanation and record lookup. Some outputs end at the 128-token cap. Different answers can have different lengths. The variant comparison is indicative only. [Prompts and measurement code](compare.py).')
    say()
    say('| Server run | Peak GPU edge °C | Peak CPU °C | Peak NVMe °C | Peak sampled PPT W | Min available GiB |')
    say('|---|---:|---:|---:|---:|---:|')
    for path in sorted(runs.glob('*.csv')):
        rows=list(csv.DictReader(path.open()))
        if not rows: continue
        fields=['GPU_C','CPU_C','NVMe_C','PPT_W','available_GiB']
        values=[(min if i==4 else max)(float(x[field]) for x in rows) for i,field in enumerate(fields)]
        say(f"| [{path.stem}](runs/{path.name}) | "+' | '.join(f'{v:.2f}' for v in values)+' |')
    say()
    say('Sensor summaries are snapshots at report generation. PPT is a board sensor reading. Clock telemetry is unreliable, so only the verified governor ceiling is reported. Long-duration stability and 32K-length retrieval have not been established.')
