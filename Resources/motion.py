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


CHANNELS = ("translation", "rotation", "scale")
IDENTITY = dict(translation=[0, 0, 0], rotation=[0, 0, 0, 1], scale=[1, 1, 1])


def sub(a, b):
    return [x - y for x, y in zip(a, b)]


def cross(a, b):
    return [a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]]


def product(a, b):
    return [a[3]*y + b[3]*x + z for x, y, z in zip(a, b, cross(a, b))] + [
        a[3]*b[3] - sum(x*y for x, y in zip(a[:3], b[:3]))]


def inverse(q):
    return [-q[0], -q[1], -q[2], q[3]]


def rotate(q, point):
    return product(product(q, point + [0]), inverse(q))[:3]


def compose(parent, child):
    p = rotate(parent["rotation"], [x*s for x, s in zip(child["translation"], parent["scale"])])
    return dict(translation=[x+y for x, y in zip(parent["translation"], p)],
                rotation=product(parent["rotation"], child["rotation"]),
                scale=[x*y for x, y in zip(parent["scale"], child["scale"])])


def relative(parent, child):
    q = inverse(parent["rotation"])
    p = rotate(q, sub(child["translation"], parent["translation"]))
    require(all(abs(s) > 1e-8 for s in parent["scale"]), "Singular transform")
    return dict(translation=[x/s for x, s in zip(p, parent["scale"])],
                rotation=product(q, child["rotation"]),
                scale=[x/s for x, s in zip(child["scale"], parent["scale"])])


def angle(a, b):
    dot = sum(x*y for x, y in zip(a, b)) / (math.hypot(*a) * math.hypot(*b))
    return math.degrees(2 * math.acos(min(1, abs(dot))))


def checked_channel(name, value):
    values = vector(value, 4 if name == "rotation" else 3)
    if name == "rotation":
        require(abs(math.hypot(*values) - 1) < 1e-4, "Expected normalized xyzw quaternion")
        return [v / math.hypot(*values) for v in values]
    return values


def curve(keys, last, easing="linear"):
    """Build independent, endpoint-held channels. Missing fields are never reset."""
    require(isinstance(keys, list) and 0 < len(keys) <= last + 1, "Invalid key count")
    require(easing in ("linear", "smooth", "hold"), "Unknown easing")
    points = {}
    previous = -1
    for key in keys:
        require(set(key) <= {"frame", *CHANNELS} and len(key) > 1, "Invalid transform key")
        previous = frame(key["frame"], previous + 1, last)
        for name in CHANNELS:
            if name in key:
                points.setdefault(name, []).append((previous, checked_channel(name, key[name])))

    def evaluate(f):
        from bisect import bisect_right
        result = {}
        for name, samples in points.items():
            i = bisect_right(samples, f, key=lambda pair: pair[0])
            a, x = samples[max(i - 1, 0)]
            b, y = samples[min(i, len(samples) - 1)]
            t = (f - a) / (b - a) if b > a else 0
            if easing == "smooth":
                t = t*t*(3 - 2*t)
            elif easing == "hold":
                t = 0
            result[name] = interpolate(x, y, t, name == "rotation")
        return result
    return evaluate


def followed(spec, last, fps):
    """Sample a moving actor, bone or socket once per clip frame. The result is baked into the edited clip."""
    require(isinstance(spec, dict) and set(spec) <= {"sequence", "binding", "mesh", "clip", "actor", "socket", "offset", "start"},
            "Invalid follow target")
    start = number(spec.get("start", 0))
    mesh = load(spec["mesh"], u.StreamableRenderAsset) if "mesh" in spec else None
    clip = load(spec["clip"], u.AnimSequence) if "clip" in spec else None
    shift = 0
    if "sequence" in spec:
        require(not {"mesh", "clip", "actor"} & set(spec), "A sequence binding supplies its own mesh, clip and motion")
        ls = load(spec["sequence"], u.LevelSequence)
        item = binding(ls, spec["binding"])
        actor = item.get_object_template()
        require(isinstance(actor, u.Actor), "follow requires a spawnable binding")
        tracks = item.get_tracks()
        moves = [s for t in tracks if isinstance(t, u.MovieScene3DTransformTrack) for s in t.get_sections()]
        require(len(moves) <= 1 and not any(isinstance(t, u.MovieScene3DAttachTrack) for t in tracks),
                "follow requires one transform section and no attachment")
        rate = ls.get_display_rate()
        lead = number(start) * rate.denominator / rate.numerator
        if moves:
            # Channels hold display frames. Evaluate at the clip's rate over the whole playback range.
            values = [list(c.evaluate_keys(ls.get_playback_range(), u.FrameRate(fps, 1))) for c in moves[0].get_all_channels()[:9]]
            count = min(map(len, values))
            require(count, "Empty transform track")
            def move(f):
                row = [v[max(0, min(count-1, f + round(lead*fps)))] for v in values]
                q = u.Rotator(roll=row[3], pitch=row[4], yaw=row[5]).quaternion()
                return dict(translation=row[:3], rotation=[q.x, q.y, q.z, q.w], scale=row[6:])
        else:
            move = trajectory(None, last)
        if isinstance(actor, u.SkeletalMeshActor):
            mesh = actor.skeletal_mesh_component.get_skeletal_mesh_asset()
            clips = [s for t in tracks if isinstance(t, u.MovieSceneSkeletalAnimationTrack) for s in t.get_sections()]
            require(len(clips) <= 1, "follow requires at most one animation section. Bake the character first.")
            if clips:
                clip = clips[0].get_editor_property("params").get_editor_property("animation")
                shift = lead - (clips[0].get_start_frame() - ls.get_playback_start()) * rate.denominator / rate.numerator
        elif isinstance(actor, u.StaticMeshActor):
            mesh = actor.static_mesh_component.get_editor_property("static_mesh")
    else:
        move = trajectory(spec.get("actor"), last)
        shift = start / fps
    socket = spec.get("socket")
    place = trajectory(spec.get("offset"), last)
    if socket is None:
        return lambda f: compose(move(f), place(f))
    require(isinstance(socket, str) and mesh, "A socket requires a mesh")
    found = mesh.find_socket(socket)
    local = IDENTITY
    if found:
        q = found.get_editor_property("relative_rotation").quaternion()
        local = dict(translation=xyz(found.get_editor_property("relative_location")), rotation=[q.x, q.y, q.z, q.w],
                     scale=xyz(found.get_editor_property("relative_scale")))
    if isinstance(mesh, u.StaticMesh):
        require(found, "Unknown socket " + socket)
        return lambda f: compose(compose(move(f), local), place(f))
    bone = str(found.get_editor_property("bone_name")) if found else socket
    skeleton = mesh.get_editor_property("skeleton")
    reference = skeleton.get_reference_pose()
    require(bone in {str(b) for b in reference.get_bone_names()}, "Unknown bone or socket " + socket)
    if clip:
        require(clip.get_skeleton() == skeleton, "Incompatible follow clip")
        info = timing(clip)
        def pose(f):
            return pose_at(clip, max(0, min(info["last_frame"], round((f/fps + shift)*info["fps"]))))
    else:
        def pose(f):
            return reference
    return lambda f: compose(compose(compose(move(f), component(pose(f), bone)), local), place(f))


def trajectory(spec, last, fps=None):
    if spec is None:
        return lambda f: IDENTITY
    if isinstance(spec, dict) and "follow" in spec:
        require(fps and set(spec) == {"follow"}, "follow is unavailable for this field")
        return followed(spec["follow"], last, fps)
    keys = spec if isinstance(spec, list) else [dict(spec, frame=0)]
    evaluate = curve(keys, last)
    return lambda f: {**IDENTITY, **evaluate(f)}


def patch_samples(samples, edit, parent=None):
    """Edit a baked track in place. All bounds are inclusive."""
    last = len(samples) - 1
    op = edit["op"]
    keys = edit.get("keys", [])
    lo = frame(edit.get("start", keys[0]["frame"] if keys else 0), 0, last)
    hi = frame(edit.get("end", keys[-1]["frame"] if keys else last), lo, last)
    if op == "warp":
        require(hi > lo, "A warp needs at least two frames")
        target = edit["target"]
        require(target and set(target) <= {"translation", "rotation"}, "Supply target translation or rotation")
        goal = {k: checked_channel(k, v) for k, v in target.items()}
        shift = sub(goal.get("translation", samples[hi]["translation"]), samples[hi]["translation"])
        q = samples[hi]["rotation"]
        delta = product(goal.get("rotation", q), inverse(q))
        for f in range(lo, hi + 1):
            alpha = (f-lo)/(hi-lo)
            alpha = alpha*alpha*(3-2*alpha)
            row = dict(samples[f])
            if "translation" in goal:
                row["translation"] = [x+alpha*d for x, d in zip(row["translation"], shift)]
            if "rotation" in goal:
                row["rotation"] = product(interpolate(IDENTITY["rotation"], delta, alpha, True), row["rotation"])
            samples[f] = row
        return
    if op in ("key", "range", "offset"):
        evaluate = curve(keys, last, edit.get("easing", "linear"))
        require(lo <= keys[0]["frame"] <= keys[-1]["frame"] <= hi, "Key outside edit interval")
        space = edit.get("space", "local")
        require(space in ("local", "component", "world") and (op != "offset" or space == "local"), "Invalid edit space")
        fields = {k["frame"]: set(k) - {"frame"} for k in keys}
        for f in (fields if op == "key" else range(lo, hi + 1)):
            values = evaluate(f)
            if op == "key":
                values = {k: values[k] for k in fields[f]}
            if space != "local":
                base = parent(f, space)
                converted = relative(base, {**compose(base, samples[f]), **values})
                values = {k: converted[k] for k in values}
            elif op == "offset":
                shifted = compose({**IDENTITY, **values}, samples[f])
                if "translation" in values:
                    shifted["translation"] = [x+y for x, y in zip(samples[f]["translation"], values["translation"])]
                values = {k: shifted[k] for k in values}
            samples[f] = {**samples[f], **values}
        return
    require(op in ("delete", "smooth", "retime"), "Unknown track operation")
    channels = edit.get("channels", CHANNELS)
    require(channels and set(channels) <= set(CHANNELS), "Invalid channels")
    old = samples[:]
    if op == "retime":
        a, b = [frame(v, 0, last) for v in edit["source_frames"]]
    else:
        require(op != "delete" or lo > 0 or hi < last, "Cannot remove all samples")
    for f in range(lo, hi + 1):
        if op == "retime":
            x = a + (b-a) * (f-lo) / max(hi-lo, 1)
            i, j, t = math.floor(x), math.ceil(x), x - math.floor(x)
        elif op == "delete":
            i = lo - 1 if lo else hi + 1
            j = hi + 1 if hi < last else i
            t = (f - i) / (j - i) if i != j else 0
        else:
            i, j, t = max(f-1, 0), min(f+1, last), .5
        row = dict(old[f])
        for k in channels:
            v = interpolate(old[i][k], old[j][k], t, k == "rotation")
            row[k] = interpolate(old[f][k], v, .5, k == "rotation") if op == "smooth" else v
        samples[f] = row



def unit(v):
    size = math.hypot(*v)
    require(size > 1e-8, "Degenerate direction or limb")
    return [x/size for x in v]


def aim_quat(a, b):
    a, b = unit(a), unit(b)
    q = cross(a, b) + [1 + sum(x*y for x, y in zip(a, b))]
    if q[3] < 1e-8:
        axis = [1, 0, 0] if abs(a[0]) < .9 else [0, 1, 0]
        return unit(cross(a, axis)) + [0]
    return unit(q)


def solve_joint(a, b, c, target, pole, limits):
    """Two rigid segments, bend measured from full extension."""
    length, lower = math.dist(a, b), math.dist(b, c)
    require(min(length, lower) > 1e-6, "Zero-length limb")
    low, high = vector(limits, 2)
    require(0 <= low <= high <= 180, "Invalid bend limits")
    def reach(deg):
        return math.sqrt(max(0, length**2 + lower**2 + 2*length*lower*math.cos(math.radians(deg))))
    distance = math.dist(a, target)
    direction = unit(sub(target, a) if distance > 1e-6 else sub(b, a))
    d = max(1e-7, min(max(distance, reach(high)), reach(low)))
    lateral = cross(cross(direction, sub(pole, a)), direction)
    if math.hypot(*lateral) < 1e-7:
        lateral = cross(cross(direction, sub(b, a)), direction)
    if math.hypot(*lateral) < 1e-7:
        lateral = cross(direction, [1, 0, 0] if abs(direction[0]) < .9 else [0, 1, 0])
    x = (length**2 - lower**2 + d**2) / (2*d)
    y = math.sqrt(max(0, length**2 - x*x))
    joint = [p+x*i+y*j for p, i, j in zip(a, direction, unit(lateral))]
    end = [p+d*i for p, i in zip(a, direction)]
    return joint, end


def constrain(clip, edit, actor, parents, last):
    tip = edit["bone"]
    look = edit["op"] == "look_at"
    chain = [tip]
    if not look:
        for _ in range(2):
            require(parents[chain[0]], "IK requires a three-bone chain")
            chain.insert(0, parents[chain[0]])
    lo = frame(edit["start"], 0, last)
    hi = frame(edit["end"], lo, last)
    release = frame(edit.get("release", 0), 0, hi-lo)
    weight = number(edit.get("weight", 1))
    require(0 <= weight <= 1, "Invalid constraint weight")
    fps = timing(clip)["fps"]
    require(float(fps).is_integer(), "Constraints require a whole frame rate")
    fps = int(fps)
    support = trajectory(edit.get("support"), last, fps)
    offset = trajectory(edit.get("offset"), last)
    target = trajectory(edit["target"], last, fps) if "target" in edit else None
    target_bone = edit.get("target_bone")
    require(target_bone is None or target_bone in parents, "Unknown target bone")
    require(not (target_bone and target), "Choose a bone or a transform")
    require(not look or target_bone or target, "Missing look-at target")
    pole = trajectory(edit["pole"], last) if "pole" in edit else None
    tracks = {name: [] for name in chain}
    goals = []
    for f in range(last + 1):
        pose = pose_at(clip, f)
        for name in chain:
            tracks[name].append(transform(pose.get_bone_pose(name)))
        if not lo <= f <= hi:
            continue
        def world(name):
            return compose(actor(f), component(pose, name)) if name else actor(f)
        initial = [world(name) for name in chain]
        if f == lo:
            anchor = relative(support(f), initial[-1])
        base = world(target_bone) if target_bone else compose(support(f), target(f) if target else anchor)
        goal = compose(base, offset(f))
        goals.append(goal["translation"])
        parent_rotation = world(parents[chain[0]])["rotation"]
        if look:
            axis = rotate(initial[0]["rotation"], vector(edit.get("axis", [1, 0, 0])))
            rotations = [product(aim_quat(axis, sub(goals[-1], initial[0]["translation"])), initial[0]["rotation"])]
        else:
            a, b, c = [v["translation"] for v in initial]
            joint, end = solve_joint(a, b, c, goals[-1], pole(f)["translation"] if pole else b, edit.get("bend", [0, 180]))
            rotations = [product(aim_quat(sub(b, a), sub(joint, a)), initial[0]["rotation"]),
                         product(aim_quat(sub(c, b), sub(end, joint)), initial[1]["rotation"]),
                         goal["rotation"] if edit.get("align") else initial[2]["rotation"]]
        strength = weight * (min(1, (hi-f)/release) if release else 1)
        for name, q in zip(chain, rotations):
            local = tracks[name][-1]
            local["rotation"] = interpolate(local["rotation"], product(inverse(parent_rotation), q), strength, True)
            parent_rotation = q
    for name in chain:
        write_samples(clip, name, tracks[name])
    report = dict(bone=tip, start=lo, end=hi)
    if not look:
        errors = [math.dist(compose(actor(f), component(pose_at(clip, f), tip))["translation"], goal)
                  for f, goal in enumerate(goals, lo)]
        report.update(residual_cm=errors, max_error_cm=max(errors))
    return report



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
    tracks = req.get("tracks", [])
    edits = req.get("edits", [])
    require(isinstance(tracks, list) and isinstance(edits, list) and (tracks or edits)
            and (len(tracks) + len(edits)) * (count + 1) <= 2000000, "Invalid track or edit count")
    require(not (fresh and edits), "Range edits require a saved clip")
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
    actor = trajectory(req.get("actor"), count)
    constraints = []
    if edits:
        parents = parent_map(clip)
        for edit in edits:
            bone = edit["bone"]
            require(bone in bones, "Unknown bone " + bone)
            seen.add(bone)
            if edit["op"] == "warp":
                require(parents[bone] is None, "A trajectory warp requires the root")
            if edit["op"] in ("ik", "look_at"):
                constraints.append(constrain(clip, edit, actor, parents, count))
                continue
            def parent(f, space):
                p = parents[bone]
                base = component(pose_at(clip, f), p) if p else IDENTITY
                return compose(actor(f), base) if space == "world" else base
            samples = [transform(pose_at(clip, f).get_bone_pose(bone)) for f in range(count + 1)]
            patch_samples(samples, edit, parent)
            write_samples(clip, bone, samples)
    result = sample(clip, dict(frames=[0, count], bones=sorted(seen), actor=req.get("actor")))
    if constraints:
        result["constraints"] = constraints
    return result


def parent_map(clip):
    bones = hierarchy(clip.get_path_name().split(".")[0])["bones"]
    return {b["name"]: bones[b["parent"]]["name"] if b["parent"] >= 0 else None for b in bones}


def write_samples(clip, bone, samples):
    ctrl = clip.controller
    if not clip.data_model_interface.is_valid_bone_track_name(bone):
        require(ctrl.add_bone_curve(bone, False), "Cannot add bone " + bone)
    arrays = [[cls(*s[k]) for s in samples] for k, cls in zip(CHANNELS, (u.Vector, u.Quat, u.Vector))]
    require(ctrl.set_bone_track_keys(bone, *arrays, False), "Cannot update " + bone)


def component(pose, bone):
    return transform(pose.get_bone_pose(bone, u.AnimPoseSpaces.WORLD))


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
    actor = trajectory(req.get("actor"), last)
    for f in frames(req, last):
        pose = pose_at(clip, f)
        result["poses"].append(dict(frame=f, bones={
            b: dict(local=transform(pose.get_bone_pose(b)), component=component(pose, b),
                    world=compose(actor(f), component(pose, b)))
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
        if any(k in req for k in ("contacts", "thresholds", "checks")):
            result.update(diagnose(req, result, all_bones, actor, lambda f, names: evaluated(clip, f, names)))
    return result


def evaluated(clip, f, names):
    pose = pose_at(clip, f)
    return {b: component(pose, b) for b in names}

def geometry_check(spec, root, last):
    """Return participating bones, units and a nonnegative error function."""
    kind = spec["kind"]
    if kind == "root_motion_consistency":
        expected = trajectory(spec["target"], last)
        return [root], "cm", lambda f, p: math.dist(p[0], expected(f)["translation"])
    names = spec["bones"]
    require(isinstance(names, list) and len(set(names)) == len(names), "Use distinct bones")
    if kind in ("stretch", "self_intersection"):
        distance = number(spec["distance_cm"])
        require(len(names) == 2 and distance > 0, "Supply two bones and positive distance_cm")
        # Minimum separation of proxy spheres, or maximum length of a limb.
        sign = 1 if kind == "stretch" else -1
        return names, "cm", lambda f, p: max(0, sign * (math.dist(*p) - distance))
    require(len(names) == 3, "Supply three bones")
    if kind == "joint_limits":
        lo, hi = vector(spec["bend"], 2)
        require(0 <= lo <= hi <= 180, "Invalid bend limits")

        def joint_error(f, points):
            a, b, c = points
            dot = sum(x*y for x, y in zip(unit(sub(b, a)), unit(sub(c, b))))
            bend = math.degrees(math.acos(max(-1, min(1, dot))))
            return max(lo-bend, bend-hi, 0)
        return names, "deg", joint_error
    require(kind == "balance", "Unknown geometry check")

    def support_distance(f, points):
        center, left, right = [p[:2] for p in points]
        line = sub(right, left)
        projection = sum(x*y for x, y in zip(line, sub(center, left))) / max(1e-12, math.hypot(*line)**2)
        return math.dist(center, interpolate(left, right, max(0, min(1, projection))))
    return names, "cm", support_distance


def diagnose(req, info, bones, actor, evaluate):
    start, end = info["interval"]
    fps, last = info["fps"], info["last_frame"]
    limits = req.get("thresholds", {})
    allowed = {"speed_cm_s", "acceleration_cm_s2", "rotation_deg", "loop_cm", "loop_deg"}
    require(isinstance(limits, dict) and set(limits) <= allowed and all(number(v) >= 0 for v in limits.values()),
            "Invalid motion thresholds")
    checks = []
    watched = set(req.get("bones", req.get("feet") or [bones[0]]))
    for c in req.get("contacts", []):
        kind = c["kind"]
        require(kind in ("plant", "grip", "ground"), "Expected plant, grip or ground")
        lo = frame(c.get("start", start), start, end)
        hi = frame(c.get("end", end), lo, end)
        tolerance = number(c.get("tolerance_cm", 1))
        require(tolerance >= 0 and (kind != "grip" or "target" in c), "Supply a grip target and nonnegative tolerance")
        watched.add(c["bone"])
        checks.append(dict(bone=c["bone"], kind=kind, lo=lo, hi=hi, tolerance=tolerance,
                           support=trajectory(c.get("support"), last, int(fps)),
                           target=trajectory(c["target"], last, int(fps)) if "target" in c else None))
    geometry = []
    available = set()
    for spec in req.get("checks", []):
        names, units, measure = geometry_check(spec, bones[0], last)
        tolerance = number(spec.get("tolerance", 0))
        require(tolerance >= 0, "Expected nonnegative tolerance")
        lo = frame(spec.get("start", start), start, end)
        hi = frame(spec.get("end", end), lo, end)
        watched.update(names)
        available.add(spec["kind"])
        geometry.append((spec["kind"], names, units, measure, tolerance, lo, hi))
    require(watched <= set(bones) and (len(geometry) + len(checks) + len(watched)) * (end-start+1) <= 1000000,
            "Unknown bone or excessive validation workload")
    findings, peaks, latest = [], {}, {}

    def record(name, bone, f, value, threshold, unit, index=None):
        value = abs(value)
        label = f"{bone}.{name}" + (f".{index}" if index is not None else "")
        peaks[label] = max(peaks.get(label, 0), value)
        if value <= threshold:
            return
        prev = latest.get(label)
        if prev and prev["end"] == f - 1:
            prev.update(end=f, measured=max(prev["measured"], value))
        else:
            require(len(findings) < 10000, "Too many findings, narrow the interval")
            prev = dict(check=name, bone=bone, start=f, end=f, measured=value, threshold=threshold, unit=unit)
            if index is not None:
                prev["geometry" if name in available else "contact"] = index
            findings.append(prev)
            latest[label] = prev
        prev["severity"] = "error" if prev["measured"] > 2 * threshold else "warning"

    velocity = {}
    for f in range(start, end + 1):
        current = {b: compose(actor(f), t) for b, t in evaluate(f, sorted(watched)).items()}
        if f == start:
            initial = current
        for i, c in enumerate(checks):
            if not c["lo"] <= f <= c["hi"]:
                continue
            b = c["bone"]
            local = relative(c["support"](f), current[b])["translation"]
            if f == c["lo"]:
                c["anchor"] = local
            target = c["target"](f)["translation"] if c["target"] else c["anchor"]
            if c["kind"] == "ground":
                z = local[2] - (target[2] if c["target"] else 0)
                name, value = ("floating" if z > 0 else "penetration"), abs(z)
            elif c["kind"] == "plant":
                name, value = "slide", math.dist(local[:2], target[:2])
            else:
                name, value = "missed_grip", math.dist(local, target)
            record(name, b, f, value, c["tolerance"], "cm", i)
        for i, (kind, names, units, measure, tolerance, lo, hi) in enumerate(geometry):
            if lo <= f <= hi:
                error = measure(f, [current[b]["translation"] for b in names])
                record(kind, names[1] if kind == "joint_limits" else names[0], f, error, tolerance, units, i)
        for b, row in current.items():
            if f > start:
                v = [x*fps for x in sub(row["translation"], previous[b]["translation"])]
                if "speed_cm_s" in limits:
                    record("speed", b, f, math.hypot(*v), limits["speed_cm_s"], "cm/s")
                if "acceleration_cm_s2" in limits and b in velocity:
                    record("acceleration", b, f, math.dist(v, velocity[b])*fps, limits["acceleration_cm_s2"], "cm/s²")
                if "rotation_deg" in limits:
                    record("rotation", b, f, angle(row["rotation"], previous[b]["rotation"]), limits["rotation_deg"], "deg")
                velocity[b] = v
            if f == end:
                if "loop_cm" in limits:
                    record("loop_position", b, f, math.dist(row["translation"], initial[b]["translation"]), limits["loop_cm"], "cm")
                if "loop_deg" in limits:
                    record("loop_rotation", b, f, angle(row["rotation"], initial[b]["rotation"]), limits["loop_deg"], "deg")
        previous = current
    optional = {"self_intersection", "balance", "joint_limits", "stretch", "root_motion_consistency"}
    return dict(findings=findings, peaks=peaks, unavailable=sorted(optional - available),
                estimates=sorted(available - {"root_motion_consistency"}))



def control_pose(hierarchy, key):
    settings = hierarchy.find_control(key).settings
    kind = settings.control_type.name
    row = dict(name=str(key.name), type=kind, local=transform(hierarchy.get_local_transform(key)),
               component=transform(hierarchy.get_global_transform(key)), parents=[])
    for parent in hierarchy.get_parents(key):
        weight = hierarchy.get_parent_weight(key, parent)
        row["parents"].append(dict(name=str(parent.name), type=parent.type.name,
                                   weights=[weight.location, weight.rotation, weight.scale]))
    row["limits"] = [[flag.minimum, flag.maximum] for flag in settings.limit_enabled]
    if kind in ("FLOAT", "SCALE_FLOAT", "INTEGER"):
        convert = (hierarchy.get_int_from_control_value if kind == "INTEGER" else hierarchy.get_float_from_control_value)
        row.update(value=convert(hierarchy.get_control_value(key)), minimum=convert(settings.minimum_value),
                   maximum=convert(settings.maximum_value))
    return row


def controls(hierarchy):
    return {"controls": [control_pose(hierarchy, key) for key in hierarchy.get_controls()]}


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


def evaluate_scene_frame(f):
    params = u.MovieSceneSequencePlaybackParams()
    params.set_editor_property("frame", u.FrameTime(u.FrameNumber(f), 0.0))
    params.set_editor_property("position_type", u.MovieScenePositionType.FRAME)
    u.LevelSequenceEditorBlueprintLibrary.set_global_position(params)


def rig_for_binding(ls, item):
    matches = [p.control_rig for p in u.ControlRigSequencerLibrary.get_control_rigs(ls)
               if p.track in item.get_tracks()]
    require(len(matches) == 1, "Expected one rig on " + item.get_name())
    return matches[0]


def rig_space_value(ls, item, name, f, space, value):
    require(space in ("world", "component") and value and set(value) <= set(CHANNELS),
            "Expected a component or world transform")
    evaluate_scene_frame(f)
    hierarchy = rig_for_binding(ls, item).get_hierarchy()
    key = next(k for k in hierarchy.get_controls() if str(k.name) == name)
    local = transform(hierarchy.get_local_transform(key))
    current = transform(hierarchy.get_global_transform(key))
    if space == "world":
        objects = u.LevelSequenceEditorBlueprintLibrary.get_bound_objects(ls.get_binding_id(item))
        require(len(objects) == 1 and isinstance(objects[0], u.Actor), "Expected one evaluated actor")
        current = compose(transform(objects[0].get_actor_transform()), current)
    # Derive the effective parent including rig offsets and the evaluated space.
    require(all(abs(s) > 1e-8 for s in local["scale"]), "Singular control scale")
    parent = dict(rotation=product(current["rotation"], inverse(local["rotation"])),
                  scale=[a/b for a, b in zip(current["scale"], local["scale"])], translation=[0, 0, 0])
    parent["translation"] = sub(current["translation"], compose(parent, local)["translation"])
    target = relative(parent, {**current, **{k: checked_channel(k, v) for k, v in value.items()}})
    if "rotation" in value:
        r = u.Quat(*target["rotation"]).rotator()
        target["rotation"] = [r.roll, r.pitch, r.yaw]
    return {k: target[k] for k in value}


def bake_binding(ls, item, world):
    template = item.get_object_template()
    require(isinstance(template, u.SkeletalMeshActor), "Matching requires a spawnable character")
    mesh = template.skeletal_mesh_component.get_skeletal_mesh_asset()
    require(mesh and ls.get_playback_end()-ls.get_playback_start() <= 3600, "Invalid mesh or excessive evaluation range")
    clip = new_clip("/Game/__AgentPreview_" + uuid.uuid4().hex, mesh.get_editor_property("skeleton"))
    require(u.SequencerTools.export_anim_sequence(world, ls, clip, u.AnimSeqExportOption(), item, False),
            "Could not evaluate " + item.get_name())
    return clip, timing(clip)


def pole_position(pose, pair, bones):
    """Place a pole control in the limb's bend plane, away from the line between its ends."""
    names = pair["pole"]
    require(isinstance(names, list) and len(names) == 3 and set(names) <= bones, "pole requires three rig bones")
    distance = number(pair.get("distance", 50))
    require(distance > 0, "pole distance must be positive")
    a, b, c = [component(pose, n)["translation"] for n in names]
    line = unit(sub(c, a))
    along = sum(x*y for x, y in zip(sub(b, a), line))
    bend = sub(b, [p + along*d for p, d in zip(a, line)])
    if math.hypot(*bend) < .05:
        require("axis" in pair, "The limb is straight. Supply axis as the bend direction in the middle bone's space.")
        bend = rotate(component(pose, names[1])["rotation"], vector(pair["axis"]))
    return [p + distance*d for p, d in zip(b, unit(bend))]


def face_controls(op):
    """Expand timed visemes and expressions to rig control keys. Unlisted mapped shapes return to rest."""
    mapping = op["mapping"]
    require(isinstance(mapping, dict) and mapping and isinstance(op["keys"], list) and op["keys"], "Missing face mapping or keys")
    routes = {}
    for shape, entry in mapping.items():
        entry = dict(control=entry) if isinstance(entry, str) else entry
        require(isinstance(entry, dict) and set(entry) <= {"control", "channel", "axis", "scale", "rest"}, "Invalid mapping for " + shape)
        require("channel" not in entry or entry["channel"] in CHANNELS and "axis" in entry, "A transform channel requires an axis")
        require(entry.get("axis", "X") in ("X", "Y", "Z"), "axis must be X, Y or Z")
        routes[shape] = entry
    slots = [(e["control"], e.get("channel"), e.get("axis")) for e in routes.values()]
    require(len(set(slots)) == len(slots), "Two shapes drive the same control axis")
    controls = {}
    for key in op["keys"]:
        values = key.get("values", {})
        missing = sorted(set(values) - set(routes))
        require(not missing, "Unmapped shapes: " + ", ".join(missing))
        for shape, entry in routes.items():
            amount = number(entry.get("rest", 0)) + number(values.get(shape, 0)) * number(entry.get("scale", 1))
            row = controls.setdefault((entry["control"], key["frame"]), {})
            row[(entry.get("channel"), entry.get("axis"))] = amount
    result = []
    for (control, f), row in controls.items():
        if (None, None) in row:
            require(len(row) == 1, "Mix of scalar and axis mappings on " + control)
            result.append(dict(control=control, frame=f, value=row[(None, None)]))
            continue
        for (channel, axis), amount in row.items():
            result.append(dict(control=control, frame=f, component=dict(channel=channel, axis="XYZ".index(axis)), value=amount))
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
    types = {str(k.name): blueprint.hierarchy.find_control(k).settings.control_type.name
             for k in blueprint.hierarchy.get_controls()}
    require(op["keys"], "Missing control keys")
    for key in op["keys"]:
        name = key["control"]
        kind = types.get(name)
        require(kind, f"Unknown control {name}")
        f = frame(key["frame"], ls.get_playback_start(), ls.get_playback_end() - 1)
        v = key["value"]
        matches_pose = []
        if "match" in key:
            require(kind == "BOOL" and isinstance(key["match"], list) and 0 < len(key["match"]) <= 32,
                    "Supply ordered bone-to-control matches on a boolean switch")
            clip, info = bake_binding(ls, item, world)
            rate = ls.get_display_rate()
            index = round((f - ls.get_playback_start()) * info["fps"] * rate.denominator / rate.numerator)
            pose = pose_at(clip, frame(index, 0, info["last_frame"]))
            bones = {str(b) for b in pose.get_bone_names()}
            for pair in key["match"]:
                require("pole" in pair or pair["bone"] in bones, "Unknown rig bone " + str(pair.get("bone")))
                if "pole" in pair:
                    matches_pose.append(dict(control=pair["control"], frame=f, space="component",
                                             value=dict(translation=pole_position(pose, pair, bones))))
                    continue
                target = component(pose, pair["bone"])
                if "offset" in pair:
                    target = compose(target, trajectory(pair["offset"], f)(f))
                matches_pose.append(dict(control=pair["control"], frame=f, space="component",
                                         value={k: target[k] for k in pair.get("channels", ["translation", "rotation"])}))
        if key.get("space", "local") != "local":
            require(kind in ("EULER_TRANSFORM", "TRANSFORM", "TRANSFORM_NO_SCALE"), "Expected a transform control")
            v = rig_space_value(ls, item, name, f, key["space"], v)
        fields = {}
        if "component" in key:
            part, axis = key["component"]["channel"], key["component"]["axis"]
            whole = kind in ("EULER_TRANSFORM", "TRANSFORM", "TRANSFORM_NO_SCALE")
            require(whole == bool(part) and kind not in ("BOOL", "FLOAT", "SCALE_FLOAT", "INTEGER"), "Mapping does not fit control " + name)
            label = name + ("." + ("Location" if part == "translation" else part.title()) if part else "") + "." + "XYZ"[axis]
            matches = channels.get(label, [])
            known = sorted(c for c in channels if c == name or c.startswith(name + "."))
            require(len(matches) == 1, f"Control has no single channel {label}. Available: {', '.join(known)}")
            matches[0].add_key(u.FrameNumber(f), number(v))
            continue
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
        if matches_pose:
            rig_keys(ls, item, dict(op, keys=matches_pose), world)


def sequence_edit(ls, op, world):
    kind = op["op"]
    name = op["binding"]
    start, end = ls.get_playback_start(), ls.get_playback_end()
    if kind in ("camera", "character", "prop", "bind_actor"):
        require(name and not any(b.get_name() == name for b in ls.get_bindings()), "Duplicate binding")
        if kind == "bind_actor":
            require("-UAssetMotionWorker=" in u.SystemLibrary.get_command_line(), "Supply the saved level for bind_actor")
            actors = [a for a in u.get_editor_subsystem(u.EditorActorSubsystem).get_all_level_actors()
                      if op["actor"] in (a.get_name(), a.get_actor_label(), a.get_path_name())]
            require(len(actors) == 1, "Expected one actor in the specified saved level")
            item = ls.add_possessable(actors[0])
        else:
            item = ls.add_spawnable_from_class({"camera": u.CineCameraActor, "prop": u.StaticMeshActor}.get(kind, u.SkeletalMeshActor))
            template = item.get_object_template()
            if kind == "character":
                template.skeletal_mesh_component.set_skeletal_mesh_asset(load(op["mesh"], u.SkeletalMesh))
            elif kind == "prop":
                part = template.static_mesh_component
                part.set_editor_property("mobility", u.ComponentMobility.MOVABLE)
                part.set_editor_property("static_mesh", load(op["mesh"], u.StaticMesh))
            elif "focal_length" in op:
                template.get_editor_property("camera_component").set_editor_property("current_focal_length", number(op["focal_length"]))
        item.set_name(name)
        return
    item = binding(ls, name)
    if kind == "channel_keys":
        tracks = item.get_tracks()
        track = tracks[frame(op["track"], 0, len(tracks)-1)]
        require(isinstance(track, (u.MovieScene3DTransformTrack, u.MovieSceneControlRigParameterTrack)),
                "Expected a transform or Control Rig track")
        sections = track.get_sections()
        section = sections[frame(op["section"], 0, len(sections)-1)]
        matches = [c for c in section.get_all_channels() if str(c.get_name()) == op["channel"]]
        require(len(matches) == 1, "Missing or ambiguous channel")
        channel = matches[0]
        require(isinstance(op["keys"], list) and op["keys"], "Missing channel edits")
        for spec in op["keys"]:
            f = frame(spec["frame"], start, end-1)
            existing = [k for k in channel.get_keys() if k.get_time().frame_number.value == f]
            require(len(existing) <= 1, "Multiple keys at display frame")
            if spec.get("delete"):
                require(existing and set(spec) == {"frame", "delete"}, "Expected a single key to delete")
                channel.remove_key(existing[0])
                continue
            value = spec["value"]
            if type(value) is not bool:
                number(value)
            if existing:
                key = existing[0]
                key.set_value(value)
            else:
                key = channel.add_key(u.FrameNumber(f), value)
            if "interpolation" in spec:
                mode = {"linear": u.RichCurveInterpMode.RCIM_LINEAR, "hold": u.RichCurveInterpMode.RCIM_CONSTANT,
                        "cubic": u.RichCurveInterpMode.RCIM_CUBIC}[spec["interpolation"]]
                key.set_interpolation_mode(mode)
            if "tangents" in spec:
                arrive, leave = vector(spec["tangents"], 2)
                key.set_interpolation_mode(u.RichCurveInterpMode.RCIM_CUBIC)
                key.set_tangent_mode(u.RichCurveTangentMode.RCTM_BREAK)
                key.set_arrive_tangent(arrive)
                key.set_leave_tangent(leave)
        return
    if kind == "control_keys":
        rig_keys(ls, item, op, world)
        return
    if kind == "face_keys":
        rig_keys(ls, item, dict(op, keys=face_controls(op)), world)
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


def preview_scene(ls, req, directory):
    editor = u.LevelSequenceEditorBlueprintLibrary
    result = describe_sequence(ls, req)
    world = u.get_editor_subsystem(u.UnrealEditorSubsystem).get_editor_world()
    bakes = {}
    # Bound components can keep the previous tick's bone buffer. Evaluate each
    # skeletal binding through Sequencer's exporter into a transient clip.
    for item in ls.get_bindings():
        template = item.get_object_template()
        if not isinstance(template, u.SkeletalMeshActor):
            continue
        bakes[item.get_name()] = bake_binding(ls, item, world)
    require(editor.open_level_sequence(ls), "Cannot evaluate this Level Sequence")
    rigs = []
    for binding_name, names in req.get("controls", {}).items():
        item = binding(ls, binding_name)
        rig = rig_for_binding(ls, item)
        hierarchy = rig.get_hierarchy()
        keys = {str(k.name): k for k in hierarchy.get_controls()}
        require(names and set(names) <= set(keys), "Unknown or empty rig control selection")
        rigs.append((binding_name, rig, hierarchy, [keys[n] for n in names]))
    options = req.get("render")
    require(options is None or isinstance(options, dict), "render must be an object")
    requested = frames(req, ls.get_playback_end()-1)
    view = req.get("view")
    if options is None:
        missing = ["materials", "lighting", "collision", "video"]
    else:
        missing = [name for name in ("collision", "video") if not options.get(name)]
        if options.get("video"):
            steps = {b - a for a, b in zip(requested, requested[1:])}
            require(len(steps) == 1 and min(steps) > 0, "Video requires two or more evenly spaced ascending frames")
        render_scene(directory, op="open", options=options, lights=not req.get("level"), empty=not req.get("level"))
    result.update(samples=[], images=[], mode="diagnostic" if options is None else "rendered", unavailable=missing)
    poses = []
    for f in requested:
        evaluate_scene_frame(f)
        # A second call at the same time forces evaluation before reading bound components.
        evaluate_scene_frame(f)
        actors = {}
        lines = []
        for item in ls.get_bindings():
            objects = editor.get_bound_objects(ls.get_binding_id(item))
            for obj in objects:
                if not isinstance(obj, u.Actor):
                    continue
                label = item.get_name()
                row = actors[label] = dict(transform=transform(obj.get_actor_transform()))
                if isinstance(obj, u.CameraActor):
                    row["fov"] = obj.get_editor_property("camera_component").get_editor_property("field_of_view")
                for sk in obj.get_components_by_class(u.SkeletalMeshComponent):
                    if not sk.get_skeletal_mesh_asset():
                        continue
                    names = [str(sk.get_bone_name(i)) for i in range(sk.get_num_bones())]
                    if label in bakes:
                        clip, info = bakes[label]
                        index = round((f - result["start"]) * info["fps"] / result["fps"])
                        pose = pose_at(clip, frame(index, 0, info["last_frame"]))
                        space = transform(sk.get_world_transform())
                        bones = {n: compose(space, component(pose, n)) for n in names}
                    else:
                        bones = {n: transform(sk.get_socket_transform(n)) for n in names}
                    row["bones"] = {n: bones[n] for n in req.get("bones", names) if n in bones}
                    for n in names:
                        parent = str(sk.get_parent_bone(n))
                        if parent in bones:
                            lines.append((bones[n]["translation"], bones[parent]["translation"]))
                if "bones" not in row and "fov" not in row:
                    p = row["transform"]["translation"]
                    for axis in range(3):
                        lines.append((p, [v + (10 if i == axis else 0) for i, v in enumerate(p)]))
        for label, rig, hierarchy, keys in rigs:
            require(label in actors, "Missing rig actor at frame " + str(f))
            rows = actors[label]["controls"] = {}
            for key in keys:
                row = control_pose(hierarchy, key)
                if row["type"] == "BOOL":
                    row["value"] = u.ControlRigSequencerLibrary.get_local_control_rig_bool(
                        ls, rig, key.name, u.FrameNumber(f))
                row["world"] = compose(actors[label]["transform"], row["component"])
                rows[row["name"]] = row
        camera = req.get("camera", result["active_camera"].get(f))
        result["samples"].append(dict(frame=f, camera=camera, actors=actors))
        if options is not None or view and req.get("capture"):
            shot = camera_view(view) if view else None
            if shot is None:
                require(camera in actors and "fov" in actors[camera], "Camera binding not evaluated at frame " + str(f))
                shot = actors[camera]
        if options is not None:
            place = shot["transform"]
            rotation = u.Quat(*place["rotation"]).rotator()
            name = f"render_{f:06d}.png"
            result["failed_materials"] = render_scene(directory, op="frame", file=name, fov=shot["fov"], location=place["translation"],
                         rotation=[rotation.pitch, rotation.yaw, rotation.roll])["failed_materials"]
            result["images"].append(str(directory / name))
        elif view and req.get("capture"):
            poses.append(project_scene(shot, lines))
            path = directory / f"scene_{f:06d}.png"
            save_rgb(path, poses[-1], 640, 360)
            result["images"].append(str(path))
        elif req.get("capture"):
            require(camera in actors and "fov" in actors[camera], "Camera binding not evaluated at frame " + str(f))
            poses.append(project_scene(actors[camera], lines))
            path = directory / f"scene_{f:06d}.png"
            save_rgb(path, poses[-1], 640, 360)
            result["images"].append(str(path))
    if options is not None and options.get("video"):
        render_scene(directory, op="video", file="sequence.avi", fps=result["fps"] / (requested[1] - requested[0]))
        result["video"] = str(directory / "sequence.avi")
    if len(poses) > 1:
        width = min(4, len(poses))
        sheet = bytearray(width*640*360*3*math.ceil(len(poses)/width))
        for i, pixels in enumerate(poses):
            for row in range(360):
                offset = ((i//width*360 + row)*width + i%width)*1920
                sheet[offset:offset+1920] = pixels[row*1920:(row+1)*1920]
        path = directory / "contact_sheet.png"
        save_rgb(path, sheet, width*640, math.ceil(len(poses)/width)*360)
        result["images"].append(str(path))
    return result


def render_scene(directory, **command):
    reply = directory / "render_result.json"
    reply.unlink(missing_ok=True)
    (directory / "render.json").write_text(json.dumps(command), encoding="utf-8")
    u.SystemLibrary.execute_console_command(None, "UAssetAgent.RenderScene")
    require(reply.exists(), "Scene rendering is unavailable")
    result = json.loads(reply.read_text(encoding="utf-8"))
    require(result["ok"], result.get("error"))
    return result


def camera_view(view):
    require(isinstance(view, dict), "view must be an object")
    location = vector(view.get("location", [0, -350, 120]))
    target = vector(view.get("look_at", [0, 0, 90]))
    require(math.dist(location, target) > .1, "view location and look_at must differ")
    fov = view.get("fov", 60)
    number(fov)
    require(5 <= fov <= 170, "view fov must be 5 to 170 degrees")
    rotation = u.MathLibrary.find_look_at_rotation(u.Vector(*location), u.Vector(*target)).quaternion()
    return dict(fov=fov, transform=dict(IDENTITY, translation=location, rotation=[rotation.x, rotation.y, rotation.z, rotation.w]))


def project_scene(camera, lines):
    pixels = bytearray(bytes((17, 25, 39)) * 640 * 360)
    focal = 320 / math.tan(math.radians(camera["fov"])/2)
    def project(p):
        x, y, z = relative(camera["transform"], dict(IDENTITY, translation=p))["translation"]
        if x > 1:
            return (320 + focal*y/x, 180 - focal*z/x)
    for start, end in lines:
        a, b = project(start), project(end)
        if a is None or b is None:
            continue
        count = min(2048, max(1, math.ceil(math.dist(a, b))))
        for i in range(count+1):
            x, y = map(round, interpolate(a, b, i/count))
            if 0 <= x < 640 and 0 <= y < 360:
                offset = (640*y + x)*3
                pixels[offset:offset+3] = bytes((95, 220, 205))
    return pixels


def sequencer(req, directory):
    action = req["action"]
    if action == "sequence_inspect":
        return describe_sequence(load(req["asset"], u.LevelSequence), req)
    if req.get("level"):
        require(re.fullmatch(r"(/\w+){2,}", req["level"]), "Use a long level package name")
        require(u.get_editor_subsystem(u.LevelEditorSubsystem).load_level(req["level"]), "Cannot open worker map")
    world = u.get_editor_subsystem(u.UnrealEditorSubsystem).get_editor_world()
    if action == "sequence_preview":
        ls = load(req["asset"], u.LevelSequence)
        for op in req.get("operations", []):
            sequence_edit(ls, op, world)
        return preview_scene(ls, req, directory)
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


def save_rgb(path, pixels, width, height):
    import struct
    import zlib

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    stride = width*3
    data = b"".join(b"\x00" + pixels[i:i + stride] for i in range(0, len(pixels), stride))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))


def skeleton_frames(clip, indices, directory, view):
    """Render a fixed-scale orthographic pose comparison without requiring an RHI."""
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
        path = directory / f"pose_{f:06d}.png"
        save_rgb(path, pixels, 512, 512)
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


def find_clips(req):
    source = load(req["asset"], (u.AnimSequence, u.Skeleton))
    sk = source if isinstance(source, u.Skeleton) else source.get_skeleton()
    root = str(sk.get_reference_pose().get_bone_names()[0])
    candidates = req.get("candidates")
    if candidates is None:
        folder = req["folder"]
        require(re.fullmatch(r"(/\w+)+", folder), "Specify a content folder")
        registry = u.AssetRegistryHelpers.get_asset_registry()
        registry.scan_paths_synchronous([folder])
        candidates = sorted(str(a.package_name) for a in registry.get_assets_by_path(folder, recursive=True)
                            if str(a.asset_class_path.asset_name) == "AnimSequence")
    require(isinstance(candidates, list) and len(candidates) <= 128, "Narrow search to 128 sequences")
    ranges = req.get("ranges", {})
    for k, bounds in ranges.items():
        low, high = vector(bounds, 2)
        require(k in ("duration", "travel_cm", "speed_cm_s", "turn_deg") and low <= high, "Invalid clip range")
    matches = []
    for path in candidates:
        clip = load(path, u.AnimSequence)
        if clip.get_skeleton() != sk:
            continue
        info = timing(clip)
        if not info["duration"]:
            continue
        a, b = [component(pose_at(clip, f), root) for f in (0, info["last_frame"])]
        travel = math.dist(a["translation"], b["translation"])
        row = dict(asset=path, duration=info["duration"], travel_cm=travel, speed_cm_s=travel/info["duration"],
                   turn_deg=angle(a["rotation"], b["rotation"]))
        if all(lo <= row[k] <= hi for k, (lo, hi) in ranges.items()):
            matches.append(row)
    return dict(matches=matches, scanned=len(candidates))


def mirrored_delta(value, source, target):
    # Reflect the local reference-relative offset across Y (symmetric skeletons).
    delta = relative(source, value)
    delta["translation"][1] *= -1
    for i in (0, 2):
        delta["rotation"][i] *= -1
    return compose(target, delta)


def rig_info(rig):
    ctrl = u.IKRigController.get_controller(rig)
    chains = {}
    for chain in ctrl.get_retarget_chains():
        name = str(chain.get_editor_property("chain_name"))
        chains[name] = dict(start=str(ctrl.get_retarget_chain_start_bone(name)),
                            end=str(ctrl.get_retarget_chain_end_bone(name)),
                            goal=str(ctrl.get_retarget_chain_goal(name)))
    goals = [str(g.get_editor_property("goal_name")) for g in ctrl.get_all_goals()]
    return dict(asset=rig.get_path_name().split(".")[0], root=str(ctrl.get_retarget_root()), chains=chains, goals=goals)


def retarget_info(ctrl):
    result = {}
    for label, side in (("source", u.RetargetSourceOrTarget.SOURCE), ("target", u.RetargetSourceOrTarget.TARGET)):
        rig = ctrl.get_ik_rig(side)
        require(rig, "Missing " + label + " IK rig")
        result[label] = dict(rig_info(rig), pose=str(ctrl.get_current_retarget_pose_name(side)),
                             root_offset=xyz(ctrl.get_root_offset_in_retarget_pose(side)))
    mapping = {name: str(ctrl.get_source_chain(name)) for name in result["target"]["chains"]}
    return dict(result, mapping=mapping, unmapped=[k for k, v in mapping.items() if v not in result["source"]["chains"]])


def ik_asset(req):
    require(hasattr(u, "IKRigController"), "Enable the IK Rig plugin")
    if req["action"] == "animation_ik_create":
        if req["kind"] == "rig":
            asset = create(req["asset"], u.IKRigDefinition, u.IKRigDefinitionFactory())
        else:
            require(req["kind"] == "retargeter", "Expected rig or retargeter")
            asset = create(req["asset"], u.IKRetargeter, u.IKRetargetFactory())
    else:
        asset = load(req["asset"], (u.IKRigDefinition, u.IKRetargeter))
    ops = [] if req["action"] == "animation_ik_inspect" else req["operations"]
    if isinstance(asset, u.IKRigDefinition):
        ctrl = u.IKRigController.get_controller(asset)
        for op in ops:
            kind = op["op"]
            if kind == "mesh":
                require(ctrl.set_skeletal_mesh(load(op["mesh"], u.SkeletalMesh)), "Incompatible mesh")
            elif kind == "root":
                require(ctrl.set_retarget_root(op["bone"]), "Invalid retarget root")
            elif kind == "goal":
                require(str(ctrl.add_new_goal(op["name"], op["bone"])) == op["name"], "Cannot add goal")
            elif kind == "chain":
                name = op["name"]
                require(str(ctrl.add_retarget_chain(name, op["start"], op["end"], op.get("goal", "None"))) == name,
                        "Cannot add chain")
            elif kind == "remove_chain":
                require(ctrl.remove_retarget_chain(op["name"]), "Unknown chain")
            else:
                raise ValueError("Invalid IK Rig operation")
        require(ctrl.get_skeletal_mesh(), "IK Rig requires a mesh")
        return rig_info(asset)
    ctrl = u.IKRetargeterController.get_controller(asset)
    for op in ops:
        if op["op"] == "map":
            require(ctrl.set_source_chain(op["source"], op["target"]), "Invalid chain mapping")
            continue
        side = {"source": u.RetargetSourceOrTarget.SOURCE, "target": u.RetargetSourceOrTarget.TARGET}[op["side"]]
        if op["op"] == "rig":
            ctrl.set_ik_rig(side, load(op["asset"], u.IKRigDefinition))
        elif op["op"] == "pose":
            if op.get("create"):
                require(str(ctrl.create_retarget_pose(op["name"], side)) == op["name"], "Cannot create pose")
            require(ctrl.set_current_retarget_pose(op["name"], side), "Invalid pose")
            if "root_offset" in op:
                ctrl.set_root_offset_in_retarget_pose(u.Vector(*vector(op["root_offset"])), side)
            for bone, q in op.get("rotations", {}).items():
                ctrl.set_rotation_offset_for_retarget_pose_bone(bone, u.Quat(*checked_channel("rotation", q)), side)
        else:
            raise ValueError("Invalid retargeter operation")
    return retarget_info(ctrl)


def retarget_clip(source, spec):
    require("-UAssetMotionWorker=" in u.SystemLibrary.get_command_line(), "Retargeting requires an isolated editor")
    rtg = load(spec["asset"], u.IKRetargeter)
    ctrl = u.IKRetargeterController.get_controller(rtg)
    info = retarget_info(ctrl)
    missing = [c for c in spec.get("required_chains", []) if c not in info["mapping"] or c in info["unmapped"]]
    require(not missing, "Missing mapped chains: " + ", ".join(missing))
    require(len(info["mapping"]) > len(info["unmapped"]), "No mapped chains")
    src = load(spec["source_mesh"], u.SkeletalMesh)
    dst = load(spec["target_mesh"], u.SkeletalMesh)
    require(source.get_skeleton() == src.get_editor_property("skeleton"), "Incompatible source skeleton")
    # Keep the temporary duplicate unique. The publication path serializes only the new extracted clip.
    prefix = "TMP_" + uuid.uuid4().hex + "_"
    outputs = u.IKRetargetBatchOperation.duplicate_and_retarget(
        [u.AssetRegistryHelpers.create_asset_data(source)], src, dst, rtg, "", "", prefix, "", False)
    require(len(outputs) == 1, "Retarget bake failed")
    baked = outputs[0].get_asset()
    require(isinstance(baked, u.AnimSequence) and baked.get_name().startswith(prefix) and
            baked.get_skeleton() == dst.get_editor_property("skeleton") and
            abs(baked.get_play_length() - source.get_play_length()) < 1e-4, "Invalid retargeted clip")
    return baked



def derive(req):
    source = load(req["source"], u.AnimSequence)
    if "retarget" in req:
        source = retarget_clip(source, req["retarget"])
    sk = source.get_skeleton()
    ref = sk.get_reference_pose()
    names = [str(n) for n in ref.get_bone_names()]
    root = names[0]
    info = timing(source)
    lo = frame(req.get("start", 0), 0, info["last_frame"] - 1)
    hi = frame(req.get("end", info["last_frame"]), lo + 1, info["last_frame"])
    layers = []
    tracks = set(info["tracks"]) | {root}
    for spec in req.get("layers", []):
        other = load(spec["clip"], u.AnimSequence)
        require(other.get_skeleton() == sk, "Incompatible layer skeleton")
        weight = number(spec.get("weight", 1))
        require(0 <= weight <= 1, "Weight must be in [0,1]")
        mapping = {}
        for bone in spec["bones"]:
            src = bone
            if spec.get("mirror"):
                src = re.sub(r"_([lr])$", lambda m: "_r" if m[1] == "l" else "_l", bone)
            require(src in names and bone in names and bone not in mapping, "Invalid layer mask")
            mapping[bone] = src
        require(mapping, "Empty layer mask")
        tracks.update(mapping)
        layers.append((other, timing(other)["last_frame"], mapping, weight, spec.get("mirror", False)))
    require(tracks <= set(names) and len(layers) <= 16 and (hi-lo+1)*len(tracks) <= 300000, "Invalid or excessive tracks")
    stride, rate = number(req.get("stride", 1)), number(req.get("rate", 1))
    require(stride >= 0 and rate > 0, "Invalid stride or rate")
    values = {bone: [] for bone in sorted(tracks)}
    reference = {b: transform(ref.get_bone_pose(b)) for b in names}
    for f in range(lo, hi + 1):
        pose = pose_at(source, f)
        row = {bone: transform(pose.get_bone_pose(bone)) for bone in values}
        for other, last, mapping, weight, mirror in layers:
            if not weight:
                continue
            overlay = pose_at(other, round(last*(f-lo)/(hi-lo)))
            for bone, src in mapping.items():
                target = transform(overlay.get_bone_pose(src))
                if mirror:
                    target = mirrored_delta(target, reference[src], reference[bone])
                row[bone] = {k: interpolate(row[bone][k], target[k], weight, k == "rotation") for k in CHANNELS}
        if f == lo:
            origin = dict(row[root])
        row[root]["translation"] = interpolate(origin["translation"], row[root]["translation"], stride)
        if req.get("in_place"):
            row[root] = origin
        for bone in values:
            values[bone].append(row[bone])
    clip = new_clip(req["asset"], sk)
    ctrl = clip.controller
    ctrl.open_bracket("Extract bone motion", False)
    try:
        ctrl.set_frame_rate(source.data_model_interface.get_frame_rate(), False)
        ctrl.set_number_of_frames(u.FrameNumber(hi-lo), False)
        for bone, rows in values.items():
            write_samples(clip, bone, rows)
    finally:
        ctrl.close_bracket(False)
    clip.set_editor_property("rate_scale", rate)
    if req.get("additive"):
        require(req["additive"] in ("mesh", "local"), "Expected local or mesh additive type")
        kind = u.AdditiveAnimationType.AAT_ROTATION_OFFSET_MESH_SPACE if req["additive"] == "mesh" else u.AdditiveAnimationType.AAT_LOCAL_SPACE_BASE
        clip.set_editor_property("additive_anim_type", kind)
        clip.set_editor_property("ref_pose_type", u.AdditiveBasePoseType.ABPT_REF_POSE)
    settings = req.get("root_motion", {})
    require(set(settings) <= {"enabled", "force_lock", "normalized", "lock"}, "Unknown root setting")
    for key, prop in (("enabled", "enable_root_motion"), ("force_lock", "force_root_lock"),
                      ("normalized", "use_normalized_root_motion_scale")):
        if key in settings:
            require(type(settings[key]) is bool, "Expected root motion flag")
            clip.set_editor_property(prop, settings[key])
    if "lock" in settings:
        clip.set_editor_property("root_motion_root_lock", {"reference": u.RootMotionRootLock.REF_POSE,
                                 "first": u.RootMotionRootLock.ANIM_FIRST_FRAME, "zero": u.RootMotionRootLock.ZERO}[settings["lock"]])
    return dict(timing(clip), source=req["source"], source_frames=[lo, hi], bone_tracks_only=True)



def draft_worker(request, directory):
    """Own one transient edit history. Only the normal publish path can write a package."""
    import os
    import time
    clip = load(request["asset"], u.AnimSequence)
    history = []
    number_of_frames = timing(clip)["last_frame"] + 1
    revision = 0

    def reply(token, **fields):
        data = dict(draft_id=directory.name, draft_revision=revision, worker_pid=os.getpid(), **fields)
        temp = directory / "reply.tmp"
        temp.write_text(json.dumps(data, allow_nan=False), encoding="utf-8")
        temp.replace(directory / (token + ".reply"))

    def restore(snapshot):
        for bone, values in snapshot.items():
            if values is not None:
                write_samples(clip, bone, values)
            elif clip.data_model_interface.is_valid_bone_track_name(bone):
                require(clip.controller.remove_bone_track(bone, False), "Cannot undo added track")

    if request.get("mesh"):
        mesh = load(request["mesh"], u.SkeletalMesh)
        require(mesh.get_editor_property("skeleton") == clip.get_skeleton(), "Incompatible mesh")
    if request.get("rig"):
        rig = load(request["rig"], u.ControlRigBlueprint)
    reply("open", ok=True, result=dict(timing(clip), **(controls(rig.hierarchy) if request.get("rig") else {})))
    deadline = time.monotonic() + 300
    inbox = directory / "command.json"
    while time.monotonic() < deadline:
        if not inbox.exists():
            time.sleep(.04)
            continue
        cmd = json.loads(inbox.read_text(encoding="utf-8"))
        inbox.unlink()
        token = cmd["token"]
        require(re.fullmatch("[0-9a-f]{32}", token), "Invalid draft command ID")
        deadline = time.monotonic() + 300
        try:
            require(cmd["draft_revision"] == revision, "Draft revision conflict")
            op = cmd["op"]
            if op == "discard":
                reply(token, ok=True)
                break
            if op == "edit":
                edits = cmd["edits"]
                require(isinstance(edits, list) and edits and len(history) < 32, "Invalid edits or undo limit reached")
                names = {e["bone"] for e in edits}
                if any(e["op"] == "ik" for e in edits):
                    parents = parent_map(clip)
                    for e in edits:
                        if e["op"] == "ik":
                            joint = parents[e["bone"]]
                            names.update((joint, parents[joint]))
                require((sum(len(s) for s in history) + len(names)) * number_of_frames <= 300000, "Draft history too large")
                require(names <= {str(b) for b in clip.get_skeleton().get_reference_pose().get_bone_names()}, "Unknown draft bone")
                snapshot = {b: ([transform(pose_at(clip, f).get_bone_pose(b)) for f in range(number_of_frames)]
                                if clip.data_model_interface.is_valid_bone_track_name(b) else None) for b in names}
                try:
                    output = author(dict(action="animation_set_bone_keys", asset=request["asset"], edits=edits,
                                         actor=request.get("actor")))
                except Exception:
                    restore(snapshot)
                    raise
                history.append(snapshot)
                revision += 1
            elif op == "undo":
                require(history, "Nothing to undo")
                restore(history[-1])
                history.pop()
                revision += 1
                output = timing(clip)
            elif op in ("preview", "validate"):
                output = sample(clip, dict(cmd, action="animation_" + op, actor=request.get("actor")))
            elif op == "capture":
                output = capture(clip, cmd, directory)
            else:
                raise ValueError("Invalid draft operation")
            reply(token, ok=True, result=output)
        except Exception as error:
            reply(token, ok=False, error=str(error))
    return dict(closed=True)



def run(req, directory):
    action = req["action"] = req["action"].removeprefix("stage_")
    path = req["asset"]
    if action == "animation_draft_worker":
        return draft_worker(req, directory)
    if action in ("animation_ik_inspect", "animation_ik_create", "animation_ik_apply"):
        return ik_asset(req)
    if action == "animation_derive_sequence":
        return derive(req)
    if action == "animation_find_clips":
        return find_clips(req)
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
    if action in ("sequence_create", "sequence_apply", "sequence_inspect", "animation_bake_control_rig", "sequence_preview"):
        return sequencer(req, directory)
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
