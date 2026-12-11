import copy
import unittest

from blueprint_diff import compare_blueprints


class BlueprintDiffTests(unittest.TestCase):
    def test_control_rig_rejects_legacy_diff_without_model(self):
        legacy = {"asset": "/Game/CR", "kind": "normal", "graphs": [], "defaults": {},
                  "variables": [], "components": [], "asset_class": "/Script/ControlRigDeveloper.ControlRigBlueprint"}
        with self.assertRaisesRegex(ValueError, "Missing Control Rig"):
            compare_blueprints(legacy, legacy, {})

    def test_control_rig_inspections_without_k2_graphs(self):
        rig = {"asset": "/Game/CR", "kind": "control_rig", "rig_graphs": [], "hierarchy": []}
        edited = dict(rig, hierarchy=[{"type": "Bone", "name": "root"}])
        self.assertEqual(compare_blueprints(rig, edited, {}), [{
            "path": ["blueprint", "hierarchy", "Bone:root"], "change": "added",
            "after": {"type": "Bone", "name": "root"}}])

    def test_control_rig_uses_model_paths_and_typed_hierarchy_names(self):
        graph = {"path": "RigVMModel::", "nodes": [
            {"name": "Add", "pins": [{"path": "Add.A", "subpins": [
                {"path": "Add.A.X", "default": "1", "subpins": []}]}]},
            {"name": "Other", "pins": []}],
            "links": [{"from": "Add.Result", "to": "Other.A"}, {"from": "Add.Result", "to": "Other.B"}]}
        left = {"asset": "/Game/CR", "kind": "control_rig", "defaults": {}, "components": [],
                "variables": [], "graphs": [], "rig_graphs": [graph],
                "hierarchy": [{"type": kind, "name": "root", "initial_local_transform": "old"}
                              for kind in ("Bone", "Control")]}
        right = copy.deepcopy(left)
        model = right["rig_graphs"][0]
        model["nodes"].reverse()
        model["links"].reverse()
        right["hierarchy"].reverse()
        self.assertEqual(compare_blueprints(left, right, {}), [])
        model["nodes"][1]["pins"][0]["subpins"][0]["default"] = "2"
        model["links"].pop()
        right["hierarchy"][1]["initial_local_transform"] = "new"
        paths = [change["path"] for change in compare_blueprints(left, right, {})]
        self.assertEqual(paths, [
            ["blueprint", "hierarchy", "Bone:root", "initial_local_transform"],
            ["blueprint", "rig_graphs", "RigVMModel::", "links"],
            ["blueprint", "rig_graphs", "RigVMModel::", "nodes", "Add", "pins", "Add.A", "subpins", "Add.A.X", "default"]])

    def test_matching_nodes_pins_links_and_prefixes(self):
        def pin(name, links):
            return {"id": name, "direction": "output", "name": name, "default": "", "links": links}

        graph = {"path": "/Game/Old/Test.Test:Graph", "class": "graph", "schema": "k2", "nodes": [
            {"id": "node", "pins": [pin("a", [{"node": n, "pin": "In"} for n in ("1", "2")]), pin("b", [])]}]}
        left = {"asset": "/Game/Old/Test", "defaults": {"Other": "/Game/Old/Other.Other"},
                "variables": [], "components": [], "graphs": [graph]}
        right = copy.deepcopy(left)
        right["asset"] = "/Game/New/Test"
        right["defaults"]["Other"] = "/Game/New/Other.Other"
        right["graphs"][0]["path"] = "/Game/New/Test.Test:Graph"
        pins = right["graphs"][0]["nodes"][0]["pins"]
        pins.reverse()
        pins[1]["links"].reverse()
        normalize = {"/Game/Old/": "/Game/New/"}
        self.assertEqual(compare_blueprints(left, right, normalize), [])
        pins[0]["default"] = "42"
        self.assertEqual(compare_blueprints(left, right, normalize), [{
            "path": ["nodes", "node", "pins", "output:b", "default"],
            "before": "", "after": "42", "change": "changed"}])
