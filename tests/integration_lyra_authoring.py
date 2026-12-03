"""Run authoring checks against a disposable Lyra project containing ShooterCore."""
import argparse
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def search_assets(req, root):
    a = req("search_assets", path="/ShooterCore", native_parent="/Script/LyraGame.LyraExperienceDefinition")
    assert any(row["name"] == "B_ShooterGame_Elimination" for row in a["assets"])
    b = req("search_assets", name="AbilitySet_", path="/ShooterCore", limit=2)
    assert b["total"] >= 2 and len(b["assets"]) == 2 and b["assets"][0]["mount"] == "/ShooterCore"


def trace_experience(req, root):
    asset = "/ShooterCore/Experiences/B_ShooterGame_Elimination"
    rows = req("trace_experience", asset=asset)["experiences"][0]["settings"]
    assert any(r["asset"] == asset and r["property"].endswith("WidgetClass") and "W_ScoreWidget_Elimination" in r["value"] for r in rows)
    assert any("LAS_PP_StandardHUD" in r["asset"] and "ActionSets[" in r["via"] for r in rows)
    assert any("AbilitySet_" in r["asset"] and "DefaultPawnData" in r["via"] for r in rows)


def patch_array_entry(req, root):
    asset = root + "/AbilitySet"
    field = "GrantedGameplayAbilities"
    source = "/ShooterCore/Weapons/Rifle/AbilitySet_ShooterRifle"
    entries = req("asset_inspect", asset=source)["properties"][field]["value"]
    created = req("asset_create", asset=asset, **{"class": "/Script/LyraGame.LyraAbilitySet"}, properties={field: entries}, dry_run=False)
    edit = dict(op="patch_array_entry", property=field, index=0, fields={"AbilityLevel": "73"})
    first = req("asset_apply", asset=asset, expected_revision=created["revision"], operations=[edit], dry_run=False)
    second = dict(op="patch_array_entry", property=field, match={"AbilityLevel": "73"}, fields={"AbilityLevel": "74"})
    req("asset_apply", asset=asset, expected_revision=first["revision"], operations=[second], dry_run=False)
    value = req("asset_inspect", asset=asset)["properties"][field]["value"]
    assert value == first["properties"][field]["value"].replace("AbilityLevel=73", "AbilityLevel=74") and "AbilityLevel=74" in value


def duplicate_asset(req, root):
    src = "/ShooterCore/Experiences/B_ShooterGame_Elimination"
    dest = root + "/B_ExperienceCopy"
    paths = {"from": src, "to": dest}
    preview = req("duplicate_asset", **paths)
    assert not preview["saved"] and any("LAS_PP_StandardHUD" in dep for dep in preview["shared_dependencies"])
    saved = req("duplicate_asset", **paths, expected_revision=preview["source_revision"], dry_run=False)
    copy = req("inspect", asset=dest)["blueprint"]
    assert saved["saved"] and copy["kind"] == "experience"
    actions = copy["default_subobjects"]["Actions"]["items"]
    assert actions and all(item["owned"] and item["owner"].startswith(dest + ".") for item in actions)
    assert req("inspect", asset=src)["revision"] == preview["source_revision"]


def input_bindings(req, root):
    src = "/ShooterCore/Input/Mappings/IMC_ShooterGame_KBM"
    asset = root + "/IMC_Copy"
    rev = req("asset_inspect", asset=src)["revision"]
    req("duplicate_asset", **{"from": src, "to": asset}, expected_revision=rev, dry_run=False)
    before = req("asset_inspect", asset=asset)
    bindings = before["bindings"]
    entry = next(b for b in bindings if b["action"] and sum((x["action"], x["key"]) == (b["action"], b["key"]) for x in bindings) == 1)
    action = entry["action"]
    ops = [dict(op="edit_input_binding", action=action, key=entry["key"], new_key="F12"),
           dict(op="add_input_binding", action=action, key="F11"),
           dict(op="remove_input_binding", action=action, key="F11")]
    req("asset_apply", asset=asset, expected_revision=before["revision"], operations=ops, dry_run=False)
    after = req("asset_inspect", asset=asset)["bindings"]
    assert after == [dict(b, key="F12") if b == entry else b for b in bindings]


def table_rows(req, root):
    src = "/ShooterCore/Accolades/DT_BasicShooterAccolades"
    asset = root + "/DT_Accolades"
    table = req("table_inspect", asset=src)
    assert table["rows"] and table["schema"]["DisplayDuration"]["editable"]
    req("duplicate_asset", **{"from": src, "to": asset}, expected_revision=table["revision"], dry_run=False)
    old = req("table_inspect", asset=asset, row=table["rows"][0])
    fields = {"DisplayDuration": "7.5", "DisplayName": "Integration Accolade"}
    ops = [dict(op="add_table_row", row="NewAccolade", fields=fields),
           dict(op="patch_table_row", row=old["row"], fields={"DisplayDuration": "3.5"})]
    req("asset_apply", asset=asset, expected_revision=old["revision"], operations=ops, dry_run=False)
    new = req("table_inspect", asset=asset, row="NewAccolade")
    assert float(new["fields"]["DisplayDuration"]) == 7.5 and new["total"] == table["total"] + 1
    patched = req("table_inspect", asset=asset, row=old["row"])["fields"]
    assert float(patched["DisplayDuration"]) == 3.5
    assert {**patched, "DisplayDuration": old["fields"]["DisplayDuration"]} == old["fields"]


def item_definition(req, root):
    src = "/ShooterCore/Weapons/Rifle/ID_Rifle"
    original = req("inspect", asset=src)
    assert original["blueprint"]["kind"] == "item_definition"
    dest = root + "/ID_Copy"
    saved = req("duplicate_asset", **{"from": src, "to": dest}, expected_revision=original["revision"], dry_run=False)
    desc = req("inspect", asset=dest)["blueprint"]
    slot = desc["default_subobjects"]["Fragments"]
    cls = "/Script/LyraGame.InventoryFragment_QuickBarIcon"
    ops = [dict(op="set_default", property="DisplayName", value="Integration Rifle")]
    if not any(item["class"] == cls for item in slot["items"]):
        ops.append({"op": "create_subobject", "property": "Fragments", "class": cls})
    ops.append({"op": "set_fragment_property", "class": cls, "property": "DisplayNameWhenEquipped", "value": "Equipped Rifle"})
    preview = req("apply", asset=dest, expected_revision=saved["revision"], operations=ops)
    assert preview["dry_run"] and not preview["saved"]
    req("apply", asset=dest, expected_revision=saved["revision"], operations=ops, dry_run=False)
    loaded = req("inspect", asset=dest)["blueprint"]
    assert "Integration Rifle" in loaded["defaults"]["DisplayName"]
    fragment, = [f for f in loaded["default_subobjects"]["Fragments"]["items"] if f["class"] == cls]
    assert fragment["owned"] and "Equipped Rifle" in fragment["properties"]["DisplayNameWhenEquipped"]["value"]
    assert req("inspect", asset=src)["revision"] == original["revision"]


CASES = [search_assets, trace_experience, patch_array_entry, duplicate_asset, input_bindings, table_rows, item_definition]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--case", choices=[case.__name__ for case in CASES])
    args = parser.parse_args()
    client = Client(args.project, args.engine)

    def req(action, **kwargs):
        result = client.execute(dict(action=action, **kwargs))
        assert result["ok"], (result.get("error"), result["logs"])
        return result

    root = "/Game/__UAssetAgentTests/Authoring_" + uuid.uuid4().hex
    for case in CASES:
        if not args.case or case.__name__ == args.case:
            case(req, root)
            print(case.__name__, "passed", flush=True)


if __name__ == "__main__":
    main()
