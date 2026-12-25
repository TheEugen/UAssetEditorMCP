"""Render a lit two-character sequence across a camera cut with a moving prop, collision overlay and video.

Use a disposable project with Mannequin content. The first run compiles shaders and can take several minutes.
"""
import argparse
import hashlib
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
    args = parser.parse_args()
    client = Client(args.project, args.engine, timeout=900)
    root = "/Game/__UAssetAgentTests/Render_" + uuid.uuid4().hex + "/"
    mesh = MANNEQUIN + "SKM_Manny"

    def run(action, name, **fields):
        result = client.execute(dict(action=action, asset=root + name, **fields))
        print(action, name, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"]
        return result

    run("animation_create_sequence", "Wave", skeleton=MANNEQUIN + "SK_Mannequin", fps=30, duration=1, dry_run=False,
        tracks=[dict(bone="upperarm_r", keys=[dict(frame=0, rotation=[0, 0, 0, 1]),
                                              dict(frame=30, rotation=[0, 0, .7071068, .7071068])])])
    aim = [0, 0, 90]
    run("sequence_create", "Scene", fps=30, end=31, dry_run=False, operations=[
        dict(op="character", binding="Hero", mesh=mesh), dict(op="clip", binding="Hero", clip=root + "Wave"),
        dict(op="character", binding="Partner", mesh=mesh), dict(op="clip", binding="Partner", clip=root + "Wave"),
        dict(op="transform", binding="Partner", keys=[dict(frame=0, translation=[120, 0, 0])]),
        dict(op="camera", binding="Wide"), dict(op="camera", binding="Close"),
        dict(op="transform", binding="Wide", keys=[dict(frame=0, translation=[60, 450, 100], rotation=[0, 0, -90])]),
        dict(op="transform", binding="Close", keys=[dict(frame=0, translation=[0, 260, 120], rotation=[0, 0, -90])]),
        dict(op="cut", binding="Wide", start=0, end=16), dict(op="cut", binding="Close", start=16, end=31)])
    folder = client.project.parent / "Content" / root[6:]
    before = {f.name: hashlib.sha256(f.read_bytes()).digest() for f in folder.glob("*.uasset")}
    prop = [dict(op="prop", binding="Ball", mesh="/Engine/BasicShapes/Sphere"),
            dict(op="transform", binding="Ball", keys=[dict(frame=0, translation=[60, 60, 40], scale=[.3, .3, .3]),
                                                       dict(frame=30, translation=[60, 60, 160], scale=[.3, .3, .3])])]
    shot = run("sequence_preview", "Scene", frames=[0, 10, 20, 30], operations=prop,
               render=dict(width=480, height=270, video=True, collision=True))["result"]
    assert [s["camera"] for s in shot["samples"]] == ["Wide", "Wide", "Close", "Close"]
    assert shot["mode"] == "rendered" and not shot["unavailable"]
    assert len({Path(p).read_bytes() for p in shot["images"]}) == 4
    assert Path(shot["video"]).read_bytes()[8:12] == b"AVI "
    print(*shot["images"], shot["video"], sep="\n")
    free = run("sequence_preview", "Scene", frames=[30], view=dict(location=[60, 300, 200], look_at=aim, fov=70),
               render=dict(width=480, height=270))["result"]
    assert free["unavailable"] == ["collision", "video"] and len(free["images"]) == 1
    print(*free["images"], sep="\n")
    assert before == {f.name: hashlib.sha256(f.read_bytes()).digest() for f in folder.glob("*.uasset")}


if __name__ == "__main__":
    main()
