"""Feature checks for the stacked candidates, under board.py's guard (one owned model process at a time,
CPU fence, kernel fault scan, memory gate, sensor CSV per process).

  features.py step3   Qwen4 GPU-state disk checkpoints and tool-call speculation (daily server, MTP depth 2)
  features.py step4   the same with --mtp-draft 8, plus CLI depth 2 vs 8 on code edits and prose
  features.py kv64    step4 (depth 8): one ~60K-token conversation saved, restored and compared with a live
                      server, reporting free memory per server (the 64K MTP gate is 1.3 GiB)

Writes runs/feat-<time>-<choice>/. Every comparison is exact text (tool-call ids removed); speeds are reported,
not gated, because the gates for promotion are the board.py long runs and repeats.
"""
import json
import re
import shutil
import statistics
import sys
import time
import urllib.request
from pathlib import Path

import board
from board import CONFIG, ROOT, check, run, serve

URL = "http://127.0.0.1:8000/v1/"
STORY = ROOT/"q36"/"tests"/"long_context_story_prompt.txt"
SYSTEM = {"role": "system", "content": "You are a concise assistant."}
# Three conversations of roughly 4K, 16K and 32K tokens, each with its own early needle.
DOCS = [(18000, "COBALT-7741"), (70000, "VERMILION-2093"), (140000, "SAFFRON-5528")]
# The story is ~34K tokens, so the 64K conversation repeats its opening: ~60K tokens, leaving room for turn 2
# and the 3,072-token output reserve.
BIG = [(270000, "TOPAZ-3318")]
TURN2 = "In two sentences, describe the main setting of the story above."
CODE = '''```python
def compute_metrics(items):
    total_alpha = 0
    for row in items:
        total_alpha += row["alpha"] * 1
    total_beta = 0
    for row in items:
        total_beta += row["beta"] * 2
    total_gamma = 0
    for row in items:
        total_gamma += row["gamma"] * 3
    return total_alpha, total_beta, total_gamma
```'''
CLI_PROMPTS = {
    "code-edit": "Return ONLY the updated Python code with multipliers 1,2,3 changed to 10,20,30:\n\n" + CODE,
    "code-new": "Write a Python function that merges overlapping intervals, with a short docstring.",
    "prose": "Explain in about 200 words why the sky looks blue, for a curious twelve-year-old.",
    "story": "Write a short story opening (about 200 words) set in a lighthouse during a storm.",
}


def docs(phase):
    return BIG if phase.endswith("64") else DOCS


def conversation(k, phase=""):
    size, code = docs(phase)[k]
    doc = f"ARCHIVE RECORD: The project codename is {code}.\n\n" + (STORY.read_text()*2)[:size]
    return {"role": "user", "content": doc + "\n\nWhat is the project codename? Reply with just the codename."}


def chat(messages, n=96, **extra):
    data = dict(model="qwen4-35b-a3b", messages=messages, temperature=0, max_tokens=n,
                chat_template_kwargs={"enable_thinking": False})
    data.update(extra)
    request = urllib.request.Request(URL+"chat/completions", json.dumps(data).encode(),
                                     {"Content-Type": "application/json"})
    start = time.monotonic()
    with urllib.request.urlopen(request, timeout=900) as r:
        body = json.load(r)
    message = body["choices"][0]["message"]
    # Tool-call ids are random per request; everything else must repeat exactly.
    calls = [{"name": c["function"]["name"], "arguments": c["function"]["arguments"]}
             for c in message.get("tool_calls") or []]
    return {"content": message.get("content") or "", "tool_calls": calls,
            "finish": body["choices"][0].get("finish_reason"), "usage": body.get("usage", {}),
            "seconds": round(time.monotonic()-start, 3)}


def tool_requests():
    """Greedy tool traffic: single read calls answered with a synthetic file, an explain-then-call prompt with
    thinking off and on, and a two-file request."""
    import soak
    system = {"role": "system", "content": soak.SYSTEM}
    rows = []
    for i in range(5):
        msgs = [system, {"role": "user", "content": "Use read to inspect pyproject.toml and tell me only the project version. Do not guess."}]
        first = chat(msgs, 128, tools=soak.TOOLS)
        rows.append(first)
        if len(first["tool_calls"]) == 1:
            msgs += [{"role": "assistant", "content": first["content"], "tool_calls": [
                         {"id": "call_0", "type": "function", "function": first["tool_calls"][0]}]},
                     {"role": "tool", "tool_call_id": "call_0",
                      "content": f'[project]\nname = "example"\nversion = "{i+1}.{i}.0"'}]
            rows.append(chat(msgs, 128, tools=soak.TOOLS))
    explain = ("First explain in three sentences why reading a config file before editing it is good practice, "
               "then call read on path 'pyproject.toml'.")
    for thinking in (False, True):
        rows.append(chat([system, {"role": "user", "content": explain}], 600, tools=soak.TOOLS,
                         chat_template_kwargs={"enable_thinking": thinking}))
    rows.append(chat([system, {"role": "user", "content": "Read both pyproject.toml and setup.cfg, then say which one sets the version."}],
                     256, tools=soak.TOOLS))
    return rows


def greedy_requests():
    import soak
    return [chat([{"role": "user", "content": p}], 256) for p in [*soak.PROMPTS, CLI_PROMPTS["code-edit"]]]


def client(out, phase):
    """Runs in its own process while board.run owns the server; writes <phase>.json."""
    rows = []
    base = phase.removesuffix("64")
    if base == "save":
        for k in range(len(docs(phase))):
            r = chat([SYSTEM, conversation(k, phase)], 32)
            check(docs(phase)[k][1] in r["content"], f"needle {k} missed: {r['content']!r}")
            rows.append(r)
    elif base in ("restore", "huihui"):
        saved = json.loads((out/f"save{phase[len(base):]}.json").read_text())
        for k in range(1 if base == "huihui" else len(docs(phase))):
            rows.append(chat([SYSTEM, conversation(k, phase), {"role": "assistant", "content": saved[k]["content"]},
                              {"role": "user", "content": TURN2}]))
    elif base == "live":
        for k in range(len(docs(phase))):
            first = chat([SYSTEM, conversation(k, phase)], 32)
            second = chat([SYSTEM, conversation(k, phase), {"role": "assistant", "content": first["content"]},
                           {"role": "user", "content": TURN2}])
            rows += [first, second]
    elif phase.startswith("tools"):
        rows = tool_requests()
    elif phase.startswith("greedy"):
        rows = greedy_requests()
    else:
        raise SystemExit("unknown phase "+phase)
    (out/(phase+".json")).write_text(json.dumps(rows, indent=1))


def server(out, phase, cwd, env, *, model=None, kv=None, draft=2, extra_env=None, kv_mb=4096):
    # Never the production kv-cache: checkpoints come only from this run's own directory.
    args = serve.server_args(serve.parse(["--kv-disk-mb", "0"]))
    args[args.index(serve.MODEL)] = str(model or ROOT/"q36"/serve.MODEL)
    args[args.index("--mtp-draft")+1] = str(draft)
    if kv:
        args += ["--kv-disk-dir", str(kv), "--kv-disk-space-mb", str(kv_mb)]
    return run(out, "server-"+phase, args, cwd, dict(env, **(extra_env or {})),
               [sys.executable, "-B", __file__, "client", str(out), phase])


def texts(rows):
    return [{k: r[k] for k in ("content", "tool_calls", "finish")} for r in rows]


def rate(rows):
    vals = [r["usage"]["completion_tokens"]/r["seconds"] for r in rows if r["usage"].get("completion_tokens", 0) > 8]
    return round(statistics.median(vals), 2) if vals else 0


def checkpoint_checks(out, cwd, env, draft):
    kv = out/"kv"
    kv.mkdir(mode=0o700)
    server(out, "save", cwd, env, kv=kv, draft=draft)
    files = [f for f in kv.rglob("*.kv") if f.is_file()]
    print("checkpoint files", [(f.name, round(f.stat().st_size/2**20, 1)) for f in files], flush=True)
    check(len(files) >= len(DOCS) and all(f.stat().st_size > 50*2**20 for f in files),
          "Expected one full GPU-state checkpoint per conversation")
    shutil.copytree(kv, out/"kv-huihui")
    server(out, "restore", cwd, env, kv=kv, draft=draft)
    log = (out/"server-restore.log").read_text()
    hits = re.findall(r"kv cache hit text tokens=(\d+).*?load=([\d.]+) ms", log)
    print("restores", hits, flush=True)
    check(len(hits) == len(DOCS) and "kv cache load failed" not in log, "Every conversation must restore from disk")
    server(out, "live", cwd, env, draft=draft)
    save, restore, live = (json.loads((out/f"{p}.json").read_text()) for p in ("save", "restore", "live"))
    check(texts(save) == texts(live[0::2]), "Cold first turns differ between servers")
    check(texts(restore) == texts(live[1::2]), "Restored second turns differ from the live session")
    for k, (r, l) in enumerate(zip(restore, live[1::2])):
        print(f"conversation {k}: restored turn {r['seconds']} s, live turn {l['seconds']} s, "
              f"cold first turn {live[2*k]['seconds']} s", flush=True)
    huihui = ROOT/"q36"/"gguf"/"huihui"/Path(serve.MODEL).name
    server(out, "huihui", cwd, env, model=huihui, kv=out/"kv-huihui", draft=draft)
    log = (out/"server-huihui.log").read_text()
    check("kv cache hit" not in log and re.search(r"kv cache load failed .*incompatible", log),
          "Huihui must refuse the Stock checkpoint")
    shutil.rmtree(out/"kv-huihui")
    print("checkpoints: restored turns identical, Huihui refused Stock state", flush=True)


def memory(out, label):
    """Lowest free memory and highest GTT use board.run sampled for one server."""
    import csv
    rows = list(csv.DictReader((out/f"server-{label}.csv").open()))
    return (round(min(float(r["available_GiB"]) for r in rows), 3),
            round(max(float(r["gtt_used_GiB"]) for r in rows), 3))


def kv64_checks(out, cwd, env, draft):
    kv = out/"kv"
    kv.mkdir(mode=0o700)
    # Production budget, so eviction behaves as it would in the service.
    server(out, "save64", cwd, env, kv=kv, draft=draft, kv_mb=8192)
    files = sorted((f.stat().st_size, f.name) for f in kv.rglob("*.kv") if f.is_file())
    print("checkpoint files MiB", [round(b/2**20, 1) for b, _ in files], flush=True)
    check(files and files[-1][0] > 600*2**20, "Expected a full 60K-token GPU-state checkpoint")
    server(out, "restore64", cwd, env, kv=kv, draft=draft, kv_mb=8192)
    log = (out/"server-restore64.log").read_text()
    hits = re.findall(r"kv cache hit text tokens=(\d+).*?load=([\d.]+) ms", log)
    print("restores", hits, flush=True)
    check(len(hits) == 1 and int(hits[0][0]) > 55000 and "kv cache load failed" not in log,
          "The 60K conversation must restore from disk")
    server(out, "live64", cwd, env, draft=draft)
    save, restore, live = (json.loads((out/f"{p}64.json").read_text()) for p in ("save", "restore", "live"))
    check(texts(save) == texts(live[0::2]), "Cold first turns differ between servers")
    check(texts(restore) == texts(live[1::2]), "Restored second turn differs from the live session")
    print(f"60K conversation: prompt {save[0]['usage'].get('prompt_tokens')} tokens; restored turn "
          f"{restore[0]['seconds']} s, live turn {live[1]['seconds']} s, cold first turn {live[0]['seconds']} s",
          flush=True)
    for label in ("save64", "restore64", "live64"):
        print(f"{label}: min free {memory(out, label)[0]} GiB, GTT max {memory(out, label)[1]} GiB", flush=True)
    check(min(memory(out, label)[0] for label in ("save64", "restore64")) >= 1.3,
          "Disk checkpoints at 64K must keep 1.3 GiB free")
    print("kv64: restored turn identical, memory gate held", flush=True)


def tool_checks(out, cwd, env, draft):
    server(out, "tools-spec", cwd, env, draft=draft)
    server(out, "tools-nospec", cwd, env, draft=draft, extra_env={"Q36_MTP_SPEC_DISABLE": "1"})
    spec, nospec = (json.loads((out/f"tools-{p}.json").read_text()) for p in ("spec", "nospec"))
    check(texts(spec) == texts(nospec), "Tool replies differ with speculation on")
    calls = sum(bool(r["tool_calls"]) for r in spec)
    print(f"tools: {len(spec)} replies identical, {calls} with tool calls; median rate "
          f"{rate(spec)} t/s speculated vs {rate(nospec)} t/s plain", flush=True)


def cli_checks(out, cwd, env):
    model = ROOT/"q36"/serve.MODEL
    for name, prompt in CLI_PROMPTS.items():
        outputs = {}
        for draft in (2, 8):
            label = f"cli-{name}-d{draft}"
            run(out, label, ["./q36", "--vulkan", "-m", model, *board.COMMON, "--ctx", "4096", "--temp", "0",
                             "--nothink", "-n", "320", "-p", prompt, "--mtp", "--mtp-draft", str(draft),
                             "--mtp-margin", "0"], cwd, dict(env, Q36_MTP_STATS="1"))
            outputs[draft] = (out/(label+".stdout")).read_bytes()
            log = (out/(label+".log")).read_text()
            gen = re.search(r"generation: ([\d.]+) t/s", log)
            stats = re.search(r"MTP stats (.*)", log)
            print(label, gen and gen.group(1), stats and stats.group(1), flush=True)
        check(outputs[2] == outputs[8], f"Depth 8 changed the {name} output")


def main():
    choice = sys.argv[1]
    check(choice in ("step3", "step4", "kv64"), "Usage: features.py step3|step4|kv64")
    board.os.chdir(ROOT)
    board.os.umask(0o077)
    board.fence()
    board.guard.expect_ceiling(1850)
    board.kernel(int(time.time()))
    check(not any(k.startswith("Q36_") for k in board.os.environ), "Unset inherited Q36_ overrides")
    cwd, env = CONFIG["step4" if choice == "kv64" else choice]
    out = ROOT/"runs"/time.strftime(f"feat-%Y%m%d-%H%M%S-{choice}")
    out.mkdir()
    print(out, flush=True)
    board.sp.run(["./qwen", "stop"], check=True)
    draft = 2 if choice == "step3" else 8
    if choice == "kv64":
        kv64_checks(out, cwd, env, draft)
    if choice == "step4":
        cli_checks(out, cwd, env)
        server(out, "greedy-d2", cwd, env, draft=2)
        server(out, "greedy-d8", cwd, env, draft=8)
        d2, d8 = (json.loads((out/f"greedy-d{d}.json").read_text()) for d in (2, 8))
        check(texts(d2) == texts(d8), "Server replies differ between depth 2 and 8")
        print(f"server greedy: identical; median rate d2 {rate(d2)} t/s, d8 {rate(d8)} t/s", flush=True)
    if choice != "kv64":
        tool_checks(out, cwd, env, draft)
        checkpoint_checks(out, cwd, env, draft)
    board.fence()
    board.sp.run(["./qwen", "start", "stock"], check=True)
    board.sp.run(["./qwen", "status"], check=True)


if __name__ == "__main__":
    if sys.argv[1:2] == ["client"]:
        sys.path.insert(0, str(ROOT))
        board.os.chdir(ROOT)
        client(Path(sys.argv[2]), sys.argv[3])
    else:
        try:
            main()
        except RuntimeError as exc:
            sys.exit(str(exc))
