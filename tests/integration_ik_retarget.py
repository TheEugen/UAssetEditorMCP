"""Create IK assets and bake a Manny clip to the UE4 skeleton in a disposable Lyra project."""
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
    client = Client(args.project, args.engine, timeout=180)
    root = "/Game/__UAssetAgentTests/RT_" + uuid.uuid4().hex
    base = "/Game/Characters/Heroes/Mannequin"
    src = base + "/Meshes/SKM_Manny"
    dst = base + "_UE4/Meshes/SK_Mannequin"
    rig, rtg, clip = [root + "/" + name for name in ("IK", "RTG", "Bake")]

    def call(action, asset, expected=True, **fields):
        result = client.execute(dict(action=action, asset=asset, **fields))
        print(action, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"] == expected
        return result

    r = call("animation_ik_create", rig, kind="rig", dry_run=False, operations=[
        dict(op="mesh", mesh=src), dict(op="root", bone="pelvis"),
        dict(op="goal", name="Grip", bone="hand_l")])
    call("animation_ik_apply", rig, expected_revision=r["revision"], dry_run=False, operations=[
        dict(op="chain", name="LeftArm", start="upperarm_l", end="hand_l", goal="Grip")])
    assert call("animation_ik_inspect", rig)["result"]["chains"]["LeftArm"]["goal"] == "Grip"
    call("animation_ik_create", rtg, kind="retargeter", dry_run=False, operations=[
        dict(op="rig", side="source", asset=rig),
        dict(op="rig", side="target", asset=base + "_UE4/Meshes/IK_UE4_Mannequin"),
        dict(op="map", source="LeftArm", target="LeftArm"),
        dict(op="pose", side="target", create=True, name="TestPose", root_offset=[0, 0, 1])])
    data = call("animation_ik_inspect", rtg)["result"]
    assert data["mapping"]["LeftArm"] == "LeftArm" and data["target"]["pose"] == "TestPose"
    options = dict(asset=base + "_UE4/Meshes/RTG_UE5Manny_UE4Manny", source_mesh=src, target_mesh=dst)
    failed = call("animation_derive_sequence", clip, expected=False, source=args.sequence, dry_run=False,
                  retarget=dict(options, required_chains=["MissingChain"]))
    assert "Missing mapped chains" in failed["error"] and not failed["saved"]
    call("animation_derive_sequence", clip, source=args.sequence, dry_run=False,
         retarget=dict(options, required_chains=["LeftArm"]))
    assert call("animation_inspect_skeleton", clip)["result"]["skeleton"].endswith("SK_Mannequin_Skeleton")
    results = []
    for path in (args.sequence, clip):
        result = call("animation_validate", path, feet=["foot_l", "foot_r"])["result"]
        results.append(result)
        print(path, result["foot_drift_cm"], result["duration"], result["root_displacement_cm"])
    assert abs(results[0]["duration"] - results[1]["duration"]) < .0001


if __name__ == "__main__":
    main()
