"""Check the M50 traversal CSVs independently of the C++ pass/fail flag."""
import argparse
import csv
import hashlib
import json
from math import ceil, isclose, isfinite
from pathlib import Path
import sys


def check(value, why):
    if not value:
        raise ValueError(why)


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            result.update(chunk)
    return result.hexdigest()


def audit(directory, backend, number):
    """Validate one retained dataset. A late or failed run still contributes its raw measurements."""
    summary = json.loads((directory / "trial.json").read_text(encoding="utf8"))
    check(summary["schema"] == 1 and summary["profile"] == "desktop-1080p" and
          summary["backend"] == backend and summary["trial"] == number, "trial identity")
    check(summary["quality"] == "High" and not summary["vsync"] and summary["exposure"] == 1 and
          summary["spatial_grid"] and summary["grid_threshold"] == 1024 and summary["small_feature_cull"] and
          summary["seed"] == 0, "unexpected render settings")
    check(summary["objects"] == sum(summary["categories"].values()) == 1_000_000 and summary["grid"] == 16,
          "authored histogram")
    check(summary["frames"] >= 1000 and summary["warmup"] >= 120, "short trial")
    world = directory / "world"
    expected = 1
    with (world / "cells.csv").open(encoding="utf8", newline="") as stream:
        cells = list(csv.DictReader(stream))
    check(len(cells) == 256, "cell count")
    for i, cell in enumerate(cells):
        x, z = divmod(i, 16)
        count = 3906 + int(i < 64)
        check((int(cell["x"]), int(cell["z"]), int(cell["first_uuid"]), int(cell["count"])) ==
              (x, z, expected, count), f"bad ownership range in tile {i}")
        path = world / f"worlds/88/world_cells/0/cell_{x}_{z}.kitecell"
        check(digest(path) == cell["sha256"], f"bad cell hash {path.name}")
        expected += count
    check(expected == 1_000_001, "authored count")

    with (directory / "frames.csv").open(encoding="utf8", newline="") as stream:
        rows = list(csv.DictReader(stream))
    check(len(rows) == summary["presented_including_warmup"] == summary["frames"] + summary["warmup"],
          "missing presentation records")
    for i, row in enumerate(rows):
        check(int(row["frame"]) == i - summary["warmup"], "frame sequence")
        check(0 <= int(row["proxies"]) <= 1 and int(row["live_entities"]) <= 1_000_000, "object counters")
        check(int(row["candidates"]) <= int(row["active"]), "extraction counter mismatch")
        check(int(row["reading_bytes"]) <= 64 << 20 and int(row["reserved_bytes"]) <= 256 << 20,
              "streaming reservations")
    rows = rows[summary["warmup"]:]
    check(set(row["segment"] for row in rows) ==
          {"street", "aerial", "boundary", "high_speed", "teleport", "revisit"}, "incomplete camera route")
    check(sum(int(r["used_grid"]) for r in rows) == summary["grid_frames"] and
          sum(int(r["scratch_fallback"]) for r in rows) == summary["scratch_fallbacks"], "grid counters")
    route = "\n".join(",".join(row[key] for key in ("frame", "segment", "cut", "x", "y", "z")) for row in rows)
    stats = {}
    for metric in ("present_ms", "pump_ms", "gpu_ms", "owner_ms", "extract_ms"):
        values = [float(row[metric]) for row in rows]
        check(all(isfinite(v) and (v >= 0 or (metric == "gpu_ms" and v == -1)) for v in values), metric)
        values = sorted(v for v in values if v >= 0)
        check(values, f"no {metric} samples")
        stats[metric] = {tag: values[ceil(len(values) * p) - 1]
                         for tag, p in (("p50", .5), ("p95", .95), ("p99", .99), ("max", 1))}
        if metric in ("present_ms", "pump_ms", "gpu_ms"):
            check(summary[metric]["samples"] == len(values), f"sample count for {metric}")
            for tag, value in stats[metric].items():
                check(isclose(value, summary[metric][tag], rel_tol=1e-5, abs_tol=1e-5), f"{metric} {tag}")
    failures = []
    def require(value, label):
        if not value:
            failures.append(label)
    require(stats["present_ms"]["p95"] <= 16.67, "frame p95")
    require(stats["present_ms"]["p99"] <= 25, "frame p99")
    require(stats["pump_ms"]["p99"] <= 2, "pump p99")
    require(summary["grid_frames"] and not summary["scratch_fallbacks"], "spatial grid")
    require(summary["forward"] > 0 and summary["reverse"] > 0 and any(int(r["proxies"]) for r in rows),
            "both transitions")
    require(summary["net_retirements"] > 0 and not summary["drained_bytes"] and not summary["remaining_entities"],
            "stream retirement")
    return dict(backend=backend, trial=number, stats=stats, failures=failures, unverified=summary["unverified"],
                frame_sha256=digest(directory / "frames.csv"), route_sha256=hashlib.sha256(route.encode()).hexdigest(),
                cells_sha256=digest(world / "cells.csv"), forward=summary["forward"], reverse=summary["reverse"],
                peak_reserved_bytes=summary["peak_reserved_bytes"], drained_bytes=summary["drained_bytes"],
                remaining_entities=summary["remaining_entities"], grid_frames=summary["grid_frames"],
                over_50ms=[int(r["frame"]) for r in rows if float(r["present_ms"]) > 50])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scorecard", type=Path)
    args = parser.parse_args()
    report = dict(schema=1, trials=[], errors=[])
    for backend in ("d3d12", "vulkan"):
        for number in (1, 2, 3):
            try:
                trial = audit(args.scorecard / backend / str(number), backend, number)
                report["trials"].append(trial)
                print(backend, number, trial["stats"]["present_ms"], trial["failures"])
            except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
                report["errors"].append(f"{backend}/{number} {error}")
    for key in ("route_sha256", "cells_sha256"):
        if len({trial[key] for trial in report["trials"]}) > 1:
            report["errors"].append("inconsistent " + key)
    report["measured_pass"] = not report["errors"] and all(not r["failures"] for r in report["trials"])
    for error in report["errors"]:
        print(error, file=sys.stderr)
    (args.scorecard / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf8")
    return 0 if report["measured_pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
