"""Check suite B diagnostics and the frozen GPU feed, independently of release frame pacing."""
import argparse
import array
import csv
import hashlib
import math
import statistics
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "build"
APIS = ("D3D12", "Vulkan")
LAYOUTS = ("visible", "reject")
PIXELS = 1920 * 1080


def psnr(error, samples):
    return -10 * math.log10(error / samples) if error else math.inf


def compare(root, left, right):
    a = array.array("f", (root / f"{left}.bin").read_bytes())
    b = array.array("f", (root / f"{right}.bin").read_bytes())
    ia = (root / f"{left}.ids").read_bytes()
    ib = (root / f"{right}.ids").read_bytes()
    if len(a) != PIXELS or len(a) != len(b) or len(ia) != 4 * PIXELS or len(ia) != len(ib):
        raise ValueError("unexpected image dimensions")
    # Agreement alone can also describe two empty frames. Require the frozen
    # scene's full set of one-based IDs, including background zero.
    stride = 20 if "_reject" in left else 1
    if set(array.array("I", ia)) != {0, *range(1, 100001, stride)}:
        raise ValueError(f"unexpected contributors in {left}")
    db = psnr(sum((x - y) ** 2 for x, y in zip(a, b)), PIXELS)
    diff = 0 if ia == ib else sum(x != y for x, y in zip(array.array("I", ia), array.array("I", ib)))
    print(f"{left} vs {right} depth-PSNR={db:.2f} dB ID-delta={diff}")
    return diff == 0 and db >= 45


def check_rgb(root, layout):
    a, b = [(root / f"m50_frame_{api}_{layout}.rgba").read_bytes() for api in APIS]
    if len(a) != 4 * PIXELS or len(a) != len(b):
        raise ValueError("unexpected RGB dimensions")
    for image in (a, b):
        pixels = array.array("I", image)
        if pixels.count(pixels[0]) >= PIXELS - 1000:
            raise ValueError("empty renderer frame")
    error = sum((x - y) ** 2 for i, (x, y) in enumerate(zip(a, b)) if i % 4 != 3)
    db = psnr(error / 255 ** 2, 3 * PIXELS)
    print(f"{layout} normalized RGB PSNR={db:.2f} dB")
    return db >= 45


def summarize(path, benchmark):
    print(path.name, hashlib.sha256(path.read_bytes()).hexdigest())
    with path.open() as src:
        rows = list(csv.DictReader(src))
    trials, warm, n = (3, 120, 1000) if benchmark else (1, 3, 24)
    if len(rows) != 6 * (warm + n * trials):
        raise ValueError("incomplete sample set")
    if any(not 0 < float(r["phase1_ms"]) <= float(r["visibility_ms"]) < math.inf for r in rows):
        raise ValueError("invalid timestamp or reversed phase order")
    passed = True
    for layout in LAYOUTS:
        groups = [[r for r in rows if r["layout"] == layout and int(r["mode"]) == m] for m in range(3)]
        for mode, group in enumerate(groups):
            if [int(r["trial"]) for r in group] != list(range(-warm, trials * n)):
                raise ValueError("missing or duplicate frame")
            selected, draws = (100000, 100000) if layout == "visible" else (
                (5000, 5000) if mode else (80000, 55000))
            # A 64-lane seed group also runs for each batch of history retests.
            seeds = 5000 if layout == "reject" and mode == 2 else 100000
            deferred = 25000 if layout == "reject" and mode else 0
            groups_expected = math.ceil(seeds / 64) + math.ceil(deferred / 64)
            if any(int(r["selected"]) != selected or int(r["raster_draws"]) != draws or
                   int(r["seed_groups"]) != groups_expected or int(r["metadata_bytes"]) != 1600000 or
                   int(r["roots"]) != 0 for r in group):
                raise ValueError("unexpected selection or post-cull count")
        for trial in range(trials):
            for mode, group in enumerate(groups):
                start = warm + trial * n
                ms = sorted(float(r["visibility_ms"]) for r in group[start:start + n])
                median = statistics.median(ms)
                mad = statistics.median(abs(t - median) for t in ms)
                p95 = ms[math.ceil(.95 * n) - 1]
                if mode == 0:
                    base95, base50, noise = p95, median, mad
                    baseline = int(group[0]["selected"])
                factor = baseline / int(group[0]["selected"])
                print(f"{layout} trial={trial+1} mode={mode} reduction={factor:.2f} "
                      f"p50={median:.4f} MAD={mad:.4f} p95={p95:.4f} ratio={p95/base95:.4f} "
                      f"p99={ms[math.ceil(.99*n)-1]:.4f} max={ms[-1]:.4f}")
                if benchmark and mode == 1:
                    if layout == "visible":
                        passed &= p95 <= 1.05 * base95
                    else:
                        passed &= factor >= 10 and base50 - median > max(noise, mad)
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT, help="build directory or evidence ZIP")
    parser.add_argument("--benchmark", action="store_true", help="check all three timing trials")
    parser.add_argument("--traces-only", action="store_true", help="recompute timing from archived CSVs")
    parser.add_argument("--frames", action="store_true", help="also compare the renderer RGB captures")
    args = parser.parse_args()
    if args.root.is_file():
        with zipfile.ZipFile(args.root) as archive:
            verify(args, zipfile.Path(archive))
    else:
        verify(args, args.root)


def verify(args, root):
    prefix = "m50_perf_" if args.benchmark else "m50_100k_"
    ok = True
    for api in APIS:
        ok &= summarize(root / f"{prefix}{api}.csv", args.benchmark)
        if not args.traces_only:
            for layout in LAYOUTS:
                ok &= compare(root, *(f"{prefix}{api}_{layout}{m}" for m in (1, 2)))
    for layout in LAYOUTS:
        if not args.traces_only:
            for m in (1, 2):
                ok &= compare(root, *(f"{prefix}{api}_{layout}{m}" for api in APIS))
        if args.frames:
            ok &= check_rgb(root, layout)
    if not ok:
        raise SystemExit("M50 visibility check failed")


if __name__ == "__main__":
    main()
