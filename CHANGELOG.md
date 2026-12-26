# Changelog

## 2.7.0 (protocol 40)

- Edit saved master materials: add, change, connect and delete nodes, set material settings or rebuild the graph. Inspection returns all node values including sampler settings and Custom code. Failed shaders are never saved. Results include instruction and sampler counts.
- Create UI, translucent, masked and other material domains with constants, coordinates, more math, Custom HLSL and any engine expression.
- Give volumes a box, sphere or cylinder shape. Level inspection reports real bounds and warns about empty volumes.
- Read ground heights and normals below x/y points of a map.
- Add slot groups and slots to a skeleton.
- Import fonts and edit composite Fonts.
- Import many meshes, textures, animations and fonts in a background run that can be cancelled and continued.
- Run up to 100000 level or asset operations from a file. Edit single elements of an actor's array property.
- Build and test navigation.
- Inspect landscapes and import 16-bit heightmaps into an edit layer.
- Fixed actor and pin selectors for names of 22 letters, which were mistaken for a GUID.

## 2.6.0 (protocol 39)

- Create animation layer interfaces, implement them, add self layers and link layers in an AnimGraph.
- Render Sequencer previews and PIE frames with materials, lighting, optional collision outlines and Motion JPEG video. Captures list materials that failed to compile. Add static mesh props and a free view to sequences.
- Play montages on a character with live Motion Warping targets and report the remaining distance and angle. Set warp modifier options such as `bIgnoreZAxis` on the notify.
- Test props with their real mesh or Blueprint collision in PIE. Report body contacts, gaps, velocities and bones. Set animation variables, link layers and use a project map or Character Blueprint.
- Choose a take from a multi-take FBX. The import lists the available takes.
- Lock hands and feet to a moving actor, bone or socket with `follow`. Add and remove static mesh sockets.
- Place pole controls when switching to IK, and key visemes on facial Control Rig controls with `face_keys`.

## 2.5.0 (protocol 38)

- Added the design delivery directory to default import roots. Added optional skeletal morph targets and animation-only FBX import on an existing skeleton.
- Enabled ordinary const Blueprints including notify and equipment definitions. Inspect function locals and const flags, edit local variables and compare changes with backups.
- Added isolated animation drafts with undo and revision-checked commit, channel and range edits, actor-space sampling, IK, contact diagnostics and inline PNGs.
- Added clip filtering, masked blending, extraction, retargeting, root edits, facial curves, montage segments and notify editing. Author Blend Spaces, Aim Offsets, AnimGraph players, pose caches, slots, states and transition rules.
- Key Control Rig transforms in world or component space and match limb poses across IK and FK switches with `match`.
- Preview Sequencer camera cuts and temporary edits as diagnostic frames. Run fixed-step playback and sphere physics in disposable PIE sessions. See the [protocol](docs/protocol.md#motion-editing) for limits and examples.

## 2.4.0 (protocol 37)

- Import UI PNGs with sRGB, preserved alpha, the UI texture group and virtual texture streaming disabled. Set `mipmaps: true` for downscaled HUD images. Import and inspection report the texture group, virtual texture streaming and mipmap settings.

## 2.3.0 (protocol 37)

- Generate or replace lower LODs on saved static and skeletal meshes using LOD 0 as the source. Preview triangle counts and screen sizes, protect imported levels, and verify saved meshes in a fresh Unreal process.

## 2.2.1 (protocol 37)

- Add Retarget Pose From Mesh to animation pose graphs with an IK Retargeter asset. Use Attached Parent defaults to true.

## 2.2.0 (protocol 37)

- Import a skinned FBX on Win64, reuse a compatible skeleton or generate one, and optionally generate a physics asset.
- Build and inspect master materials with parameter nodes, texture channels, math, static switches and SM5 shader validation.
- Assign materials by name or index on saved skeletal meshes and preserve assignments by name on replacement.

## Unreleased — protocol 35

- Opt in to live Blueprint and component inspection, creation and editing on Win64.
  The editor rejects dirty targets and stale revisions, publishes only successfully
  staged packages and reloads loaded Blueprints. Previews run in isolation.

## Protocol 34

- Import authored FBX LodGroups by group name with `lods: "from_file"` and
  optional `lod_screen_sizes`. Import and inspection report triangle counts
  and screen sizes for every LOD in `lod_details`.

## Protocol 33

- Import FBX static meshes and PNG textures on Win64 with source folder checks,
  optional SHA-256 verification, preview measurements and revision-checked replacement.
- Inspect mesh bounds, geometry, collision, material slots and texture settings.
  Bind a material by slot name or index with `set_material_slot`.
- Stage all meshes from one file together and roll back failed publication.

## 2.0.0 — protocol 2

- Edit Animation and Widget Blueprints through the existing revision, dry-run,
  compile, backup and response-mode flow. Normal Blueprint behavior is retained.
- Inspect animation graphs/pose wiring, editable anim properties and update
  function bindings; inspect widget trees, slots, bindings and animation lengths.
- Reparent specialized Blueprints; retarget duplicate AnimBP variables to matching
  inherited properties; delete ordinary function graphs; edit anim node functions
  and properties and inherited class defaults.
- Add/remove/move/rename widgets, set widget/slot properties and bind delegate
  event nodes. Referenced widget rename/removal fails explicitly.
- Add headless `delete_asset` and `fixup_redirectors` actions with dry runs,
  referencer checks and backups. Fixup rejects broken destinations and verifies
  references before deleting redirectors. Disk errors may leave partial fixups.
- Add specialized Blueprint creation for disposable fixtures and native/runtime
  regression suites. No third-party dependencies; use UE editor/runtime modules.
- Extend the optional header checker with an import-library link check to detect
  calls to non-exported engine methods.

Project-specific asset migrations are separate requests. See README for build
and runtime validation steps and docs/protocol.md for operation limits.
