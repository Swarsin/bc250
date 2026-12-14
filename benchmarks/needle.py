"""Needle-in-a-haystack retrieval through the local server. Synthetic text only.

Usage: needle.py LABEL TARGET_TOKENS [variant-note]
Builds a log of TARGET_TOKENS tokens with 12 project launch codes, then asks two questions:
  Q1: Juniper, Basalt, Heron at 10%, 50%, 90% depth (cold prefill)
  Q2: Quartz, Saffron, Falcon at other depths (same document, served from the prefix cache)
Writes runs/needle-LABEL.jsonl and prints pass/fail per code.
"""
import json, re, sys, time, urllib.request
from pathlib import Path
import haystack
from compare import req, user

PROJECTS_Q2 = ['Quartz', 'Saffron', 'Falcon']

def ask(doc, names, n=96):
    q = (f"\n\nQuestion: what are the launch codes for projects {', '.join(names)}? "
         f"Reply with exactly {len(names)} lines in the form 'Project: code' and nothing else.")
    t = time.monotonic()
    r = req([user("Read this maintenance log carefully.\n\n" + doc + q)], n, timeout=900)
    r['wall'] = round(time.monotonic() - t, 2)
    return r

def score(answer, codes):
    found = {}
    for p, c in codes.items():
        m = re.search(rf'{p}\W+([0-9]{{4}}-[A-Z]{{2}})', answer)
        found[p] = (m.group(1) if m else None) == c
    return found

def main():
    label, target = sys.argv[1], int(sys.argv[2])
    # Calibrate characters per token on a small document first.
    small, _ = haystack.needle_doc(40000)
    cal = req([user(small)], 1, timeout=300)
    cpt = len(small)/cal['usage']['prompt_tokens']
    doc, codes1 = haystack.needle_doc(int(target*cpt*0.985))
    all_codes = dict(re.findall(r'project (\w+) is ([0-9]{4}-[A-Z]{2})', doc))
    codes2 = {p: all_codes[p] for p in PROJECTS_Q2}
    out = Path('runs')/f'needle-{label}.jsonl'
    with out.open('x') as f:
        for name, codes in (('Q1', codes1), ('Q2', codes2)):
            r = ask(doc, list(codes))
            ok = score(r['answer'], codes)
            rec = dict(question=name, target=target, prompt_tokens=r['usage']['prompt_tokens'],
                       cached=r['usage'].get('prompt_tokens_details', {}).get('cached_tokens'),
                       ttft=r['ttft'], rate=r['rate'], wall=r['wall'], expected=codes, answer=r['answer'], ok=ok)
            print(json.dumps(rec), file=f, flush=True)
            print(f"{label} {name}: {sum(ok.values())}/{len(ok)} correct  prompt {rec['prompt_tokens']} "
                  f"(cached {rec['cached']})  first text {r['ttft']:.1f}s  decode {r['rate']} t/s  "
                  f"answer {r['answer'].strip()!r}", flush=True)
            time.sleep(1)

if __name__ == '__main__':
    main()
