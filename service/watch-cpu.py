"""Sensor limits shared by every BC-250 launcher, plus a supervised CPU-only QuarkStar session.

Limits come from limits.json beside this file. Values above HARD_CAPS are refused, so an edit
cannot loosen the plan's abort thresholds (82 °C GPU/CPU, 70 °C NVMe, 105 °C VRM, 220 W, 2000 MHz).
"""
import json, os, subprocess, sys, time
from pathlib import Path

LIMITS_PATH = Path(__file__).resolve().parent/'limits.json'
DEFAULT_LIMITS = {
    'gpu_ceiling_mhz': 1175,      # approved daily governor ceiling; services require it exactly
    'gpu_ceiling_max_mhz': 2000,  # highest ceiling a benchmark may run under
    'gpu_edge_max_c': 80,
    'cpu_max_c': 80,
    'nvme_max_c': 68,
    'vrm_max_c': 95,
    'ppt_max_w': 200,
    'min_available_gib': 1.0,
    'governor_check_s': 5,        # seconds between busctl reads of the governor ceiling
}
HARD_CAPS = {'gpu_ceiling_mhz': 2000, 'gpu_ceiling_max_mhz': 2000, 'gpu_edge_max_c': 82,
             'cpu_max_c': 82, 'nvme_max_c': 70, 'vrm_max_c': 105, 'ppt_max_w': 220, 'governor_check_s': 30}
HARD_FLOORS = {'min_available_gib': 0.5, 'governor_check_s': 0}

def load_limits(path=LIMITS_PATH):
    limits = dict(DEFAULT_LIMITS)
    if Path(path).exists():
        data = json.loads(Path(path).read_text())
        unknown = set(data) - set(DEFAULT_LIMITS)
        if unknown:
            raise ValueError(f'Unknown limit keys in {path}: {sorted(unknown)}')
        limits.update(data)
    for key, value in limits.items():
        if not isinstance(value, (int, float)) or (value <= 0 and key != 'governor_check_s'):
            raise ValueError(f'Limit {key} must be a positive number')
        if key in HARD_CAPS and value > HARD_CAPS[key]:
            raise ValueError(f'Limit {key}={value} exceeds the hard cap {HARD_CAPS[key]}')
        if key in HARD_FLOORS and value < HARD_FLOORS[key]:
            raise ValueError(f'Limit {key}={value} is below the floor {HARD_FLOORS[key]}')
    if limits['gpu_ceiling_mhz'] > limits['gpu_ceiling_max_mhz']:
        raise ValueError('gpu_ceiling_mhz is above gpu_ceiling_max_mhz')
    return limits

LIMITS = load_limits()
REQUIRED_SENSORS = ('amdgpu', 'k10temp', 'nvme')
TEMP_LIMIT_KEY = {
    'amdgpu': 'gpu_edge_max_c',
    'k10temp': 'cpu_max_c',
    'nvme': 'nvme_max_c',
    'cpu_vrm': 'vrm_max_c',
    'gpu_vrm': 'vrm_max_c',
}

def sensors():
    paths = {}
    for hw in Path('/sys/class/hwmon').glob('hwmon*'):
        name=(hw/'name').read_text().strip()
        if name in REQUIRED_SENSORS:
            paths[name]=hw/'temp1_input'
        elif name == 'bc250_vrm':
            if (hw/'temp1_input').exists(): paths['cpu_vrm']=hw/'temp1_input'
            if (hw/'temp2_input').exists(): paths['gpu_vrm']=hw/'temp2_input'
    if not set(REQUIRED_SENSORS) <= set(paths):
        raise RuntimeError('Expected BC-250 temperature sensors unavailable')
    return paths

def available_gib():
    for line in Path('/proc/meminfo').read_text().splitlines():
        if line.startswith('MemAvailable:'):
            return int(line.split()[1])/2**20
    raise RuntimeError('MemAvailable missing')

def check(paths, peaks, limits=None):
    """Record peak temperatures and raise RuntimeError past any configured limit."""
    limits = limits or LIMITS
    for name,path in paths.items():
        temp=int(path.read_text())/1000
        peaks[name]=max(peaks.get(name,0),temp)
        cap = limits[TEMP_LIMIT_KEY[name]]
        if not 0 < temp < cap:
            raise RuntimeError(f'{name} temperature {temp:g} C outside the {cap} C limit')
    if available_gib() < limits['min_available_gib']:
        raise RuntimeError(f"Less than {limits['min_available_gib']} GiB available, stopping")

def main():
    paths=sensors()
    peaks={}
    check(paths,peaks)
    if sys.argv[1:] == ['check']:
        print(peaks)
        return 0
    if sys.argv[1:2]!=['--cpu'] or any(x in sys.argv for x in ('--vulkan','--metal','--backend')):
        raise RuntimeError('CPU mode required')
    allowed=os.sched_getaffinity(0)
    if not {0,2} <= allowed:
        raise RuntimeError('CPU 0 or 2 unavailable')
    os.sched_setaffinity(0,{0,2})
    os.nice(12)
    p=subprocess.Popen(['./q36',*sys.argv[1:]])
    try:
        while p.poll() is None:
            check(paths,peaks)
            time.sleep(.5)
        return p.returncode
    finally:
        if p.poll() is None:
            p.terminate()
            try: p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        print('Peak sampled temperatures (C)',peaks,file=sys.stderr)

if __name__=='__main__':
    try: sys.exit(main())
    except (RuntimeError,OSError,ValueError) as err:
        sys.exit(str(err))
    except KeyboardInterrupt:
        sys.exit(130)
