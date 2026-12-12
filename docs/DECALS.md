# Decals

Clustered PBR decals: grime, stains, signage and paint projected onto whatever surfaces
a box touches. A `DecalComponent` points at a `.decal` asset; the renderer bins visible decals
into the light clusters and applies them in the model fragment shader before lighting.

## Renderer

### Per frame

`DecalSystem` (`src/SceneRender/DecalSystem.*`), owned by `main.cpp` and handed to `SceneRenderer`
through `SceneRenderInputs::decals`. For each view that runs the cluster cull (the Scene and Game
views; previews have no froxels and get no decals), `RenderScene`:

1. calls `Prepare`: walks the active `DecalComponent`s (plus `PushRuntime()` decals), builds each
   box as `world transform x seeded variation x Size`, frustum-culls it, drops it past Project
   Settings > Quality `decalMaxDistance` (60 m; it fades out over the last fifth), and skips it
   until its textures are resident. Past `Decals::MAX_VISIBLE` (4096) the nearest stay. The set is
   sorted on (SortOrder, entity, seed) with a stable sort, so the order is the same every frame,
   and uploaded: 128-byte `GpuDecal`s to SSBO 11, world-space boxes to SSBO 12;
2. dispatches `ClusterDecalCull.comp.glsl` from `ClusterGrid::Cull`, right after the light cull and
   over the same froxel AABBs. Per cluster it rejects on the box's view-space AABB, then on the
   box's own three axes (a conservative 6-axis SAT). It runs as two passes of one program: pass 0
   moves each box into view space once, pass 1 gives each cluster a workgroup that marks its hits in
   a shared bitmask and writes them, in sort order, into the cluster's own fixed block of the index
   list (SSBO 14, `Decals::MAX_PER_CLUSTER` = 256 entries per cluster, so the list can't fill).
   Past 256 hits a cluster keeps the top-most (the end of the sort order). Ranges go to SSBO 13.
   `ClusterGrid::DecalOverflow()` reports a clamped cluster (bit 1), read back a cull or two late
   without a stall. The view-model sub-pass re-runs the cull for its own projection, decals included;
3. binds SSBO 11 and the arrays on units 22-25 in `ApplyFrameState`, and again right after the
   FX sprites draw (they put their own arrays on 22-24).

`uDecalCount` is the view's count; 0 skips the whole decal block in one uniform branch.

### Shading

`ModelDecals.glsl`, included from `ModelFragment.glsl`. Order: material maps -> Grunge -> decals ->
lighting. The fragment walks its froxel's list bottom to top:

- **Receivers.** The decal's layer mask against the object's `uObjectLayerBit` (lighting layer),
  and Affect Static / Dynamic against `uDecalStatic` (static = `StaticTag`, or no
  rigidbody). A material can opt out with **Receive Decals** (Standard shaders).
- **Projection.** World -> box through the 3x4 `WorldToBox`; outside the unit box is skipped. The
  uv gradients come from `dFdx/dFdy(vWorldPos)` taken before the loop (implicit derivatives are
  undefined in a loop that skips per fragment) and are chain-ruled through the box, so
  `textureGrad` picks the right mip with no seams. Past the slot's `maxLod` the gradients shrink to
  stay at it, and the uv is clamped half a texel (at that mip) inside the slot rect, so neighbours
  in the page never bleed in.
- **Fades.** Angle (receiver normal against box +Z, `angleFade` cos start / end) and edge (the last
  `edgeFade` of the box on every axis, depth included).
- **Opacity.** Albedo alpha, or luminance with `lumaMask` (the colour is then the tint alone),
  inverted with `invertMask`; then weathering: fade, peel (the aux map when the emissive channel is
  off, else noise), buff (scrubbed patches) and wear (chips), all in box space so they stick; then
  height blend, which thickens the decal in the receiver's cavities (low AO) and thins it on ridges.
- **Channels.** Albedo (tinted, sun-bleached by `bleach`), normal (whiteout blend in the box's
  frame: x along u, y up the image, z out of the surface; paint relief scales it), roughness and
  metal (the decal's values, or paint's, times the surface map), AO (multiplied), emissive (masked
  by aux, UV paint only under `uDecalBlacklight`, 0 until a UV light exists).
- **Grading.** The scene's Decal Grading folds in on the CPU: Age adds to fade and bleach, Wear to
  peel, buff and chipping, unless the asset turns `weathering.sceneGrading` off.

`GpuDecal` (`DecalTypes.h`) is mirrored in `ModelDecals.glsl` and `GpuDecalBounds` in
`ClusterDecalCull.comp.glsl`; change all three together.

### Textures

`DecalTextureArrays` (`src/Renderer/DecalTextureArrays.*`): four `GL_TEXTURE_2D_ARRAY`s of 4096^2
pages, 11 mips (down to one BC block).

| Unit | Contents | Format |
|---|---|---|
| 22 | Albedo: rgb colour, a opacity | sRGB BC3 |
| 23 | Normal: tangent xy | BC5 |
| 24 | Surface: r rough, g metal, b AO, a height | BC3 |
| 25 | Aux: emissive or peel mask | BC4 |
| 21 | the material's Grunge map (not an array) | material's own |

- **Quadtree.** `DecalPageAllocator` splits pages: a 4096 slot fills a layer, 2048 a quadrant, then
  1024 and 512. A decal's maps share one rect in all four arrays. An exact free block is taken
  first, then the smallest larger one is split, then a new layer opens; four free siblings merge.
  Atlas frames are folded into `GpuDecal::Rect`, with `maxLod` stopping where a frame is still 4
  texels across.
- **Decode.** Each map goes through `Texture::DecodeFile` on one of the arrays' persistent
  worker threads (a few decodes in flight at once) with `TextureImportSettings::ForceFormat`, which resamples to the slot size and encodes
  exactly the array's BCn format, BC3 keeping its alpha block. The result is cached in
  `Library/Textures` like every other texture, so a decal decodes once per machine. Uploads happen
  on the main thread at the next `Prepare`; a decal draws from the frame after.
- **Budget and eviction.** Project Settings > Quality `decalTextureBudgetMB` (1024). The normal,
  surface and aux arrays only exist once a resident decal has that map, so an albedo-only library
  gets about 12 layers and a fully mapped one 3. Every `Request` in a frame pins its slot (the
  refcount); when nothing fits, the least recently used unpinned slot is evicted. Growing a layer
  copies the resident pages on the GPU (`glCopyImageSubData`). An edited `.decal` is re-read within
  about a second and the arrays are refilled.
- **Units.** `ShaderAsset::BuildBindings` hands material maps 1-7 and 16-20 and pins `_GrungeMap`
  to 21, so 22-25 stay the decals'. The Standard shaders use exactly those twelve.

### Grunge

`_GrungeMap`, `_GrungeStrength` (0 = off) and `_GrungeScale` (tiles per metre) in `Standard.shader`
and `StandardAdvanced.shader` (`Material::GrungeMap` etc., saved in the `.mat`). Sampled triplanar
in world space with `SampleTriplanar`, so it ignores the mesh UVs: the map multiplies the albedo,
and where it's dark it roughens the surface and darkens its AO.

### Substrate

What shows where paint is missing (`Substrate.h`): albedo, normal, roughness and AO maps, metres
per repeat, tint, strength, a roughness range (the map, or white without one, remapped to it), a
mirrored-repeat switch, a crop rect (the part of the image that repeats) and `detail` (0..2: pits
and pores derived at load from the albedo's fine luminance - its high-pass as a height - whiteout-added
to the normal map and multiplied into the AO, for sets whose own normal / AO are flat).

Presets: `.substrate` files (that same JSON) under `assets/Decals/Substrates` - `SB_Wall_Concrete`
(1.5 m, crop `[0, 0.21, 1, 0.93]` to skip the sheet's trim bands, mirrored, tint 1.6, detail 1; its
roughness PNG is solid black, so roughness 0.9 from the range), `SB_Floor_Concrete` (2 m, tint 1.35,
detail 0.6) and `SB_Dark_Wooden_Planks`. A block names one as `{"preset": "<path>"}` (or the path as a
string); keys beside it override the preset's values, and it is written back as the reference plus
only the values that differ. Inline blocks (no preset) still load. Three places carry one:

- a `.decal`'s `"substrate"` block. Every `DA_PeelingPaint_*` references `SB_Wall_Concrete`;
- a material's `"substrate"` block (top level in a `.mat`, `{path, pathGuid}` refs in a scene's
  embedded material). The dress scripts give walls `SB_Wall_Concrete`, ceilings `SB_Floor_Concrete`
  and trim `SB_Dark_Wooden_Planks`, as preset references only;
- the Decal component's **Substrate** mode: **Auto** (the receiving material's substrate, else the
  asset's - only for an asset that has one, so graffiti never reveals the wall), **Asset**,
  **Custom** (the component's own `Substrate *` fields), **Off** or **Preset** (`Substrate Preset`,
  a `.substrate` path; the dress scripts put the ceiling decals on `SB_Floor_Concrete` this way).

`DecalSystem` keeps a table of the substrates in use (SSBO 16, 80-byte `GpuSubstrate`, up to 255),
keyed by the resolved files plus the values, so a material's and a decal's copy of the same set share
one entry. Each entry's maps take one 2048 slot of the decal texture arrays - albedo, normal, and a
surface map packed on load from the separate roughness (r) and AO (b) files - so they count against
the decal texture budget. Substrates used in the last ~600 Prepare()s stay pinned. A decal names one
as index + 1 in `Ids.x`'s top byte (`FLAG_SUBSTRATE_AUTO` lets the receiver's win), a material
through `uMaterialSubstrate` (set in `SetSurfaceOptions`, same encoding); `uSubstrateOn` gates both
to the views that prepared decals.

Shading (`ModelDecals.glsl`): sampled in world space on the receiver's dominant axis (so overlapping
decals and the Grunge reveal show one continuous wall), with explicit gradients and the same maxLod /
half-texel clamp as the decals. Its AO is baked into its colour (lamps, not ambient, light these
walls). Under a decal it replaces the decal's colour (keeping a little of the mask photo's grain) by
its strength, recessed: darkened where the decal's height is below its ~2 cm neighbourhood (three
mips down) and by the decal's cavity AO. Its normal goes on first and the decal's relief (the paint's
step and lips) on top at full strength; its roughness and AO follow under the coverage. In the Grunge
slot the map's alpha - the peel coverage of the cooked `T_Grunge_*` maps - reveals the material's
substrate past `1 - Grunge Strength`, read on the dominant plane 2.5 mips down (hairline cracks stay
dirt) and gated by the coverage 5.5 mips down (isolated specks on clean wall stay shut, clusters
open), with a thin lighter paint rim around each chip and, on walls, a hairline shadow inside its
upper edge.

`TARTARUS_NO_SUBSTRATE=1` turns every substrate off (before / after comparisons).

### Tests

`src/Tests/UnitTests_DecalRender.cpp` (`--unit-tests "Decal render"`): the 6-axis test against an
exact 15-axis SAT and a sampled brute force (never a false reject), box bounds, the deterministic
stable sort, the per-cluster cap keeping the top-most, the quadtree's invariants under random churn
(no overlaps, merging, layer limits), and seed-reproducible variation and atlas frames.

## Editor & assets

### The `.decal` asset

`src/Renderer/DecalAsset.*`. A JSON file (`decalVersion` 1, schema in the header comment of
`DecalAsset.h`) holding the textures (project-relative; only the albedo is required), the mask
mode (`lumaMask` for white-on-black alpha packs, `invertMask`), the slot `tier` (512 / 1024 /
2048 / 4096), the atlas grid, a default box size, per-channel opacities, the base surface values,
the angle and edge fades, height blend, the paint response, the asset's own weathering, and a
library category and tags.

- **Load is forgiving.** A missing key keeps its default; a wrong type keeps its default with a
  Console warning; numbers clamp to their ranges; the tier snaps to the nearest valid size;
  `tags` may be an array or one comma-separated string; unknown keys (a newer file) are ignored.
  An unreadable file or broken JSON returns an asset with `Missing` set rather than throwing.
- **Save is stable.** Keys are written in schema order (`ordered_json`), atomically
  (`AtomicFile`), so a load followed by a save is byte-identical and diffs stay clean.
- `.decal` is a known asset type (`AssetDatabase`), so it gets a GUID `.meta` and moves/renames
  keep references.

### Components

Both are generic-registered in `ComponentRegistry.cpp` (Inspector, Add Component, scene and
prefab serialization, presets), like Reflection Probe. `tools/check_component_registration.py`
picks them up from their `Register<>` calls.

- **Decal** (`DecalComponent`, Rendering): the asset (`ReflectAssetKind::Decal`, drawing from the
  project's `.decal` files), the box `Size` in metres, tint and overall opacity, per-channel
  multipliers (Channels), sort order, receiver layer mask and static/dynamic receivers
  (Receivers), seed, atlas frame and rotation/scale/flip jitter (Variation), and weathering added
  on top of the asset's. In memory the asset path is absolute, like every reflected asset field;
  the scene file stores it project-relative plus its GUID.
- **Decal Grading** (`DecalGradingComponent`): scene-wide Age and Wear. The first active one in
  the scene is used. Lighting > Environment shows the same two sliders ("Decal age", "Decal
  wear"); in a scene without one, moving a slider creates a "Decal Grading" object.

The box is the decal's `Size`, never the Transform's scale (keep that at 1). +Z points out of the
surface; the decal projects along -Z.

### Asset Browser

- `.decal` files list as their own kind (stamp glyph, "Decal" label, `t:decal` search). A tile
  shows its albedo's image thumbnail; the tile re-reads the `.decal` when it changes on disk
  (checked at most once a second), so retargeting the albedo updates the tile.
- Drag payload `ASSET_DECAL_PATH`. Dropped in the viewport on a surface it places a new decal
  entity (named after the file without `DA_`), facing out of the surface and upright from the
  view, sized to the asset's default size and given a random seed; one undo step. Dropped on a
  placed decal (its box is entered before the surface) or on a Hierarchy row with a Decal, it
  swaps that decal's asset and keeps its placement. Folders accept the payload like other files.

### Inspector

The Decal component shows its reflected fields like any other component. The `.decal` editor, the
Decal Library window and the placement/brush tools were removed on 2026-12-04: edit a `.decal`
file as JSON (the renderer hot-reloads it).

### Viewport

- The transform gizmo works on the box: Size is folded into the matrix it manipulates, so Scale
  (and the Rect/Universal bounds) drags write `Size`, while Move and Rotate write the Transform.
  The drag readout shows Size. Surface snap with align on a decal turns +Z out of the surface.
- Every decal draws its box: the +Z (surface-out) face solid, the far face and sides faint. A
  selected decal also shows an arrow down its projection axis and a tick on its top edge.

### Tests

`src/Tests/UnitTests_DecalAssets.cpp` (`--unit-tests Decals`): asset and component defaults and
registration, the `.decal` round trip (every field, byte-stable), the forgiving load (wrong
types, clamps, tier snapping, broken and missing files), and the Decal / Decal Grading scene
round trip.

## Bullet impacts

A shot's hole is a pooled runtime decal (`ShotImpacts`, 128 at most, the oldest moved), chosen by the struck
surface's **physical surface** (`src/Core/PhysicalSurface.h`: concrete, plaster, bricks, asphalt, tiles, rock, wood,
plywood, bark, foliage, grass, dirt, mud, sand, metal, sheet metal, glass, water, fabric, plastic, flesh).

- **Where the surface comes from.** A material's top-level `"surface"` (`.mat` and scene-embedded alike; an unknown
  name warns and stays Default). `SurfaceQuery` (`src/Game/SurfaceQuery.*`) reads it off the struck entity's slots; a
  collider without a model reads its parent's, or - a tree's capsule beside its meshes under an empty LOD Group - the
  `*LOD0` sibling's. A model whose slots disagree (a wall: plaster inside, clapboard outside) is resolved per shot
  from the triangle under the hit (`Model::RaycastTriangles`). Nothing authored: a guess from the material, model
  and entity names. `SurfaceCache` memoises the last 32 entities. Footsteps use the same tags (`PlayerAudio`).
- **What each surface does.** `project/assets/Effects/Impacts/Bullets.impacts` (`ImpactTable`, hot-reloaded once a
  second in Play): per surface, the decals to pick from, their width for a 5.45 mm round (`decalSize`: the whole atlas
  cell, the mark covering ~65-85% of it, sized so a rifle round leaves a 3-4 cm crater in concrete or dirt, ~2 cm in
  painted metal; scaled by the fourth root of the calibre, so a pistol round or a buckshot pellet is ~12-15% wider), projection depth, tint and sort order, and the dust, chips and sparks of the burst. An entry
  may `inherit` another's and change a few keys, or name a `fallback`; a surface with no entry falls back to its
  family (plaster/tiles/bricks/asphalt -> concrete, plywood/bark -> wood, grass/mud/sand -> dirt, sheet metal ->
  metal). Foliage and water leave no hole. A hole on a moving body follows it and projects onto dynamic receivers
  only; on the world, static only.
- **The decals.** `assets/Decals/Impacts/<Set>/DA_Impact_<Set>.decal`: 15 sets (Asphalt, Bricks, Concrete,
  ConcreteChip, Dirt, Flesh, Glass, Metal, MetalSheet, Mud, Rock, Sand, Tiles, Wood, WoodSplinter), each a 2x2 atlas
  of four variants at 1024 (one 1024 slot a set), cooked from Knife's *PRO Effects FPS Muzzle flashes & Impacts* by
  `tools/assets/cook_impact_decals.py` (albedo + coverage, OpenGL normal, surface map with roughness from the pack's
  smoothness, metal from its specular, height integrated from the normals and a cavity AO). The PNGs are external
  payloads (`external_assets.csv`); the `.decal` / `.meta` files are in git.

## Forest wall

The Forest's boundary (`project/scenes/Forest.json`) is a 4 m concrete wall with posts every 6 m: an outdoor decal test
surface. `tools/scenes/build_forest.py` builds it, so a rebuild keeps it (`dress_walls`, on a random stream of its own;
the trees and ground pieces keep 2.2 / 1.2 m off its line). Every panel gets a dark `DA_LiquidSplatter_003` grime band at
the foot; 16 panels, a few per side, are dressed as one of: a firefight (bursts of dark `DA_Stain_596` / `_598` spall
marks round a soot splat), an old grey paint patch (`DA_PeelingPaint_007` / `_013` with the `SB_Wall_Concrete` preset)
with grime runs, or rust runs (`DA_Stain_594`). Each has a sodium wall lamp (a spot, no shadows). No graffiti.
Peeling-paint maps don't make chips here - they reveal concrete, and the wall is concrete already.
Limits asserted: at most 300 decals and 12 unique
maps (it uses about 290 and 7).
