"""Verify UI PNG imports and saved texture settings in a disposable Win64 UE project."""
import argparse
from pathlib import Path
import uuid

from integration_imports import Client, alpha_fixture


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--plank", type=Path, help="Optional 2048 x 128 oak PNG from KAN-258")
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    name = "T_UI_" + uuid.uuid4().hex
    package = "/Game/__UAssetAgentTests/" + name
    path = client.project.parent / "Content" / "__UAssetAgentTests" / (name + ".uasset")
    alpha = client.project.parent / "Fixtures" / (name + ".png")
    alpha.write_bytes(alpha_fixture())

    def check(action, resolution, expected_mipmaps, **fields):
        result = client.execute(dict(action=action, asset=package, **fields))
        assert result["ok"], result
        assert result["resolution"] == resolution and result["srgb"], result
        assert result["texture_group"] == "UI" and result["compression"] == "EditorIcon", result
        assert result["virtual_texture_streaming"] is False and result["mipmaps"] is expected_mipmaps, result
        print(action, resolution, "mipmaps", expected_mipmaps, result["logs"], flush=True)
        return result

    if args.plank:
        preview = check("import_texture", [2048, 128], True, source=str(args.plank), kind="ui", mipmaps=True)
        assert not preview["saved"] and not path.exists()

    texture = dict(source=str(alpha), kind="ui", dry_run=False)
    for enabled in (False, True):
        saved = check("import_texture", [8, 8], enabled, **texture)
        assert saved["saved"] and saved["has_alpha"] and path.is_file()
        reopened = check("asset_inspect", [8, 8], enabled)
        assert reopened["has_alpha"] and reopened["revision"] == saved["revision"]
        texture.update(replace=True, expected_revision=reopened["revision"], mipmaps=True)


if __name__ == "__main__":
    main()
