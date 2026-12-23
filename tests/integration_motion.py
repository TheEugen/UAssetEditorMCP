"""Protocol 36 motion and two-camera round trip in a disposable UE 5.4.4 project."""
import argparse
import hashlib
import math
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--lyra-rig", action="store_true", help="Also test Lyra Manny in a disposable project with the mesh and rig")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Motion_" + uuid.uuid4().hex
    asset, scene = root + "/Slash", root + "/Cameras"
    mesh = "/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP"
    skeleton = mesh + "_Skeleton"

    def run(action, target=asset, expect=True, **fields):
        result = client.execute(dict(action=action, asset=target, **fields))
        print(action, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"] == expect, result
        return result

    def revision():
        filename = client.project.parent / "Content" / (asset[6:] + ".uasset")
        return hashlib.sha1(filename.read_bytes()).hexdigest()

    bones = run("animation_inspect_skeleton", skeleton)["result"]["bones"]
    assert bones[0]["name"] == "Root" and bones[0]["parent"] == -1
    assert any(b["name"] == "hand_r" and b["parent"] >= 0 for b in bones)
    root_keys = [dict(frame=0, translation=[0, 0, 0]), dict(frame=45, translation=[45, 0, 0])]
    keys = [dict(frame=f, rotation=q) for f, q in [
        (0, [0, 0, 0, 1]), (12, [0, 0, -0.6, 0.8]), (24, [0, 0, 0.8, 0.6]), (45, [0, 0, 0, 1])]]
    clip = run("animation_create_sequence", fps=30, duration=1.5, skeleton=skeleton, dry_run=False,
               tracks=[dict(bone="Root", keys=root_keys), dict(bone="upperarm_r", keys=keys)])
    assert clip["saved"] and revision() == clip["revision"]
    check = run("animation_validate", feet=["foot_l"], frames=[0, 15, 45])["result"]
    assert abs(check["foot_drift_cm"]["foot_l"] - 45) < 0.1
    assert abs(check["poses"][1]["bones"]["Root"]["local"]["translation"][0] - 15) < .001
    captures = run("animation_capture_frames", frames=[0, 12, 24, 45])["result"]
    assert len({Path(p).read_bytes() for p in captures["images"]}) == 4
    rendered = run("animation_capture_frames", frames=[0, 12, 24, 45], mesh=mesh)["result"]
    images = [Path(p).read_bytes() for p in rendered["images"]]
    assert all(image.startswith(b"\x89PNG") for image in images) and len(set(images)) == 4
    failed = run("animation_set_bone_keys", expect=False, expected_revision=clip["revision"],
                 tracks=[dict(bone="Bogus", keys=keys)], dry_run=False)
    assert not failed["saved"] and revision() == clip["revision"]
    run("animation_set_bone_keys", expected_revision=clip["revision"], dry_run=False,
        tracks=[dict(bone="Root", keys=root_keys[:1])])
    fixed = run("animation_validate", feet=["foot_l"])["result"]
    assert fixed["foot_drift_cm"]["foot_l"] < 0.05 and "upperarm_r" in fixed["tracks"]
    run("sequence_create", scene, fps=30, end=46, dry_run=False, operations=[
        dict(op="character", binding="Hero", mesh=mesh), dict(op="clip", binding="Hero", clip=asset),
        dict(op="camera", binding="Wide", focal_length=35), dict(op="camera", binding="Close"),
        dict(op="transform", binding="Wide", keys=[dict(frame=0, translation=[0, -200, 110]),
                                                   dict(frame=45, translation=[0, -350, 80])]),
        dict(op="cut", binding="Wide", start=0, end=20), dict(op="cut", binding="Close", start=20, end=46)])
    reopened = run("sequence_inspect", scene, frames=[19, 20])["result"]
    assert reopened["active_camera"] == {"19": "Wide", "20": "Close"}
    assert asset in str(reopened["bindings"]) and "-350" in str(reopened["bindings"])
    if args.lyra_rig:
        base = "/Game/Characters/Heroes/Mannequin/"
        rig = base + "Rig/CR_Mannequin_Body"
        rig_scene, baked = root + "/RigSequence", root + "/Baked"
        controls = run("animation_inspect_controls", rig)["result"]["controls"]
        assert any(c["name"] == "hand_l_ik_ctrl" for c in controls)
        run("sequence_create", rig_scene, fps=30, end=46, dry_run=False, operations=[
            dict(op="character", binding="Hero", mesh=base + "Meshes/SKM_Manny"),
            dict(op="control_keys", binding="Hero", rig=rig, keys=[
                dict(control="arm_l_fk_ik_switch", frame=0, value=True),
                dict(control="hand_l_ik_ctrl", frame=0, value=dict(translation=[1, 1, 1])),
                dict(control="hand_l_ik_ctrl", frame=25, value=dict(translation=[0, 0, 20])),
                dict(control="foot_l_ik_ctrl", frame=0, value=dict(translation=[0, 0, 0]))])])
        run("animation_bake_control_rig", baked, sequence=rig_scene, binding="Hero",
            skeleton=base + "Meshes/SK_Mannequin", dry_run=False)
        poses = run("animation_preview", baked, bones=["hand_l", "foot_l"], frames=[0, 25])["result"]["poses"]
        def travel(bone):
            return math.dist(*(pose["bones"][bone]["component"]["translation"] for pose in poses))

        assert travel("hand_l") > 5 and travel("foot_l") < 0.05


if __name__ == "__main__":
    main()
