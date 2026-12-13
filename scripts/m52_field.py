"""Build a disposable M52 daylight scene from existing Kite assets and a metric grid."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SANDBOX = ROOT / "Samples/Sandbox/Content"
MATERIAL = "materials/Grass_Patchy.kiteasset"
ROCK = "models/Granite_Rock_pjEr1_High.kiteasset"
SCENE = "scenes/GrassField.kitescene"


def tokens(value):
    return "h:" + value.encode().hex()


def terrain_section(template, clipmap):
    # NativeTerrain v2, a single homogeneous layer. No external heightfield or splat data.
    paths = [f"textures/Grass_Patchy/T_pcciV0_4K_{slot}.png" for slot in ("B", "N", "ORM", "H")]
    layer = " ".join(map(tokens, ["Grass", *paths[:3], "Terrain"]))
    payload = f"terrain-native-v2 129 129 33 32 0.25 0 0 1 0.85 0.05 {tokens('Terrain')} - - - 1 "
    payload += f"{layer} {1/.85:.9f} 1 1 0.25 0.25 0.14 0 90 -10000 10000"
    if clipmap:
        payload += " clipmap=1 0 128 8 4 0.25 32 256 32 0.05 4 0"
    payload += f" m51layer=0 {tokens('materials/Ground.kiteasset')} 1 1 0.03 0.03 0.5 0 {tokens(paths[3])} -"
    return template.split("      Payload: ")[0].replace("-128.000000", "-16.000000") + "      Payload: " + payload.encode().hex() + "\n"


def grid(path, size=17, n=100):
    with path.open("x", encoding="ascii") as out:
        out.write("o GrassField\nvn 0 1 0\n")
        for i in range(n+1):
            for j in range(n+1):
                out.write(f"v {(j/n-.5)*size:.6f} 0 {(i/n-.5)*size:.6f}\nvt {j/n*size/.85:.6f} {i/n*size/.85:.6f}\n")
        for i in range(n):
            for j in range(n):
                a = i*(n+1)+j+1
                b = a+n+1
                for face in [(a,b,a+1), (a+1,b,b+1)]:
                    out.write("f "+" ".join(f"{k}/{k}/1" for k in face)+"\n")


def build(dest, source, cooker, terrain):
    dest.mkdir(parents=True, exist_ok=False)
    content = dest/"Content"
    shutil.copytree(source/"Content", content)
    (content/"models").mkdir()
    shutil.copy2(SANDBOX/ROCK, content/ROCK)
    shutil.copytree(SANDBOX/"textures/Granite_Rock", content/"textures/Granite_Rock")
    project = dest/"GrassField.kiteproj"
    project.write_text("Project:\n  SchemaVersion: 2\n  Name: GrassField\n  AssetDirectory: Content\n"
                       f"  StartScene: {SCENE}\n" + ("  Plugins:\n    - kite.terrain\n" if terrain else ""))
    layout = (SANDBOX/"scenes/Test.kitescene").read_text().split("  - Entity: ")
    if len(layout) != 6 or not all("Tag: "+t in s for t,s in zip(
            ["Atmospheric Skybox","Granite_Rock","Directional Light","Sphere","Terrain"], layout[1:])):
        raise ValueError("Unexpected sample layout")
    header, sky, rock, sun, _, ground = layout
    scene = header.replace("Untitled","GrassField").replace("10647963225098197945","5200026001")
    scene += "  - Entity: " + sky + "  - Entity: " + sun.replace("Elevation: 50.000000","Elevation: 29.000000")
    # Match the eye-height capture in Play without relying on the editor's saved camera.
    scene += """  - Entity: 5200031
    TagComponent:
      Tag: FieldCamera
    TransformComponent:
      Translation: [ 0 , 1.65 , 3.4 ]
      Rotation: [ 0.965925826 , -0.258819045 , 0 , 0 ]
      Scale: [ 1 , 1 , 1 ]
    CameraComponent:
      Primary: true
      FOV: 45
      NearClip: 0.05
      FarClip: 250
"""
    for k,(x,z,scale,yaw) in enumerate([(-.78,-.2,1.3,28),(-.17,.29,.43,-10),(.94,-.85,.86,-47),
                                          (1.23,-.33,.32,83),(-1.9,-2.8,1.75,76),(2.6,-3.4,1.45,43)]):
        y = scale*.318
        angle = math.radians(yaw/2)
        row = rock.replace('      RTParticipation: Default\n','').replace("100005\n", f"{520100+k}\n",1).replace("Tag: Granite_Rock",f"Tag: Granite_Rock_{k}")
        row = row.replace("2.500000 , 0.740000 , 0.000000",f"{x} , {y} , {z}")
        row = row.replace("2.000000 , 2.000000 , 2.000000",f"{scale} , {scale} , {scale}")
        row = row.replace("1.000000 , 0.000000 , 0.000000 , 0.000000",f"{math.cos(angle)} , 0 , {math.sin(angle)} , 0")
        for axis,v in zip("XYZ",(x,y,z)):
            key = f"TranslationD{axis}: "
            row = row.replace(key+row.split(key)[1].splitlines()[0],key+str(v))
        scene += "  - Entity: " + row
    target = content/SCENE
    target.parent.mkdir()
    if terrain:
        mat = (content/MATERIAL).read_text().replace("17179294831698247018","5200026004")
        mat = mat.replace('name: "Grass_Patchy"', 'name: "Ground"').replace("uvTiling: [ 1 , 1 ]", "uvTiling: [ 4.70588235 , 4.70588235 ]")
        (content/"materials/Ground.kiteasset").write_text(mat)
        for mode in ("mesh","clipmap"):
            path = target if mode == "mesh" else target.with_name("Clipmap.kitescene")
            body = scene if mode == "mesh" else scene.replace("5200026001","5200026002")
            path.write_text(body+"  - Entity: "+terrain_section(ground, mode=="clipmap"))
    else:
        target.write_text(scene)
        obj = dest/"GrassField.obj"
        grid(obj)
        argv = [str(cooker.resolve()), "import-model", "--project", str(project), "--source", str(obj),
                "--name","GrassField", "--scene",SCENE, "--format","json"]
        for name,extra in [("dry",["--dry-run"]),("import",[])]:
            proc = subprocess.run(argv+extra, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            (dest/(name+".log")).write_bytes(proc.stdout)
            proc.check_returncode()
            report = json.loads(proc.stdout.splitlines()[-1])
            if report["status"] != "pass" or report["lintErrorCount"]:
                raise ValueError(f"Check {name}.log")
        body = target.read_text()
        if "models/GrassField.kiteasset" not in body or "Tag: GrassField" not in body:
            raise ValueError("Missing cooked field")
        parts = body.split("  - Entity: ")
        field, = [i for i,v in enumerate(parts) if "Tag: GrassField\n" in v]
        if "MaterialComponent:" in parts[field]:
            raise ValueError("Unexpected field assignment")
        parts[field] = parts[field].replace("PatternMode: 1","PatternMode: 0")
        parts[field] += f"    MaterialComponent:\n      AssetPath: {MATERIAL}\n"
        target.write_text("  - Entity: ".join(parts))
    print(project)



def camera_track():
    def pose(angle, height, distance, pitch):
        a = math.radians(angle)
        return [round(x, 6) for x in (distance*math.sin(a), height, distance*math.cos(a), pitch, angle)]
    eye = pose(0, 1.65, 3.4, -30)
    return {
        "idle": [eye]*3,
        "orbit": [pose(i*6, 1.65, 3.4, -30) for i in range(-5,6)],
        "walk": [pose(0, 1.65, 4.4-.25*i, -33) for i in range(13)],
        "low": [pose(3*i, .28, 1.52, -13) for i in range(-4,5)],
    }


def field_plan(terrain):
    lines = ["vsync off", "fx autoexp=off bloom=off shadows=on gtao=on contact=on taa=off "
             "fxaa=off msaa=1 tonemapping=on exposure=1.0"]
    poses = {}
    for route in (["mesh","clip"] if terrain else ["field"]):
        if route == "clip":
            lines += ["scene scenes/Clipmap.kitescene", "wait 20"]
        for track, steps in camera_track().items():
            if terrain and track == "orbit":
                continue
            sequence = steps + steps[-2::-1] if track == "walk" else steps
            for i, p in enumerate(sequence):
                name = f"{route}_{track}_{i:02d}"
                poses[name] = p
                move = "camera" if not i else "camera_continuous"
                lines += [move+" "+" ".join(map(str,p)), "wait 30" if not i else "wait 2",
                          f"capture_viewport {name}.png"]
                if track == "idle" and i == 0:
                    lines += ["log_perf"]
                if i in (0, len(steps)//2, len(sequence)-1):
                    lines += [f"capture_depth {name}.f32"]
        lines += ["camera 0 1.65 3.4 -30 0", "fx shadows=off contact=off", "wait 18",
                  f"capture_viewport {route}_unshadowed.png", "fx shadows=on contact=on", "wait 12"]
    lines += ["assert_no_errors","quit"]
    return "\n".join(lines)+"\n", poses


def plan(folder, terrain):
    folder.mkdir(parents=True, exist_ok=False)
    text, poses = field_plan(terrain)
    (folder/"plan.txt").write_text(text, encoding="utf8")
    (folder/"cameras.json").write_text(json.dumps(poses, indent=2)+"\n", encoding="utf8")


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dest", type=Path)
    parser.add_argument("--source",type=Path)
    parser.add_argument("--plan",action="store_true")
    parser.add_argument("--cooker",type=Path,default=ROOT/"build/Tools/KiteCooker/Release/KiteCooker.exe")
    parser.add_argument("--terrain",action="store_true")
    a=parser.parse_args()
    if a.plan:
        plan(a.dest.resolve(),a.terrain)
    elif a.source:
        build(a.dest.resolve(),a.source.resolve(),a.cooker,a.terrain)
    else:
        parser.error("provide --source or --plan")
