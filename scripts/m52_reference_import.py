"""Rehearse a standalone reference reimport in a fresh, retained project."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def identity(data):
    match = re.match(rb"# KiteFileIdentity: 1 (\d+)\r?\nMaterial \{", data)
    require(match and int(match[1]), "Expected a canonical standalone Material with identity")
    return int(match[1])


def retain_authored(old, new):
    # Only replace map bindings and packing mode. Keep every other authored line,
    # including comments, relief choices, UV transforms and the original identity.
    fields = rb"(?:textureMode|albedoMap|normalMap|roughnessMap|metallicMap|ormMap|heightMap|occlusionMap|emissiveMap)"
    pattern = re.compile(rb"^    (" + fields + rb"): [^\r\n]*", re.M)
    values = {m[1]: m[0] for m in pattern.finditer(new)}
    require(len(values) == len(pattern.findall(new)) == len(pattern.findall(old)) == 9
            and set(values) == set(pattern.findall(old)),
            "Map schema changed. Review the staged output manually")
    return pattern.sub(lambda m: values[m[1]], old)


def rehearse(args):
    root = args.out.resolve()
    source = args.source.resolve(strict=True)
    name = args.name
    require(re.fullmatch(r"[A-Za-z0-9_-]+", name), "Invalid asset name")
    require(not root.is_relative_to(source) and "build" not in root.as_posix().lower().split("/"),
            "Choose a fresh evidence directory outside build and the source")
    root.mkdir(parents=True, exist_ok=False)
    project = root / "Reference.kiteproj"
    project.write_text("Project:\n  SchemaVersion: 2\n  Name: Reference\n  AssetDirectory: Content\n"
                       "  DynamicAssetRoots:\n    - materials\n",
                       encoding="utf-8")
    content = root / "Content"
    content.mkdir()
    asset = content / "materials" / (name + ".kiteasset")
    asset.parent.mkdir()
    original = args.original.read_bytes()
    uuid = identity(original)
    require(b'name: "' + name.encode() + b'"' in original, "Name differs from original")
    (root / "original.bin").write_bytes(original)
    asset.write_bytes(original)
    cmd = [str(args.cooker.resolve(strict=True)), "import-material", "--project", str(project),
           "--source", str(source), "--name", name, "--max-res", "2048", "--auto-relief", "--format", "json"]

    def run(label, dry=False):
        proc = subprocess.run(cmd + (["--dry-run"] if dry else []), capture_output=True)
        (root / (label + ".log")).write_bytes(proc.stdout + proc.stderr)
        reports = [json.loads(line) for line in proc.stdout.splitlines() if line.startswith(b'{"schemaVersion"')]
        require(proc.returncode == 0 and len(reports) == 1, f"Check {label}.log")
        report = reports[0]
        require(report["status"] == "pass" and report["dryRun"] == dry, label)
        require(dry or (report["lintExecuted"] and report["lintPassed"] and not report["lintErrorCount"]),
                "Import lint failed")
        require(Path(report["materialDestination"]).resolve() == asset, "Unexpected destination")
        return {k: v for k, v in report.items() if not k.startswith("lint") and k not in ("dryRun", "materialUUID")}

    try:
        plan = run("plan", True)
        require(asset.read_bytes() == original and not (content / "textures").exists(), "Dry run wrote assets")
        passes = []
        for index in range(2):
            label = f"import-{index+1}"
            asset_before = asset.read_bytes()
            require(run(label) == plan, "Import decisions diverged from dry run")
            generated = asset.read_bytes()
            (root / (label + ".bin")).write_bytes(generated)
            merged = retain_authored(asset_before, generated)
            require(identity(merged) == uuid, "Identity changed")
            asset.write_bytes(merged)
            lint = subprocess.run([cmd[0], "lint", "--project", str(project)], capture_output=True)
            (root / (label + "-merged-lint.log")).write_bytes(lint.stdout + lint.stderr)
            require(lint.returncode == 0 and b"LINT_NO_ENTRY_ROOTS" not in lint.stdout, "Merged candidate failed lint")
            passes.append({p.relative_to(content).as_posix(): digest(p)
                           for p in content.rglob("*") if p.is_file()})
        require(passes[0] == passes[1], "Repeat import changed output")
        (root / "candidate.bin").write_bytes(merged)
    finally:
        asset.write_bytes(original)
        require(asset.read_bytes() == original == args.original.read_bytes(), "Restore or source check failed")
    result = dict(identity=str(uuid), restoredSha256=digest(asset), outputs=passes, decisions=plan)
    (root / "verified.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"PASS {root} identity={uuid} restored={digest(asset)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("source", "original", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--name", required=True)
    parser.add_argument("--cooker", type=Path, default=Path("build/Tools/KiteCooker/Release/KiteCooker.exe"))
    rehearse(parser.parse_args())
