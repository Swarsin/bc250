"""Mixed soak through the local server (plan phase 5). Synthetic prompts only; never executes output.

Usage: soak.py LABEL MINUTES  -> runs/soak-LABEL.jsonl
Each cycle: greedy arithmetic, greedy chat, temperature 0.7 chat, and a read tool call answered with a
synthetic file. About every 5 minutes, a ~16K-token needle question on a fresh document (cold prefill).
Every reply with an exact answer is checked. The server's own monitor enforces thermal and memory limits.
"""
import json, re, sys, time, urllib.request
from pathlib import Path
import haystack
from compare import req, user, url

PROMPTS = [
    'Write a Python function that merges overlapping intervals, with a short docstring.',
    'Explain in about 150 words why the sky looks blue, for a curious twelve-year-old.',
    'Give five practical tips for keeping a small vegetable garden healthy in a dry summer.',
    'Write a short story opening (about 120 words) set in a lighthouse during a storm.',
    'Compare TCP and UDP in a compact table followed by two sentences of advice.',
]
TOOLS = [dict(type='function', function=dict(name='read', description='Read a project file',
              parameters={'type': 'object', 'properties': {'path': {'type': 'string'}}, 'required': ['path']}))]
SYSTEM = 'You are a coding assistant. Read the given file before answering.'

def post(msgs):
    data = dict(model='qwen4-35b-a3b', messages=msgs, temperature=0, max_tokens=128, tools=TOOLS,
                chat_template_kwargs={'enable_thinking': False})
    request = urllib.request.Request(url + 'chat/completions', json.dumps(data).encode(),
                                     {'Content-Type': 'application/json'})
    with urllib.request.urlopen(request, timeout=120) as r:
        return json.load(r)['choices'][0]['message']

def tool_round(i):
    """Return (ok, final answer). Version differs per cycle so a cached answer cannot pass."""
    version = f'{i % 7 + 1}.{i % 13}.{i % 5}'
    msgs = [dict(role='system', content=SYSTEM),
            user('Use read to inspect pyproject.toml and tell me only the project version. Do not guess.')]
    m = post(msgs)
    calls = m.get('tool_calls') or []
    if len(calls) != 1 or calls[0]['function']['name'] != 'read':
        return False, f'no read call: {m.get("content")!r}'[:200]
    msgs += [m, dict(role='tool', tool_call_id=calls[0]['id'],
                     content=f'[project]\nname = "example"\nversion = "{version}"')]
    answer = post(msgs).get('content') or ''
    return version in answer, answer[:200]

def main():
    label, minutes = sys.argv[1], float(sys.argv[2])
    out = Path('runs')/f'soak-{label}.jsonl'
    end = time.monotonic() + minutes*60
    next_needle = time.monotonic() + 60
    i = fails = 0
    with out.open('x') as f:
        def log(kind, ok, **kw):
            nonlocal fails
            fails += 0 if ok else 1
            print(json.dumps(dict(t=round(time.time()), i=i, kind=kind, ok=ok, **kw)), file=f, flush=True)
        while time.monotonic() < end:
            a, b = 101 + 7*i, 37 + 3*i
            r = req([user(f'What is {a} times {b}? Answer with the number only.')], 16)
            log('arith', str(a*b) in r['answer'].replace(',', ''), rate=r['rate'], answer=r['answer'])
            r = req([user(PROMPTS[i % len(PROMPTS)])], 256)
            log('chat', len(r['answer'].split()) > 20, rate=r['rate'], answer=r['answer'][:300])
            r = req([user(PROMPTS[(i + 2) % len(PROMPTS)])], 256, temperature=0.7, top_p=0.8, top_k=20, seed=i)
            log('chat-t07', len(r['answer'].split()) > 20, rate=r['rate'], answer=r['answer'][:300])
            ok, answer = tool_round(i)
            log('tool', ok, answer=answer)
            if time.monotonic() >= next_needle:
                doc, codes = haystack.needle_doc(64000, depths=(0.3, 0.7), seed=100 + i)
                q = (f"\n\nQuestion: what are the launch codes for projects {', '.join(codes)}? "
                     f"Reply with exactly {len(codes)} lines in the form 'Project: code' and nothing else.")
                r = req([user('Read this maintenance log carefully.\n\n' + doc + q)], 64, timeout=600)
                ok = all(re.search(rf'{p}\W+{c}', r['answer']) for p, c in codes.items())
                log('needle', ok, prompt_tokens=r['usage']['prompt_tokens'], ttft=r['ttft'], rate=r['rate'],
                    expected=codes, answer=r['answer'])
                next_needle = time.monotonic() + 300
            i += 1
    print(f'{label}: {i} cycles, {fails} failed checks -> {out}')

if __name__ == '__main__':
    main()
