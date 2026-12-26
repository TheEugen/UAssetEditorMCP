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

    def test_map_reads_report_unsaved_changes(self):
        with patch.object(self.client, "_commandlet", side_effect=lambda r: dict(ok=True, logs="x")), \
                patch.object(agent, "live_inbox", return_value=self.root), \
                patch.object(agent, "live_exchange", return_value=dict(ok=True, editor_dirty=True)):
            result = self.client.execute(dict(action="level_ground", asset="/Game/Map", points=[[0, 0]]))
        self.assertIs(result["editor_has_unsaved_changes"], True)


if __name__ == "__main__":
    unittest.main()
