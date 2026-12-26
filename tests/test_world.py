import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import uasset_agent as agent


class Base(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        project = self.root / "Example.uproject"
        project.touch()
        editor = project.with_suffix(".exe")
        editor.touch()
        self.client = agent.Client(project, editor)
        processes = patch.object(agent, "editor_processes", return_value=[])
        processes.start()
        self.addCleanup(processes.stop)

    def refuse(self, message, request, call=agent.validate_request):
        with self.assertRaisesRegex(agent.AgentError, message):
            call(request)


class WorldTests(Base):
    def test_points_and_paths(self):
        ground = dict(action="level_ground", asset="/Game/Map", points=[[1, 2.5]])
        agent.validate_request(ground)
        for points in ([], [[1]], [[1, "2"]], [[1, float("nan")]], [[1, 2]] * 10001, None):
            self.refuse("points", dict(ground, points=points))
        test = dict(action="navigation_test", asset="/Game/Map", paths=[dict(start=[0, 0, 0], end=[1, 1, 1])])
        agent.validate_request(test)
        self.refuse("points or paths", dict(test, paths=[]))
        self.refuse("paths", dict(test, paths=[dict(start=[0, 0, 0])]))
        self.refuse("extent", dict(test, extent=[1, 2]))
        build = dict(action="navigation_build", asset="/Game/Map", expected_revision="a" * 40)
        agent.validate_request(build)
        self.refuse("revision", dict(action="navigation_build", asset="/Game/Map"))
        self.refuse("require_navigation", dict(build, require_navigation=1))

    def test_operations_file(self):
        request = dict(action="level_apply", asset="/Game/Map", expected_revision="a" * 40,
                       operations_file="C:/ops.json", operations_sha256="b" * 64)
        agent.validate_request(request)
        self.refuse("operations_sha256", {k: v for k, v in request.items() if k != "operations_sha256"})
        self.refuse("replaces operations", dict(request, operations=[]))
        self.refuse("replaces operations", dict(request, action="material_apply"))
        self.refuse("operations must be", {k: v for k, v in request.items() if not k.startswith("operations")})

    def test_file_result_is_a_summary(self):
        operations = [dict(op="edit_actor_array", elements_changed=3, elements_removed=1)] * 30 + [dict(op="spawn_actor")]
        response = dict(ok=True, saved=True, revision="c" * 40, operations=operations, logs=str(self.root / "Runs/abc"))
        with patch.object(self.client, "_commandlet", return_value=response):
            result = self.client.execute(dict(action="level_apply", asset="/Game/Map", expected_revision="a" * 40, dry_run=False,
                                              operations_file="C:/ops.json", operations_sha256="b" * 64))
        self.assertEqual(result["operation_counts"], dict(edit_actor_array=30, spawn_actor=1))
        self.assertEqual((result["elements_changed"], result["elements_removed"], result["revision"]), (90, 30, "c" * 40))
        self.assertNotIn("operations", result)
        self.assertEqual(json.loads(Path(result["result_file"]).read_text())["operations"], operations)

    def test_landscape_save_renders(self):
        request = dict(action="landscape_import", asset="/Game/Map", expected_revision="a" * 40, source="C:/h.png", source_sha256="b" * 64)
        for dry_run in (True, False):
            with patch.object(agent.subprocess, "run") as run, self.assertRaises(agent.WorkerStopped):
                run.return_value.returncode = 3
                self.client._commandlet(dict(request, dry_run=dry_run))
            command = run.call_args.args[0]
            self.assertEqual("-NullRHI" in command, dry_run)
            self.assertEqual("-AllowCommandletRendering" in command, not dry_run)

    def test_map_reads_report_unsaved_changes(self):
        with patch.object(self.client, "_commandlet", side_effect=lambda r: dict(ok=True, logs="x")), \
                patch.object(agent, "live_inbox", return_value=self.root), \
                patch.object(agent, "live_exchange", return_value=dict(ok=True, editor_dirty=True)):
            result = self.client.execute(dict(action="level_ground", asset="/Game/Map", points=[[0, 0]]))
        self.assertIs(result["editor_has_unsaved_changes"], True)


if __name__ == "__main__":
    unittest.main()
