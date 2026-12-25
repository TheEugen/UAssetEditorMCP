"""Check Motion Warping error, prop collision, body contacts and rendered frames in disposable PIE.

Use a disposable project with Mannequin content and the Motion Warping plugin.
"""
import argparse
import hashlib
import math
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client

MANNEQUIN = "/Game/Characters/Heroes/Mannequin/Meshes/"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--map", help="Optional saved project map for the classes part")
    parser.add_argument("--part", choices=("warp", "props", "classes", "all"), default="all")
    args = parser.parse_args()
    client = Client(args.project, args.engine, timeout=900)
    root = "/Game/__UAssetAgentTests/World_" + uuid.uuid4().hex + "/"
    skeleton, mesh = MANNEQUIN + "SK_Mannequin", MANNEQUIN + "SKM_Manny"

    def run(action, name, ok=True, **fields):
        result = client.execute(dict(action=action, asset=root + name, **fields))
        print(action, name, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"] == ok, result.get("error")
        return result

    def digest():
        folder = client.project.parent / "Content" / root[6:]
        return {f.name: hashlib.sha256(f.read_bytes()).digest() for f in folder.glob("*.uasset")}

    # A clip that travels 200 cm along +X in component space.
    run("animation_create_sequence", "Walk", skeleton=skeleton, fps=30, duration=1, dry_run=False,
        tracks=[dict(bone="root", keys=[dict(frame=0, translation=[0, 0, 0]), dict(frame=30, translation=[200, 0, 0])])])

    def pie(name, ok=True, **fields):
        return run("animation_pie", name, ok, mesh=mesh, disposable=True, **fields)

    if args.part in ("warp", "all"):
        run("animation_derive_sequence", "Vault", source=root + "Walk", start=0, end=30,
            root_motion=dict(enabled=True), dry_run=False)
        window = {"op": "add_notify", "track": "Warp", "time": .1, "duration": .6, "warp_target": "Ledge",
                  "warp_properties": {"bIgnoreZAxis": "False"},
                  "class": "/Script/MotionWarping.AnimNotifyState_MotionWarping"}
        run("asset_create", "AM_Vault", dry_run=False, operations=[window],
            **{"class": "/Script/Engine.AnimMontage", "montage": {"sequence": root + "Vault"}})
        before = digest()
        target = dict(name="Ledge", location=[260, 40, 60], rotation=[0, 0, 0])
        play = pie("AM_Vault", steps=32, fps=30, warp_targets=[target])
        print(play["warps"], play["unfinished_warps"])
        warp = play["warps"][0]
        assert not play["unfinished_warps"] and warp["name"] == "Ledge"
        assert warp["location_error_cm"] < 1 and warp["rotation_error_deg"] < 1 and not warp["cut_by_blend_out"], warp
        plain = pie("AM_Vault", steps=32, fps=30, character={})["samples"][-1]["feet_cm"]
        assert 140 < plain[0] < 210 and max(map(abs, plain[1:])) < .1, plain
        pie("AM_Vault", ok=False, steps=5, warp_targets=[dict(target, name="Missing")])
        assert digest() == before

    if args.part in ("props", "all"):
        before = digest()
        crate = dict(name="crate", mesh="/Engine/BasicShapes/Cube", location=[90, 0, 100], scale=[.3, .3, .3],
                     gravity=False, mass_kg=5)
        wall = dict(name="wall", mesh="/Engine/BasicShapes/Cube", location=[0, 400, 100], simulate=False)
        play = pie("Walk", steps=30, fps=30, props=[crate, wall], bones=["hand_r"],
                   capture=dict(every=5, width=480, height=270, video=True, collision=True, location=[60, -420, 130], look_at=[60, 0, 90]))
        samples = play["samples"]
        crates = [next(p for p in s["props"] if p["name"] == "crate") for s in samples]
        walls = [next(p for p in s["props"] if p["name"] == "wall") for s in samples]
        print(play["contacts"], crates[0], crates[-1])
        assert crates[0]["gap_cm"] > 10 and crates[-1]["location"][0] > crates[0]["location"][0] + 20
        hits = [c for c in play["contacts"] if c["prop"] == "crate"]
        assert hits and hits[0]["start"] > 0 and not [c for c in play["contacts"] if c["prop"] == "wall"]
        assert walls[0]["location"] == walls[-1]["location"]
        images = [Path(p) for p in play["images"]]
        assert len(images) == 7 and len({p.read_bytes() for p in images}) == 7
        assert Path(play["video"]).read_bytes()[:4] == b"RIFF"
        print("Images", *images, sep="\n")
        assert digest() == before

    if args.part in ("classes", "all"):
        def create(name, parent, operations):
            result = client.execute(dict(action="create", asset=root + name, kind="normal", parent_class=parent,
                                         operations=operations, dry_run=False))
            assert result["ok"], result
        create("BP_Hero", "/Script/Engine.Character", [
            dict(op="set_default", property="BaseEyeHeight", value="50")])
        create("BP_Crate", "/Script/Engine.Actor", [
            {"op": "add_component", "name": "Box", "class": "/Script/Engine.StaticMeshComponent"},
            dict(op="set_component_default", component="Box", property="StaticMesh", value="/Engine/BasicShapes/Cube.Cube")])
        before = digest()
        place = dict(map=args.map) if args.map else {}
        play = pie("Walk", steps=10, fps=30, **place, character={"class": root + "BP_Hero"},
                   props=[{"name": "crate", "class": root + "BP_Crate", "location": [500, 500, 5000], "simulate": False}],
                   origin=dict(location=[0, 0, 5000], rotation=[0, 90, 0]))
        first, last = play["samples"][0], play["samples"][-1]
        print(first["feet_cm"], last["feet_cm"], last["props"])
        assert last["props"][0]["location"] == [500, 500, 5000] and "gap_cm" in last["props"][0]
        assert math.dist(first["feet_cm"], [0, 0, 5000]) < 2 and abs(first["actor"]["rotation"][1] - 90) < .01
        assert play["stopped"] and digest() == before


if __name__ == "__main__":
    main()
