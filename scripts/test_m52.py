import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import m52_replay as replay
import m52_report as report


class TimingTests(unittest.TestCase):
    def test_join(self):
        frames = [dict(frame="1", backend="dx12", validation="0", vsync="0", pso_pending="0", pso_created="0",
                       dropped="0", width="1280", height="720", hz="1000000", gpu_valid="1", cpu_ms="4",
                       wall_ms="5", gpu_ms="3", resident_bytes="192", vram_committed_bytes="900", queue_waits="0")]
        passes = [dict(frame="1", queue="Graphics", name="Resolve", gpu_valid="1", gpu_ms="2")]
        with patch.object(report, "read", lambda _, name: {"frames": frames, "passes": passes, "scopes": []}[name]):
            def run(backend="dx12", validation=False):
                return report.summarize(None, backend, validation, 1)
            self.assertFalse(run()["errors"])
            self.assertTrue(run("vulkan")["errors"])
            self.assertTrue(run(validation=True)["errors"])
            with self.assertRaises(ValueError):
                report.aggregate([run()] * 3)
            passes[0]["gpu_valid"] = "0"
            self.assertTrue(run()["errors"])
            passes.clear()
            self.assertTrue(run()["errors"])
            frames[0]["gpu_valid"] = "0"
            self.assertEqual(run()["gpu_ms"]["valid"], 0)
            frames.clear()
            self.assertTrue(run()["errors"])


class ReplayTests(unittest.TestCase):
    def test_replay(self):
        with tempfile.TemporaryDirectory() as root:
            def project(path):
                scene = path / replay.SCENE
                scene.parent.mkdir(parents=True)
                scene.write_bytes(b"frozen")
            host = dict.fromkeys(["gpu", "driver", "display", "power", "compiler", "cache"], "test")

            def run(name, track, rev="pre", trace=False):
                with patch.object(replay, "unpack", project):
                    return replay.prepare(Path(root) / name, track, 120, 1000, host,
                                          replay.REVISIONS[rev], "Release", "dx12", False, trace)
            for track in ("idle", "orbit"):
                first = run(track, track)
                second = run(track + "-2", track)
                self.assertEqual(first, second)
                self.assertEqual(first["inputs_sha256"], run(track + "-3", track, "main")["inputs_sha256"])
                with self.assertRaises(FileExistsError):
                    run(track, track)
                self.assertEqual(first["inputs"]["files"], replay.inventory(Path(root) / track / "Sandbox"))
            with self.assertRaises(ValueError):
                run("invalid", "orbit", trace=True)
            self.assertEqual(replay.camera("idle", 1), replay.camera("orbit", 0))
            self.assertNotEqual(replay.camera("idle", 1), replay.camera("orbit", 1))
            self.assertEqual(replay.camera("orbit", 0)["pose"], replay.camera("orbit", 240)["pose"])


if __name__ == "__main__":
    unittest.main()
