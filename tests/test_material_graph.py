import sys
import unittest
from pathlib import Path
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import uasset_agent as agent


class MaterialGraphTests(unittest.TestCase):
    graph = dict(asset="/Game/M_Captain", nodes=[
        dict(id="Map", type="texture", texture="/Game/T_Albedo"),
        dict(id="Tint", type="vector", value=[1, 0, 0, 1]),
        dict(id="Mix", type="lerp", a="Map", b="Tint", alpha="Map.a"),
        dict(id="UseTint", type="static_switch", a="Mix", b="Map", value=False)
    ], outputs={"base_color": "UseTint", "roughness": "Map.g"})

    def test_graph_route(self):
        agent.validate_request(dict(self.graph, action="material_create"))
        client = Mock()
        client.execute.return_value = {"ok": True}
        result = agent.dispatch_rpc(dict(jsonrpc="2.0", method="tools/call", id=1,
                                         params=dict(name="blueprint_material_create", arguments=self.graph)), client)
        self.assertFalse(result["result"]["isError"])
        client.execute.assert_called_once_with(dict(action="material_create", **self.graph))
        self.assertIn("material_create", agent.LIVE_BATCH)
        tool = next(t for t in agent.tool_definitions() if t["name"] == "blueprint_material_create")
        self.assertTrue(tool["inputSchema"]["properties"]["dry_run"]["default"])

    def test_graph_errors(self):
        for fields in (dict(asset="/Engine/M"), dict(nodes=[]), dict(outputs={}), dict(blend_mode="invalid"),
                       dict(expected_revision="a" * 40), dict(two_sided=1), dict(skeletal_mesh=1),
                       dict(outputs={"gloss": "Map"}), dict(outputs={"roughness": "Map.x"}),
                       dict(outputs={"metallic": "Mix.r"}), dict(outputs={"base_color": "Missing"})):
            with self.subTest(fields=fields), self.assertRaises(agent.AgentError):
                agent.validate_request(dict(self.graph, action="material_create", **fields))
        for node in (dict(id="map", type="scalar", value=1), dict(id="X", type="scalar", value=True),
                     dict(id="X", type="vector", value=[0, 1]), dict(id="X", type="one_minus", input="X"),
                     dict(id="X", type="add", a="Tint"), dict(id="X", type="texture"),
                     dict(id="X", type="static_switch", value=1, a="Map", b="Mix"),
                     dict(id="X", type="custom")):
            with self.subTest(node=node), self.assertRaises(agent.AgentError):
                agent.validate_request(dict(self.graph, action="material_create", nodes=self.graph["nodes"] + [node]))
