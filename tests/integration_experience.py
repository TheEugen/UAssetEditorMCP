"""Exercise experience edits on a temporary copy in a Lyra project with the editor closed."""
import argparse
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    content = client.project.parent / "Content"
    source = content / "System/Experiences/B_LyraDefaultExperience.uasset"
    test_root = content / "__UAssetAgentTests"
    test_root.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=test_root, prefix="Experience_") as folder:
        # Keep the asset's export name while giving the copy its own package.
        fixture = Path(folder) / source.name
        shutil.copyfile(source, fixture)
        asset = "/Game/" + fixture.relative_to(content).with_suffix("").as_posix()

        def run(action, ok=True, **kwargs):
            result = client.execute(dict(action=action, asset=asset, **kwargs))
            assert result["ok"] == ok, (result.get("error"), result["logs"])
            return result

        original = run("inspect")
        bp = original["blueprint"]
        assert bp["kind"] == "experience", bp["kind"]
        slot = bp["default_subobjects"]["Actions"]
        count = slot["length"]
        revision = original["revision"]
        action_class = "/Script/LyraGame.GameFeatureAction_SplitscreenConfig"
        operations = [
            {"op": "set_default", "property": "GameFeaturesToEnable", "value": '("ShooterCore")'},
            {"op": "create_subobject", "property": "Actions", "class": action_class},
            {"op": "clone_subobject", "property": "Actions", "source": {"path": f"Actions[{count}]"}},
            {"op": "set_subobject_property", "target": f"Actions[{count + 1}]",
             "property": "bDisableSplitscreen", "value": "False"},
            {"op": "move_subobject", "property": "Actions", "index": count + 1, "to_index": 0},
        ]

        def check_edits(bp):
            actions = bp["default_subobjects"]["Actions"]
            assert actions["length"] == count + 2, actions
            first, last = actions["items"][0], actions["items"][-1]
            assert first["owned"] and last["owned"] and first["class"] == last["class"] == action_class
            assert first["object"] != last["object"]
            assert first["properties"]["bDisableSplitscreen"]["value"] == "False", first
            assert last["properties"]["bDisableSplitscreen"]["value"] == "True", last
            assert "ShooterCore" in bp["defaults"]["GameFeaturesToEnable"]

        preview = run("apply", expected_revision=revision, operations=operations)
        assert preview["dry_run"] and not preview["saved"]
        check_edits(preview["blueprint"])
        rejected = run("apply", ok=False, expected_revision=revision, dry_run=False, operations=operations + [
            {"op": "remove_subobject", "property": "Actions", "index": count + 2},
        ])
        assert rejected["operation_index"] == len(operations) and not rejected["saved"], rejected
        raw_actions = run("apply", ok=False, expected_revision=revision, operations=[
            {"op": "set_default", "property": "Actions", "value": "()"},
        ], dry_run=False)
        assert not raw_actions["saved"] and "subobject operations" in raw_actions["error"]
        assert run("inspect")["revision"] == revision

        saved = run("apply", expected_revision=revision, dry_run=False, operations=operations)
        assert saved["saved"] and Path(saved["backup"]).read_bytes() == source.read_bytes()
        loaded = run("inspect")
        check_edits(loaded["blueprint"])
        remove = [{"op": "remove_subobject", "property": "Actions", "index": i} for i in (0, count)]
        stale = run("apply", ok=False, expected_revision=revision, operations=remove, dry_run=False)
        assert not stale["saved"] and "Revision conflict" in stale["error"]
        run("apply", expected_revision=loaded["revision"], operations=remove, dry_run=False)
        assert run("inspect")["blueprint"]["default_subobjects"]["Actions"] == slot
    print("Experience defaults and inline actions verified across preview, failure, save and reload.")


if __name__ == "__main__":
    main()
