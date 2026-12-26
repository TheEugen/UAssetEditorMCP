import hashlib
import json
from pathlib import Path
import sys
import tempfile
import time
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


class BatchTests(Base):
    def setUp(self):
        super().setUp()
        self.items = [dict(type="texture", source=f"C:/T_{i}.png", asset=f"/Game/T_{i}", kind="color") for i in range(5)]
        starting = patch.object(agent.subprocess, "Popen")
        self.popen = starting.start()
        self.addCleanup(starting.stop)
        self.imported = []

    def worker(self, *, fail=(), stop_at=None, cancel_after=None):
        """Stands in for Unreal. Saves items one by one like the commandlet."""
        def run(request):
            batch = agent.ImportBatch(self.client.saved, request["batch"])
            results = []
            for item in request["items"]:
                index = item["index"]
                if batch.cancel.exists():
                    break
                if index == stop_at:
                    raise agent.WorkerStopped("Unreal exited with code 3 without a response")
                ok = index not in fail
                line = dict(index=index, ok=ok, seconds=1, package=item["asset"], revision="d" * 40, saved=ok and not request["dry_run"],
                            backups={}, **({} if ok else dict(error="Broken file")))
                if line["saved"]:
                    self.imported.append(index)
                results.append(line)
                with batch.progress.open("a") as file:
                    file.write(json.dumps(line) + "\n")
                if len(results) == cancel_after:
                    batch.cancel.touch()
            return dict(ok=True, saved=False, items=results, logs="run")
        return patch.object(self.client, "_commandlet", side_effect=run)

    def start(self, **fields):
        return self.client.execute(dict(action="import_batch", **fields))["run"]

    def work(self, run, **options):
        with self.worker(**options):
            agent.ImportBatch(self.client.saved, run).work(self.client)
        return self.client.execute(dict(action="import_batch_status", run=run))

    def test_failed_item_does_not_stop_the_others(self):
        run = self.start(items=self.items, dry_run=False)
        self.assertIn("import-batch", self.popen.call_args.args[0])
        state = self.work(run, fail=(2,))
        self.assertEqual((state["status"], state["counts"]), ("finished", dict(done=4, failed=1)))
        self.assertEqual(state["items"][2]["error"], "Broken file")
        self.start(run=run, dry_run=False)
        state = self.work(run)
        self.assertEqual(state["counts"], dict(done=5))
        self.assertEqual(sorted(self.imported), [0, 1, 2, 3, 4])

    def test_cancel_and_continue(self):
        run = self.start(items=self.items, dry_run=False)
        state = self.work(run, cancel_after=2)
        self.assertEqual((state["status"], state["counts"]), ("cancelled", dict(done=2, pending=3)))
        self.start(run=run, dry_run=False)
        self.assertEqual(self.work(run)["counts"], dict(done=5))
        self.assertEqual(self.imported, [0, 1, 2, 3, 4])

    def test_crash_costs_one_item(self):
        run = self.start(items=self.items, dry_run=False)
        state = self.work(run, stop_at=1)
        self.assertEqual((state["status"], state["counts"]), ("finished", dict(done=4, failed=1)))
        self.assertIn("without a response", state["items"][1]["error"])
        self.assertEqual(self.imported, [0, 2, 3, 4])

    def test_preview_records_revisions(self):
        items = [dict(item, replace=True) for item in self.items]
        self.refuse("Preview the batch first", dict(action="import_batch", items=items, dry_run=False), self.client.execute)
        run = self.start(items=items)
        state = self.work(run, fail=(4,))
        self.assertEqual((state["counts"], state["saved"]), (dict(checked=4, failed=1), False))
        self.start(run=run, dry_run=False)
        state = self.work(run)
        # The item whose preview failed has no known revision, so it is not imported.
        self.assertEqual(state["counts"], dict(done=4, failed=1))
        stored = agent.ImportBatch(self.client.saved, run).read()["items"]
        self.assertEqual(stored[0]["item"]["expected_revision"], "d" * 40)
        self.refuse("already imports", dict(action="import_batch", run=run), self.client.execute)

    def test_running_and_interrupted(self):
        run = self.start(items=self.items, dry_run=False)
        self.refuse("already running", dict(action="import_batch", run=run, dry_run=False), self.client.execute)
        batch = agent.ImportBatch(self.client.saved, run)
        state = batch.read()
        state.update(status="running", started=time.time())
        batch.write(state)
        self.assertEqual(self.client.execute(dict(action="import_batch_status", run=run))["status"], "interrupted")

    def test_interrupted_run_keeps_saved_items(self):
        run = self.start(items=self.items, dry_run=False)
        batch = agent.ImportBatch(self.client.saved, run)
        state = batch.read()
        state.update(status="running", started=time.time(), current=[0, 1, 2, 3, 4])
        batch.write(state)
        line = dict(index=0, ok=True, saved=True, seconds=1, package="/Game/T_0", revision="d" * 40, backups={})
        batch.progress.write_text(json.dumps(line) + "\n" + '{"index": 1, "ok"')
        state = self.client.execute(dict(action="import_batch_status", run=run))
        self.assertEqual((state["status"], state["counts"]), ("interrupted", dict(done=1, pending=4)))
        self.start(run=run, dry_run=False)
        self.assertEqual(self.work(run)["counts"], dict(done=5))
        self.assertEqual(self.imported, [1, 2, 3, 4])

    def test_invalid_lists(self):
        call = self.client.execute
        self.refuse("Same target as item 0", dict(action="import_batch", items=self.items[:1] * 2), call)
        self.refuse("Item 0: type must be", dict(action="import_batch", items=[dict(type="sound")]), call)
        self.refuse("Item 0: Invalid source", dict(action="import_batch", items=[dict(self.items[0], source="a.fbx")]), call)
        self.refuse("exactly one", dict(action="import_batch"), call)
        self.refuse("run must be", dict(action="import_batch_status", run="../../x"), call)
        manifest = self.root / "manifest.json"
        manifest.write_text(json.dumps(dict(items=self.items)))
        request = dict(action="import_batch", manifest=str(manifest), manifest_sha256="0" * 64)
        self.refuse("manifest_sha256", request, call)
        self.assertEqual(call(dict(request, manifest_sha256=hashlib.sha256(manifest.read_bytes()).hexdigest()))["total"], 5)


if __name__ == "__main__":
    unittest.main()
