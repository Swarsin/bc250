"""Unit tests for the BC-250 guard, launcher and server-profile logic. No model, no GPU work.

Run: python3 -B -m unittest discover -s tests -v   (from ~/board_work/llm)
"""
import json, os, subprocess, sys, tempfile, unittest
from pathlib import Path
from importlib.util import spec_from_file_location, module_from_spec

BASE = Path(__file__).resolve().parent.parent

def load(name, file):
    spec = spec_from_file_location(name, BASE/file)
    mod = module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod

class FakeSensor:
    """Temporary hwmon-style temp1_input files for check()."""
    def __init__(self, gpu=45.0, cpu=45.0, nvme=45.0, cpu_vrm=None, gpu_vrm=None):
        self.dir = tempfile.TemporaryDirectory()
        self.paths = {}
        items = [('amdgpu', gpu), ('k10temp', cpu), ('nvme', nvme)]
        if cpu_vrm is not None: items.append(('cpu_vrm', cpu_vrm))
        if gpu_vrm is not None: items.append(('gpu_vrm', gpu_vrm))
        for name, value in items:
            p = Path(self.dir.name)/name
            p.write_text(str(int(value*1000)))
            self.paths[name] = p
    def close(self):
        self.dir.cleanup()

class LimitsTest(unittest.TestCase):
    def setUp(self):
        self.cpu = load('cpu', 'watch-cpu.py')

    def write(self, data):
        f = tempfile.NamedTemporaryFile('w', suffix='.json', delete=False)
        json.dump(data, f); f.close()
        self.addCleanup(os.unlink, f.name)
        return Path(f.name)

    def test_defaults_merge(self):
        lim = self.cpu.load_limits(self.write({'gpu_ceiling_mhz': 1500}))
        self.assertEqual(lim['gpu_ceiling_mhz'], 1500)
        self.assertEqual(lim['nvme_max_c'], self.cpu.DEFAULT_LIMITS['nvme_max_c'])

    def test_hard_caps_rejected(self):
        for key, value in (('gpu_edge_max_c', 83), ('cpu_max_c', 90), ('nvme_max_c', 71),
                           ('vrm_max_c', 106), ('ppt_max_w', 230), ('gpu_ceiling_mhz', 2100),
                           ('gpu_ceiling_max_mhz', 2050)):
            with self.subTest(key=key):
                with self.assertRaises(ValueError):
                    self.cpu.load_limits(self.write({key: value}))

    def test_unknown_key_rejected(self):
        with self.assertRaises(ValueError):
            self.cpu.load_limits(self.write({'gpu_edge_max': 70}))

    def test_check_uses_configured_thresholds(self):
        lim = dict(self.cpu.DEFAULT_LIMITS, gpu_edge_max_c=60)
        s = FakeSensor(gpu=61)
        self.addCleanup(s.close)
        with self.assertRaises(RuntimeError):
            self.cpu.check(s.paths, {}, lim)
        s2 = FakeSensor(gpu=59)
        self.addCleanup(s2.close)
        peaks = {}
        self.cpu.check(s2.paths, peaks, lim)
        self.assertEqual(peaks['amdgpu'], 59)

    def test_check_nvme_and_cpu(self):
        lim = dict(self.cpu.DEFAULT_LIMITS)
        for kw in ({'nvme': lim['nvme_max_c']}, {'cpu': lim['cpu_max_c']},
                   {'cpu_vrm': lim['vrm_max_c']}, {'gpu_vrm': lim['vrm_max_c']}):
            s = FakeSensor(**kw)
            self.addCleanup(s.close)
            with self.subTest(kw=kw), self.assertRaises(RuntimeError):
                self.cpu.check(s.paths, {}, lim)
        ok = FakeSensor(cpu_vrm=60, gpu_vrm=72)
        self.addCleanup(ok.close)
        peaks = {}
        self.cpu.check(ok.paths, peaks, lim)
        self.assertEqual((peaks['cpu_vrm'], peaks['gpu_vrm']), (60, 72))

class GuardTest(unittest.TestCase):
    def setUp(self):
        self.guard = load('guard', 'gpu-check.py')
        self.calls = 0
        def fake(cmd, **kw):
            self.calls += 1
            return f'u {self.ceiling}\n'
        self.ceiling = 1175
        self.orig = self.guard.subprocess.check_output
        self.guard.subprocess.check_output = fake
        self.guard.reset_governor_cache()
        self.guard.expect_ceiling(1175)

    def tearDown(self):
        self.guard.subprocess.check_output = self.orig

    def test_governor_read_is_cached(self):
        self.guard.sample(); self.guard.sample(); self.guard.sample()
        self.assertEqual(self.calls, 1)

    def test_ceiling_change_stops(self):
        self.guard.sample()
        self.ceiling = 1500
        self.guard.reset_governor_cache()
        with self.assertRaises(RuntimeError):
            self.guard.sample()

    def test_expect_ceiling_above_max_rejected(self):
        with self.assertRaises(ValueError):
            self.guard.expect_ceiling(self.guard.limits['gpu_ceiling_max_mhz'] + 25)

    def test_ppt_limit(self):
        self.guard.limits = dict(self.guard.limits, ppt_max_w=0.5)
        with self.assertRaises(RuntimeError):
            self.guard.sample()

    def test_single_zero_ppt_tolerated(self):
        readings = iter([0.0, 40.0, 0.0, 0.0, 0.0])
        self.guard.read_ppt = lambda: next(readings)
        self.guard.sample()            # one transient zero: logged, not fatal
        self.guard.sample()
        self.guard.sample(); self.guard.sample()
        with self.assertRaises(RuntimeError):
            self.guard.sample()        # third zero in a row: sensor treated as failed

    def test_sample_row_shape(self):
        row = self.guard.sample()
        self.assertEqual(len(row), len(self.guard.COLUMNS))
        self.assertEqual(self.guard.COLUMNS[0], 'time')
        self.assertEqual(self.guard.COLUMNS[-2:], ['available_GiB', 'gtt_used_GiB'])
        self.assertIn('CPU_VRM_C', self.guard.COLUMNS)
        self.assertIn('GPU_VRM_C', self.guard.COLUMNS)

    def test_vrm_limit_stops(self):
        if not self.guard.vrm_paths:
            self.skipTest('bc250_vrm not loaded')
        self.guard.reset_vrm_cache()
        self.guard.limits = dict(self.guard.limits, vrm_max_c=1)
        with self.assertRaises(RuntimeError):
            self.guard.sample()

    def test_transient_vrm_read_error_tolerated(self):
        orig = self.guard.vrm_paths
        self.addCleanup(lambda: setattr(self.guard, 'vrm_paths', orig))
        missing = Path('/nonexistent/bc250_vrm_temp')
        good = FakeSensor(cpu_vrm=40, gpu_vrm=42)
        self.addCleanup(good.close)
        good_vrm = {'cpu_vrm': good.paths['cpu_vrm'], 'gpu_vrm': good.paths['gpu_vrm']}
        bad_vrm = {'cpu_vrm': missing, 'gpu_vrm': missing}
        self.guard.reset_vrm_cache()
        # fail, fail -> blank (not stale), then success resets streak, then fail does not stop
        self.guard.vrm_paths = bad_vrm
        self.assertEqual(self.guard.read_vrm_temps(force=True), ['', ''])
        self.assertEqual(self.guard.read_vrm_temps(force=True), ['', ''])
        self.guard.vrm_paths = good_vrm
        self.assertEqual(self.guard.read_vrm_temps(force=True), [40.0, 42.0])
        self.guard.vrm_paths = bad_vrm
        self.assertEqual(self.guard.read_vrm_temps(force=True), ['', ''])
        self.assertEqual(self.guard.read_vrm_temps(force=True), ['', ''])
        with self.assertRaises(RuntimeError):
            self.guard.read_vrm_temps(force=True)  # 3rd consecutive failure: fail safe

class ServeProfileTest(unittest.TestCase):
    def setUp(self):
        cwd = os.getcwd()
        self.serve = load('serve', 'serve.py')
        self.assertEqual(os.getcwd(), cwd, 'importing serve.py must not change directory')

    def test_defaults_from_profile(self):
        cfg = self.serve.parse([])
        prof = json.loads((BASE/'profile.json').read_text())
        for key in ('variant', 'mode', 'ctx', 'chunk', 'threads', 'ctk', 'ctv', 'kv_disk_mb', 'engram_cache_mb'):
            self.assertEqual(getattr(cfg, key), prof[key], key)

    def test_overrides_and_validation(self):
        cfg = self.serve.parse(['--variant', 'huihui', '--mode', 'plain', '--ctx', '131072',
                                '--ctk', 'q4_0', '--ctv', 'q4_0', '--kv-disk-mb', '0'])
        self.assertEqual((cfg.variant, cfg.mode, cfg.ctx, cfg.ctk), ('huihui', 'plain', 131072, 'q4_0'))
        for bad in (['--ctx', '100000'], ['--variant', 'other'], ['--chunk', '1024'],
                    ['--threads', '12'], ['--ctk', 'f32'], ['--kv-disk-mb', '20000'],
                    ['--engram-cache-mb', '32']):
            with self.subTest(bad=bad), self.assertRaises(SystemExit):
                self.serve.parse(bad)

    def test_mtp_opportunistic_flag(self):
        args = lambda *a: self.serve.server_args(self.serve.parse(list(a)))
        self.assertIn('--no-mtp-opportunistic', args('--mode', 'mtp'))
        on = args('--mode', 'mtp', '--mtp-opportunistic')
        self.assertIn('--mtp-opportunistic', on)
        self.assertNotIn('--no-mtp-opportunistic', on)
        with self.assertRaises(SystemExit):
            self.serve.parse(['--mode', 'plain', '--mtp-opportunistic'])

    def test_kv_dirs_isolated(self):
        a = self.serve.kv_dir(self.serve.parse(['--variant', 'stock']))
        b = self.serve.kv_dir(self.serve.parse(['--variant', 'huihui']))
        c = self.serve.kv_dir(self.serve.parse(['--variant', 'stock', '--mode', 'plain']))
        d = self.serve.kv_dir(self.serve.parse(['--variant', 'stock', '--ctk', 'q4_0']))
        self.assertEqual(len({a, b, c, d}), 4)
        self.assertEqual(a.parent.name, 'stock')
        self.assertEqual(b.parent.name, 'huihui')
        self.assertEqual(a.parent.parent, BASE/'kv-cache')

    def test_server_args(self):
        cfg = self.serve.parse(['--variant', 'stock', '--mode', 'mtp', '--ctx', '65536', '--kv-disk-mb', '6144'])
        args = self.serve.server_args(cfg)
        joined = ' '.join(args)
        self.assertIn('--host 127.0.0.1', joined)
        self.assertIn('--ctx 65536', joined)
        self.assertIn('-ctk q8_0', joined)
        self.assertIn('-ctv q4_0', joined)
        self.assertIn('--kv-disk-space-mb 6144', joined)
        self.assertIn('--kv-disk-dir ' + str(self.serve.kv_dir(cfg)), joined)
        self.assertIn('--mtp', args)
        self.assertNotIn('huihui', joined)
        off = self.serve.server_args(self.serve.parse(['--kv-disk-mb', '0', '--mode', 'plain']))
        self.assertNotIn('--kv-disk-dir', off)
        self.assertNotIn('--mtp', off)

    def test_greedy_requests_draft_deeper(self):
        # bc250/qwen4-step4: depth 8 adds exact suffix drafting for greedy replies (+18-25% on edits that copy
        # context). Opportunistic mode keeps depth 2: its accepted greedy tails replace sampled tokens.
        args = lambda *a: self.serve.server_args(self.serve.parse(list(a)))
        std, opp = args('--mode', 'mtp'), args('--mode', 'mtp', '--mtp-opportunistic')
        self.assertEqual(std[std.index('--mtp-draft')+1], '8')
        self.assertEqual(opp[opp.index('--mtp-draft')+1], '2')
        self.assertNotIn('--mtp-draft', args('--mode', 'plain'))

    def test_disk_checkpoints_on_by_default(self):
        # GPU-state checkpoints (bc250/qwen4-step3) restore a 60K-token conversation in ~1 s instead of 120 s.
        cfg = self.serve.parse([])
        self.assertGreaterEqual(cfg.kv_disk_mb, 4096)
        self.assertIn('--kv-disk-dir', self.serve.server_args(cfg))

    def test_memory_need_matches_measurements(self):
        need = lambda *a: self.serve.required_available_gib(self.serve.parse(list(a)))
        # Measured 2026-12-14 at ~13.4 GiB free: 64K MTP q8/q4 fits; 128K MTP q4/q4 crossed the 1 GiB floor.
        self.assertLess(need('--mode', 'mtp', '--ctx', '65536'), 13.3)
        self.assertGreater(need('--mode', 'mtp', '--ctx', '131072', '--ctk', 'q4_0', '--ctv', 'q4_0'), 13.4)
        self.assertLess(need('--mode', 'plain', '--ctx', '131072', '--ctk', 'q4_0', '--ctv', 'q4_0'), 13.1)

    def test_engine_options(self):
        # bc250/qwen4-daily: GPU top-k sampling and a bounded engram row cache, both env-gated in q36.
        env = self.serve.server_env(self.serve.parse([]))
        self.assertEqual(env['Q36_VK_SAMPLE_TOPK'], '1')
        self.assertEqual(env['Q36_QWEN4_ENGRAM_CACHE_MB'], '64')
        self.assertEqual(env['radv_enable_unified_heap_on_apu'], 'true')
        self.assertEqual(env['Q36_QWEN4_ENGRAM'], str(BASE/'q36'/self.serve.ENGRAM))
        off = self.serve.server_env(self.serve.parse(['--engram-cache-mb', '0']))
        self.assertEqual(off['Q36_QWEN4_ENGRAM_CACHE_MB'], '0')

    def test_engram_cache_counted_in_memory_need(self):
        need = lambda *a: self.serve.required_available_gib(self.serve.parse(list(a)))
        self.assertAlmostEqual(need('--engram-cache-mb', '64') - need('--engram-cache-mb', '0'), 64/1024)
        self.assertAlmostEqual(need('--engram-cache-mb', '256') - need('--engram-cache-mb', '0'), 256/1024)

    def test_memory_need_grows_with_context(self):
        p = self.serve.parse
        need = self.serve.required_available_gib
        self.assertLess(need(p(['--ctx', '32768'])), need(p(['--ctx', '65536'])))
        self.assertLess(need(p(['--ctx', '65536'])), need(p(['--ctx', '131072'])))
        self.assertLess(need(p(['--mode', 'plain'])), need(p(['--mode', 'mtp'])))
        self.assertLess(need(p(['--ctx', '131072', '--ctk', 'q4_0'])), need(p(['--ctx', '131072'])))

class LauncherTest(unittest.TestCase):
    """Stub service tools come first on PATH, so these tests can never start or stop a real server."""
    @classmethod
    def setUpClass(cls):
        cls.stubs = tempfile.TemporaryDirectory()
        for tool in ('systemctl', 'systemd-run', 'journalctl', 'curl', 'busctl'):
            p = Path(cls.stubs.name)/tool
            p.write_text('#!/bin/sh\necho "STUB ' + tool + ' $*"\nexit 3\n')
            p.chmod(0o755)

    @classmethod
    def tearDownClass(cls):
        cls.stubs.cleanup()

    def run_qwen(self, *args):
        env = dict(os.environ, QWEN_DRY_RUN='1', PATH=self.stubs.name + os.pathsep + os.environ['PATH'])
        return subprocess.run([str(BASE/'qwen'), *args], capture_output=True, text=True, env=env, timeout=20)

    def test_start_defaults_to_stock_mtp(self):
        r = self.run_qwen('start')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('--variant stock', r.stdout)
        self.assertIn('--mode mtp', r.stdout)

    def test_switch_requires_variant(self):
        r = self.run_qwen('switch')
        self.assertNotEqual(r.returncode, 0)
        r = self.run_qwen('switch', 'huihui', 'plain')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('stop', r.stdout)
        self.assertIn('--variant huihui --mode plain', r.stdout)

    def test_bad_variant(self):
        self.assertNotEqual(self.run_qwen('start', 'other').returncode, 0)
        self.assertNotEqual(self.run_qwen('start', 'stock', 'fast').returncode, 0)

if __name__ == '__main__':
    unittest.main()
