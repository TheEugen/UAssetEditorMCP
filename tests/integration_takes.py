"""List and select takes in a multi-take FBX. Create the source with tests/make_takes_fbx.py."""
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
    root = "/Game/__UAssetAgentTests/Takes_" + uuid.uuid4().hex + "/"
    content = client.project.parent / "Content" / root[6:]

    def run(action, target, ok=True, **fields):
        result = client.execute(dict(action=action, asset=root + target, **fields))
        print(action, target, result.get("error", "OK"), result["logs"], flush=True)
        assert result["ok"] == ok
        return result

    run("import_skeletal_mesh", "SK", source=args.source, dry_run=False)
    fields = dict(source=args.source, skeleton=root + "SK_Skeleton", dry_run=False)
    names = run("import_animation", "None", ok=False, **fields)["takes"]
    print(names)
    nod, bow = (next(t for t in names if key in t) for key in ("Nod", "Bow"))
    run("import_animation", "None", ok=False, take="Missing", **fields)
    assert not (content / "None.uasset").exists()
    lengths = {}
    for target, take in (("Nod", nod), ("Bow", bow)):
        run("import_animation", target, take=take, **fields)
        result = run("animation_preview", target, frames=[0])["result"]
        lengths[target] = result["duration"]
    print(lengths)
    assert {p.stem for p in content.glob("*.uasset")} == {"SK", "SK_Skeleton", "Nod", "Bow"}
    assert abs(lengths["Nod"] - 20 / 30) < .02 and abs(lengths["Bow"] - 40 / 30) < .02


if __name__ == "__main__":
    main()
