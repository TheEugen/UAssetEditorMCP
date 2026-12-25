"""Exercise layer extraction and Blend Space interpolation using the TutorialTPP test clip."""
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
    parser.add_argument("--sequence", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/BS_" + uuid.uuid4().hex + "/"
    skeleton = "/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP_Skeleton"

    def run(action, target, expected=True, **kwargs):
        r = client.execute(dict(action=action, asset=target, **kwargs))
        print(action, target, r.get("error", "OK"), r["logs"], flush=True)
        assert r["ok"] == expected
        return r

    match = run("animation_find_clips", args.sequence, candidates=[args.sequence], ranges={"duration": [1, 2]})
    assert match["result"]["matches"][0]["asset"] == args.sequence
    other = root + "Layer"
    run("animation_derive_sequence", other, source=args.sequence, dry_run=False, in_place=True,
        layers=[dict(clip=args.sequence, bones=["upperarm_l"], mirror=True, weight=.5)])
    check = run("animation_preview", other, bones=["Root"], frames=[0, 45])["result"]["poses"]
    assert check[0]["bones"] == check[1]["bones"]
    additive = root + "Aim"
    run("animation_derive_sequence", additive, source=other, additive="mesh", dry_run=False)
    for cls in ("BlendSpace", "AimOffsetBlendSpace", "BlendSpace1D", "AimOffsetBlendSpace1D"):
        aim = cls.startswith("Aim")
        dim = 1 if cls.endswith("1D") else 2
        asset = root + "Test_" + cls
        axes = [dict(name=name, min=-1, max=1, smoothing=.125) for name in ("X", "Y")[:dim]]
        coords = [[-1], [1]] if dim == 1 else [[-1, -1], [1, -1], [0, 1]]
        samples = [dict(clip=additive if aim else other, point=v) for v in coords]
        op = dict(op="set_blend_space", axes=axes, samples=samples, skeleton=skeleton)
        created = run("asset_create", asset, **{"class": "/Script/Engine." + cls}, operations=[op], dry_run=False)
        points = coords + [[0]*dim, [.25]*dim]
        space = run("asset_inspect", asset, sample_points=points)["blend_space"]
        assert len(space["weights"]) == len(points) and space["axes"][0]["smoothing"] == .125
        assert all(abs(sum(w.values())-1) < .001 for w in space["weights"]), space
        assert len(space["weights"][-2]) > 1, space
        invalid = [dict(samples[0], clip=args.sequence)] + samples[1:] if aim else samples + [samples[0]]
        failure = run("asset_apply", asset, expected=False, operations=[dict(op, samples=invalid)],
                      expected_revision=created["revision"], dry_run=False)
        assert not failure["saved"]


if __name__ == "__main__":
    main()
