"""Evaluate and bake a world-space arm target on a copy of the TutorialTPP sequence."""
import argparse
import math
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--sequence", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    target = "/Game/__UAssetAgentTests/Reach_" + uuid.uuid4().hex
    actor = dict(translation=[230, 120, 45], rotation=[0, 0, .6, .8])

    def run(action, **fields):
        result = client.execute(dict(action=action, asset=target, **fields))
        print(action, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"]
        return result

    base = run("animation_derive_sequence", source=args.sequence, dry_run=False, root_motion=dict(
        enabled=True, lock="first", normalized=True))
    query = dict(actor=actor, bones=["upperarm_r", "hand_r"], frames=[10, 11])
    def wrist():
        return run("animation_preview", **query)["result"]["poses"][0]["bones"]
    bones = wrist()
    a, b = [bones[n]["world"]["translation"] for n in query["bones"]]
    grip = [x*.15+y*.85 for x, y in zip(a, b)]
    edit = dict(op="ik", bone="hand_r", start=10, end=11, target=dict(translation=grip),
                pole=dict(translation=[0, 400, 35]))
    req = dict(expected_revision=base["revision"], actor=actor)
    far = run("animation_set_bone_keys", edits=[dict(edit, target=dict(translation=[1000, 0, 0]))], **req)
    assert far["result"]["constraints"][0]["max_error_cm"] > 100
    saved = run("animation_set_bone_keys", edits=[edit], dry_run=False, **req)
    assert saved["result"]["constraints"][0]["max_error_cm"] < .05, saved["result"]["constraints"]
    assert math.dist(wrist()["hand_r"]["world"]["translation"], grip) < .05


if __name__ == "__main__":
    main()
