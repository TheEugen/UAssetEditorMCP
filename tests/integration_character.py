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


if __name__ == "__main__":
    main()
