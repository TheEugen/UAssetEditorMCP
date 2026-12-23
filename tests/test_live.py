import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import uasset_agent as agent


class LiveEditorTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        project = Path(temp.name) / "Example.uproject"
        project.touch()
        editor = project.with_suffix(".exe")
        editor.touch()
        self.client = agent.Client(project, editor)
        self.inbox = self.client.saved / "Live" / ("a" * 32)
        self.inbox.mkdir(parents=True)
        self.marker = self.inbox.parent / "12.session"
        self.marker.write_text(self.inbox.name)
        processes = patch.object(agent, "editor_processes", return_value=[(12, str(project))])
        self.processes = processes.start()
        self.addCleanup(processes.stop)
        self.edit = dict(action="apply", asset="/Game/Test", expected_revision="b" * 40,
                         dry_run=False, operations=[])

    def test_only_one_matching_editor(self):
        self.processes.return_value = [(33, "D:/Other.uproject")]
        self.assertIsNone(agent.live_inbox(self.client.project, self.client.saved))
        self.processes.return_value = [(12, str(self.client.project)), (14, "")]
        with self.assertRaisesRegex(agent.AgentError, "ambiguous"):
            self.client.execute(self.edit)
        self.processes.return_value.pop()
        self.marker.write_text("../outside")
        with self.assertRaisesRegex(agent.AgentError, "Invalid live"):
            self.client.execute(self.edit)

    def test_no_disk_fallback_on_dirty_target_or_missing_revision(self):
        denied = dict(ok=False, error="Unsaved editor changes", saved=False)
        with patch.object(agent, "live_exchange", return_value=denied), patch.object(self.client, "_commandlet") as run:
            self.assertEqual(self.client.execute(self.edit), denied)
            self.edit.pop("expected_revision")
            with self.assertRaisesRegex(agent.AgentError, "expected_revision"):
                self.client.execute(self.edit)
            run.assert_not_called()

    def test_dry_runs_and_failed_compilation_never_publish(self):
        for result in (dict(ok=True, dry_run=True), dict(ok=False, error="compile failed")):
            with patch.object(agent, "live_exchange", return_value=dict(ok=True)) as exchange, \
                    patch.object(self.client, "_commandlet", return_value=result) as run:
                self.client.execute(dict(self.edit, dry_run=True))
                run.assert_called_once_with(dict(self.edit, action="stage_apply", dry_run=True))
                self.assertEqual(exchange.call_count, 1)

    def test_restart_between_check_and_publish(self):
        def stage(request):
            self.marker.unlink()
            return dict(ok=True, saved=False, staged_revision="d" * 40, logs="runs/id")
        with patch.object(agent, "live_exchange", return_value=dict(ok=True)) as exchange, \
                patch.object(self.client, "_commandlet", side_effect=stage):
            with self.assertRaisesRegex(agent.AgentError, "session changed"):
                self.client.execute(self.edit)
            self.assertEqual(exchange.call_count, 1)

    def test_timeout_removes_unclaimed_work(self):
        with self.assertRaisesRegex(agent.AgentError, "No changes made"):
            agent.live_exchange(self.inbox, self.edit, 0)
        self.assertEqual(list(self.inbox.iterdir()), [])

    def test_lost_reply_is_not_retried(self):
        def claimed(_):
            message = json.loads((self.inbox / "pending.json").read_text())
            self.assertEqual(message["asset"], "/Game/Test")
            (self.inbox / "pending.json").rename(self.inbox / "claimed.json")
        with patch.object(agent.time, "sleep", side_effect=claimed), \
                patch.object(agent.time, "monotonic", side_effect=[0, 0, 2]):
            with self.assertRaisesRegex(agent.AgentError, "unknown"):
                agent.live_exchange(self.inbox, self.edit, 1)
        with self.assertRaisesRegex(agent.AgentError, "still handling"):
            agent.live_exchange(self.inbox, self.edit, 1)
