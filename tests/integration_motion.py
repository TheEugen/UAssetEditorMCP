"""Motion and two-camera round trip in a disposable UE 5.4.4 project."""
import argparse
import hashlib
import math
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client, dispatch_rpc


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--playback", action="store_true", help="Exercise offscreen Sequencer and PIE")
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
    query = dict(frames=[19, 20, 25, 30, 31], bones=["hand_r", "upperarm_r", "Root"],
                 actor=dict(translation=[100, 0, 0], rotation=[0, 0, 1, 0]))
    before = run("animation_preview", **query)["result"]["poses"]
    assert abs(before[1]["bones"]["Root"]["world"]["translation"][0] - 80) < .01
    edits = [dict(op="range", bone="hand_r", keys=[
        dict(frame=20, rotation=[0, 0, 0, 1]), dict(frame=30, rotation=[0, 0, .6, .8])])]
    preview = run("animation_set_bone_keys", expected_revision=clip["revision"], edits=edits)
    assert preview["dry_run"] and revision() == clip["revision"]
    clip = run("animation_set_bone_keys", expected_revision=clip["revision"], dry_run=False, edits=edits)
    after = run("animation_preview", **query)["result"]["poses"]
    for a, b in zip(before, after):
        for bone in query["bones"]:
            for channel, values in a["bones"][bone]["local"].items():
                if bone == "hand_r" and channel == "rotation" and 20 <= a["frame"] <= 30:
                    continue
                assert math.dist(values, b["bones"][bone]["local"][channel]) < 1e-4, (a, b)
    assert abs(after[2]["bones"]["hand_r"]["local"]["rotation"][2] - math.sqrt(.1)) < .001
    report = run("animation_validate", bones=["Root"], thresholds={"loop_cm": 1}, contacts=[
        dict(kind="plant", bone="foot_l", support=root_keys), dict(kind="plant", bone="foot_l"),
        dict(kind="grip", bone="hand_r", target=dict(translation=[1000, 0, 0]))])["result"]
    assert report["peaks"]["foot_l.slide.0"] < .01
    assert {issue["check"] for issue in report["findings"]} == {"slide", "missed_grip", "loop_position"}, report
    media = dispatch_rpc(dict(jsonrpc="2.0", id=1, method="tools/call", params=dict(
        name="animation_capture_frames", arguments=dict(asset=asset, frames=[25], inline=True))), client)["result"]
    assert media["content"][-1]["type"] == "image", media
    assert revision() == clip["revision"]
    run("animation_set_bone_keys", expected_revision=clip["revision"], dry_run=False,
        tracks=[dict(bone="Root", keys=root_keys[:1])])
    fixed = run("animation_validate", feet=["foot_l"])["result"]
    assert fixed["foot_drift_cm"]["foot_l"] < 0.05 and "upperarm_r" in fixed["tracks"]
    created = run("sequence_create", scene, fps=30, end=46, dry_run=False, operations=[
        dict(op="character", binding="Hero", mesh=mesh), dict(op="clip", binding="Hero", clip=asset),
        dict(op="camera", binding="Wide", focal_length=35), dict(op="camera", binding="Close"),
        dict(op="transform", binding="Wide", keys=[dict(frame=0, translation=[0, -200, 110]),
                                                   dict(frame=45, translation=[0, -350, 80])]),
        dict(op="cut", binding="Wide", start=0, end=20), dict(op="cut", binding="Close", start=20, end=46)])
    reopened = run("sequence_inspect", scene, frames=[19, 20])["result"]
    assert reopened["active_camera"] == {"19": "Wide", "20": "Close"}
    assert asset in str(reopened["bindings"]) and "-350" in str(reopened["bindings"])
    if args.playback:
        original = revision()
        operations = [
            dict(op="character", binding="Partner", mesh=mesh), dict(op="clip", binding="Partner", clip=asset),
            dict(op="transform", binding="Partner", keys=[dict(frame=0, translation=[90, 0, 0])]),
            dict(op="transform", binding="Wide", section=0, keys=[
                dict(frame=f, translation=[45, -700, 90], rotation=[0, 0, 90]) for f in (0, 45)]),
            dict(op="transform", binding="Close", keys=[
                dict(frame=0, translation=[0, -550, 90], rotation=[0, 0, 90])])]
        preview = run("sequence_preview", scene, operations=operations, capture=True, frames=[0, 12, 24],
                      bones=["Root", "hand_r"])["result"]
        rows = preview["samples"]
        assert [row["camera"] for row in rows] == ["Wide", "Wide", "Close"]
        assert all("Partner" in row["actors"] for row in rows)
        assert len({str(row["actors"]["Hero"]["bones"]["hand_r"]) for row in rows}) == 3
        assert len({Path(p).read_bytes() for p in preview["images"]}) == 4
        assert run("sequence_inspect", scene)["revision"] == created["revision"]
        play = run("animation_pie", mesh=mesh, disposable=True, steps=35,
                   prop=dict(bone="hand_r", location=[-65, -34, 131]))
        assert play["stopped"] and [row["step"] for row in play["samples"]] == list(range(36)) and not play["saved"]
        assert any(math.hypot(*row["velocity_cm_s"]) > .01 for row in play["samples"])
        assert revision() == original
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

        # World-space reach on a moved, turned character, then IK to FK and back.
        hand = dict(bone="hand_l", offset=dict(rotation=[-2**-.5, 0, 0, 2**-.5]))
        goal = [50, 82, 117]
        switched = run("sequence_preview", rig_scene, bones=["hand_l"], frames=[0, 12, 17, 18], operations=[
            dict(op="transform", binding="Hero", keys=[dict(frame=0, translation=[100, 100, 10], rotation=[0, 0, 180])]),
            dict(op="control_keys", binding="Hero", rig=rig, keys=[
                dict(control="hand_l_ik_ctrl", space="world", frame=12, value=dict(translation=goal)),
                dict(control="arm_l_fk_ik_switch", frame=12, value=False, match=[
                    dict(control="upperarm_l_fk_ctrl", bone="upperarm_l"),
                    dict(control="lowerarm_l_fk_ctrl", bone="lowerarm_l"),
                    dict(hand, control="hand_l_fk_ctrl")]),
                dict(control="arm_l_fk_ik_switch", frame=18, value=True, match=[dict(hand, control="hand_l_ik_ctrl")])])],
            controls=dict(Hero=["arm_l_fk_ik_switch"]))["result"]["samples"]
        heroes = [row["actors"]["Hero"] for row in switched]
        assert [h["controls"]["arm_l_fk_ik_switch"]["value"] for h in heroes] == [True, False, False, True]
        wrists = [h["bones"]["hand_l"] for h in heroes]
        for wrist in wrists[1:]:
            assert math.dist(wrist["translation"], goal) < .01, wrists
            dot = abs(sum(a * b for a, b in zip(wrist["rotation"], wrists[0]["rotation"])))
            assert dot > 1 - 1e-6, wrists


if __name__ == "__main__":
    main()
