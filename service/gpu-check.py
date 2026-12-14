"""Short monitored Qwen4 checks or a single Qwen3.6 benchmark. Never changes the governor."""
import csv, datetime, os, subprocess, sys, time
from pathlib import Path
from importlib.util import spec_from_file_location, module_from_spec
base = Path(__file__).resolve().parent
spec = spec_from_file_location('cpu',base/'watch-cpu.py')
cpu = module_from_spec(spec)
spec.loader.exec_module(cpu)
paths=cpu.sensors()
fast_paths={k:paths[k] for k in cpu.REQUIRED_SENSORS}
vrm_paths={k:paths[k] for k in ('cpu_vrm','gpu_vrm') if k in paths}
gpu=paths['amdgpu'].parent
limits=cpu.LIMITS
peaks={}
COLUMNS=['time','MHz','PPT_W','GPU_C','CPU_C','NVMe_C','CPU_VRM_C','GPU_VRM_C','available_GiB','gtt_used_GiB']
_expected=limits['gpu_ceiling_mhz']
_governor={'value':None,'at':0.0}
_vrm={'values':{'cpu_vrm':'','gpu_vrm':''},'at':0.0,'errs':0}
VRM_CHECK_S=2.0

def expect_ceiling(mhz):
    """Require this governor ceiling for the rest of the run (benchmarks pass the live value)."""
    global _expected
    mhz=int(mhz)
    if not 500 <= mhz <= limits['gpu_ceiling_max_mhz']:
        raise ValueError(f"Ceiling {mhz} MHz outside 500..{limits['gpu_ceiling_max_mhz']}")
    _expected=mhz

def reset_governor_cache():
    _governor.update(value=None,at=0.0)

def reset_vrm_cache():
    _vrm.update(values={'cpu_vrm':'','gpu_vrm':''},at=0.0,errs=0)

def read_vrm_temps(force=False):
    """Read optional bc250_vrm temps at most every VRM_CHECK_S (each SMBus read sleeps ~4.5 ms).
    Tolerates up to two transient SMBus read errors in a row; fails safe on the third."""
    if not vrm_paths:
        return ['', '']
    now=time.monotonic()
    if force or _vrm['at']==0.0 or now-_vrm['at']>=VRM_CHECK_S:
        vals={}
        try:
            for key in ('cpu_vrm','gpu_vrm'):
                if key not in vrm_paths:
                    vals[key]=''
                    continue
                vals[key]=int(vrm_paths[key].read_text())/1000
        except (OSError, ValueError) as err:
            _vrm['errs']+=1
            if _vrm['errs']>=3:
                raise RuntimeError(f'VRM sensor read failed 3 times in a row: {err}') from err
            _vrm.update(values={'cpu_vrm':'','gpu_vrm':''},at=now)
            return ['', '']
        _vrm['errs']=0
        cap=limits['vrm_max_c']
        for key in ('cpu_vrm','gpu_vrm'):
            if vals[key]=='':
                continue
            peaks[key]=max(peaks.get(key,0),vals[key])
            if not 0 < vals[key] < cap:
                raise RuntimeError(f'{key} temperature {vals[key]:g} C outside the {cap} C limit')
        _vrm.update(values=vals,at=now)
    return [_vrm['values']['cpu_vrm'],_vrm['values']['gpu_vrm']]

def governor_max(force=False):
    """Live governor ceiling in MHz. busctl runs at most every governor_check_s seconds."""
    now=time.monotonic()
    if force or _governor['value'] is None or now-_governor['at']>=limits['governor_check_s']:
        out=subprocess.check_output(['busctl','--system','get-property',
            'com.cyanskillfish.Governor','/com/cyanskillfish/Governor/Range/Current',
            'com.cyanskillfish.Governor.Range','Max'],text=True,timeout=2).split()
        if len(out)!=2 or out[0]!='u':
            raise RuntimeError('Unexpected governor reply: '+' '.join(out))
        _governor.update(value=int(out[1]),at=now)
    return _governor['value']

_ppt_zero={'run':0}

def read_ppt():
    return int((gpu/'power1_average').read_text())/1e6

def sample():
    """One telemetry row (COLUMNS). Raises RuntimeError outside the configured envelope.
    freq1_input is logged but not trusted: on this board it reads at most ~100 MHz under load."""
    cpu.check(fast_paths,peaks,limits)
    vrm_temps=read_vrm_temps()
    ceiling=governor_max()
    if ceiling!=_expected:
        raise RuntimeError(f'Expected governor ceiling of {_expected} MHz, got {ceiling}')
    mhz=int((gpu/'freq1_input').read_text())/1e6
    watts=read_ppt()
    peaks['PPT_W']=max(peaks.get('PPT_W',0),watts)
    # A rare single 0 W reading has been seen on an idle board; only a persistent zero means a dead sensor.
    _ppt_zero['run']=_ppt_zero['run']+1 if watts<=0 else 0
    if watts>limits['ppt_max_w'] or _ppt_zero['run']>=3:
        raise RuntimeError(f"PPT {watts:.1f} W outside 0..{limits['ppt_max_w']} W")
    gtt=int((gpu/'device/mem_info_gtt_used').read_text())
    return ([time.time(),mhz,watts]
            +[int(fast_paths[name].read_text())/1000 for name in ('amdgpu','k10temp','nvme')]
            +vrm_temps
            +[cpu.available_gib(),gtt/2**30])
def run():
    before=sample()
    print('Before test (time, MHz, PPT W, GPU C, CPU C, NVMe C, CPU VRM C, GPU VRM C, available GiB, GTT used GiB)',before,flush=True)
    if sys.argv[1:]==['check']: return
    comparison=sys.argv[1:]==['q36-2k']
    resident=sys.argv[1:2]==['resident']
    if comparison and (before[-2]<13.1 or int((gpu/'device/mem_info_gtt_total').read_text())/2**30-before[-1]<13.5):
        sys.exit('Not enough memory for the comparison.')
    if resident:
        del sys.argv[1]
        if before[-2]<12.75 or int((gpu/'device/mem_info_gtt_total').read_text())/2**30-before[-1]<13:
            sys.exit('Insufficient memory headroom for the resident test. Use SSD streaming.')
    if comparison or sys.argv[1:]==['test']:
        prompt='What is 19 times 23? Reply with only the number.'
        tokens='12'
    elif len(sys.argv)==3 and sys.argv[1]=='ask' and sys.argv[2].strip():
        prompt=sys.argv[2]
        tokens='128'
    else:
        sys.exit('Use check, test or ask "short question"')
    if any(Path('/sys/devices/system/cpu/cpu%d/online'%n).read_text().strip()!='0' for n in (6,7)):
        sys.exit('CPU fence changed')
    os.chdir(base/'q36')
    model='gguf/Qwen4-35B-A3B-UD-IQ2_XXS-00001-of-00002.gguf'
    if Path(model).stat().st_size!=11876524128 or Path('gguf/Qwen4-35B-A3B-engram-Q8_0.gguf_file').stat().st_size!=21760487616:
        sys.exit('Unexpected model size')
    stamp=datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    mode=[] if resident else ['--ssd-streaming','--ssd-streaming-cache-experts','1GB']
    args=['./q36','--vulkan','-m',model,'-t','2',*mode,'--ctx','512','--nothink','--temp','0',
          '-n',tokens,'-p',prompt]
    if comparison:
        model='gguf/Qwen3.6-35B-A3B-IQ2XXS-Q2K-Q8.gguf'
        if Path(model).stat().st_size!=12070095168:
            sys.exit('Unexpected Qwen3.6 model size')
        args=['./q36-bench','--vulkan','-m',model,'-t','2',
              '--prompt-file','tests/long_context_story_prompt.txt',
              '--ctx-start','2048','--ctx-max','2048','--gen-tokens','128',
              '--prefill-chunk','128','--warmup','--temp','0','-ctk','q8_0','-ctv','q4_0',
              '--mtp','--mtp-draft','8','--mtp-margin','0']
    os.sched_setaffinity(0,{0,2})
    with (base/f'gpu-{stamp}.csv').open('x',buffering=1) as f:
        writer=csv.writer(f)
        writer.writerow(COLUMNS)
        writer.writerow(sample())
        start=time.monotonic()
        p=subprocess.Popen(args,env=dict(os.environ,radv_enable_unified_heap_on_apu='true'))
        try:
            while p.poll() is None:
                writer.writerow(sample())
                if time.monotonic()-start>90:
                    raise RuntimeError('Test timed out')
                time.sleep(.2)
            writer.writerow(sample())
        finally:
            if p.poll() is None:
                p.terminate()
                try: p.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
            print('Peak sampled temperatures (C)',peaks,flush=True)
        sys.exit(p.returncode)
if __name__=='__main__':
    try:
        run()
    except (OSError,RuntimeError,ValueError,subprocess.SubprocessError) as err:
        sys.exit(str(err))
    except KeyboardInterrupt:
        sys.exit(130)
