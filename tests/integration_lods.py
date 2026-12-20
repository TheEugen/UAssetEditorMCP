"""Verify KAN-192 authored LODs and KAN-190 fallback in a disposable UE project."""
import argparse
import hashlib
import shutil
import sys
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--deliveries", type=Path, default=Path("F:/pp-blender-agentic"))
    parser.add_argument("--copied-palm", action="store_true",
                        help="Use the existing palm in a disposable copy instead of creating a test mesh")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    if args.copied_palm and client.project.name != "HostProject.uproject":
        parser.error("--copied-palm requires the disposable HostProject.uproject")
    name = "SM_PritchardiaPacifica_01"
    root = "/Game/__UAssetAgentTests/Lods_" + uuid.uuid4().hex
    destination = "/Game/Polynesien/World/Flora/Palms/Mesh" if args.copied_palm else root
    package = destination + "/" + name
    filename = client.project.parent / "Content" / (package.removeprefix("/Game/") + ".uasset")
    source = args.deliveries / "KAN-192/SM_PalmCollection/r01" / (name + ".fbx")
    old = args.deliveries / "KAN-190/SM_PalmCollection/r01" / source.name

    def request(action, error=None, **fields):
        response = client.execute(dict(action=action, **fields))
        print(action, response.get("error", "OK"), response.get("logs", "editor"), flush=True)
        assert response["protocol_version"] >= 34, response
        if error:
            assert not response["ok"] and not response["saved"] and error in response["error"], response
        else:
            assert response["ok"], response
        return response

    def verify(mesh):
        assert mesh["lods"] == 4, mesh
        assert [x["triangles"] for x in mesh["lod_details"]] == [37318, 8740, 2706, 1276], mesh
        assert mesh["collision"]["convex_hulls"] == 2, mesh
        assert [round(x) for x in mesh["bounds_cm"]["size"]] == [297, 251, 196], mesh
        print(mesh["lod_details"], flush=True)

    preview = request("import_static_mesh", source=str(source), destination=root, lods="from_file")
    mesh, = preview["meshes"]
    assert mesh["package"] == root + "/" + name, mesh
    verify(mesh)
    auto = [x["screen_size"] for x in mesh["lod_details"]]
    assert all(a > b > 0 for a, b in zip(auto, auto[1:])), auto
    assert not preview["saved"] and not (client.project.parent / "Content" / root[6:]).exists()
    # A renamed delivery must still target the group, independent of combine mode.
    renamed = client.project.parent / "Fixtures" / (uuid.uuid4().hex + ".fbx")
    shutil.copyfile(source, renamed)
    fields = dict(source=str(renamed), source_sha256=preview["source_sha256"], destination=destination,
                  lods="from_file", combine_meshes=False)
    single = dict(source=str(old), destination=root)
    legacy, = request("import_static_mesh", **single)["meshes"]
    fallback, = request("import_static_mesh", lods="from_file", **single)["meshes"]
    assert legacy == fallback and legacy["lods"] == 1, (legacy, fallback)
    if not args.copied_palm:
        materials = {s["name"]: "/Engine/EngineMaterials/DefaultMaterial" for s in legacy["material_slots"]}
        request("import_static_mesh", materials=materials, dry_run=False, **single)
    before = request("asset_inspect", asset=package)
    assert before["lods"] == 1 and all(s["material"] for s in before["material_slots"]), before
    actor = root + "/BP_Palm"
    request("create", asset=actor, dry_run=False, operations=[
        {"op": "add_component", "class": "/Script/Engine.StaticMeshComponent", "name": "Palm"},
        {"op": "set_component_default", "component": "Palm", "property": "StaticMesh", "value": package + "." + name}])
    fields.update(replace=True, expected_revision=before["revision"], dry_run=False)
    request("import_static_mesh", "one value per LOD", lod_screen_sizes=[1, .5], **fields)
    assert hashlib.sha1(filename.read_bytes()).hexdigest() == before["revision"]
    sizes = [1, .45, .2, .05]
    saved = request("import_static_mesh", lod_screen_sizes=sizes, **fields)
    assert saved["saved"] and hashlib.sha1(Path(saved["backups"][package]).read_bytes()).hexdigest() == before["revision"]
    imported, = saved["meshes"]
    assert imported["package"] == package, imported
    reopened = request("asset_inspect", asset=package)
    assert reopened["revision"] == imported["revision"], reopened
    for result in (imported, reopened):
        verify(result)
        assert result["material_slots"] == before["material_slots"], result
        assert [round(x["screen_size"], 5) for x in result["lod_details"]] == sizes, result
    components = request("components", asset=actor)["components"]
    assert any(package + "." + name in c["defaults"].get("StaticMesh", "") for c in components), components
    compiled = request("compile", path=root)
    assert compiled["passed"] == 1 and compiled["failed"] == 0, compiled


if __name__ == "__main__":
    main()
