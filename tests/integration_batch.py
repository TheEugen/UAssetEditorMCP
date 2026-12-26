"""Register montage slots in a disposable UE 5.4.4 project."""
import argparse
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client

PARTS = ("slots",)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--part", choices=PARTS, action="append")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Batch_" + uuid.uuid4().hex
    fixtures = client.project.parent / "Fixtures"

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result
        return result

    def slots():
        source = fixtures / "AnimatedCharacter.fbx"
        mesh = request("import_skeletal_mesh", source=str(source), asset=root + "/SK_Hero", dry_run=False)
        skeleton = mesh["skeleton"].split(".")[0]
        clip, montage = root + "/A_Hero", root + "/AM_Hero"
        request("import_animation", source=str(source), asset=clip, skeleton=skeleton, dry_run=False)
        state = request("asset_inspect", asset=skeleton)
        request("asset_apply", "Slot group not found", asset=skeleton, expected_revision=state["revision"], dry_run=False,
                operations=[dict(op="add_slot", slot="UpperBody", group="Layers")])
        saved = request("asset_apply", asset=skeleton, expected_revision=state["revision"], dry_run=False,
                        operations=[dict(op="add_slot_group", group="Layers"), dict(op="add_slot", slot="UpperBody", group="Layers"),
                                    dict(op="add_slot", slot="Face")])
        request("asset_apply", "Slot already exists in group Layers", asset=skeleton, expected_revision=saved["revision"],
                operations=[dict(op="add_slot", slot="UpperBody")])
        request("asset_create", asset=montage, **{"class": "/Script/Engine.AnimMontage"}, dry_run=False,
                montage=dict(sequence=clip, skeleton=skeleton, slot="UpperBody"))
        groups = {g["group"]: g["slots"] for g in request("asset_inspect", asset=skeleton)["slot_groups"]}
        assert groups["Layers"] == ["UpperBody"] and "Face" in groups["DefaultGroup"], groups
        assert request("asset_inspect", asset=montage)["montage"]["tracks"][0]["slot"] == "UpperBody"

    for part in args.part or PARTS:
        {"slots": slots}[part]()
    print("PASS")


if __name__ == "__main__":
    main()
