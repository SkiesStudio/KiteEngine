"""Create synthetic preview controls only inside a disposable M52 Sandbox."""
import json
from pathlib import Path
import sys
from m52_replay import REVISIONS, sha

GRAPH = """# KiteFileIdentity: 1 520002
Material {
    schemaVersion: 1
    name: "M52_Graph"
    type: "Graph"
    shadingModel: "DefaultLit"
    surfaceType: "Opaque"
    cullMode: "None"
    depthWrite: true
    Parameters { }
    Graph {
        Node {
            id: 1
            type: "PBRMasterOutput"
            editorPos: [260, 0]
            inputs {
                Pin { name: "BaseColor" type: "Float3" default: [1, 1, 1] }
                Pin { name: "Metallic" type: "Float" default: 0 }
                Pin { name: "Roughness" type: "Float" default: 0.6 }
                Pin { name: "Normal" type: "Float3" default: [0, 0, 1] }
                Pin { name: "Emission" type: "Float3" default: [0, 0, 0] }
                Pin { name: "AO" type: "Float" default: 1 }
            }
        }
        Connections { }
    }
}
"""
INSTANCE = """# KiteFileIdentity: 1 520003
MaterialInstance {
    name: "M52_Instance"
    parentMaterialPath: "builtin://materials/M_StandardPBR"
}
"""


def generate(root):
    manifest = json.loads((root / "manifest.json").read_bytes())["inputs"]
    source = "Content/materials/Grass_Patchy.kiteasset"
    asset = root / "Sandbox" / source
    data = asset.read_bytes()
    if (manifest["project"] != REVISIONS["pre"] or not asset.resolve().is_relative_to(root.resolve())
            or sha(data) != manifest["files"][source]):
        raise ValueError("Expected the pinned replay copy")
    missing = data.decode().replace("17179294831698247018", "520004").replace("T_pcciV0_4K_B.png", "missing.png")
    if "missing.png" not in missing:
        raise ValueError("Missing test input")
    for name, content in (("Graph", GRAPH), ("Instance", INSTANCE), ("Missing", missing)):
        with (asset.parent / f"M52_{name}.kiteasset").open("x", encoding="utf-8", newline="\n") as out:
            out.write(content)


if __name__ == "__main__":
    generate(Path(sys.argv[1]))
