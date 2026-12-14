import csv
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import board

class TestBoard(unittest.TestCase):
    def test_fence(self):
        with patch.object(board,"MASK") as f:
            f.read_text.return_value="0-5,8-15\n"
            board.fence()
            f.read_text.return_value="0-15"
            with self.assertRaises(RuntimeError):
                board.fence()

    def test_telemetry(self):
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/"samples.csv"
            with path.open("w") as f:
                writer=csv.writer(f)
                writer.writerow(board.guard.COLUMNS)
                for t,vrm,ram in [(0,80,2.1),(5,71,2.2),(60,"",2.4),(80,69,1.9),(100,67,2.3)]:
                    writer.writerow([t,0,140,70,68,58,vrm,vrm,ram,11])
            data=board.monitor_csv(path,1)
            self.assertEqual(data["GPU_VRM_C"],[71,68])
            self.assertEqual(data["blank_vrm"],1)
            self.assertEqual(data["available_GiB"],[1.9,2.3])

    def test_profile(self):
        data=board.profile_summary("ple_gather rows=16 us=100.1\nple_gather rows=32 us=200.5")
        self.assertEqual(data["32"]["count"],1)
        self.assertAlmostEqual(data["16"]["mean_ms"],.1001)

    def test_bus_denial(self):
        with patch.object(board.sp,"run") as run:
            run.return_value.stdout=""
            run.return_value.stderr="Operation not permitted"
            with self.assertRaises(RuntimeError):
                board.active()

    def test_faults(self):
        for text in ("GPU reset","ring gfx timeout","mce: Hardware Error","oom-kill","SMBus read failed"):
            with patch.object(board.sp,"check_output",return_value=text),self.assertRaises(RuntimeError):
                board.kernel(0)

    def test_seed_zero_skipped(self):
        # q36-server treats seed 0 as "random"; temp-test.py sends 1000*rep+prompt, so rep 0 prompt 0 never repeats.
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/"temp-standard.jsonl"
            path.write_text('{"rep":0,"prompt":0,"answer":"random"}\n{"rep":0,"prompt":1,"answer":"a"}\n'
                            '{"answer":"m","prompt":0,"tools":false}\n{"answer":"t","tool":0}\n')
            self.assertEqual(board.seeded_answers(path),["a","m","t"])

    def test_daily_combines_winners(self):
        cwd,env=board.CONFIG["daily"]
        self.assertEqual(env,{**board.CONFIG["topk"][1],**board.CONFIG["cache64"][1]})
        self.assertEqual(cwd.name,"daily")

    def test_stacked_candidates_use_daily_settings(self):
        # step3/step4 sit on top of bc250/qwen4-daily, so they run with the daily env and get
        # the same sampled benches, top-k pair test and long-run eligibility as "daily".
        for name in ("step3","step4"):
            cwd,env=board.CONFIG[name]
            self.assertEqual(cwd.name,name)
            self.assertEqual(env,board.CONFIG["daily"][1])
            self.assertIn(name,board.DAILY_LIKE)
            self.assertIn(name,board.LONG_CHOICES)

    def test_greedy_draft_depth_per_candidate(self):
        # step4 ships --mtp-draft 8 for greedy work only; sampled and opportunistic runs keep depth 2.
        self.assertEqual(board.mtp("step4"),["--mtp","--mtp-draft","8","--mtp-margin","0"])
        self.assertEqual(board.mtp("step4",sampled=True),board.MTP)
        for name in ("daily","step3","control"):
            self.assertEqual(board.mtp(name),board.MTP)

    def test_gate(self):
        with patch.object(board.os,"access",return_value=False),patch.object(board.sp,"run") as run, \
                patch.object(board.sys,"argv",["board.py","thermal"]),self.assertRaisesRegex(RuntimeError,"render node"):
            board.main()
        run.assert_not_called()

if __name__=="__main__":
    unittest.main()
