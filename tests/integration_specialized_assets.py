"""Verify specialized asset authoring in a disposable Lyra project."""
import argparse
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


SPECIALIZED = [
    ("/ShooterCore/Experiences/Phases/Phase_Playing", "/Script/Engine.PrimaryDataAsset", "Gameplay Ability parent"),
    ("/Game/Audio/Sounds/EditorUtilities/UB_SetSoundWavesToBink", "/Script/Engine.PrimaryDataAsset", "editor-only class"),
    ("/Game/Polynesien/Debug/W_Editor_Crosshair", "/Script/UMG.UserWidget", "Blueprint reparenting rules"),
]


def reparent_rules(req, root):
    for source, parent, error in SPECIALIZED:
        before = req("inspect", asset=source, response_mode="summary")
        # The current parent must pass the same checks as a new candidate.
        failed = req("apply", ok=False, asset=source, expected_revision=before["revision"], dry_run=True,
                     operations=[dict(op="reparent", parent_class=before["blueprint"]["parent_class"]),
                                 dict(op="reparent", parent_class=parent)])
        assert failed.get("operation_index") == 1 and error in failed["error"], failed
        assert not failed.get("save_attempted") and not failed["saved"]


def specialized_blueprints(req, root):
    for index, (source, _, _) in enumerate(SPECIALIZED):
        original = req("inspect", asset=source)
        dest = root + "/Specialized_" + str(index)
        req("duplicate_asset", **{"from": source, "to": dest},
            expected_revision=original["revision"], dry_run=False)
        before = req("inspect", asset=dest)
        ops = [
            dict(op="add_variable", name="AuditValue", type={"category": "int"}, default="17"),
            dict(op="add_function", name="AuditFunction", pure=True, outputs=[{"name": "Result", "type": {"category": "int"}}]),
        ]
        preview = req("apply", asset=dest, expected_revision=before["revision"], operations=ops, dry_run=True)
        assert not preview["saved"]
        req("apply", asset=dest, expected_revision=before["revision"], operations=ops, dry_run=False)
        after = req("inspect", asset=dest)["blueprint"]
        assert after["asset_class"] == original["blueprint"]["asset_class"]
        assert any(v["name"] == "AuditValue" for v in after["variables"])
        assert any(g["name"] == "AuditFunction" for g in after["graphs"])
        assert req("inspect", asset=source)["revision"] == original["revision"]


def control_rig(req, root):
    source = "/Game/Characters/Heroes/Mannequin/Rig/CR_Mannequin_Procedural"
    original = req("inspect", asset=source)
    assert original["blueprint"]["kind"] == "control_rig"
    dest = root + "/CR_Copy"
    req("duplicate_asset", **{"from": source, "to": dest},
        expected_revision=original["revision"], dry_run=False)
    before = req("inspect", asset=dest)
    ops = [
        dict(op="add_rig_unit", name="AuditAddA", struct="/Script/ControlRig.RigUnit_MathFloatAdd"),
        dict(op="add_rig_unit", name="AuditAddB", struct="/Script/ControlRig.RigUnit_MathFloatAdd"),
        dict(op="set_rig_pin_default", pin="AuditAddA.A", value="7.5"),
        dict(op="connect_rig_pins", **{"from": "AuditAddA.Result", "to": "AuditAddB.A"}),
        dict(op="disconnect_rig_pins", **{"from": "AuditAddA.Result", "to": "AuditAddB.A"}),
        dict(op="remove_rig_node", name="AuditAddB"),
    ]
    element = next(e for e in before["blueprint"]["hierarchy"] if e["type"] == "Bone")
    ops.append(dict(op="set_rig_initial_transform", name=element["name"], type=element["type"],
                    value="1.000000,2.000000,3.000000|0.000000,0.000000,0.000000|1.000000,1.000000,1.000000"))
    preview = req("apply", asset=dest, expected_revision=before["revision"], operations=ops,
                  dry_run=True, response_mode="minimal")
    assert "blueprint" not in preview and "rig_diagnostics" in preview and not preview["saved"]
    assert preview["revision"] == before["revision"]
    assert req("inspect", asset=dest)["revision"] == before["revision"]
    saved = req("apply", asset=dest, expected_revision=before["revision"], operations=ops,
                dry_run=False, response_mode="minimal")
    assert "blueprint" not in saved and "rig_diagnostics" in saved and saved["saved"]
    diff = req("diff", a=saved["backups"][dest], b=dest)
    assert not diff["identical"]
    assert any(change["path"][-2:] == ["nodes", "AuditAddA"] and change["change"] == "added"
               and "rig_graphs" in change["path"] for change in diff["changes"])
    assert any(change["path"][-2:] == ["Bone:" + element["name"], "initial_local_transform"]
               for change in diff["changes"])
    after = req("inspect", asset=dest)["blueprint"]
    nodes = [node for graph in after["rig_graphs"] for node in graph["nodes"]]
    node, = [node for node in nodes if node["name"] == "AuditAddA"]
    assert float(next(pin["default"] for pin in node["pins"] if pin["path"] == "AuditAddA.A")) == 7.5
    assert not any(node["name"] == "AuditAddB" for node in nodes)
    edited = next(e for e in after["hierarchy"] if e["name"] == element["name"] and e["type"] == element["type"])
    assert edited["initial_local_transform"].startswith("1.000000,2.000000,3.000000|")
    assert req("inspect", asset=source)["revision"] == original["revision"]


CASES = [reparent_rules, specialized_blueprints, control_rig]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--case", choices=[c.__name__ for c in CASES])
    args = parser.parse_args()
    client = Client(args.project, args.engine)

    def req(action, ok=True, **kwargs):
        result = client.execute(dict(action=action, **kwargs))
        assert result["ok"] == ok, (result.get("error"), result["logs"])
        return result

    root = "/Game/__UAssetAgentTests/Specialized_" + uuid.uuid4().hex
    for case in CASES:
        if not args.case or args.case == case.__name__:
            case(req, root)
            print(case.__name__, "passed", flush=True)


if __name__ == "__main__":
    main()
