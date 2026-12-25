"""Lock both hands to the grip sockets of a turning wheel, and match poles and visemes on a Control Rig.

Use a disposable project with Mannequin content and Control Rig.
"""
import argparse
import math
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client

MANNEQUIN = "/Game/Characters/Heroes/Mannequin/"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--source", help="Trusted static mesh FBX inside the project's import folder, for the hands part")
    parser.add_argument("--part", choices=("hands", "rig", "all"), default="all")
    args = parser.parse_args()
    client = Client(args.project, args.engine, timeout=600)
    root = "/Game/__UAssetAgentTests/Links_" + uuid.uuid4().hex + "/"
    mesh = MANNEQUIN + "Meshes/SKM_Manny"

    def run(action, name, ok=True, **fields):
        result = client.execute(dict(action=action, asset=root + name, **fields))
        print(action, name, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"] == ok
        return result

    if args.part in ("hands", "all"):
        imported = client.execute(dict(action="import_static_mesh", source=args.source, destination=root[:-1], dry_run=False))
        assert imported["ok"], imported
        name = imported["meshes"][0]["package"][len(root):]
        wheel = run("asset_inspect", name)
        run("asset_apply", name, expected_revision=wheel["revision"], dry_run=False, operations=[
            dict(op="set_socket", name="Grip_L", location=[20, 0, 0]), dict(op="set_socket", name="Grip_R", location=[-20, 0, 0])])
        # Roll 90 stands the wheel up in front of the chest. Pitch then turns it by 40 degrees.
        run("sequence_create", "Helm", fps=30, end=31, dry_run=False, operations=[
            dict(op="prop", binding="Wheel", mesh=root + name),
            dict(op="transform", binding="Wheel", keys=[
                dict(frame=0, translation=[0, 34, 120], rotation=[90, 0, 0], scale=[1, 1, .5]),
                dict(frame=30, rotation=[90, 40, 0])])])
        clip = run("animation_create_sequence", "Steer", skeleton=MANNEQUIN + "Meshes/SK_Mannequin", fps=30, duration=1,
                   dry_run=False, tracks=[dict(bone="root", keys=[dict(frame=0, translation=[0, 0, 0])])])

        def grip(socket):
            return dict(follow=dict(sequence=root + "Helm", binding="Wheel", socket=socket))

        deck = [dict(frame=0, translation=[0, 0, 0]), dict(frame=30, translation=[4, 0, 2])]
        edits = [dict(op="ik", bone="hand_l", start=0, end=30, target=grip("Grip_L")),
                 dict(op="ik", bone="hand_r", start=0, end=24, release=8, target=grip("Grip_R")),
                 dict(op="ik", bone="foot_l", start=0, end=30, support=deck), dict(op="ik", bone="foot_r", start=0, end=30, support=deck)]
        run("animation_set_bone_keys", "Steer", ok=False, expected_revision=clip["revision"], dry_run=False,
            edits=[dict(edits[0], target=grip("Missing"))])
        saved = run("animation_set_bone_keys", "Steer", expected_revision=clip["revision"], dry_run=False, edits=edits)
        reports = {c["bone"]: c for c in saved["result"]["constraints"]}
        print({b: r["max_error_cm"] for b, r in reports.items()})
        assert max(r["max_error_cm"] for b, r in reports.items() if b != "hand_r") < .1
        assert max(reports["hand_r"]["residual_cm"][:16]) < .1
        contacts = [dict(kind="grip", bone="hand_l", target=grip("Grip_L"), tolerance_cm=.2),
                    dict(kind="grip", bone="hand_r", end=16, target=grip("Grip_R"), tolerance_cm=.2),
                    dict(kind="plant", bone="foot_l", support=deck, tolerance_cm=.2), dict(kind="plant", bone="foot_r", support=deck, tolerance_cm=.2)]
        check = run("animation_validate", "Steer", bones=["hand_r"], contacts=contacts, thresholds=dict(speed_cm_s=400))["result"]
        print(check["findings"], check["peaks"])
        assert not check["findings"]
        swapped = run("animation_validate", "Steer", contacts=[dict(contacts[0], target=grip("Grip_R"))])["result"]["findings"]
        assert swapped and swapped[0]["check"] == "missed_grip"

    if args.part in ("rig", "all"):
        rig = MANNEQUIN + "Rig/CR_Mannequin_Body"
        limb = ["upperarm_l", "lowerarm_l", "hand_l"]
        turn = dict(rotation=[-2**-.5, 0, 0, 2**-.5])
        keys = [dict(control="arm_l_fk_ik_switch", frame=0, value=False),
                dict(control="lowerarm_l_fk_ctrl", frame=0, value=dict(rotation=[0, 0, 0])),
                dict(control="lowerarm_l_fk_ctrl", frame=10, value=dict(rotation=[0, 0, 50])),
                dict(control="arm_l_fk_ik_switch", frame=18, value=True, match=[
                    dict(control="hand_l_ik_ctrl", bone="hand_l", offset=turn),
                    dict(control="arm_l_pv_ik_ctrl", pole=limb, distance=45)])]
        run("sequence_create", "Rig", fps=30, end=31, dry_run=False, operations=[
            dict(op="character", binding="Hero", mesh=mesh), dict(op="control_keys", binding="Hero", rig=rig, keys=keys)])
        samples = run("sequence_preview", "Rig", frames=[0, 17, 18], bones=limb)["result"]["samples"]
        rows = [s["actors"]["Hero"]["bones"] for s in samples]
        bent = math.dist(rows[0]["hand_l"]["translation"], rows[1]["hand_l"]["translation"])
        jumps = {b: math.dist(rows[1][b]["translation"], rows[2][b]["translation"]) for b in limb}
        print("Bend", bent, "Jump", jumps)
        assert bent > 5 and max(jumps.values()) < .5

        visemes = dict(op="face_keys", binding="Hero", rig=rig,
                       mapping={"AH": dict(control="head_ctrl", channel="rotation", axis="Z", scale=40),
                                "OO": dict(control="chest_ctrl", channel="rotation", axis="Z", scale=30)},
                       keys=[dict(frame=0, values={}), dict(frame=6, values=dict(AH=1)), dict(frame=12, values=dict(OO=.5))])
        spoken = run("sequence_preview", "Rig", frames=[0, 6, 12], operations=[visemes], bones=["head", "spine_05"],
                     controls=dict(Hero=["head_ctrl", "chest_ctrl"]))["result"]["samples"]
        curls = [s["actors"]["Hero"]["controls"] for s in spoken]
        print([{n: c["local"]["rotation"] for n, c in row.items()} for row in curls])
        def moved(i, name):
            return math.dist(curls[0][name]["local"]["rotation"], curls[i][name]["local"]["rotation"])
        assert moved(1, "head_ctrl") > .1 and moved(1, "chest_ctrl") < 1e-3
        assert moved(2, "head_ctrl") < 1e-3 and moved(2, "chest_ctrl") > .05
        run("sequence_preview", "Rig", ok=False, frames=[0], operations=[dict(visemes, keys=[dict(frame=0, values=dict(EE=1))])])


if __name__ == "__main__":
    main()
