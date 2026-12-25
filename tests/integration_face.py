"""Verify timed facial curves and morph rendering on a disposable skeletal mesh."""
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
    parser.add_argument("--source", required=True, help="Trusted copy of Engine/Content/FbxEditorAutomation/MorphTargets.fbx")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Face_" + uuid.uuid4().hex
    mesh, clip = root + "/Mesh", root + "/Clip"

    def run(action, target=clip, expect=True, **fields):
        response = client.execute(dict(action=action, asset=target, **fields))
        print(action, response.get("error", "OK"), response["logs"], flush=True)
        assert response["ok"] == expect
        return response

    run("import_skeletal_mesh", mesh, source=args.source, options=dict(morph_targets=True), dry_run=False)
    names = run("asset_inspect", mesh)["morph_targets"]
    print(names, flush=True)
    assert names
    sk = run("animation_inspect_skeleton", mesh)["result"]
    bone = sk["bones"][0]
    saved = run("animation_create_sequence", skeleton=sk["skeleton"], fps=30, duration=1, dry_run=False,
                tracks=[dict(bone=bone["name"], keys=[dict(frame=0, translation=bone["translation"])])])
    query = dict(frames=[0, 15, 30], bones=[bone["name"]])
    original = run("animation_preview", **query)["result"]["poses"]
    keys = [dict(time=t, values={"AH": value}) for t, value in [(0, 0), (.5, 1), (1, 0)]]
    op = dict(op="set_face_keys", mesh=mesh, mapping={"AH": names[0]}, keys=keys)
    fail = run("asset_apply", expect=False, operations=[dict(op, mapping={"AH": "MissingMorph"})],
               expected_revision=saved["revision"], dry_run=False)
    assert not fail["saved"]
    run("asset_apply", operations=[op], expected_revision=saved["revision"], dry_run=False)
    assert original == run("animation_preview", **query)["result"]["poses"]
    rendered = run("animation_capture_frames", mesh=mesh, frames=query["frames"])["result"]
    assert [row[names[0]] for row in rendered["morph_weights"]] == [0, 1, 0]
    start, middle, end = [Path(p).read_bytes() for p in rendered["images"]]
    assert start == end and start != middle


if __name__ == "__main__":
    main()
