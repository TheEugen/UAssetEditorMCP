"""Shape volumes and read ground heights in a disposable UE 5.4.4 project."""
import argparse
from pathlib import Path
import shutil
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    level = "/Game/__UAssetAgentTests/World_" + uuid.uuid4().hex + "/L_World"
    path = (client.project.parent / "Content" / level.removeprefix("/Game/")).with_suffix(".umap")
    path.parent.mkdir(parents=True)
    shutil.copyfile(Path(args.engine) / "Engine/Content/Maps/Entry.umap", path)

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result
        return result

    def near(a, b, tolerance=1):
        return len(a) == len(b) and all(abs(x - y) <= tolerance for x, y in zip(a, b))

    revision = request("level_inspect", asset=level)["revision"]
    nav = "/Script/NavigationSystem.NavMeshBoundsVolume"
    spawn = [dict(op="spawn_actor", name=n, **{"class": "/Script/Engine.StaticMeshActor"},
                  transform=dict(location=location, scale=scale)) for n, location, scale in
             (("Floor", [0, 0, -50], [40, 40, 1]), ("Roof", [500, 500, 600], [2, 2, .2]))]
    spawn += [dict(op="spawn_actor", name="Nav", **{"class": nav}, transform=dict(location=[0, 0, 0]),
                   shape=dict(type="box", size=[20000, 15000, 6000])),
              dict(op="spawn_actor", name="Empty", **{"class": nav}, transform=dict(location=[90000, 0, 0], scale=[2, 2, 2])),
              dict(op="spawn_actor", name="GD_Landmark_PirateKing", **{"class": "/Script/Engine.TriggerVolume"}, transform=dict(location=[50000, 0, 0]),
                   shape=dict(type="sphere", radius=300)),
              dict(op="spawn_actor", name="Tube", **{"class": "/Script/Engine.PostProcessVolume"}, transform=dict(location=[60000, 0, 0]),
                   shape=dict(type="cylinder", radius=200, height=1000))]
    request("level_apply", "requires size", asset=level, expected_revision=revision, dry_run=False,
            operations=[dict(spawn[2], shape=dict(type="box", size=[0, 1, 1]))])
    request("level_apply", "Only volumes", asset=level, expected_revision=revision, dry_run=False,
            operations=[spawn[0], dict(op="set_volume_shape", actor="Floor", shape=dict(type="box", size=[1, 1, 1]))])
    made = request("level_apply", asset=level, expected_revision=revision, dry_run=False, operations=spawn)
    assert len(made["warnings"]) == 1 and "Empty" in made["operations"][3]["name"], made
    state = request("level_inspect", asset=level)
    actors = {a["name"]: a for a in state["actors"]}
    assert near(actors["Nav"]["bounds"]["size"], [20000, 15000, 6000]) and "warning" not in actors["Nav"]
    assert near(actors["GD_Landmark_PirateKing"]["bounds"]["size"], [600] * 3) and near(actors["Tube"]["bounds"]["size"], [400, 400, 1000])
    assert not actors["Empty"]["has_shape"] and "no shape" in actors["Empty"]["warning"]

    # The second name is also a valid short GUID.
    request("level_apply", asset=level, expected_revision=state["revision"], dry_run=False, operations=[
        dict(op="set_volume_shape", actor="Empty", shape=dict(type="box", size=[500, 600, 700])),
        dict(op="set_tags", actor="GD_Landmark_PirateKing", tags=["Found"])])
    actors = {a["name"]: a for a in request("level_inspect", asset=level)["actors"]}
    assert near(actors["Empty"]["bounds"]["size"], [500, 600, 700]) and actors["Empty"]["transform"]["scale"] == [1, 1, 1]
    request("level_ground", asset=level, points=[[0, 0]])
    request("navigation_test", asset=level, points=[[0, 0, 0]])
    print("PASS")


if __name__ == "__main__":
    main()
