"""Create and edit master materials in a disposable UE 5.4.4 project. Uses engine textures only."""
import argparse
import hashlib
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Materials_" + uuid.uuid4().hex
    material = root + "/M_Test"
    path = (client.project.parent / "Content" / material.removeprefix("/Game/")).with_suffix(".uasset")

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), result.get("shader_errors"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in str(result), result
        else:
            assert result["ok"], result
        return result

    def snapshot(result):
        return {n["id"]: n for n in result["nodes"]}

    normal = "/Engine/EngineMaterials/DefaultNormal"
    graph = dict(asset=material, blend_mode="translucent", translucency_lighting="surface", nodes=[
        dict(id="UV", type="texture_coordinate", tiling=[4, 4]),
        dict(id="Bump", type="texture_sample", texture=normal, uv="UV", sampler_source="wrap_world_group_settings"),
        dict(id="Color", type="constant", value=[.2, .4, .6]),
        dict(id="Gloss", type="scalar", value=.3),
        dict(id="Rough", type="subtract", a=1, b="Gloss"),
        dict(id="World", type="world_position"), dict(id="Eye", type="camera_position"), dict(id="Up", type="vertex_normal"),
        dict(id="Far", type="distance", a="World", b="Eye"),
        dict(id="Near", type="divide", a="Far", b=1000),
        dict(id="Fade", type="saturate", input="Near"),
        dict(id="Code", type="custom", code="Extra = N * F; return min(F, 0.9);", output_type="float1", outputs={"Extra": "float3"},
             inputs={"F": "Fade", "N": "Up"})],
        outputs=dict(base_color="Color", normal="Bump", roughness="Rough", opacity="Code", emissive="Code.Extra"))
    request("material_create", "inactive material output", **dict(graph, translucency_lighting="volumetric_non_directional"), dry_run=False)
    preview = request("material_create", **graph)
    assert not path.exists()
    made = request("material_create", **graph, dry_run=False)
    assert made["pixel_instructions"] > 0 and made["samplers"] >= 0, made
    print("instructions", made["pixel_instructions"], made["vertex_instructions"], "samplers", made["samplers"])
    before = request("material_inspect", asset=material)
    assert before["nodes"] == made["nodes"] and before["outputs"] == made["outputs"] and preview["outputs"] == made["outputs"]
    nodes = snapshot(before)
    assert nodes["Node_Code"]["code"].startswith("Extra") and nodes["Node_Code"]["outputs"] == {"Extra": "float3"}
    assert nodes["Node_Bump"]["sampler_type"] == "normal" and nodes["Node_Bump"]["sampler_source"] == "wrap_world_group_settings"
    assert nodes["Node_Color"]["value"] == [0.2, 0.4, 0.6] or abs(nodes["Node_Color"]["value"][0] - .2) < 1e-6
    assert nodes["Node_Rough"]["properties"]["ConstA"].startswith("1.0")
    base = dict(asset=material, expected_revision=before["revision"], dry_run=False)

    broken = [dict(op="set_node", node="Node_Code", code="return F +* 2;")]
    failed = request("material_apply", "compilation failed", **base, operations=broken)
    assert failed["shader_errors"]
    for error, op in (("Unknown or forward", dict(op="delete_node", node="Missing")),
                      ("has no input", dict(op="connect", node="Node_Rough", input="Gamma", **{"from": "Node_Gloss"})),
                      ("Connection loop", dict(op="connect", node="Node_Near", input="a", **{"from": "Node_Fade"})),
                      ("still connected", dict(op="set_node", node="Node_Code", outputs={})),
                      ("Unsupported master", dict(op="set_parent", parent=material)),
                      ("Unknown node field", dict(op="set_node", node="Node_Gloss", valeu=1))):
        request("material_apply", error, **base, operations=[op])
    assert hashlib.sha1(path.read_bytes()).hexdigest() == before["revision"]

    edit = [dict(op="add_node", id="Tint", type="vector", value=[1, 0, 0, 1]),
            dict(op="add_node", id="Mix", type="lerp", a="Color", b="Tint", alpha="Fade"),
            dict(op="connect_output", output="base_color", **{"from": "Mix"}),
            dict(op="set_node", node="Node_Gloss", value=.5),
            dict(op="disconnect_output", output="normal"),
            dict(op="delete_node", node="Node_Bump"),
            dict(op="set_material", two_sided=True, usage=dict(niagara_sprites=True))]
    edit[1].update(a="Node_Color", alpha="Node_Fade")
    changed = request("material_apply", **base, operations=edit)
    assert changed["saved"] and changed["backups"], changed
    after = request("material_inspect", asset=material)
    now = snapshot(after)
    assert set(now) == set(nodes) - {"Node_Bump"} | {"Node_Tint", "Node_Mix"}
    for key in set(nodes) - {"Node_Bump", "Node_Gloss"}:
        assert now[key] == nodes[key], (key, now[key], nodes[key])
    assert now["Node_Gloss"]["value"] == .5 and "normal" not in after["outputs"]
    assert after["two_sided"] and after["usage"]["niagara_sprites"] and after["outputs"]["base_color"]["node"] == "Node_Mix"
    request("material_apply", "Revision conflict", **base, operations=edit)

    rebuilt = request("material_apply", asset=material, expected_revision=after["revision"], dry_run=False, operations=[
        dict(op="clear_graph"), dict(op="set_material", domain="ui"),
        dict(op="add_node", id="Color", type="constant", value=[1, 0, 0]),
        dict(op="connect_output", output="emissive", **{"from": "Color"})])
    final = request("material_inspect", asset=material)
    assert len(final["nodes"]) == 1 and final["domain"] == "ui" and final["outputs"] == rebuilt["outputs"]
    print("PASS")


if __name__ == "__main__":
    main()
