"""Decode speed and output at temperature > 0 through the local server. Synthetic prompts only.
Usage: temp-test.py LABEL [TEMPERATURE=0.7]  -> runs/temp-LABEL.jsonl"""
import json, statistics, sys
from pathlib import Path
from compare import req, user

PROMPTS = [
    'Write a Python function that merges overlapping intervals, with a short docstring.',
    'Explain in about 150 words why the sky looks blue, for a curious twelve-year-old.',
    'Give five practical tips for keeping a small vegetable garden healthy in a dry summer.',
    'Write a short story opening (about 120 words) set in a lighthouse during a storm.',
    'Compare TCP and UDP in a compact table followed by two sentences of advice.',
]

def main():
    out = Path('runs')/f'temp-{sys.argv[1]}.jsonl'
    temp = float(sys.argv[2]) if len(sys.argv) > 2 else 0.7
    rates = []
    with out.open('x') as f:
        for rep in range(2):
            for i, p in enumerate(PROMPTS):
                r = req([user(p)], 256, temperature=temp, top_p=0.8, top_k=20, seed=1000*rep + i)
                rates.append(r['rate'])
                print(json.dumps(dict(rep=rep, prompt=i, rate=r['rate'], tokens=r['usage'].get('completion_tokens'),
                                      answer=r['answer'])), file=f, flush=True)
    print(f"{sys.argv[1]}: median decode {statistics.median(rates):.2f} t/s over {len(rates)} replies "
          f"(min {min(rates):.2f}, max {max(rates):.2f})")

if __name__ == '__main__':
    main()
