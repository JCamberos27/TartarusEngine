# Live GI

Real-time bounce light that follows moving lights and moving geometry (a door swinging open, a prop knocked over), to
replace the baked GI volumes. Target hardware is the reference PC's GTX 1080 Ti: no hardware ray tracing, and about
2 ms of GPU left in the Forest's play-max frame (PERF_BUDGET.md).

## Plan

Probes traced in software against a voxel copy of the scene (DDGI-style), with screen-space GI added later as a
near-field detail layer.

| Phase | What | GPU estimate (1080p, 1080 Ti) | Status |
|---|---|---|---|
| 1 | **Voxel scene**: a clipmap around the camera, static geometry cached, moving objects re-voxelized, debug view | 0.3-0.8 ms | done |
| 2 | **Lit voxels**: inject the sun cascades, clustered lights and their shadow maps (and emissive) into the voxels | 0.3-0.6 ms | done (voxel-traced shadows, not shadow maps) |
| 3 | **Live probes**: the house volumes plus a camera-following grid, traced against the lit voxels, amortized, into the GI volume atlas the model shader already reads; behind a toggle beside the baked GI, validated with GI_VALIDATION.md's tour | 0.8-1.2 ms | done (house volumes only) |
| 4 | **SSGI near field** (technique from github.com/Saurav280191/OpenGL-SSGI, MIT, notice kept with any ported shader) | 1-1.5 ms trimmed, budget permitting | done |
| 5 | Retire the baker once the live probes pass validation | | Forest runs live GI by default; the baker and Forest.gi stay as a reference (the --smoke-shots tour compares against them) and as the fallback where GpuScene is off |

Why not SSGI alone: it only knows what is on screen, so a room's bounce fades as its lamp or lit wall leaves the view,
which fails GI_VALIDATION's walk-stability rules by a wide margin; close third-person cameras give its rays little to
hit. Why not voxel cone tracing per pixel: light leaks through thin walls and per-pixel cones are costly in a forward
renderer with MSAA. Why not SDFs: a distance field per mesh across the Forest's thousands of trees is a large pipeline.

## Phase 1: the voxel scene

`SceneRender/VoxelClipmap.h` (CPU, unit-tested) and `SceneRender/VoxelScene.h` (GL). Turned on per scene with
`SceneRenderSettings::LiveGIEnabled` (Window > Lighting > Live GI); off, nothing is allocated and nothing runs.

**Layout.** `Levels` nested cubes of `Resolution`^3 voxels; level *i*'s voxels are `BaseVoxel * 2^i` m. Each level is
placed on its own voxel grid, centred on the camera in steps of 4 voxels, and stored toroidally (world voxel *v* at
texel *v* mod `Resolution`), so a move rewrites only the slabs it exposed. Three r32ui 3D images, levels stacked along
z (`shaders/VoxelCommon.glsl`):

| Image | Content |
|---|---|
| albedo | RGBA8 running mean of the albedo written into the voxel, alpha = sample count |
| normal | RGBA8 running mean of the normals (xyz * 0.5 + 0.5), alpha = sample count |
| coverage | 0-255 opacity, the largest sample's (a leaf card's mip-averaged alpha) |

| Quality | Levels x size | Level 0 voxel | Reach (outer cube) | Memory |
|---|---|---|---|---|
| Low | 4 x 64^3 | 0.25 m | 128 m | 12 MB |
| Medium (default) | 5 x 64^3 | 0.20 m | 205 m | 15 MB |
| High | 5 x 96^3 | 0.15 m | 230 m | 51 MB |

**Keeping it current.** Once a frame (`GameRenderer::PrepareFrame`, after the local shadows' GPU-scene sync):

1. The GPU scene's change log, read through a log of the voxelizer's own (`GpuScene::AddChangeLogConsumer`; the cached
   local shadows keep consumer 0, so neither hides a change from the other). Each changed slot's box, where it was and
   where it is, is cleared at once on every level and queued.
2. The levels follow the camera; the exposed slabs are cleared at once and queued.
3. Queued regions are voxelized oldest first, in pieces of at most 64x64x16 voxels, until about 3 M triangles have been
   read this frame; the rest waits. A scene load or teleport refills over a few frames.

**Voxelizing** (`shaders/Voxelize.comp.glsl`). One work group per (mesh, region) job, reading the mesh's vertex and
index buffers directly (its arena page or its own) with the slot's transform from the GPU scene. Each triangle visits
only the voxel columns along its dominant axis inside the region, the one to three voxels the plane crosses in each,
and keeps those a separating-axis test confirms. Each voxel takes the surface at the triangle's point nearest its
centre: base colour x albedo map (bindless, at a mip about one voxel per texel) x vertex colour, the interpolated
normal, and the map's alpha as coverage for cutout materials. Checked against a CPU reference
(`VoxelClipmap.cpp` TriBoxOverlap) on Mesa llvmpipe: identical voxel sets and colours on three levels with negative,
wrapping origins, region clipping and partial clears.

**What is left out for now.** Skinned meshes (the voxelizer reads bind-pose vertices: characters need a skinning pass
first), transparent materials, the player's own body, grass and impostors. LOD groups are voxelized at their last level
only. Emissive goes in with phase 2's lighting.

**Debug view.** Window > Lighting > Live GI > Voxel view: Albedo, Normals, Levels (finest red, then yellow, green, cyan,
blue) or Coverage, drawn instead of the lit scene in the Scene and Game views. Session-only.

## Phase 2: lighting the voxels

`VoxelLight.comp.glsl` (VoxelScene::LightVoxels) writes each voxel's outgoing radiance into an RGBA16F clipmap
(`m_Radiance`, image unit 4): albedo / pi x the irradiance from every light in this frame's LightBuffer (the shading
model's own falloff, IES profile or spot cone, and light bounds from LightBuffer.glsl, so the flashlight's profile and
every fixture's IES shape reach GI), plus emitted light (Voxelize writes `colour x strength x map` into a fourth
channel, stored as e / (1 + e)). Albedo is the diffuse part: albedo x (1 - metallic).

Shadows are traced through the voxels rather than read from the shadow maps, which follow the camera (cascades,
nearest local-light slots): a voxel behind the camera would otherwise be lit through walls. Rays start 3/4 voxel off
the surface and step a voxel of the finest level holding each point. Known limit: coverage is the max per voxel, so
coarse levels over-occlude thin geometry far from the camera.

Cost control: levels 0-1 relight half their voxels a frame, coarser levels a quarter (2x2x2 checkerboard phases).
Voxel view "Lit" (mode 4) shows the radiance at the scene's exposure.

## Phase 3: live probes

With Live GI on, GIVolumes runs live (`SetLive`): every GI Volume gets an atlas brick whether baked or not, cleared to
black, marked lit and sky-replacing; Remix (the bake's circuit mix) stays off. VoxelScene::UpdateProbes traces the
volumes' own probe grids (face probes nudged 0.1 m inward like the baker's) through the voxel radiance
(`GIProbeTrace.comp.glsl`, 64 rays a probe, randomly rotated Fibonacci set, front-to-back through the finest level
holding each step, back faces passed through, sky irradiance cube on a miss) and writes cosine-convolved L1 SH in the
bake's units straight into the brick with hysteresis 0.92 (down to 0.5 where the light changed a lot). Every shader
that reads baked GI (SampleGI) therefore reads live GI, with no new sampler in the model shader.

Budget: 768 probes a frame in volumes within 8 m of the camera, 256 elsewhere, round robin. VoxelLight adds the
probes' light at each voxel x its albedo, so light bounces again each frame (infinite bounces, converging).

Checked on llvmpipe: a probe with only sky (radiance 1) reads DC 1, no linear band; a probe over sunlit green ground
reads DC = (sky + ground) / 2 and the linear band 2 x mean(L dir) to 3 decimals.

## Phase 4: screen-space GI, near field (in progress)

Settings > Post-processing > SSAO > Screen-space GI (scene setting `ssgiEnabled`, with `ssgiRadius` and `ssgiIntensity`;
saved only when changed). It rides on SSAO's depth pre-pass and blur, so it needs SSAO on.

- Technique after OpenGL-SSGI by Saurav Sikarwar (MIT, github.com/Saurav280191/OpenGL-SSGI): cosine-weighted rays from
  each pixel marched against the depth buffer, each hit lit by the previous frame's colour. Rewritten for this forward
  renderer (no G-buffer): normals from the depth pre-pass, radiance from the last frame's resolved HDR, reprojected.
- `SsgiTrace.frag.glsl`: half resolution, 4 rays x 12 steps, radius 3 m. RGB = mean hit radiance (E/pi units, like
  SampleGI), A = share of rays that missed. A hit's radiance is clamped to luminance 2 (Ssao::kSsgiMaxRadiance) so a
  lamp's glowing shade is not counted as a light (the bake's emissive scale is 0 for the same reason).
- `SsgiTemporal.frag.glsl`: reprojected history, blend 0.1, dropped where last frame's view z disagrees.
- `SsaoBlur.frag.glsl` upsamples it with the occlusion into one RGBA16F map on unit 15 (no new sampler: the heaviest
  model variant is at 32). `uSSAOEnabled` 2 tells the model and impostor shaders: A = min(SSAO, miss share) occludes
  the probes' light, RGB adds the near-field bounce on top (kD * albedo * ssgi * ao).
- `SsgiCapture.frag.glsl` keeps this frame's colour and view z at half resolution after the MSAA resolve (Game and
  Scene views), before the editor overlays.

### Thin walls (round 7 fix)

A wall thinner than a voxel puts both its faces in one voxel. Lit as one surface it took light from both rooms, and
each room's probes saw the other's light on it: dark rooms beside lit ones filled with an even warm glow, and lit rooms
lost light into them. Voxelize now records which faces a voxel holds (coverage bits 8-13, by the normal's main axis);
VoxelLight lights a voxel with faces both ways along one axis once per side (the + side into the radiance image, the
- side into a second one on image unit 6), each with its own room's GI; GIProbeTrace shows a ray the side facing it.

## Matching the bake (Dec 2026 tuning)

- Voxels reflect a 6% uncoloured specular share on top of their diffuse albedo (VoxelLight `kSpecularShare`). The
  bake's probe captures render the full BRDF; diffuse-only voxels left dark rooms (red wallpaper) 0.6-0.7x the bake's
  bounce and too orange. Later bounces: 65% of the albedo's colour washed out, bounce scale 0.75.
- Per-room differences that no global constant fixes are trimmed with the GI Volume's existing `Intensity` (Forest:
  closet 2.3, child's bedroom 2.15, den 2.15, upstairs hall 1.75, living room 1.8, bathrooms 1.75/1.8, master
  bedroom 1.85, the rest 2.0). Live GI feeds its probes back into the voxel bounce, so an Intensity change acts about
  twice as strongly as on the bake: use half-size steps. Intensity scales the bake too.
- After round 21 every room of the tour is 0.93-1.07x the bake.
