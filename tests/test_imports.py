import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import uasset_agent as agent


class ImportTests(unittest.TestCase):
    skeletal = dict(action="import_skeletal_mesh", source="F:/pp-blender-agentic/Test.fbx", asset="/Game/Test/SK_Test")
    mesh = dict(action="import_static_mesh", source="F:/pp-blender-agentic/Test.fbx", destination="/Game/Test")
    texture = dict(action="import_texture", source="F:/pp-blender-agentic/Test.png", asset="/Game/Test/T", kind="color")

    def test_import_mcp_routes_and_defaults(self):
        for request in (self.mesh, self.texture, self.skeletal, dict(self.texture, kind="ui", mipmaps=True)):
            client = Mock()
            client.execute.return_value = {"ok": True, "saved": False}
            args = request.copy()
            name = "blueprint_" + args.pop("action")
            response = agent.dispatch_rpc(dict(jsonrpc="2.0", id=1, method="tools/call",
                                              params=dict(name=name, arguments=args)), client)
            self.assertFalse(response["result"]["isError"])
            self.assertFalse(json.loads(response["result"]["content"][0]["text"])["saved"])
            client.execute.assert_called_once_with(request)
            schema = next(tool["inputSchema"] for tool in agent.tool_definitions() if tool["name"] == name)
            self.assertTrue(schema["properties"]["dry_run"]["default"])
            self.assertFalse(schema["properties"]["replace"]["default"])
            self.assertNotIn(request["action"], agent.DISK_QUERIES)

    def test_import_revisions(self):
        rev = "a" * 40
        for request in (self.mesh, self.texture, self.skeletal):
            agent.validate_request(request)
            agent.validate_request(dict(request, dry_run=False, replace=True, expected_revision=rev, source_sha256="B" * 64))
            for invalid in (dict(replace=True), dict(replace="true"), dict(expected_revision=rev),
                            dict(source_sha256="g" * 64), dict(source_sha256=3), dict(source="F:/wrong.jpg"),
                            dict(replace=True, expected_revision=rev, expected_revisions={}),
                            dict(replace=True, expected_revision="0" * 64)):
                with self.subTest(invalid=invalid), self.assertRaises(agent.AgentError):
                    agent.validate_request(dict(request, **invalid))
        agent.validate_request(dict(self.mesh, combine_meshes=False, replace=True, expected_revisions={"/Game/Test/M": rev}))
        with self.assertRaises(agent.AgentError):
            agent.validate_request(dict(self.texture, replace=True, expected_revisions={"/Game/Test/T": rev}))

    def test_skeletal_validation(self):
        self.assertIn(self.skeletal["action"], agent.LIVE_BATCH)
        agent.validate_request(dict(self.skeletal, skeleton="/Game/Skeleton", create_physics_asset=True,
                                    options={"uniform_scale": 2}, materials={"Body": "/Game/M_Body"}))
        for invalid in (dict(asset="/Engine/X"), dict(skeleton="Bad"), dict(create_physics_asset=1),
                        dict(combine_meshes=False), dict(lods="from_file"), dict(options={"nanite": True}),
                        dict(replace=True, expected_revisions={"/Game/Test/SK_Test": "a" * 40})):
            with self.subTest(invalid=invalid), self.assertRaises(agent.AgentError):
                agent.validate_request(dict(self.skeletal, **invalid))

    def test_mesh_validation(self):
        agent.validate_request(dict(self.mesh, destination="/Game", materials={"M": "/Game/MI"},
                                    options={"uniform_scale": 1.5, "normals": "import", "convert_scene": True}))
        for invalid in (dict(destination="/Engine/Bad"), dict(destination="/Game/../Bad"), dict(combine_meshes=0),
                        dict(options={"nanite": 1}), dict(options={"uniform_scale": False}),
                        dict(options={"uniform_scale": -1}), dict(options={"normals": "flat"}),
                        dict(options={"import_textures": True}), dict(materials={"slot": False})):
            with self.subTest(invalid=invalid), self.assertRaises(agent.AgentError):
                agent.validate_request(dict(self.mesh, **invalid))

    def test_authored_lods(self):
        props = next(t["inputSchema"]["properties"] for t in agent.tool_definitions()
                     if t["name"] == "blueprint_import_static_mesh")
        self.assertEqual(props["lods"]["enum"], ["from_file"])
        self.assertEqual(props["lod_screen_sizes"]["maxItems"], 8)
        mesh = dict(self.mesh, lods="from_file")
        agent.validate_request(mesh)
        agent.validate_request(dict(mesh, combine_meshes=False, lod_screen_sizes=[1, .5, .15, 0]))
        for invalid in (dict(self.mesh, lods=True), dict(self.mesh, lods="generated"),
                        dict(self.mesh, lod_screen_sizes=[1]), dict(self.texture, lods="from_file")):
            with self.subTest(invalid=invalid), self.assertRaises(agent.AgentError):
                agent.validate_request(invalid)
        for sizes in (None, [], "1", [True], [1, "0.5"], [-1], [1.01], [float("nan")],
                      [1, .5, .5], [.1, .2], [1 - i / 10 for i in range(9)]):
            with self.subTest(sizes=sizes), self.assertRaises(agent.AgentError):
                agent.validate_request(dict(mesh, lod_screen_sizes=sizes))

    def test_ui_texture(self):
        props = next(t["inputSchema"]["properties"] for t in agent.tool_definitions()
                     if t["name"] == "blueprint_import_texture")
        self.assertIn("ui", props["kind"]["enum"])
        self.assertEqual(props["mipmaps"]["type"], "boolean")
        ui = dict(self.texture, kind="ui")
        agent.validate_request(ui)
        for enabled in (True, False):
            agent.validate_request(dict(ui, mipmaps=enabled))
        for invalid in (dict(ui, flip_green=True), dict(ui, mipmaps=1), dict(ui, mipmaps="true"),
                        dict(ui, mipmaps=None), dict(self.texture, mipmaps=False),
                        dict(self.mesh, mipmaps=True), dict(self.skeletal, mipmaps=True)):
            with self.subTest(invalid=invalid), self.assertRaises(agent.AgentError):
                agent.validate_request(invalid)

    def test_texture_validation(self):
        agent.validate_request(dict(self.texture, kind="normal", flip_green=True))
        agent.validate_request(dict(self.texture, kind="masks"))
        for invalid in (dict(asset="/Engine/T"), dict(kind="orm"), dict(flip_green=True), dict(kind="normal", flip_green=1)):
            with self.subTest(invalid=invalid), self.assertRaises(agent.AgentError):
                agent.validate_request(dict(self.texture, **invalid))
