"""Verify UI PNG imports and saved texture settings in a disposable Win64 UE project."""
import argparse
from pathlib import Path
import uuid

from integration_imports import Client, alpha_fixture
from uasset_agent import AgentError


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--plank", type=Path, help="Optional 2048 x 128 oak PNG from KAN-258")
    parser.add_argument("--defaults", action="store_true", help="Test both default roots in an unconfigured project")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    name = "T_UI_" + uuid.uuid4().hex
    package = "/Game/__UAssetAgentTests/" + name
    path = client.project.parent / "Content" / "__UAssetAgentTests" / (name + ".uasset")
    alpha = client.project.parent / "Fixtures" / (name + ".png")
    alpha.parent.mkdir(parents=True, exist_ok=True)
    alpha.write_bytes(alpha_fixture())

    def check(action, resolution, expected_mipmaps, **fields):
        result = client.execute(dict(action=action, asset=package, **fields))
        assert result["ok"], result
        assert result["resolution"] == resolution and result["srgb"], result
        assert result["texture_group"] == "UI" and result["compression"] == "EditorIcon", result
        assert result["virtual_texture_streaming"] is False and result["mipmaps"] is expected_mipmaps, result
        print(action, resolution, "mipmaps", expected_mipmaps, result["logs"], flush=True)
        return result

    if args.defaults or args.plank:
        plank = args.plank or Path("F:/pp-design-agentic/KAN-258/Visual_Guideline/r05/ui/T_UI_Plank_Calm_01_Oak.png")
        preview = check("import_texture", [2048, 128], True, source=str(plank), kind="ui", mipmaps=True)
        assert not preview["saved"] and not path.exists()
    if args.defaults:
        request = dict(action="import_texture", asset=package, kind="ui")
        denied = client.execute(dict(request, source=str(alpha)))
        assert not denied["ok"] and all(s in denied["error"] for s in (
            "F:/pp-design-agentic", "F:/pp-blender-agentic", "[UAssetAgent] ImportRoots", "Config/DefaultEngine.ini")), denied
        try:
            client.execute(dict(request, source=str(plank.with_suffix(".jpg"))))
        except AgentError as error:
            assert "extension" in str(error) and ".png" in str(error)
        else:
            raise AssertionError("Wrong extension accepted")
        source = "F:/pp-blender-agentic/KAN-175/SM_CannonballChain/r01/T_CannonballChain_ORM.png"
        blender = client.execute(dict(request, source=source, kind="masks"))
        assert blender["ok"] and not blender["saved"] and not path.exists(), blender
        return

    texture = dict(source=str(alpha), kind="ui", dry_run=False)
    for enabled in (False, True):
        saved = check("import_texture", [8, 8], enabled, **texture)
        assert saved["saved"] and saved["has_alpha"] and path.is_file()
        reopened = check("asset_inspect", [8, 8], enabled)
        assert reopened["has_alpha"] and reopened["revision"] == saved["revision"]
        texture.update(replace=True, expected_revision=reopened["revision"], mipmaps=True)


if __name__ == "__main__":
    main()
