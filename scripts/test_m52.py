import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import m52_replay as replay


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
