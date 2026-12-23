"""UE 5.4 motion adapter. Executed only in the isolated UAssetAgent commandlet."""
from pathlib import Path
import json
import math
import re
import sys
import traceback
import uuid

import unreal as u


def require(condition, message):
    if not condition:
        raise ValueError(message)


def number(value):
    require(type(value) in (int, float) and math.isfinite(value) and abs(value) <= 1e9, "Invalid numeric value")
    return value


def frame(value, low, high):
    require(type(value) is int and low <= value <= high, f"Frame {value} outside [{low}, {high}]")
    return value


def vector(values, size=3):
    require(isinstance(values, list) and len(values) == size, f"Expected {size} components")
    return [number(v) for v in values]


def load(path, cls):
    require(isinstance(path, str) and re.fullmatch(r"(/\w+){2,}", path), "Use a long package name")
    obj = u.load_asset(path)
    require(isinstance(obj, cls) and obj.get_path_name().split(".")[0] == path, f"Missing or incompatible asset {path}")
    return obj


def create(path, cls, factory):
    folder, name = path.rsplit("/", 1)
    obj = u.AssetToolsHelpers.get_asset_tools().create_asset(name, folder, cls, factory)
    require(obj and obj.get_path_name() == path + "." + name, "Could not create " + path)
    return obj


def new_clip(path, skeleton):
    factory = u.AnimSequenceFactory()
    factory.set_editor_property("target_skeleton", skeleton)
    return create(path, u.AnimSequence, factory)


def xyz(v):
    return [v.x, v.y, v.z]


def transform(t):
    return {"translation": xyz(t.translation), "rotation": xyz(t.rotation) + [t.rotation.w], "scale": xyz(t.scale3d)}


def hierarchy(path):
    obj = load(path, (u.Skeleton, u.SkeletalMesh, u.AnimSequence))
    if isinstance(obj, u.AnimSequence):
        sk = obj.get_skeleton()
        clip = obj
    else:
        sk = obj if isinstance(obj, u.Skeleton) else obj.get_editor_property("skeleton")
        # UE exposes the path-to-root query on animation assets only.
        clip = new_clip("/Game/__AgentProbe_" + uuid.uuid4().hex, sk)
    pose = sk.get_reference_pose()
    names = list(pose.get_bone_names())
    indices = {str(n): i for i, n in enumerate(names)}
    bones = []
    for name in names:
        chain = u.AnimationLibrary.find_bone_path_to_root(clip, name)
        bones.append(dict(name=str(name), parent=indices[str(chain[1])] if len(chain) > 1 else -1,
                          **transform(pose.get_bone_pose(name))))
    return dict(skeleton=sk.get_path_name().split(".")[0], bones=bones)


def interpolate(a, b, t, rotation=False):
    x, y = 1 - t, t
    if rotation:
        dot = sum(i * j for i, j in zip(a, b))
        if dot < 0:
            b, dot = [-v for v in b], -dot
        if dot < 0.9995:
            theta = math.acos(dot)
            x, y = math.sin(x * theta) / math.sin(theta), math.sin(y * theta) / math.sin(theta)
    out = [x * i + y * j for i, j in zip(a, b)]
    if rotation:
        norm = math.hypot(*out)
        out = [v / norm for v in out]
    return out


def dense(keys, count, ref):
    require(isinstance(keys, list) and keys, "Missing bone keys")
    samples = []
    for key in keys:
        require(set(key) <= {"frame", "translation", "scale", "rotation"} and len(key) > 1, "Invalid transform key")
        f = frame(key["frame"], 0, count)
        require(not samples or f > samples[-1][0], "Key frames must increase")
        q = vector(key.get("rotation", ref["rotation"]), 4)
        require(abs(math.hypot(*q) - 1) < 0.0001, "Expected normalized xyzw quaternion")
        samples.append((f, vector(key.get("translation", ref["translation"])), q, vector(key.get("scale", ref["scale"]))))
    right = 0
    for f in range(count + 1):
        while right + 1 < len(samples) and samples[right][0] < f:
            right += 1
        a, b = samples[max(0, right - 1)], samples[right]
        t = min(1, max(0, (f - a[0]) / max(1, b[0] - a[0])))
        yield (u.Vector(*interpolate(a[1], b[1], t)), u.Quat(*interpolate(a[2], b[2], t, True)),
               u.Vector(*interpolate(a[3], b[3], t)))


def author(req):
    fresh = req["action"] == "animation_create_sequence"
    if fresh:
        clip = new_clip(req["asset"], load(req["skeleton"], u.Skeleton))
        fps = frame(req["fps"], 1, 240)
        length = number(req["duration"]) * fps
        count = frame(round(length), 1, 36000)
        require(abs(length - count) < 1e-6, "Duration must span whole frames")
    else:
        clip = load(req["asset"], u.AnimSequence)
        count = clip.data_model_interface.get_number_of_frames()
    pose = clip.get_skeleton().get_reference_pose()
    bones = {str(x) for x in pose.get_bone_names()}
    tracks = req["tracks"]
    require(isinstance(tracks, list) and tracks and len(tracks) * (count + 1) <= 2000000, "Invalid track count")
    seen = set()
    ctrl = clip.controller
    ctrl.open_bracket("Author bone tracks", False)
    try:
        if fresh:
            ctrl.set_frame_rate(u.FrameRate(fps, 1), False)
            ctrl.set_number_of_frames(u.FrameNumber(count), False)
        for track in tracks:
            bone = track["bone"]
            require(bone in bones and bone not in seen, "Unknown or duplicate bone " + bone)
            seen.add(bone)
            values = list(zip(*dense(track["keys"], count, transform(pose.get_bone_pose(bone)))))
            if not clip.data_model_interface.is_valid_bone_track_name(bone):
                require(ctrl.add_bone_curve(bone, False), "Cannot add bone " + bone)
            require(ctrl.set_bone_track_keys(bone, *[list(v) for v in values], False), "Cannot set keys on " + bone)
    finally:
        ctrl.close_bracket(False)
    return sample(clip, dict(frames=[0, count], bones=sorted(seen)))


def timing(clip):
    model = clip.data_model_interface
    rate = model.get_frame_rate()
    return dict(fps=rate.numerator / rate.denominator, last_frame=model.get_number_of_frames(),
                duration=clip.get_play_length(), tracks=[str(n) for n in model.get_bone_track_names()])


def pose_at(clip, f):
    options = u.AnimPoseEvaluationOptions()
    options.should_retarget = False
    options.incorporate_root_motion_into_pose = True
    pose = clip.get_anim_pose_at_frame(f, options)
    require(pose.is_valid(), "Pose evaluation failed")
    return pose


def frames(req, last):
    values = req.get("frames", [0, last])
    require(isinstance(values, list) and 1 <= len(values) <= 120, "Supply 1 to 120 frames")
    return [frame(f, 0, last) for f in values]


def sample(clip, req):
    result = timing(clip)
    last = result["last_frame"]
    all_bones = [str(n) for n in clip.get_skeleton().get_reference_pose().get_bone_names()]
    valid = [b for b in result["tracks"] if b in all_bones]
    bones = req.get("bones", valid or all_bones[:1])
    feet = req.get("feet", [])
    require(all(b in all_bones for b in bones + feet), "Unknown bone in pose query")
    result["invalid_tracks"] = sorted(set(result["tracks"]) - set(all_bones))
    result["poses"] = []
    for f in frames(req, last):
        pose = pose_at(clip, f)
        result["poses"].append(dict(frame=f, bones={
            b: dict(local=transform(pose.get_bone_pose(b)), component=transform(pose.get_bone_pose(b, u.AnimPoseSpaces.WORLD)))
            for b in bones}))
    if req.get("action") == "animation_validate":
        start = frame(req.get("start", 0), 0, last)
        end = frame(req.get("end", last), start, last)
        require(end - start <= 36000, "Limit the validation range")
        result["foot_drift_cm"] = dict.fromkeys(feet, 0.0)
        for f in range(start, end + 1):
            pose = pose_at(clip, f)
            positions = {b: xyz(pose.get_bone_pose(b, u.AnimPoseSpaces.WORLD).translation) for b in [all_bones[0]] + feet}
            if f == start:
                initial = positions
            for b in feet:
                result["foot_drift_cm"][b] = max(result["foot_drift_cm"][b], math.dist(initial[b], positions[b]))
        result["root_displacement_cm"] = [v - w for v, w in zip(positions[all_bones[0]], initial[all_bones[0]])]
        result["interval"] = [start, end]
    return result

def controls(hierarchy):
    return {"controls": [{"name": str(key.name), "type": hierarchy.find_control(key).settings.control_type.name}
                         for key in hierarchy.get_controls()]}


def binding(ls, name):
    choices = [item for item in ls.get_bindings() if item.get_name() == name]
    require(len(choices) == 1, f"Unknown or ambiguous binding {name}")
    return choices[0]


def describe_section(ls, section):
    info = {"type": section.get_class().get_name(),
            "start": section.get_start_frame() if section.has_start_frame() else None,
            "end": section.get_end_frame() if section.has_end_frame() else None}
    if isinstance(section, u.MovieSceneCameraCutSection):
        info["camera"] = ls.resolve_binding_id(section.get_camera_binding_id()).get_name()
    elif isinstance(section, u.MovieSceneSkeletalAnimationSection):
        anim = section.get_editor_property("params").get_editor_property("animation")
        info["clip"] = anim.get_path_name().split(".")[0] if anim else None
    else:
        channels = {}
        for chan in section.get_all_channels():
            if not hasattr(chan, "get_keys"):
                continue
            keys = []
            for key in chan.get_keys():
                value = key.get_value()
                keys.append([key.get_time().frame_number.value, value if isinstance(value, (int, float, bool, str)) else str(value)])
            if keys:
                channels[str(chan.get_name())] = keys
        info["channels"] = channels
    return info


def describe_sequence(ls, req):
    rate = ls.get_display_rate()
    result = dict(fps=rate.numerator / rate.denominator, start=ls.get_playback_start(), end=ls.get_playback_end(),
                  bindings=[], cuts=[], active_camera={})
    for item in ls.get_bindings():
        tracks = [dict(type=track.get_class().get_name(), sections=[describe_section(ls, s) for s in track.get_sections()])
                  for track in item.get_tracks()]
        info = dict(name=item.get_name(), tracks=tracks)
        template = item.get_object_template()
        if isinstance(template, u.CineCameraActor):
            info["focal_length"] = template.get_editor_property("camera_component").get_editor_property("current_focal_length")
        if isinstance(template, u.SkeletalMeshActor):
            mesh = template.skeletal_mesh_component.get_skeletal_mesh_asset()
            info["mesh"] = mesh.get_path_name().split(".")[0] if mesh else None
        result["bindings"].append(info)
    for track in ls.find_tracks_by_type(u.MovieSceneCameraCutTrack):
        result["cuts"].extend(describe_section(ls, s) for s in track.get_sections())
    for f in req.get("frames", []):
        frame(f, result["start"], result["end"] - 1)
        result["active_camera"][f] = next((c["camera"] for c in result["cuts"] if c["start"] <= f < c["end"]), None)
    return result


def rig_keys(ls, item, op, world):
    library = u.ControlRigSequencerLibrary
    blueprint = load(op["rig"], u.ControlRigBlueprint)
    require("-UAssetMotionWorker=" in u.SystemLibrary.get_command_line(), "Rig keys require the offscreen editor worker")
    require(u.LevelSequenceEditorBlueprintLibrary.open_level_sequence(ls), "Cannot open worker Sequencer")
    track = library.find_or_create_control_rig_track(world, ls, blueprint.generated_class(), item)
    require(track, "Unable to bind Control Rig")
    # The editor's set_local_control_rig_* helpers depend on UI selection
    # callbacks. Write the track's actual channels and verify the resulting keys.
    sections = track.get_sections()
    require(len(sections) == 1, "Expected a single rig section")
    channels = {}
    for channel in sections[0].get_all_channels():
        name = re.sub(r"_\d+$", "", str(channel.get_name()))
        channels.setdefault(name, []).append(channel)
    types = {c["name"]: c["type"] for c in controls(blueprint.hierarchy)["controls"]}
    require(op["keys"], "Missing control keys")
    for key in op["keys"]:
        name = key["control"]
        kind = types.get(name)
        require(kind, f"Unknown control {name}")
        f = frame(key["frame"], ls.get_playback_start(), ls.get_playback_end() - 1)
        v = key["value"]
        fields = {}
        if kind in ("POSITION", "SCALE", "ROTATOR", "VECTOR2D"):
            fields[""] = vector(v, 2 if kind == "VECTOR2D" else 3)
        elif kind in ("EULER_TRANSFORM", "TRANSFORM", "TRANSFORM_NO_SCALE"):
            require(v and set(v) <= {"translation", "rotation", "scale"}, "Expected control transform")
            for part in v:
                fields["." + ("Location" if part == "translation" else part.title())] = vector(v[part])
        elif kind == "BOOL":
            require(type(v) is bool, "Expected boolean")
            fields[""] = [v]
        elif kind in ("FLOAT", "SCALE_FLOAT", "INTEGER"):
            fields[""] = [number(v)]
        else:
            raise ValueError(f"Unsupported control type {kind}")
        for suffix, values in fields.items():
            for i, value in enumerate(values):
                label = name + suffix + ("." + "XYZ"[i] if len(values) > 1 else "")
                matches = channels.get(label, [])
                require(len(matches) == 1, f"Cannot resolve unique rig channel {label}")
                channel = matches[0]
                channel.add_key(u.FrameNumber(f), value)
                require(any(k.get_time().frame_number.value == f and math.isclose(k.get_value(), value, abs_tol=1e-5, rel_tol=1e-5)
                            for k in channel.get_keys()), f"Key not written for {label}")


def sequence_edit(ls, op, world):
    kind = op["op"]
    name = op["binding"]
    start, end = ls.get_playback_start(), ls.get_playback_end()
    if kind in ("camera", "character", "bind_actor"):
        require(name and not any(b.get_name() == name for b in ls.get_bindings()), "Duplicate binding")
        if kind == "bind_actor":
            require("-UAssetMotionWorker=" in u.SystemLibrary.get_command_line(), "Supply the saved level for bind_actor")
            actors = [a for a in u.get_editor_subsystem(u.EditorActorSubsystem).get_all_level_actors()
                      if op["actor"] in (a.get_name(), a.get_actor_label(), a.get_path_name())]
            require(len(actors) == 1, "Expected one actor in the specified saved level")
            item = ls.add_possessable(actors[0])
        else:
            item = ls.add_spawnable_from_class(u.CineCameraActor if kind == "camera" else u.SkeletalMeshActor)
            template = item.get_object_template()
            if kind == "character":
                template.skeletal_mesh_component.set_skeletal_mesh_asset(load(op["mesh"], u.SkeletalMesh))
            elif "focal_length" in op:
                template.get_editor_property("camera_component").set_editor_property("current_focal_length", number(op["focal_length"]))
        item.set_name(name)
        return
    item = binding(ls, name)
    if kind == "control_keys":
        rig_keys(ls, item, op, world)
        return
    if kind == "lens":
        camera = item.get_object_template()
        require(isinstance(camera, u.CineCameraActor), "Expected a spawnable cine camera")
        camera.get_editor_property("camera_component").set_editor_property("current_focal_length", number(op["focal_length"]))
        return
    cls = {"clip": u.MovieSceneSkeletalAnimationTrack, "cut": u.MovieSceneCameraCutTrack,
           "transform": u.MovieScene3DTransformTrack}.get(kind)
    require(cls, f"Unknown sequence operation {kind}")
    owner = ls if kind == "cut" else item
    tracks = [t for t in owner.get_tracks() if isinstance(t, cls)]
    track = tracks[0] if tracks else owner.add_track(cls)
    lo = frame(op.get("start", start), start, end - 1)
    hi = frame(op.get("end", end), lo + 1, end)
    sections = track.get_sections()
    if "section" in op:
        section = sections[frame(op["section"], 0, len(sections) - 1)]
    else:
        section = track.add_section()
    section.set_range(lo, hi)
    if kind == "cut":
        template = item.get_object_template()
        require(template is None or isinstance(template, u.CameraActor), "Cut binding must be a camera")
        section.set_camera_binding_id(ls.get_binding_id(item))
    elif kind == "clip":
        clip = load(op["clip"], u.AnimSequence)
        actor = item.get_object_template()
        if isinstance(actor, u.SkeletalMeshActor):
            mesh = actor.skeletal_mesh_component.get_skeletal_mesh_asset()
            require(mesh and mesh.get_editor_property("skeleton") == clip.get_skeleton(), "Incompatible clip skeleton")
        params = section.get_editor_property("params")
        params.set_editor_property("animation", clip)
        section.set_editor_property("params", params)
    elif kind == "transform":
        channels = section.get_all_channels()
        require(len(channels) >= 9, "Transform track lacks channels")
        require(op["keys"], "Missing transform keys")
        for key in op["keys"]:
            f = u.FrameNumber(frame(key["frame"], lo, hi - 1))
            for i, field in enumerate(("translation", "rotation", "scale")):
                if field in key:
                    for axis, value in enumerate(vector(key[field])):
                        channels[i * 3 + axis].add_key(f, value)


def sequencer(req):
    action = req["action"]
    if action == "sequence_inspect":
        return describe_sequence(load(req["asset"], u.LevelSequence), req)
    if req.get("level"):
        require(re.fullmatch(r"(/\w+){2,}", req["level"]), "Use a long level package name")
        require(u.get_editor_subsystem(u.LevelEditorSubsystem).load_level(req["level"]), "Cannot open worker map")
    world = u.get_editor_subsystem(u.UnrealEditorSubsystem).get_editor_world()
    if action == "animation_bake_control_rig":
        ls = load(req["sequence"], u.LevelSequence)
        item = binding(ls, req["binding"])
        skeleton = load(req["skeleton"], u.Skeleton)
        clip = new_clip(req["asset"], skeleton)
        require(any(isinstance(t, u.MovieSceneControlRigParameterTrack) for t in item.get_tracks()), "Binding has no rig")
        require(u.SequencerTools.export_anim_sequence(world, ls, clip, u.AnimSeqExportOption(), item, False),
                "Sequencer bake failed. Check binding, mesh and level")
        require(clip.get_skeleton() == skeleton and clip.data_model_interface.get_num_bone_tracks() > 0,
                "Empty bake or incompatible skeleton")
        return timing(clip)
    ls = (create(req["asset"], u.LevelSequence, u.LevelSequenceFactoryNew()) if action == "sequence_create"
          else load(req["asset"], u.LevelSequence))
    if "fps" in req:
        ls.set_display_rate(u.FrameRate(frame(req["fps"], 1, 240), 1))
    start = frame(req.get("start", 0 if action == "sequence_create" else ls.get_playback_start()), 0, 1000000)
    end = frame(req.get("end", ls.get_playback_end()), start + 1, 1000001)
    ls.set_playback_start(start)
    ls.set_playback_end(end)
    for op in req["operations"]:
        sequence_edit(ls, op, world)
    return describe_sequence(ls, req)


def skeleton_frames(clip, indices, directory, view):
    """Render a fixed-scale orthographic pose comparison without requiring an RHI."""
    import struct
    import zlib

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    bones = hierarchy(clip.get_path_name().split(".")[0])["bones"]
    horizontal, vertical = {"front": (1, 2), "side": (0, 2), "top": (0, 1)}[view]
    poses = []
    for f in indices:
        pose = pose_at(clip, f)
        points = [xyz(pose.get_bone_pose(b["name"], u.AnimPoseSpaces.WORLD).translation) for b in bones]
        poses.append([(p[horizontal], p[vertical]) for p in points])
    xs, ys = zip(*(point for pose in poses for point in pose))
    cx, cy = (max(xs) + min(xs)) / 2, (max(ys) + min(ys)) / 2
    scale = 440 / max(1, max(xs) - min(xs), max(ys) - min(ys))
    paths = []
    for f, points in zip(indices, poses):
        pixels = bytearray(bytes((17, 25, 39)) * 512 * 512)

        def dot(x, y, radius, color):
            for i in range(-radius, radius + 1):
                for j in range(-radius, radius + 1):
                    if i * i + j * j <= radius * radius:
                        pos = 3 * ((y + j) * 512 + x + i)
                        pixels[pos:pos + 3] = color

        joints = [(round(256 + (x - cx) * scale), round(256 - (y - cy) * scale)) for x, y in points]
        for (x, y), bone in zip(joints, bones):
            if bone["parent"] < 0:
                continue
            x0, y0 = joints[bone["parent"]]
            steps = max(1, abs(x - x0), abs(y - y0))
            color = bytes((255, 164, 87) if "_l" in bone["name"].lower() else (80, 207, 220))
            for i in range(steps + 1):
                dot(round(x0 + (x - x0) * i / steps), round(y0 + (y - y0) * i / steps), 1, color)
        for x, y in joints:
            dot(x, y, 2, bytes((240, 244, 250)))
        data = b"".join(b"\x00" + pixels[i:i + 1536] for i in range(0, len(pixels), 1536))
        path = directory / f"pose_{f:06d}.png"
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 512, 512, 8, 2, 0, 0, 0))
                         + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))
        paths.append(str(path))
    return paths


def capture(clip, req, directory):
    indices = frames(req, timing(clip)["last_frame"])
    view = req.get("view", "side")
    require(view in ("front", "side", "top"), "Unknown view")
    if req.get("mesh"):
        mesh = load(req["mesh"], u.SkeletalMesh)
        require(mesh.get_editor_property("skeleton") == clip.get_skeleton(), "Incompatible mesh skeleton")
        poses = []
        for f in indices:
            pose = pose_at(clip, f)
            bones = {}
            for bone in pose.get_bone_names():
                value = transform(pose.get_bone_pose(bone, u.AnimPoseSpaces.WORLD))
                bones[str(bone)] = value["translation"] + value["rotation"] + value["scale"]
            poses.append(bones)
        return dict(mode="mesh", frames=indices, view=view, poses=poses, mesh=req["mesh"])
    paths = skeleton_frames(clip, indices, directory, view)
    return dict(mode="skeleton", frames=indices, images=paths, view=view)


def run(req, directory):
    action = req["action"] = req["action"].removeprefix("stage_")
    path = req["asset"]
    if action == "animation_inspect_skeleton":
        return hierarchy(path)
    if action in ("animation_create_sequence", "animation_set_bone_keys"):
        return author(req)
    if action in ("animation_preview", "animation_validate"):
        return sample(load(path, u.AnimSequence), req)
    if action == "animation_capture_frames":
        return capture(load(path, u.AnimSequence), req, directory)
    if action == "animation_inspect_controls":
        return controls(load(path, u.ControlRigBlueprint).hierarchy)
    if action in ("sequence_create", "sequence_apply", "sequence_inspect", "animation_bake_control_rig"):
        return sequencer(req)
    raise ValueError("Unknown motion action")


def main():
    directory = Path(sys.argv[1])
    try:
        request = json.loads((directory / "request.json").read_text(encoding="utf-8-sig"))
        output = json.dumps(run(request, directory), allow_nan=False)
    except Exception as error:
        u.log_warning(traceback.format_exc())
        output = json.dumps(dict(error=f"{type(error).__name__}: {error}"))
    (directory / "motion.json").write_text(output, encoding="utf-8")


if __name__ == "__main__":
    main()
