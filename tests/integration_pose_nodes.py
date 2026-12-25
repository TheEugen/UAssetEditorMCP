"""Wire a saved player, pose cache and montage slot to the result of a disposable AnimGraph."""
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
    parser.add_argument("--skeleton", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    asset = "/Game/__UAssetAgentTests/ABP_Players_" + uuid.uuid4().hex

    def run(action, **fields):
        result = client.execute(dict(action=action, asset=asset, response_mode="graph", graph="AnimGraph", **fields))
        print(action, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"], result.get("diagnostics")
        return result

    bp = run("create", kind="animation", parent_class="/Script/Engine.AnimInstance",
             skeleton=args.skeleton, operations=[], dry_run=False)
    root = bp["blueprint"]["graphs"][0]["nodes"][0]["id"]

    def link(a, b, pin):
        return {"op": "connect", "from": {"node": a, "pin": "Pose"}, "to": {"node": b, "pin": pin}}

    ops = [dict(op="add_node", kind="sequence_player", id="clip", asset=args.sequence, x=-700),
           dict(op="add_node", kind="save_cached_pose", id="save", cache="Body", x=-400),
           dict(op="add_node", kind="use_cached_pose", id="use", cache="Body", x=-700, y=300),
           dict(op="add_node", kind="slot", id="slot", slot="DefaultSlot", x=-400, y=300),
           link("clip", "save", "Pose"), link("use", "slot", "Source"), link("slot", root, "Result")]
    result = run("apply", operations=[dict(op, graph="AnimGraph") for op in ops],
                 expected_revision=bp["revision"], dry_run=False)
    nodes = run("inspect")["blueprint"]["graphs"][0]["nodes"]
    assert set(result["node_ids"].values()) <= {n["id"] for n in nodes}
    assert args.sequence in str(nodes)

    asset += "_Machine"
    bp = run("create", kind="animation", parent_class="/Script/Engine.AnimInstance",
             skeleton=args.skeleton, operations=[dict(op="add_variable", name="Speed", type=dict(category="double"))],
             dry_run=False)
    root = bp["blueprint"]["graphs"][0]["nodes"][0]["id"]
    ops = [dict(op="add_node", kind="state_machine", id="machine", name="Locomotion", x=-600),
           dict(op="add_node", kind="slot", id="slot", slot="DefaultSlot", x=-300),
           link("machine", "slot", "Source"), link("slot", root, "Result")]
    for i, state in enumerate(["Idle", "Jog"]):
        ops.extend([dict(op="add_state", machine="machine", name=state, id=state, result_id=state+"Out", x=300*i),
                    dict(op="add_node", graph=state, kind="sequence_player", id=state+"Clip", asset=args.sequence, x=-300),
                    dict(link(state+"Clip", state+"Out", "Result"), graph=state)])
    rule = "StartJog"
    ops.extend([dict(op="add_transition", machine="machine", id="transition", name=rule, result_id="rule",
                     from_state="Idle", to_state="Jog", blend_seconds=.125),
                dict(op="add_node", graph=rule, kind="get", variable="Speed", id="speed", x=-600),
                dict(op="add_node", graph=rule, kind="call", function="Greater_DoubleDouble", id="compare",
                     x=-300, **{"class": "/Script/Engine.KismetMathLibrary"}),
                {"op": "connect", "graph": rule, "from": {"node": "speed", "pin": "Speed"},
                 "to": {"node": "compare", "pin": "A"}},
                {"op": "connect", "graph": rule, "from": {"node": "compare", "pin": "ReturnValue"},
                 "to": {"node": "rule", "pin": "bCanEnterTransition"}}])
    result = run("apply", operations=[{"graph": "AnimGraph", **op} for op in ops],
                 expected_revision=bp["revision"], dry_run=False)
    full = client.execute(dict(action="inspect", asset=asset))
    graphs = {g["name"]: g["nodes"] for g in full["blueprint"]["graphs"]}
    assert "Speed" in str(graphs[rule]) and "Greater_DoubleDouble" in str(graphs[rule])
    assert any(n.get("blend_seconds") == .125 for n in graphs["Locomotion"])
    assert result["node_ids"]["compare"] in str(graphs[rule])


if __name__ == "__main__":
    main()
