"""Serial, guarded host measurements. Never installs or selects a winner."""
import argparse
import csv
import fcntl
import hashlib
import io
import importlib.util
import json
import os
from pathlib import Path
import re
import signal
import statistics
import subprocess as sp
import sys
import time
import urllib.request

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(ROOT))
import serve

spec = importlib.util.spec_from_file_location("guard", ROOT/"gpu-check.py")
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)
MASK = Path("/sys/devices/system/cpu/online")
MTP = ["--mtp", "--mtp-draft", "2", "--mtp-margin", "0"]
# Candidates that ship a deeper greedy draft. Sampled and opportunistic runs keep depth 2, as serve.py does.
GREEDY_DRAFT = {"step4": 8}


def mtp(choice, sampled=False):
    depth = 2 if sampled else GREEDY_DRAFT.get(choice, 2)
    return ["--mtp", "--mtp-draft", str(depth), "--mtp-margin", "0"]
COMMON = ["-t", "8", "--prefill-chunk", "512", "-ctk", "q8_0", "-ctv", "q4_0"]
FAULT = re.compile(r"GPU reset|ring .*timeout|amdgpu.*(?:fault|timeout|error)|machine check|"
                   r"hardware error|\bmce\b|out of memory|oom[-_ ]kill|SMBus.*(?:fail|error)", re.I)
CONFIG = {
    "control": (ROOT/"q36", {}),
    "router": (ROOT/"q36", {"Q36_VK_ROUTER_FAST_PREFILL":"1"}),
    "gemm64": (ROOT/"q36", {"Q36_VK_MOE_GEMM_MIN":"64"}),
    "gemm32": (ROOT/"q36", {"Q36_VK_MOE_GEMM_MIN":"32"}),
    "delta": (ROOT/"q36", {"Q36_VK_DELTA_COL_PREFILL":"1"}),
    "profile": (HERE/"engine", {"Q36_Q4_PROFILE_PLE":"1","Q36_VK_QWEN4_PLE_OVERLAP":"0"}),
    "overlap": (HERE/"overlap", {}),
    "topk": (HERE/"topk", {"Q36_VK_SAMPLE_TOPK":"1"}),
    **{f"cache{m}":(HERE/"cache", {"Q36_QWEN4_ENGRAM_CACHE_MB":str(m)}) for m in (64,128,256)},
    # Promotion candidate: both patches on one branch (bc250/qwen4-daily), with the settings that won.
    "daily": (HERE/"daily", {"Q36_VK_SAMPLE_TOPK":"1","Q36_QWEN4_ENGRAM_CACHE_MB":"64"}),
}
# Branches stacked on bc250/qwen4-daily (checkpoints + tool speculation, then N-token verify):
# same env as daily, so their default path must reproduce the daily long run exactly.
for _name in ("step3","step4"):
    CONFIG[_name]=(HERE/_name, CONFIG["daily"][1])
DAILY_LIKE=("topk","daily","step3","step4")
LONG_CHOICES=("control","overlap","cache64","cache128","cache256",*DAILY_LIKE)


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def fence():
    check(MASK.read_text().strip()=="0-5,8-15", "CPU fence changed")


def active():
    result = sp.run(["systemctl","--user","is-active","bc250-qwen4"], capture_output=True,text=True)
    state = result.stdout.strip()
    check(state in ("active","inactive","unknown") and not result.stderr,
          f"Cannot verify service state: {state} {result.stderr}")
    return state=="active"


def monitor_csv(path, start=0, end=float("inf")):
    with path.open() as f:
        rows=[r for r in csv.DictReader(f) if start<=float(r["time"])<=end]
    check(rows, "Empty telemetry")
    last=float(rows[-1]["time"])
    result={"rows":len(rows), "span_s":round(last-float(rows[0]["time"]),1),
            "blank_vrm":sum(not r["GPU_VRM_C"] or not r["CPU_VRM_C"] for r in rows)}
    for key in guard.COLUMNS[2:-1]:
        values=[float(r[key]) for r in rows if r[key]]
        tail=[float(r[key]) for r in rows if r[key] and float(r["time"])>=last-60]
        check(values and tail, "Missing telemetry: "+key)
        extreme=min if key=="available_GiB" else max
        result[key]=[round(extreme(values),3),round(statistics.median(tail),3)]
    return result


def kernel(since):
    log=sp.check_output(["journalctl","-k","--since",f"@{since}","--no-pager","-o","cat"],text=True)
    for line in log.splitlines():
        if "UFW BLOCK" not in line and "RA24" not in line:
            check(not FAULT.search(line), line)


def terminate(p):
    if p.poll() is None:
        p.terminate()
        try: p.wait(timeout=3)
        except sp.TimeoutExpired:
            p.kill()
            p.wait()


def run(out, name, cmd, cwd, env, client=None, timeout=1200):
    """Run a single owned process under the board lock, with an optional API client."""
    fence()
    check(not active(),"Stop daily service first")
    with (ROOT/".cpu.lock").open("a") as lock, (out/(name+".csv")).open("x", buffering=1) as sensors, \
         (out/(name+".stdout")).open("x") as stdout, (out/(name+".log")).open("x") as stderr:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        first=guard.sample()
        # serve.py counts the engram cache; take the size from this run's env, not the daily profile.
        need=serve.required_available_gib(serve.parse(["--engram-cache-mb",env.get("Q36_QWEN4_ENGRAM_CACHE_MB","0")]))
        free=int((guard.gpu/"device/mem_info_gtt_total").read_text())/2**30-first[-1]
        check(first[-2]>=need and free>=need-.25, f"Insufficient RAM/GTT for {need:.3f} GiB")
        w=csv.writer(sensors)
        w.writerows([guard.COLUMNS,first])
        cmd=list(map(str,cmd))
        print(out.name,name,cmd,env,flush=True)
        (out/(name+".json")).write_text(json.dumps({"command":cmd,"cwd":str(cwd),"env":env,
            "commit":sp.check_output(["git","rev-parse","HEAD"],cwd=cwd,text=True).strip()}))
        settings={k:v for k,v in os.environ.items() if not k.startswith("Q36_")}
        settings.update(env,radv_enable_unified_heap_on_apu="true",
                        Q36_QWEN4_ENGRAM=str(ROOT/"q36"/serve.ENGRAM))
        since=int(time.time())
        start=time.monotonic()
        last=0
        child=None
        p=sp.Popen(cmd,stdout=stdout,stderr=stderr,cwd=cwd,env=settings)
        try:
            while p.poll() is None:
                fence()
                w.writerow(guard.sample())
                now=time.monotonic()
                check(now-start<timeout,"Timeout")
                if now-last>=1:
                    kernel(since)
                    last=now
                if client and child is None:
                    check(now-start<120,"API timeout")
                    try:
                        with urllib.request.urlopen("http://127.0.0.1:8000/v1/models",timeout=.3) as resp:
                            check(resp.status==200,"API")
                    except OSError:
                        pass
                    else:
                        child=sp.Popen(client,cwd=ROOT)
                if child and child.poll() is not None:
                    check(child.returncode==0,"API test failed")
                    p.terminate()
                    p.wait(timeout=10)
                    break
                time.sleep(.25)
            check(p.returncode==0 and (not client or child and child.poll()==0),
                  f"Failed {name}, inspect {stderr.name}")
            kernel(since)
        finally:
            if child: terminate(child)
            terminate(p)
    stats=monitor_csv(out/(name+".csv"))
    print(name,stats,flush=True)
    return stats


def report_cache(log):
    counts=re.findall(r"engram rows=(\d+) hits=(\d+) misses=(\d+)",log)
    for capacity, hits, misses in counts:
        total=int(hits)+int(misses)
        print("cache",capacity,"rows",hits,"hits",misses,"misses",
              round(100*int(hits)/total,3) if total else None,"percent")


def profile_summary(log):
    samples={}
    for rows,us in re.findall(r"ple_gather rows=(\d+) us=([\d.]+)",log):
        samples.setdefault(rows,[]).append(float(us)/1000)
    return {n:{"count":len(v),"mean_ms":statistics.mean(v),"median_ms":statistics.median(v),
               "p95_ms":sorted(v)[int(.95*len(v))]} for n,v in samples.items()}


def bench(out, choice, *, long=False, ref=None, ceiling=False):
    cwd,env=CONFIG[choice]
    model=ROOT/"q36"/serve.MODEL
    base=["--vulkan","-m",model,*COMMON]
    labels=["plain","mtp"]
    cached=bool(env.get("Q36_QWEN4_ENGRAM_CACHE_MB"))
    if long and choice in ("control",*DAILY_LIKE): labels+=["sample","opportunistic"]
    if choice in DAILY_LIKE:
        run(out,"pairs",["./tests/test_sample_topk","--vulkan"],cwd,env)
    if long and choice!="control":
        run(out,"parity",["./q36_test","--gpu-cpu-parity","--model",model,"--case","short_"],
            cwd,dict(env,Q36_TEST_THREADS="16"),timeout=7200)
        log=(out/"parity.log").read_text()+(out/"parity.stdout").read_text()
        check("skip" not in log.lower() and "short_" in log,"Check parity log for skipped tests")
    def compare(file):
        digest=hashlib.sha256(file.read_bytes()).hexdigest()
        print(file.name,digest)
        if ref: check(file.read_bytes()==(ref/file.name).read_bytes(),"Mismatch: "+file.name)
    for label in ("plain","mtp"):
        prompt=ROOT/"runs"/("lookup-prompt.txt" if label=="plain" else "code-prompt.txt")
        run(out,label+"-text",["./q36",*base,"--temp","0","--ctx","2048","--nothink",
            "-n","96" if label=="plain" else "128","--prompt-file",prompt,
            *(mtp(choice) if label=="mtp" else [])],cwd,env)
        text=out/(label+"-text.stdout")
        # References made at 1,850 MHz with these exact flags (-ctk/-ctv/--prefill-chunk change greedy text).
        expected=next((ROOT/"runs").glob("tune-20261214-*-brdflags1850-text"+("mtp" if label=="mtp" else "")+"/out.txt"))
        check(text.read_bytes()==expected.read_bytes(),"Greedy output differs from historical control")
        compare(text)
    if long and (choice=="control" or cached):
        # Separate processes keep hit counters independent of earlier prompts.
        for name,file in (("code","q36_qwen4_gpu.inc"),("mixed","../soak.py")):
            text=(ROOT/"q36"/file).read_text()
            if name=="mixed":
                from soak import PROMPTS
                text="\n".join(f"User: {q}\nAssistant: {a}" for q,a in zip(PROMPTS,
                    ["Use sorted intervals.","Sunlight scatters.","Water early.","Thunder struck.","TCP is reliable."]))
            (out/(name+".txt")).write_text((text+"\n")*(120000//len(text)+1))
            labels.append(name)
    for label in labels:
        sampled=label in ("sample","opportunistic")
        prompt=out/(label+".txt") if label in ("code","mixed") else "tests/long_context_story_prompt.txt"
        dest=out/label
        dest.mkdir()
        cmd=["./q36-bench",*base,"--temp","0.7" if sampled else "0",
             "--prompt-file",prompt,
             "--ctx-start","2048","--ctx-max","16384" if long or ceiling else "4096",
             "--ctx-alloc","65536" if long else "16640" if ceiling else "4352",
             "--step-mul","2","--gen-tokens","128","--warmup",
             *(mtp(choice,sampled) if label!="plain" else []),*(["--mtp-opportunistic"] if label=="opportunistic" else [])]
        if long and not sampled: cmd+=["--dump-frontier-logits-dir",dest]
        run(out,label,cmd,cwd,env)
        raw=(out/(label+".stdout")).read_text()
        print(raw)
        data=list(csv.DictReader(io.StringIO(raw)))
        check([int(r["ctx_tokens"]) for r in data]==([2048,4096,8192,16384] if long or ceiling else [2048,4096]),
              "Incomplete benchmark")
        check(all(int(r["gen_tokens"])==128 and float(r["gen_tps"])>0 and float(r["prefill_tps"])>0
                  for r in data),"Invalid rates")
        if long and not sampled:
            for ctx in (2048,4096,8192,16384):
                file=dest/f"frontier_{ctx:06}.logits.json"
                if ref: check(file.read_bytes()==(ref/label/file.name).read_bytes(),"Logit mismatch: "+str(file))
        log=(out/(label+".log")).read_text()
        if choice=="profile":
            summary=profile_summary(log)
            check(("16" if label=="plain" else "32") in summary,"Missing PLE timings")
            print(summary)
        if cached:
            report_cache(log)
    if long:
        for mode in ("standard","opportunistic"):
            cfg=serve.parse(["--mtp-opportunistic"] if mode=="opportunistic" else [])
            args=serve.server_args(cfg)
            args[args.index(serve.MODEL)]=str(model)
            if mode=="standard":
                args[args.index("--mtp-draft")+1]=mtp(choice)[2]
            # "server-" keeps these apart from the sampled q36-bench label "opportunistic".
            run(out,"server-"+mode,args,cwd,env,[sys.executable,"-B",__file__,"client",str(out),mode])
            if cached:
                report_cache((out/("server-"+mode+".log")).read_text())
            if ref:
                for prefix in (["temp-","mixed-"] if mode=="standard" else ["temp-"]):
                    file=prefix+mode+".jsonl"
                    check(seeded_answers(out/file)==seeded_answers(ref/file),"Server parity failed: "+file)


def seeded_answers(path):
    """Replies that must repeat exactly. temp-test.py seeds requests with 1000*rep+prompt, and q36-server
    reads seed 0 as "pick a random seed", so the rep 0 prompt 0 row differs even between two control runs."""
    rows=[json.loads(line) for line in path.read_text().splitlines()]
    return [r["answer"] for r in rows if not ("rep" in r and 1000*r["rep"]+r["prompt"]==0)]


def client(out,mode):
    from compare import req,user
    import soak
    label=out.name+"-"+mode
    sp.run([sys.executable,"-B","temp-test.py",label],check=True)
    (ROOT/"runs"/f"temp-{label}.jsonl").rename(out/f"temp-{mode}.jsonl")
    if mode!="standard": return
    with (out/"mixed-standard.jsonl").open("x") as f:
        for i,prompt in enumerate(soak.PROMPTS+["Explain in steps why 81 minus 12 equals 69."]):
            for tools in ([],soak.TOOLS):
                row=req([user(prompt)],256,tools=tools)
                check(row["answer"] and "\ufffd" not in row["answer"],"Empty or corrupt reply")
                print(json.dumps(dict(row,tools=bool(tools),prompt=i)),file=f,flush=True)
            ok,answer=soak.tool_round(i)
            check(ok,answer)
            print(json.dumps({"answer":answer,"tool":i}),file=f,flush=True)


def soak(out):
    sp.run(["./qwen","switch","stock"],check=True)
    sp.run(["./qwen","status"],check=True)
    check(active(),"No daily service")
    path=max((ROOT/"runs").glob("*-stock-mtp-65536-512-t8.csv"),key=lambda p:p.stat().st_mtime)
    start=time.time()
    check(path.stat().st_mtime>start-60,"Stale telemetry")
    p=sp.Popen([sys.executable,"-B","soak.py",out.name,"5"])
    log=ROOT/"runs"/f"soak-{out.name}.jsonl"
    try:
        while p.poll() is None:
            fence()
            kernel(int(start))
            check(time.time()-path.stat().st_mtime<12 and time.time()-start<480,"Stale telemetry or timeout")
            if log.exists():
                for line in log.read_text().splitlines(keepends=True):
                    if not line.endswith("\n"): continue
                    row=json.loads(line)
                    check(row["ok"] or row["kind"]=="arith","Failed soak check")
                    check("\ufffd" not in row["answer"],"Corrupt reply")
            time.sleep(.5)
        kernel(int(start))
        check(p.returncode==0,"Soak failed")
        rows=[json.loads(line) for line in log.read_text().splitlines()]
        check(all(r["ok"] or r["kind"]=="arith" for r in rows),"Failed soak check")
        check(any(r["kind"]=="needle" and r["prompt_tokens"]>=15000 for r in rows),"Missing cold needle")
        stats=monitor_csv(path,start)
        check(stats["span_s"]>=295,"Too few telemetry samples")
        print(path,stats)
        (out/"soak.json").write_text(json.dumps(stats,indent=2))
        return stats
    except BaseException:
        terminate(p)
        sp.run(["./qwen","stop"],check=True)
        raise


def main():
    os.chdir(ROOT)
    os.umask(0o077)
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("action",choices=["thermal","quick","long","upper"])
    ap.add_argument("choice",choices=CONFIG,default="control",nargs="?")
    ap.add_argument("--reference",type=Path)
    ap.add_argument("--check-2000",action="store_true")
    args=ap.parse_args()
    fence()
    check(any(os.access(p,os.R_OK|os.W_OK) for p in Path("/dev/dri").glob("renderD*")),
          "GPU render node unavailable")
    check(set(guard.vrm_paths)=={"cpu_vrm","gpu_vrm"},"Both VRM sensors required")
    check(serve.load_profile()==dict(variant="stock",mode="mtp",ctx=65536,chunk=512,threads=8,
                                    ctk="q8_0",ctv="q4_0",kv_disk_mb=0,engram_cache_mb=64),"Unexpected daily profile")
    for path,size in serve.SIZES.items():
        check((ROOT/"q36"/path).stat().st_size==size,"Model size changed")
    guard.expect_ceiling(2000 if args.action=="upper" else 1850)
    check(all(guard.sample()[6:8]),"VRM unavailable")
    kernel(int(time.time()))
    active()
    check(not any(key.startswith("Q36_") for key in os.environ),"Unset inherited Q36_ overrides")
    if args.action=="upper":
        check(not active(),"Service must be stopped")
        check(args.reference and (args.reference/"soak.json").is_file(),"Need thermal check")
        stats=json.loads((args.reference/"soak.json").read_text())
        check(stats["GPU_VRM_C"][0]<75 and not stats["blank_vrm"],"No 2000 MHz clearance")
        bench(args.reference,"control",ceiling=True)
        return
    if args.action=="long":
        check(args.choice=="control" or args.reference and (args.reference/"mtp").is_dir(),
              "Pass --reference runs/<long-control-directory>")
    if args.action=="quick":
        check(args.choice in ("control","router","gemm64","gemm32","delta","profile"),"Use long for candidates")
        check(args.choice=="control" or args.reference and (args.reference/"mtp-text.stdout").is_file(),
              "Pass --reference runs/<quick-control-directory>")
    if args.action=="long":
        check(args.choice in LONG_CHOICES,"Use quick for flags")
    out=ROOT/"runs"/time.strftime(f"speed-%Y%m%d-%H%M%S-{args.action}-{args.choice}")
    out.mkdir()
    print(out,flush=True)
    if args.action=="thermal":
        stats=soak(out)
        if not args.check_2000 or stats["GPU_VRM_C"][0]>=75 or stats["blank_vrm"]:
            return
        sp.run(["./qwen","stop"],check=True)
        check(not active(),"Service still active")
        sp.run(["./at-ceiling.sh","2000","--",sys.executable,"-B",__file__,"upper","--reference",out],check=True)
        guard.reset_governor_cache()
        guard.sample()
    else:
        sp.run(["./qwen","stop"],check=True)
        bench(out,args.choice,long=args.action=="long",ref=args.reference)
    fence()
    guard.sample()
    sp.run(["./qwen","start","stock"],check=True)
    sp.run(["./qwen","status"],check=True)


if __name__=="__main__":
    if sys.argv[1:2]==["client"]:
        client(Path(sys.argv[2]),sys.argv[3])
    else:
        signal.signal(signal.SIGTERM,lambda *_: sys.exit(143))
        try:
            main()
        except RuntimeError as exc:
            sys.exit(str(exc))
