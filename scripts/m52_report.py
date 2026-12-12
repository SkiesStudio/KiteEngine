"""Validate joined frame traces and summarize complete distributions (nearest rank)."""
import argparse
import csv
import json
import math
from collections import defaultdict
from pathlib import Path
from statistics import median


def stats(values):
    ordered = sorted(values)
    if not ordered:
        return {"valid": 0}
    return {"valid": len(ordered), **{f"p{p}": round(ordered[math.ceil(len(ordered)*p/100)-1], 6)
                                     for p in (50, 95, 99)}}


def read(folder, name):
    with (folder / (name + ".csv")).open(encoding="utf-8", newline="") as source:
        yield from csv.DictReader(source)


def summarize(folder, backend, validation, expected, editor=False):
    errors = set()
    frames = list(read(folder, "frames"))
    ids = [int(f["frame"]) for f in frames]
    if len(ids) != expected or not ids or ids != list(range(ids[0], ids[0]+len(ids))):
        errors.add("missing, duplicate or unordered frames")
    gpu, cpu, wall, sizes = [], [], [], set()
    for f in frames:
        if f["backend"] != backend or f["validation"] != str(int(validation)):
            errors.add("backend or validation mismatch")
        if f["vsync"] != "0" or int(f["pso_pending"]) or int(f["pso_created"]):
            errors.add("vsync or unsettled pipelines")
        if int(f["dropped"]):
            errors.add("dropped profiler events")
        sizes.add((int(f["width"]), int(f["height"]), int(f["hz"])))
        for key, series in (("cpu_ms", cpu), ("wall_ms", wall), ("gpu_ms", gpu)):
            value = float(f[key])
            if math.isfinite(value) and value > 0 and (key != "gpu_ms" or f["gpu_valid"] == "1"):
                series.append(value)
            else:
                errors.add("invalid " + key)
    if len(sizes) != 1 or min(next(iter(sizes))) <= 0:
        errors.add("missing or changing viewport or timestamp frequency")
    observed = set(ids)
    passes, scopes, per_pass, coverage = defaultdict(list), defaultdict(list), defaultdict(int), set()
    for row in read(folder, "passes"):
        frame = int(row["frame"])
        name = row["queue"] + "/" + row["name"]
        if frame not in observed:
            errors.add("orphan pass")
        per_pass[name] += 1
        value = float(row["gpu_ms"])
        if row["gpu_valid"] == "1" and math.isfinite(value) and value >= 0:
            passes[name].append(value)
            coverage.add(frame)
        else:
            errors.add("missing pass timestamp")
    if coverage != observed:
        errors.add("missing pass coverage")
    for row in read(folder, "scopes"):
        value = float(row["cpu_ms"])
        if int(row["frame"]) not in observed or not math.isfinite(value) or value < 0:
            errors.add("invalid CPU scope")
        else:
            scopes[row["name"]].append(value)
    if editor and len(scopes["Application::Present"]) != expected:
        errors.add("missing present scope")
    if scopes.get("RHI::ShaderCompile"):
        errors.add("shader work during measurement")
    return dict(backend=backend, validation=validation, errors=sorted(errors), viewport_hz=sorted(sizes),
                frames=len(frames), cpu_ms=stats(cpu), wall_ms=stats(wall), gpu_ms=stats(gpu),
                passes_ms={k: dict(total=n, **stats(passes[k])) for k, n in per_pass.items()},
                scopes_ms={k: stats(v) for k, v in scopes.items()},
                queue_waits=sum(int(f["queue_waits"]) for f in frames),
                pso_created=sum(int(f["pso_created"]) for f in frames),
                peak_resident_bytes=max((int(f["resident_bytes"]) for f in frames), default=0),
                peak_vram_committed_bytes=max((int(f["vram_committed_bytes"]) for f in frames), default=0))


def aggregate(runs):
    if len(runs) < 3 or any(run["errors"] or run["validation"] or run["frames"] < 1000 for run in runs):
        raise ValueError("need three complete validation-off timing runs")
    for field in ("backend", "viewport_hz", "frames"):
        if any(run[field] != runs[0][field] for run in runs):
            raise ValueError("unmatched " + field)
    return {key: dict(median_p50=median(r[key]["p50"] for r in runs),
                      worst_p95=max(r[key]["p95"] for r in runs), worst_p99=max(r[key]["p99"] for r in runs))
            for key in ("wall_ms", "cpu_ms", "gpu_ms")}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    parser.add_argument("--backend", required=True, choices=["dx12", "vulkan"])
    parser.add_argument("--validation", action="store_true")
    parser.add_argument("--editor", action="store_true")
    parser.add_argument("--frames", type=int, default=1000)
    parser.add_argument("--aggregate", action="store_true")
    args = parser.parse_args()
    reports = [summarize(path, args.backend, args.validation, args.frames, args.editor) for path in args.folders]
    print(json.dumps({"runs": reports, "aggregate": aggregate(reports) if args.aggregate else None}, indent=2))
    raise SystemExit(int(any(r["errors"] for r in reports)))
