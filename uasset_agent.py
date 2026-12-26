#!/usr/bin/env python3
"""Dependency-free CLI and MCP server for the UE 5.4 UAssetAgent commandlet."""
from __future__ import annotations

from blueprint_diff import compare_blueprints

import argparse
import base64
from contextlib import contextmanager
import json
import hashlib
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import uuid

VERSION = "2.7.0"
PROTOCOL_VERSION = 40
MAX_REQUEST_BYTES = 4 * 1024 * 1024
ROOT = Path(__file__).resolve().parent
MOTION_READ = {"animation_ik_inspect", "animation_pie", "sequence_preview", "animation_find_clips", "animation_inspect_skeleton", "animation_inspect_controls", "animation_preview",
               "animation_validate", "animation_capture_frames", "sequence_inspect"}
MOTION_WRITE = {"animation_ik_create", "animation_ik_apply", "animation_derive_sequence", "animation_create_sequence", "animation_set_bone_keys", "animation_bake_control_rig",
                "sequence_create", "sequence_apply"}
LEVEL_READ = {"level_inspect", "level_ground", "navigation_test", "landscape_inspect"}
MAP_WRITE = {"level_apply", "navigation_build", "landscape_import"}
FILE_OPERATIONS = {"level_apply", "asset_apply"}
LIVE_BATCH = MOTION_WRITE | MAP_WRITE | {"import_items", "import_font", "asset_apply", "asset_create", "material_apply", "material_create", "delete_asset",
                             "duplicate_asset", "move_asset", "replace_references", "fixup_redirectors",
                             "import_static_mesh", "import_skeletal_mesh", "import_animation", "import_texture"}
DISK_QUERIES = frozenset(MOTION_READ | LEVEL_READ | {"table_inspect", "trace_experience", "search_assets", "list", "inspect", "components", "functions", "redirectors", "references",
                          "find_path", "diff", "asset_inspect", "material_inspect", "compile"})


class AgentError(Exception):
    pass


class WorkerStopped(AgentError):
    """Unreal ended without a response, so some items may already be saved."""


def read_json(text):
    def reject(value):
        raise ValueError("Non-finite JSON number: " + value)
    return json.loads(text, parse_constant=reject)


def is_project_package_path(path, *, allow_root=False):
    """Check syntax here. Unreal resolves enabled project plugin mounts at runtime."""
    if not isinstance(path, str) or not path.startswith("/"):
        return False
    parts = path[1:].split("/")
    return (all(parts) and (allow_root or len(parts) > 1)
            and parts[0].casefold() not in {"engine", "script", "memory", "temp", "config"}
            and not any(c in "\\:*?\"<>|' ,.&!~@#" or ord(c) < 32 for c in path))


IMPORT_ACTIONS = {"import_static_mesh", "import_skeletal_mesh", "import_animation", "import_texture", "import_font"}
BATCH_CHUNK = 20
MESH_FLAGS = ("convert_scene", "force_front_x", "auto_collision", "nanite", "lightmap_uvs")
NORMAL_METHODS = ("import", "compute", "import_tangents")
FONT_HINTING = ("Default", "Auto", "AutoLight", "Monochrome", "None")
FONT_LOADING = ("LazyLoad", "Stream", "Inline")
TEXTURE_KINDS = ("color", "normal", "masks", "ui")


def validate_import(request):
    skeletal = request["action"] == "import_skeletal_mesh"
    animation = request["action"] == "import_animation"
    mesh = skeletal or animation or request["action"] == "import_static_mesh"
    source = request.get("source")
    font = request["action"] == "import_font"
    suffix = (".ttf", ".otf") if font else ".fbx" if mesh else ".png"
    if not isinstance(source, str) or not source.lower().endswith(suffix) or "\0" in source:
        raise AgentError("Invalid source or wrong file extension. Expected " + (" or ".join(suffix) if font else suffix))
    if "source_sha256" in request:
        digest = request["source_sha256"]
        if not isinstance(digest, str) or len(digest) != 64 or any(c not in "0123456789abcdefABCDEF" for c in digest):
            raise AgentError("source_sha256 must contain 64 hexadecimal digits")
    if "mipmaps" in request and (mesh or request.get("kind") != "ui"):
        raise AgentError("mipmaps requires kind ui")
    for key in ("replace", "combine_meshes" if mesh else "flip_green", "mipmaps"):
        if key in request and not isinstance(request[key], bool):
            raise AgentError(key + " must be a boolean")
    single, multiple = "expected_revision" in request, "expected_revisions" in request
    if (single and multiple) or request.get("replace", False) != (single or multiple):
        raise AgentError("Replacement requires replace:true and exactly one revision or revision map")
    if font:
        if not is_project_package_path(request.get("asset")):
            raise AgentError("Font import requires a project destination asset")
        if multiple or {"kind", "flip_green", "mipmaps", "options", "materials", "combine_meshes"} & request.keys():
            raise AgentError("Font import accepts one face, hinting and loading_policy")
        if request.get("hinting", "Default") not in FONT_HINTING or request.get("loading_policy", "LazyLoad") not in FONT_LOADING:
            raise AgentError("Invalid hinting or loading_policy")
        return
    if animation:
        if type(request.get("sample_rate", 0)) is not int or not 0 <= request.get("sample_rate", 0) <= 240:
            raise AgentError("Use sample_rate 0 (automatic) or 1 to 240 fps")
        if "start_frame" in request or "end_frame" in request:
            a, b = request.get("start_frame"), request.get("end_frame")
            if type(a) is not int or type(b) is not int or not 0 <= a < b <= a + 36000:
                raise AgentError("Supply start_frame and end_frame spanning 1 to 36000 frames")
        if "take" in request and (not isinstance(request["take"], str) or not request["take"]):
            raise AgentError("take must name an animation take in the FBX")
        if not is_project_package_path(request.get("skeleton")) or not is_project_package_path(request.get("asset")):
            raise AgentError("Animation import requires a project skeleton and destination asset")
        if multiple or {"combine_meshes", "materials", "options", "create_physics_asset", "lods", "lod_screen_sizes"} & request.keys():
            raise AgentError("Animation import accepts one take and no mesh options")
        return
    if not mesh:
        if "lods" in request or "lod_screen_sizes" in request:
            raise AgentError("LOD options require a static mesh")
        if request.get("kind") not in TEXTURE_KINDS:
            raise AgentError("kind must be color, normal, masks or ui")
        if request.get("flip_green") and request["kind"] != "normal":
            raise AgentError("flip_green requires a normal map")
        return
    if skeletal:
        if {"destination", "combine_meshes", "expected_revisions", "lods", "lod_screen_sizes"} & request.keys():
            raise AgentError("Skeletal import takes one asset path, without static mesh options")
        if "skeleton" in request and not is_project_package_path(request["skeleton"]):
            raise AgentError("skeleton must be a project package path")
        if not isinstance(request.get("create_physics_asset", False), bool):
            raise AgentError("create_physics_asset must be a boolean")
    elif not is_project_package_path(request.get("destination"), allow_root=True):
        raise AgentError("destination must be a project content folder")
    if "lods" in request and request["lods"] != "from_file":
        raise AgentError("lods must be from_file")
    if "lod_screen_sizes" in request:
        sizes = request["lod_screen_sizes"]
        if "lods" not in request or not isinstance(sizes, list) or not 1 <= len(sizes) <= 8 or any(
                type(value) not in (int, float) or not 0 <= value <= 1 for value in sizes
        ) or any(a <= b for a, b in zip(sizes, sizes[1:])):
            raise AgentError("lod_screen_sizes requires lods: from_file and 1-8 strictly decreasing numbers in [0, 1]")
    options = request.get("options", {})
    flags = ("convert_scene", "force_front_x", "morph_targets") if skeletal else MESH_FLAGS
    if not isinstance(options, dict) or set(options).difference(flags, ("uniform_scale", "normals")):
        raise AgentError("Invalid mesh options")
    if any(key in options and not isinstance(options[key], bool) for key in flags):
        raise AgentError("Mesh flags must be booleans")
    scale = options.get("uniform_scale", 1)
    if type(scale) not in (int, float) or not 1.17549436e-38 <= scale <= 3.40282346e38:
        raise AgentError("uniform_scale must be a positive finite float")
    if options.get("normals", "import") not in NORMAL_METHODS:
        raise AgentError("Invalid normal import method")
    materials = request.get("materials", {})
    if not isinstance(materials, dict) or any(
            not isinstance(slot, str) or not slot or not isinstance(path, str) or not path.startswith("/")
            for slot, path in materials.items()):
        raise AgentError("materials must map slot names to material package paths")


MATERIAL_BINARY = ("add", "subtract", "multiply", "divide", "min", "max", "append", "distance", "static_switch", "lerp")
MATERIAL_UNARY = ("one_minus", "saturate", "normalize", "component_mask")
MATERIAL_TEXTURES = ("texture", "texture_sample", "texture_object", "texture_object_parameter")
MATERIAL_CHANNELS = {"texture": ("r", "g", "b", "a", "rgb", "rgba"), "texture_sample": ("r", "g", "b", "a", "rgb", "rgba"),
                     "vector": ("r", "g", "b", "a"), "constant": ("r", "g", "b", "a"), "world_position": ("xyz", "xy", "z")}
MATERIAL_NODES = MATERIAL_BINARY + MATERIAL_UNARY + MATERIAL_TEXTURES + (
    "scalar", "vector", "constant", "texture_coordinate", "world_position", "camera_position", "vertex_normal", "custom", "expression")
MATERIAL_OUTPUTS = ("base_color", "metallic", "specular", "roughness", "normal", "ambient_occlusion", "emissive", "opacity_mask",
                    "opacity", "anisotropy", "tangent", "subsurface_color", "custom_data_0", "custom_data_1", "refraction",
                    "world_position_offset", "pixel_depth_offset", "shading_model", "displacement", "material_attributes")
MATERIAL_DOMAINS = ("surface", "deferred_decal", "light_function", "volume", "post_process", "ui")
MATERIAL_BLENDS = ("opaque", "masked", "translucent", "additive", "modulate", "alpha_composite", "alpha_holdout")
MATERIAL_LIGHTING = ("volumetric_non_directional", "volumetric_directional", "volumetric_per_vertex_non_directional",
                     "volumetric_per_vertex_directional", "surface", "surface_per_pixel_lighting")


def validate_material_create(request):
    if not is_project_package_path(request.get("asset")) or "expected_revision" in request:
        raise AgentError("material_create requires a new project package")
    for key, allowed in (("blend_mode", MATERIAL_BLENDS), ("domain", MATERIAL_DOMAINS), ("translucency_lighting", MATERIAL_LIGHTING)):
        if key in request and request[key] not in allowed:
            raise AgentError("Unknown " + key)
    for key in ("two_sided", "skeletal_mesh", "use_material_attributes"):
        if key in request and not isinstance(request[key], bool):
            raise AgentError(key + " must be a boolean")
    nodes, outputs = request.get("nodes"), request.get("outputs")
    if not isinstance(nodes, list) or not 1 <= len(nodes) <= 256:
        raise AgentError("Supply 1-256 material nodes")
    if not isinstance(outputs, dict) or not outputs or set(outputs).difference(MATERIAL_OUTPUTS):
        raise AgentError("Supply valid material outputs")
    built = {}

    def number(value):
        return type(value) in (int, float) and abs(value) <= 3.40282346e38

    def check_link(link):
        if isinstance(link, dict):
            link = link.get("node")
        if not isinstance(link, str):
            raise AgentError("Material connections require node identifiers")
        node_id, dot, channel = link.partition(".")
        kind = built.get(node_id.casefold())
        # Custom and expression nodes name their own outputs, which only the engine knows.
        if kind is None or dot and kind not in ("custom", "expression") and channel.casefold() not in MATERIAL_CHANNELS.get(kind, ()):
            raise AgentError("Invalid material connection: " + link)

    for node in nodes:
        if not isinstance(node, dict) or node.get("type") not in MATERIAL_NODES:
            raise AgentError("Unknown material node")
        key, kind = node.get("id"), node["type"]
        if not isinstance(key, str) or not key.isidentifier() or len(key) > 128 or key.casefold() == "none" or key.casefold() in built:
            raise AgentError("Supply a unique node identifier")
        required = ("a", "b") if kind in MATERIAL_BINARY else ("input",) if kind in MATERIAL_UNARY else ()
        for field in required + (("alpha",) if kind == "lerp" else ()):
            if not (number(node.get(field)) and field != "input"):
                check_link(node.get(field))
        for field in ("uv", "texture_object"):
            if field in node:
                check_link(node[field])
        if "inputs" in node:
            if not isinstance(node["inputs"], dict):
                raise AgentError("inputs must map input names to connections")
            for link in node["inputs"].values():
                check_link(link)
        if kind in MATERIAL_TEXTURES and kind != "texture_sample" and not isinstance(node.get("texture"), str):
            raise AgentError("Supply a texture package")
        if kind == "custom" and not all(isinstance(node.get(k), str) and node[k] for k in ("code", "output_type")):
            raise AgentError("A custom node requires code and output_type")
        if kind == "expression" and not isinstance(node.get("class"), str):
            raise AgentError("An expression node requires a class")
        if kind == "component_mask" and not re.fullmatch("r?g?b?a?", node.get("channels") or "?"):
            raise AgentError("channels must combine r, g, b and a in order")
        value = node.get("value")
        if kind == "static_switch" and not isinstance(value, bool):
            raise AgentError("Static switch requires a boolean value")
        if kind in ("scalar", "vector", "constant"):
            values = value if isinstance(value, list) else [value]
            sizes = {"scalar": (1,), "vector": (4,), "constant": (1, 2, 3, 4)}[kind]
            if len(values) not in sizes or (kind == "scalar" and isinstance(value, list)) or not all(map(number, values)):
                raise AgentError("Expected a finite number, or a list with the node's component count")
        built[key.casefold()] = kind
    for link in outputs.values():
        check_link(link)


def validate_world(request):
    action = request["action"]

    def points(value, sizes, limit):
        return isinstance(value, list) and len(value) <= limit and all(
            isinstance(p, list) and len(p) == sizes and all(type(v) in (int, float) and math.isfinite(v) for v in p) for p in value)

    if action == "level_ground" and not (request.get("points") and points(request["points"], 2, 10000)):
        raise AgentError("points requires 1 to 10000 [x, y] lists")
    if action in {"navigation_build", "navigation_test"}:
        if not points(request.get("points", []), 3, 10000):
            raise AgentError("points requires at most 10000 [x, y, z] lists")
        paths = request.get("paths", [])
        if not isinstance(paths, list) or len(paths) > 1000 or any(
                not isinstance(p, dict) or set(p) != {"start", "end"} or not points(list(p.values()), 3, 2) for p in paths):
            raise AgentError("paths requires at most 1000 {start, end} objects")
        if action == "navigation_test" and not (paths or request.get("points")):
            raise AgentError("Supply points or paths")
        if "extent" in request and not points([request["extent"]], 3, 1):
            raise AgentError("extent requires [x, y, z]")
    if action == "landscape_import" and not all(isinstance(request.get(k), str) for k in ("source", "source_sha256")):
        raise AgentError("landscape_import requires source and source_sha256")
    for key in ("landscape_only", "require_navigation"):
        if key in request and not isinstance(request[key], bool):
            raise AgentError(key + " must be a boolean")


def batch_targets(item):
    """Packages an item writes, as far as its request names them."""
    if item["action"] != "import_static_mesh":
        return [item["asset"].lower()]
    if not item.get("combine_meshes", True) or "lods" in item:
        return []
    return [(item["destination"].rstrip("/") + "/" + Path(item["source"].replace("\\", "/")).stem).lower()]


def batch_items(values, dry_run):
    if not isinstance(values, list) or not 1 <= len(values) <= 5000:
        raise AgentError("Supply 1 to 5000 items")
    kinds = {action.removeprefix("import_"): action for action in IMPORT_ACTIONS}
    items, seen = [], {}
    for index, value in enumerate(values):
        try:
            if not isinstance(value, dict) or value.get("type") not in kinds:
                raise AgentError("type must be one of " + ", ".join(sorted(kinds)))
            if {"action", "dry_run", "index", "capture_revisions"} & value.keys():
                raise AgentError("An item takes the import fields and type only")
            item = {key: field for key, field in value.items() if key != "type"}
            item["action"] = kinds[value["type"]]
            known = {"expected_revision", "expected_revisions"} & item.keys()
            check = dict(item)
            if item.get("replace") is True and not known:
                if not dry_run:
                    raise AgentError("Preview the batch first, or supply expected_revision")
                check["expected_revision"] = "0" * 40
            validate_import(check)
            for target in batch_targets(item):
                if target in seen:
                    raise AgentError(f"Same target as item {seen[target]}: {target}")
                seen[target] = index
        except AgentError as exc:
            raise AgentError(f"Item {index}: {exc}") from exc
        items.append(item)
    return items


class ImportBatch:
    """A list of imports with its own process and a state file, so that a stopped run can continue."""

    def __init__(self, saved, run):
        if not isinstance(run, str) or not re.fullmatch("[0-9a-f]{32}", run):
            raise AgentError("run must be the id returned by blueprint_import_batch")
        self.run, self.folder = run, saved / "Batches" / run
        self.progress, self.cancel = self.folder / "progress.jsonl", self.folder / "cancel"

    def write(self, state):
        temporary = self.folder / "state.tmp"
        temporary.write_text(json.dumps(state, ensure_ascii=False), encoding="utf-8")
        for attempt in range(50):
            try:
                os.replace(temporary, self.folder / "state.json")
                return
            except PermissionError:  # A status query has the file open.
                time.sleep(0.05)
        raise AgentError("Cannot write batch state")

    def read(self):
        for attempt in range(50):
            try:
                return read_json((self.folder / "state.json").read_text(encoding="utf-8"))
            except PermissionError:
                time.sleep(0.05)
            except OSError as exc:
                raise AgentError("Batch not found: " + self.run) from exc
        raise AgentError("Cannot read batch state")

    def lock(self, timeout=0):
        return project_lock(self.folder / "run.lock", timeout)

    def active(self):
        try:
            with self.lock():
                return False
        except AgentError:
            return True

    def progress_lines(self):
        if not self.progress.is_file():
            return []
        lines = []
        for line in self.progress.read_text(encoding="utf-8").splitlines():
            try:
                lines.append(read_json(line))
            except ValueError:  # Unreal stopped while writing the last line.
                break
        return lines

    def recover(self, state):
        """Count items that were saved before the run was interrupted."""
        for line in self.progress_lines():
            if state["items"][line["index"]]["status"] == "pending" and (line.get("saved") or not line["ok"]):
                self.record(state["items"][line["index"]], line, True, state["dry_run"])

    @staticmethod
    def record(entry, result, saved, dry_run):
        entry.pop("error", None)
        entry["seconds"] = round(result.get("seconds", 0), 2)
        entry["warnings"] = [text[:300] for text in result.get("warnings", [])][:5]
        if not result["ok"]:
            entry.update(status="failed", error=result.get("error", "Import failed"))
            return
        item = entry["item"]
        if result.get("source_sha256"):
            item["source_sha256"] = result["source_sha256"]
        packages = {r["package"]: r.get("revision") for r in result.get("meshes", [result]) if r.get("package")}
        entry["packages"] = packages
        if dry_run:
            entry["status"] = "checked"
            if item.get("replace"):
                if item["action"] == "import_static_mesh":
                    item.pop("expected_revision", None)
                    item["expected_revisions"] = {name: value for name, value in packages.items() if value}
                else:
                    item["expected_revision"] = result["revision"]
        elif saved:
            entry.update(status="done", backups=list(result.get("backups", {}).values()))

    def work(self, client):
        """Runs in its own process. Imports every item that is not done."""
        with self.lock(10):
            state = self.read()
            dry_run = state["dry_run"]
            self.recover(state)
            state.update(status="running", pid=os.getpid(), started=time.time(), error=None)
            self.write(state)
            queue = [i for i, entry in enumerate(state["items"]) if entry["status"] == "pending"]
            chunks = [queue[i:i + BATCH_CHUNK] for i in range(0, len(queue), BATCH_CHUNK)]
            try:
                while chunks and not self.cancel.exists():
                    chunk = chunks.pop(0)
                    state["current"] = chunk
                    self.write(state)
                    self.progress.unlink(missing_ok=True)
                    rest = self.run_chunk(client, state, chunk, dry_run)
                    state["current"] = []
                    self.write(state)
                    chunks[:0] = rest
                state["status"] = "cancelled" if self.cancel.exists() and any(
                    entry["status"] == "pending" for entry in state["items"]) else "finished"
            except (AgentError, OSError, ValueError, KeyError) as exc:
                state.update(status="stopped", error=str(exc))
            state["current"] = []
            state["elapsed"] = state.get("elapsed", 0) + time.time() - state["started"]
            self.progress.unlink(missing_ok=True)
            self.write(state)

    def run_chunk(self, client, state, chunk, dry_run):
        """Import one group in one Unreal process. Returns the groups to try again."""
        entries = state["items"]
        items = [dict(entries[i]["item"], index=i, capture_revisions=dry_run) for i in chunk]
        request = dict(action="import_items", batch=self.run, items=items, dry_run=dry_run)
        try:
            response = client.execute(request)
        except WorkerStopped as exc:
            # Items saved before Unreal stopped are in the progress file. The next one stopped it.
            lines = self.progress_lines()
            for line in lines:
                if dry_run or line.get("saved") or not line["ok"]:
                    self.record(entries[line["index"]], line, True, dry_run)
            culprit = chunk[len(lines)] if len(lines) < len(chunk) else None
            if culprit is not None:
                entries[culprit].update(status="failed", error=str(exc))
            rest = [i for i in chunk if entries[i]["status"] == "pending"]
            return [rest] if rest and culprit is not None else [[i] for i in rest]
        state["runs"] = state.get("runs", []) + [response["logs"]] if "logs" in response else state.get("runs", [])
        results = response.get("items")
        if not isinstance(results, list):
            raise AgentError(response.get("error", "Batch worker failed"))
        if not response["ok"]:
            if response.get("saved") or response.get("save_attempted"):
                raise AgentError(response.get("error", "Publication failed"))
            for line in results:
                if not line["ok"]:
                    self.record(entries[line["index"]], line, False, dry_run)
            good = [line["index"] for line in results if line["ok"]]
            if len(good) == 1:
                entries[good[0]].update(status="failed", error=response.get("error", "Publication failed"))
                return []
            return [[i] for i in good]
        for line in results:
            if response.get("live_editor") and not dry_run:
                backups = response.get("backups", {})
                line["backups"] = {name: backups[name] for name in line.get("staged", {}) if name in backups}
            self.record(entries[line["index"]], line, response.get("saved") or line.get("saved"), dry_run)
        return []

    def status(self):
        state = self.read()
        running = self.active()
        if state["status"] in {"running", "starting"} and not running:
            # The starting process takes the lock a moment after launch.
            if state["status"] == "running" or time.time() - state["launched"] > 30:
                state["status"] = "interrupted"
                self.recover(state)
        entries = state["items"]
        counts = {}
        for entry in entries:
            counts[entry["status"]] = counts.get(entry["status"], 0) + 1
        finished = [entry["seconds"] for entry in entries if entry["status"] in {"done", "checked"}]
        lines = []
        for index, entry in enumerate(entries):
            line = dict(index=index, type=entry["item"]["action"].removeprefix("import_"), status=entry["status"],
                        target=", ".join(entry.get("packages") or batch_targets(entry["item"]) or [entry["item"]["destination"]]))
            line.update({key: entry[key] for key in ("error", "warnings", "backups", "seconds") if entry.get(key)})
            lines.append(line)
        result = dict(ok=True, saved=counts.get("done", 0) > 0, run=self.run, status=state["status"], dry_run=state["dry_run"],
                      total=len(entries), counts=counts, state_file=str(self.folder / "state.json"))
        elapsed = state.get("elapsed", 0) + (time.time() - state["started"] if state["status"] == "running" else 0)
        if finished:
            result.update(average_import_seconds=round(sum(finished) / len(finished), 2),
                          average_total_seconds=round(elapsed / len(finished), 2))
        if state["status"] == "running" and state.get("current"):
            result["in_current_group"] = f"{len(self.progress_lines())} of {len(state['current'])}"
        if state.get("error"):
            result["error"] = state["error"]
        if len(lines) > 200:
            result["items_omitted"] = "Showing failed items only. state_file has all items."
            lines = [line for line in lines if line["status"] == "failed"][:200]
        return dict(result, items=lines)

    def start(self, client, state):
        self.cancel.unlink(missing_ok=True)
        state.update(status="starting", launched=time.time())
        self.write(state)
        command = [sys.executable, str(Path(__file__).resolve()), "--project", str(client.project), "--engine", str(client.editor),
                   "--timeout", str(max(client.timeout, 3600)), "--lock-timeout", "3600", "import-batch", self.run]
        with (self.folder / "runner.log").open("ab") as log:
            subprocess.Popen(command, cwd=client.project.parent, stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                             creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0, start_new_session=os.name != "nt")


def import_batch_command(client, request):
    if request["action"] == "import_batch_status":
        batch = ImportBatch(client.saved, request.get("run"))
        batch.read()
        if request.get("cancel") is True:
            batch.cancel.touch()
        return batch.status()
    dry_run = request.get("dry_run", True)
    if not isinstance(dry_run, bool):
        raise AgentError("dry_run must be a boolean")
    if sum(key in request for key in ("run", "items", "manifest")) != 1:
        raise AgentError("Supply exactly one of items, manifest or run")
    if "run" in request:
        batch = ImportBatch(client.saved, request["run"])
        state = batch.read()
        if batch.active() or (state["status"] == "starting" and time.time() - state["launched"] < 30):
            raise AgentError("This batch is already running")
        if state["dry_run"] and not dry_run:
            state["elapsed"] = 0
        elif dry_run and not state["dry_run"]:
            raise AgentError("This batch already imports. Continue it with dry_run false")
        for entry in state["items"]:
            known = {"expected_revision", "expected_revisions"} & entry["item"].keys()
            # An import tries failed items again, unless their replacement was never checked.
            if entry["status"] != "done" and (dry_run or known or not entry["item"].get("replace")):
                entry["status"] = "pending"
        state["dry_run"] = dry_run
    else:
        values = request.get("items")
        if "manifest" in request:
            path = request["manifest"]
            if not isinstance(path, str) or not path.lower().endswith(".json") or not Path(path).is_absolute() or not Path(path).is_file():
                raise AgentError("manifest must be an absolute path to a .json file")
            if Path(path).stat().st_size > 64 * 1024 * 1024:
                raise AgentError("manifest exceeds 64 MiB")
            data = Path(path).read_bytes()
            if hashlib.sha256(data).hexdigest() != str(request.get("manifest_sha256", "")).lower():
                raise AgentError("manifest requires a matching manifest_sha256")
            values = read_json(data.decode("utf-8-sig"))
            if isinstance(values, dict):
                values = values.get("items")
        items = batch_items(values, dry_run)
        batch = ImportBatch(client.saved, uuid.uuid4().hex)
        batch.folder.mkdir(parents=True)
        state = dict(dry_run=dry_run, items=[dict(status="pending", item=item) for item in items])
    batch.start(client, state)
    return dict(ok=True, saved=False, run=batch.run, status="starting", dry_run=dry_run, total=len(state["items"]),
                next="Poll blueprint_import_batch_status. After a preview, pass run with dry_run false to import.")


def summarize(response):
    """Reduce a large result to counts. The caller keeps the full result in a file."""
    operations = response.get("operations")
    result = {}
    for key, value in response.items():
        if key == "operations" and isinstance(operations, list):
            counts, totals = {}, {}
            for op in operations:
                counts[op.get("op")] = counts.get(op.get("op"), 0) + 1
                for name in ("elements_changed", "elements_removed"):
                    if name in op:
                        totals[name] = totals.get(name, 0) + op[name]
            result["operation_counts"] = counts
            result.update(totals)
        elif isinstance(value, (list, dict)) and len(value) > 20:
            result[key + "_count"] = len(value)
        elif isinstance(value, (list, dict)) and len(json.dumps(value)) > 20000:
            result[key + "_omitted"] = True
        else:
            result[key] = value
    return result


def validate_lod_regeneration(op):
    percentages = op.get("triangle_percentages")
    if not isinstance(percentages, list) or not 1 <= len(percentages) <= 7 or any(
            type(p) not in (int, float) or not 0 < p < 100 for p in percentages
    ) or any(a <= b for a, b in zip(percentages, percentages[1:])):
        raise AgentError("triangle_percentages requires 1-7 strictly decreasing percentages between 0 and 100 exclusive")
    if "lod_screen_sizes" in op:
        sizes = op["lod_screen_sizes"]
        if not isinstance(sizes, list) or len(sizes) != len(percentages) + 1 or any(
                type(s) not in (int, float) or not 0 <= s <= 1 for s in sizes
        ) or any(a <= b for a, b in zip(sizes, sizes[1:])):
            raise AgentError("lod_screen_sizes requires one strictly decreasing value in [0, 1] per LOD including LOD 0")
    if not isinstance(op.get("replace_imported", False), bool):
        raise AgentError("replace_imported must be a boolean")


def validate_request(request):
    if not isinstance(request, dict):
        raise AgentError("Request must be a JSON object")
    action = request.get("action")
    if "repair" in request and (action != "apply" or not isinstance(request["repair"], bool)):
        raise AgentError("repair must be a boolean on apply")
    if not isinstance(action, str) or action not in IMPORT_ACTIONS | MOTION_READ | MOTION_WRITE | LEVEL_READ | MAP_WRITE | {"import_items", "table_inspect", "duplicate_asset", "trace_experience", "search_assets", "diff", "list", "inspect", "functions", "apply", "create", "compile", "components", "redirectors", "delete_asset", "fixup_redirectors", "asset_inspect", "asset_apply", "asset_create", "material_inspect", "material_apply", "material_create", "references", "find_path", "replace_references", "move_asset"}:
        raise AgentError("Unknown action; read blueprint_protocol for supported actions")
    if action in {"sequence_apply", "sequence_create"}:
        operations = request.get("operations")
        if not isinstance(operations, list) or len(operations) > 1000 or any(
                not isinstance(op, dict) or not isinstance(op.get("op"), str) for op in operations):
            raise AgentError("Supply at most 1000 sequence operations")
        if any(op["op"] == "bind_actor" for op in operations) and not request.get("level"):
            raise AgentError("Supply the saved level for bind_actor")
    if action in MOTION_WRITE and not is_project_package_path(request.get("asset")):
        raise AgentError("Motion writes require a project asset path")
    if action in MOTION_READ and not isinstance(request.get("asset"), str):
        raise AgentError("Motion queries require an asset path")
    if action == "animation_pie" and request.get("disposable") is not True:
        raise AgentError("PIE playback needs a disposable project and disposable:true")
    if action == "animation_pie" and "map" in request and not is_project_package_path(request["map"]):
        raise AgentError("map must be a project package path")
    if action in {"sequence_apply", "animation_set_bone_keys", "animation_ik_apply"} and "expected_revision" not in request:
        raise AgentError("Inspect first for expected_revision")
    if action in IMPORT_ACTIONS:
        validate_import(request)
    if action == "material_create":
        validate_material_create(request)
    if action in LEVEL_READ | MAP_WRITE:
        validate_world(request)
    if "result_file" in request and (action not in FILE_OPERATIONS | LEVEL_READ or not isinstance(request["result_file"], bool)):
        raise AgentError("result_file must be a boolean on level_apply, asset_apply or a level query")
    if action == "diff":
        for key in ("a", "b"):
            source = request.get(key)
            if not is_project_package_path(source) and not (isinstance(source, str) and source.lower().endswith(".uasset")):
                raise AgentError("diff requires a and b as project package paths or MCP backup files")
        redirects = request.get("normalize_paths", {})
        if not isinstance(redirects, dict) or any(not isinstance(path, str) or not path.startswith("/") or not path.endswith("/") for pair in redirects.items() for path in pair):
            raise AgentError("normalize_paths maps slash-terminated folder prefixes")
    if action in {"list", "compile", "redirectors", "fixup_redirectors"}:
        path = request.get("path", "/Game")
        if not is_project_package_path(path, allow_root=True):
            raise AgentError("path must be a package or folder under /Game or a project plugin mount")
    mode = request.get("response_mode", "full")
    if "response_mode" in request or "graph" in request:
        if action not in {"inspect", "apply", "create"}:
            raise AgentError("response_mode and graph require inspect, apply or create")
        modes = ("full", "summary", "graph", "minimal") if action == "apply" else ("full", "summary", "graph")
        if not isinstance(mode, str) or mode not in modes:
            raise AgentError("response_mode must be full, summary, graph or minimal (apply only)")
        if mode == "graph":
            if not isinstance(request.get("graph"), str) or not request["graph"].strip():
                raise AgentError("response_mode graph requires a nonempty graph name or object path")
        elif "graph" in request:
            raise AgentError("graph requires response_mode graph")
    if "node_filter" in request:
        filters = request["node_filter"]
        if action != "inspect" or mode == "summary":
            raise AgentError("node_filter requires full or graph inspection")
        if not isinstance(filters, dict) or not filters or any(
                key not in {"class", "function", "variable", "references_path"} or
                not isinstance(value, str) or not value.strip() for key, value in filters.items()):
            raise AgentError("node_filter requires nonempty class, function, variable or references_path strings")
        path = filters.get("references_path")
        if path is not None and (not path.strip().startswith("/") or len(path.strip()) <= 1):
            raise AgentError("references_path requires an Unreal path")
    if "include_components" in request and (
            action not in {"inspect", "apply", "create"} or mode not in ("summary", "full") or
            not isinstance(request["include_components"], bool)):
        raise AgentError("include_components must be a boolean and requires summary or full")
    if action in {"import_texture", "import_skeletal_mesh", "table_inspect", "inspect", "components", "apply", "create", "delete_asset", "asset_inspect", "asset_apply", "asset_create", "material_inspect", "material_apply"} | LEVEL_READ | MAP_WRITE:
        asset = request.get("asset", "")
        if not is_project_package_path(asset):
            raise AgentError("asset must be a package path such as /Game/Folder/Asset or /PluginName/Folder/Asset")
    if action == "functions" and not isinstance(request.get("class"), str):
        raise AgentError("functions requires a class object path")
    if action in {"references", "find_path"}:
        paths = {"asset": request.get("asset")} if action == "references" else {
            "path_prefix": request.get("path_prefix"), "folder": request.get("folder", "/Game")}
        for field, value in paths.items():
            if not isinstance(value, str):
                raise AgentError(field + " must be an Unreal package path")
            path = value[:-1] if action == "find_path" and value.endswith("/") else value
            if (not path.startswith("/") or any(c in path for c in (".", "\\", ":")) or
                    any(not part for part in path.split("/")[1:]) or
                    (action == "references" and "/" not in path[1:])):
                raise AgentError(field + " must be an Unreal package path")
        if action == "references" and request.get("direction", "referencers") not in ("referencers", "dependencies"):
            raise AgentError("direction must be referencers or dependencies")
        for field in ("include_soft", "recursive"):
            if field in request and not isinstance(request[field], bool):
                raise AgentError(field + " must be a boolean")
    if action == "asset_create":
        if not isinstance(request.get("class"), str) or not request["class"].strip():
            raise AgentError("asset_create requires a concrete asset class path")
        properties = request.get("properties", {})
        if not isinstance(properties, dict) or any(not key or not isinstance(value, str) for key, value in properties.items()):
            raise AgentError("properties must map property paths to Unreal text strings")
    if action in {"apply", "create", "material_apply", "level_apply", "asset_apply"} or (action == "asset_create" and "operations" in request):
        ops = request.get("operations")
        if "operations_file" in request:
            digest = request.get("operations_sha256")
            if action not in FILE_OPERATIONS or "operations" in request or not isinstance(request["operations_file"], str):
                raise AgentError("operations_file replaces operations on level_apply or asset_apply")
            if not isinstance(digest, str) or not re.fullmatch("[0-9a-fA-F]{64}", digest):
                raise AgentError("operations_file requires operations_sha256")
            ops = []
        if not isinstance(ops, list) or len(ops) > 1000:
            raise AgentError("operations must be an array of at most 1000 operations")
        if any(not isinstance(op, dict) or not isinstance(op.get("op"), str) for op in ops):
            raise AgentError("Every operation must be an object with an op string")
        for op in ops:
            if op["op"] == "regenerate_lods":
                if action != "asset_apply":
                    raise AgentError("regenerate_lods requires asset_apply on a saved mesh")
                validate_lod_regeneration(op)
    if action in {"replace_references", "move_asset", "duplicate_asset"}:
        for field in ("from", "to"):
            validate_request({"action": "inspect", "asset": request.get(field)})
    if action == "move_asset" and request.get("dry_run") is False and "expected_revisions" not in request:
        raise AgentError("A move requires expected_revisions from its preview")
    if action == "replace_references":
        scope = request.get("scope")
        if not isinstance(scope, list) or not 1 <= len(scope) <= 1000:
            raise AgentError("scope must contain 1 to 1000 project package or folder paths")
        for path in scope:
            validate_request({"action": "list", "path": path.removesuffix("/") if isinstance(path, str) else path})
        if request.get("dry_run") is False and "expected_revisions" not in request:
            raise AgentError("A save requires expected_revisions from a dry run")
    for field in ("dry_run", "force", "template", "exclude_maps", "leave_redirector"):
        if field in request and not isinstance(request[field], bool):
            raise AgentError(field + " must be a boolean")
    if action == "create":
        kind = request.get("kind", "normal")
        if not isinstance(kind, str) or kind not in {"normal", "animation", "widget", "function_library", "interface", "animation_layer_interface", "macro_library"}:
            raise AgentError("Unknown Blueprint kind")
        if kind == "function_library":
            if request.get("parent_class", "/Script/Engine.BlueprintFunctionLibrary") != "/Script/Engine.BlueprintFunctionLibrary":
                raise AgentError("Function libraries must use /Script/Engine.BlueprintFunctionLibrary")
            if "skeleton" in request or "template" in request:
                raise AgentError("skeleton and template are animation creation options")
        if kind == "animation" and not request.get("template", False) and not isinstance(request.get("skeleton"), str):
            raise AgentError("Animation creation requires skeleton or template:true")
    if "expected_revisions" in request:
        revisions = request["expected_revisions"]
        if action not in {"fixup_redirectors", "replace_references", "move_asset", "asset_apply", "import_static_mesh"} or not isinstance(revisions, dict):
            raise AgentError("expected_revisions requires a supported multi-package edit action and a revision map")
        for asset, revision in revisions.items():
            validate_request({"action": "inspect", "asset": asset, "expected_revision": revision})
    if action in {"material_apply", "asset_apply"} | MAP_WRITE or "expected_revision" in request:
        revision = request.get("expected_revision")
        if not isinstance(revision, str) or len(revision) != 40 or any(c not in "0123456789abcdef" for c in revision):
            raise AgentError("expected_revision must be the SHA-1 revision returned by inspect")
    try:
        encoded = json.dumps(request, ensure_ascii=False, allow_nan=False).encode("utf-8")
    except (ValueError, TypeError) as exc:
        raise AgentError(str(exc)) from exc
    if len(encoded) > MAX_REQUEST_BYTES:
        raise AgentError("Request exceeds 4 MiB")


@contextmanager
def project_lock(path, timeout=60):
    """OS-owned lock: released on crash; never delete the lock file (inode races)."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a+b") as handle:
        handle.seek(0, os.SEEK_END)
        if handle.tell() == 0:
            handle.write(b"\0")
            handle.flush()
        deadline = time.monotonic() + timeout
        while True:
            try:
                handle.seek(0)
                if os.name == "nt":
                    import msvcrt
                    msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError as exc:
                if time.monotonic() >= deadline:
                    raise AgentError("Another agent is using this project; lock timed out") from exc
                time.sleep(0.1)
        try:
            yield
        finally:
            handle.seek(0)
            if os.name == "nt":
                import msvcrt
                msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                import fcntl
                fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


def editor_processes():
    """Read process command lines without interpolating user data into a shell."""
    if os.name == "nt":
        script = ("$ErrorActionPreference='Stop'; "
                  "@(Get-CimInstance Win32_Process -Filter \"Name = 'UnrealEditor.exe'\" | "
                  "Select-Object ProcessId,CommandLine) | ConvertTo-Json -Compress")
        completed = subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
            capture_output=True, text=True, timeout=20, check=True,
            creationflags=subprocess.CREATE_NO_WINDOW)
        result = read_json(completed.stdout.strip() or "[]")
        if isinstance(result, dict):
            result = [result]
        return [(p["ProcessId"], p.get("CommandLine") or "") for p in result]
    completed = subprocess.run(["ps", "-ax", "-o", "pid=,args="], capture_output=True,
                               text=True, check=True, timeout=20)
    result = []
    for line in completed.stdout.splitlines():
        fields = line.strip().split(None, 1)
        if len(fields) == 2 and "UnrealEditor" in fields[1] and "-run=" not in fields[1]:
            result.append((int(fields[0]), fields[1]))
    return result


def project_editors(project):
    try:
        processes = editor_processes()
    except (OSError, subprocess.SubprocessError, ValueError, KeyError) as exc:
        raise AgentError("Cannot verify whether Unreal Editor is closed: " + str(exc)) from exc
    matches = []
    for pid, command in processes:
        normalized = command.replace("\\", "/").casefold()
        # Bare project names are accepted by Unreal, too. Missing/ambiguous command
        # lines cannot establish that the process belongs to a different project.
        if (not normalized or project.name.casefold() in normalized or
                ".uproject" not in normalized):
            matches.append(pid)
    return matches


def require_editor_closed(project):
    matches = project_editors(project)
    if matches:
        raise AgentError(f"Close Unreal Editor for this operation (PID {matches[0]}). "
                         "For live edits enable LiveEditor in the project.")


def live_inbox(project, saved):
    root = saved / "Live"
    if not root.is_dir():
        return None
    matches = project_editors(project)
    if not matches:
        return None
    if len(matches) != 1:
        raise AgentError("Multiple or ambiguous Unreal Editor sessions. Cannot select a live editor.")
    marker = root / f"{matches[0]}.session"
    if not marker.is_file():
        return None
    session = marker.read_text(encoding="utf-8-sig")
    if len(session) != 32 or any(c not in "0123456789abcdef" for c in session) or not (root / session).is_dir():
        raise AgentError("Invalid live editor session. Restart the editor.")
    return root / session


def live_exchange(inbox, fields, timeout):
    token = uuid.uuid4().hex
    pending = inbox / "pending.json"
    result = inbox / (token + ".json")
    temp = inbox / (token + ".tmp")
    if pending.exists() or (inbox / "claimed.json").exists():
        raise AgentError("Editor is still handling a live request. Inspect before retrying.")
    payload = dict(fields, id=token, expires=time.time() + timeout)
    temp.write_text(json.dumps(payload, ensure_ascii=False, allow_nan=False), encoding="utf-8")
    temp.rename(pending)
    deadline = time.monotonic() + timeout
    while not result.is_file():
        if time.monotonic() >= deadline:
            try:
                pending.unlink()
            except FileNotFoundError:
                raise AgentError("Editor claimed the request but timed out. Save state unknown. Inspect before retrying.")
            raise AgentError("Editor did not accept the request before timeout. No changes made.")
        time.sleep(.05)
    response = read_json(result.read_text(encoding="utf-8-sig"))
    result.unlink()
    if (not isinstance(response, dict) or type(response.get("ok")) is not bool
            or not response.get("live_editor") or response.get("protocol_version") != PROTOCOL_VERSION):
        raise AgentError("Unexpected editor response. Inspect before retrying.")
    return response


def find_editor(engine):
    if not engine:
        engine = os.environ.get("UE_ENGINE_ROOT")
    if not engine and os.name == "nt":
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\EpicGames\Unreal Engine\5.4") as key:
                engine = winreg.QueryValueEx(key, "InstalledDirectory")[0]
        except OSError:
            pass
    if not engine:
        raise AgentError("Set --engine or UE_ENGINE_ROOT to your Unreal Engine 5.4 installation")
    root = Path(engine).expanduser().resolve()
    if root.is_file():
        return root
    candidates = [root / "Engine/Binaries/Win64/UnrealEditor-Cmd.exe",
                  root / "Engine/Binaries/Linux/UnrealEditor-Cmd",
                  root / "Engine/Binaries/Linux/UnrealEditor",
                  root / "Engine/Binaries/Mac/UnrealEditor.app/Contents/MacOS/UnrealEditor"]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise AgentError(f"UnrealEditor commandlet executable not found in {root}")


class Client:
    def __init__(self, project, engine=None, timeout=300, lock_timeout=60):
        self.project = Path(project).expanduser().resolve()
        if self.project.suffix.lower() != ".uproject" or not self.project.is_file():
            raise AgentError("--project must point to an existing .uproject file")
        self.editor = find_editor(engine)
        if not math.isfinite(timeout) or timeout <= 0 or not math.isfinite(lock_timeout) or lock_timeout < 0:
            raise AgentError("Timeouts must be finite; process timeout > 0 and lock timeout >= 0")
        self.timeout, self.lock_timeout = timeout, lock_timeout
        self.saved = self.project.parent / "Saved/UAssetAgent"

        self.draft = None

    @staticmethod
    def _send_draft(directory, command):
        token = uuid.uuid4().hex
        temp = directory / "command.tmp"
        temp.write_text(json.dumps(dict(command, token=token), allow_nan=False), encoding="utf-8")
        temp.replace(directory / "command.json")
        return token

    def close_draft(self, *, discarded=False):
        draft, self.draft = self.draft, None
        if not draft or draft["process"].poll() is not None:
            return
        process = draft["process"]
        try:
            if not discarded:
                self._send_draft(draft["directory"], dict(op="discard", draft_revision=draft["revision"]))
            process.wait(timeout=10)
        except (OSError, subprocess.TimeoutExpired):
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)

    def draft_command(self, command):
        op = command.get("op")
        allowed = {"open": {"asset", "expected_revision", "actor", "mesh", "rig"},
                   "edit": {"edits"}, "undo": set(), "discard": set(), "commit": {"dry_run"},
                   "preview": {"frames", "bones"}, "capture": {"frames", "view", "inline"},
                   "validate": {"frames", "bones", "feet", "contacts", "thresholds", "checks", "start", "end"}}
        if not isinstance(op, str) or op not in allowed:
            raise AgentError("Unknown draft operation")
        extra = set(command) - {"action", "op"} - allowed[op]
        if op != "open":
            extra -= {"draft_id", "draft_revision"}
        if extra:
            raise AgentError(f"Unexpected fields for draft {op}: {', '.join(sorted(extra))}")
        if type(command.get("dry_run", True)) is not bool:
            raise AgentError("dry_run must be a boolean")
        if self.draft and self.draft["process"].poll() is not None:
            self.draft = None
        if op == "open":
            if self.draft:
                raise AgentError("Commit or discard the current draft first")
            base = {k: command[k] for k in ("asset", "expected_revision", "actor") if k in command}
            validate_request(dict(base, action="animation_set_bone_keys"))
            request = dict(base, action="animation_draft_worker", dry_run=True)
            for key in ("mesh", "rig"):
                if key in command:
                    request[key] = command[key]
            with project_lock(self.saved / "project.lock", self.lock_timeout):
                proc, directory = self._commandlet(request)
            self.draft = dict(process=proc, directory=directory, base=base, revision=0, edits=[])
            token = "open"
        else:
            if not self.draft or command.get("draft_id") != self.draft["directory"].name:
                raise AgentError("Unknown or expired draft")
            d = self.draft
            directory, proc = d["directory"], d["process"]
            if type(command.get("draft_revision")) is not int or command["draft_revision"] != d["revision"]:
                raise AgentError("Draft revision conflict")
            if op == "commit":
                if not d["edits"]:
                    raise AgentError("Nothing to commit")
                publish = dict(d["base"], action="animation_set_bone_keys",
                               edits=[e for group in d["edits"] for e in group], dry_run=command.get("dry_run", True))
                result = self.execute(publish)
                result.update(draft_id=directory.name, draft_revision=d["revision"])
                if result.get("saved"):
                    self.close_draft()
                return result
            token = self._send_draft(directory, command)
        reply = directory / (token + ".reply")
        deadline = time.monotonic() + self.timeout
        while not reply.is_file():
            if proc.poll() is not None or time.monotonic() >= deadline:
                self.close_draft()
                failure = directory / "response.json"
                error = read_json(failure.read_text(encoding="utf-8-sig")).get("error") if failure.exists() else None
                raise AgentError(f"{error or 'Draft worker unavailable'}. Logs: {directory}")
            time.sleep(.04)
        result = read_json(reply.read_text(encoding="utf-8"))
        result.update(logs=str(directory), saved=False)
        if result["ok"]:
            self.draft["revision"] = result["draft_revision"]
            if op == "edit":
                self.draft["edits"].append(command["edits"])
            elif op == "undo":
                self.draft["edits"].pop()
            elif op == "discard":
                self.close_draft(discarded=True)
        return result

    def execute(self, request):
        if isinstance(request, dict) and request.get("action") == "animation_draft":
            if len(json.dumps(request, allow_nan=False).encode("utf-8")) > MAX_REQUEST_BYTES:
                raise AgentError("Request exceeds 4 MiB")
            return self.draft_command(request)
        if isinstance(request, dict) and request.get("action") in ("import_batch", "import_batch_status"):
            if len(json.dumps(request, allow_nan=False).encode("utf-8")) > MAX_REQUEST_BYTES:
                raise AgentError("Request exceeds 4 MiB. Use manifest")
            return import_batch_command(self, request)
        validate_request(request)
        with project_lock(self.saved / "project.lock", self.lock_timeout):
            action = request["action"]
            inbox = None
            if action in LIVE_BATCH | {"inspect", "components", "apply", "create"}:
                inbox = live_inbox(self.project, self.saved)
            if inbox:
                response = self._live(request, inbox)
            else:
                if action not in DISK_QUERIES or action == "animation_pie":
                    require_editor_closed(self.project)
                response = self._commandlet(request)
            if action in LEVEL_READ and response["ok"]:
                self._report_unsaved(request["asset"], response)
            if action == "asset_apply" and response["ok"] and response.get("saved") and any(
                    op["op"] == "regenerate_lods" for op in request.get("operations", [])):
                self._verify_saved_lods(request["asset"], response)
            if response["ok"] and request.get("result_file", "operations_file" in request):
                target = self.saved / "Results" / (Path(response["logs"]).name + ".json")
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text(json.dumps(response, ensure_ascii=False), encoding="utf-8")
                response = dict(summarize(response), result_file=str(target))
            return response

    def _report_unsaved(self, asset, response):
        """Queries read the saved map. Say whether an open editor holds a newer one."""
        try:
            inbox = live_inbox(self.project, self.saved)
            if inbox:
                reply = live_exchange(inbox, dict(action="live_dirty", asset=asset), 10)
                response["editor_has_unsaved_changes"] = reply["editor_dirty"] if reply["ok"] else None
        except (AgentError, OSError, KeyError):
            response["editor_has_unsaved_changes"] = None

    def _verify_saved_lods(self, asset, response):
        # A fresh process reads the published package even when the editor is open.
        response["lods_verified"] = False
        try:
            actual = self._commandlet(dict(action="asset_inspect", asset=asset))
            response["verification_logs"] = actual.get("logs")
            if not actual["ok"]:
                raise AgentError(actual.get("error", "Mesh inspection failed"))
            levels = actual.get("lod_details")
            if not isinstance(levels, list) or len(levels) < 2 or len(levels) != actual.get("lods") or not actual.get("revision"):
                raise AgentError("Reloaded mesh has incomplete LOD data")
            for key in ("revision", "lods", "lod_details", "material_slots", "skeleton", "physics_asset", "collision"):
                if actual.get(key) != response.get(key):
                    raise AgentError(f"Reloaded {key} differs from the save result")
            response["lods_verified"] = True
        except (AgentError, OSError, ValueError) as exc:
            response.update(ok=False, error=f"Mesh saved. LOD verification failed. Inspect before retrying. {exc}")

    def _live(self, request, inbox):
        action = request["action"]
        if action in {"inspect", "components"}:
            return live_exchange(inbox, request, self.timeout)
        if action in LIVE_BATCH:
            ready = live_exchange(inbox, {"action": "live_check"}, self.timeout)
            if not ready["ok"]:
                return ready
            response = self._commandlet(dict(request, action="stage_" + action))
            response["live_editor"] = True
            if not response["ok"] or response.get("dry_run"):
                return response
            if response.get("saved") or response.get("protocol_version") != PROTOCOL_VERSION:
                raise AgentError("Unexpected live worker response. Inspect before retrying.")
            if not response.get("staged"):
                if action in {"replace_references", "fixup_redirectors", "level_apply", "landscape_import", "import_items"}:
                    return response
                raise AgentError("Worker produced no live publication plan")
            if live_inbox(self.project, self.saved) != inbox:
                raise AgentError("Editor session changed. Nothing published.")
            publication = live_exchange(inbox, dict(action="live_publish", stage=Path(response["logs"]).name), self.timeout)
            if not publication.get("saved"):
                response.pop("revision", None)
                response.pop("deleted_redirectors", None)
                for mesh in response.get("meshes", []):
                    mesh.pop("revision", None)
            if publication.get("saved") and action in {"replace_references", "move_asset"}:
                response["changed_packages"] = list(response["staged"])
            if publication.get("saved") and action == "fixup_redirectors":
                response["saved_assets"] = [name for name, change in response["staged"].items() if change["after"]]
            response.update(publication)
            return response
        target = dict(action=action, asset=request["asset"])
        if action == "apply":
            if "expected_revision" not in request:
                raise AgentError("Live edits require expected_revision from inspection")
            target["expected_revision"] = request["expected_revision"]
        ready = live_exchange(inbox, target, self.timeout)
        if not ready["ok"]:
            return ready
        response = self._commandlet(dict(request, action="stage_" + action))
        response["live_editor"] = True
        if not response["ok"] or response.get("dry_run"):
            return response
        if response.get("saved") or not response.get("staged_revision"):
            raise AgentError("Unexpected staging response. Inspect before retrying.")
        if live_inbox(self.project, self.saved) != inbox:
            raise AgentError("Editor session changed. Staged Blueprint was not published.")
        target.update(stage=Path(response["logs"]).name, staged_revision=response.pop("staged_revision"))
        response.update(live_exchange(inbox, target, self.timeout))
        return response

    def _commandlet(self, request):
        disk_query = request["action"] in DISK_QUERIES
        run_dir = self.saved / "Runs" / uuid.uuid4().hex
        run_dir.mkdir(parents=True)
        request_path = run_dir / "request.json"
        response_path = run_dir / "response.json"
        log_path = run_dir / "unreal.log"
        request_path.write_text(json.dumps(request, indent=2, ensure_ascii=False, allow_nan=False), encoding="utf-8")
        command = [str(self.editor), str(self.project), "-run=UAssetAgent",
                   f"-Request={request_path}", f"-Response={response_path}",
                   "-unattended", "-nop4", "-NullRHI", "-nosound", "-nosplash",
                   "-UTF8Output", f"-abslog={log_path}"]
        action = request["action"].removeprefix("stage_")
        mesh_capture = action == "animation_capture_frames" and request.get("mesh")
        rig_keys = action in {"sequence_create", "sequence_apply"} and any(
            isinstance(op, dict) and op.get("op") == "control_keys" for op in request.get("operations", []))
        bind_level = action in {"sequence_create", "sequence_apply"} and request.get("level")
        retarget = action == "animation_derive_sequence" and request.get("retarget")
        if rig_keys or bind_level or retarget or action in {"animation_bake_control_rig", "sequence_preview", "animation_pie"}:
            command[2:5] = [f"-UAssetMotionWorker={run_dir.name}", "-RenderOffscreen",
                            "-NoCompile", "-NoCompileEditor", "-NoLiveCoding", "-NoHotReloadFromIDE",
                            "-NoEditorAnalytics", "-NoAssetRegistryCache"]
            if action == "animation_pie":
                command.insert(2, request.get("map", "/Engine/Maps/Entry"))
                command.extend(["-UAssetAgentPlayback", "-NoAutoSave", "-NoSound", "-NoSteam"])
            if (action == "animation_pie" and "capture" in request) or (action == "sequence_preview" and "render" in request):
                command.remove("-NullRHI")
        if action == "landscape_import" and request.get("dry_run") is False:
            # Unreal merges landscape edit layers on the GPU.
            command[command.index("-NullRHI")] = "-AllowCommandletRendering"
        try:
            with (run_dir / "process.log").open("wb") as output:
                if action == "animation_draft_worker":
                    return subprocess.Popen(command, cwd=self.project.parent, stdin=subprocess.DEVNULL,
                                            stdout=output, stderr=subprocess.STDOUT,
                                            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0), run_dir
                result = subprocess.run(command, cwd=self.project.parent, stdout=output,
                                        stderr=subprocess.STDOUT, timeout=self.timeout,
                                        creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
        except subprocess.TimeoutExpired as exc:
            if mesh_capture:
                raise AgentError(f"Mesh rendering timed out. Omit mesh for skeletal capture. Logs: {run_dir}") from exc
            raise WorkerStopped(f"Unreal timed out. Inspect the asset and logs before retrying; save state is unknown. Logs: {run_dir}") from exc
        except OSError as exc:
            raise AgentError(f"Cannot launch Unreal: {exc}. Logs: {run_dir}") from exc
        if not response_path.is_file():
            if mesh_capture:
                raise AgentError(f"Mesh rendering unavailable. Omit mesh for skeletal capture. Inspect {run_dir}")
            raise WorkerStopped(f"Unreal exited with code {result.returncode} without a response. Build/enable UAssetAgent and inspect {run_dir}")
        try:
            response = read_json(response_path.read_text(encoding="utf-8-sig"))
        except (ValueError, UnicodeError) as exc:
            raise AgentError(f"Invalid commandlet response. Logs: {run_dir}") from exc
        if not isinstance(response, dict) or not isinstance(response.get("ok"), bool):
            raise AgentError(f"Malformed commandlet response. Logs: {run_dir}")
        response["logs"] = str(run_dir)
        response["process_exit_code"] = result.returncode
        if disk_query:
            response["may_not_see_unsaved_editor_changes"] = True
        if result.returncode != 0 and response["ok"]:
            response.update(ok=False, error=f"Unreal exited with code {result.returncode} after writing a response; inspect saved state before retrying")
        if request["action"] == "diff" and response["ok"]:
            response["changes"] = compare_blueprints(response.pop("a"), response.pop("b"), request.get("normalize_paths", {}))
            response["identical"] = not response["changes"]
        return response


def install_plugin(project, source=ROOT, update=False):
    project = Path(project).expanduser().resolve()
    source = Path(source).resolve()
    if not project.is_file() or project.suffix.lower() != ".uproject":
        raise AgentError("--project must be an existing .uproject")
    if not (source / "UAssetAgent.uplugin").is_file():
        raise AgentError("Plugin source does not contain UAssetAgent.uplugin")
    destination = project.parent / "Plugins/UAssetAgent"
    if destination.resolve() == source:
        raise AgentError("Source and destination plugin directories must differ")
    with project_lock(project.parent / "Saved/UAssetAgent/project.lock"):
        require_editor_closed(project)
        if destination.exists() and not update:
            raise AgentError(f"Plugin already exists at {destination}; use --update to replace its files")
        descriptor = read_json(project.read_text(encoding="utf-8-sig"))
        if not isinstance(descriptor, dict):
            raise AgentError("Project descriptor must be a JSON object")
        plugins = descriptor.setdefault("Plugins", [])
        if not isinstance(plugins, list) or any(not isinstance(p, dict) or not isinstance(p.get("Name"), str) for p in plugins):
            raise AgentError("Invalid Plugins field in .uproject")
        existing = next((p for p in plugins if p.get("Name") == "UAssetAgent"), None)
        if existing is None:
            plugins.append({"Name": "UAssetAgent", "Enabled": True})
        else:
            existing["Enabled"] = True
        destination.mkdir(parents=True, exist_ok=True)
        for name in ("Source", "Binaries", "Config", "Resources"):
            if (source / name).is_dir():
                shutil.copytree(source / name, destination / name, dirs_exist_ok=True)
        shutil.copy2(source / "UAssetAgent.uplugin", destination / "UAssetAgent.uplugin")
        if (source / "LICENSE").is_file():
            shutil.copy2(source / "LICENSE", destination / "LICENSE")
        backup = project.with_name(project.name + "." + uuid.uuid4().hex[:8] + ".bak")
        shutil.copy2(project, backup)
        temporary = project.with_name(project.name + ".uasset-agent.tmp")
        temporary.write_text(json.dumps(descriptor, indent=2) + "\n", encoding="utf-8")
        os.replace(temporary, project)
    return {"ok": True, "plugin": str(destination), "project_backup": str(backup),
            "next": ("Start the MCP server with this project's UE 5.4.4 editor."
                     if (source / "Binaries/Win64/UnrealEditor-UAssetAgent.dll").is_file()
                     else "Build the project's Development Editor target for UE 5.4 before using the tool.")}


def tool_definitions():
    asset = {"type": "string", "description": "Unreal package path under /Game or an enabled project content plugin, e.g. /ShooterCore/Experiences/B_ShooterGame_Elimination"}
    response_options = {
        "response_mode": {"type": "string", "enum": ["full", "summary", "graph"], "default": "full",
                          "description": "summary omits nodes, pins and class defaults; graph returns one graph. full preserves the complete snapshot."},
        "graph": {"type": "string", "description": "Required with response_mode graph: exact graph name or object path from a summary."},
        "include_components": {"type": "boolean", "default": True, "description": "Set false to omit components from full or summary."}}
    definitions = []
    import_fields = {
        "source": {"type": "string", "description": "Absolute file under a configured import root."},
        "source_sha256": {"type": "string", "pattern": "^[a-fA-F0-9]{64}$"},
        "replace": {"type": "boolean", "default": False},
        "expected_revision": {"type": "string", "pattern": "^[0-9a-f]{40}$"},
        "dry_run": {"type": "boolean", "default": True}}
    mesh_options = {key: {"type": "boolean", "default": key == "convert_scene"} for key in MESH_FLAGS}
    mesh_options.update(uniform_scale={"type": "number", "minimum": 1.17549436e-38, "maximum": 3.40282346e38, "default": 1},
                        normals={"type": "string", "enum": list(NORMAL_METHODS), "default": "import"})
    revision = {"type": "string", "pattern": "^[0-9a-f]{40}$"}
    vector = {"type": "array", "items": {"type": "number"}, "minItems": 3, "maxItems": 3}
    navigation = {"points": {"type": "array", "maxItems": 10000, "items": vector},
                  "paths": {"type": "array", "maxItems": 1000, "items": {"type": "object", "required": ["start", "end"], "additionalProperties": False,
                                                                       "properties": {"start": vector, "end": vector}}},
                  "extent": dict(vector, description="Search distance around each point in cm. Default [150, 150, 300]."),
                  "agent": {"type": "string", "description": "Navigation agent name. Defaults to the map's main navigation data."}}
    specs = [
        ("blueprint_import_animation", "Import one FBX animation take on an existing project skeleton, without importing a mesh. The response lists takes.",
         dict(import_fields, asset=asset, skeleton=asset, take={"type": "string"}, start_frame={"type": "integer"}, end_frame={"type": "integer"},
              sample_rate={"type": "integer", "minimum": 0, "maximum": 240}), ["source", "asset", "skeleton"]),
        ("blueprint_import_skeletal_mesh", "Import one skinned FBX to a mesh package. Reuse a compatible skeleton or generate one, optionally create physics bodies. Preview before saving.",
         {**import_fields, "asset": asset, "skeleton": asset,
          "create_physics_asset": {"type": "boolean", "default": False},
          "materials": {"type": "object", "additionalProperties": {"type": "string"}},
          "options": {"type": "object", "additionalProperties": False,
                      "properties": {**{k: mesh_options[k] for k in ("uniform_scale", "normals", "convert_scene", "force_front_x")},
                                     "morph_targets": {"type": "boolean", "default": False}}}},
         ["source", "asset"]),
        ("blueprint_import_static_mesh", "Import FBX static meshes. Preview bounds, slots, UVs and collision before saving. Supply revisions to replace.",
         {**import_fields, "destination": {"type": "string", "description": "Project package folder"},
          "combine_meshes": {"type": "boolean", "default": True},
          "lods": {"type": "string", "enum": ["from_file"],
                   "description": "Import each FBX LodGroup as one mesh named after the group. Omit for legacy import."},
          "lod_screen_sizes": {"type": "array", "minItems": 1, "maxItems": 8,
                               "items": {"type": "number", "minimum": 0, "maximum": 1},
                               "description": "With lods: from_file, one strictly decreasing value per LOD. Defaults to automatic."},
          "options": {"type": "object", "properties": mesh_options, "additionalProperties": False},
          "materials": {"type": "object", "additionalProperties": {"type": "string"}},
          "expected_revisions": {"type": "object", "additionalProperties": import_fields["expected_revision"]}},
         ["source", "destination"]),
        ("blueprint_import_texture", "Import a PNG as color, DirectX normal, packed masks or UI. Defaults to a dry run.",
         {**import_fields, "asset": asset, "kind": {"type": "string", "enum": list(TEXTURE_KINDS)},
          "flip_green": {"type": "boolean", "default": False},
          "mipmaps": {"type": "boolean", "description": "UI only. Enable mipmaps for downscaled images. Defaults to false."}},
         ["source", "asset", "kind"]),
        ("blueprint_import_font", "Import a TTF or OTF as a Font Face. Replacing keeps the asset, its references and its settings. Defaults to a dry run. Edit composite Fonts with blueprint_asset_create and blueprint_asset_apply.",
         {**import_fields, "asset": asset, "hinting": {"type": "string", "enum": list(FONT_HINTING)},
          "loading_policy": {"type": "string", "enum": list(FONT_LOADING)}}, ["source", "asset"]),
        ("blueprint_import_batch", "Import many files in a background run. Start with items or a manifest file. The default dry run checks every item and records its revision. Then pass run with dry_run false to import, or to continue a stopped run. Failed items do not stop the others.", {
            "items": {"type": "array", "maxItems": 5000, "items": {"type": "object", "required": ["type", "source"], "properties": {
                "type": {"type": "string", "enum": sorted(a.removeprefix("import_") for a in IMPORT_ACTIONS)}}},
                "description": "Each item takes the fields of blueprint_import_<type>, without dry_run."},
            "manifest": {"type": "string", "description": "Absolute .json file with an items array."},
            "manifest_sha256": import_fields["source_sha256"],
            "run": {"type": "string", "pattern": "^[0-9a-f]{32}$"}, "dry_run": {"type": "boolean", "default": True}}, []),
        ("blueprint_import_batch_status", "Read the progress of a batch import, with one line per asset, or cancel it. A cancelled run stops before its next file and can continue later.",
         {"run": {"type": "string", "pattern": "^[0-9a-f]{32}$"}, "cancel": {"type": "boolean", "default": False}}, ["run"]),
        ("blueprint_table_inspect", "Inspect DataTable row schema and names, or read one named row. Use add_table_row or patch_table_row in blueprint_asset_apply.",
         {"asset": asset, "row": {"type": "string"}, "offset": {"type": "integer", "minimum": 0},
          "limit": {"type": "integer", "minimum": 1, "maximum": 1000}}, ["asset"]),
        ("blueprint_duplicate_asset", "Duplicate a standalone asset to a new project package. Preview the shared dependencies, then pass source_revision as expected_revision to save.",
         {"from": asset, "to": asset, "expected_revision": {"type": "string"}, "dry_run": {"type": "boolean", "default": True}}, ["from", "to"]),
        ("blueprint_trace_experience", "Trace a Lyra experience or search experiences in a mount for settings such as a widget class. Returns source package, revision and editable property paths.",
         {"asset": asset, "path": {"type": "string"}, "search": {"type": "string"}}, []),
        ("blueprint_search_assets", "Search all project assets by folder or mount, name substring, exact asset class or exact native Blueprint parent.",
         {"path": {"type": "string"}, "name": {"type": "string"}, "class": {"type": "string"}, "native_parent": {"type": "string"},
          "offset": {"type": "integer", "minimum": 0}, "limit": {"type": "integer", "minimum": 1, "maximum": 1000}}, []),
        ("blueprint_list", "List Blueprints under a /Game or project plugin folder, e.g. /ShooterCore. Defaults to /Game.", {"path": {"type": "string"}}, []),
        ("blueprint_diff", "Compare two Blueprint packages or MCP backups. Includes K2 nodes by GUID, variables, class defaults, components, pins, links, Control Rig model graphs and initial hierarchy transforms.",
         {"a": {"type": "string"}, "b": {"type": "string"}, "normalize_paths": {"type": "object", "additionalProperties": {"type": "string"}}}, ["a", "b"]),
        ("blueprint_asset_inspect", "Inspect a saved non-Blueprint asset, including mesh dimensions, LOD triangles and screen sizes, collision, material slots, texture settings, editable properties and revision.",
         {"asset": asset, "sample_points": {"type": "array", "items": {"type": "array", "items": {"type": "number"}}}}, ["asset"]),
        ("blueprint_asset_apply", "Edit Blend Spaces, Aim Offsets, montage sections, notify events, mesh LODs, material slots, enums, structs, properties, arrays, Enhanced Input bindings and owned subobjects. Defaults to a dry run. Read blueprint_protocol for operations.",
         {"asset": asset, "expected_revision": {"type": "string", "pattern": "^[0-9a-f]{40}$"},
          "expected_revisions": {"type": "object", "description": "Enum/struct saves with consumers require the revisions map returned by preview.", "additionalProperties": {"type": "string", "pattern": "^[0-9a-f]{40}$"}},
          "operations": {"type": "array", "items": {"type": "object"}, "maxItems": 1000},
          "operations_file": {"type": "string", "description": "Absolute .json file with an operations array, instead of operations. Allows 100000 operations. Default folder: <project>/Saved/UAssetAgent/Operations."},
            "operations_sha256": {"type": "string", "pattern": "^[a-fA-F0-9]{64}$"},
            "result_file": {"type": "boolean", "description": "Write the full result to a file and return counts. Defaults to true with operations_file."},
          "dry_run": {"type": "boolean", "default": True}}, ["asset", "expected_revision"]),
        ("blueprint_asset_create", "Create a concrete data asset or an asset with a compatible headless factory, including initial properties and owned subobjects. Defaults to a dry run.",
         {"asset": asset, "class": {"type": "string"}, "properties": {"type": "object", "additionalProperties": {"type": "string"}},
          "montage": {"type": "object", "properties": {"sequence": asset, "skeleton": asset, "slot": {"type": "string"}},
                      "required": ["sequence"], "additionalProperties": False},
          "operations": {"type": "array", "items": {"type": "object"}, "maxItems": 1000},
          "dry_run": {"type": "boolean", "default": True}}, ["asset", "class"]),
        ("blueprint_material_create", "Create a master material from a node graph, including UI, translucent and custom HLSL materials. Compiles before saving and returns shader errors, instruction and sampler counts. Defaults to a dry run. Read blueprint_protocol for nodes.", {
          "asset": asset, "dry_run": {"type": "boolean", "default": True},
          "domain": {"type": "string", "enum": list(MATERIAL_DOMAINS), "default": "surface"},
          "blend_mode": {"type": "string", "enum": list(MATERIAL_BLENDS), "default": "opaque"},
          "shading_model": {"type": "string", "description": "Engine shading model, e.g. default_lit or unlit."},
          "translucency_lighting": {"type": "string", "enum": list(MATERIAL_LIGHTING),
                                    "description": "surface or surface_per_pixel_lighting activates normal and roughness on translucent materials."},
          "two_sided": {"type": "boolean", "default": False}, "skeletal_mesh": {"type": "boolean", "default": True},
          "opacity_mask_clip_value": {"type": "number"}, "use_material_attributes": {"type": "boolean", "default": False},
          "usage": {"type": "object", "additionalProperties": {"type": "boolean"}, "description": "Usage flags, e.g. {\"nanite\": true}."},
          "nodes": {"type": "array", "minItems": 1, "maxItems": 256, "items": {
              "type": "object", "required": ["id", "type"],
              "properties": {"id": {"type": "string"}, "type": {"type": "string", "enum": list(MATERIAL_NODES)}}}},
          "outputs": {"type": "object", "minProperties": 1, "additionalProperties": False,
                      "properties": {k: {"type": ["string", "object"]} for k in MATERIAL_OUTPUTS}}}, ["asset", "nodes", "outputs"]),
        ("blueprint_material_inspect", "Inspect a master material graph with all node values, settings and output connections, or a Material Instance Constant and its parameters.", {"asset": asset}, ["asset"]),
        ("blueprint_material_apply", "Edit a master material graph and its settings, or a Material Instance Constant. Master edits compile before saving. Defaults to a dry run. Read blueprint_protocol for operations.", {
            "asset": asset, "expected_revision": {"type": "string", "pattern": "^[0-9a-f]{40}$"},
            "operations": {"type": "array", "items": {"type": "object"}, "maxItems": 1000},
            "dry_run": {"type": "boolean", "default": True}}, ["asset", "expected_revision", "operations"]),
        ("blueprint_level_inspect", "Inspect placed actors in a map's persistent level, including World Partition actors. Returns GUIDs, transforms, tags, instance property overrides, volume bounds, referenced assets and a revision.", {
            "asset": asset, "search": {"type": "string", "description": "Match actor name, label, class path or GUID."},
            "result_file": {"type": "boolean", "default": False, "description": "Write the full result to a file and return counts."}}, ["asset"]),
        ("blueprint_level_apply", "Move, replace, spawn, shape, delete or edit placed actors, including World Partition actors. Takes operations inline or from a file. Defaults to a dry run. Use the revision from level inspection and read blueprint_protocol for operations.", {
            "asset": asset, "expected_revision": revision,
            "operations": {"type": "array", "items": {"type": "object"}, "maxItems": 1000},
            "operations_file": {"type": "string", "description": "Absolute .json file with an operations array, instead of operations. Allows 100000 operations. Default folder: <project>/Saved/UAssetAgent/Operations."},
            "operations_sha256": {"type": "string", "pattern": "^[a-fA-F0-9]{64}$"},
            "result_file": {"type": "boolean", "description": "Write the full result to a file and return counts. Defaults to true with operations_file."},
            "dry_run": {"type": "boolean", "default": True}}, ["asset", "expected_revision"]),
        ("blueprint_level_ground", "Read ground height, surface normal and hit actor below x/y points of a saved map. The landscape is reported separately, so props never hide it.", {
            "asset": asset, "points": {"type": "array", "minItems": 1, "maxItems": 10000, "items": dict(vector, minItems=2, maxItems=2)},
            "landscape_only": {"type": "boolean", "default": False}, "top": {"type": "number", "default": 500000},
            "bottom": {"type": "number", "default": -500000}, "result_file": {"type": "boolean", "default": False}}, ["asset", "points"]),
        ("blueprint_navigation_build", "Build a map's navigation, wait until it is finished, test places and save the map. Defaults to a dry run, which builds without saving.", {
            "asset": asset, "expected_revision": revision, **navigation,
            "require_navigation": {"type": "boolean", "default": False, "description": "Save only if every tested point and path has navigation."},
            "dry_run": {"type": "boolean", "default": True}}, ["asset", "expected_revision"]),
        ("blueprint_navigation_test", "Test a saved map's navigation: is there navigation near each point, and is there a path between each pair and how long is it?",
         {"asset": asset, **navigation}, ["asset"]),
        ("blueprint_landscape_inspect", "Inspect a map's landscapes: size, transform, height range, edit layers, material and paint layers.",
         {"asset": asset, "landscape": {"type": "string", "description": "Actor name, label or GUID."}}, ["asset"]),
        ("blueprint_landscape_import", "Import a 16-bit grayscale PNG heightmap into a landscape edit layer. The resolution must match. Defaults to a dry run, which reports the height range and how much changes.", {
            "asset": asset, "expected_revision": revision, "landscape": {"type": "string", "description": "Required if the map has several."},
            "layer": {"type": "string", "description": "Edit layer name. Required if the landscape has edit layers."},
            "source": import_fields["source"], "source_sha256": import_fields["source_sha256"],
            "dry_run": {"type": "boolean", "default": True}}, ["asset", "expected_revision", "source", "source_sha256"]),
        ("blueprint_references", "Read package dependents or dependencies from Unreal's Asset Registry. Can traverse recursively and include soft references.", {
            "asset": asset, "direction": {"type": "string", "enum": ["referencers", "dependencies"], "default": "referencers"},
            "recursive": {"type": "boolean", "default": False}, "include_soft": {"type": "boolean", "default": True}}, ["asset"]),
        ("blueprint_find_path", "Find packages under a folder with a reference into a package path prefix. Includes map imports and World Partition actors.", {
            "path_prefix": {"type": "string", "description": "Target package or folder, e.g. /Game/Ocean."},
            "folder": {"type": "string", "default": "/Game", "description": "Source folder to search recursively."},
            "include_soft": {"type": "boolean", "default": True}}, ["path_prefix"]),
        ("blueprint_move_asset", "Move or rename a saved project asset, rewrite its referencers and compile affected Blueprints. Use the revisions from preview to save.", {
            "from": asset, "to": asset, "leave_redirector": {"type": "boolean", "default": False},
            "dry_run": {"type": "boolean", "default": True},
            "expected_revisions": {"type": "object", "additionalProperties": {"type": "string", "pattern": "^[0-9a-f]{40}$"}}}, ["from", "to"]),
        ("blueprint_replace_references", "Replace references to one asset within selected packages or folders. Dry run previews edits and Blueprint compile diagnostics. Saves require the preview's revisions.", {
            "from": asset, "to": asset, "scope": {"type": "array", "items": asset, "minItems": 1, "maxItems": 1000},
            "exclude_maps": {"type": "boolean", "default": True}, "dry_run": {"type": "boolean", "default": True},
            "expected_revisions": {"type": "object", "additionalProperties": {"type": "string", "pattern": "^[0-9a-f]{40}$"}}},
         ["from", "to", "scope"]),
        ("blueprint_redirectors", "List on-disk redirectors recursively, including missing destinations. Reports destination, chain and resolved/missing/cycle/unknown status from asset registry metadata; does not fix or delete assets.",
         {"path": {"type": "string", "default": "/Game"}}, []),
        ("blueprint_delete_asset", "Delete a single project content asset with backup and registry referencer check. Defaults to dry run and force:false. force:true can leave broken references; read blueprint_protocol. Use revision from inspection or the deletion dry run.",
         {"asset": asset, "expected_revision": {"type": "string", "pattern": "^[0-9a-f]{40}$"},
          "dry_run": {"type": "boolean", "default": True}, "force": {"type": "boolean", "default": False}}, ["asset"]),
        ("blueprint_fixup_redirectors", "Fix redirectors recursively in a project content folder. Defaults to dry run; returns revisions for expected_revisions on save. Backs up affected packages and compiles referencing Blueprints before saving. Broken destinations abort. Multi-package disk failures can leave partial results; read blueprint_protocol.",
         {"path": {"type": "string", "default": "/Game"}, "dry_run": {"type": "boolean", "default": True},
          "expected_revisions": {"type": "object", "additionalProperties": {"type": "string", "pattern": "^[0-9a-f]{40}$"}}}, []),
        ("blueprint_components", "Inspect local, inherited Blueprint and native component template defaults without graph output. Returns component selectors and file revision for set_component_default operations.",
         {"asset": asset}, ["asset"]),
        ("blueprint_compile", "Compile one Blueprint or recursively compile a folder in one Unreal process, without saving. Returns counts and only failures with diagnostics. Includes Blueprint subclasses. Reads the saved packages; allow a long timeout for /Game.",
         {"path": {"type": "string", "default": "/Game", "description": "Blueprint package or recursive folder under /Game or a project plugin mount. Defaults to the /Game tree."}}, []),
        ("blueprint_inspect", "Inspect K2, Gameplay Ability, Editor Utility, Control Rig, Animation, Widget, Interface, Macro Library, Function Library or Lyra experience and item-definition Blueprints: graphs, pose links, animation bindings, widget trees, class defaults, owned subobjects and revision. summary omits nodes and pins; graph selects one graph.", {"asset": asset}, ["asset"]),
        ("blueprint_functions", "Discover callable functions and parameter types on a class, e.g. /Script/Engine.KismetSystemLibrary.",
         {"class": {"type": "string"}, "search": {"type": "string"}}, ["class"]),
        ("blueprint_apply", "Edit and compile a Blueprint, including Gameplay Ability and Editor Utility subclasses. In an AnimGraph use add_node with kind retarget_pose_from_mesh and a retargeter package, then connect Pose to Output Pose (Result). Control Rig uses the rig operations described by blueprint_protocol. Supports reparenting, inherited variable retargeting, animation properties and bindings, widget trees and delegates, and static library functions with caller checks. Use retarget_call to change an existing call node while preserving compatible wiring, change_variable_type for local members, replace_component_class for authored components, and create_subobject, clone_subobject or set_subobject_property for owned class-default subobjects. Edit Lyra item defaults and inventory fragments with set_fragment_property. Edit experience defaults and inline actions, including move_subobject and remove_subobject. Read blueprint_protocol for operation shapes and limits. Use expected_revision; dry_run compiles without saving. Enable LiveEditor on Win64 or close the project editor.",
         {"asset": asset, "operations": {"type": "array", "items": {"type": "object"}, "maxItems": 1000},
          "expected_revision": {"type": "string", "pattern": "^[0-9a-f]{40}$"}, "dry_run": {"type": "boolean"}}, ["asset", "operations", "expected_revision"]),
        ("blueprint_create", "Create a normal, animation, widget, interface, animation layer interface, macro library or function library Blueprint with operations, compile and save. Function libraries default to the BlueprintFunctionLibrary parent. Animation requires skeleton or template:true and an AnimInstance parent; widget requires a UserWidget parent. Never overwrites assets.",
         {"asset": asset, "parent_class": {"type": "string"}, "operations": {"type": "array", "items": {"type": "object"}, "maxItems": 1000},
          "kind": {"type": "string", "enum": ["normal", "animation", "widget", "function_library", "interface", "animation_layer_interface", "macro_library"], "default": "normal"},
          "skeleton": {"type": "string"}, "template": {"type": "boolean", "default": False},
          "dry_run": {"type": "boolean"}}, ["asset", "operations"]),
        ("blueprint_protocol", "Read the complete operation format, node types, pin references and examples before constructing an edit batch.", {}, [])]
    integer = {"type": "integer", "minimum": 0}
    names = {"type": "array", "items": {"type": "string"}}
    frames = {"type": "array", "items": integer, "minItems": 1, "maxItems": 120}
    objects = {"type": "array", "items": {"type": "object"}}
    write = {"asset": asset, "dry_run": {"type": "boolean", "default": True}}
    update = dict(write, expected_revision={"type": "string", "pattern": "^[0-9a-f]{40}$"})
    trajectory = {"oneOf": [{"type": "object"}, objects]}
    sample = dict(asset=asset, frames=frames, bones=names, actor=trajectory)
    specs.extend([
        ("animation_ik_inspect", "Read IK Rig chains and goals or Retargeter chain mappings and poses.", dict(asset=asset), ["asset"]),
        ("animation_ik_create", "Create an IK Rig or IK Retargeter in a new package.",
         dict(write, kind={"enum": ["rig", "retargeter"]}, operations=objects), ["asset", "kind", "operations"]),
        ("animation_ik_apply", "Edit IK Rig chains and goals or Retargeter mappings and poses.",
         dict(update, operations=objects), ["asset", "expected_revision", "operations"]),
        ("animation_pie", "Run fixed-step PIE playback in a disposable Win64 project with its editor closed. Sample the actor, notifies, bones, props with real collision, body contacts and Motion Warping error. Optionally render frames.",
         dict(asset=asset, mesh=asset, disposable={"const": True}, steps=integer, fps=integer,
              machine={"type": "string"}, prop={"type": "object"}, props=objects, bones=names,
              origin={"type": "object"}, character={"type": "object"}, physics_body={"type": "boolean"},
              warp_targets=objects, montage=asset, link_layers=names, variables=objects, map=asset,
              capture={"type": "object"}, inline={"type": "boolean"}), ["asset", "mesh", "disposable"]),
        ("sequence_preview", "Evaluate a sequence in an isolated editor at display frames. Optionally preview unsaved operations. Returns transforms, poses and active camera.",
         dict(asset=asset, frames=frames, operations=objects, bones=names, level=asset, capture={"type": "boolean"},
              inline={"type": "boolean"}, camera={"type": "string"}, view={"type": "object"}, render={"type": "object"},
              controls={"type": "object", "additionalProperties": names}), ["asset", "frames"]),
        ("animation_draft", "Open one isolated saved clip with asset and expected_revision. Send draft_id and draft_revision for later operations. Commit previews unless dry_run is false.",
         dict(update, op={"enum": ["open", "edit", "preview", "validate", "capture", "undo", "commit", "discard"]},
              draft_id={"type": "string"}, draft_revision=integer, frames=frames, bones=names, actor=trajectory,
              mesh=asset, rig=asset, edits=objects, contacts=objects, checks=objects, thresholds={"type": "object"},
              feet=names, start=integer, end=integer, view={"type": "string"}, inline={"type": "boolean"}), ["op"]),
        ("animation_inspect_skeleton", "Read bone hierarchy and reference transforms of a skeleton, mesh or clip.", {"asset": asset}, ["asset"]),
        ("animation_inspect_controls", "Inspect rig controls, transforms, parent weights and enabled limits.", {"asset": asset}, ["asset"]),
        ("animation_find_clips", "Filter clips sharing the skeleton of asset by duration, travel, speed and turn. Supply candidates or a bounded folder.",
         dict(asset=asset, candidates=names, folder={"type": "string"}, ranges={"type": "object"}), ["asset"]),
        ("animation_derive_sequence", "Extract a new bone animation, blend masked layers, mirror gestures or make it in-place. Source remains unchanged.",
         dict(write, source=asset, start=integer, end=integer, layers=objects, stride={"type": "number"},
              rate={"type": "number"}, in_place={"type": "boolean"}, additive={"enum": ["local", "mesh"]},
              root_motion={"type": "object"}, retarget={"type": "object"}), ["asset", "source"]),
        ("animation_create_sequence", "Author a skeletal clip from sparse local bone tracks. Read blueprint_protocol for keys.",
         dict(write, skeleton=asset, fps=integer, duration={"type": "number"}, tracks=objects), ["asset", "skeleton", "fps", "duration", "tracks"]),
        ("animation_set_bone_keys", "Replace entire tracks or use edits for selected channels and frames. See blueprint_protocol.",
         dict(update, tracks=objects, edits=objects, actor=trajectory), ["asset", "expected_revision"]),
        ("animation_preview", "Scrub local, component and world transforms using an optional actor trajectory.", sample, ["asset", "frames"]),
        ("animation_validate", "Check contacts against moving supports and targets, loop seams, drift, speed and rotation.",
         dict(sample, feet=names, start=integer, end=integer, contacts=objects, checks=objects, thresholds={"type": "object"}), ["asset"]),
        ("animation_capture_frames", "Render CPU mesh or skeleton PNGs. Set inline to return MCP images.",
         dict(asset=asset, frames=frames, mesh=asset, inline={"type": "boolean"},
              view={"type": "string", "enum": ["front", "side", "top"]}), ["asset", "frames"]),
        ("animation_bake_control_rig", "Evaluate a Sequencer rig binding and bake its poses into a new clip.",
         dict(write, sequence=asset, binding={"type": "string"}, skeleton=asset, level=asset), ["asset", "sequence", "binding", "skeleton"]),
        ("sequence_create", "Create a Level Sequence with display rate, exclusive end, bindings, cuts and keyed tracks.",
         dict(write, fps=integer, start=integer, end=integer, operations=objects, level=asset), ["asset", "fps", "end", "operations"]),
        ("sequence_apply", "Edit timing, bindings, transform keys, clips, Control Rig keys and camera cuts.",
         dict(update, fps=integer, start=integer, end=integer, operations=objects, level=asset), ["asset", "expected_revision", "operations"]),
        ("sequence_inspect", "Read sequence bindings, section ranges, keys and active camera at frames.",
         dict(asset=asset, frames=frames), ["asset"])])
    for name, description, properties, required in specs:
        if name in {"blueprint_inspect", "blueprint_apply", "blueprint_create"}:
            properties.update(response_options)
        if name == "blueprint_inspect":
            properties["node_filter"] = {
                "type": "object", "properties": {field: {"type": "string", "minLength": 1}
                    for field in ("class", "function", "variable", "references_path")},
                "minProperties": 1, "additionalProperties": False,
                "description": "Return matching nodes only. Match exact node class, function, variable, or a referenced Unreal path. Multiple fields are ANDed."}
        if name == "blueprint_apply":
            properties["repair"] = {"type": "boolean", "description": "Allow a broken starting Blueprint and return initial diagnostics. Saving requires a successful final compile."}
            properties["response_mode"] = {
                "type": "string", "enum": ["full", "summary", "graph", "minimal"], "default": "full",
                "description": "minimal returns diagnostics, aliases, revision and backup/save status without an asset snapshot."}
        definitions.append({"name": name, "description": description,
                            "inputSchema": {"type": "object", "properties": properties,
                                            "required": required, "additionalProperties": False}})
    return definitions


def dispatch_rpc(message, client):
    """MCP newline-delimited JSON-RPC transport; no stdout logging."""
    if not isinstance(message, dict) or message.get("jsonrpc") != "2.0" or not isinstance(message.get("method"), str):
        return {"jsonrpc": "2.0", "id": message.get("id") if isinstance(message, dict) else None,
                "error": {"code": -32600, "message": "Invalid JSON-RPC request"}}
    if "id" not in message:
        return None
    reply = {"jsonrpc": "2.0", "id": message["id"]}
    method = message["method"]
    params = message.get("params", {})
    if not isinstance(params, dict):
        return dict(reply, error={"code": -32602, "message": "params must be an object"})
    if method == "initialize":
        requested = params.get("protocolVersion")
        protocol = requested if requested in {"2024-11-05", "2025-03-26", "2025-06-18"} else "2024-11-05"
        result = {"protocolVersion": protocol, "capabilities": {"tools": {}},
                  "serverInfo": {"name": "uasset-agent", "version": VERSION},
                  "instructions": "UE 5.4 Blueprint editor. Read blueprint_protocol, inspect, dry-run, then apply with expected_revision. On Win64 enable LiveEditor for staged writes. Motion and Sequencer queries use saved assets."}
    elif method == "ping":
        result = {}
    elif method == "tools/list":
        result = {"tools": tool_definitions()}
    elif method == "tools/call":
        try:
            name = params.get("name")
            definition = next((d for d in tool_definitions() if d["name"] == name), None)
            if definition is None:
                return dict(reply, error={"code": -32602, "message": "Unknown tool"})
            args = params.get("arguments", {})
            schema = definition["inputSchema"]
            if not isinstance(args, dict) or any(k not in schema["properties"] for k in args) or any(k not in args for k in schema["required"]):
                return dict(reply, error={"code": -32602, "message": "Missing or unknown tool arguments"})
            if name == "blueprint_protocol":
                result = {"content": [{"type": "text", "text": (ROOT / "docs/protocol.md").read_text(encoding="utf-8")}], "isError": False}
            else:
                response = client.execute(dict(args, action=name.removeprefix("blueprint_")))
                result = {"content": [{"type": "text", "text": json.dumps(response, ensure_ascii=False)}], "isError": not response["ok"]}
                capture = name in ("animation_capture_frames", "sequence_preview", "animation_pie") or (name == "animation_draft" and args.get("op") == "capture")
                if capture and args.get("inline") is True and response["ok"]:
                    directory = Path(response["logs"]).resolve()
                    budget = 12 * 1024 * 1024
                    media = response["result"] if isinstance(response.get("result"), dict) else response
                    for filename in media.get("images", []) + ([media["video"]] if "video" in media else []):
                        path = Path(filename).resolve()
                        if path.parent != directory or path.suffix.lower() not in {".png", ".avi"} or path.stat().st_size > budget:
                            raise AgentError("Invalid capture or inline limit exceeded. Request fewer frames.")
                        data = path.read_bytes()
                        budget -= len(data)
                        if path.suffix.lower() == ".avi" and data.startswith(b"RIFF"):
                            result["content"].append(dict(type="resource", resource=dict(
                                uri="uasset-agent://" + directory.name + "/" + path.name, mimeType="video/x-msvideo",
                                blob=base64.b64encode(data).decode("ascii"))))
                            continue
                        if not data.startswith(b"\x89PNG\r\n\x1a\n"):
                            raise AgentError("Expected PNG capture")
                        result["content"].append(dict(type="image", mimeType="image/png",
                                                      data=base64.b64encode(data).decode("ascii")))
        except (AgentError, OSError, ValueError) as exc:
            result = {"content": [{"type": "text", "text": str(exc)}], "isError": True}
    else:
        return dict(reply, error={"code": -32601, "message": "Method not found"})
    return dict(reply, result=result)


def serve_mcp(client, source=None, destination=None):
    source = source or sys.stdin
    destination = destination or sys.stdout
    while True:
        line = source.readline(MAX_REQUEST_BYTES + 1)
        if not line:
            return
        if len(line.encode("utf-8")) > MAX_REQUEST_BYTES:
            # Framing has been lost; terminate instead of interpreting fragments.
            raise AgentError("MCP message exceeds 4 MiB")
        try:
            reply = dispatch_rpc(read_json(line), client)
        except (ValueError, RecursionError):
            reply = {"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "Parse error"}}
        if reply is not None:
            destination.write(json.dumps(reply, ensure_ascii=False, allow_nan=False) + "\n")
            destination.flush()


def main(argv=None):
    # MCP requires UTF-8, including when Windows redirects stdin/stdout to pipes.
    for stream in (sys.stdin, sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", required=True, help="Path to your .uproject")
    parser.add_argument("--engine", help="UE 5.4 root or UnrealEditor-Cmd executable")
    parser.add_argument("--timeout", type=float, default=300)
    parser.add_argument("--lock-timeout", type=float, default=60)
    sub = parser.add_subparsers(dest="command", required=True)
    install = sub.add_parser("install", help="Copy and enable the editor plugin")
    install.add_argument("--source", type=Path, default=ROOT)
    install.add_argument("--update", action="store_true")
    listing = sub.add_parser("list", help="List Blueprint assets")
    listing.add_argument("--path", default="/Game")
    redirectors = sub.add_parser("redirectors", help="List redirectors and destination status without loading them")
    redirectors.add_argument("--path", default="/Game")
    components = sub.add_parser("components", help="Inspect component templates and defaults without graphs")
    components.add_argument("asset")
    compile_command = sub.add_parser("compile", help="Compile a Blueprint or folder without saving; return only failures")
    compile_command.add_argument("path", nargs="?", default="/Game")
    inspect = sub.add_parser("inspect", help="Export a Blueprint as JSON")
    inspect.add_argument("asset")
    inspect.add_argument("--response-mode", choices=("full", "summary", "graph"), default="full")
    inspect.add_argument("--graph", help="Graph name or object path; requires --response-mode graph")
    functions = sub.add_parser("functions", help="Discover Blueprint callable functions")
    functions.add_argument("class_path")
    functions.add_argument("--search", default="")
    run = sub.add_parser("run", help="Execute a JSON request file; use - for stdin")
    run.add_argument("request")
    run.add_argument("--dry-run", action="store_true")
    batch = sub.add_parser("import-batch", help=argparse.SUPPRESS)
    batch.add_argument("batch")
    sub.add_parser("mcp", help="Serve MCP over stdin/stdout")
    args = parser.parse_args(argv)
    try:
        if args.command == "install":
            result = install_plugin(args.project, args.source, args.update)
        else:
            client = Client(args.project, args.engine, args.timeout, args.lock_timeout)
            if args.command == "mcp":
                try:
                    serve_mcp(client)
                finally:
                    client.close_draft()
                return 0
            if args.command == "import-batch":
                ImportBatch(client.saved, args.batch).work(client)
                return 0
            if args.command == "run":
                text = sys.stdin.read(MAX_REQUEST_BYTES + 1) if args.request == "-" else Path(args.request).read_text(encoding="utf-8-sig")
                if len(text.encode("utf-8")) > MAX_REQUEST_BYTES:
                    raise AgentError("Request exceeds 4 MiB")
                request = read_json(text)
                if args.dry_run:
                    if not isinstance(request, dict) or request.get("action") not in IMPORT_ACTIONS | {"apply", "create", "delete_asset", "fixup_redirectors", "material_apply", "material_create", "asset_apply", "asset_create", "replace_references", "move_asset", "duplicate_asset"} | MAP_WRITE:
                        raise AgentError("--dry-run requires an edit or maintenance request")
                    request["dry_run"] = True
            elif args.command == "functions":
                request = {"action": "functions", "class": args.class_path, "search": args.search}
            elif args.command == "inspect":
                request = {"action": "inspect", "asset": args.asset, "response_mode": args.response_mode}
                if args.graph is not None:
                    request["graph"] = args.graph
            elif args.command == "components":
                request = {"action": "components", "asset": args.asset}
            else:
                request = {"action": args.command, "path": args.path}
            result = client.execute(request)
        print(json.dumps(result, indent=2, ensure_ascii=False))
        return 0 if result.get("ok") else 1
    except (AgentError, OSError, ValueError, RecursionError) as exc:
        error = json.dumps({"ok": False, "error": str(exc)}, ensure_ascii=False)
        print(error, file=sys.stderr if args.command == "mcp" else sys.stdout)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
