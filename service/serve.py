"""Supervise one local QuarkStar Qwen4 server. No system or clock changes.

Defaults come from profile.json; flags override them. Started by `qwen` through run-local.
Each variant/mode/KV-type combination gets its own disk KV cache directory, because q36-server
names checkpoints by prompt bytes only and does not hash the weights.
"""
import argparse, csv, datetime, fcntl, json, os, signal, sys, time, subprocess
from pathlib import Path
from importlib.util import spec_from_file_location, module_from_spec

base = Path(__file__).resolve().parent
MODEL = 'gguf/Qwen4-35B-A3B-UD-IQ2_XXS-00001-of-00002.gguf'
ENGRAM = 'gguf/Qwen4-35B-A3B-engram-Q8_0.gguf_file'
SIZES = {MODEL: 11876524128, ENGRAM: 21760487616}
CTX_CHOICES = (4096, 8192, 16384, 32768, 65536, 131072)
KV_TYPES = ('f16', 'q8_0', 'q4_0')
KV_BYTES_PER_ELEM = {'f16': 2.0, 'q8_0': 34/32, 'q4_0': 18/32}
# Memory model fitted to q36-bench fills on 2026-12-14 (stock, 512 chunk, desktop running):
# near-empty use 10.57 GiB plain, +0.53 GiB with MTP, plus the raw KV for every allocated row
# (KV pages are committed as the context fills, so the full size must be free at start).
EMPTY_USE_GIB = {'plain': 10.57, 'mtp': 10.57 + 0.53}
GUARD_FLOOR_GIB = 1.0      # serve.py stops below this (limits.json min_available_gib)
MARGIN_GIB = 0.5           # covers the block-sized commits seen during long prefills
# KV elements per context row across Qwen4's full-attention layers (K and V each), from the
# raw KV buffer q36 reports for q8_0/q4_0: 300.01 MiB at 32,768 rows, 1200.01 MiB at 131,072.
KV_ELEMS_PER_ROW = 1200.01*2**20/131072/(34/32 + 18/32)
STOP_GRACE_S = 45   # q36-server saves the live conversation to the disk KV cache on SIGTERM
# bc250/qwen4-daily (measured 2026-12-14): Q36_VK_SAMPLE_TOPK picks top_k 1..64 candidates on the GPU
# at temperature > 0 (+51% temp 0.7 decode, same tokens); the engram row cache keeps hot n-gram rows
# in RAM instead of rereading them from NVMe (+2-4% prefill and decode, +12% temp 0.7). The cache
# is committed at startup, so its full size counts toward the memory need.
ENGRAM_CACHE_CHOICES = (0, 64, 128, 256)

def load_profile():
    return json.loads((base/'profile.json').read_text())

def parse(argv):
    prof = load_profile()
    ap = argparse.ArgumentParser(prog='serve.py', description=__doc__.splitlines()[0])
    ap.add_argument('--variant', choices=('stock', 'huihui'), default=prof['variant'])
    ap.add_argument('--mode', choices=('mtp', 'plain'), default=prof['mode'])
    ap.add_argument('--ctx', type=int, choices=CTX_CHOICES, default=prof['ctx'])
    ap.add_argument('--chunk', type=int, choices=(128, 256, 512), default=prof['chunk'],
                    help='Qwen4 caps prefill chunks at 512')
    ap.add_argument('--threads', type=int, choices=(2, 4, 8), default=prof['threads'])
    ap.add_argument('--ctk', choices=KV_TYPES, default=prof['ctk'])
    ap.add_argument('--ctv', choices=KV_TYPES, default=prof['ctv'])
    ap.add_argument('--kv-disk-mb', type=int, default=prof['kv_disk_mb'],
                    help='disk KV cache budget per directory; 0 disables it (max 16384)')
    ap.add_argument('--engram-cache-mb', type=int, choices=ENGRAM_CACHE_CHOICES, default=prof['engram_cache_mb'],
                    help='RAM cache for engram rows (needs bc250/qwen4-daily in q36); 0 disables it')
    ap.add_argument('--mtp-opportunistic', action='store_true',
                    help='keep MTP at temperature > 0 by accepting greedy draft tails (changes sampling)')
    cfg = ap.parse_args(argv)
    if cfg.mtp_opportunistic and cfg.mode != 'mtp':
        ap.error('--mtp-opportunistic needs --mode mtp')
    if cfg.kv_disk_mb and not 1024 <= cfg.kv_disk_mb <= 16384:
        ap.error('--kv-disk-mb must be 0 or 1024..16384')
    return cfg

def model_path(cfg):
    return MODEL if cfg.variant == 'stock' else 'gguf/huihui/' + Path(MODEL).name

def kv_dir(cfg):
    return base/'kv-cache'/cfg.variant/f'{cfg.mode}-k{cfg.ctk}-v{cfg.ctv}'

def raw_kv_gib(cfg):
    return KV_ELEMS_PER_ROW*(KV_BYTES_PER_ELEM[cfg.ctk] + KV_BYTES_PER_ELEM[cfg.ctv])*cfg.ctx/2**30

def required_available_gib(cfg):
    return EMPTY_USE_GIB[cfg.mode] + raw_kv_gib(cfg) + cfg.engram_cache_mb/1024 + GUARD_FLOOR_GIB + MARGIN_GIB

def server_args(cfg):
    args = ['./q36-server', '--vulkan', '-m', model_path(cfg), '--host', '127.0.0.1', '--port', '8000',
            '-t', str(cfg.threads), '--ctx', str(cfg.ctx), '--prefill-chunk', str(cfg.chunk), '-n', '3072',
            '-ctk', cfg.ctk, '-ctv', cfg.ctv]
    if cfg.kv_disk_mb:
        args += ['--kv-disk-dir', str(kv_dir(cfg)), '--kv-disk-space-mb', str(cfg.kv_disk_mb)]
    if cfg.mode == 'mtp':
        # Without opportunistic mode the server samples every token at temperature > 0,
        # which bypasses MTP; with it, sampled block starts are followed by greedy draft tails.
        args += ['--mtp', '--mtp-draft', '2', '--mtp-margin', '0',
                 '--mtp-opportunistic' if cfg.mtp_opportunistic else '--no-mtp-opportunistic']
    return args

def server_env(cfg):
    return dict(os.environ, radv_enable_unified_heap_on_apu='true', Q36_QWEN4_ENGRAM=str(base/'q36'/ENGRAM),
                Q36_VK_SAMPLE_TOPK='1', Q36_QWEN4_ENGRAM_CACHE_MB=str(cfg.engram_cache_mb))

def make_private_dirs(path):
    """Create kv-cache/<variant>/<profile> with mode 0700 at every level we own."""
    for p in reversed([path, *path.parents]):
        if p == base or base not in p.parents:
            continue
        p.mkdir(mode=0o700, exist_ok=True)
        p.chmod(0o700)

def main(argv):
    cfg = parse(argv)
    spec = spec_from_file_location('guard', base/'gpu-check.py')
    guard = module_from_spec(spec)
    spec.loader.exec_module(guard)
    os.chdir(base/'q36')
    os.umask(0o077)
    lock = open(base/'.cpu.lock', 'a')
    try: fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError: sys.exit('Another local model is running.')
    if Path('/sys/devices/system/cpu/online').read_text().strip() != '0-5,8-15':
        sys.exit('CPU fence changed')
    for rel, size in ((model_path(cfg), SIZES[MODEL]), (ENGRAM, SIZES[ENGRAM])):
        if Path(rel).stat().st_size != size:
            sys.exit('Unexpected model size: ' + rel)
    if cfg.mode == 'mtp' and 'if (proposal==eos) proposal=-1;' not in Path('q36.c').read_text():
        sys.exit('MTP needs patches/qwen4-mtp-no-eos-draft.patch in q36 (rebuild after applying). Use plain.')
    if cfg.engram_cache_mb and not Path('q36_qwen4_cache.inc').is_file():
        sys.exit('The engram cache needs bc250/qwen4-daily in q36 (rebuild after switching). Use --engram-cache-mb 0.')
    first = guard.sample()
    need = required_available_gib(cfg)
    gtt_free = int((guard.gpu/'device/mem_info_gtt_total').read_text())/2**30 - first[-1]
    if first[-2] < need or gtt_free < need - 0.25:
        sys.exit(f'Need {need:.2f} GiB RAM and GTT for this profile; {first[-2]:.2f} GiB RAM and '
                 f'{gtt_free:.2f} GiB GTT free. Close large apps, lower --ctx or check the LLM boot entry.')
    if cfg.kv_disk_mb:
        make_private_dirs(kv_dir(cfg))
    args = server_args(cfg)
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    path = base/'runs'/f'{stamp}-{cfg.variant}-{cfg.mode}-{cfg.ctx}-{cfg.chunk}-t{cfg.threads}.csv'
    stopping = False
    def stop(*_):
        nonlocal stopping
        stopping = True
    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    kv = f'{kv_dir(cfg)} ({cfg.kv_disk_mb} MB)' if cfg.kv_disk_mb else 'off'
    print(f'Qwen4 {cfg.variant} {cfg.mode}, ctx={cfg.ctx}, chunk={cfg.chunk}, threads={cfg.threads}, '
          f'kv={cfg.ctk}/{cfg.ctv}, disk cache {kv}, engram cache {cfg.engram_cache_mb} MB, ceiling {guard.governor_max()} MHz. Monitoring {path}', flush=True)
    with path.open('x', buffering=1) as fh:
        writer = csv.writer(fh)
        writer.writerow(guard.COLUMNS)
        writer.writerow(first)
        p = subprocess.Popen(args, env=server_env(cfg))
        try:
            lastlog = 0
            while not stopping and p.poll() is None:
                row = guard.sample()
                hot = row[2] > 60 or row[3] >= 50
                if row[0]-lastlog > 4 or hot or row[-2] < 1.5:
                    writer.writerow(row)
                    lastlog = row[0]
                time.sleep(.25 if hot else .75)
        finally:
            if p.poll() is None:
                p.terminate()
                try: p.wait(timeout=STOP_GRACE_S)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
            print('Peak sampled values', {k: round(v, 2) for k, v in guard.peaks.items()}, flush=True)
    return 0 if stopping else p.returncode

if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
