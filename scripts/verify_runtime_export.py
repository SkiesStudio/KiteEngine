"""Real OPT-09 export/build/import/player evidence; never substitutes fake players."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import uuid
import shutil
import struct
import zlib
from create_project_plugin import create

ROOT = Path(__file__).resolve().parents[1]
CASES = {"world_partition": [], "empty": [], "vehicle": ["kite.vehicle"], "spline": ["kite.spline"],
         "terrain": ["kite.terrain"], "project": ["kite.vehicle", "project.mover"]}

def verify_partition_archive(pak: Path):
    """Read the KTPK v2 directory independently of the player, including store-only payload CRCs."""
    entries = {}
    with pak.open("rb") as stream:
        magic, version, flags, count, offset, size, start, length, crc, reserved = struct.unpack(
            "<4sIIIQQQQII", stream.read(56))
        assert (magic, version, flags, reserved) == (b"KTPK", 2, 0, 0)
        assert 56 <= start <= start + length <= offset and offset + size <= pak.stat().st_size
        stream.seek(offset)
        toc = stream.read(size)
        assert zlib.crc32(toc) == crc
        cursor = 0
        for _ in range(count):
            _, _, n = struct.unpack_from("<QHH", toc, cursor)
            cursor += 12
            name = toc[cursor:cursor+n].decode("utf8")
            cursor += n
            pos, expanded, stored, codec, checksum = struct.unpack_from("<QQQII", toc, cursor)
            cursor += 32
            assert start <= pos <= pos + stored <= start + length
            if not name.startswith("worlds/88/"):
                continue
            assert name not in entries and codec == 0 and expanded == stored and stored
            stream.seek(pos)
            payload = stream.read(stored)
            assert zlib.crc32(payload) == checksum, name
            entries[name] = (pos, stored, hashlib.sha256(payload).hexdigest())
            if name.endswith(".kitetex"):
                assert name.endswith(entries[name][2] + ".kitetex")
            if name.endswith(".kiteworld"):
                digest, body = payload.split(b"\n", 1)
                assert hashlib.sha256(body).hexdigest().encode() == digest
                assert body.splitlines()[0].endswith(b" 256 26")
        assert cursor == len(toc)
    assert len(entries) == 31 and "worlds/88/manifest.kiteworld" in entries
    for ext, count in [(".kitecell", 26), (".kitehlod", 1), (".kitetex", 3)]:
        assert sum(path.endswith(ext) for path in entries) == count
    return entries


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cases", nargs="+", choices=CASES, default=list(CASES))
    parser.add_argument("--configuration", choices=["Debug", "Release"])
    args = parser.parse_args()
    editor = args.editor.resolve()
    output = args.output.resolve(); output.mkdir(parents=True, exist_ok=True)
    results = []
    def run(name, command, cwd, expected=0, timeout=1200):
        log = output / (name + ".log")
        def current_log_bytes():
            total = log.stat().st_size if log.exists() else 0
            build_p = ROOT / "build" / "p"
            if build_p.exists():
                for extra in build_p.rglob("*.log"):
                    try:
                        total += extra.stat().st_size
                    except OSError:
                        pass
            return total
        with log.open("wb") as stream:
            proc = subprocess.Popen([str(c) for c in command], cwd=cwd, stdout=stream,
                stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
            start = time.monotonic()
            last_bytes = -1
            while proc.poll() is None:
                if time.monotonic() - start > timeout:
                    proc.kill()
                    proc.wait()
                    raise RuntimeError(f"{name}: timed out after {timeout}s")
                cur_bytes = current_log_bytes()
                if cur_bytes > last_bytes:
                    last_bytes = cur_bytes
                    print(f"[progress] {name}: {cur_bytes} bytes", flush=True)
                time.sleep(5)
        text = log.read_text(encoding="utf-8", errors="replace")
        results.append({"case": name, "exit": proc.returncode, "expected": expected, "log": str(log)})
        (output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(name, proc.returncode, flush=True)
        if proc.returncode != expected:
            raise RuntimeError(f"{name}: expected {expected}, got {proc.returncode}: {text[-5000:]}")
        if case == "world_partition" and expected == 0 and "Prewarmed shader cache miss" in text:
            raise RuntimeError(f"{name}: missing packaged shader, see {log}")
        return text
    dumpbin = sorted(Path(os.environ["ProgramFiles"]).glob("Microsoft Visual Studio/2022/*/VC/Tools/MSVC/*/bin/Hostx64/x64/dumpbin.exe"))[-1]
    for case in args.cases:
        # External Unicode project exercises absolute paths and ships outside the checkout.
        project = Path(tempfile.gettempdir()) / "KiteEngine" / ("OPT09 đồ " + case + " " + uuid.uuid4().hex[:8])
        assets = project / "assets"; assets.mkdir(parents=True)
        scene = "Scene: ExportFixture\nEntities:\n  - Entity: 42\n    TagComponent:\n      Tag: Authored export content\n    TransformComponent:\n      Translation: [0, 0, 0]\n      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
        if case == "world_partition":
            scene = ("Scene: PartitionFixture\nWorldPartition:\n  Version: 1\n  WorldUUID: 88\n"
                     "  Enabled: true\n  CellSizeMeters: 256\n  StreamInRadiusMeters: 130\n"
                     "  StreamOutRadiusMeters: 175\n  Layers:\n    - Id: 4\n"
                     "      Name: Gameplay\n      SavePolicy: Persistent\n"
                     "    - Id: 5\n      Name: Props\n      SavePolicy: Persistent\nEntities:\n")
            for x in range(-2, 3):
                for z in range(-2, 3):
                    uid = 100 + (x + 2) * 5 + z + 2
                    scene += (f"  - Entity: {uid}\n    TagComponent:\n      Tag: Cell{uid}\n"
                              "    TransformComponent:\n"
                              f"      Translation: [{x*256+5}, 0, {z*256+5}]\n"
                              "      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                              f"    WorldPartitionGroupComponent:\n      WorldPartitionLayer: {4 + uid % 2}\n"
                              "    RigidBody3D:\n      MotionType: Static\n      IsDynamic: false\n      Mass: 1\n"
                              "    CollisionShape3D:\n      ShapeType: Box\n      HalfExtent: [1, 0.5, 1]\n")
                    if uid == 100:
                        scene += ("    KitePlugin_746573742f41:\n      Schema: 1\n      Required: false\n"
                                  "      EntityReferences: false\n      Payload: 41\n")
            for uid in (200, 201):
                scene += (f"  - Entity: {uid}\n    TransformComponent:\n"
                          f"      Translation: [{2050+2*(uid-200)}, 0, 5]\n"
                          "      Rotation: [1, 0, 0, 0]\n      Scale: [1, 1, 1]\n"
                          "    MeshInstance3D:\n      AssetPath: builtin://cube\n      PatternMode: 3\n"
                          "      HLODParticipation: Include\n")
        if "kite.vehicle" in CASES[case]:
            scene = (ROOT / "Plugins/Vehicle/Content/Scenes/SampleVehicle.kitescene").read_text(encoding="utf-8")
        if "project.mover" in CASES[case]:
            key = "project.mover/Mover".encode().hex()
            payload = '2 "Export mover"'.encode().hex()
            scene += f"  - Entity: 42\n    TagComponent:\n      Tag: Export mover\n    KitePlugin_{key}:\n      Schema: 1\n      Required: true\n      EntityReferences: false\n      Payload: {payload}\n"
            scene += (
                "    ScriptStackComponent:\n"
                "      - Slot: 1001\n"
                "        ScriptName: StaticExportScript\n"
                "        Enabled: true\n"
                "        ExecutionOrder: 0\n"
                "      - Slot: 1002\n"
                "        ScriptName: StaticCppExportScript\n"
                "        Enabled: true\n"
                "        ExecutionOrder: 1\n"
            )
            (project / "Scripts").mkdir()
            (project / "Scripts/StaticExportScript.hpp").write_text(
                '#pragma once\n#include <Kite/ScriptableEntity.hpp>\n#include <Kite/ScriptRegistry.hpp>\n#include <Kite/Log.hpp>\n'
                'class StaticExportScript : public Kite::ScriptableEntity { public: void OnCreate() override { KITE_INFO("Static export script created"); } };\n'
                'KITE_REGISTER_SCRIPT(StaticExportScript)\n',
                encoding="utf-8",
            )
            (project / "Scripts/StaticCppExportScript.hpp").write_text(
                '#pragma once\n#include <Kite/ScriptableEntity.hpp>\n'
                'class StaticCppExportScript : public Kite::ScriptableEntity { public: void OnCreate() override; };\n',
                encoding="utf-8",
            )
            (project / "Scripts/StaticCppExportScript.cpp").write_text(
                '#include "StaticCppExportScript.hpp"\n#include <Kite/ScriptRegistry.hpp>\n#include <Kite/Log.hpp>\n'
                'void StaticCppExportScript::OnCreate() { KITE_INFO("Static cpp export script created"); }\n'
                'KITE_REGISTER_SCRIPT(StaticCppExportScript)\n',
                encoding="utf-8",
            )
        (assets / "Start.kitescene").write_text(scene, encoding="utf-8")
        selected = "".join("    - " + p + "\n" for p in CASES[case])
        config = project / "Project.kiteproj"
        config.write_text("Project:\n  SchemaVersion: 2\n  Name: ExportFixture\n  StartScene: Start.kitescene\n  AssetDirectory: assets\n  Plugins:\n" + selected, encoding="utf-8")
        if "project.mover" in CASES[case]:
            create(config, "project.mover", "Mover", "Project mover")
        exported = project / "Export"
        command = [editor, "--project=" + str(config), "--export", exported]
        if args.configuration:
            command.append("--runtime-configuration=" + args.configuration)
        if case == "world_partition":
            # The frozen project lives in a new directory on every export. Reuse
            # verified content-addressed shader artifacts across these snapshots.
            command.append("--derived-cache=" + str(ROOT / "build" / "world_export_cache"))
        export_log = run(case + "-export", command, ROOT, timeout=3600 if case == "world_partition" else 1200)
        product_build = Path(re.search(r"Runtime product build: (.+?); generation:", export_log)[1])
        player = exported / "KiteRuntime.exe"
        assert player.is_file() and (exported / "Data.kitepak").is_file()
        assert (exported / "KiteExport.receipt").is_file()
        export_receipt_path = exported / "ExportReceipt.json"
        assert export_receipt_path.is_file(), (case, "Missing ExportReceipt.json")
        export_receipt = json.loads(export_receipt_path.read_text(encoding="utf-8"))
        assert export_receipt["schemaVersion"] == 1
        assert export_receipt["packageName"] == "Data.kitepak"
        assert export_receipt["verifiedPackageIntegrity"] is True
        assert export_receipt["verifiedRuntimeContent"] is True
        assert export_receipt["packageEntryCount"] > 0
        assert export_receipt["runtimeSnapshot"]
        assert export_receipt["toolchain"]
        assert export_receipt["packageSHA256"] == hashlib.sha256((exported / "Data.kitepak").read_bytes()).hexdigest()
        assert export_receipt["runtimeExeSHA256"] == hashlib.sha256(player.read_bytes()).hexdigest()
        for out_item in export_receipt["outputs"]:
            out_file = exported / out_item["path"]
            assert out_file.is_file(), (case, out_item["path"])
            out_bytes = out_file.read_bytes()
            assert len(out_bytes) == out_item["sizeBytes"], (case, out_item["path"])
            assert hashlib.sha256(out_bytes).hexdigest() == out_item["sha256"], (case, out_item["path"])
        receipt = (exported / "KiteRuntime.build.receipt").read_text(encoding="utf-8")
        configuration = re.search(r"^configuration=(.+)$", receipt, re.M)[1]
        if args.configuration:
            assert configuration == args.configuration
        selected_modules = {"world_partition": [], "empty": [], "vehicle": ["VehicleRuntime"], "spline": ["SplineRuntime"],
                            "terrain": ["TerrainRuntime"], "project": ["VehicleRuntime", "Mover_Runtime"]}[case]
        if (product_build / "KiteEngine.sln").is_file():
            solution = (product_build / "KiteEngine.sln").read_text(encoding="utf-8-sig")
            assert not re.search(r'"(?:KiteEditorUI|KiteUI|KiteEditor|KiteEditorHost|KiteScriptTooling|KiteScripts|KiteCookerLib|KiteCooker|KiteBCnEncode|KiteSplineRuntime|KiteTerrainRuntime|\w+Editor)"', solution)
            for name in ("VehicleRuntime", "SplineRuntime", "TerrainRuntime", "Mover_Runtime"):
                assert ('"' + name + '"' in solution) == (name in selected_modules), (case, name)
            runtime_project = (product_build / "Runtime/KiteRuntime.vcxproj").read_text(encoding="utf-8-sig")
            assert not re.search(r"KiteEditorUI\.lib|KiteUI\.lib|KiteEditor|imgui|KiteScripts\.dll|KiteCookerLib\.lib|KiteCooker|KiteBCnEncode", runtime_project, re.I)
        else:
            ninja_config_file = product_build / f"build-{configuration}.ninja"
            ninja_impl_file = product_build / "CMakeFiles" / f"impl-{configuration}.ninja"
            assert ninja_config_file.is_file() and ninja_impl_file.is_file(), (case, product_build)
            ninja_text = (
                ninja_config_file.read_text(encoding="utf-8", errors="replace")
                + "\n"
                + ninja_impl_file.read_text(encoding="utf-8", errors="replace")
            )
            defined_targets = set(re.findall(r"^build ([^\s:]+): phony ", ninja_text, re.M))
            for forbidden in ("KiteEditorUI", "KiteUI", "KiteEditor", "KiteEditorHost", "KiteScriptTooling", "KiteScripts", "KiteCookerLib", "KiteCooker", "KiteBCnEncode", "KiteSplineRuntime", "KiteTerrainRuntime"):
                assert forbidden not in defined_targets, (case, forbidden)
            assert not any(t.endswith("Editor") for t in defined_targets), (case, sorted(t for t in defined_targets if t.endswith("Editor")))
            for name in ("VehicleRuntime", "SplineRuntime", "TerrainRuntime", "Mover_Runtime"):
                assert (name in defined_targets) == (name in selected_modules), (case, name)
            runtime_rule = re.search(
                rf"^build [^\r\n]*?KiteRuntime\.exe:\s*CXX_EXECUTABLE_LINKER__KiteRuntime_{re.escape(configuration)}\b[\s\S]*?(?=\nbuild |\Z)",
                ninja_text,
                re.M,
            )
            assert runtime_rule, (case, configuration)
            assert not re.search(r"KiteEditorUI\.lib|KiteUI\.lib|KiteEditor|imgui|KiteScripts\.dll|KiteCookerLib\.lib|KiteCooker|KiteBCnEncode", runtime_rule.group(0), re.I)
        linkmap = product_build / "Runtime" / configuration / "KiteRuntime.map"
        symbols = linkmap.read_text(encoding="utf-8", errors="replace")
        assert "ProfilerSession" not in symbols, f"{case}: ProfilerSession symbol leaked into static KiteRuntime.map"
        for module in ("VehicleRuntime", "SplineRuntime", "TerrainRuntime", "Mover_Runtime"):
            symbol = "kite_static_" + module.encode().hex() + "_start"
            assert (symbol in symbols) == (module in selected_modules), (case, module)
        shutil.copy2(linkmap, output / (case + "-link.map"))
        assert not list(exported.glob("Kite*Host.dll")) and not (exported / "KiteScripts.dll").exists()
        assert not (exported / "Resources" / "Icons").exists() and not (exported / "Resources" / "Fonts" / "lucide.ttf").exists()
        text = run(case + "-packaged-preflight", [player, "--check-content"], exported, timeout=60)
        assert "Compiled Runtime content preflight passed" in text
        imported = run(case + "-imports", [dumpbin, "/dependents", player], exported)
        assert not re.search(r"Kite\w*\.dll|glfw3\.dll|Mover_\w+\.dll|Vehicle\w+\.dll|Spline\w+\.dll|Terrain\w+\.dll|imgui", imported, re.I)
        # Detached cwd and package lookup prove the source checkout is not an asset fallback.
        for backend in ("dx12", "vulkan"):
            text = run(case + "-" + backend, [player, "--rhi=" + backend, "--no-fallback", "--frames=5"], exported, timeout=120)
            assert "Successfully loaded startup scene" in text and "Simulation lifecycle started successfully" in text
            if case == "project":
                assert "Static export script created" in text
                assert "Static cpp export script created" in text
        if case == "world_partition":
            assert not list(exported.rglob("*.kitecell")) and not list(exported.rglob("*.kitescene"))
            pak = exported / "Data.kitepak"
            entries = verify_partition_archive(pak)
            (output / "world-inventory.json").write_text(json.dumps(entries, indent=2), encoding="utf8")
            for backend in ("dx12", "vulkan"):
                args_cells = [player, "--rhi=" + backend, "--no-fallback", "--sync-render", "--verify-world-partition"]
                text = run(case + "-cells-" + backend, args_cells, exported, timeout=120)
                assert "WORLD_PARTITION strict=1 cells=25 store_only=1" in text
                assert "WORLD_HLOD detail=2 proxy=1 reverse=2" in text
            # Corrupt only a byte in this disposable fixture. Restore even on timeout.
            for ext, expected in [(".kitetex", "Missing packaged proxy"), (".kitecell", "World read failed")]:
                pos, _, _ = next(entries[name] for name in sorted(entries) if name.endswith(ext))
                with pak.open("r+b") as f:
                    f.seek(pos)
                    original = f.read(1)
                try:
                    with pak.open("r+b") as f:
                        f.seek(pos)
                        f.write(bytes([original[0] ^ 1]))
                    text = run(case + "-fault" + ext, args_cells, exported, expected=1, timeout=120)
                    assert expected in text, text[-2000:]
                finally:
                    with pak.open("r+b") as f:
                        f.seek(pos)
                        f.write(original)
            assert verify_partition_archive(pak) == entries
            for operation, mode, backend in [("save", 2, "dx12"), ("restore", 3, "vulkan")]:
                text = run(case + "-" + operation, [player, "--rhi=" + backend, "--no-fallback",
                           "--verify-world-" + operation], exported, timeout=100)
                assert f"WORLD_RECOVERY visits=400 generation=1 drained=1 mode={mode}" in text
                assert "WORLD_PARTITION strict=1 cells=400 store_only=1" in text
                journal = (exported / "Saved/PartitionVerification/fixture-88.kws").read_bytes()
                checksum, body = journal.split(b"\n", 1)
                assert hashlib.sha256(body).hexdigest() == checksum.decode("ascii")
                assert b"Tag: persisted" in body and b"KitePlugin_746573742f41:" in body
                records = re.findall(rb"^(\d+) (-?\d+) (-?\d+) (\d+) \d+$", body, re.M)
                expected = [(100 + i, i // 5 - 2, i % 5 - 2, 4 + i % 2) for i in range(25)]
                assert [tuple(map(int, r)) for r in records] == expected
                if operation == "save":
                    saved_journal = journal
                else:
                    assert journal == saved_journal, "Restore changed the save file"
        # Missing package/project must fail before GPU startup.
        pak = exported / "Data.kitepak"; hidden = exported / "Data.kitepak.hidden"
        pak.rename(hidden)
        try:
            text = run(case + "-missing-package", [player, "--rhi=dx12", "--frames=5"], exported, expected=1, timeout=60)
            assert "project is missing" in text
        finally:
            hidden.rename(pak)
        results.append({"case": case + "-artifacts", "project": str(config), "export": str(exported)})
        (output / "results.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    print("Selected static Runtime exports and detached native startup: PASS", flush=True)

if __name__ == "__main__":
    main()
