"""Exercise character asset authoring in a disposable Win64 UE 5.4.4 project."""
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
    parser.add_argument("--source", required=True, type=Path, help="Skinned FBX with material slots and bones large enough for physics")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Character_" + uuid.uuid4().hex

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), result.get("logs"), flush=True)
        assert result["protocol_version"] >= 37
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result
        return result

    def file(package):
        return (client.project.parent / "Content" / package.removeprefix("/Game/")).with_suffix(".uasset")

    mesh = root + "/SK_Test"
    skeleton, physics = mesh + "_Skeleton", mesh + "_PhysicsAsset"
    source = str(args.source.resolve())
    action = "import_skeletal_mesh"
    fields = dict(asset=mesh, source=source, create_physics_asset=True)
    preview = request(action, **fields)
    assert preview["skeleton"] == skeleton and preview["physics_asset"] == physics
    assert preview["bones"] and preview["physics_bodies"] and preview["triangles"] and preview["material_slots"]
    assert not any(file(p).exists() for p in (mesh, skeleton, physics))
    saved = request(action, **fields, source_sha256=preview["source_sha256"], dry_run=False)
    assert saved["saved"]
    inspected = request("asset_inspect", asset=mesh)
    for key in ("bones", "triangles", "skeleton", "physics_asset", "physics_bodies", "material_slots", "revision"):
        assert inspected[key] == saved[key], (key, inspected[key], saved[key])
    original = file(skeleton).read_bytes()
    other = root + "/SK_Other"
    request(action, "Revision conflict", asset=mesh, source=source, replace=True, expected_revision="0" * 40, dry_run=False)
    request(action, "Expected an existing skeleton", asset=other, source=source, skeleton=mesh, dry_run=False)
    assert not file(other).exists()
    request(action, asset=other, source=source, skeleton=skeleton, dry_run=False)
    reused = request("asset_inspect", asset=other)
    assert reused["skeleton"] == skeleton and reused["physics_asset"] is None
    assert not file(other + "_Skeleton").exists() and original == file(skeleton).read_bytes()
    assert hashlib.sha1(file(mesh).read_bytes()).hexdigest() == saved["revision"]

    material = root + "/M_Test"
    graph = dict(asset=material, two_sided=True, blend_mode="masked", nodes=[
        dict(id="Albedo", type="texture", texture="/Engine/EngineResources/WhiteSquareTexture"),
        dict(id="Tint", type="vector", value=[.1, .4, .7, 1]),
        dict(id="Color", type="multiply", a="Albedo", b="Tint"),
        dict(id="UseTint", type="static_switch", a="Color", b="Albedo", value=True),
        dict(id="Gloss", type="scalar", value=.3),
        dict(id="Rough", type="one_minus", input="Gloss"),
    ], outputs=dict(base_color="UseTint", roughness="Rough", metallic="Albedo.b", opacity_mask="Albedo.a"))
    request("material_create", "inactive material output", **dict(graph, blend_mode="opaque"), dry_run=False)
    preview = request("material_create", **graph)
    assert not file(material).exists() and preview["shader_errors"] == []
    master = request("material_create", **graph, dry_run=False)
    assert master["saved"] and master["shader_errors"] == []
    actual = request("material_inspect", asset=material)
    for key in ("nodes", "outputs", "two_sided", "blend_mode", "skeletal_mesh", "revision"):
        assert actual[key] == master[key], (key, actual[key], master[key])
    assert len(actual["nodes"]) == len(graph["nodes"]) and actual["skeletal_mesh"]
    assert actual["outputs"]["metallic"] == dict(node="Node_Albedo", output_index=3)
    assert actual["outputs"]["opacity_mask"]["output_index"] == 4
    request("material_create", "already exists", **graph, dry_run=False)
    assert hashlib.sha1(file(material).read_bytes()).hexdigest() == master["revision"]

    def assign(slot, target=material, error=None, dry_run=True):
        return request("asset_apply", error, asset=mesh, expected_revision=saved["revision"], dry_run=dry_run,
                       operations=[dict(op="set_material_slot", slot=slot, material=target)])

    slots = saved["material_slots"]
    expected = [dict(slots[0], material=material), *slots[1:]]
    assign(len(slots), error="existing slot", dry_run=False)
    assign(0, skeleton, error="Not a material", dry_run=False)
    proposed = assign(slots[0]["name"])
    assert not proposed["saved"] and proposed["material_slots"] == expected
    assert hashlib.sha1(file(mesh).read_bytes()).hexdigest() == saved["revision"]
    changed = assign(0, dry_run=False)
    assert changed["saved"] and changed["revision"] != saved["revision"]
    assert hashlib.sha1(Path(changed["backups"][mesh]).read_bytes()).hexdigest() == saved["revision"]
    assign(0, error="Revision conflict", dry_run=False)
    reopened = request("asset_inspect", asset=mesh)
    assert reopened["material_slots"] == expected
    for key in ("bones", "triangles", "skeleton", "physics_asset", "physics_bodies"):
        assert reopened[key] == saved[key]
    request(action, asset=mesh, source=source, replace=True, expected_revision=changed["revision"], dry_run=False)
    reimported = request("asset_inspect", asset=mesh)
    assert reimported["material_slots"] == expected and reimported["physics_asset"] == physics
    assert reimported["skeleton"] == skeleton and original == file(skeleton).read_bytes()


if __name__ == "__main__":
    main()
