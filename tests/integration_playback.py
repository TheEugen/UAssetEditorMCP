"""Play a moving Manny montage with a prop and two notifies in disposable Lyra PIE."""
import argparse
import hashlib
import math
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
    client = Client(args.project, args.engine, timeout=180)
    base = "/Game/Characters/Heroes/Mannequin/Meshes/"
    mesh = base + "SKM_Manny"
    root = "/Game/__UAssetAgentTests/Playback_" + uuid.uuid4().hex
    clip, montage = root + "/Move", root + "/Montage"

    def run(action, asset, **kwargs):
        r = client.execute(dict(action=action, asset=asset, **kwargs))
        print(action, r.get("error", "OK"), r["logs"], flush=True)
        assert r["ok"]
        return r

    def digest():
        content = client.project.parent / "Content"
        paths = [content / (name[6:] + ".uasset") for name in (mesh, clip, montage)]
        paths.append(Path(args.engine) / "Engine/Content/Maps/Entry.umap")
        return [hashlib.sha256(p.read_bytes()).digest() for p in paths]

    run("animation_create_sequence", clip, skeleton=base+"SK_Mannequin", fps=30, duration=1.5,
        tracks=[dict(bone="root", keys=[dict(frame=0, translation=[0, 0, 0]),
                                        dict(frame=45, translation=[90, 0, 0])])], dry_run=False)
    options = {"class": "/Script/Engine.AnimMontage", "montage": {"sequence": clip}}
    run("asset_create", montage, dry_run=False, operations=[
        {"op": "add_notify", "track": "Events", "class": "/Script/Engine.AnimNotify_PlaySound", "time": t}
        for t in (.15, .75)], **options)
    initial = digest()
    play = run("animation_pie", montage, mesh=mesh, steps=35, disposable=True,
               prop=dict(bone="hand_r", location=[-8, 16, 104]))
    assert play["stopped"] and not play["saved"] and initial == digest()
    samples = play["samples"]
    events = [s["step"] for s in samples if "PlaySound" in s["notifies"]]
    hits = [s["step"] for s in samples if math.hypot(*s["velocity_cm_s"]) > .01]
    print(events, hits[:1], samples[-1])
    assert len(events) == 2 and hits and events[0] < hits[0] < events[1]
    assert math.dist(samples[0]["prop_cm"], samples[-1]["prop_cm"]) > 1
    assert samples[-1]["weight"] > .95


if __name__ == "__main__":
    main()
