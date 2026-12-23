"""Regenerate LODs on copies of imported meshes in a disposable UE 5.4 project."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client, dispatch_rpc


def exercise(client, asset):
    def call(tool, error=None, **args):
        reply = dispatch_rpc(dict(jsonrpc="2.0", method="tools/call", id=1,
                                  params=dict(name="blueprint_asset_" + tool, arguments=dict(asset=asset, **args))), client)
        text = reply["result"]["content"][0]["text"]
        result = json.loads(text)
        print(asset, tool, result.get("error", "OK"), result.get("logs"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result.get("error")
        return result

    def revision(path):
        return hashlib.sha1(path.read_bytes()).hexdigest()

    path = client.project.parent / "Content" / (asset.removeprefix("/Game/") + ".uasset")
    before = call("inspect")
    assert before["revision"] == revision(path)
    op = dict(op="regenerate_lods", triangle_percentages=[50, 25], lod_screen_sizes=[1, .45, .2])
    edit = dict(expected_revision=before["revision"], operations=[op])
    call("apply", "Revision conflict", operations=[op], expected_revision="0" * 40, dry_run=False)
    if any(not level["generated"] for level in before["lod_details"][1:]):
        call("apply", "replace_imported", dry_run=False, **edit)
        op["replace_imported"] = True
    preview = call("apply", dry_run=True, **edit)
    assert not preview["saved"] and revision(path) == before["revision"]
    saved = call("apply", dry_run=False, **edit)
    assert saved["saved"] and saved["lods_verified"] and revision(path) == saved["revision"]
    assert revision(Path(saved["backups"][asset])) == before["revision"]
    assert preview["lod_details"] == saved["lod_details"]
    # Replace the generated chain without opting into imported-LOD replacement.
    changed = call("apply", dry_run=False, expected_revision=saved["revision"],
                   operations=[dict(op="regenerate_lods", triangle_percentages=[35])])
    assert changed["saved"] and changed["lods_verified"] and revision(path) == changed["revision"]
    for result, targets, screens in [(saved, [50, 25], [1, .45, .2]), (changed, [35], [1, .5])]:
        for key in ("material_slots", "collision", "bones", "skeleton", "physics_asset", "triangles", "vertices"):
            assert before.get(key) == result.get(key), key
        levels = result["lod_details"]
        print(levels, flush=True)
        assert len(levels) == result["lods"] == len(screens)
        assert levels[0]["triangles"] == before["triangles"]
        for index, level in enumerate(levels):
            assert level["index"] == index and math.isclose(level["screen_size"], screens[index], abs_tol=1e-6)
            if index:
                assert level["generated"] and level["base_lod"] == 0
                assert math.isclose(level["triangle_percent"], targets[index - 1], abs_tol=1e-5)
                assert 0 < level["triangles"] < levels[index - 1]["triangles"]
                assert math.isclose(level["triangles"] / before["triangles"], targets[index - 1] / 100, abs_tol=.05)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--disposable-project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--mesh", action="append", required=True, help="Mesh package under /Game to overwrite")
    args = parser.parse_args()
    client = Client(args.disposable_project, args.engine, timeout=600)
    for mesh in args.mesh:
        exercise(client, mesh)
