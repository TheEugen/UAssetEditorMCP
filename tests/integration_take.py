"""Round-trip a trusted copy of AnimatedCharacter.fbx and its frame 1–13 excerpt."""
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
    parser.add_argument("--source", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Take_" + uuid.uuid4().hex + "/"
    content = client.project.parent / "Content" / root[6:]

    def run(action, target, **fields):
        result = client.execute(dict(action=action, asset=root+target, **fields))
        print(action, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"]
        return result

    run("import_skeletal_mesh", "SK", source=args.source, dry_run=False)
    before = {f: f.read_bytes() for f in content.glob("*.uasset")}
    for dry in (True, False):
        run("import_animation", "Take", source=args.source, skeleton=root+"SK_Skeleton", dry_run=dry)
        assert all(f.read_bytes() == data for f, data in before.items())
        assert set(content.glob("*.uasset")) - before.keys() == (set() if dry else {content / "Take.uasset"})
    run("animation_preview", "Take", frames=[0])
    part = run("import_animation", "Excerpt", source=args.source, skeleton=root+"SK_Skeleton",
               start_frame=1, end_frame=13, sample_rate=30, dry_run=False)
    sample = run("animation_preview", "Excerpt", frames=[0])["result"]
    assert sample["fps"] == 30 and sample["duration"] == part["animation"]["length"] == .5
    assert all(f.read_bytes() == data for f, data in before.items())


if __name__ == "__main__":
    main()
