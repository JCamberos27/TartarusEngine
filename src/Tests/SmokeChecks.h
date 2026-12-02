#pragma once

#include <functional>
#include <string>

class AssetLibrary;
class Camera;
class ClusterGrid;
class EditorLayer;
class World;

// The --smoke-test harness's scene-specific checks, run once on a scene whose file name asks for them (15 frames in,
// from main's smoke loop). Each prints a "[SmokeTest]" line and logs an error on failure, which fails the scene.
namespace SmokeChecks {

// smoke_project_sync*: files added, renamed, moved and deleted outside the editor, applied by SyncProjectChanges.
void ProjectSync(EditorLayer& editor, World& world, AssetLibrary& assets);
// smoke_materials*: every loaded material (and a chrome, a plastic and a see-through one) through the material preview.
void MaterialPreviews(World& world);
// smoke_prefab*: a Prefab Mode round trip - a child added in the prefab reaches both placed instances.
void PrefabMode(EditorLayer& editor, World& world, AssetLibrary& assets);
// smoke_glass*: the opt-in Glass editor theme end to end - switched on (all three Glass panels, the
// frosted viewport HUDs and their compute blur, a toast and a snap ring), then off again, after
// which its animation state must hold no memory. Called every frame of the scene; acts on a few.
void GlassTheme(EditorLayer& editor, World& world, int frame);
// smoke_decals_stress*: the full 4096-decal budget on one wall - two frames of a still view bin identically, every
// cluster matches the CPU copy of the cull test (top-most 256 when clamped), and the clamped clusters are counted.
// Called on two consecutive frames; checks on the second.
void DecalStress(const ClusterGrid& grid, int visible, int frame);

// Run once on every scene right after it loads (a smoke_min* one gets the triangle raycast and joint copy checks too): the
// undo snapshot round-trip and the shared model data. `memSnapshot` writes a TARTARUS_MEM_REPORT snapshot (a no-op without one).
void SceneLoaded(World& world, AssetLibrary& assets, const std::string& path,
                 const std::function<void(const std::string&)>& memSnapshot);
// smoke_play*: what a Play cycle left behind, printed at its end - the bodies, animations, the camera Play ran through,
// the filtered physics queries (and a deactivated collider leaving the PhysX scene), animators and particles.
void PlayProbe(World& world, const Camera& playCamera, bool playUsesPlayer);
// smoke_ssao_off*: no linked program (every live one, plus ImpostorLit built here) has two sampler types on one texture
// unit - that fails each draw through it with GL_INVALID_OPERATION. The scene renders with SSAO off, where uSSAOMap
// once sat on unit 0 beside the impostor atlas; the harness's zero-GL-error rule covers the frames themselves.
void SamplerUnits();
// smoke_holo_sight*: the holographic sight shader on a test window, measured in pixels (SmokeHoloSight.cpp) - the dot holds
// on the sight line as the eye moves, the ring is 68 MOA (through the view model's FOV stretch too), no reticle off the
// sight line or from the front, a drifting sub-pixel dot keeps its light, a night-vision step dims it. The scene's own
// window must have its sight line resolved.
void HoloSight(World& world);

} // namespace SmokeChecks
