"""Round-trip montage sections and per-instance notify data in a disposable project."""
import argparse
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--sequence", required=True, help="Clip of at least 1.5 s with DefaultSlot")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    asset = "/Game/__UAssetAgentTests/AM_Reload_" + uuid.uuid4().hex

    def call(action, **fields):
        result = client.execute(dict(action=action, asset=asset, **fields))
        print(action, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"]
        return result

    sections = [dict(name="Start", time=0, next="Loop"), dict(name="Loop", time=.5, next="Loop"),
                dict(name="End", time=1, next="None")]
    args_create = {"class": "/Script/Engine.AnimMontage", "montage": {"sequence": args.sequence}}
    tracks = [dict(slot="DefaultSlot", segments=[dict(clip=args.sequence, end=.5, loops=2, rate=2),
                                                dict(clip=args.sequence, start=.5, end=1.5)])]
    ops = [dict(op="edit_montage", tracks=tracks, sections=sections, blend_in=.125, blend_out=.25),
           {"op": "add_notify", "class": "/Script/Engine.AnimNotify_PlaySound", "track": "Magazine",
            "time": .25, "properties": {"VolumeMultiplier": "0.5"}},
           {"op": "add_notify", "class": "/Script/Engine.AnimNotifyState_DisableRootMotion",
            "track": "Magazine", "time": .5, "duration": .375}]
    saved = call("asset_create", operations=ops, dry_run=False, **args_create)
    check = call("asset_inspect")
    assert check["montage"]["sections"] == sections and check["montage"]["blend_in"] == .125, check["montage"]
    first, second = check["montage"]["tracks"][0]["segments"]
    assert first["loops"] == first["rate"] == 2 and second["position"] == .5
    event, state = check["notifies"]
    assert float(event["properties"]["VolumeMultiplier"]["value"]) == .5 and state["duration"] == .375
    call("asset_apply", expected_revision=saved["revision"], dry_run=False, operations=[
        dict(op="edit_notify", id=event["id"], time=.375, track="Other"), dict(op="remove_notify", id=state["id"])])
    moved, = call("asset_inspect")["notifies"]
    assert moved["time"] == .375 and moved["track"] == "Other" and moved["properties"] == event["properties"]


if __name__ == "__main__":
    main()
