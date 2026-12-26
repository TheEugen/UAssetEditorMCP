"""Import fonts and register montage slots in a disposable UE 5.4.4 project."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client

PARTS = ("fonts", "slots")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--part", choices=PARTS, action="append")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Batch_" + uuid.uuid4().hex
    fixtures = client.project.parent / "Fixtures" / root.rsplit("_", 1)[1]
    fixtures.mkdir(parents=True)

    def digest(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result
        return result

    def fonts():
        engine_fonts = Path(args.engine) / "Engine/Content/Slate/Fonts"
        bold, black = fixtures / "Bold.ttf", fixtures / "Black.ttf"
        shutil.copyfile(engine_fonts / "Roboto-Bold.ttf", bold)
        shutil.copyfile(engine_fonts / "Roboto-Black.ttf", black)
        broken = fixtures / "Broken.ttf"
        broken.write_bytes(bold.read_bytes()[:5000])
        face, family = root + "/FF_Title", root + "/F_Title"
        request("import_font", "Damaged font file", source=str(broken), asset=face, dry_run=False)
        request("import_font", "SHA-256 mismatch", source=str(bold), source_sha256="0" * 64, asset=face, dry_run=False)
        first = request("import_font", source=str(bold), source_sha256=digest(bold), asset=face, hinting="AutoLight", dry_run=False)
        request("asset_create", asset=family, **{"class": "/Script/Engine.Font"}, dry_run=False,
                operations=[dict(op="set_typeface", typeface=name, face=face) for name in ("Regular", "Bold", "Extra")] +
                           [dict(op="remove_typeface", typeface="Extra")])
        second = request("import_font", source=str(black), source_sha256=digest(black), asset=face, replace=True,
                         expected_revision=first["revision"], dry_run=False)
        actual = request("asset_inspect", asset=face)
        assert actual["revision"] == second["revision"] and "Black" in actual["font_face"]["full_name"], actual["font_face"]
        assert actual["font_face"]["data_sha1"] == hashlib.sha1(black.read_bytes()).hexdigest()
        assert "AutoLight" in json.dumps(actual["properties"])
        font = request("asset_inspect", asset=family)["font"]
        assert font["runtime"] and [(f["name"], f["face"].split(".")[0]) for f in font["typefaces"]] == [("Regular", face), ("Bold", face)], font

    def slots():
        source = fixtures.parent / "AnimatedCharacter.fbx"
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
        {"fonts": fonts, "slots": slots}[part]()
    print("PASS")


if __name__ == "__main__":
    main()
