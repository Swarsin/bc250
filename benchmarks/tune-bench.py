"""Guarded q36-bench runs for Qwen4 tuning. Uses the service's lock and guard limits.

Never changes clocks, boot settings or the CPU fence. Stop the service first.
Usage: tune-bench.py LABEL [stock|huihui|q36] [--timeout S] [--bin q36-bench|q36] -- extra args
The live governor ceiling is accepted if it is within limits.json gpu_ceiling_max_mhz,
and must stay unchanged for the whole run.
Results: runs/tune-<stamp>-<label>/{bench.csv,bench.log,sensors.csv,cmd.txt}
"""
import csv, datetime, fcntl, os, subprocess, sys, time
from pathlib import Path
from importlib.util import spec_from_file_location, module_from_spec

base = Path(__file__).resolve().parent
spec = spec_from_file_location('guard', base/'gpu-check.py')
guard = module_from_spec(spec)
spec.loader.exec_module(guard)

def main():
    if '--' not in sys.argv or len(sys.argv) < 3:
        sys.exit(__doc__)
    split = sys.argv.index('--')
    label, *rest = sys.argv[1:split]
    timeout = 420
    if '--timeout' in rest:
        i = rest.index('--timeout')
        timeout = int(rest[i+1]); del rest[i:i+2]
    binary = 'q36-bench'
    if '--bin' in rest:
        i = rest.index('--bin')
        binary = rest[i+1]; del rest[i:i+2]
        if binary not in ('q36-bench', 'q36'):
            sys.exit('--bin must be q36-bench or q36')
    variant = rest[0] if rest else 'huihui'
    extra = sys.argv[split+1:]
    if variant not in ('stock', 'huihui', 'q36') or not label.replace('-', '').isalnum() or not 30 <= timeout <= 7200:
        sys.exit('Bad label, variant or timeout')
    lock = open(base/'.cpu.lock', 'a')
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        sys.exit('Another local model is running. Stop the service first.')
    if Path('/sys/devices/system/cpu/online').read_text().strip() != '0-5,8-15':
        sys.exit('CPU fence changed')
    os.chdir(base/'q36')
    model = 'gguf/Qwen4-35B-A3B-UD-IQ2_XXS-00001-of-00002.gguf'
    engram = base/'q36/gguf/Qwen4-35B-A3B-engram-Q8_0.gguf_file'
    if variant == 'q36':
        model = 'gguf/Qwen3.6-35B-A3B-IQ2XXS-Q2K-Q8.gguf'
        if Path(model).stat().st_size != 12070095168:
            sys.exit('Unexpected Qwen3.6 model size')
    else:
        if variant == 'huihui':
            model = 'gguf/huihui/' + Path(model).name
        if Path(model).stat().st_size != 11876524128 or engram.stat().st_size != 21760487616:
            sys.exit('Unexpected model size')
    guard.expect_ceiling(guard.governor_max(force=True))
    first = guard.sample()
    gtt_free = int((guard.gpu/'device/mem_info_gtt_total').read_text())/2**30 - first[-1]
    if first[-2] < 12.75 or gtt_free < 13:
        sys.exit(f'Only {first[-2]:.2f} GiB RAM / {gtt_free:.2f} GiB GTT free. Close large apps.')
    out = base/'runs'/f"tune-{datetime.datetime.now():%Y%m%d-%H%M%S}-{label}"
    out.mkdir(mode=0o700)
    args = ['./' + binary, '--vulkan', '-m', model, '--temp', '0', *extra]
    (out/'cmd.txt').write_text(' '.join(args) + f'\nceiling {guard.governor_max()} MHz\n')
    env = dict(os.environ, radv_enable_unified_heap_on_apu='true', Q36_QWEN4_ENGRAM=str(engram))
    with (out/'sensors.csv').open('x', buffering=1) as fh, \
         (out/('bench.csv' if binary == 'q36-bench' else 'out.txt')).open('x') as csvout, (out/'bench.log').open('x') as log:
        w = csv.writer(fh)
        w.writerow(guard.COLUMNS)
        w.writerow(first)
        start = time.monotonic()
        p = subprocess.Popen(args, env=env, stdout=csvout, stderr=log)
        try:
            while p.poll() is None:
                w.writerow(guard.sample())
                if time.monotonic() - start > timeout:
                    raise RuntimeError('Benchmark timed out')
                time.sleep(.5)
            w.writerow(guard.sample())
        finally:
            if p.poll() is None:
                p.terminate()
                try: p.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    p.kill(); p.wait()
            peaks = {k: round(v, 2) for k, v in guard.peaks.items()}
            print(f'{label}: exit {p.returncode}, {time.monotonic()-start:.0f}s, peaks {peaks}, {out}', flush=True)
    print((out/('bench.csv' if binary == 'q36-bench' else 'out.txt')).read_text(), end='')
    return p.returncode

if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, RuntimeError, ValueError, subprocess.SubprocessError) as err:
        sys.exit(str(err))
    except KeyboardInterrupt:
        sys.exit(130)
