"""Protocol 36 validation and guarded publication, without an editor."""
import importlib.util
import math
from pathlib import Path
import sys
import types
import unittest
from unittest.mock import patch

import uasset_agent as agent

spec = importlib.util.spec_from_file_location("motion", Path(agent.ROOT) / "Resources/motion.py")
motion = importlib.util.module_from_spec(spec)
with patch.dict(sys.modules, unreal=types.SimpleNamespace(Vector=lambda *x: x, Quat=lambda *x: x)):
    spec.loader.exec_module(motion)


class MotionTests(unittest.TestCase):
    ref = dict(translation=[0, 0, 0], rotation=[0, 0, 0, 1], scale=[1, 1, 1])

    def test_sparse_keys_and_held_endpoints(self):
        keys = [dict(frame=1, **self.ref), dict(frame=3, translation=[40, 0, 0], rotation=[0, 0, 1, 0])]
        poses = list(motion.dense(keys, 4, self.ref))
        self.assertEqual(len(poses), 5)
        self.assertEqual(poses[0], poses[1])
        self.assertEqual(poses[3], poses[4])
        self.assertEqual(poses[2][0], (20, 0, 0))
        self.assertAlmostEqual(poses[2][1][2], math.sqrt(0.5))
        self.assertEqual(poses[2][2], (1, 1, 1))

    def test_sign_equivalent_quaternions(self):
        q = [0, 0, 0, 1]
        self.assertEqual(motion.interpolate(q, [0, 0, 0, -1], 0.5, True), q)

    def test_reject_invalid_poses(self):
        for keys in ([dict(frame=1, rotation=[1, 1, 0, 0])], [dict(frame=1, translation=[math.nan, 0, 0])],
                     [dict(frame=0, **self.ref)] * 2, [dict(frame=46, **self.ref)], [dict(frame=True, **self.ref)]):
            with self.subTest(keys=keys), self.assertRaises(ValueError):
                list(motion.dense(keys, 45, self.ref))

    def test_registered_tools_and_revision_guard(self):
        names = {t["name"] for t in agent.tool_definitions()}
        self.assertTrue(agent.MOTION_WRITE | agent.MOTION_READ <= names)
        for action in ("animation_set_bone_keys", "sequence_apply"):
            with self.assertRaisesRegex(agent.AgentError, "expected_revision"):
                agent.validate_request(dict(action=action, asset="/Game/Test", operations=[]))
        with self.assertRaises(agent.AgentError):
            agent.validate_request(dict(action="stage_delete_asset", asset="/Game/Forbidden"))

    def test_batch_publication_requires_completed_stage(self):
        client = object.__new__(agent.Client)
        client.timeout = 10
        client.project = Path("test.uproject")
        client.saved = Path("Saved")
        request = dict(action="sequence_create", asset="/Game/Cine", operations=[], dry_run=False)
        with patch.object(agent, "live_exchange", return_value=dict(ok=True)) as exchange, \
                patch.object(client, "_commandlet", return_value=dict(ok=True, protocol_version=agent.PROTOCOL_VERSION)) as run:
            with self.assertRaisesRegex(agent.AgentError, "publication plan"):
                client._live(request, "session")
            run.assert_called_once_with(dict(request, action="stage_sequence_create"))
            exchange.assert_called_once()

    def test_editor_rejection_does_not_report_proposed_revision(self):
        client = object.__new__(agent.Client)
        client.timeout, client.project, client.saved = 10, Path("test.uproject"), Path("Saved")
        result = dict(ok=True, protocol_version=agent.PROTOCOL_VERSION, staged={"/Game/Cine": {}}, logs="Runs/123", revision="a" * 40)
        with patch.object(agent, "live_exchange", side_effect=[dict(ok=True), dict(ok=False, saved=False)]), \
                patch.object(agent, "live_inbox", return_value="session"), \
                patch.object(client, "_commandlet", return_value=result):
            reply = client._live(dict(action="sequence_create", dry_run=False), "session")
            self.assertFalse(reply["ok"])
            self.assertNotIn("revision", reply)
