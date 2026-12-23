"""Verify enum and struct edits, including serialized Blueprint consumers."""
import argparse
import hashlib
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--case", choices=["enum", "struct"], required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Types_" + uuid.uuid4().hex

    def req(action, **kwargs):
        response = client.execute(dict(action=action, **kwargs))
        assert response["ok"], (response.get("error"), response.get("logs"))
        return response

    def apply(asset, operations, *, has_consumer=True):
        revision = req("asset_inspect", asset=asset)["revision"]
        preview = req("asset_apply", asset=asset, expected_revision=revision, operations=operations)
        assert not preview["saved"]
        assert req("asset_inspect", asset=asset)["revision"] == revision
        # The initial struct setup runs before BP_Consumer exists.
        stale = consumer if has_consumer else asset
        bad_revisions = dict(preview["revisions"])
        assert stale in bad_revisions
        bad_revisions[stale] = "0" * 40
        failed = client.execute(dict(action="asset_apply", asset=asset, expected_revision=revision,
                                     expected_revisions=bad_revisions, operations=operations, dry_run=False))
        assert not failed["ok"] and not failed["saved"] and not failed.get("save_attempted")
        assert "revision conflict" in failed["error"] and stale in failed["error"], failed
        for package in ([asset, consumer] if has_consumer else [asset]):
            file = client.project.parent / "Content" / (package.removeprefix("/Game/") + ".uasset")
            assert hashlib.sha1(file.read_bytes()).hexdigest() == preview["revisions"][package], package
        saved = req("asset_apply", asset=asset, expected_revision=revision,
                    expected_revisions=preview["revisions"], operations=operations, dry_run=False)
        assert saved["saved"]
        return req("asset_inspect", asset=asset), saved

    source = ("/Game/Characters/Heroes/Mannequin/Animations/AnimEnum_CardinalDirection" if args.case == "enum" else
              "/Game/Characters/Heroes/Mannequin/Animations/AnimModifiers/FootFXAnimModifier_FootDefinition")
    original = req("asset_inspect", asset=source)
    asset = root + "/Definition"
    req("duplicate_asset", **{"from": source, "to": asset}, expected_revision=original["revision"], dry_run=False)
    object_path = asset + ".Definition"
    consumer = root + "/BP_Consumer"

    if args.case == "enum":
        initial = req("asset_inspect", asset=asset)["enum_entries"]
        selected = initial[-1]["name"]
        req("create", asset=consumer, operations=[
            dict(op="add_variable", name="Selected", type={"category": "enum", "path": object_path}, default=selected)
        ], dry_run=False)
        before = req("inspect", asset=consumer)["blueprint"]["defaults"]["Selected"]
        changed, saved = apply(asset, [
            dict(op="add_enum_entry", display_name="Audit Added"),
            dict(op="rename_enum_entry", entry=selected, display_name="Audit Renamed"),
            dict(op="move_enum_entry", entry=selected, index=0),
        ])
        assert consumer in saved["changed_packages"]
        assert changed["enum_entries"][0]["name"] == selected
        assert changed["enum_entries"][0]["display_name"] == "Audit Renamed"
        assert req("inspect", asset=consumer)["blueprint"]["defaults"]["Selected"] == before
        added = next(e["name"] for e in changed["enum_entries"] if e["display_name"] == "Audit Added")
        final, _ = apply(asset, [dict(op="remove_enum_entry", entry=added)])
        assert len(final["enum_entries"]) == len(initial)
        assert req("inspect", asset=consumer)["blueprint"]["defaults"]["Selected"] == before
    else:
        initial, _ = apply(asset, [
            dict(op="add_struct_field", name="AuditValue", type={"category": "int"}, default="7"),
            dict(op="add_struct_field", name="Temporary", type={"category": "bool"}, default="False"),
        ], has_consumer=False)
        field = next(f for f in initial["struct_fields"] if f["name"] == "AuditValue")
        req("create", asset=consumer, operations=[
            dict(op="add_variable", name="Record", type={"category": "struct", "path": object_path},
                 default="(" + field["property"] + "=19)")
        ], dry_run=False)
        changed, saved = apply(asset, [
            dict(op="rename_struct_field", field=field["guid"], name="RenamedValue"),
            dict(op="set_struct_field_default", field=field["guid"], value="11"),
            dict(op="set_struct_field_type", field="Temporary", type={"category": "int64"}),
            dict(op="set_struct_field_default", field="Temporary", value="23"),
            dict(op="move_struct_field", field="Temporary", relative_to=field["guid"], position="before"),
        ])
        assert consumer in saved["changed_packages"]
        renamed = next(f for f in changed["struct_fields"] if f["guid"] == field["guid"])
        assert renamed["name"] == "RenamedValue" and renamed["default"] == "11"
        fields = changed["struct_fields"]
        temp = next(f for f in fields if f["name"] == "Temporary")
        assert temp["type"]["category"] == "int64" and temp["default"] == "23"
        assert fields.index(temp) + 1 == fields.index(renamed)
        assert renamed["property"] + "=19" in req("inspect", asset=consumer)["blueprint"]["defaults"]["Record"]
        final, _ = apply(asset, [dict(op="remove_struct_field", field="Temporary")])
        assert all(f["name"] != "Temporary" for f in final["struct_fields"])
        assert renamed["property"] + "=19" in req("inspect", asset=consumer)["blueprint"]["defaults"]["Record"]
    assert req("asset_inspect", asset=source)["revision"] == original["revision"]
    print(args.case, "definition and consumer persistence passed", flush=True)


if __name__ == "__main__":
    main()
