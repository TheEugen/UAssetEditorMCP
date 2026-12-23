import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import uasset_agent as agent


class MeshLodTests(unittest.TestCase):
    op = dict(op="regenerate_lods", triangle_percentages=[50, 25])
    args = dict(asset="/Game/Test/SM_Palm", expected_revision="a" * 40, operations=[op])

    def test_validation(self):
        def validate(**changes):
            agent.validate_request(dict(self.args, action="asset_apply", operations=[dict(self.op, **changes)]))

        validate()
        validate(replace_imported=True, lod_screen_sizes=[1, .4, 0])
        validate(triangle_percentages=[90, 75.5, 50, 25, 10, 5, 1])
        for values in (None, [], [True], [100], [0], [1, -1], [1, 2], [2, 2], ["50"],
                       [float("inf")], [float("nan")], list(range(8, 0, -1))):
            with self.subTest(values=values), self.assertRaises(agent.AgentError):
                validate(triangle_percentages=values)
        for sizes in (None, [], [1, .5], [1, .4, .4], [1, .5, False], [1.1, .4, .1], [1, .4, -.1]):
            with self.subTest(sizes=sizes), self.assertRaises(agent.AgentError):
                validate(lod_screen_sizes=sizes)
        with self.assertRaises(agent.AgentError):
            validate(replace_imported=1)
        with self.assertRaises(agent.AgentError):
            agent.validate_request(dict(self.args, action="apply"))

    def run_tool(self, saved, inspection=None, live=False):
        client = object.__new__(agent.Client)
        client.project, client.saved, client.lock_timeout = Path("test.uproject"), Path("Saved"), 10
        response = dict(ok=True, saved=saved, revision="b" * 40, lods=3, lod_details=[{}, {}, {}],
                        backups={self.args["asset"]: "backup.uasset"})
        replies = [] if live else [response]
        if inspection is not None:
            replies.append(inspection if isinstance(inspection, Exception) else dict(response, **inspection))
        with patch.object(agent, "project_lock"), patch.object(agent, "require_editor_closed"), \
                patch.object(agent, "live_inbox", return_value="session" if live else None), \
                patch.object(client, "_live", return_value=response), \
                patch.object(client, "_commandlet", side_effect=replies) as run:
            result = agent.dispatch_rpc(dict(jsonrpc="2.0", method="tools/call", id=1, params=dict(
                name="blueprint_asset_apply", arguments=dict(self.args, dry_run=not saved))), client)["result"]
            self.assertEqual(run.call_count, len(replies))
            if inspection is not None:
                self.assertEqual(run.call_args.args[0], dict(action="asset_inspect", asset=self.args["asset"]))
            return json.loads(result["content"][0]["text"])

    def test_verify_only_after_publication(self):
        for live in (True, False):
            self.assertTrue(self.run_tool(True, {}, live)["lods_verified"])
            self.assertNotIn("lods_verified", self.run_tool(False, live=live))

    def test_failed_verification_preserves_save_and_backup(self):
        for changed in (dict(revision="c" * 40), dict(lod_details=[]), dict(material_slots=[]),
                        dict(ok=False, error="Failed to reload"), agent.AgentError("Timeout")):
            result = self.run_tool(True, changed)
            self.assertFalse(result["ok"])
            self.assertFalse(result["lods_verified"])
            self.assertTrue(result["saved"])
            self.assertIn(self.args["asset"], result["backups"])
