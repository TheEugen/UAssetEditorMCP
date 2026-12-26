"""Shape volumes, build navigation, read ground heights and apply operation files in a disposable UE 5.4.4 project."""
import argparse
import hashlib
import json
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

    folder = client.saved / "Operations"
    folder.mkdir(parents=True, exist_ok=True)
    source = folder / (uuid.uuid4().hex + ".json")

    def from_file(operations, error=None, **fields):
        source.write_text(json.dumps(operations), encoding="utf-8")
        fields.setdefault("operations_sha256", hashlib.sha256(source.read_bytes()).hexdigest())
        return request("level_apply", error, asset=level, expected_revision=state["revision"], operations_file=str(source), dry_run=False, **fields)

    operations = [dict(op="set_volume_shape", actor="Empty", shape=dict(type="box", size=[500, 600, 700])),
                  # This name is also a valid short GUID.
                  dict(op="set_tags", actor="GD_Landmark_PirateKing", tags=["Found"])]
    operations += [dict(op="spawn_actor", name=f"Prop_{i}", **{"class": "/Script/Engine.TargetPoint"}, transform=dict(location=[i, 0, 0]))
                   for i in range(1500)]
    before = hashlib.sha1(path.read_bytes()).hexdigest()
    from_file(operations, "SHA-256 mismatch", operations_sha256="0" * 64)
    from_file(operations + [dict(op="delete_actor", actor="Missing")], "Actor not found: Missing")
    outside = path.with_suffix(".json")
    outside.write_text("[]", encoding="utf-8")
    request("level_apply", "Source outside configured operation folders", asset=level, expected_revision=state["revision"],
            operations_file=str(outside), operations_sha256=hashlib.sha256(b"[]").hexdigest())
    assert hashlib.sha1(path.read_bytes()).hexdigest() == before
    done = from_file(operations)
    assert done["operation_counts"] == {"set_volume_shape": 1, "set_tags": 1, "spawn_actor": 1500} and "operations" not in done
    assert len(json.loads(Path(done["result_file"]).read_text(encoding="utf-8"))["operations"]) == 1502
    state = request("level_inspect", asset=level)
    actors = {a["name"]: a for a in state["actors"]}
    assert near(actors["Empty"]["bounds"]["size"], [500, 600, 700]) and actors["Empty"]["transform"]["scale"] == [1, 1, 1]
    done = from_file([dict(op="delete_actor", actor=f"Prop_{i}") for i in range(1500)])
    assert done["operation_counts"] == {"delete_actor": 1500}
    state = request("level_inspect", asset=level)
    assert not any(a["name"].startswith("Prop_") for a in state["actors"])
    request("level_ground", asset=level, points=[[0, 0]])
    request("navigation_test", asset=level, points=[[0, 0, 0]])
    print("PASS")


if __name__ == "__main__":
    main()
