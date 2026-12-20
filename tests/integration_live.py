"""Use a disposable, already running Win64 editor with -UAssetAgentLive."""
import argparse
import hashlib
from pathlib import Path
import sys
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client, live_inbox


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--project", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine, timeout=180)
    session = live_inbox(client.project, client.saved)
    assert session, "Start the disposable editor with -UAssetAgentLive first"
    asset = "/Game/__UAssetAgentTests/BP_Live_" + uuid.uuid4().hex
    filename = client.project.parent / "Content" / (asset.removeprefix("/Game/") + ".uasset")

    def run(action, success=True, **fields):
        response = client.execute(dict(action=action, asset=asset, **fields))
        print(action, response.get("error", "OK"), response.get("logs", "editor"), flush=True)
        assert response["live_editor"] and response["ok"] == success, response
        assert response["protocol_version"] >= 36, response
        return response

    created = run("create", operations=[], dry_run=False)
    assert created["saved"] and filename.is_file()
    initial = run("inspect")
    assert not initial["editor_dirty"] and initial["revision"] == created["revision"]
    assert run("components")["revision"] == created["revision"]
    fields = dict(expected_revision=initial["revision"], operations=[
        dict(op="add_variable", name="LiveScore", type=dict(category="int"))])
    assert not run("apply", dry_run=True, **fields)["saved"]
    assert "LiveScore" not in str(run("inspect")["blueprint"])
    assert not run("apply", False, dry_run=False, operations=[dict(op="invalid")],
                   expected_revision=initial["revision"])["saved"]
    assert hashlib.sha1(filename.read_bytes()).hexdigest() == initial["revision"]
    changed = run("apply", dry_run=False, **fields)
    assert changed["saved"] and changed["editor_reloaded"], changed
    assert hashlib.sha1(Path(changed["backup"]).read_bytes()).hexdigest() == initial["revision"]
    after = run("inspect")
    assert "LiveScore" in str(after["blueprint"]) and not after["editor_dirty"], after
    assert after["revision"] == changed["revision"] == hashlib.sha1(filename.read_bytes()).hexdigest()
    assert "Revision conflict" in run("apply", False, dry_run=False, **fields)["error"]
    preview = run("delete_asset", dry_run=True)
    assert not preview["saved"] and preview["revision"] == after["revision"]
    rejected = run("delete_asset", False, dry_run=False, expected_revision="0" * 40)
    assert not rejected["saved"] and filename.is_file()
    assert live_inbox(client.project, client.saved) == session
    print("Live editor integration passed", asset, flush=True)


if __name__ == "__main__":
    main()
