"""Create a layer interface, its implementation and a linked upper-body layer, then compare both poses in PIE.

Use a disposable project with Mannequin content. No game module is required.
"""
import argparse
import hashlib
import math
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client

MANNEQUIN = "/Game/Characters/Heroes/Mannequin/Meshes/"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine, timeout=600)
    root = "/Game/__UAssetAgentTests/Layers_" + uuid.uuid4().hex + "/"
    skeleton, mesh = MANNEQUIN + "SK_Mannequin", MANNEQUIN + "SKM_Manny"
    failures = []

    def run(action, name, ok=True, **fields):
        result = client.execute(dict(action=action, asset=root + name, **fields))
        print(action, name, result.get("error", "OK"), result["logs"], flush=True)
        if ok:
            assert result["ok"], result.get("diagnostics")
        else:
            assert not result["ok"], "Expected a rejection"
            failures.append(result.get("error"))
        return result

    def file(name):
        return client.project.parent / "Content" / ((root + name)[6:] + ".uasset")

    def link(graph, a, b, pin, source="Pose"):
        return {"op": "connect", "graph": graph, "from": {"node": a, "pin": source}, "to": {"node": b, "pin": pin}}

    def graphs(response):
        return {g["name"]: g["nodes"] for g in response["blueprint"]["graphs"]}

    # Two still poses that differ only in the right upper arm.
    for name, angle in (("Base", 0), ("Raised", 60)):
        q = [0, 0, math.sin(math.radians(angle / 2)), math.cos(math.radians(angle / 2))]
        run("animation_create_sequence", name, skeleton=skeleton, fps=30, duration=1, dry_run=False,
            tracks=[dict(bone="upperarm_r", keys=[dict(frame=0, rotation=q), dict(frame=30, rotation=q)])])

    layer = dict(op="add_layer", name="UpperBody", group="Upper",
                 poses=[dict(name="InPose", parameters=[dict(name="Weight", type=dict(category="float"))])])
    run("create", "ALI_Body", kind="animation_layer_interface", operations=[dict(op="add_function", name="Bad")], ok=False)
    assert not file("ALI_Body").exists()
    run("create", "ALI_Body", kind="animation_layer_interface", operations=[layer], dry_run=False)
    declared = run("inspect", "ALI_Body")
    assert declared["blueprint"]["kind"] == "animation_layer_interface" and "UpperBody" in graphs(declared)
    interface = root + "ALI_Body.ALI_Body_C"

    def implement(name, **extra):
        return run("create", name, kind="animation", parent_class="/Script/Engine.AnimInstance", skeleton=skeleton,
                   operations=[dict(op="implement_interface", interface=interface)], dry_run=False, **extra)

    def node(nodes, kind):
        return next(n for n in nodes if kind in n["class"])["id"]

    # The implementation replaces the incoming pose with the raised arm, through a montage slot.
    made = implement("ABP_Layer")
    nodes = graphs(run("inspect", "ABP_Layer"))["UpperBody"]
    result = node(nodes, "AnimGraphNode_Root")
    run("apply", "ABP_Layer", expected_revision=made["revision"], dry_run=False, operations=[
        dict(op="add_node", graph="UpperBody", kind="sequence_player", id="clip", asset=root + "Raised", x=-600),
        dict(op="add_node", graph="UpperBody", kind="slot", id="slot", slot="DefaultSlot", x=-300),
        link("UpperBody", "clip", "slot", "Source"), link("UpperBody", "slot", result, "Result")])

    # The main graph feeds its base pose through a self layer and the linked interface layer.
    made = implement("ABP_Main")
    opened = graphs(run("inspect", "ABP_Main"))
    passthrough = opened["UpperBody"]
    output = node(opened["AnimGraph"], "AnimGraphNode_Root")
    made = run("apply", "ABP_Main", expected_revision=made["revision"], dry_run=False, operations=[
        dict(op="add_layer", name="Local", result_id="local_out", poses=[dict(name="Source", id="local_in")]),
        link("Local", "local_in", "local_out", "Result"),
        link("UpperBody", node(passthrough, "LinkedInputPose"), node(passthrough, "AnimGraphNode_Root"), "Result")])
    made = run("apply", "ABP_Main", expected_revision=made["revision"], dry_run=False, operations=[
        dict(op="add_node", graph="AnimGraph", kind="sequence_player", id="clip", asset=root + "Base", x=-900),
        dict(op="add_node", graph="AnimGraph", kind="linked_layer", id="local", layer="Local", x=-600),
        dict(op="add_node", graph="AnimGraph", kind="linked_layer", id="upper", layer="UpperBody", x=-300),
        link("AnimGraph", "clip", "local", "Source"), link("AnimGraph", "local", "upper", "InPose"),
        link("AnimGraph", "upper", output, "Result")])
    saved = {n["id"]: n for n in graphs(run("inspect", "ABP_Main"))["AnimGraph"]}
    assert set(made["node_ids"].values()) <= saved.keys()
    assert saved[made["node_ids"]["upper"]]["layer_interface"] == interface
    pins = {p["name"] for p in saved[made["node_ids"]["upper"]]["pins"]}
    assert {"InPose", "Weight", "Pose"} <= pins, pins

    # Invalid wiring and unknown layers leave the file untouched.
    before = hashlib.sha256(file("ABP_Main").read_bytes()).digest()
    bad = [link("AnimGraph", made["node_ids"]["clip"], made["node_ids"]["upper"], "Weight")]
    run("apply", "ABP_Main", expected_revision=made["revision"], dry_run=False, operations=bad, ok=False)
    run("apply", "ABP_Main", expected_revision=made["revision"], dry_run=False, ok=False,
        operations=[dict(op="add_node", graph="AnimGraph", kind="linked_layer", id="x", layer="Missing")])
    assert hashlib.sha256(file("ABP_Main").read_bytes()).digest() == before

    # PIE: linking the implementation changes only the arm.
    def pose(**extra):
        play = run("animation_pie", "ABP_Main", mesh=mesh, steps=10, disposable=True, bones=["lowerarm_r", "lowerarm_l"], **extra)
        return {b: v["component"]["translation"] for b, v in play["samples"][-1]["bones"].items()}
    base, linked = pose(), pose(link_layers=[root + "ABP_Layer"])
    moved = {b: math.dist(base[b], linked[b]) for b in base}
    print("Moved", moved, "Rejections", failures)
    assert moved["lowerarm_r"] > 10 and moved["lowerarm_l"] < .1

    # A variable drives a blend, and a montage plays on top of it.
    made = run("create", "ABP_Blend", kind="animation", parent_class="/Script/Engine.AnimInstance", skeleton=skeleton,
               operations=[dict(op="add_variable", name="Raise", type=dict(category="float"))], dry_run=False)
    output = node(graphs(run("inspect", "ABP_Blend"))["AnimGraph"], "AnimGraphNode_Root")
    run("apply", "ABP_Blend", expected_revision=made["revision"], dry_run=False, operations=[
        dict(op="add_node", graph="AnimGraph", kind="sequence_player", id="a", asset=root + "Base", x=-900),
        dict(op="add_node", graph="AnimGraph", kind="sequence_player", id="b", asset=root + "Raised", x=-900, y=200),
        dict(op="add_node", graph="AnimGraph", kind="get", variable="Raise", id="raise", x=-900, y=400),
        dict(op="add_node", graph="AnimGraph", kind="two_way_blend", id="blend", x=-600),
        dict(op="add_node", graph="AnimGraph", kind="slot", id="slot", slot="DefaultSlot", x=-300),
        link("AnimGraph", "a", "blend", "A"), link("AnimGraph", "b", "blend", "B"),
        link("AnimGraph", "raise", "blend", "Alpha", "Raise"),
        link("AnimGraph", "blend", "slot", "Source"), link("AnimGraph", "slot", output, "Result")])
    run("asset_create", "AM_Raised", dry_run=False, operations=[],
        **{"class": "/Script/Engine.AnimMontage", "montage": {"sequence": root + "Raised"}})

    def arm(**extra):
        play = run("animation_pie", "ABP_Blend", mesh=mesh, steps=16, disposable=True, bones=["lowerarm_r"], **extra)
        return [s["bones"]["lowerarm_r"]["component"]["translation"] for s in play["samples"]]
    driven = arm(variables=[dict(name="Raise", value="0"), dict(name="Raise", value="1", step=8)])
    assert math.dist(driven[0], driven[6]) < .1 and math.dist(driven[6], driven[-1]) > 10
    played = arm(montage=root + "AM_Raised")
    assert math.dist(played[-1], driven[-1]) < .5, (played[-1], driven[-1])


if __name__ == "__main__":
    main()
