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


class FontTests(Base):
    def test_fields(self):
        request = dict(action="import_font", source="C:/A.ttf", asset="/Game/A", hinting="Auto")
        agent.validate_request(request)
        agent.validate_request(dict(request, source="C:/A.OTF"))
        self.refuse("Expected .ttf or .otf", dict(request, source="C:/A.png"))
        self.refuse("hinting", dict(request, hinting="Strong"))
        self.refuse("Font import accepts", dict(request, kind="ui"))


if __name__ == "__main__":
    unittest.main()
