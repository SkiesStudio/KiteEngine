"""Regression tests for scripts/run_with_watchdog.py (120s/step inactivity watchdog)."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


ROOT = Path(__file__).resolve().parents[1]
WATCHDOG = ROOT / "scripts" / "run_with_watchdog.py"


class WatchdogTests(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory()
        self.work = Path(self.temp.name)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def test_heartbeat_resets_inactivity_timer(self) -> None:
        # Total ~1.0s > 0.55s inactivity limit, but each log interval (~0.25s) stays well under 0.55s.
        code = (
            "import time; "
            "[print(f'beat {i}', flush=True) or time.sleep(0.25) for i in range(4)]; "
            "print('done', flush=True)"
        )
        res = subprocess.run(
            [sys.executable, str(WATCHDOG), "--inactivity-timeout", "0.55", "--name", "heartbeat", "--", sys.executable, "-c", code],
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertIn("beat 3", res.stdout)
        self.assertIn("status=PASS", res.stdout)

    def test_silent_hang_aborts_immediately_and_kills_child_tree(self) -> None:
        # Parent logs once, spawns a child process that sleeps 30s holding inherited stdio, and goes silent.
        # Inactivity limit is 0.5s: watchdog must kill the whole tree cleanly well before 5s!
        code = (
            "import subprocess, sys, time; "
            "print('before_stall_marker', flush=True); "
            "subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)']); "
            "time.sleep(30)"
        )
        t0 = time.monotonic()
        log_file = self.work / "stall.log"
        res = subprocess.run(
            [
                sys.executable,
                str(WATCHDOG),
                "--inactivity-timeout",
                "0.5",
                "--name",
                "stall_case",
                "--log-file",
                str(log_file),
                "--",
                sys.executable,
                "-c",
                code,
            ],
            capture_output=True,
            text=True,
            timeout=10,
        )
        elapsed = time.monotonic() - t0
        self.assertEqual(res.returncode, 124, res.stdout + res.stderr)
        self.assertLess(elapsed, 5.0)
        self.assertIn("[WATCHDOG TIMEOUT]", res.stdout)
        self.assertIn("reason=INACTIVITY_TIMEOUT", res.stdout)
        self.assertIn("before_stall_marker", res.stdout)
        self.assertIn("before_stall_marker", log_file.read_text(encoding="utf-8"))

    def test_multistep_stops_immediately_when_step_stalls(self) -> None:
        marker = self.work / "step2_ran.txt"
        report = self.work / "report.json"
        steps = [
            {
                "name": "stalling_step1",
                "command": [sys.executable, "-c", "import time; print('step1 start', flush=True); time.sleep(20)"],
                "inactivity_timeout": 0.4,
            },
            {
                "name": "should_not_run_step2",
                "command": [sys.executable, "-c", f"from pathlib import Path; Path(r'{marker}').write_text('ran')"],
                "inactivity_timeout": 2.0,
            },
        ]
        steps_path = self.work / "steps.json"
        steps_path.write_text(json.dumps(steps), encoding="utf-8")
        res = subprocess.run(
            [sys.executable, str(WATCHDOG), "--steps-file", str(steps_path), "--report", str(report)],
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertEqual(res.returncode, 124, res.stdout + res.stderr)
        self.assertFalse(marker.exists(), "Step 2 must not run after Step 1 timed out")
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(len(data), 1)
        self.assertEqual(data[0]["status"], "INACTIVITY_TIMEOUT")


if __name__ == "__main__":
    unittest.main()
