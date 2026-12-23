"""Import KAN-175 in a disposable Win64 UE project. Optional fixtures described in docs/protocol.md."""
import argparse
import hashlib
from pathlib import Path
import struct
import sys
import uuid
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def alpha_fixture():
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    header = struct.pack(">IIBBBBB", 8, 8, 8, 6, 0, 0, 0)
    pixels = (b"\0" + b"\x7f\x7f\xff\x80" * 8) * 8
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--delivery", type=Path, default=Path("F:/pp-blender-agentic/KAN-175/SM_CannonballChain/r01"))
    parser.add_argument("--fixtures", action="store_true", help="Use the disposable project's allowlisted Fixtures folder")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Import_" + uuid.uuid4().hex

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), result.get("logs", "editor"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"] and result["protocol_version"] >= 33, result
        return result

    def file(package):
        return (client.project.parent / "Content" / package.removeprefix("/Game/")).with_suffix(".uasset")

    def revision(path):
        return hashlib.sha1(path.read_bytes()).hexdigest()

    source = args.delivery / "SM_CannonballChain.fbx"
    mesh = dict(source=str(source), destination=root)
    digest = "9d490a305506cdfd076fb8e807b07b2609d3258a851fcd0c96ab72e8fc3fe3ae"
    preview = request("import_static_mesh", source_sha256=digest, **mesh)
    entry, = preview["meshes"]
    package = root + "/SM_CannonballChain"
    assert not preview["saved"] and not file(package).exists() and entry["package"] == package
    assert [round(x, 2) for x in entry["bounds_cm"]["size"]] == [16, 60, 16]
    assert [round(x, 2) for x in entry["bounds_cm"]["min"]] == [-8, -30, -8]
    assert (entry["triangles"], entry["lods"], entry["uv_channels"], entry["collision"]["simple_shapes"]) == (2920, 1, 1, 0)
    slot = "M_CannonballChain"
    assert entry["material_slots"] == [dict(index=0, name=slot, material=None)]
    request("import_static_mesh", "SHA-256 mismatch", source_sha256="0" * 64, dry_run=False, **mesh)
    assert not file(package).exists()
    saved = request("import_static_mesh", dry_run=False, **mesh)
    before = revision(file(package))
    assert saved["meshes"][0]["revision"] == before
    request("import_static_mesh", "already exists", dry_run=False, **mesh)
    request("import_static_mesh", "Revision conflict", dry_run=False, replace=True, expected_revision="0" * 40, **mesh)
    assert revision(file(package)) == before

    material = "/Engine/EngineMaterials/DefaultMaterial"
    for selector in (slot, 0):
        result = request("asset_apply", asset=package, expected_revision=before, dry_run=selector != 0,
                         operations=[dict(op="set_material_slot", slot=selector, material=material)])
        assert result["material_slots"][0]["material"] == material and result["saved"] == (selector == 0)
    before = revision(file(package))
    changed = request("import_static_mesh", dry_run=False, replace=True, expected_revision=before,
                      options={"uniform_scale": 2}, **mesh)
    assert revision(Path(changed["backups"][package])) == before
    reopened = request("asset_inspect", asset=package)
    assert reopened["material_slots"][0]["material"] == material
    assert round(reopened["bounds_cm"]["size"][1]) == 120

    texture = dict(asset=root + "/T_Test", source=str(args.delivery / "T_CannonballChain_Normal_DX.png"), kind="normal")
    normal = request("import_texture", dry_run=False, **texture)
    assert normal["resolution"] == [1024, 1024] and not normal["srgb"] and not normal["flip_green"]
    assert normal["compression"] == "Normalmap"
    masks = request("import_texture", asset=texture["asset"], source=str(args.delivery / "T_CannonballChain_ORM.png"),
                    kind="masks", replace=True, expected_revision=normal["revision"], dry_run=False)
    assert masks["compression"] == "Masks" and not masks["srgb"]
    assert revision(Path(masks["backups"][texture["asset"]])) == normal["revision"]
    if not args.fixtures:
        return

    fixtures = client.project.parent / "Fixtures"
    alpha = fixtures / (uuid.uuid4().hex + ".png")
    alpha.write_bytes(alpha_fixture())
    color = request("import_texture", asset=root + "/T_Alpha", source=str(alpha), kind="color", dry_run=False)
    assert color["srgb"] and color["has_alpha"] and color["compression"] == "Default"
    assert request("asset_inspect", asset=color["package"])["has_alpha"]
    outside = client.saved / alpha.name
    outside.write_bytes(alpha.read_bytes())
    request("import_texture", "outside configured", source=str(outside), asset=root + "/T_Refused", kind="color")
    request("import_texture", "absolute local", source=str(fixtures / ".." / "Saved" / "UAssetAgent" / alpha.name),
            asset=root + "/T_Refused", kind="color")

    multi = dict(source=str(fixtures / "Multi.fbx"), destination=root, combine_meshes=False, dry_run=False)
    parts = request("import_static_mesh", **multi)["meshes"]
    assert {m["package"] for m in parts} == {root + "/NegativeX", root + "/PositiveX"}
    revisions = {m["package"]: m["revision"] for m in parts}
    for part in parts:
        assert part["collision"]["convex_hulls"] == 1
        assert round(part["bounds_cm"]["min"][0]) == (90 if part["package"].endswith("PositiveX") else -210)
    # On Windows an open Python file prevents MoveFileEx from replacing the second package.
    with file(parts[1]["package"]).open("rb"):
        failed = request("import_static_mesh", "Cannot publish", replace=True, expected_revisions=revisions, **multi)
    assert failed["rollback_failures"] == []
    assert all(revision(file(p)) == v for p, v in revisions.items())
    replaced = request("import_static_mesh", replace=True, expected_revisions=revisions, **multi)
    assert all(revision(Path(replaced["backups"][p])) == v for p, v in revisions.items())


if __name__ == "__main__":
    main()
