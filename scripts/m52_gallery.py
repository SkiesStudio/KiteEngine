"""Check paired Kite captures without creating or updating approved references."""
import argparse
import hashlib
import json
from pathlib import Path

import numpy as np
from PIL import Image

APIS = ("Direct3D12", "Vulkan")
ORBIT = [f"orbit{i}" for i in range(10)]
TRAVEL = [f"travel{i}" for i in range(10, 17)]
SHOTS = ("gray18 white baseColor direct indirect final specular metal soil ao0 ao50 ao100 "
         "pom0 pom1 geometry macro detail vsm cascades").split() + ORBIT + TRAVEL


def load(folder):
    meta = json.loads((folder / "geometry.json").read_bytes())
    camera = json.loads((folder / "camera.json").read_bytes())
    shape = (meta["height"], meta["width"])
    rgb = np.fromfile(folder/"color.rgba", "u1").reshape(*shape, 4)[:, :, :3]
    z = np.fromfile(folder/"depth.f32", "<f4").reshape(shape)
    mask = np.fromfile(folder/"coverage.u8", "u1").reshape(shape) > 0
    if (shape != (1024, 1024) or not mask.any() or not np.array_equal(mask, z > 0)
            or not np.isfinite(z).all() or z.min() < 0 or z.max() > 1 or not meta["maps_present"]):
        raise ValueError(f"Invalid coverage/depth in {folder}")
    tess = camera["tess"]
    route = "VisibilityIndexedIndirect" if tess else "VisibilityTaskMesh"
    if (meta["geometry_route"] != route or camera["exposure"] != 1 or
            (tess and not all(meta[k] for k in ("counters_valid", "rasterized", "generated", "pixels_written"))) or
            camera["vsm_active"] != camera["vsm_requested"]):
        raise ValueError(f"Unexpected render route or exposure in {folder}")
    return rgb, z, mask, camera


def stats(rgb, mask):
    c = rgb[mask].astype(float) / 255
    y = c[:, 0]*.2126 + c[:, 1]*.7152 + c[:, 2]*.0722
    return dict(luma=np.percentile(y, [10, 50, 90]).tolist(),
                clipping=float((c.max(axis=1) >= 1).mean()), pixels=int(mask.sum()))


def compare(a, b):
    if a[3] != b[3]:
        raise ValueError("Camera or render settings changed")
    mask = a[2] & b[2]
    if not mask.any():
        raise ValueError("No common foreground")
    x, y = [v[0][mask].astype(np.float64)/255 for v in (a, b)]
    mse = ((x-y)**2).mean()
    mx, my = x.mean(axis=0), y.mean(axis=0)
    cov = ((x-mx)*(y-my)).mean(axis=0)
    ssim = ((2*mx*my+.0001)*(2*cov+.0009) /
            ((mx**2+my**2+.0001)*(x.var(axis=0)+y.var(axis=0)+.0009)))
    return dict(psnr=float(-10*np.log10(max(1e-12, mse))), ssim=float(ssim.mean()),
                maxCode=int(round(abs(x-y).max()*255)),
                coverageDelta=int((a[2] ^ b[2]).sum()),
                maxDepth=float(abs(a[1][mask]-b[1][mask]).max()))


def edge_miss(a, b):
    """Fraction of boundary pixels farther than one Euclidean pixel, both directions."""
    def edge(m):
        p = np.pad(m, 1)
        return m & ~(p[:-2,1:-1] & p[2:,1:-1] & p[1:-1,:-2] & p[1:-1,2:])
    def near(m):
        p = np.pad(m, 1)
        return m | p[:-2,1:-1] | p[2:,1:-1] | p[1:-1,:-2] | p[1:-1,2:]
    x, y = edge(a), edge(b)
    return float(((x & ~near(y)).sum() + (y & ~near(x)).sum()) / (x.sum()+y.sum()))


def ground(root, api):
    """Measure signed world height on the horizontal one-meter verification plane."""
    report = {}
    for pose, angle in (("front", 85), ("low", 15)):
        pair = []
        for mode in ("off", "on"):
            folder = root / (api + pose + mode + ".geometry")
            meta = json.loads((folder/"geometry.json").read_bytes())
            if not meta["maps_present"] or meta["geometry_route"] != (
                    "VisibilityIndexedIndirect" if mode == "on" else "VisibilityTaskMesh"):
                raise ValueError(f"Missing maps or wrong route {folder}")
            if mode == "on" and not all(meta[k] for k in ("counters_valid","generated","rasterized","pixels_written")):
                raise ValueError(f"Inactive tessellation {folder}")
            z = np.fromfile(folder/"depth.f32", "<f4").reshape(1024,1024).astype(float)
            mask = np.fromfile(folder/"coverage.u8", "u1").reshape(z.shape) > 0
            if not mask.any() or not np.array_equal(z>0, mask) or not np.isfinite(z).all() or z.min()<0 or z.max()>1:
                raise ValueError(f"Invalid depth {folder}")
            pair.append((z,mask))
        (off,m0), (on,m1) = pair
        common = m0 & m1
        # Reversed-Z perspective. On a ray through the flat plane at y=0,
        # height above it equals camera height times (1 - onDistance / offDistance).
        near, far = .05, 1.4*8
        def distance(z):
            return near*far / (near + z[common]*(far-near))
        y = np.nonzero(common)[0]
        elevation = np.radians(angle)
        slope = (1-2*(y+.5)/1024)*np.tan(np.radians(22.5))
        flat_error = abs(1400*np.sin(elevation) + 1000*distance(off)*(
            -np.sin(elevation) + slope*np.cos(elevation)))
        if flat_error.max() > .1:
            raise ValueError(f"Control plane is displaced {pose} {flat_error.max()} mm")
        mm = 1400*np.sin(np.radians(angle))*(1-distance(on)/distance(off))
        row = report[pose] = dict(elevationDegrees=angle, distanceMeters=1.4, planeMeters=1,
                                  tileMeters=.85, near=near, far=far, fov=45,
                                  maxFlatErrorMm=float(flat_error.max()), shared=int(common.sum()), changedOver1mm=int((abs(mm)>1).sum()),
                                  heightMmP05P50P95=np.percentile(mm,[5,50,95]).tolist(),
                                  maskDelta=int((m0^m1).sum()))
        if not row["maskDelta"] or not row["changedOver1mm"]:
            raise ValueError(f"No relief response {pose}")
        print(pose,row)
    (root/(api+"-ground.json")).write_text(json.dumps(report,indent=2)+"\n",encoding="utf8")


def asset_pair(root, suffix):
    result = {}
    images = []
    for api, prefix in zip(APIS, ("dx12", "vulkan")):
        stem = prefix + suffix
        folder = root / (stem + ".geometry")
        meta = json.loads((folder/"geometry.json").read_bytes())
        rgb = np.array(Image.open(root/(stem+".png")).convert("RGB"))
        mask = np.fromfile(folder/"coverage.u8", "u1").reshape(1024,1024) > 0
        z = np.fromfile(folder/"depth.f32", "<f4").reshape(mask.shape)
        if (rgb.shape != (1024,1024,3) or not np.array_equal(z>0, mask) or
                not np.isfinite(z).all() or z.min() < 0 or z.max() > 1 or
                meta["geometry_route"] != "VisibilityIndexedIndirect" or
                not all(meta[k] for k in ("counters_valid","maps_present","generated","rasterized","pixels_written"))):
            raise ValueError(f"Invalid asset capture {stem}")
        result[api] = dict(stats(rgb, mask), **meta)
        images.append((rgb, z, mask, None))
    result["backend"] = compare(*images)
    result["files"] = {p.relative_to(root).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
                       for p in (root/"Grass"/"Content").rglob("*") if p.is_file()}
    result["preview"] = dict(fov=45, near=.05, far=24, eye=[0,0,3], rotation=[30,-15],
                             tileMeters=[.85,.85], radius=1, preset="DarkStudio", frames=12)
    (root/("asset"+suffix+".json")).write_text(json.dumps(result,indent=2)+"\n",encoding="utf8")
    print(result["backend"])
    return result["backend"]["psnr"] < 45 or result["backend"]["ssim"] < .99


def check(root, reference=None):
    report = {"measurements": {}, "failures": [], "review": "pending",
              "reference": "provided" if reference else "missing"}
    failures = report["failures"]
    rows = report["measurements"]
    for name in SHOTS:
        a, b = [load(root/api/name) for api in APIS]
        pair = compare(a, b)
        row = rows[name] = {"backend": pair}
        if pair["psnr"] < 45 or pair["ssim"] < .99:
            failures.append(name + " backend")
        for api, data in zip(APIS, (a,b)):
            folder = root/api/name
            rgb, z, mask, camera = data
            Image.fromarray(rgb).save(folder/"view.png")
            metrics = row[api] = stats(rgb, mask)
            metrics["sha256"] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                                 for p in folder.iterdir() if p.is_file() and p.suffix != ".png"}
            if name in ("gray18", "white", "baseColor"):
                expected = {"gray18": .18, "white": 1., "baseColor": np.array([32,128,224])/255}[name]
                center = rgb[400:624,400:624].astype(float)/255
                linear = np.fromfile(folder/"linear.rgba16f", "<f2").reshape(1024,1024,4)[400:624,400:624,:3].astype(float)
                if not np.isfinite(linear).all():
                    raise ValueError(f"Bad HDR sample in {folder}")
                error = float(abs(linear-expected).max())
                display = 1.055 * np.power(linear, 1/2.4) - .055
                metrics["maxDisplayCodes"] = float(abs(center-display).max()*255)
                if metrics["maxDisplayCodes"] > 1.01:
                    failures.append(api + "/" + name + " display")
                metrics["linearError"] = error
                if not mask[400:624,400:624].all() or error > (.005 if name != "baseColor" else 1/255):
                    failures.append(api + "/" + name + " transfer")
            if reference:
                ref = load(reference/api/name)
                if reference.resolve() == root.resolve():
                    raise ValueError("Candidate cannot serve as reference")
                baseline = stats(ref[0], ref[2])
                metrics["reference"] = compare(data, ref)
                metrics["edgeMiss"] = edge_miss(data[2], ref[2])
                if metrics["edgeMiss"] > .05:
                    failures.append(api + "/" + name + " silhouette")
                if (np.max(abs(np.array(metrics["luma"])-baseline["luma"])) > .03
                        or metrics["clipping"] > baseline["clipping"] + .01):
                    failures.append(api + "/" + name + " appearance")
        print(name, round(pair["psnr"], 3), round(pair["ssim"], 6), pair["coverageDelta"], flush=True)
    for api in APIS:
        folder = root/api
        tests = report[api] = {}
        for off, on in [("geometry","macro"), ("macro","detail"), ("pom0","pom1"), ("cascades","vsm")]:
            a, b = load(folder/off), load(folder/on)
            mask = a[2] & b[2]
            delta = b[0][mask].astype(float) - a[0][mask]
            tests[on+"-"+off] = dict(change=float(abs(delta).mean()), signed=float(delta.mean()))
            if not np.array_equal(a[1], b[1]) or abs(delta).mean() < .01 or (on == "pom1" and delta.mean() >= 0):
                failures.append(api + " " + on + "-" + off)
        center = [load(folder/name)[0][480:544,480:544].astype(float)/255 for name in ("ao0","ao50","ao100")]
        values = [float((((c+.055)/1.055)**2.4).mean()) for c in center]
        ratios = tests["aoRatios"] = [x/max(values[0],1e-8) for x in values]
        if np.max(abs(np.array(ratios)-[1,.751,.502])) > .04:
            failures.append(api + " AO attenuation")
        for seq in (ORBIT, TRAVEL):
            frames = []
            differences = []
            previous = None
            for index, name in enumerate(seq):
                f = load(folder/name)
                if previous is not None:
                    common = f[2] & previous[2]
                    delta = abs(f[0][common].astype(float) - previous[0][common])
                    differences.append(dict(frame=name, meanCode=float(delta.mean()), maxCode=int(delta.max())))
                previous = f
                frames.append(Image.fromarray(f[0]).resize((512,512)))
                if index < len(seq)//2:
                    tests[name] = compare(f, load(folder/seq[-1-index]))
            tests[seq[0]+"-differences"] = differences
            frames[0].save(folder/(seq[0]+".webp"), save_all=True, append_images=frames[1:],
                           duration=220, loop=0, lossless=True)
    (root/"report.json").write_text(json.dumps(report, indent=2)+"\n", encoding="utf8")
    print("Review pending. Numerical failures", failures)
    return bool(failures)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--reference", type=Path)
    parser.add_argument("--asset-pair", help="Suffix for paired Editor measured-grass captures")
    parser.add_argument("--ground", choices=["dx12", "vulkan"])
    args = parser.parse_args()
    if args.ground:
        ground(args.root, args.ground)
        raise SystemExit(0)
    if args.asset_pair:
        raise SystemExit(int(asset_pair(args.root, args.asset_pair)))
    raise SystemExit(int(check(args.root, args.reference)))
