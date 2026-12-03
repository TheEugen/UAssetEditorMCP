"""Verify editing in an explicitly loaded content plugin in a disposable Unreal project."""
import argparse
import hashlib
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)

    def run(action, ok=True, **kwargs):
        result = client.execute(dict(action=action, **kwargs))
        assert result["ok"] == ok, (result.get("error"), result["logs"])
        return result

    plugins = client.project.parent / "Plugins/GameFeatures"
    plugins.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=plugins, prefix="MountTest_") as folder:
        plugin = Path(folder)
        root = "/" + plugin.name
        (plugin / (plugin.name + ".uplugin")).write_text(json.dumps({
            "FileVersion": 3, "Version": 1, "VersionName": "1", "CanContainContent": True,
            "EnabledByDefault": True, "ExplicitlyLoaded": True,
        }), encoding="utf-8")
        (plugin / "Content").mkdir()
        asset = root + "/Items/BP_Test"
        file = plugin / "Content/Items/BP_Test.uasset"
        assert run("create", asset=asset, operations=[], dry_run=False)["saved"] and file.is_file()
        assert asset in run("list", path=root)["assets"]
        before = run("inspect", asset=asset)["revision"]
        ops = [dict(op="set_default", property="bReplicates", value="True")]
        preview = run("apply", asset=asset, operations=ops, expected_revision=before, dry_run=True)
        assert not preview["saved"] and hashlib.sha1(file.read_bytes()).hexdigest() == before
        saved = run("apply", asset=asset, operations=ops, expected_revision=before, dry_run=False)
        assert saved["saved"] and hashlib.sha1(Path(saved["backup"]).read_bytes()).hexdigest() == before
        loaded = run("inspect", asset=asset)
        assert loaded["blueprint"]["defaults"]["bReplicates"] == "True" and loaded["revision"] != before
        assert not run("diff", a=asset, b=saved["backup"])["identical"]
        assert run("compile", path=root)["passed"] == 1
        stale = run("apply", ok=False, asset=asset, operations=ops, expected_revision=before, dry_run=False)
        assert "Revision conflict" in stale["error"] and not stale["saved"]

        label = root + "/Items/Label"
        created = run("asset_create", asset=label, **{"class": "/Script/Engine.PrimaryAssetLabel"}, dry_run=False)
        edited = run("asset_apply", asset=label, expected_revision=created["revision"], dry_run=False,
                     operations=[dict(op="set_property", property="Rules.Priority", value="9")])
        assert edited["saved"] and (plugin / "Content/Items/Label.uasset").is_file()
        assert "Priority=9" in run("asset_inspect", asset=label)["properties"]["Rules"]["value"]
        for mount in ("/Niagara", "/MissingPlugin_" + plugin.name):
            rejected = run("create", ok=False, asset=mount + "/BP_Test", operations=[], dry_run=True)
            assert "enabled project content plugin" in rejected["error"] and not rejected["saved"]
    print("Verified plugin discovery, Blueprint and data asset edits, revisions, backup diff and mount boundaries.")


if __name__ == "__main__":
    main()
