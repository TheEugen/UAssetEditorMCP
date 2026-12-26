# UAsset Agent JSON protocol, version 40

### Working with Unreal Editor open on Win64

Use the protocol 40 plugin and Python client together. Launch a single project editor with `-UAssetAgentLive` for one session, or add this setting to the project's `Config/DefaultEngine.ini` and restart the editor.

```ini
[UAssetAgent]
LiveEditor=True
```

Enable this only in a trusted local workspace. The editor accepts requests from processes with write access to its `Saved/UAssetAgent/Live` directory. It opens no network port. The client discovers the editor on each request. When the editor is closed, the usual commandlet workflow applies.

1. Use `blueprint_inspect` or `blueprint_components` on a saved Blueprint. A live response includes `live_editor:true` and `editor_dirty`. The snapshot comes from editor memory. The revision is still the SHA-1 of the saved file. Save or revert unsaved changes in Unreal before editing.
2. Preview `blueprint_apply` with that `expected_revision` and `dry_run:true`, or preview a new Blueprint with `blueprint_create`. Previews and edits compile in a separate commandlet using saved dependencies. A preview never publishes a package.
3. Repeat with `dry_run:false` to save. The commandlet stages a single package under `Saved/UAssetAgent/Runs`. The original editor checks the target again on its game thread, backs up an existing asset, publishes the staged file and refreshes the Asset Registry. Loaded packages are reloaded. Check `saved`, `revision`, `backup` and `editor_reloaded`. A reload can reset selection or reopen asset tabs. Use the backup for recovery instead of relying on editor Undo.

Live operations refuse play, simulation, active transactions and saves. A dirty target, revision conflict or editor restart blocks publication. If the editor times out after accepting work, or reports a reload error with `saved:true`, inspect before retrying. Other queries still read saved files.

For integration testing, start a disposable editor with the flag above and run `python tests/integration_live.py --engine <UE-root> --project <disposable.uproject>`. The test creates a uniquely named Blueprint under `/Game/__UAssetAgentTests`. The same arguments work for `tests/integration_motion.py` and `tests/integration_move.py`. Add `--lyra-rig` to the motion test in a disposable Lyra copy with the Manny mesh and rig.

### Live saves across asset types

Use the same tools with a single enabled editor open. This includes Control Rig graph edits, FBX meshes and authored LODs, textures, material instances, data assets, mesh slots, animation sequences, montages, level edits, duplication, moves, reference replacement, redirector fixup and deletion. Inspection outside the live Blueprint tools sees saved files. Save dependencies first if their unsaved state matters.

Preview with `dry_run:true`. Single-asset edits use `expected_revision`. For moves, reference replacements and redirector fixup, pass the complete preview `revisions` as `expected_revisions`. A level's single revision covers the map and its external actors. Live deletion requires a matching revision and no referencers, including when `force:true`. A move can rename an asset by changing the last path segment.

A worker writes only to staging. The original editor checks the session, revisions, dirty packages and known referencers, then verifies backups and publishes on the game thread. The response includes the `staged` plan with before/after hashes and `backups` keyed by package. An empty hash means absent. Failed writes attempt rollback in reverse order. Check `rollback_failures` and restore affected backups with the editor closed if needed. A process crash can interrupt a multi-file save. Reloading a level can reset selection and undo history. If `saved:true` accompanies an error, inspect disk and reopen affected assets before making another edit.

### Animation and Sequencer

Enable Unreal's Python Editor Script Plugin and Sequencer Scripting. Enable Control Rig for rig operations. Install the matching plugin including `Resources/motion.py`. Motion tools use the exact MCP name as the CLI action. Their output is under `result`, with revision and save state at the top level. Writes default to preview. New assets require unused project paths. Inspect a saved asset for its revision before applying changes. Read paths can include engine assets.

#### Bone tracks and diagnostics

1. Call `animation_inspect_skeleton` on a skeleton, skeletal mesh or sequence. Each bone has a zero-based parent index (-1 for root) and local reference transform. Use the exact bone names returned.
2. Use `animation_create_sequence` with integer fps (1–240) and duration in seconds spanning a whole number of frames. Supply local translation in cm, a unit quaternion in XYZW order and scale. Omitted components use the reference transform at that key. Times are strictly increasing integer display frames. End poses hold outside the supplied keys. Position and scale interpolate linearly. Rotation takes the short quaternion arc.

```json
{
  "action": "animation_create_sequence",
  "asset": "/Game/Motion/A_Step",
  "skeleton": "/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP_Skeleton",
  "fps": 30, "duration": 1.5, "dry_run": true,
  "tracks": [
    {"bone": "Root", "keys": [
      {"frame": 0, "translation": [0,0,0]},
      {"frame": 45, "translation": [45,0,0]}
    ]},
    {"bone": "upperarm_r", "keys": [
      {"frame": 0, "rotation": [0,0,0,1]},
      {"frame": 12, "rotation": [0,0,-0.6,0.8]},
      {"frame": 24, "rotation": [0,0,0.8,0.6]},
      {"frame": 45, "rotation": [0,0,0,1]}
    ]}
  ]
}
```

3. Save with `dry_run:false`. Use `animation_preview` with `asset`, `frames` and optional `bones` to scrub saved poses in local and component space. For example, 30 fps over 1.5 seconds has samples 0 through 45. Use `animation_set_bone_keys` with `asset`, `expected_revision` and the same `tracks` format to replace only the named tracks.
4. Call `animation_validate` with optional `feet`, inclusive `start` and `end`, sample `frames` and `bones`. It reports timing, tracks missing from the skeleton, root displacement and each foot's maximum component-space distance in cm from the first pose in the interval. Choose a planted interval. Actor motion outside the clip is excluded.
5. Call `animation_capture_frames` with `asset`, `frames` (1–120) and `view` (`side`, `front`, `top`). The default draws bones. Supply a compatible skeletal `mesh` for shaded CPU renders of the skinned imported LOD0 with matching morph curves. All frames share one orthographic framing. These diagnostic PNGs omit materials, cloth and scene lighting. If imported geometry is missing, omit `mesh`. The absolute paths in `result.images` point into the run directory. Preview and capture do not save project content.

#### Level Sequences and cameras

```json
{
  "action": "sequence_create", "asset": "/Game/Motion/LS_Demo",
  "fps": 30, "start": 0, "end": 46, "dry_run": true,
  "operations": [
    {"op":"character","binding":"Hero","mesh":"/Engine/Tutorial/SubEditors/TutorialAssets/Character/TutorialTPP"},
    {"op":"clip","binding":"Hero","clip":"/Game/Motion/A_Step"},
    {"op":"camera","binding":"Wide","focal_length":35},
    {"op":"transform","binding":"Wide","keys":[
      {"frame":0,"translation":[0,-350,110],"rotation":[0,0,90]},
      {"frame":45,"translation":[0,-240,100],"rotation":[0,0,90]}
    ]},
    {"op":"camera","binding":"Close","focal_length":60},
    {"op":"transform","binding":"Close","keys":[{"frame":0,"translation":[20,-210,135],"rotation":[0,0,90]}]},
    {"op":"cut","binding":"Wide","start":0,"end":20},
    {"op":"cut","binding":"Close","start":20,"end":46}
  ]
}
```

Playback and section ends are exclusive. Use unique binding names. `character` and `camera` create spawnables. Supply a saved top-level `level` and use `{"op":"bind_actor","binding":"Dock","actor":"DockStart"}` to possess an existing actor by unique name, label or object path. Sequencer rotations are [roll, pitch, yaw] in degrees. Use `sequence_inspect` with optional `frames` to check the active camera, ranges, keys and bindings. `sequence_apply` takes `asset`, `expected_revision`, `operations` and optional updated timing. Use the zero-based `section` index to edit an existing clip, transform section or cut. Use `lens` with `binding` and `focal_length` to change a spawnable camera's lens in mm.

#### Control Rig

Use `animation_inspect_controls` on a rig Blueprint. Add a `control_keys` operation to a character binding in `sequence_create` or `sequence_apply`. Key local control channels by name. Transform controls accept translation, rotation in degrees and scale. Position, rotator, scale and 2D controls take arrays. Switches, floats and integers take scalar values. Include the IK switch required by the rig. The following example uses Lyra control names.

```json
{
  "op":"control_keys", "binding":"Hero",
  "rig":"/Game/Characters/Heroes/Mannequin/Rig/CR_Mannequin_Body",
  "keys":[
    {"control":"arm_l_fk_ik_switch","frame":0,"value":true},
    {"control":"hand_l_ik_ctrl","frame":0,"value":{"translation":[1,1,1]}},
    {"control":"hand_l_ik_ctrl","frame":25,"value":{"translation":[0,0,20]}},
    {"control":"foot_l_ik_ctrl","frame":0,"value":{"translation":[0,0,0]}}
  ]
}
```

Bake a saved binding via `animation_bake_control_rig` with the new clip `asset`, source `sequence`, `binding`, matching `skeleton` and optional saved `level`. Rig keys and baking run in an isolated offscreen editor because UE 5.4 requires editor modes for track creation. Only the requested output package is published. Verify the baked clip using `animation_preview` and `animation_validate`. Rig graph changes still use `blueprint_apply`.

#### Motion editing

Install the plugin and client together. Use a disposable project for playback. Existing asset edits require the saved `expected_revision`. Preview first, then send the same request with `dry_run:false` to publish. Keep the revision from each save. Offscreen editors read saved packages.

**Control spaces.** `animation_inspect_controls` returns local and component transforms, parent weights (location, rotation, scale), limit flags and scalar limits. To sample an evaluated rig, add `"controls":{"Hero":["hand_l_ik_ctrl","arm_l_fk_ik_switch"]}` to `sequence_preview`. Select one rig per binding. For a transform control key, set `space` to component or world to convert an absolute target into the evaluated parent space. These two modes accept XYZW rotation. Local control channels retain Euler degrees. Key actor and parent transforms before dependent controls.

**IK and FK switching.** Add `match` to a boolean switch key in `control_keys` to keep the pose across the switch. The worker evaluates the spawnable character at that frame with the earlier keys, then keys each listed control to its bone. List parents before children. Each entry takes `control`, `bone`, optional `channels` (default translation and rotation) and an optional `offset` transform from bone to control axes. Compare the bone and control rotations in `sequence_preview` to find the offset. The Lyra Manny hand controls need the X rotation shown here.

```json
{"op":"control_keys","binding":"Hero","rig":"/Game/Characters/Heroes/Mannequin/Rig/CR_Mannequin_Body","keys":[
  {"control":"arm_l_fk_ik_switch","frame":12,"value":false,"match":[
    {"control":"upperarm_l_fk_ctrl","bone":"upperarm_l"},
    {"control":"lowerarm_l_fk_ctrl","bone":"lowerarm_l"},
    {"control":"hand_l_fk_ctrl","bone":"hand_l","offset":{"rotation":[-0.70710678,0,0,0.70710678]}}]},
  {"control":"arm_l_fk_ik_switch","frame":18,"value":true,"match":[
    {"control":"hand_l_ik_ctrl","bone":"hand_l","offset":{"rotation":[-0.70710678,0,0,0.70710678]}}]}]}
```

To keep the elbow or knee direction when switching to IK, add an entry with the pole `control` and `pole` listing the limb's three bones instead of `bone`. The control is placed in the bend plane, `distance` cm from the middle joint (default 50). A straight limb has no bend plane. Supply `axis` as the bend direction in the middle bone's space for that case.

```json
{"control":"arm_l_pv_ik_ctrl","pole":["upperarm_l","lowerarm_l","hand_l"],"distance":45}
```

**Facial controls.** `face_keys` in a sequence operation maps timed visemes, blinks or gaze to controls of a facial rig. A mapping is a scalar control name, or an object with `control` and optional `channel`, `axis`, `scale` and `rest`. Vector controls need `axis`. Transform controls also need `channel`. Mapped shapes missing from a key return to rest. Unmapped shapes in a key are rejected. Bake the binding to save the result as a clip.

```json
{"op":"face_keys","binding":"Hero","rig":"/Game/Face/CR_Face","mapping":{"AH":"jaw_open","OO":{"control":"mouth_ctrl","axis":"Y","scale":0.8}},"keys":[{"frame":0,"values":{}},{"frame":4,"values":{"AH":1}},{"frame":9,"values":{"OO":0.6}}]}
```

**Channel and range edits.** Pass `edits` to `animation_set_bone_keys` in execution order. Frame bounds are inclusive. This example replaces only wrist rotation at samples 20 through 30.

```json
{"op":"range","bone":"hand_r","keys":[{"frame":20,"rotation":[0,0,0,1]},{"frame":30,"rotation":[0,0,0.6,0.8]}],"easing":"smooth"}
```

- `key` changes only supplied fields at exact frames. `range` interpolates supplied channels independently and holds endpoints. `offset` adds local translation, composes rotation and multiplies scale. Optional `start` and `end` default to the outer keys. Choose `linear`, `smooth` or `hold` easing. Quaternions use normalized XYZW.
- `delete` fills the interval from adjacent samples, holding the remaining side at an endpoint. `smooth` averages with neighbors. `retime` resamples `source_frames:[a,b]` into the interval. These operations accept `channels` from translation, rotation and scale. Trim by deriving a new clip.
- For `key` or `range`, choose `space` from local, component or world. Supply `actor` at request level as a transform or increasing transform keys with absolute frames. Preview reports all three spaces. The default actor transform is identity.
- Use `channel_keys` in `sequence_apply` for one transform or rig channel. Select `binding`, zero-based `track`, `section` and exact `channel` from inspection. Each key supplies `frame` and either `delete:true` or `value`. Numeric channels support `interpolation` of linear, hold or cubic and optional `tangents:[arrive,leave]`.

**Constraints.** The following edit solves the two bones above a hand. Supply a constant transform or sampled trajectory for each target, support, offset and pole. Coordinates are in cm. The pole is in world space. Bend limits are degrees from full extension. The result includes per-frame residuals and maximum error.

```json
{"op":"ik","bone":"hand_r","start":4,"end":25,"target":{"translation":[40,35,115]},"pole":{"translation":[5,60,90]},"bend":[5,150],"weight":1,"release":4}
```

A target is relative to its support. Omit the target to plant at the initial position relative to the moving support. Use `target_bone` for a bone on this character, or `follow` below for another object. Use `offset` for attachment, `align:true` for orientation and `release` for a linear fade over the last frames. For `look_at`, supply a target and optional local `axis` (default +X). These edits bake bone rotations. To switch a Control Rig limb between IK and FK, use `match` below.

**Following another object.** A `target` or `support`, here and in validation contacts, can be `{"follow":{...}}`. Name a saved `sequence` and spawnable `binding`, or supply `mesh`, optional `clip` and an `actor` trajectory. Add `socket` for a mesh socket or bone, `offset` for a local transform and `start` as the source frame at clip frame zero. Motion is sampled at the clip's rate and baked, so repeat the edit after changing the object. A followed binding may have one transform section and one animation section, without attachment. Bake more complex motion first. Add sockets to a static mesh with `{"op":"set_socket","name":"Grip_L","location":[20,0,0]}` in `blueprint_asset_apply`. Rotation is [pitch, yaw, roll]. `remove_socket` takes `name`.

```json
{"op":"ik","bone":"hand_l","start":0,"end":30,"target":{"follow":{"sequence":"/Game/Cine/LS_Helm","binding":"Wheel","socket":"Grip_L"}}}
```

**Drafts.** Keep one MCP connection open. Send `animation_draft` with `op:"open"`, clip `asset`, `expected_revision` and optional `actor`, `mesh` and `rig`. Include the returned `draft_id` and current integer `draft_revision` in every subsequent call. Use `edit` with `edits`, `preview` with frames and bones, `capture` with frames and view for skeleton PNGs, `validate`, `undo`, `discard` or `commit`. An edit group counts as one undo step. Commit replays the groups against the original revision through normal publication. Only `commit` with `dry_run:false` can save. The worker holds one AnimSequence for up to 300 idle seconds, 32 groups or 300,000 stored bone samples. Disconnecting discards unpublished changes.

**Validation.** Add `contacts` or `thresholds` to `animation_validate`. Example arguments for a clip in world space follow.

```json
{"contacts":[{"kind":"plant","bone":"foot_l","start":0,"end":10,"support":[{"frame":0,"translation":[0,0,0]},{"frame":10,"translation":[10,0,0]}],"tolerance_cm":1}],"thresholds":{"loop_cm":2,"loop_deg":5,"rotation_deg":45,"speed_cm_s":900,"acceleration_cm_s2":2000}}
```

Use `ground` for support-local Z penetration or floating and `grip` with `target` for 3D distance. Findings group consecutive failures with peak error and units. Optional `checks` accept `start`, `end` and `tolerance` on the error. Geometry estimates require explicit assumptions.

- `stretch` and `self_intersection` use two `bones` and `distance_cm` as maximum length or minimum sphere separation.
- `joint_limits` measures bend of three ordered bones against `bend:[min,max]` in degrees. `balance` measures horizontal distance from a center bone to the line segment between two support bones.
- `root_motion_consistency` compares the world root with a supplied `target` trajectory. See `estimates` and `unavailable` for coverage.

**Search and derive.** `animation_find_clips` takes a skeleton or clip as `asset` and up to 128 `candidates` or a bounded content `folder`. Optional `ranges` filter duration, travel_cm, speed_cm_s and turn_deg by [min,max]. Travel and turn compare root endpoints. `animation_derive_sequence` takes a new `asset`, saved `source`, optional inclusive `start` and `end`, playback `rate`, root translation multiplier `stride`, `in_place` and `additive` of local or mesh against the reference pose. It copies bone motion only. Each entry in `layers` specifies a compatible `clip`, target `bones`, `weight` (0–1) and optional `mirror:true` for left/right reference-relative motion. Layers span the selected range. Set `root_motion` with flags `enabled`, `force_lock`, `normalized` and `lock` of reference, first or zero. The `warp` root edit applies a smooth correction from `start` to `end` toward local `target` translation and/or rotation.

**Import and retarget.** `blueprint_import_animation` takes a trusted FBX `source`, existing project `skeleton` and destination `asset`. The response lists `takes`. Pass one as `take` if the file has several. Optional `start_frame` and `end_frame` select a range. `sample_rate` is automatic at 0 or 1–240 fps. Select source bounds whose duration is a whole number of output frames. Unreal rejects fractional endpoints. Enable IK Rig for the following operations.

- `animation_ik_create` takes `kind:"rig"` or `"retargeter"` and `operations`. Inspect with `animation_ik_inspect` and update with `animation_ik_apply`.
- Rig operations include `mesh` with mesh path, `root` with bone, `goal` with name and bone, `chain` with name, start, end and optional goal, and `remove_chain` with name.
- Retargeter operations include `rig` with side (source or target) and asset, `map` with source and target chain names, and `pose` with side, name, optional create, root_offset and rotations keyed by bone.
- Pass `retarget` with retargeter `asset`, `source_mesh`, `target_mesh` and `required_chains` to `animation_derive_sequence`. Missing required target mappings stop the bake.

**Sequencer and playback.** `sequence_preview` takes a saved sequence `asset`, `frames` and optional `level`, `bones` and temporary `operations` using sequence edit syntax. Spawnable character poses use a temporary Sequencer bake (up to 3,600 display frames). Set `capture:true` for diagnostic skeleton PNGs and a contact sheet from the active cut or specified `camera` binding. Props appear as axes in these diagnostics. Supply `view` with `location`, `look_at` and `fov` for a free camera. Add static mesh props with `{"op":"prop","binding":"Crate","mesh":"/Game/Props/SM_Crate"}`.

Set `render:{}` instead of `capture` to render the scene with materials and lighting. Options are `width` and `height` (640x360 by default, up to 1920x1080), `collision` for physics outlines, `video` and `lights`. Preview lights are added when no `level` is given. Video needs evenly spaced frames and is written as Motion JPEG AVI without sound. `failed_materials` lists materials that Unreal replaced with its default. The first render in a project compiles shaders and can take several minutes, so start the client with a longer `--timeout`.

For capture calls use `inline:true` to receive MCP image blocks and an embedded video resource, up to 12 MiB total before base64 encoding.

`animation_pie` requires a closed disposable Win64 project, `disposable:true`, a clip, montage or AnimBlueprint `asset`, and compatible `mesh`. It runs in an empty scene, or a project `map`, at 10–120 `fps` for 1–600 `steps`. Top-level `samples` include the initial pose at step zero, actor transforms, queued notifies and available montage data. Supply a `machine` name for state and weight. Add `prop:{"bone":"hand_r","location":[-65,-34,131]}` for a 5 cm contact sphere and a 10 cm simulated sphere without gravity. Inspect sphere gap, velocity, position and `stopped`. The session has a fixed step and no player input. It never saves.

- `character` runs the asset on a Character. Pass `{}` for a plain one or `{"class":"/Game/Characters/B_Hero"}` for a Character Blueprint. Optional `movement` is flying (default) or walking and `mesh_yaw` turns the mesh. `origin` sets the ground location and rotation [pitch, yaw, roll].
- `warp_targets` lists `name`, `location` and `rotation` for a montage with Motion Warping windows and a root motion clip. `warps` reports displacement, `remaining_cm`, `location_error_cm` and `rotation_error_deg` at the end of each window. Unreal stops root motion when the montage starts to blend out. `cut_by_blend_out` marks windows that extend past that point.
- `props` lists `name` and a static `mesh` or Actor Blueprint `class`, with optional location, rotation, scale, `simulate`, `gravity`, `mass_kg` and collision `profile`. The character's physics asset provides its collision. Samples include each prop's transform, velocity, nearest body and gap. `contacts` lists touching bodies with first and last step, within 1 cm.
- For an AnimBlueprint use `variables` with `name`, text `value` and `step`, `link_layers` with implementing AnimBlueprints and `montage` to play one on top. `bones` samples component and world transforms.
- `capture` renders every `every` steps from `location` toward `look_at`, with `fov` and the `render` options above.

```json
{"asset":"/Game/Motion/AM_Vault","mesh":"/Game/Characters/SKM_Hero","disposable":true,"steps":32,"warp_targets":[{"name":"Ledge","location":[260,40,60],"rotation":[0,0,0]}],"capture":{"every":2,"video":true}}
```


### Import FBX meshes and PNG textures on Win64

All import tools perform a real import into temporary packages by default. Check the returned measurements, then repeat with `dry_run:false` and the returned `source_sha256` to pin the input. The Python client supplies the action for MCP calls. For CLI requests use the full JSON shown below.

The default import roots are `F:/pp-blender-agentic` and `F:/pp-design-agentic`. Configured roots replace both defaults. Add one entry per trusted directory to the project's `Config/DefaultEngine.ini`.

```ini
[UAssetAgent]
+ImportRoots=F:/pp-blender-agentic
+ImportRoots=F:/pp-design-agentic
+ImportRoots=D:/Art/Deliveries
```

The commandlet verifies the final Windows file handle against the allowed directories, rejects parent traversal and checks the optional SHA-256 before importing a private copy under the project's Saved directory. Source files must be smaller than 2 GiB. Keep delivery folders separate from project output.

#### Skeletal meshes

Call `blueprint_import_skeletal_mesh` with a full destination package. Supply a skinned FBX that produces one mesh. The tool imports base geometry and weights and skips animation, morph targets, additional LODs, textures and embedded materials.

```json
{
  "action": "import_skeletal_mesh",
  "asset": "/Game/Cast/SK_Captain",
  "source": "D:/Art/Deliveries/SK_Captain.fbx",
  "create_physics_asset": true,
  "options": {"uniform_scale": 1, "convert_scene": true, "force_front_x": false, "normals": "import"}
}
```

By default a new mesh gets a sibling `_Skeleton`. Supply `"skeleton":"/Game/Cast/SK_Captain_Skeleton"` to share a saved project skeleton. Every imported bone must exist with the same parent. The shared skeleton stays unchanged. Set `create_physics_asset` to generate a sibling `_PhysicsAsset` with bodies. Generated packages must be new. A collision or failed generation stops the entire import.

The result includes `skeleton`, `physics_asset`, `physics_bodies`, `bones`, `vertices`, `triangles`, `uv_channels`, `material_slots` and the mesh revision. The same fields are available from `blueprint_asset_inspect`. Supply `materials` as a map from exact slot names to saved material packages. Normal import modes match static meshes.

Replacing a mesh requires `replace:true` and the mesh's `expected_revision`. This replaces the mesh package, including any custom mesh edits. It reuses the existing skeleton and physics asset by default and carries over materials by slot name. Generated dependencies are never overwritten.

#### Static meshes

Call `blueprint_import_static_mesh` with a project destination **folder**.

```json
{
  "action": "import_static_mesh",
  "source": "F:/pp-blender-agentic/KAN-175/SM_CannonballChain/r01/SM_CannonballChain.fbx",
  "source_sha256": "9d490a305506cdfd076fb8e807b07b2609d3258a851fcd0c96ab72e8fc3fe3ae",
  "destination": "/Game/Polynesien/Item/Cannonballs/Mesh",
  "combine_meshes": true,
  "options": {
    "uniform_scale": 1.0, "convert_scene": true, "force_front_x": false,
    "normals": "import", "auto_collision": false, "nanite": false, "lightmap_uvs": false
  },
  "dry_run": true
}
```

The example shows the defaults. For `normals`, choose `import`, `compute` or `import_tangents` (normals and tangents). Combined meshes use the FBX file stem. Set `combine_meshes:false` for one package per mesh with its FBX node name and shared scene origin. Use unique Unreal-compatible names. The importer keeps one convex hull per matching `UCX_` mesh. Automatic collision is off by default.

To bind an existing material, add `"materials":{"M_CannonballChain":"/Game/Polynesien/Item/Cannonballs/Material/MI_CannonballChain"}`. New unmapped slots return `material:null`. The importer creates no materials or textures from FBX. Replacement carries over assignments by slot name unless the request explicitly overrides them.

Read the ordered `material_slots` array of `{index,name,material}` on each entry in `meshes`. Each entry includes `package`, `revision`, `bounds_cm` (min, max and size in XYZ order), LOD 0 `triangles`, `vertices`, `uv_channels`, total `lods` and `collision` (convex hulls, total simple shapes and complex-as-simple flag). The same measurements are available on `blueprint_asset_inspect`. Import diagnostics appear in `warnings` and `errors` for the file.

#### Authored FBX levels of detail

Set `lods` at the top level of the request. This example previews one palm with four authored levels.

```json
{
  "action": "import_static_mesh",
  "source": "F:/pp-blender-agentic/KAN-192/SM_PalmCollection/r01/SM_PritchardiaPacifica_01.fbx",
  "destination": "/Game/Polynesien/World/Flora/Palms/Mesh",
  "lods": "from_file",
  "lod_screen_sizes": [1.0, 0.45, 0.2, 0.05],
  "dry_run": true
}
```

Each FBX LodGroup becomes a mesh named after the group. Use an Unreal identifier for the group and one mesh child per level in order, up to eight levels. Name collision hulls after the first child, for example `UCX_SM_PritchardiaPacifica_01_LOD0_01`. With groups present, the importer separates groups and loose meshes regardless of `combine_meshes`. Without a group, the usual combine and naming rules apply. Omit `lods` for protocol 33 behavior.

Omit `lod_screen_sizes` for automatic screen sizes. Explicit sizes require a LodGroup and one strictly decreasing number per level in [0, 1]. Import and inspection return an ordered `lod_details` array with `index`, `triangles` and `screen_size` per level. The numeric `lods` count and top-level LOD 0 measurements are unchanged.

When the destination already exists, inspect it first and include `replace:true` and its `expected_revision` even for a preview. The normal material, revision and backup rules apply.

#### Regenerate mesh LODs

Version 2.3.0 adds `regenerate_lods` to `blueprint_asset_apply`. Start with
`blueprint_asset_inspect` on a saved static or skeletal mesh and use the returned
`revision`. This operation runs Unreal's mesh reducer on the saved geometry.
It needs no FBX file. Run it again after replacing the mesh through import.

```json
{
  "asset": "/Game/Characters/SK_Captain",
  "expected_revision": "<revision>",
  "dry_run": true,
  "operations": [
    {
      "op": "regenerate_lods",
      "triangle_percentages": [50, 25, 12.5],
      "lod_screen_sizes": [1, 0.45, 0.2, 0.08]
    }
  ]
}
```

- Each percentage specifies how many triangles to **keep relative to LOD 0**.
  Supply 1–7 strictly decreasing numbers greater than 0 and less than 100.
  The example keeps LOD 0 and generates LODs 1–3. Actual counts depend on the
  reducer. A failed reduction, empty level or nondecreasing triangle count stops the save.
- Optional `lod_screen_sizes` includes LOD 0. Supply one strictly decreasing
  value per level in [0, 1]. Defaults start at 1 and halve at each level.
- Regeneration replaces the entire lower chain, including its level-specific
  settings. If any lower level has imported geometry, even a preview needs
  `"replace_imported":true` on the operation. Only use this to intentionally
  discard authored levels. LOD 0 geometry stays intact.
- The appropriate Unreal reduction plugin must be available. Skeletal meshes
  with shared LOD Settings or clothing assets are rejected. Keep the minimum
  LOD and any static mesh collision LOD within the requested chain.

Review `lods` and `lod_details` in the preview. Each entry gives `index`,
`triangles`, `screen_size` and `generated`. Generated entries include `base_lod`
and the configured `triangle_percent`. Repeat with the same revision and
`dry_run:false` to save. The client checks the published revision, LODs,
material slots, collision, skeleton and physics asset in a fresh process.
Success reports `lods_verified:true`. If verification fails after publication,
`saved:true` and `ok:false` indicate that the change reached disk. Inspect
the mesh and `backups` before retrying.

#### Material slot editing

Read `material_slots` and `revision` from `blueprint_asset_inspect` on a saved static or skeletal mesh. Use `blueprint_asset_apply` with that `expected_revision` and this operation. Supply a material or material instance package. Select an existing slot by exact name or zero-based integer index. Duplicate names require an index.

```json
{"op":"set_material_slot","slot":"M_CannonballChain","material":"/Game/Polynesien/Item/Cannonballs/Material/MI_CannonballChain"}
```

For example, after creating the captain material, preview a skeletal mesh assignment with this CLI request. Replace the revision with the inspection result. Check the returned slots and repeat with `dry_run:false` to save. The operation retains imported slot names, UV data and section mappings. It changes the asset's default material, so component overrides still take precedence.

```json
{
  "action":"asset_apply",
  "asset":"/Game/Cast/SK_Captain",
  "expected_revision":"<mesh revision>",
  "operations":[{"op":"set_material_slot","slot":0,"material":"/Game/Cast/M_Captain"}]
}
```

#### Textures

Call `blueprint_import_texture` with a full destination **package**.

```json
{
  "action": "import_texture",
  "source": "F:/pp-blender-agentic/KAN-175/SM_CannonballChain/r01/T_CannonballChain_ORM.png",
  "asset": "/Game/Polynesien/Item/Cannonballs/Material/T_CannonballChain_ORM",
  "kind": "masks",
  "dry_run": true
}
```

| kind | sRGB | Compression | Usage |
|---|---|---|---|
| `color` | on | Default | Base color with optional alpha |
| `normal` | off | Normalmap | DirectX by default. Set `flip_green:true` for the opposite convention. |
| `masks` | off | Masks | Packed occlusion, roughness and metallic |
| `ui` | on | EditorIcon (UserInterface2D) | HUD and widget images with optional alpha |

Version 2.4.0 adds `kind: "ui"`. It preserves source alpha, sets the texture group to `UI` and disables virtual texture streaming. UI mipmaps default to off. Set `mipmaps: true` to generate them with SimpleAverage for images that will be scaled down. Only UI imports accept `mipmaps`.

To preview a HUD texture from an already configured import folder, call `blueprint_import_texture` with these arguments.

```json
{
  "source": "F:/pp-design-agentic/KAN-258/Visual_Guideline/r05/ui/T_UI_Plank_Calm_01_Oak.png",
  "asset": "/Game/UI/T_UI_Plank_Calm_01_Oak",
  "kind": "ui",
  "mipmaps": true,
  "dry_run": true
}
```

Texture imports and `blueprint_asset_inspect` report `package`, `revision`, `resolution` as [width, height], `srgb`, `compression`, `flip_green`, `has_alpha`, `virtual_texture_streaming`, `texture_group` and `mipmaps`. The `mipmaps` flag reports the generation setting, resolving inherited settings through the active device profile.

#### Fonts

`blueprint_import_font` imports a `.ttf` or `.otf` as a Font Face. `hinting` and `loading_policy` are optional. A replacement keeps the asset, its settings and all references, so widgets show the new letters. Inspection reports the family, style and `data_sha1` of the stored font.

```json
{"action":"import_font","source":"F:/pp-design-agentic/Fonts/Cinzel-Bold.ttf","asset":"/Game/UI/Fonts/Cinzel-Bold",
 "source_sha256":"<64 digits>","replace":true,"expected_revision":"<revision>","dry_run":true}
```

Combine faces in a composite Font with `asset_create` or `asset_apply`. Use `"family":"fallback"` for the fallback typeface.

```json
{"action":"asset_create","asset":"/Game/UI/Fonts/Cinzel","class":"/Script/Engine.Font","operations":[
  {"op":"set_typeface","typeface":"Bold","face":"/Game/UI/Fonts/Cinzel-Bold"},
  {"op":"set_typeface","typeface":"ExtraBold","face":"/Game/UI/Fonts/Cinzel-ExtraBold"}]}
{"op":"remove_typeface","typeface":"ExtraBold"}
```

#### Many files in one run

`blueprint_import_batch` imports a list in a background process and returns a `run` id. Each item has a `type` (`static_mesh`, `skeletal_mesh`, `animation`, `texture` or `font`) and the fields of that import tool. Pass `items`, or `manifest` with a `.json` file and `manifest_sha256`.

```json
{"action":"import_batch","items":[
  {"type":"static_mesh","source":"F:/pp-blender-agentic/r02/SM_Barrel.fbx","destination":"/Game/Props","replace":true},
  {"type":"texture","source":"F:/pp-blender-agentic/r02/T_Barrel_ORM.png","asset":"/Game/Props/T_Barrel_ORM","kind":"masks"}]}
{"action":"import_batch_status","run":"<run>"}
{"action":"import_batch","run":"<run>","dry_run":false}
```

1. The default dry run checks every file and records its checksum and the revisions it would replace.
2. Repeat with `run` and `dry_run:false` to import exactly those files. To skip the preview, supply `expected_revision` for each replacement.
3. Poll `blueprint_import_batch_status`. It lists one line per asset with status, warnings, backups and errors, and the average time per asset.

A failed item does not stop the others. Set `cancel:true` on the status call to stop before the next file. To continue a cancelled, stopped or interrupted run, call `import_batch` again with its `run` and `dry_run:false`. Finished items are skipped and failed items are tried again. With the live editor open, items are published in groups of up to 20.

#### Replacements and recovery

A new asset has a null preview revision. Existing assets require `replace:true` and the current `expected_revision` from inspection, including during preview. When importing several meshes use `expected_revisions` keyed by full package path for all existing outputs. A replacement keeps the same package and object path. Check `backups` for the original files.

All packages from one file are staged before publication. A failed publication rolls back already published packages and lists any failed recoveries in `rollback_failures`. Each rename requires the staging and destination directories to be on the same volume. A process crash or storage failure can interrupt recovery. Check files against backups before retrying.

#### Integration test

Run `python tests/integration_ui_textures.py --engine <UE-root> --project <disposable.uproject>` with an existing, allowlisted `Fixtures` folder in the disposable project. This tests UI alpha and mipmaps before and after replacement and reload. Add `--plank <path-to-T_UI_Plank_Calm_01_Oak.png>` to preview the 2048 × 128 KAN-258 PNG from an allowed folder.

Run `python tests/integration_imports.py --engine <UE-root> --project <disposable.uproject>` with the plugin enabled and KAN-175 r01 available. For alpha, folder rejection, axis, UCX and rollback checks, add `--fixtures`. In that disposable project, allowlist both the delivery directory and the absolute path of its `Fixtures` folder. Place `Multi.fbx` there with two 20 cm cubes named `PositiveX` and `NegativeX` centred at X = 100 and -200 cm respectively and one matching UCX hull per cube.

Run `python tests/integration_lods.py --engine <UE-root> --project <disposable.uproject>` with the same allowlisted folders and the KAN-190 and KAN-192 r01 deliveries. This checks preview, group naming, collision, one-level fallback, revision-checked replacement, material slots, thresholds and a Blueprint reference after reload.

### User-defined enums and structs

`blueprint_asset_inspect` returns `enum_entries` with stable internal names, display names, values and indices, or `struct_fields` with field GUIDs, friendly names, reflected property names, types and defaults. Native C++ definitions are outside these operations.

Use the following operations in `blueprint_asset_apply`. Enum selectors use the internal `name` returned by inspection. Struct selectors accept a friendly name or field GUID.

| Operation | Fields |
|---|---|
| `add_enum_entry` | `display_name` |
| `rename_enum_entry` | `entry`, `display_name`. Changes the display name while preserving the internal identity. |
| `remove_enum_entry` | `entry` |
| `move_enum_entry` | `entry`, zero-based target `index` |
| `add_struct_field` | `name`, Blueprint pin `type`, optional Unreal-text `default` |
| `rename_struct_field` | `field`, new `name` |
| `remove_struct_field` | `field` |
| `set_struct_field_type` | `field`, Blueprint pin `type` |
| `set_struct_field_default` | `field`, Unreal-text `value` |
| `move_struct_field` | `field`, `relative_to`, `position` of `before` or `after` |

These operations load the transitive hard referencers before invoking Unreal's enum and structure editor utilities. The preview compiles Blueprint consumers, stages the resulting packages and returns `revisions` and `changed_packages`. To save a type with consumers, repeat the batch with `dry_run:false`, the type's `expected_revision`, and the entire preview `revisions` map as `expected_revisions`. Publication backs up every affected package and attempts rollback if a write fails. A revision mismatch, failed compilation or incomplete reference scan aborts the edit.

Removing entries/fields or changing a field's type uses Unreal's migration behavior and can discard values. Review the preview and consumer diagnostics. Enums and structs must retain at least one entry/field. Referencers must be writable project packages with a single backing file.

### Control Rig Blueprints

Use Blueprint inspect/apply for Control Rig assets. Inspection returns `kind:"control_rig"`, `rig_graphs` with node and pin paths, and hierarchy initial local transforms. Summary omits nodes and links. Graph mode selects a RigVM graph by its returned path. Apply requires `expected_revision` and defaults to preview.

Operations are `add_rig_unit` (`struct`, unique `name`, optional `x`, `y`), `remove_rig_node` (`name`), `set_rig_pin_default` (`pin`, `value`), `connect_rig_pins` and `disconnect_rig_pins` (`from`, `to`). Each accepts optional `graph`, defaulting to the root model. `set_rig_initial_transform` takes hierarchy element `name`, `type`, and a transform string in the format returned by inspection. Graph edits use the RigVM controller and compile before saving. The ControlRig plugin and UAssetAgentRig module must be available.

### Specialized K2 Blueprints

Gameplay Ability Blueprints and Editor Utility Blueprints support the normal Blueprint inspection and edit operations. Editor Utility Widget Blueprints support widget trees, events, slots, defaults and graphs through the Widget Blueprint operations. These retain their original asset subclass and use Unreal's registered compiler. Inspect the returned class and kind before editing.

`reparent` respects the Blueprint subclass's allowed and disallowed parent classes. Gameplay Ability parents must derive from `GameplayAbility`. Editor Utility Blueprints require editor-only parents outside the widget hierarchy. Editor Utility Widget parents must derive from `EditorUtilityWidget`.

### Lyra inventory item definitions

Inspect a Blueprint derived from `/Script/LyraGame.LyraInventoryItemDefinition` such as `/ShooterCore/Weapons/Rifle/ID_Rifle`. Full inspection returns `kind: "item_definition"`, defaults and the ordered `default_subobjects.Fragments` slot. Use `blueprint_apply` with its revision and `set_default` for item fields, or create, clone, move, remove and edit owned fragments with the subobject operations. To select a unique fragment by class, use `{"op":"set_fragment_property","class":"/Script/LyraGame.InventoryFragment_QuickBarIcon","property":"DisplayNameWhenEquipped","value":"Rifle"}`. When several fragments match, use their indexed paths. Edits preview by default; save with `dry_run:false`.

### DataTable rows

Call `blueprint_table_inspect` with `asset` for the row struct, column types, total and sorted row names. Page names with `offset` and `limit`, or specify `row` to read its fields. In `blueprint_asset_apply`, `add_table_row` creates a named row from struct defaults and optional `fields`; `patch_table_row` changes the supplied fields of an existing row. Values use Unreal text. Preview responses include `changed_rows`. Example: `{"op":"patch_table_row","row":"DoubleElim","fields":{"DisplayDuration":"2.5"}}`. Row writes target ordinary DataTable assets.

### Enhanced Input context bindings

Inspect a mapping context with `blueprint_asset_inspect` to see ordered `bindings` with action package, key, triggers and modifiers. In `blueprint_asset_apply`, select one binding by `action` and Unreal `key`. Use `edit_input_binding` with `new_key` and/or `new_action`; the other mapping settings are retained. `add_input_binding` and `remove_input_binding` take the same action and key pair. Ambiguous selections and duplicate target pairs fail.

### Duplicate project assets

Use `blueprint_duplicate_asset` with `from` and `to` package paths. The default preview duplicates in memory, compiles Blueprint copies and examines a scratch serialization for shared dependencies. Save with `dry_run:false` and `source_revision` from the preview as `expected_revision`. The destination must be new. Supports standalone single-file assets across project mounts, including Lyra experiences with owned actions.

### Structured array entries

Use `patch_array_entry` with `asset_apply` or Blueprint `apply`. Select one struct array element by zero-based `index` or unique `match` of exported field values. Object and class matches also accept the object path. Optional `owner` selects an owned subobject. Supply only the members to change in `fields`; dotted struct paths are supported. Example: `{"op":"patch_array_entry","property":"GrantedGameplayAbilities","match":{"InputTag":"(TagName=\"InputTag.Weapon.Fire\")"},"fields":{"AbilityLevel":"2"}}`.

### Experience setting sources

Call `blueprint_trace_experience` with an experience `asset`, or supply a folder `path` to trace all discovered experiences there. Optional `search` matches a property, value, source asset or owner class. Each setting includes the source package and revision, its property path and the route through action sets or pawn data. Example: `{"action":"trace_experience","path":"/ShooterCore/Experiences","search":"W_ScoreWidget_Elimination"}`.

### Asset search

Call `blueprint_search_assets` across all project mounts or restrict `path` to a folder such as `/ShooterCore`. Use a case-insensitive `name` substring, exact registry `class`, or `native_parent` such as `/Script/LyraGame.LyraExperienceDefinition`. Results include package, name, class, mount and total match count. Page with `offset` and `limit` (default 100, maximum 1000).

### Project plugin content

Use Unreal package paths for assets in a project's main Content folder (`/Game`) and in enabled project content plugins (`/PluginName`). For example, `Plugins/GameFeatures/ShooterCore/Content/Experiences/B_ShooterGame_Elimination.uasset` has the package path `/ShooterCore/Experiences/B_ShooterGame_Elimination`. The commandlet mounts enabled, explicitly loaded project plugins for the request so their assets and referencers are visible. Engine content, engine plugins and unknown mounts are outside the edit scope.

List a plugin with `{"action":"list","path":"/ShooterCore"}`. Inspect the returned package, then pass the same package and its revision to the appropriate edit tool. Blueprint, reflected asset, material, level and maintenance commands use the same mount names. List and compile still default to `/Game`.

### Move or rename a project asset

`blueprint_move_asset` moves a single standalone asset between two distinct project content packages. Preview lists the source's registry referencers, revisions, scan failures and affected Blueprint compile results. It serializes the proposed packages to scratch space and checks their hard and soft package dependencies for the old path. Review the preview, then repeat the request with `dry_run: false` and the returned `revisions` as `expected_revisions`. Saves back up every modified source file and attempt rollback on a publication failure. Set `leave_redirector: true` to retain a redirector for callers outside the registry. Split packages, occupied destinations and referencers outside writable project content block the move.

```json
{"action":"move_asset","from":"/Game/Waterline/BP_Def_Hole","to":"/Game/Polynesien/BP_Def_Hole","leave_redirector":false}
```

### Niagara user parameters

`asset_inspect` returns `niagara_user_parameters` for a Niagara system. Each exposed parameter has its name, type and value or data-interface details. Use the exact parameter name for repairs. A missing interface is recreated under the system using its declared class. Existing owned interfaces retain their other settings. `asset_apply` recompiles the system and waits for validation before saving.

```json
{"op":"repair_niagara_interface","parameter":"User.SurfaceTexture","properties":{"Texture":"/Game/FX/T_Surface.T_Surface"}}
{"op":"recompile_niagara_system"}
```

### Retarget Pose From Mesh

Requires plugin version 2.2.1 or later and Unreal's IK Rig plugin. Inspect the
Animation Blueprint with `blueprint_inspect`, `response_mode:"graph"` and
`graph:"AnimGraph"`. Find the Output Pose node (class `AnimGraphNode_Root`).
Use its `id` and the inspected revision in this `blueprint_apply` request.

```json
{
  "asset": "/Game/Characters/Roan/ABP_Roan_Retarget",
  "expected_revision": "<revision>",
  "dry_run": true,
  "response_mode": "graph",
  "graph": "AnimGraph",
  "operations": [
    {"op":"add_node","graph":"AnimGraph","kind":"retarget_pose_from_mesh","id":"retarget","retargeter":"/Game/Characters/Roan/RTG_Manny_Roan","use_attached_parent":true,"x":-400,"y":0},
    {"op":"connect","graph":"AnimGraph","from":{"node":"retarget","pin":"Pose"},"to":{"node":"<output-pose-guid>","pin":"Result"}}
  ]
}
```

`retargeter` is the package path of an existing IK Retargeter under a project
content mount. Omit the object suffix. `use_attached_parent` defaults to true.
If false, provide a source through `SourceMeshComponent` before compilation.
Keep existing pose links unless you intend to replace them and explicitly set
`replace:true` on `connect`.

Check the preview diagnostics, `properties["Node.IKRetargeterAsset"]`,
`properties["Node.bUseAttachedParent"]` and the `Pose` link. Repeat with
`dry_run:false` and the same revision to compile and save. Inspect again to
verify the saved graph. For an existing node, use `set_anim_node_property`
with `Node.IKRetargeterAsset` (full object path) or `Node.bUseAttachedParent`
(Unreal text `"True"` or `"False"`).

### Layered Blend per Bone

In an animation pose graph, add the node with one or more branch-filter layers. Bones are validated when the AnimBP has a target skeleton. Each layer exposes a pose and a weight pin. Connect locomotion to `BasePose`, the emote to `BlendPoses_0`, and the node's `Pose` to the downstream pose input. Further layers are evaluated in array order.

```json
{"op":"add_node","graph":"AnimGraph","kind":"layered_blend_per_bone","id":"emote","layers":[{"weight":1,"branches":[{"bone":"clavicle_l","depth":1}]}]}
```

### Create a montage from a sequence

`asset_create` accepts a `montage` object for `/Script/Engine.AnimMontage`. Unreal creates a default section and a track covering the full source sequence. The slot defaults to `DefaultSlot` and must exist on the source skeleton. An optional `skeleton` package asserts the expected skeleton. `asset_inspect` reports the saved tracks, source paths, length and root-motion flag.

```json
{"action":"asset_create","asset":"/Game/Animations/AM_Dodge","class":"/Script/Engine.AnimMontage","montage":{"sequence":"/Game/Animations/AS_Dodge","slot":"DefaultSlot"},"dry_run":true}
```

A new skeleton has no slot groups except the default. `asset_inspect` on a Skeleton lists `slot_groups`. Add groups and slots with `asset_apply`. `group` defaults to `DefaultGroup`.

```json
{"op":"add_slot_group","group":"Layers"}
{"op":"add_slot","slot":"UpperBody","group":"Layers"}
```

#### Montage and notify operations

Use `blueprint_asset_inspect` for `notifies`, track names, instance properties and IDs. Supply operations on asset creation or via `blueprint_asset_apply`. Times and durations are seconds. For example, on a 1.5 second montage use the following array.

```json
[
  {"op":"edit_montage","tracks":[{"slot":"DefaultSlot","segments":[{"clip":"/Game/Motion/A_Step","start":0,"end":0.5,"rate":2,"loops":2},{"clip":"/Game/Motion/A_Step","start":0.5,"end":1.5}]}],"sections":[{"name":"Start","time":0,"next":"Loop"},{"name":"Loop","time":0.5,"next":"Loop"},{"name":"End","time":1,"next":"None"}],"blend_in":0.125,"blend_out":0.25},
  {"op":"add_notify","class":"/Script/Engine.AnimNotify_PlaySound","track":"Magazine","time":0.25,"properties":{"VolumeMultiplier":"0.5"}},
  {"op":"add_notify","class":"/Script/Engine.AnimNotifyState_DisableRootMotion","track":"Magazine","time":0.5,"duration":0.375}
]
```

Supplying `tracks` replaces the complete layout. Segments play consecutively within each registered slot. All slots must share a group. Supply just `slot` and zero-based `track` to rename a slot. Supplying `sections` replaces section links and times starting at zero. Notify operations also work on AnimSequences. Use `edit_notify` with `id` and changed fields, or `remove_notify` with `id`. Tracks are created as needed. For a Motion Warping notify state use `warp_target` to name the owned modifier's target. Set its options with `warp_properties`, such as `{"bIgnoreZAxis":"False"}` to include height. The game must provide the target's runtime transform. Test it with `warp_targets` in `animation_pie`.

#### Blend Spaces and facial curves

Create a `/Script/Engine.BlendSpace`, `BlendSpace1D`, `AimOffsetBlendSpace` or `AimOffsetBlendSpace1D` with a `set_blend_space` operation. Supply `skeleton`, one or two `axes` with name, min, max and optional divisions, smoothing and wrap, plus `samples` with clip and point arrays. The operation replaces the layout. Use mesh-space additive clips for Aim Offsets. Pass `sample_points` such as `[[0,0],[0.2,0.5]]` to `blueprint_asset_inspect` to read `blend_space.weights` for each point.

For skeletal FBX import set `options.morph_targets:true` to import shapes. Inspect the mesh's `morph_targets`. The following AnimSequence operation replaces the two named curves with linear weights. Missing mapped channels at a key default to zero. Unknown shapes fail before publication. Use `animation_capture_frames` with the mesh for CPU renderings and per-frame `morph_weights`.

```json
{"op":"set_face_keys","mesh":"/Game/Characters/SK_Face","mapping":{"AH":"jawOpen","blink":"eyeBlink"},"keys":[{"time":0,"values":{}},{"time":0.12,"values":{"AH":0.8}},{"time":0.25,"values":{"blink":1}},{"time":0.32,"values":{}}]}
```

#### Const Blueprints and animation graphs

Ordinary const Blueprint classes return `kind:"const"` and retain their const status. Reparenting is unavailable. Item definitions and experience definitions retain their specialized kinds. Inspect a function graph's `const` and `locals`. Use `add_local_variable` with graph, name, type and optional default. For `add_node` kinds get and set, specify `variable` and `local:true` to use a function local.

Animation pose graphs support `add_node` with `sequence_player` or `blend_space_player` and an `asset`, `slot` and a registered `slot` name, `two_way_blend`, or `save_cached_pose` and `use_cached_pose` with the same `cache` name. For a state machine, start a batch with these operations.

```json
[
  {"op":"add_node","graph":"AnimGraph","kind":"state_machine","id":"machine","name":"Locomotion"},
  {"op":"add_state","graph":"AnimGraph","machine":"machine","id":"idle","name":"Idle","result_id":"idleOut"},
  {"op":"add_state","graph":"AnimGraph","machine":"machine","id":"jog","name":"Jog","result_id":"jogOut"},
  {"op":"add_transition","graph":"AnimGraph","machine":"machine","id":"transition","from_state":"idle","to_state":"jog","name":"StartJog","result_id":"rule","blend_seconds":0.125}
]
```

The first state becomes the entry unless overridden with `entry:true`. Use unique graph names. Within each new state graph connect a player's Pose to the result alias at pin Result. In the StartJog graph connect a boolean expression to the rule alias at bCanEnterTransition. Connect the machine's Pose through a slot to the AnimGraph result. Inspect `bound_graph` paths and pin links to edit existing graphs. See `tests/integration_pose_nodes.py` for a complete speed rule.
**Animation layers.** Create an interface with `blueprint_create`, `kind:"animation_layer_interface"` and `add_layer` operations. Each layer takes `name`, optional `group` and `poses`. A pose has a `name` and optional typed `parameters`. Add `implement_interface` to an AnimBlueprint, then edit the graph named after the layer. `add_layer` on an AnimBlueprint makes a self layer. There, `result_id` and each pose's `id` name the new nodes for later operations. Add the layer to a graph with `add_node` kind `linked_layer` and `layer`. Its pose and parameter pins use the declared names. The optional `instance` is an AnimBlueprint implementing the interface. Without it, the game links one at runtime. Add a new self layer in one call and link it in the next. See `tests/integration_layers.py`.

```json
{"op":"add_layer","name":"UpperBody","group":"Upper","poses":[{"name":"InPose","parameters":[{"name":"Weight","type":{"category":"float"}}]}]}
```


### Animation sequences

`asset_inspect` returns `animation` with the skeleton, duration, root motion, compression settings, codec class and time/value pairs for each float curve. Use `asset_apply` with the sequence revision. `set_float_curve` replaces the named curve's keys with linear keys in seconds. `apply_distance_curve` runs Unreal's DistanceCurveModifier once on root motion using its XY defaults. Enable Animation Locomotion Library in the project. Regenerating an existing curve requires `replace_existing: true`. The optional compression check reads the running platform's compressed sample buffer.

```json
{"op":"set_float_curve","curve":"Stride","keys":[{"time":0,"value":0},{"time":0.1,"value":1}]}
{"op":"apply_distance_curve","curve":"Distance","sample_rate":30,"stop_at_end":false,"replace_existing":true}
{"op":"set_curve_compression","settings":"/Game/Characters/Heroes/Mannequin/Animations/UniformIndexableCurveCompressionSettings","verify_indexed_curve":"Distance"}
```

Targets Unreal Engine 5.4.4 normal class, Animation, Widget, Interface, Macro Library, Function Library and Lyra experience Blueprints. The plugin loads the actual
asset, edits Unreal's graph objects, compiles, and saves through `SavePackage`.
Use package paths such as `/Game/Characters/BP_Player`, never filesystem paths
or `.uasset` extensions. Outside the live Blueprint workflow, close this project's editor for mutations, including dry runs. Disk queries work with it open and report `may_not_see_unsaved_editor_changes: true` because the commandlet reads the saved packages.

## Workflow

1. `list` or `inspect` to discover assets, node GUIDs, pin names and a revision.
2. `functions` to discover native or generated Blueprint functions.
3. Send `apply` with `expected_revision`, `operations`, and `dry_run: true`.
4. If compilation succeeds, send the same batch with `dry_run: false`.
5. Inspect the saved asset. Use the new revision for subsequent batches.

Each request starts a fresh commandlet process. A dry run's new node GUIDs are
temporary: refer to nodes created within the batch by aliases, not GUIDs from
a previous dry run. An `apply` request modifies one asset. Operation failure or compile
failure occurs before saving; edits in that process are discarded. Logs and
derived data can still be written during dry runs. A successful Blueprint
compile verifies graph validity, not gameplay or multiplayer correctness.

## Requests

```json
{"action":"list","path":"/Game/Characters"}
```

```json
{"action":"inspect","asset":"/Game/Characters/BP_Player"}
```

### Redirectors

```json
{"action":"redirectors","path":"/Game/Example"}
```

Returns `redirectors` separately from the Blueprint-only `list` action. `path`
defaults to `/Game` and selects a folder recursively. Each entry contains its
package `asset`, `object_path`, immediate `destination` (when the registry tag
is available), `chain`, and `status`:

- `resolved`: the chain ends at an on-disk asset or at its Blueprint generated
  class or class default object. `resolved_destination` retains the object path.
- `missing`: a destination is empty or its package/object is absent.
- `cycle`: a redirector appears twice in the chain.
- `unknown`: missing/malformed metadata, a native script destination, or the
  256-hop traversal limit prevented a conclusion.

This reads on-disk asset registry metadata without loading or following the
redirector UObject, so a broken target cannot hide the redirector. `resolved`
means the target exists in the registry, not that the asset can compile or load
successfully. This action does not fix references or delete redirector files.
Blueprint inspection/edit requests reject paths that redirect to a different
package; use the destination package path instead.

### Compact inspection and edit responses

`inspect`, `apply` and `create` accept `response_mode`:

- `full` (default): the existing snapshot, including variables, class defaults,
  graphs, nodes and pins.
- `summary`: asset and parent class, variable and component metadata, and graph names, object
  paths, node counts and event names/GUIDs/replication/reliability. Omits full
  nodes, pins, class defaults and component defaults. Useful for finding graphs and auditing RPCs.
- `graph`: asset and parent class plus exactly one complete graph; requires
  `graph` with an exact name or object path from the summary. Omits variables,
  class defaults and other graphs. An absent or ambiguous graph is an error;
  use an object path to disambiguate nested graphs with identical names.
- `minimal` (apply only) returns success/save status, diagnostics, created
  aliases, the revision and any backup. A dry run returns the input revision.

Set `include_components:false` in `summary` or `full` to omit the component
list. For targeted inspection, pass `node_filter` with one or more of
`class` (short node class name or full class path), `function` (call target
name), `variable` (get/set member name), and `references_path` (Unreal path
prefix found in a pin's type/default, member owner or serialized node asset).
All supplied filters must match. A filtered response returns asset identity
and matching nodes grouped by graph, including their links to other nodes.
Set `response_mode:"graph"` and `graph` to search only one graph. Each graph
reports its total and matching node counts.

```json
{"action":"inspect","asset":"/Game/Characters/BP_Player","response_mode":"summary","include_components":false}
{"action":"inspect","asset":"/Game/Characters/BP_Player","response_mode":"graph","graph":"EventGraph"}
{"action":"inspect","asset":"/Game/Ships/BP_Galleon","node_filter":{"class":"K2Node_VariableGet","references_path":"/Game/Ocean/"}}
{"action":"apply","asset":"/Game/Ships/BP_Galleon","expected_revision":"<SHA-1>","dry_run":true,"response_mode":"minimal","operations":[]}
```

Revisions, backup paths, diagnostics, node aliases and save/dry-run status
retain their usual meaning. Graph selection
is checked against the resulting Blueprint before any save, including for edits.
Use `full` to read class defaults before changing them.

### Batch compile check

```json
{"action":"compile","path":"/Game"}
{"action":"compile","path":"/Game/Characters"}
{"action":"compile","path":"/Game/Characters/BP_Player"}
```

`path` defaults to `/Game`. An existing package selects that asset; otherwise
the path selects a folder recursively. One commandlet process discovers and
compiles all matching Blueprint assets, including Blueprint subclasses such as
animation and widget Blueprints, which also support the edits described below.
Use a plugin root such as `/ShooterCore` to compile that plugin. Level Blueprints embedded in maps are excluded.

The command never saves assets or creates asset backups. Logs and derived data
can still be written. It continues after ordinary load/compile failures and
returns `checked`, `passed`, `failed`, and `failures`. Each failure contains
`asset`, `error`, and compiler `diagnostics` when available. Passing assets,
including assets with warnings only, are omitted from the response. An empty
match is an error, avoiding a false success for a mistyped path.

```json
{
  "ok":false, "saved":false, "protocol_version":2, "path":"/Game",
  "checked":2, "passed":1, "failed":1,
  "failures":[{"asset":"/Game/BP_Broken","error":"Blueprint compilation failed",
    "diagnostics":[{"severity":"error","message":"Compiler error text"}]}],
  "error":"One or more Blueprints failed to compile"
}
```

Any failure produces `ok:false`, a nonzero CLI exit code and an MCP tool error
with the structured report intact. Crashes/timeouts can prevent a complete
report; inspect the retained logs in that case. Set a larger client and MCP host
timeout for a project-wide check, for example CLI `--timeout 1800` before the
`compile` subcommand. Rebuild changed C++ first. Compilation reads saved packages.

### Function lookup and edits

```json
{"action":"functions","class":"/Script/Engine.KismetSystemLibrary","search":"PrintString"}
```

For functions on a Blueprint class use its generated class object path, e.g.
`/Game/Characters/BP_Player.BP_Player_C`.

```json
{
  "action":"apply",
  "asset":"/Game/Characters/BP_Player",
  "expected_revision":"<40 lowercase hex characters from inspect>",
  "dry_run":true,
  "operations":[{"op":"set_default","property":"bReplicates","value":"True"}]
}
```

`expected_revision` compares the SHA-1 of the saved `.uasset`. It is required by
the MCP `blueprint_apply` tool and recommended for CLI requests. The commandlet
also checks that the original file did not change during the edit. These checks
do not lock out an independently running editor. Enable LiveEditor or keep the editor closed.

```json
{
  "action":"create",
  "asset":"/Game/Blueprints/BP_NewActor",
  "parent_class":"/Script/Engine.Actor",
  "operations":[],
  "dry_run":false
}
```

`create` rejects existing assets. Parent defaults to Actor. `apply` and `create`
require an operations array (maximum 1000). `dry_run` defaults to false.

## Types and values

Authoring type descriptors:

```json
{"category":"double"}
{"category":"bool"}
{"category":"int","container":"array"}
{"category":"object","path":"/Script/Engine.Actor"}
{"category":"class","path":"/Script/Engine.Actor"}
{"category":"struct","path":"/Script/CoreUObject.Vector"}
{"category":"enum","path":"/Script/Engine.ECollisionChannel"}
```

Primitive categories: `bool`, `byte`, `int`, `int64`, `float` (32-bit), `double`
(64-bit), `string`, `name`, `text`. Containers include `none`, `array`, `set` and `map`. For a map, the outer type describes the key and `value_type` describes the scalar value. `softobject` and `softclass` take a class `path`. `delegate` and `mcdelegate` take the object path of an existing delegate signature UFunction in `signature`.
Inspection reports Unreal's raw category: float/double appear as `real` with a
`subcategory` of `float`/`double`, and enums appear as `byte` with a type path.

Default values are **strings in Unreal text format**, even for numbers and
booleans: `"100.0"`, `"True"`, `"(X=1,Y=2,Z=3)"`, `"(1,2,3)"` for an int array.
Use `"\"Hello\""` for a quoted string property default. Pin string defaults
usually use the string directly, e.g. `"Hello"`. Inspect existing values to
learn the format used by the particular property. Object references use Unreal
object paths. Set input pin defaults only when the pin is unconnected.

## Variables and class defaults

```json
{
  "op":"add_variable","name":"Health","type":{"category":"double"},
  "default":"100.0","instance_editable":true,
  "replicated":true,"rep_notify":"OnRep_Health"
}
```

Names must be unique identifiers and must not shadow inherited members.
`rep_notify` creates an empty function graph with that name and enables both
replication and RepNotify; add its implementation in subsequent operations.
Replication conditions currently use Unreal's default (`COND_None`).

```json
{"op":"set_default","property":"Health","value":"80.0"}
{"op":"set_default","property":"bReplicates","value":"True"}
```

This changes class defaults, including editable inherited defaults. It does not
edit placed actors or live game instances. Added member defaults persist in the
Blueprint variable descriptor as well as the generated class default object.

```json
{"op":"delete_variable","name":"UnusedReplicatedValue"}
```

Deletes a member declared by this Blueprint, including replicated members.
Inherited/native variables, component variables, and local function variables
are not eligible. The operation scans the asset registry and uses Unreal's
variable-reference search to reject known uses in this Blueprint and hard
referencers; remove those uses first. It does not automatically delete getters,
setters or a RepNotify function. Dynamic access by name and code references are
outside this search. Compile affected Blueprints after changing public members.

### Changing a local variable's type

```json
{"op":"change_variable_type","name":"Ocean","type":{
  "category":"object","path":"/Game/Ocean/BP_Ocean_Time.BP_Ocean_Time_C"
}}
```

Use the same type description as `add_variable`. The operation edits the
declaration in place, retaining its name, GUID and compatible member flags.
Supply `default` to set a new Blueprint class default using the new type.
If a graph connection is incompatible with the new type, disconnect or remove
the old use earlier in the batch and wire the replacement after the type
change. Replicated variables cannot change to set types.

## Re-parenting

```json
{"op":"reparent","parent_class":"/Script/MyGame.NewShipBase"}
```

Accepts a native class path or generated Blueprint class path such as
`/Game/Ships/BP_Base.BP_Base_C`. Rejects self/descendant cycles, invalid parents,
local-variable collisions with inherited members, and changes between the
Actor, ActorComponent and UObject families. The current Blueprint must compile
before the batch, as with other edits.

Re-parenting refreshes nodes, repairs SCS root references, and uses Unreal's
delta-serialization compile options. Follow it with any necessary graph repairs
in the same batch; the resulting Blueprint must compile before saving. A new
parent can remove inherited functions, components or defaults from the previous
parent, so inspect the dry-run result before saving. Other assets are not saved
or migrated by this operation; run a batch compile on affected children/callers.

## Component-template defaults

```json
{"action":"components","asset":"/Game/Ships/BP_Ship"}
```

Returns `components` and the file `revision` without graph output. Each component
has a stable `id`, `name`, `class`, `source` (`local`, `inherited`, or `native`),
`inherited`, `editable`, and editable/Blueprint-visible `defaults` in Unreal text
format. Full Blueprint inspection also includes these; summaries omit defaults.

```json
{"op":"set_component_default","component":"Hull","property":"RelativeLocation","value":"(X=0,Y=0,Z=25)"}
{"op":"set_component_default","component":"native:CollisionCylinder","property":"CapsuleRadius","value":"55"}
```

Use the component `id` from inspection, or a unique component name. Local SCS
components edit their templates. Inherited Blueprint components create/update
an override owned by this Blueprint; the parent's template is unchanged. Native
components edit the generated class default object's subobject. Inherited
components must allow inherited editing. Only objects owned by the requested
Blueprint's package can be modified.

`property` names one top-level reflected property; structs and containers use a
complete Unreal text value. Values are validated in temporary storage before
assignment. Transient, edit-constant and instance-only properties are rejected.
This does not add/remove components, change attachments, edit placed actors,
or configure components created dynamically by a construction script.

### Replacing a component class

```json
{"op":"replace_component_class","component":"Solver","class":"/Game/Ocean/BPC_NewSolver.BPC_NewSolver_C"}
```

Use a component name or ID from `blueprint_components`. The operation
replaces an authored SCS component on its declaring Blueprint. It retains the
component variable name, GUID, attachment and compatible template properties.
The replacement must be a concrete Actor Component class in the same scene
or non-scene category. Inherited SCS components can be changed on their
declaring Blueprint. Native subobjects and the generated default scene root
are outside this operation.

Both type changes reconstruct affected member nodes. For edits to saved
assets, the commandlet also checks Blueprint dependents and reports them in
`affected_blueprints`. It compiles dependent Blueprints in memory and blocks
the save if a dependency fails or a child has a component template override
of the old class. The operation saves the selected Blueprint asset. Placed
actor instances and unrelated asset references require their own migration.

## Functions

```json
{
  "op":"add_function","name":"ReadValue","entry_id":"entry","result_id":"result",
  "inputs":[{"name":"InputValue","type":{"category":"int"}}],
  "outputs":[{"name":"ResultValue","type":{"category":"int"}}]
}
```

Creates a user function with an entry, and a result when outputs are supplied.
The entry execution pin is initially connected to the result. Use
`connect` with `replace:true` to insert execution nodes. Inputs on a function
entry are **output graph pins**; outputs on a function result are **input graph
pins**. All operations inside the function need `"graph":"ReadValue"`.
`entry_id` and `result_id` are optional aliases for use within the batch.

## Nodes

Every `add_node` requires a unique batch `id`. All graph operations default to
`EventGraph`; specify `graph` for functions. `x`, `y`, and `comment` are optional.
Existing nodes are addressed by GUID from inspect. Batch aliases are resolved
to GUIDs, so recompilation does not leave stale node pointers in the client.
The existing Blueprint must compile before a mutation batch begins.

```json
{"op":"add_node","id":"print","kind":"call","class":"/Script/Engine.KismetSystemLibrary","function":"PrintString","x":400,"y":0}
{"op":"add_node","id":"get_health","kind":"get","variable":"Health"}
{"op":"add_node","id":"set_health","kind":"set","variable":"Health"}
{"op":"add_node","id":"check","kind":"branch"}
{"op":"add_node","id":"seq","kind":"sequence"}
{"op":"add_node","id":"this_actor","kind":"self"}
{"op":"add_node","id":"wire","kind":"reroute"}
```

For a call to a function on this Blueprint, use `"class":"self"` (the default).
External instance methods require a compatible `self` target pin connection.
Discover actual function names with `functions`; display labels often differ.

Inherited event override (rejects duplicates; inspect for existing events first):

```json
{"op":"add_node","id":"begin","kind":"event","event":"ReceiveBeginPlay"}
```

Custom event / RPC:

```json
{
  "op":"add_node","id":"server_event","kind":"custom_event",
  "name":"ServerRequestAction","replication":"server","reliable":true,
  "inputs":[{"name":"RequestedId","type":{"category":"int"}}]
}
```

Replication modes: `none`, `server`, `client`, `multicast`. Reliable requires a
replicated event. Events require an event graph. Actor replication, ownership,
authority checks and server-side validation are still your game's responsibility.
An RPC definition does not automatically cause the event to be called.

Edit a locally declared existing custom event by node GUID or batch alias:

```json
{"op":"edit_custom_event","node":"<event GUID>","replication":"none"}
{"op":"edit_custom_event","node":"<event GUID>","replication":"server","reliable":true}
{"op":"edit_custom_event","node":"<event GUID>","inputs":[{"name":"Count","type":{"category":"int"}}]}
```

Omitted fields stay unchanged. `replication: "none"` also clears reliability;
`reliable:true` without a replicated mode is rejected. `inputs` replaces the
complete ordered parameter list; `[]` removes every parameter. Names and types
use the same format as `add_node`. Unchanged parameters retain wiring and
defaults. Removing, renaming or changing the type of a linked parameter is
rejected unless it is disconnected first or `allow_break_links:true` is supplied.
That option explicitly discards affected links on the event and its local calls.

The event GUID and execution wiring are preserved, and call nodes in this
Blueprint get the updated signature. Inherited overrides and delegate-bound
events whose signatures are not editable are rejected. External caller assets
are not rewritten; use the batch compile action to detect required caller
changes. To remove the unused multicast entirely, use the existing `delete_node`
operation instead. Run the usual dry-run/apply workflow for all these operations.

### Retargeting function calls

`retarget_call` changes the function called by an ordinary K2 call node in
place. It preserves the node GUID, position and comment. Select the node by its
GUID from graph inspection or use a batch alias. Graph inspection includes the
call's `function` and `function_class`. Use the generated `_C` class path for
a Blueprint Function Library.

```json
{
  "op": "retarget_call",
  "graph": "ReadOceanTime",
  "node": "<call-node-guid>",
  "class": "/Game/Ocean/BFL_Ocean.BFL_Ocean_C",
  "function": "ReadTime",
  "pin_map": {"OldOcean": "Ocean", "Time": "Result"}
}
```

Omit `class` to keep the current class or use `"self"` for a function in the
calling Blueprint or its parents. The commandlet matches compatible pins by
name and direction. Use `pin_map` for renamed pins, with old names or pin GUIDs
as keys and new pin names as values. Linked pins and edited input defaults must
have a compatible destination. New and unused pins take the replacement
function's defaults. Missing pins, incompatible wires and invalid defaults
fail the batch without saving. Disconnect obsolete links earlier in the same
batch when the replacement signature requires it. Specialized nodes such as
interface messages and parent calls use their own node types.

## Connections, defaults and layout

```json
{"op":"connect","from":{"node":"begin","pin":"then"},"to":{"node":"print","pin":"execute"}}
{"op":"disconnect","from":{"node":"begin","pin":"then"},"to":{"node":"print","pin":"execute"}}
{"op":"set_pin_default","node":"print","pin":"InString","value":"Hello from an agent"}
{"op":"move_node","node":"print","x":600,"y":200,"comment":"Log initialization"}
{"op":"delete_node","node":"print"}
```

`from` is an output and `to` an input. Pin references accept names or pin GUIDs.
Use exact machine pin names from inspection, not localized display labels.
Common execution pin names are `execute` (in) and `then` (out). A branch has
`Condition`, `then` and `else`. Function pins depend on the function signature.

Connections use the K2 schema to enforce type and graph compatibility. They
refuse to replace existing links unless `replace:true` is present. Automatic
conversion nodes are refused: create and wire the conversion explicitly.
`delete_node` respects Unreal's `CanUserDeleteNode` restrictions.

## Responses and failure handling

Responses contain `ok`, `saved`, and `protocol_version`. Mutation responses also
contain `diagnostics`, `blueprint`, `node_ids`, and `previous_revision`. Saved
requests return a new `revision` and, for existing assets, the `backup` path.
Dry runs return the proposed snapshot in the selected mode but no new file revision. The client adds
`logs`, pointing to retained request/response/Unreal logs for that invocation.
`commandlet_result` reports the native commandlet's result, and
`process_exit_code` reports the Unreal process exit code. Unreal log errors
observed during an otherwise successful request are returned under
`engine_log_error_count` and `engine_log_warnings`. The full messages are in
the invocation log.

Reference-sensitive preflights that load packages return `reference_scan`.
Its `complete` flag and `failed_packages` list identify packages Unreal could
not check and the reason for each failure. The tool blocks the associated save
when a required package could not be checked.

Errors contain `error`, and `operation_index` (zero-based) when an individual
operation failed. Compile diagnostics include severity and message.
No validation or compilation error saves the asset. Filesystem save errors,
process crashes or timeouts have uncertain outcomes: inspect the asset and
backup before retrying. Never blindly retry a create or a partially reported
save. Successful save does not prove game behavior; test it in Unreal/PIE.

Backups live under `<project>/Saved/UAssetAgent/Backups/<id>/`. They cover the
single Blueprint `.uasset`; split packages with `.uexp`/`.ubulk` are not
supported. Source control checkout is manual; read-only assets are rejected.
The client lock serializes cooperating clients on the same project. Calling the
commandlet directly bypasses that lock and the editor-process check.

See the graph authoring operations below for actor components, variables, interfaces, macro libraries and timelines.
Inspection is a graph description, not a lossless asset round-trip format.

## Animation Blueprints (protocol 2)

Inspection returns `kind:"animation"`, `skeleton`, `template`, variables, inherited
CDO defaults and all graphs, including animation, state/transition, layer and
ordinary function graphs. Full and graph modes include node classes, titles,
pins and pose links. Anim nodes additionally contain `properties` (Unreal text)
and `functions` with `InitialUpdateFunction`, `BecomeRelevantFunction` and
`UpdateFunction` (name or null). Runtime properties use paths such as
`Node.Sequence`. Summary contains graph metadata and events, never full nodes
or pin lists. Select nested graphs by their object path when names repeat.

Use `add_node` in a pose graph for [Retarget Pose From Mesh](#retarget-pose-from-mesh)
or [Layered Blend per Bone](#layered-blend-per-bone).

```json
{"action":"inspect","asset":"/Game/Ship/ABP_Wheel","response_mode":"graph","graph":"AnimGraph"}
```

All existing event-graph operations work. `delete_node` can remove overrides
such as BlueprintUpdateAnimation/BlueprintPostEvaluateAnimation, AnimNotify
events and custom events, subject to the node's normal deletion rules.

The following operations can be combined in one `apply` batch:

```json
{"op":"reparent","parent_class":"/Script/YourGame.WheelAnimInstance"}
{"op":"delete_variable","name":"WheelRotation","retarget_references":true}
{"op":"delete_function","name":"OldUpdateWheel"}
{"op":"set_anim_node_function","graph":"AnimGraph","node":"<guid>","slot":"UpdateFunction","function":"NativeUpdateWheel"}
{"op":"set_anim_node_function","graph":"AnimGraph","node":"<guid>","slot":"BecomeRelevantFunction","function":null}
{"op":"set_anim_node_property","graph":"AnimGraph","node":"<guid>","property":"Sequence","value":"/Game/Ship/AS_Wheel.AS_Wheel"}
{"op":"set_anim_node_property","graph":"AnimGraph","node":"<guid>","property":"Node.PlayRate","value":"0.5"}
{"op":"set_default","property":"RotateSound","value":"/Game/Audio/S_Wheel.S_Wheel"}
```

- Reparent accepts native UAnimInstance subclasses or generated AnimBP classes;
  it rejects other parents and inheritance cycles. Nodes refresh after the batch.
- `retarget_references:true` is opt-in for AnimBPs. It requires an inherited
  property with exactly the same name and pin type. Local getter/setter nodes
  retain their GUIDs and wiring while their local member GUID is cleared.
  If reparenting introduces that member, put `reparent` before the deletion.
  Explicitly scheduled retarget deletions are prepared before changing the
  parent, avoiding UE's duplicate-variable renaming. Other collisions fail.
  References in other assets are not rewritten. Without this flag, v1's
  reference-checking deletion behavior applies.
- Bindings accept only the three slots above. The function must exist on the
  new parent or the AnimBP, carry BlueprintThreadSafe metadata, and match UE's
  animation-update prototype (animation context and node reference). Unknown,
  unsafe or incompatible functions fail. Null clears the binding. Define any
  Blueprint function before binding it; this op does not create functions.
- Node properties must be editable and accept Unreal text. A bare runtime field
  is resolved beneath the node's runtime struct; dot paths traverse structs only.
  Whole runtime structs and function-binding fields cannot be replaced through
  this op. Setting a property does not disconnect an exposed, wired input pin;
  use the pin operations when that pin controls the value.
- `delete_function` accepts an ordinary K2 function graph name, on AnimBPs or
  Widget BPs. It cannot delete animation layers/state machines; surviving calls
  to the deleted function must be repaired in the same batch or compilation fails.
  Explicitly scheduled deletions that collide with a new parent's function are
  prepared before reparenting, preventing transient duplicate-function errors.
- `set_default` includes editable inherited native properties, including object
  references such as sounds, attenuation settings and montages. Specialized
  defaults are applied after the structural edits compile, then compiled again.
  Thus they target the final generated class, regardless of their batch position.
- Specialized batches may repair an initially uncompilable Blueprint; the
  completed batch must compile before saving. Normal BP precompile behavior is
  unchanged. See the animation graph section for state machines and layers.

Creation supports test fixtures and ordinary assets:

```json
{"action":"create","asset":"/Game/__UAssetAgentTests/ABP_Test","kind":"animation","parent_class":"/Script/Engine.AnimInstance","template":true,"operations":[],"dry_run":true,"response_mode":"summary"}
```

Use `skeleton:"/Game/.../Skeleton.Skeleton"` for a concrete AnimBP, or
`template:true` for a skeleton-independent template. Creating new anim nodes is
not exposed; the animation node ops edit existing nodes.

## Widget Blueprints (protocol 2)

Inspection returns `kind:"widget"`, `parent_class`, graphs and `widget_tree`.
Each widget has `name`, `class`, `parent` (empty for the root), zero-based `index`,
`is_variable` and, in full mode, editable `properties`. Panel slots contain
`class` and full-mode `properties`. `bindings` describes property bindings;
`animations` lists names, start/end times and lengths in seconds. Event nodes
include component-bound events with `widget` and `delegate`. Graph mode omits
the tree; summary omits widget/slot defaults and all node/pin lists.

```json
{"op":"add_widget","id":"entry4","class":"/Script/UMG.Overlay","name":"Overlay_Chainshot","parent":"AmmoEntries","index":4,"slot":{"Padding":"(Left=4,Top=0,Right=4,Bottom=0)"},"is_variable":true}
{"op":"add_widget","id":"button","class":"/Script/UMG.Button","name":"Btn_EnemyShip","parent":"entry4"}
{"op":"set_widget_property","widget":"button","property":"Visibility","value":"Visible"}
{"op":"set_widget_property","widget":"Label","property":"Text","value":"Chainshot"}
{"op":"set_slot_property","widget":"entry4","property":"Padding","value":"(Left=8,Top=0,Right=8,Bottom=0)"}
{"op":"move_widget","widget":"entry4","parent":"AmmoEntries","index":5,"slot":{"HorizontalAlignment":"HAlign_Fill"}}
{"op":"rename_widget","widget":"Label","name":"Label_Chainshot"}
{"op":"remove_widget","widget":"UnusedEntry"}
{"op":"bind_widget_event","widget":"button","event":"OnClicked","id":"clicked","graph":"EventGraph","x":0,"y":200}
{"op":"connect","from":{"node":"clicked","pin":"then"},"to":{"node":"callQuickComm","pin":"execute"}}
{"op":"reparent","parent_class":"/Script/UMG.UserWidget"}
```

- Widget selectors accept names or `add_widget` aliases from the same batch.
  Responses contain `widget_ids` mapping aliases to final names and `node_ids`
  for graph aliases, including bound event nodes.
- Omit `parent` (or use empty string) to create the root of an empty tree.
  Panel parents include CanvasPanel, Overlay, HorizontalBox, VerticalBox, GridPanel,
  ScrollBox, SizeBox and Border. Single-child panels must have room. Children can
  be native widgets or generated UserWidget classes. Recursive nesting is invalid.
- Index is zero-based; omission appends. Move uses the index in the resulting
  list; moving the root or creating a cycle is rejected. Moving between parents
  preserves editable slot values only if the slot classes match. Supply `slot`
  overrides for a different panel type. Slot values must be text strings.
- `set_widget_property`/`set_slot_property` validate editable reflected fields
  and Unreal text before assignment; dot paths traverse structs (e.g. `Font.Size`).
  Tree ownership fields and `bIsVariable` cannot be changed through property ops.
  Copy the desired editable slot values from full inspection to match an existing
  entry's layout. Add entries 4 then 5 in that order to keep their final indices.
- Remove deletes the local subtree. Rename/removal fails clearly when graph
  references, bound events, property bindings, animations, desired focus, explicit
  navigation or inherited members prevent a safe change. Remove those references
  first. The conservative property-path/navigation checks may reject unrelated
  bindings; this version does not rewrite binding/animation/navigation assets.
  Inherited widget trees and named-slot tree editing are not supported.
- `bind_widget_event` requires `is_variable:true` and a BlueprintAssignable
  multicast delegate. It finds the existing event or creates a component-bound
  event, returning its GUID under `id`; wire it using v1 `connect` and `add_node`
  call operations. An existing binding in a different graph is an error.
- V1 event-graph ops support Construct/Destruct/Tick overrides. Struct pin text,
  including `(TagName="PP.GamePhase.PostRound")`, is passed through the K2 schema
  validation used by `set_pin_default`. Tags must be registered in the project.
- Reparent accepts UUserWidget native/generated subclasses and rejects other
  families. Structural widget edits regenerate the skeleton and compile the full
  widget class before saving, preserving tree changes in the generated class.

```json
{"action":"create","asset":"/Game/__UAssetAgentTests/W_Test","kind":"widget","parent_class":"/Script/UMG.UserWidget","operations":[{"op":"add_widget","id":"root","name":"Root","class":"/Script/UMG.Overlay"}],"dry_run":true,"response_mode":"summary"}
```

## Blueprint Function Libraries

Use `kind: "function_library"` with `blueprint_create`. The parent defaults to
`/Script/Engine.BlueprintFunctionLibrary`. Library graphs can contain static
functions and local graph logic. The supported operations are `add_function`,
`edit_function`, `delete_function`, `add_node` (call, branch, sequence and reroute), `retarget_call`,
`connect`, `disconnect`, `set_pin_default`, `move_node` and `delete_node`.

```json
{
  "asset": "/Game/Utilities/BFL_Ship",
  "kind": "function_library",
  "dry_run": true,
  "response_mode": "summary",
  "operations": [
    {"op":"add_function","name":"EchoCount","pure":true,"entry_id":"entry","result_id":"result",
     "inputs":[{"name":"Count","type":{"category":"int"}}],
     "outputs":[{"name":"Value","type":{"category":"int"}}]},
    {"op":"connect","graph":"EchoCount","from":{"node":"entry","pin":"Count"},"to":{"node":"result","pin":"Value"}}
  ]
}
```

`pure` defaults to false on creation. Pure functions still use execution pins
inside their own graph, while their call nodes expose data pins only. Inspect a
saved library in `summary` mode for its revision, generated class path and
reflected function signatures, which can include Unreal's generated
`__WorldContext` parameter. Use `graph` mode for one function body. Pass
the generated class path (for example `/Game/Utilities/BFL_Ship.BFL_Ship_C`) to
`blueprint_functions` or to the `class` field of an `add_node` call operation.

```json
{"op":"edit_function","name":"EchoCount","inputs":[
  {"name":"Count","type":{"category":"int"}},
  {"name":"Extra","type":{"category":"int"}}
]}
```

`edit_function` accepts any of `inputs`, `outputs` and `pure`. Each supplied
parameter list replaces that side of the signature, and omitted fields retain
their values. Disconnect changed parameters inside the function before
replacing them. An empty list removes that side's user parameters. Optional
`entry_id` and `result_id` aliases identify the entry and a single return node
in the same batch. Use `delete_function` with the function's `name` to remove it.

An apply batch that changes an existing library function signature or deletes
a function reports `affected_callers`. It finds call nodes in Blueprint assets
and level scripts by following on-disk package references. Each affected caller
includes its package, Blueprint object path, function names, compatibility
result and compiler diagnostics. The commandlet compiles callers in memory
and saves only the library. A failed caller compile, a referenced deletion, or
a removed, retyped or purity-changing signature used by an external caller
blocks the save. An additive signature change can proceed when all affected
callers compile. Run these checks through the normal revision-guarded dry run
and repeat the same batch to save.

## Master materials (protocol 40)

Use `blueprint_material_create` for a new material and `blueprint_material_apply` to edit a saved one. Preview first. Both compile the default SM5 permutation and report `shader_errors`, `pixel_instructions`, `vertex_instructions` and `samplers`. A material that fails to compile is never saved.

```json
{
  "action": "material_create",
  "asset": "/Game/Cast/M_Captain",
  "skeletal_mesh": true,
  "nodes": [
    {"id":"Albedo","type":"texture","texture":"/Game/Cast/T_Captain_BaseColor"},
    {"id":"Normal","type":"texture","texture":"/Game/Cast/T_Captain_Normal"},
    {"id":"ORM","type":"texture","texture":"/Game/Cast/T_Captain_ORM"},
    {"id":"Tint","type":"vector","value":[1,0.8,0.5,1]},
    {"id":"Color","type":"multiply","a":"Albedo","b":"Tint"},
    {"id":"UseTint","type":"static_switch","value":true,"a":"Color","b":"Albedo"}
  ],
  "outputs": {
    "base_color":"UseTint", "normal":"Normal", "ambient_occlusion":"ORM.r",
    "roughness":"ORM.g", "metallic":"ORM.b"
  }
}
```

List 1–256 nodes in dependency order. Each `id` must be a unique identifier and becomes the object name `Node_<id>`. Parameter nodes use `id` as the parameter name unless given a unique `name`.

A link is `"Id"`, `"Id.r"` for a channel or `{"node":"Id","output_index":1}`. Custom outputs use `{"node":"Id","output":"Name"}`. Vectors and textures give RGB by default. Fields marked with * also accept a number.

| Node type | Fields |
|---|---|
| `scalar`, `vector` | `value`: a number, or linear RGBA |
| `constant` | `value`: a number or a list of 2–4 numbers |
| `texture` | Parameter with `texture`, optional `uv` link. Unreal selects the sampler unless `sampler_type` is set. |
| `texture_sample` | As above without a parameter, or with a `texture_object` link |
| `texture_object`, `texture_object_parameter` | `texture` |
| `static_switch` | Boolean `value`, true link `a`, false link `b` |
| `add`, `subtract`, `multiply`, `divide`, `min`, `max` | `a`*, `b`* |
| `append`, `distance` | Links `a`, `b` |
| `lerp` | `a`*, `b`*, `alpha`* |
| `one_minus`, `saturate`, `normalize` | Link `input` |
| `component_mask` | Link `input`, `channels` such as `"rg"` |
| `texture_coordinate` | Optional tiling through `properties` |
| `world_position`, `camera_position`, `vertex_normal` | None |
| `custom` | HLSL `code`, `output_type`, `inputs` as a map of names to links, optional `outputs` and `description` |
| `expression` | `class` of any other engine expression, `inputs` by pin name, `properties` as Unreal text |

Every node also accepts `properties`, a map of property names to Unreal text, and `x` and `y` for its position.

Material settings are `domain` (`surface`, `ui`, `post_process`, `deferred_decal`, `light_function`, `volume`), `blend_mode`, `translucency_lighting`, `two_sided`, `skeletal_mesh` and `use_material_attributes`. For a UI material set `domain:"ui"` and `skeletal_mesh:false`. A translucent surface accepts normal, roughness and the other lit outputs with `translucency_lighting:"surface_per_pixel_lighting"`. An output that the domain and blend mode ignore is rejected.

### Editing a master material

Call `blueprint_material_inspect` first. It returns the revision, settings and usage flags, plus every node with its class, position, inputs, values, sampler type and source, Custom code and remaining `properties`. Use the returned object names as node ids.

```json
{
  "action":"material_apply",
  "asset":"/Game/Maps/M_Island",
  "expected_revision":"<revision>",
  "dry_run":true,
  "operations":[
    {"op":"add_node","id":"Mask","type":"texture_sample","texture":"/Game/Maps/T_TrailMask"},
    {"op":"add_node","id":"Trail","type":"constant","value":[0.3,0.2,0.1]},
    {"op":"add_node","id":"Blend","type":"lerp","a":"MaterialExpressionMultiply_4","b":"Trail","alpha":"Mask.r"},
    {"op":"connect_output","output":"base_color","from":"Blend"}
  ]
}
```

| Operation | Fields |
|---|---|
| `add_node` | The node fields above |
| `set_node` | `node` and the fields to change |
| `connect`, `disconnect` | `node`, `input`, and `from` for `connect` |
| `connect_output`, `disconnect_output` | `output`, and `from` for `connect_output` |
| `delete_node` | `node`. Its connections are removed. |
| `clear_graph` | None. Removes every node before a rebuild. |
| `set_material` | Any of the material settings above |

Operations run in order. A cycle, unknown field, unknown pin or shader error stops the whole request.

## Material instances (protocol 3)

`blueprint_material_inspect` takes a saved Material Instance Constant package
under `/Game` or an enabled project plugin. It returns the parent object path, revision and effective scalar,
vector, texture and static-switch values, each marked if overridden locally.
Use `blueprint_material_apply` with that revision. The default is a dry run.

```json
{
  "action":"material_apply",
  "asset":"/Game/Ocean/MI_Water",
  "expected_revision":"<revision>",
  "dry_run":true,
  "operations":[
    {"op":"set_parent","parent":"/Game/Ocean/M_Water.M_Water"},
    {"op":"set_parameter","name":"Speed","type":"scalar","value":0.6},
    {"op":"set_parameter","name":"Tint","type":"vector","value":[0.1,0.2,0.4,1.0]},
    {"op":"set_parameter","name":"Normal","type":"texture","value":"/Game/Ocean/T_Normal.T_Normal"},
    {"op":"set_parameter","name":"Use Foam","type":"static_switch","value":true},
    {"op":"clear_parameter","name":"Depth","type":"scalar"}
  ]
}
```

The selector defaults to `association: "global"`. For a material layer or
blend, copy its `association` and zero-based `index` from inspection. Clearing
one parameter restores its inherited value. Parent changes validate the
inheritance chain. Apply validates the finished material using a synchronous
SM5 shader compile and reports diagnostics in `shader_errors`. A successful
save backs up the previous asset under `Saved/UAssetAgent/Backups`.

## Placed actors (protocol 4)

Use `blueprint_level_inspect` with the map's package path. The optional `search`
matches actor names, labels, class paths and GUIDs. Each actor includes its
package, transform, tags, edited instance properties and referenced assets.
The revision covers the map and its external actor files. Inspect individual
streamed sublevel assets with their own package paths.

```json
{"action":"level_inspect","asset":"/Game/Maps/Harbor","search":"Ocean"}
```

Use `blueprint_level_apply` with the returned revision. Actor selectors accept
a GUID, exact object name, or unique label. Use a GUID to resolve ambiguity.
Property values use Unreal property text and dot paths traverse struct fields.
Transforms specify location in centimeters, rotation in pitch/yaw/roll
degrees and scale as three numbers each.

```json
{
  "action":"level_apply",
  "asset":"/Game/Maps/Harbor",
  "expected_revision":"<40-character SHA-1>",
  "dry_run":true,
  "operations":[
    {"op":"replace_actor_class","actor":"BP_Ocean_Time_0","class":"/Game/Ocean/BP_Ocean_Time.BP_Ocean_Time_C"},
    {"op":"set_actor_property","actor":"BuoyancySolver","property":"BuoyancyDataset","value":"/Game/Ocean/DA_Buoyancy.DA_Buoyancy"},
    {"op":"set_actor_transform","actor":"BP_Waterline_Ocean_Gen_4","location":[100,200,1750],"rerun_construction":["BuoyancySolver"]},
    {"op":"spawn_actor","class":"/Script/Engine.TargetPoint","name":"DockTarget","transform":{"location":[100,200,300],"rotation":[0,90,0],"scale":[1,1,1]}},
    {"op":"set_tags","actor":"DockTarget","tags":["Dock","Spawn"]},
    {"op":"delete_actor","actor":"OldTarget"}
  ]
}
```

Replacement keeps the actor name, GUID, transform, tags and same-type
editable property overrides. The result identifies copied and skipped overrides.
`set_actor_transform` edits a placed actor in world space. Supply at least one
of `location`, `rotation` or `scale`. Omitted fields keep their current values.
The editor move uses the existing actor and its attachment and instance data.
It runs the actor's construction script using Unreal's completed-move behavior.
Use `rerun_construction` for dependent actors. Their packages are included in
the same save, and the operation returns their GUIDs and resulting transforms.
The tool checks loaded references for incompatible actor types and compiles
the new Blueprint class and any modified level script. Dry runs are the
default. A save backs up changed existing packages under
`Saved/UAssetAgent/Backups` and reports `changed_packages` and the new revision.
World Partition actors are saved in their external actor packages. The tool
attempts disk rollback from the backups on write failure and reports any
unrestored packages in `rollback_failures`. External actor files must be
in the map's external actor directory.

### Volumes

Volumes such as `/Script/NavigationSystem.NavMeshBoundsVolume`, `/Script/Engine.TriggerVolume`, `/Script/Engine.BlockingVolume` and `/Script/Engine.PostProcessVolume` need a brush to have any effect. Add `shape` to `spawn_actor`, or use `set_volume_shape` on a placed volume. Sizes are in centimeters. The shape operation sets the actor scale to 1.

```json
{"op":"spawn_actor","class":"/Script/NavigationSystem.NavMeshBoundsVolume","name":"NavIsland01",
 "transform":{"location":[0,0,3000]},"shape":{"type":"box","size":[20000,15000,6000]}}
{"op":"set_volume_shape","actor":"NavIsland02","shape":{"type":"sphere","radius":5000}}
{"op":"set_volume_shape","actor":"Trigger_Dock","shape":{"type":"cylinder","radius":300,"height":500}}
```

`blueprint_level_inspect` returns `has_shape` and the real `bounds` of each volume. A volume without a shape has a `warning`.

### Array properties of placed actors

`edit_actor_array` changes and removes elements without sending the whole array. Every `index` refers to the array before the operation. `field` is a dot path inside a struct element. Omit it to replace the element.

```json
{"op":"edit_actor_array","actor":"GD_Palm_01","property":"Placements",
 "set":[{"index":4,"field":"Translation.Z","value":"1250"}],"remove":[7,9]}
```

### Large edits from a file (protocol 40)

`blueprint_level_apply` and `blueprint_asset_apply` take up to 1000 inline operations. For more, write the same array to a `.json` file and pass `operations_file` with its absolute path and `operations_sha256`. A file may hold 100000 operations. All of them are saved, or none.

Files must be in `<Project>/Saved/UAssetAgent/Operations`. Set other folders with `+OperationRoots=` under `[UAssetAgent]` in `Config/DefaultEngine.ini`. Import folders are refused.

The response contains `operation_counts` and totals instead of each result. `result_file` names the full response. Set `result_file:true` on an inline edit or a level query to get the same. An error includes the zero-based `operation_index`.

### Ground heights

`blueprint_level_ground` takes up to 10000 `[x, y]` points and returns for each the first `hit` from above and the `landscape` below it, with `z`, `normal`, actor and component. A tree or roof therefore never hides the ground. Set `landscape_only:true` to skip `hit`. The trace runs from `top` to `bottom`, by default 500000 to -500000 cm.

```json
{"action":"level_ground","asset":"/Game/Maps/Harbor","points":[[112800,50600],[39000,-105400]]}
```

Map queries read the saved map. With the live editor connected, `editor_has_unsaved_changes` tells you if the open map is newer.

### Navigation

`blueprint_navigation_build` builds the navigation, waits until it is finished and saves the map. The default dry run builds without saving. Add `points` and `paths` to test the result. With `require_navigation:true` nothing is saved unless all of them have navigation. `blueprint_navigation_test` runs the same test on the saved map.

```json
{"action":"navigation_build","asset":"/Game/Maps/Harbor","expected_revision":"<revision>","dry_run":false,
 "points":[[112800,50600,4238]],"paths":[{"start":[112800,50600,4238],"end":[100100,41700,4249]}],"require_navigation":true}
```

`extent` is the search distance around each point, by default `[150,150,300]`. Each path reports `reachable`, `partial` and `length_cm`. The response lists navigation data and volumes, and warns about volumes without a shape. World Partition maps cannot be built with this tool.

### Landscapes

`blueprint_landscape_inspect` returns each landscape's `resolution`, transform, height range, material, edit layers and paint layers.

`blueprint_landscape_import` writes a 16-bit grayscale PNG into one edit layer. The source must be in an import folder and match `source_sha256`, and its size must match `resolution`. A pixel value of 32768 is the height of the actor. One step is 1/128 cm times the Z scale. The dry run reports the lowest and highest point, `changed_percent` and `largest_change_cm`. The material, paint layers, other edit layers and position stay the same.

```json
{"action":"landscape_import","asset":"/Game/Maps/Harbor","expected_revision":"<revision>","layer":"Layer",
 "source":"F:/pp-blender-agentic/Harbor/Heightmap.png","source_sha256":"<64 digits>","dry_run":true}
```

Saving needs a graphics card, because Unreal merges edit layers on the GPU. The first save compiles the map's shaders and can take more than 20 minutes on a large map, so raise the client's `--timeout`. `vertices_overridden_by_other_layers` counts places where another edit layer, for example a water brush, changes the final height.

## Asset references (protocol 5)

`blueprint_references` returns the sorted package paths in `references`.
The default direction is `referencers` (incoming). Use `dependencies` for
outgoing references. Set `recursive:true` to follow the same direction through
the entire dependency graph. `include_soft` defaults to true. With
`include_soft:false`, every traversed edge must be a hard package reference.

`blueprint_find_path` searches packages recursively under `folder` (default
`/Game`) for direct references to `path_prefix`. The prefix matches complete
path segments. It can identify one package or a folder subtree. `matches`
lists each matching package and the matched target `references`. Map matches
can include external actors and report their physical package paths in
`source_packages`.

```json
{"action":"references","asset":"/Game/Ocean/BP_Ocean_Time","direction":"referencers","recursive":true,"include_soft":false}
{"action":"find_path","path_prefix":"/Game/Ocean/","folder":"/Game/Maps"}
```

Both actions use Asset Registry package metadata, including dependencies
recorded in saved maps. They can report references to missing packages when
those paths are present in the registry. Paths assembled at runtime or stored
only in arbitrary text are outside package metadata.

## Scoped reference replacement (protocol 6)

`blueprint_replace_references` rewrites hard and soft references to one
project content asset in the referring packages selected by `scope`. Each entry
selects a package or folder subtree. The source and destination assets are
retained. The operation also maps generated Blueprint classes and class
defaults, retargets same-name external members and call nodes, and refreshes
and compiles the referring Blueprints. Existing graph links must remain
compatible. Incompatible or missing members abort the edit.

```json
{
  "action":"replace_references",
  "from":"/Game/Ocean60/BP_Ocean",
  "to":"/Game/Ocean62/BP_Ocean",
  "scope":["/Game/Ships/BP_Galleon","/Game/Ships/Shared"],
  "exclude_maps":true,
  "dry_run":true
}
```

The default dry run provides a report in `packages` with each package's
replacement count and its Blueprint compile diagnostics. To save, supply
the entire returned `revisions` map as `expected_revisions` and set
`dry_run:false`. Every candidate must validate and compile before the tool
backs up and saves changed packages. It reports `backups` and
`changed_packages`, and attempts rollback from the backups on a write
failure. Any unrestored files are listed in `rollback_failures`.

Maps and their external packages are excluded by default and reported in
`excluded_maps`. Set `exclude_maps:false` to include serialized asset
references in them. Use `level_apply` to change a placed actor's class.

## Asset maintenance (protocol 2)

These are independent actions, not `apply` operations. They default to
`dry_run:true` and require an explicit `dry_run:false` for disk changes.

```json
{"action":"delete_asset","asset":"/Game/Unused/BP_Test","dry_run":true,"force":false}
{"action":"delete_asset","asset":"/Game/Unused/BP_Test","expected_revision":"<40-character SHA-1>","dry_run":false,"force":false}
{"action":"fixup_redirectors","path":"/Game/Example","dry_run":true}
{"action":"fixup_redirectors","path":"/Game/Example","expected_revisions":{"/Game/Example/OldName":"<SHA-1>","/Game/Example/ReferencingBP":"<SHA-1>"},"dry_run":false}
```

Deletion returns `revision` and registry `referencers`; reference conflicts fail
with that information intact. `force:false` rejects referencers; `force:true`
explicitly permits leaving broken references and does not rewrite other assets.
An optional `expected_revision` checks stale requests. The real delete backs up
the package and returns `deleted:true`, `saved:true` and `backups`. Blueprint
deletion does not compile the deleted asset (nothing is saved), allowing cleanup
of broken assets. Registry checks cannot find names embedded in arbitrary text,
code/configuration or unregistered external files.

Fixup scans redirectors recursively, resolves chains and discovers referencers
across all registered content. It loads referencing packages (resolving hard
references), rewrites serialized soft paths, and compiles every affected Blueprint
before saving any package. Dry runs return `redirectors`, `packages_to_save` and
`revisions`; send the entire revision map back as `expected_revisions` to reject
stale or changed plans. The real run backs up **all** affected packages first,
saves referencers, rescans dependencies and deletes redirectors only when no
external referencers remain. Returns `saved_assets`, `deleted_redirectors`,
`backups`, `saved` and `save_attempted` as work proceeds.

Both actions require writable, single-asset `.uasset` packages under `/Game` or enabled project plugins.
Maps, split packages and referencers outside project content are rejected. Fixup fails
before saving for missing/cyclic/unknown targets or referencer compile errors.
If an outside-folder redirector refers to a selected redirector, select a common
ancestor folder. Fixup does not rewrite source code/configuration, collection
files, or arbitrary strings. A filesystem error or unresolved dependency detected
after saves can leave a **partial multi-package result**; use `saved_assets` and
`backups` to inspect/recover. No automatic rollback is promised for disk failures.

### Repairing an existing Blueprint

Set `repair: true` on `apply` to edit a Blueprint with compile errors. Inspect `initial_compile_ok` and `initial_diagnostics` for its starting state. A missing parent requires `reparent` as the first operation. The final compile, revision checks and backup requirements still apply.

### Reflected properties on non-Blueprint assets

Use `blueprint_asset_inspect`, `blueprint_asset_apply` and `blueprint_asset_create` through MCP, or send the corresponding JSON actions through the CLI. Inspection returns the class, SHA-1 revision and editable property names with their Unreal text values and C++ types. Dot paths traverse structs. Array indices are zero-based and each operation sees the result of the preceding operation.

```json
{"action":"asset_create","asset":"/Game/Labels/TestLabel","class":"/Script/Engine.PrimaryAssetLabel","properties":{"Rules.Priority":"2","bIsRuntimeLabel":"True"},"dry_run":true}
{"action":"asset_inspect","asset":"/Game/Labels/TestLabel"}
{"action":"asset_apply","asset":"/Game/Labels/TestLabel","expected_revision":"<SHA-1 from inspect>","operations":[
  {"op":"set_property","property":"Rules.Priority","value":"3"},
  {"op":"array_add","property":"ExplicitAssets","value":"/Game/Items/ItemA.ItemA"},
  {"op":"array_set","property":"ExplicitAssets","index":0,"value":"/Game/Items/ItemB.ItemB"},
  {"op":"array_remove","property":"ExplicitAssets","index":0}
],"dry_run":true}
```

Both write actions preview by default. Repeat with `dry_run:false` to persist. Updates require a single writable package and return a backup under `backups`. Creation requires a new package path and a concrete data asset class (including a generated data asset class) or a matching editor factory that can create its asset unattended. Creation accepts an optional array of operations following the initial properties. Supply values as Unreal text strings. Use the Blueprint and level tools for graph and map edits.

### Lyra experience Blueprints

Use `blueprint_inspect` on a Blueprint derived from `/Script/LyraGame.LyraExperienceDefinition`. The const Blueprint reports `kind: "experience"`. Full inspection returns `defaults` for `DefaultPawnData`, `GameFeaturesToEnable` and `ActionSets`. The ordered `default_subobjects.Actions` slot shows the array length, indexed paths, concrete classes and editable properties of locally owned Game Feature Actions.

Use `blueprint_apply` with the inspected revision. Use `set_default` for ordinary class defaults and the subobject operations below for `Actions`. Operations run in request order. For example, on an experience with one existing action, this batch appends a second action, configures it and moves it to the front.

```json
{"action":"apply","asset":"/Game/System/Experiences/B_LyraDefaultExperience","expected_revision":"<SHA-1 from inspect>","dry_run":true,"operations":[
  {"op":"set_default","property":"GameFeaturesToEnable","value":"(\"ShooterCore\")"},
  {"op":"create_subobject","property":"Actions","class":"/Script/LyraGame.GameFeatureAction_SplitscreenConfig"},
  {"op":"set_subobject_property","target":"Actions[1]","property":"bDisableSplitscreen","value":"False"},
  {"op":"move_subobject","property":"Actions","index":1,"to_index":0}
]}
```

Experience edits preview by default. Repeat a successful preview with `dry_run: false` to validate, back up and save the package.

### Owned instanced subobjects

Use these operations with `asset_create`, `asset_apply`, or normal and Lyra experience Blueprint `create` and `apply`. `asset_inspect` returns `subobjects`, and full Blueprint inspection returns `blueprint.default_subobjects`. Each slot reports the accepted class, whether it is an array, and its populated items. Each item reports its reflected path, class, object path, and owner. `owned: true` means the object has the slot's containing object as its Unreal outer. Owned items also expose their editable properties. Use paths such as `GEComponents[0]` or `Fragments[1].Child` as selectors. Array indices are zero-based.

| Operation | Fields and behavior |
|---|---|
| `create_subobject` | `property`, `class`, optional `owner`. Creates a concrete inline class under the selected owner. Fills an empty instanced object property or appends to an instanced object array. |
| `clone_subobject` | `property`, `source: {path, asset?}`, optional `owner`. Duplicates an owned object from the current target or from a saved project content asset. A Blueprint source resolves to its class defaults. The duplicate belongs to the destination owner and includes the source object's owned children. |
| `move_subobject` | `property`, `index`, `to_index`, optional `owner`. Moves an instanced array entry to its final index, preserving the relative order of other entries. |
| `remove_subobject` | `property`, `index`, optional `owner`. Removes the array entry and shifts subsequent indices down by one. |
| `set_subobject_property` | `target`, `property`, `value`. Updates an editable property on an owned object. `property` may traverse structs, and `value` uses Unreal text format. |

`owner` defaults to the asset or Blueprint class default object. Slots must be editable reflected instanced object fields. Blueprint batches apply these operations in order after graph changes and ordinary class defaults, then compile again. Batches with these operations preview by default. Existing packages require `expected_revision` and receive the usual backup on save. The edited asset or Blueprint defaults must pass native data validation. Its messages appear in `validation_diagnostics`.

For a Gameplay Effect Blueprint, use a registered project tag and a `GameplayEffect` parent. This example adds a five-second effect and a target tag component.

```json
{"action":"create","asset":"/Game/Abilities/GE_LegSlow","parent_class":"/Script/GameplayAbilities.GameplayEffect","operations":[
  {"op":"set_default","property":"DurationPolicy","value":"HasDuration"},
  {"op":"set_default","property":"DurationMagnitude","value":"(ScalableFloatMagnitude=(Value=5.0))"},
  {"op":"create_subobject","property":"GEComponents","class":"/Script/GameplayAbilities.TargetTagsGameplayEffectComponent"},
  {"op":"set_subobject_property","target":"GEComponents[0]","property":"InheritableGrantedTagsContainer.Added","value":"(GameplayTags=((TagName=\"PP.Status.LegSlowed\")))"}
],"dry_run":true}
```

To reuse a Lyra fragment in another item-definition Blueprint, add an operation such as `{"op":"clone_subobject","property":"Fragments","source":{"asset":"/Game/Items/ID_Source","path":"Fragments[0]"}}`. Inspect the saved destination to verify its fragment's owner and property values.

### Blueprint diff

Call `blueprint_diff` with `a` and `b`. Either may be a project content package or an absolute .uasset file under this project's Saved/UAssetAgent/Backups directory. Optional `normalize_paths` maps folder prefixes such as `{"/Game/Older/":"/Game/Newer/"}`. The response contains `identical` and ordered changes with a path, change kind, and before/after values. K2 node paths contain their GUID.

Control Rig comparisons also include the RigVM model and hierarchy. Changes under `blueprint.rig_graphs` identify graphs by model path, nodes by name and pins by path. Links are compared by their endpoints. Changes under `blueprint.hierarchy` use the element type and name (for example, `Bone:root`) and include initial local transforms.

### Typed async nodes and multicast delegates

Use these node kinds inside a Blueprint `create` or `apply` batch.

| `add_node` kind | Fields and behavior |
|---|---|
| `async` | `class`, `function`, optional `node_class`. Spawns the registered async Blueprint node for a static factory. Specify the node class when multiple actions match. Inspect the actual pins and wire the async outputs with `connect`. |
| `gameplay_message_listener` | `channel`, `payload_type`. Spawns the Gameplay Message Router listener in an event graph. The channel must be a registered gameplay tag and the payload must be a Blueprint-visible struct path matching the sender's payload. The node exposes `OnMessageReceived`, `ActualChannel`, the typed `Payload` and `AsyncTaskProxy` (shown as Async Action in the editor). Set `MatchType` with `set_pin_default` if you need partial matching. |
| `create_delegate` | Creates a callback reference. Connect `self` when the callback is on another object and wire `OutputDelegate` to a binding node so Unreal can determine its signature. Then send `set_delegate_function` with `node` and the name of an existing `function` or custom event. |
| `bind_delegate`, `unbind_delegate` | `delegate`, optional `class` (defaults to `self`). Bind or unbind an individual callback on a Blueprint-assignable multicast delegate. Connect the callback, execution and target pins. Unreal checks the callback signature during compilation. |

```json
{"op":"add_node","kind":"gameplay_message_listener","id":"listen",
 "channel":"PP.Player.QuickComm","payload_type":"/Game/Messages/ST_QuickComm.ST_QuickComm"}
```

Enable Gameplay Message Router in the project to use its listener. To pair a widget's `Construct` and `Destruct` events, store the listener's `AsyncTaskProxy` output in a variable of type `/Script/GameplayMessageRuntime.AsyncAction_ListenForGameplayMessage`. Use the listener's `then` pin to set the variable, route `OnMessageReceived` to your callback, and call `/Script/Engine.CancellableAsyncAction.Cancel` on the stored proxy from `Destruct` if it is valid. Clear the variable after canceling. This lets the widget subscribe again when it is reopened. Exact pin names and types are returned by full or graph inspection.

### Blueprint graph authoring

Use these operations inside a Blueprint `create` or `apply` batch.

| Operation | Fields and behavior |
|---|---|
| `rename_variable` | `name`, `new_name`. Renames a locally declared member and its graph references while preserving its member GUID and RepNotify function. External variable references must identify the member by GUID. |
| `set_variable_replication` | `name` and at least one of `replicated`, `condition` (such as `COND_OwnerOnly`), or `rep_notify` (existing function name or empty string). |
| `add_component` | `name`, concrete component `class`, optional `parent` scene component name or ID. An unattached scene component uses the existing scene root if available. |
| `remove_component` | `component` name or ID. Removes a locally authored component, promotes its children and checks for references or inherited overrides. |
| `implement_interface` | `interface` is a native or generated interface class path. Create a Blueprint interface with `kind:"interface"` and declare methods with `add_function`. |
| `add_macro` | `name`, optional `inputs` and `outputs` using function parameter descriptors (including `{"category":"exec"}`). Use `entry_id` and `result_id` aliases to wire its tunnel nodes in the named graph. Use `kind:"macro_library"` to create a reusable library. |

Additional `add_node` kinds use the existing `graph` and `id` selectors.

```json
{"op":"add_node","kind":"cast","id":"pawn","class":"/Script/Engine.Pawn"}
{"op":"add_node","kind":"make_struct","id":"make","struct":"/Script/Engine.WalkableSlopeOverride"}
{"op":"add_node","kind":"break_struct","id":"break","struct":"/Script/Engine.WalkableSlopeOverride"}
{"op":"add_node","kind":"select","id":"choose","index_type":{"category":"bool"}}
{"op":"add_node","kind":"foreach","id":"each"}
{"op":"add_node","kind":"macro","id":"expand","macro":"Pass","library":"/Game/Macros/BPM_Utils.BPM_Utils"}
{"op":"add_node","kind":"timeline","id":"clock","name":"Progress","length":2,"loop":false,"autoplay":false,"float_tracks":[{"name":"Alpha","keys":[{"time":0,"value":0},{"time":2,"value":1}]}]}
```

Select accepts a bool, byte, int or enum index type. Connect ForEach's array pin to a typed array. A macro reference defaults to the current Blueprint. Timelines run in Actor event graphs. Inspect returns the timeline settings, float tracks and keys. For structs with native make or break functions, use a call node for that function.
