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


CASES = [search_assets, trace_experience]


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
