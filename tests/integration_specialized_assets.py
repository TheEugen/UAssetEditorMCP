"""Verify specialized asset authoring in a disposable Lyra project."""
import argparse
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def specialized_blueprints(req, root):
    sources = [
        "/ShooterCore/Experiences/Phases/Phase_Playing",
        "/Game/Audio/Sounds/EditorUtilities/UB_SetSoundWavesToBink",
        "/Game/Polynesien/Debug/W_Editor_Crosshair",
    ]
    for index, source in enumerate(sources):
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


CASES = [specialized_blueprints]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--case", choices=[c.__name__ for c in CASES])
    args = parser.parse_args()
    client = Client(args.project, args.engine)

    def req(action, **kwargs):
        result = client.execute(dict(action=action, **kwargs))
        assert result["ok"], (result.get("error"), result["logs"])
        return result

    root = "/Game/__UAssetAgentTests/Specialized_" + uuid.uuid4().hex
    for case in CASES:
        if not args.case or args.case == case.__name__:
            case(req, root)
            print(case.__name__, "passed", flush=True)


if __name__ == "__main__":
    main()
