"""Motion math, worker safeguards and media responses without Unreal."""
import math
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

from uasset_agent import AgentError, Client, dispatch_rpc, validate_request

with patch.dict(sys.modules, unreal=Mock()):
    from Resources import motion as m


class MotionTests(unittest.TestCase):
    def test_patch_channels_and_boundary(self):
        rows = [dict(m.IDENTITY, translation=[x, 0, 0]) for x in range(6)]
        m.patch_samples(rows, dict(op="range", keys=[dict(frame=1, rotation=[0, 0, 0, 1]),
                                                     dict(frame=3, rotation=[0, 0, 1, 0])]))
        self.assertAlmostEqual(rows[2]["rotation"][2], math.sqrt(.5))
        self.assertEqual(rows[4]["rotation"], m.IDENTITY["rotation"])
        self.assertEqual([r["translation"][0] for r in rows], list(range(6)))
        m.patch_samples(rows, dict(op="delete", channels=["rotation"], start=1, end=3))
        self.assertTrue(all(r["rotation"] == m.IDENTITY["rotation"] for r in rows))
        m.patch_samples(rows, dict(op="retime", source_frames=[4, 1], start=1, end=4))
        self.assertEqual([r["translation"][0] for r in rows], [0, 4, 3, 2, 1, 5])
        m.patch_samples(rows, dict(op="warp", start=1, end=4, target=dict(translation=[50, 0, 0])))
        self.assertEqual([rows[i]["translation"][0] for i in [1, 4, 5]], [4, 50, 5])

    def test_world_transform_and_hold(self):
        parent = dict(translation=[5, 2, 0], rotation=[0, 0, 1, 0], scale=[2, 2, 2])
        rows = [m.IDENTITY]
        m.patch_samples(rows, dict(op="key", space="world", keys=[dict(frame=0, translation=[1, 0, 0])]),
                        lambda f, s: parent)
        self.assertEqual(rows[0]["translation"], [2, 1, 0])
        self.assertEqual(m.compose(parent, rows[0])["translation"], [1, 0, 0])
        keys = [dict(frame=0, scale=[1]*3), dict(frame=3, scale=[3]*3)]
        self.assertEqual(m.curve(keys, 3, "hold")(2)["scale"], [1]*3)
        with self.assertRaises(ValueError):
            m.curve(keys[::-1], 3)

    def test_reach_and_bend(self):
        a, b, c = [0, 0, 0], [1, 0, 0], [2, 0, 0]
        for target, limits, reach in [([1, 1, 0], [0, 180], math.sqrt(2)), ([8, 0, 0], [0, 180], 2),
                                      ([8, 0, 0], [90, 180], math.sqrt(2))]:
            joint, tip = m.solve_joint(a, b, c, target, [0, 1, 0], limits)
            self.assertAlmostEqual(math.dist(joint, a), 1)
            self.assertAlmostEqual(math.dist(joint, tip), 1)
            self.assertAlmostEqual(math.dist(a, tip), reach)

    def test_support_relative_and_geometry(self):
        movement = [dict(frame=i, translation=[2*i, 0, 0]) for i in (0, 3)]
        pose = dict(root=[0, 0, 2], knee=[0, 0, 1], foot=[0, 1, 1])
        checks = [dict(kind="stretch", bones=["root", "knee"], distance_cm=.75),
                  dict(kind="joint_limits", bones=list(pose), bend=[0, 60]),
                  dict(kind="self_intersection", bones=["knee", "foot"], distance_cm=2),
                  dict(kind="balance", bones=list(pose), tolerance=.1),
                  dict(kind="root_motion_consistency", target=movement, tolerance=1)]
        req = dict(checks=checks, contacts=[dict(kind="plant", bone="foot", support=movement),
                                            dict(kind="plant", bone="foot")])
        r = m.diagnose(req, dict(interval=[0, 3], fps=30, last_frame=3), list(pose), m.trajectory(movement, 3),
                       lambda f, names: {n: dict(m.IDENTITY, translation=pose[n]) for n in names})
        self.assertEqual(r["unavailable"], [])
        self.assertEqual(r["peaks"]["foot.slide.0"], 0)
        self.assertEqual(r["peaks"]["foot.slide.1"], 6)
        self.assertEqual(r["peaks"]["knee.joint_limits.1"], 30)
        self.assertEqual({i["check"] for i in r["findings"]},
                         {"stretch", "joint_limits", "self_intersection", "root_motion_consistency", "slide"})
        self.assertTrue(all(i["end"] == 3 for i in r["findings"]))

    def test_draft_guards_and_dry_commit(self):
        client = Client.__new__(Client)
        client.draft = dict(directory=Path("abc"), revision=3, edits=[[{"op": "key"}]],
                            process=Mock(**{"poll.return_value": None}), base={"asset": "/Game/A"})
        command = dict(draft_id="abc", draft_revision=3)
        with self.assertRaises(AgentError):
            client.draft_command(dict(command, op="edit", draft_revision=2))
        with self.assertRaises(AgentError):
            client.draft_command(dict(command, op="commit", dry_run=0))
        with self.assertRaises(AgentError):
            client.draft_command(dict(command, op="capture", mesh="/Game/M"))
        client.execute = Mock(return_value={"saved": False})
        client.draft_command(dict(command, op="commit"))
        self.assertIs(client.execute.call_args.args[0]["dry_run"], True)
        self.assertIsNotNone(client.draft)
        for action in ("animation_pie", "animation_ik_apply", "animation_draft_worker"):
            with self.assertRaises(AgentError):
                validate_request(dict(action=action, asset="/Game/Test"))

    def test_pole_keeps_bend_plane(self):
        joints = dict(a=[0, 0, 100], b=[0, 20, 50], c=[0, 0, 0])
        with patch.object(m, "component", side_effect=lambda pose, n: dict(m.IDENTITY, translation=joints[n])):
            pair = dict(control="pole", pole=["a", "b", "c"], distance=30)
            for value, expected in zip(m.pole_position(None, pair, set(joints)), [0, 50, 50]):
                self.assertAlmostEqual(value, expected)
            joints["b"] = [0, 0, 50]
            with self.assertRaisesRegex(ValueError, "straight"):
                m.pole_position(None, pair, set(joints))
            self.assertAlmostEqual(m.pole_position(None, dict(pair, axis=[1, 0, 0]), set(joints))[0], 30)

    def test_face_controls_reset_and_reject(self):
        op = dict(mapping=dict(AH="jaw", OO=dict(control="mouth", axis="Y", scale=.5)),
                  keys=[dict(frame=0, values=dict(AH=1)), dict(frame=3, values=dict(OO=1))])
        rows = {(r["control"], r["frame"]): r["value"] for r in m.face_controls(op)}
        self.assertEqual(rows, {("jaw", 0): 1, ("mouth", 0): 0, ("jaw", 3): 0, ("mouth", 3): .5})
        with self.assertRaisesRegex(ValueError, "Unmapped shapes: EE"):
            m.face_controls(dict(op, keys=[dict(frame=0, values=dict(EE=1))]))
        with self.assertRaisesRegex(ValueError, "same control"):
            m.face_controls(dict(op, mapping=dict(AH="jaw", OO="jaw")))

    def test_playback_map_and_take_validation(self):
        play = dict(action="animation_pie", asset="/Game/A", mesh="/Game/M", disposable=True)
        validate_request(dict(play, map="/Game/Maps/L_Test"))
        for bad in ("/Game/L -ExecCmds=quit", "-log", 3):
            with self.assertRaises(AgentError):
                validate_request(dict(play, map=bad))
        take = dict(action="import_animation", source="F:/in/a.fbx", asset="/Game/A", skeleton="/Game/S")
        validate_request(dict(take, take="Rig|Nod"))
        with self.assertRaises(AgentError):
            validate_request(dict(take, take=""))

    def test_inline_playback_returns_image_and_video(self):
        with tempfile.TemporaryDirectory() as tmp:
            image, video = Path(tmp) / "pie_000000.png", Path(tmp) / "pie.avi"
            image.write_bytes(b"\x89PNG\r\n\x1a\n")
            video.write_bytes(b"RIFF0000AVI ")
            client = Mock()
            client.execute.return_value = dict(ok=True, logs=tmp, images=[str(image)], video=str(video))
            req = dict(jsonrpc="2.0", id=1, method="tools/call", params=dict(name="animation_pie", arguments=dict(
                asset="/Game/A", mesh="/Game/M", disposable=True, capture={}, inline=True)))
            content = dispatch_rpc(req, client)["result"]["content"]
            self.assertEqual([c["type"] for c in content], ["text", "image", "resource"])
            self.assertEqual(content[2]["resource"]["mimeType"], "video/x-msvideo")

    def test_inline_capture_stays_in_run_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp) / "run"
            directory.mkdir()
            image = Path(tmp) / "outside.png"
            image.write_bytes(b"\x89PNG\r\n\x1a\n")
            client = Mock()
            client.execute.return_value = dict(ok=True, logs=str(directory), result=dict(images=[str(image)]))
            req = dict(jsonrpc="2.0", id=1, method="tools/call", params=dict(
                name="sequence_preview", arguments=dict(asset="/Game/S", frames=[1], capture=True, inline=True)))
            self.assertTrue(dispatch_rpc(req, client)["result"]["isError"])
