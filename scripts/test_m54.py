"""M54 Render & Material Performance Hardening trace & baseline contract harness."""

from __future__ import annotations

import csv
import json
import math
import tempfile
import unittest
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parent.parent
BASELINE_JSON = (
    REPO_ROOT
    / "docs"
    / "milestones"
    / "MILESTONE_54_RENDER_AND_MATERIAL_PERFORMANCE_HARDENING"
    / "evidence"
    / "wave0_baseline.json"
)

REQUIRED_WORKLOADS = (
    "m50_open_world_1080p",
    "sandbox_no_terrain",
    "sandbox_checkerboard_terrain",
    "sandbox_flat_2layer_terrain",
    "sandbox_sculpted_2layer_terrain",
)

REQUIRED_TARGETS = (
    "m50_p95_ms",
    "m50_p99_ms",
    "m50_pump_p99_ms",
    "m50_frames_over_50ms",
    "terrain_prep_ms",
    "transient_vram_savings_min",
    "rvt_8layer_1440p_opaque_gpu_ms",
)


def _percentile(sorted_vals: list[float], q: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = min(len(sorted_vals) - 1, max(0, int(round(q * (len(sorted_vals) - 1)))))
    return sorted_vals[idx]


def summarize_trace_dir(trace_dir: Path | str) -> dict[str, Any]:
    root = Path(trace_dir)
    frames_path = root / "frames.csv"
    scopes_path = root / "scopes.csv"
    passes_path = root / "passes.csv"

    with frames_path.open("r", encoding="utf-8", newline="") as f:
        frows = list(csv.DictReader(f))
    if not frows:
        raise ValueError(f"Empty frames.csv in {root}")

    walls = sorted(float(r["wall_ms"]) for r in frows)
    gpus = sorted(float(r.get("gpu_ms", 0.0)) for r in frows)

    scopes_ms: dict[str, float] = {}
    scope_calls: dict[str, float] = {}
    if scopes_path.exists():
        with scopes_path.open("r", encoding="utf-8", newline="") as f:
            srows = list(csv.DictReader(f))
        sframes = max(1, len({r["frame"] for r in srows}))
        raw_ms: dict[str, float] = {}
        raw_calls: dict[str, int] = {}
        for r in srows:
            name = r["name"]
            raw_ms[name] = raw_ms.get(name, 0.0) + float(r["cpu_ms"])
            raw_calls[name] = raw_calls.get(name, 0) + int(r["calls"])
        for k, v in raw_ms.items():
            scopes_ms[k] = round(v / sframes, 4)
            scope_calls[k] = round(raw_calls[k] / sframes, 2)

    passes_ms: dict[str, dict[str, float]] = {}
    if passes_path.exists():
        with passes_path.open("r", encoding="utf-8", newline="") as f:
            prows = list(csv.DictReader(f))
        pframes = max(1, len({r["frame"] for r in prows}))
        raw_p: dict[str, list[float]] = {}
        for r in prows:
            acc = raw_p.setdefault(r["name"], [0.0, 0.0])
            acc[0] += float(r["cpu_ms"])
            acc[1] += float(r["gpu_ms"])
        for k, (c, g) in raw_p.items():
            passes_ms[k] = {"cpu": round(c / pframes, 4), "gpu": round(g / pframes, 4)}

    avg_wall = sum(walls) / len(walls)
    return {
        "frames": len(frows),
        "fps_avg": round(1000.0 / avg_wall, 2) if avg_wall > 0.0 else 0.0,
        "wall_ms": {
            "avg": round(avg_wall, 4),
            "p50": round(_percentile(walls, 0.50), 4),
            "p95": round(_percentile(walls, 0.95), 4),
            "p99": round(_percentile(walls, 0.99), 4),
        },
        "gpu_ms": {
            "avg": round(sum(gpus) / len(gpus), 4),
            "p95": round(_percentile(gpus, 0.95), 4),
        },
        "desc_calls": scope_calls.get("RHI::DescriptorUpdate", 0.0),
        "desc_ms": scopes_ms.get("RHI::DescriptorUpdate", 0.0),
        "scopes_ms": scopes_ms,
        "scope_calls": scope_calls,
        "passes_ms": passes_ms,
    }


def validate_baseline(doc: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    for key in ("milestone", "wave", "revision", "hardware", "frozen_targets", "workloads"):
        if key not in doc or not doc[key]:
            errors.append(f"Missing or empty top-level field: {key}")

    if doc.get("milestone") != "M54":
        errors.append(f"Unexpected milestone: {doc.get('milestone')!r}")

    targets = doc.get("frozen_targets", {})
    for tkey in REQUIRED_TARGETS:
        if tkey not in targets or not isinstance(targets[tkey], (int, float)) or not math.isfinite(targets[tkey]):
            errors.append(f"Missing or non-numeric target: {tkey}")
    if targets.get("m50_p95_ms", 999) > 16.67:
        errors.append("frozen_targets.m50_p95_ms exceeds 16.67 ms")
    if targets.get("terrain_prep_ms", 999) > 0.55:
        errors.append("frozen_targets.terrain_prep_ms exceeds 0.55 ms")
    if targets.get("transient_vram_savings_min", 0) < 0.30:
        errors.append("frozen_targets.transient_vram_savings_min below 0.30")
    if targets.get("rvt_8layer_1440p_opaque_gpu_ms", 999) > 1.0:
        errors.append("frozen_targets.rvt_8layer_1440p_opaque_gpu_ms exceeds 1.0 ms")

    workloads = doc.get("workloads", {})
    for wkey in REQUIRED_WORKLOADS:
        if wkey not in workloads:
            errors.append(f"Missing workload entry: {wkey}")

    for scoped_key in ("sandbox_flat_2layer_terrain", "sandbox_sculpted_2layer_terrain"):
        w = workloads.get(scoped_key, {})
        scopes = w.get("scopes_ms", {})
        for req_scope in (
            "Scene::Extract::Meshes",
            "Scene::Extract::ProceduralAndFoliage",
            "DrawList::BuildQueues",
            "DrawList::PrepareQueueResources",
        ):
            if req_scope not in scopes:
                errors.append(f"{scoped_key} missing sub-stage scope {req_scope}")
    return errors


class M54ContractsTests(unittest.TestCase):
    def test_summarize_trace_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            trace = Path(tmp)
            with (trace / "frames.csv").open("w", encoding="utf-8", newline="") as f:
                w = csv.writer(f)
                w.writerow(["frame", "wall_ms", "gpu_ms"])
                for i in range(1, 21):
                    w.writerow([i, f"{3.0 + i * 0.1:.3f}", f"{2.0 + i * 0.05:.3f}"])
            with (trace / "scopes.csv").open("w", encoding="utf-8", newline="") as f:
                w = csv.writer(f)
                w.writerow(["frame", "name", "cpu_ms", "calls"])
                for i in range(1, 21):
                    w.writerow([i, "RHI::DescriptorUpdate", "0.400", "271"])
                    w.writerow([i, "DrawList::BuildQueues", "0.120", "1"])
                    w.writerow([i, "DrawList::PrepareQueueResources", "0.420", "2"])
                    w.writerow([i, "Scene::Extract::Meshes", "0.010", "1"])
            with (trace / "passes.csv").open("w", encoding="utf-8", newline="") as f:
                w = csv.writer(f)
                w.writerow(["frame", "name", "group", "queue", "cpu_ms", "gpu_ms", "gpu_valid", "view"])
                for i in range(1, 21):
                    w.writerow([i, "OpaqueAndSky", "Main", "Graphics", "0.080", "0.700", "1", "0"])

            summary = summarize_trace_dir(trace)
            self.assertEqual(summary["frames"], 20)
            self.assertEqual(summary["desc_calls"], 271.0)
            self.assertAlmostEqual(summary["scopes_ms"]["DrawList::PrepareQueueResources"], 0.42, places=4)
            self.assertAlmostEqual(summary["passes_ms"]["OpaqueAndSky"]["gpu"], 0.70, places=4)
            self.assertGreater(summary["wall_ms"]["p95"], summary["wall_ms"]["p50"])

    def test_committed_wave0_baseline_valid(self):
        self.assertTrue(BASELINE_JSON.exists(), f"Missing baseline JSON: {BASELINE_JSON}")
        doc = json.loads(BASELINE_JSON.read_text(encoding="utf-8"))
        self.assertEqual(validate_baseline(doc), [])

        bad = json.loads(BASELINE_JSON.read_text(encoding="utf-8"))
        del bad["workloads"]["sandbox_sculpted_2layer_terrain"]
        bad["frozen_targets"]["m50_p95_ms"] = 20.0
        errs = validate_baseline(bad)
        self.assertGreaterEqual(len(errs), 2)


if __name__ == "__main__":
    unittest.main()
