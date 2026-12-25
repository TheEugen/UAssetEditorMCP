"""Exercise draft isolation and stale publication against a disposable clip."""
import argparse
import hashlib
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from uasset_agent import Client


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True)
    parser.add_argument("--engine", required=True)
    parser.add_argument("--sequence", required=True)
    args = parser.parse_args()
    client = Client(args.project, args.engine)
    file = client.project.parent / "Content" / (args.sequence[6:] + ".uasset")

    def digest():
        return hashlib.sha1(file.read_bytes()).hexdigest()

    current = {}

    def send(op, expected=True, **fields):
        result = client.execute(dict(action="animation_draft", op=op, **current, **fields))
        print(op, result.get("error", "OK"), result.get("logs"), flush=True)
        assert result["ok"] == expected, result
        if result.get("worker_pid"):
            assert result["worker_pid"] == first_pid or op == "open"
        current.update({k: result[k] for k in ("draft_revision", "draft_id")})
        return result

    def edits(x):
        return [dict(op="key", bone="Root", keys=[dict(frame=20, translation=[x, 0, 0])])]

    first_pid = None
    original = digest()
    try:
        for i in range(2):
            current.clear()
            first_pid = send("open", asset=args.sequence, expected_revision=original)["worker_pid"]
            start = send("preview", frames=[20], bones=["Root"])["result"]["poses"][0]
            old_x = start["bones"]["Root"]["local"]["translation"][0]
            for x in (4, 8, 12):
                send("edit", edits=edits(x))
            send("undo")
            pose = send("preview", frames=[20], bones=["Root"])["result"]["poses"][0]
            assert pose["bones"]["Root"]["local"]["translation"][0] == 8
            if i:
                external = client.execute(dict(action="animation_set_bone_keys", asset=args.sequence,
                                               expected_revision=original, edits=edits(25 if old_x != 25 else 24), dry_run=False))
                assert external["saved"] and digest() != original
                failed = send("commit", expected=False, dry_run=False)
                assert "Revision conflict" in failed["error"] and digest() == external["revision"]
            send("discard")
            if not i:
                assert digest() == original
        current.clear()
        original = digest()
        first_pid = send("open", asset=args.sequence, expected_revision=original)["worker_pid"]
        send("edit", edits=edits(7))
        send("undo")
        restored = send("preview", frames=[20], bones=["Root"])["result"]["poses"][0]
        assert restored["bones"]["Root"]["local"]["translation"][0] == (25 if old_x != 25 else 24)
        send("edit", edits=edits(7))
        assert not send("commit")["saved"] and digest() == original
        saved = send("commit", dry_run=False)
        assert saved["saved"] and digest() == saved["revision"] and client.draft is None
        assert hashlib.sha1(Path(saved["backups"][args.sequence]).read_bytes()).hexdigest() == original
    finally:
        client.close_draft()


if __name__ == "__main__":
    main()
