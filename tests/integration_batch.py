"""Import fonts and many files, and register montage slots in a disposable UE 5.4.4 project."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import struct
import sys
import time
import uuid
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import AgentError, Client

PARTS = ("fonts", "slots", "batch")


def png(path, shade):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    rows = b"".join(b"\0" + b"".join(bytes((shade, x * 4, y * 4)) for x in range(64)) for y in range(64))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 64, 64, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--part", choices=PARTS, action="append")
    parser.add_argument("--stop", choices=("cancel", "kill"), default="cancel", help="How to stop the run part of the way")
    parser.add_argument("--meshes", type=int, default=6)
    parser.add_argument("--textures", type=int, default=3)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    root = "/Game/__UAssetAgentTests/Batch_" + uuid.uuid4().hex
    fixtures = client.project.parent / "Fixtures" / root.rsplit("_", 1)[1]
    fixtures.mkdir(parents=True)

    def digest(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    def request(action, error=None, **fields):
        result = client.execute(dict(action=action, **fields))
        print(action, result.get("error", "OK"), flush=True)
        if error:
            assert not result["ok"] and not result["saved"] and error in result["error"], result
        else:
            assert result["ok"], result
        return result

    def fonts():
        engine_fonts = Path(args.engine) / "Engine/Content/Slate/Fonts"
        bold, black = fixtures / "Bold.ttf", fixtures / "Black.ttf"
        shutil.copyfile(engine_fonts / "Roboto-Bold.ttf", bold)
        shutil.copyfile(engine_fonts / "Roboto-Black.ttf", black)
        broken = fixtures / "Broken.ttf"
        broken.write_bytes(bold.read_bytes()[:5000])
        face, family = root + "/FF_Title", root + "/F_Title"
        request("import_font", "Damaged font file", source=str(broken), asset=face, dry_run=False)
        request("import_font", "SHA-256 mismatch", source=str(bold), source_sha256="0" * 64, asset=face, dry_run=False)
        first = request("import_font", source=str(bold), source_sha256=digest(bold), asset=face, hinting="AutoLight", dry_run=False)
        request("asset_create", asset=family, **{"class": "/Script/Engine.Font"}, dry_run=False,
                operations=[dict(op="set_typeface", typeface=name, face=face) for name in ("Regular", "Bold", "Extra")] +
                           [dict(op="remove_typeface", typeface="Extra")])
        second = request("import_font", source=str(black), source_sha256=digest(black), asset=face, replace=True,
                         expected_revision=first["revision"], dry_run=False)
        actual = request("asset_inspect", asset=face)
        assert actual["revision"] == second["revision"] and "Black" in actual["font_face"]["full_name"], actual["font_face"]
        assert actual["font_face"]["data_sha1"] == hashlib.sha1(black.read_bytes()).hexdigest()
        assert "AutoLight" in json.dumps(actual["properties"])
        font = request("asset_inspect", asset=family)["font"]
        assert font["runtime"] and [(f["name"], f["face"].split(".")[0]) for f in font["typefaces"]] == [("Regular", face), ("Bold", face)], font

    def slots():
        source = fixtures.parent / "AnimatedCharacter.fbx"
        mesh = request("import_skeletal_mesh", source=str(source), asset=root + "/SK_Hero", dry_run=False)
        skeleton = mesh["skeleton"].split(".")[0]
        clip, montage = root + "/A_Hero", root + "/AM_Hero"
        request("import_animation", source=str(source), asset=clip, skeleton=skeleton, dry_run=False)
        state = request("asset_inspect", asset=skeleton)
        request("asset_apply", "Slot group not found", asset=skeleton, expected_revision=state["revision"], dry_run=False,
                operations=[dict(op="add_slot", slot="UpperBody", group="Layers")])
        saved = request("asset_apply", asset=skeleton, expected_revision=state["revision"], dry_run=False,
                        operations=[dict(op="add_slot_group", group="Layers"), dict(op="add_slot", slot="UpperBody", group="Layers"),
                                    dict(op="add_slot", slot="Face")])
        request("asset_apply", "Slot already exists in group Layers", asset=skeleton, expected_revision=saved["revision"],
                operations=[dict(op="add_slot", slot="UpperBody")])
        request("asset_create", asset=montage, **{"class": "/Script/Engine.AnimMontage"}, dry_run=False,
                montage=dict(sequence=clip, skeleton=skeleton, slot="UpperBody"))
        groups = {g["group"]: g["slots"] for g in request("asset_inspect", asset=skeleton)["slot_groups"]}
        assert groups["Layers"] == ["UpperBody"] and "Face" in groups["DefaultGroup"], groups
        assert request("asset_inspect", asset=montage)["montage"]["tracks"][0]["slot"] == "UpperBody"

    def wait(run, until=None):
        while True:
            state = request_quiet(run)
            if state["status"] not in {"starting", "running"} or (until and until(state)):
                print(state["status"], state["counts"], state.get("error", ""), flush=True)
                return state
            time.sleep(1)

    def request_quiet(run, **fields):
        return client.execute(dict(action="import_batch_status", run=run, **fields))

    def finish(run):
        state = wait(run)
        assert state["status"] == "finished", state
        return state

    def batch():
        cube = fixtures.parent / "BlenderCube.fbx"
        items = []
        for index in range(args.meshes):
            shutil.copyfile(cube, fixtures / f"SM_{index}.fbx")
            items.append(dict(type="static_mesh", source=str(fixtures / f"SM_{index}.fbx"), destination=root, options=dict(auto_collision=True)))
        for index in range(args.textures):
            png(fixtures / f"T_{index}.png", index * 20)
            items.append(dict(type="texture", source=str(fixtures / f"T_{index}.png"), asset=f"{root}/T_{index}", kind="color"))
        (fixtures / "Bad.png").write_bytes(b"\x89PNG\r\n\x1a\nbroken")
        bad = dict(type="texture", source=str(fixtures / "Bad.png"), asset=root + "/T_Bad", kind="color")
        try:
            client.execute(dict(action="import_batch", items=[items[0], items[0]]))
            raise AssertionError("Duplicate target accepted")
        except AgentError as exc:
            assert "Same target as item 0" in str(exc)
        manifest = fixtures / "manifest.json"
        manifest.write_text(json.dumps(dict(items=[dict(i, source_sha256=digest(Path(i["source"]))) for i in items[:2] + [bad] + items[2:]])))
        run = request("import_batch", manifest=str(manifest), manifest_sha256=digest(manifest), dry_run=False)["run"]
        state = finish(run)
        assert state["counts"] == dict(done=len(items), failed=1) and state["items"][2]["error"], state

        first = request("asset_inspect", asset=root + "/SM_0")
        slot = first["material_slots"][0]["name"]
        material = "/Engine/EngineMaterials/DefaultMaterial"
        first = request("asset_apply", asset=root + "/SM_0", expected_revision=first["revision"], dry_run=False,
                        operations=[dict(op="set_material_slot", slot=slot, material=material)])
        first = request("asset_inspect", asset=root + "/SM_0")

        # Replace everything: preview, stop part of the way, then continue.
        for index in range(args.textures):
            png(fixtures / f"T_{index}.png", 255 - index * 20)
        replaced = [dict(item, replace=True) for item in items]
        try:
            client.execute(dict(action="import_batch", items=replaced, dry_run=False))
            raise AssertionError("Unchecked replacement accepted")
        except AgentError as exc:
            assert "Preview the batch first" in str(exc)
        run = request("import_batch", items=replaced)["run"]
        state = finish(run)
        assert state["counts"] == dict(checked=len(items)) and not state["saved"], state
        started = time.time()
        request("import_batch", run=run, dry_run=False)
        progress = client.saved / "Batches" / run / "progress.jsonl"
        while not (progress.is_file() and progress.read_text().count("\n") >= max(1, len(items) // 3)):
            assert time.time() - started < 600
            time.sleep(0.02)
        if args.stop == "kill":
            # Unreal outlives its runner and may save a few more files.
            os.kill(json.loads((progress.parent / "state.json").read_text())["pid"], signal.SIGTERM)
            deadline = time.time() + 120
            while time.time() < deadline:
                try:
                    (progress.parent / "worker.lock").unlink()
                    break
                except OSError:
                    time.sleep(0.2)
        else:
            request_quiet(run, cancel=True)
        state = wait(run)
        done = {i["index"]: i for i in state["items"] if i["status"] == "done"}
        assert state["status"] == ("cancelled" if args.stop == "cancel" else "interrupted") and 0 < len(done), state
        assert args.stop == "kill" or len(done) < len(items)
        before = {p.name: p.stat().st_mtime_ns for p in (client.project.parent / "Content" / root.removeprefix("/Game/")).iterdir()}
        request("import_batch", run=run, dry_run=False)
        state = finish(run)
        assert state["counts"] == dict(done=len(items)) and all(len(i["backups"]) == 1 for i in state["items"]), state
        after = {p.name: p.stat().st_mtime_ns for p in (client.project.parent / "Content" / root.removeprefix("/Game/")).iterdir()}
        for index, item in enumerate(items):
            name = (Path(item["source"]).stem) + ".uasset"
            assert (before[name] == after[name]) == (index in done), name
        actual = request("asset_inspect", asset=root + "/SM_0")
        for key in ("material_slots", "collision", "lods"):
            assert actual[key] == first[key], (key, actual[key], first[key])
        print("AVERAGE", state["average_import_seconds"], "import,", state["average_total_seconds"], "total s per asset")

    for part in args.part or PARTS:
        {"fonts": fonts, "slots": slots, "batch": batch}[part]()
    print("PASS")


if __name__ == "__main__":
    main()
