import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import m52_replay as replay
import m52_report as report


class TimingTests(unittest.TestCase):
    def test_aggregate_requires_matched_inputs(self):
        stats = report.stats([1.0] * 1000)
        run = dict(editor=True, inputs_sha256="idle", revision="test", backend="dx12",
                   validation=False, viewport_hz=[(1280, 720, 1000000)], errors=[], frames=1000,
                   wall_ms=stats, cpu_ms=stats, gpu_ms=stats, preview_gpu_ms=report.stats([2.0] * 500))
        self.assertEqual(report.aggregate([run] * 3)["preview_gpu_ms"]["worst_p95"], 2)
        for change in [dict(inputs_sha256="orbit"), dict(revision="other"), dict(editor=False),
                       dict(preview_gpu_ms=None), dict(validation=True), dict(errors=["dropped"])]:
            with self.assertRaises(ValueError):
                report.aggregate([run, run, {**run, **change}])

    def test_preview_is_separate(self):
        rows = dict(frames=[dict(frame="1", backend="dx12", validation="0", vsync="0", pso_pending="0",
                    pso_created="0", dropped="0", width="32", height="32", hz="1000000", gpu_valid="1",
                    cpu_ms="4", wall_ms="5", gpu_ms="3", resident_bytes="192", vram_committed_bytes="900",
                    queue_waits="0")],
                    passes=[dict(frame="1", queue="Graphics", name="Resolve", gpu_valid="1", gpu_ms="2", view="0"),
                            dict(frame="1", queue="Graphics", name="Resolve", gpu_valid="1", gpu_ms="4", view="1")],
                    scopes=[dict(frame="1", name="Application::Present", cpu_ms="2", calls="1"),
                            dict(frame="1", name="Editor::AssetPreview", cpu_ms="1", calls="1")],
                    previews=[dict(frame="1", view="1", gpu_ms="4", gpu_valid="1")])
        with tempfile.TemporaryDirectory() as root, patch.object(report, "read", lambda _, name: rows[name]):
            def run():
                return report.summarize(Path(root), "dx12", False, 1, True)
            self.assertIn("preview GPU timing unavailable", run()["errors"])
            (Path(root) / "previews.csv").touch()
            self.assertFalse(run()["errors"])
            self.assertEqual(run()["preview_gpu_ms"]["p50"], 4)
            self.assertEqual(run()["gpu_ms"]["p50"], 3)
            rows["previews"][0]["frame"] = "2"
            self.assertIn("missing or unexpected preview coverage", run()["errors"])
            rows["previews"].clear()
            self.assertTrue(run()["errors"])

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
            passes.append(dict(frame="1", queue="AsyncCompute", name="AO", gpu_valid="0", gpu_ms="0"))
            self.assertIn("missing pass timestamp", run()["errors"])
            passes[1].update(gpu_valid="1", gpu_ms="1.5")
            self.assertEqual(run()["passes_ms"]["AsyncCompute/AO"]["p50"], 1.5)
            self.assertEqual(run()["gpu_ms"]["p50"], 3)  # Never sum overlapping queues.
            passes[0]["gpu_valid"] = "0"
            self.assertTrue(run()["errors"])
            passes.clear()
            self.assertTrue(run()["errors"])
            frames[0]["gpu_valid"] = "0"
            self.assertEqual(run()["gpu_ms"]["valid"], 0)
            frames.clear()
            self.assertTrue(run()["errors"])


class ReplayTests(unittest.TestCase):
    def test_light_controls(self):
        with tempfile.TemporaryDirectory() as root:
            project = Path(root)
            scene = project / replay.SCENE
            scene.parent.mkdir(parents=True)
            scene.write_bytes(b"Entities:\n  - Entity: 12\n  - Entity: 6870161715846473118\n      Tag: Terrain\n")
            config = project / "Sandbox.kiteproj"
            config.write_bytes(b"Project:\n  Plugins:\n    - kite.terrain\n")
            replay.light_fixture(project)
            self.assertEqual(scene.read_bytes(), b"Entities:\n  - Entity: 12\n")
            self.assertEqual(config.read_bytes(), b"Project:\n")
            with self.assertRaises(ValueError):
                replay.light_fixture(project)
        _, static = replay.plan("idle", 120, 350, True, True, "static")
        _, active = replay.plan("idle", 120, 350, True, True, "active")
        self.assertEqual(active.count(b"preview_sun "), 175)
        self.assertNotIn(b"preview_sun", static)
        self.assertIn(b"fx async_compute=off", static)
        self.assertIn(b"m52_begin 350", active)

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
