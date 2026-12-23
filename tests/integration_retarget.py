"""Wire empty AnimGraphs in a disposable UE 5.4 project and reload the saved packages."""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client, dispatch_rpc


def exercise(client, asset, retargeter, check_errors):
    def call(tool, error=None, **fields):
        reply = dispatch_rpc(dict(jsonrpc="2.0", method="tools/call", id=1,
                                  params=dict(name="blueprint_" + tool, arguments=fields)), client)
        assert "result" in reply, reply
        text = reply["result"]["content"][0]["text"]
        result = json.loads(text)
        print(asset, tool, result.get("error", "OK"), result.get("logs"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result
            assert not any(d["severity"] == "error" for d in result.get("diagnostics", [])), result
        return result

    def nodes(result):
        return result["blueprint"]["graphs"][0]["nodes"]

    def pin(node, name):
        return next(p for p in node["pins"] if p["name"] == name)

    query = dict(asset=asset, graph="AnimGraph", response_mode="graph")
    before = call("inspect", **query)
    root, = nodes(before)
    assert root["class"].endswith(".AnimGraphNode_Root") and not pin(root, "Result")["links"]
    add = dict(op="add_node", graph="AnimGraph", id="retarget", kind="retarget_pose_from_mesh",
               retargeter=retargeter, x=root["x"] - 400, y=root["y"])
    connect = {"op": "connect", "graph": "AnimGraph", "from": {"node": "retarget", "pin": "Pose"},
               "to": {"node": root["id"], "pin": "Result"}}
    edit = dict(query, expected_revision=before["revision"])
    if check_errors:
        for change, error in [
            (dict(graph="EventGraph"), "animation pose graph"),
            (dict(retargeter=asset), "IK Retargeter asset"),
            (dict(use_attached_parent="true"), "must be a boolean"),
            (dict(use_attached_parent=False), "compilation failed"),
        ]:
            call("apply", error, operations=[dict(add, **change), connect], dry_run=False, **edit)
    else:
        add["use_attached_parent"] = True

    def verify(result, node_id):
        by_id = {node["id"]: node for node in nodes(result)}
        node = by_id[node_id]
        assert node["class"].endswith(".AnimGraphNode_RetargetPoseFromMesh")
        props = node["properties"]
        assert props["Node.bUseAttachedParent"] == "True", props
        assert retargeter + "." + retargeter.split("/")[-1] in props["Node.IKRetargeterAsset"], props
        link, = pin(node, "Pose")["links"]
        assert (link["node"], link["pin"]) == (root["id"], "Result")
        back, = pin(by_id[root["id"]], "Result")["links"]
        assert (back["node"], back["pin"]) == (node_id, "Pose")

    preview = call("apply", operations=[add, connect], dry_run=True, **edit)
    assert not preview["saved"]
    verify(preview, preview["node_ids"]["retarget"])
    assert call("inspect", **query)["revision"] == before["revision"]
    saved = call("apply", operations=[add, connect], dry_run=False, **edit)
    assert saved["saved"] and saved["revision"] != before["revision"]
    reloaded = call("inspect", **query)
    assert reloaded["revision"] == saved["revision"]
    verify(reloaded, saved["node_ids"]["retarget"])
    call("compile", path=asset)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--disposable-project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--pair", nargs=2, action="append", required=True, metavar=("ANIM_BP", "RETARGETER"))
    args = parser.parse_args()
    client = Client(args.disposable_project, args.engine)
    for index, pair in enumerate(args.pair):
        exercise(client, *pair, check_errors=index == 0)
