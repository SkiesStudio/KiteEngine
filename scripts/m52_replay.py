"""Prepare a disposable, revision-pinned Editor replay. Run the emitted argv under the watchdog."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[1]
REVISIONS = dict(pre="c2704ab1f635c7eda4390ac2deddc93d309b612b",
                 closure="97ea4d238439ab1813198fad3103433989a43557",
                 main="c0b50b753ec8d9352e92a81e082235ae0e715843",
                 m50="6605f4c1f43786e77ab3ef805696a04873ed50de",
                 integrated="a3efa81dd97cd1a4b634e026e61a3b45d15991ce",
                 plan="1f92c7fa68553aca5df8af527cd319be091b0c5f")
PROJECT = "Samples/Sandbox"
SCENE = "Content/scenes/Test.kitescene"


def canonical(data):
    return json.dumps(data, sort_keys=True, separators=(",", ":"), allow_nan=False).encode() + b"\n"


def sha(data):
    return hashlib.sha256(data).hexdigest()


def inventory(root):
    return {path.relative_to(root).as_posix(): sha(path.read_bytes())
            for path in sorted(root.rglob("*")) if path.is_file()}


def unpack(dest):
    # Never open the live project, even to find the start scene.
    with subprocess.Popen(["git", "archive", "--format=tar", REVISIONS["pre"], PROJECT],
                          stdout=subprocess.PIPE, cwd=ROOT) as proc:
        with tarfile.open(fileobj=proc.stdout, mode="r|") as stream:
            for entry in stream:
                if entry.isfile():
                    relative = Path(entry.name).relative_to(PROJECT)
                    target = dest / relative
                    if not target.resolve().is_relative_to(dest.resolve()):
                        raise ValueError(entry.name)
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(stream.extractfile(entry).read())
        if proc.wait():
            raise RuntimeError("git archive failed")


def camera(track, step):
    # One sample per camera command. In VisualCapture wait 1 consumes a render phase
    # before another immediate command can run. Edit mode, no gameplay simulation.
    angle = step * (2 * math.pi / 240) if track == "orbit" else 0.
    x = 1.35 + 12.3 * math.sin(angle)
    z = 12.3 * math.cos(angle)
    if track == "cells":
        x += 2 * step
    pose = [round(v, 6) for v in (x, 4.93, z, -17.5, math.degrees(angle) % 360)]
    x, y, z, pitch, yaw = pose
    a, b = math.radians(yaw), math.radians(pitch)
    c, s, h, t = math.cos(a), math.sin(a), math.cos(b), math.sin(b)
    rows = [[c, 0., -s], [s*t, h, c*t], [s*h, -t, c*h]]
    view = [row + [-sum(i*j for i, j in zip(row, (x, y, z)))] for row in rows]
    return dict(pose=pose, view_rows=view + [[0, 0, 0, 1]])


def plan(track, warm, count, trace, serial=False, preview="closed"):
    if count <= 0 or warm < 1:
        raise ValueError("invalid length")
    poses = [camera(track, i) for i in range((count+1)//2)]
    commands = ["vsync off", "camera " + " ".join(map(str, poses[0]["pose"])), f"wait {warm}"]
    if serial:
        commands.insert(1, "fx async_compute=off")
    if preview != "closed":
        commands.insert(-1, "select_asset materials/Grass_Patchy.kiteasset")
    if trace:
        commands.append(f"m52_begin {count}")
    for index, pose in enumerate(poses):
        if preview == "active":
            commands.append(f"preview_sun {index % 360} 35")
        commands.extend(["camera_continuous " + " ".join(map(str, pose["pose"])), "wait 1"])
        if not trace and (index + 1) % 10 == 0:
            commands.append("log_perf")
    commands.extend(["wait 16", "log_perf", "quit"])
    return poses, ("\n".join(commands) + "\n").encode()


def light_fixture(project):
    # Only the last pinned entity owns a terrain plugin component. Avoid building
    # unused native plugins during the four-entity comparison.
    scene = project / SCENE
    before, marker, terrain = scene.read_bytes().partition(b"  - Entity: 6870161715846473118")
    if not marker or b"Tag: Terrain" not in terrain or b"  - Entity:" in terrain or b"KitePlugin_" in before:
        raise ValueError("legacy scene layout changed")
    scene.write_bytes(before)
    config = project / "Sandbox.kiteproj"
    config.write_bytes(config.read_bytes().split(b"  Plugins:", 1)[0])


def prepare(dest, track, warm, count, host, revision, config, backend, validation, trace, serial=False, light=False,
            preview="closed"):
    dest = dest.resolve()
    if dest.is_relative_to(ROOT / "Samples"):
        raise ValueError("Use an empty output directory outside Samples")
    if trace and revision in REVISIONS.values():
        raise ValueError("Frame trace not supported by a historical revision")
    for field in ("gpu", "driver", "display", "power", "compiler", "cache"):
        if not host.get(field):
            raise ValueError("missing host setting " + field)
    poses, script = plan(track, warm, count, trace, serial, preview)
    dest.mkdir(parents=True, exist_ok=False)
    unpack(dest / "Sandbox")
    if light:
        light_fixture(dest / "Sandbox")
    files = inventory(dest / "Sandbox")
    inputs = dict(project=REVISIONS["pre"], light=light, preview=preview, scene=SCENE, scene_sha256=files[SCENE],
                  files=files, track=track, cameras_sha256=sha(canonical(poses)),
                  warm=warm, frames=count, mode="edit", nominal_frames_per_pose=2, serial=serial,
                  vsync=False, cap="engine default", scale="project default", quality="project default",
                  window="maximized", host=host, config=config, backend=backend, validation=validation)
    argv = ["--project", "Sandbox/Sandbox.kiteproj", "--capture-plan=plan.txt",
            "--strict-rhi", "--rhi=" + backend] + (["--rhi-validation"] if validation else [])
    record = dict(schema=1, revisions=REVISIONS, revision=revision, inputs=inputs,
                  inputs_sha256=sha(canonical(inputs)), argv=argv, plan_sha256=sha(script),
                  coverage="per-frame" if trace else "legacy log_perf snapshots only",
                  excluded=["M51-only assets", "runtime streaming"])
    (dest / "plan.txt").write_bytes(script)
    (dest / "camera.json").write_bytes(canonical(poses))
    (dest / "manifest.json").write_bytes(canonical(record))
    return record


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument("--host", type=Path, required=True)
    parser.add_argument("--revision", choices=[*REVISIONS, "candidate"], default="candidate")
    parser.add_argument("--config", choices=["Debug", "Release"], default="Release")
    parser.add_argument("--backend", choices=["dx12", "vulkan"], default="dx12")
    parser.add_argument("--validation", action="store_true")
    parser.add_argument("--light", action="store_true", help="four-entity scene, no terrain plugin")
    parser.add_argument("--preview", choices=["closed", "static", "active"], default="closed")
    parser.add_argument("--serial", action="store_true", help="separate graphics-only control")
    parser.add_argument("--track", choices=["idle", "orbit", "cells"], default="idle")
    parser.add_argument("--warm", type=int, default=120)
    parser.add_argument("--frames", type=int, default=1000)
    args = parser.parse_args()
    candidate = args.revision == "candidate"
    rev = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip() \
        if candidate else REVISIONS[args.revision]
    manifest = prepare(args.out, args.track, args.warm, args.frames,
                       json.loads(args.host.read_text(encoding="utf-8-sig")), rev, args.config,
                       args.backend, args.validation, candidate, args.serial, args.light, args.preview)
    print(manifest["inputs_sha256"], *manifest["argv"])
