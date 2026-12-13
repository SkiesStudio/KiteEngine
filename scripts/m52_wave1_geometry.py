"""Verify M52 height-channel controls from a retained scorecard geometry capture."""
import argparse
from array import array
import hashlib
import json
from pathlib import Path


def read_capture(folder):
    meta = json.loads((folder / "geometry.json").read_text(encoding="utf-8"))
    raw = (folder / "depth.f32").read_bytes()
    depth = array("f", raw)
    if len(depth) != meta["width"] * meta["height"] or not all(0 <= x <= 1 for x in depth):
        raise ValueError(f"Bad depth buffer in {folder}")
    if not meta["maps_present"] or meta["geometry_route"] != "VisibilityIndexedIndirect":
        raise ValueError(f"Wrong geometry route or missing maps in {folder}")
    if folder.name == "on" and not all(meta[k] for k in ("counters_valid", "generated", "rasterized", "pixels_written")):
        raise ValueError(f"No active tessellation in {folder}")
    return depth, hashlib.sha256(raw).hexdigest()


def compare(root, sample, baseline, active):
    a, digest = read_capture(root / sample)
    b, reference = read_capture(root / baseline)
    if len(a) != len(b) or not any(b):
        raise ValueError(f"Invalid reference {root / baseline}")
    changed = sum(x > 0 and y > 0 and abs(x-y) > 1e-6 for x, y in zip(a,b))
    mask = sum((x > 0) != (y > 0) for x, y in zip(a,b))
    if (active and (changed < 16 or not mask)) or (not active and a != b):
        raise ValueError(f"Unexpected depth response in {root / sample}: {changed}, {mask}")
    return dict(depth=changed, coverage=mask, sha256=digest, referenceSha256=reference)


def verify(root):
    rows = {}
    for api in ("Direct3D12", "Vulkan"):
        folder = root / api
        values = {}
        for prefix in ("", "graph/", "atlas/"):
            for ramp in ("red", "alpha"):
                values[prefix+ramp] = compare(folder, prefix+ramp+"/on", prefix+"flat/on", ramp == "red")
        for key in ("packed", "legacy"):
            values[key] = compare(folder, key+"/on", "flat/on", key == "packed")
        for key in ("scene", "terrain"):
            values[key] = compare(folder, key+"/on", key+"/off", True)
        if values["red"]["sha256"] != values["graph/red"]["sha256"]:
            raise ValueError(f"Flat and graph depth differ with matching UV tiling on {api}")
        rows[api] = values
    return rows


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    print(json.dumps(verify(args.root), indent=2))
