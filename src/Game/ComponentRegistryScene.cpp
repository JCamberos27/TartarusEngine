#include "ComponentRegistryInternal.h"

#include "Components.h"
#include "ReflectAttributes.h" // vInspector attributes (Attr)

#include <IconsFontAwesome6.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <random>

namespace ComponentRegistry {

// Lights, LOD groups, rigidbodies, grass, terrain, reflection probes, GI volumes, decals, colliders, the mesh renderer.
void RegisterSceneComponents() {
    using T = ReflectFieldType;

    // Migrated from hand-coded serialization/Inspector code onto reflection (#302 Wave 2b) — the
    // first component to use every widget hint the reflection layer has (Enum, Color, sliders,
    // log scale, format strings, per-Kind VisibleIf, the "Shadows" TreeNode group). Kind values
    // must stay Point=0 / Spot=1 / Directional=2 to match LightComponent::Type and the VisibleIf
    // gates below. ColorTempK is reflected (so it serializes) but EditorHidden — the Kelvin bar
    // and Look-through / Drop-to-surface buttons are editor-only and live in
    // EditorLayer::DrawReflectedComponentExtra / ...ExtraMulti keyed "Light".
    {
        ReflectComponent m;
        m.Name = "Light"; m.Icon = ICON_FA_LIGHTBULB; m.Category = "Rendering";
        m.Tooltip = "Casts light into the scene from this object's position.";
        const char* kMoonShadows = ICON_FA_MOON "  Shadows";
        m.Fields = {
            { "Type", T::Enum, TARTARUS_REFLECT_FIELD(LightComponent, Kind), 0.0f,
              "Point: all directions. Spot: a cone. Directional: a sun (parallel rays, no position or range)." },
            { "Color", T::Color, TARTARUS_REFLECT_FIELD(LightComponent, Color), 0.0f,
              "The light's color. The button below drives it from a color temperature instead." }, // #19
            { "ColorTempK", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, ColorTempK) },
            { "Intensity", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, Intensity), 0.05f,
              "Brightness multiplier - higher is brighter.", 0.0f, 100.0f },
            { "Profile", T::String, TARTARUS_REFLECT_FIELD(LightComponent, Profile), 0.0f,
              "A measured IES light profile (.ies): the fixture's real brightness in every direction.\n"
              "Its downward axis follows the object's -Z (aim it like a spot). On a spot it replaces the cone." },
            { "Use Profile Brightness", T::Bool, TARTARUS_REFLECT_FIELD(LightComponent, ProfileBrightness), 0.0f,
              "Brightness from the profile: its measured candela x the scene's Photometric Scale (Lighting panel).\n"
              "Intensity is then a dimmer on it (1 = as measured). Off: Intensity sets the brightness." },
            { "Range", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, Range), 0.1f,
              "Distance (in world units) at which the light's effect fades to zero.", 0.1f, 200.0f },
            { "Spot Angle", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, SpotAngleDegrees), 0.5f,
              "Half-angle of the light cone, in degrees.\nThe cone points along the entity's -Z axis - use Rotation to aim it.",
              1.0f, 89.0f },
            { "Angular Size", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, AngularSizeDegrees), 0.05f,
              "Apparent diameter of the sun disc, in degrees (~0.53 = Earth's sun).\nWider = softer shadows.\n"
              "Aim the sun with the entity's Rotation (it shines along -Z).", 0.1f, 20.0f },
            { "Cast Shadows", T::Bool, TARTARUS_REFLECT_FIELD(LightComponent, Shadow.Enabled), 0.0f,
              "Render a shadow map for this light. Spot: one perspective pass (up to 4). Point: a\n"
              "6-face cube (up to 2). Directional: cascaded maps for the sun." },
            { "Shadow Bias", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, Shadow.Bias), 0.02f,
              "Multiplier on the shader's depth bias. >1 pushes the shadow off contact\n(fixes acne); <1 pulls it back toward the caster.",
              0.0f, 4.0f },
            { "Shadow Normal Bias", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, Shadow.NormalBias), 0.02f,
              "Multiplier on the normal-offset term. Widen if edges show light bleed.", 0.0f, 4.0f },
            { "Shadow Softness", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, Shadow.Softness), 0.02f,
              "Multiplier on the PCF filter radius. Higher = wider, softer penumbra.", 0.0f, 4.0f },
            { "Shadow Near Plane", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, Shadow.NearPlane), 0.01f,
              "Perspective near distance for this light's depth pass.\nRaise it to reclaim depth precision when the light sits far from what it lights.",
              0.001f, 10.0f },
            { "Volumetric Intensity", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, VolumetricIntensity), 0.02f,
              "How much this light scatters into the volumetric fog (Lighting > Volumetric Fog):\n"
              "its shafts and the glow around it. 1 = matched to Intensity, 0 = none.", 0.0f, 16.0f },
            { "Bounds", T::Bool, TARTARUS_REFLECT_FIELD(LightComponent, BoundsEnabled), 0.0f,
              "Keep this light inside a box (in the parent's space): nothing outside it is lit,\n"
              "so a room's light never shows through walls, floors or ceilings." },
            { "Bounds Center", T::Vec3, TARTARUS_REFLECT_FIELD(LightComponent, BoundsCenter), 0.05f,
              "The box's centre, in the parent's space." },
            { "Bounds Size", T::Vec3, TARTARUS_REFLECT_FIELD(LightComponent, BoundsSize), 0.05f,
              "The box's full size along the parent's axes." },
            { "Bounds Fade", T::Float, TARTARUS_REFLECT_FIELD(LightComponent, BoundsFade), 0.01f,
              "Metres inside each face over which the light fades to nothing.", 0.0f, 2.0f },
            { "Bounds Fade -", T::Vec3, TARTARUS_REFLECT_FIELD(LightComponent, BoundsFadeNeg), 0.01f,
              "Per-face fade (metres) for the box's -X / -Y / -Z faces.\n< 0 = use Bounds Fade. Widen it where a face ends in open air." },
            { "Bounds Fade +", T::Vec3, TARTARUS_REFLECT_FIELD(LightComponent, BoundsFadePos), 0.01f,
              "Per-face fade (metres) for the box's +X / +Y / +Z faces.\n< 0 = use Bounds Fade. Widen it where a face ends in open air." },
            // #203 - drawn as a layer checklist by DrawReflectedComponentExtra("Light").
            { "Culling Mask", T::Int, TARTARUS_REFLECT_FIELD(LightComponent, CullingMask), 0.0f,
              "Which layers this light illuminates." },
        };
        auto F = [&](const char* name) -> ReflectField& {
            for (auto& f : m.Fields) if (std::strcmp(f.Name, name) == 0) return f;
            return m.Fields[0];
        };
        F("Type").EnumLabels = "Point\0Spot\0Directional\0"; F("Type").EnumCount = 3;
        // Colour + temperature share one control (RGB swatch OR a Kelvin bar, mutually
        // exclusive) — editor-only, so both fields serialize but the
        // widget lives in DrawReflectedComponentExtra / ...ExtraMulti ("Light").
        F("Color").EditorHidden = true;
        F("ColorTempK").EditorHidden = true;
        F("Intensity").Slider = true; F("Intensity").Logarithmic = true; F("Intensity").Format = "%.2f";
        F("Range").Slider = true; F("Range").Logarithmic = true; F("Range").Format = "%.1f";
        F("Range").VisibleIfField = "Type"; F("Range").VisibleIfValue = 2; F("Range").VisibleIfNot = true;
        F("Profile").AssetPath = true;
        { static const char* const kIes[] = {".ies", nullptr}; F("Profile").AssetExtensions = kIes; }
        for (const char* p : { "Profile", "Use Profile Brightness" }) {
            F(p).VisibleIfField = "Type"; F(p).VisibleIfValue = 2; F(p).VisibleIfNot = true;
        }
        F("Spot Angle").Slider = true; F("Spot Angle").Format = "%.0f deg";
        F("Spot Angle").VisibleIfField = "Type"; F("Spot Angle").VisibleIfValue = 1;
        F("Angular Size").Slider = true; F("Angular Size").Format = "%.2f deg";
        F("Angular Size").VisibleIfField = "Type"; F("Angular Size").VisibleIfValue = 2;
        F("Volumetric Intensity").Slider = true; F("Volumetric Intensity").Format = "%.2f";
        for (const char* g : { "Cast Shadows", "Shadow Bias", "Shadow Normal Bias", "Shadow Softness",
                               "Shadow Near Plane" })
            F(g).Group = kMoonShadows;
        for (const char* s : { "Shadow Bias", "Shadow Normal Bias", "Shadow Softness" }) {
            F(s).Slider = true; F(s).Format = "x%.2f";
        }
        F("Shadow Near Plane").Slider = true; F("Shadow Near Plane").Logarithmic = true; F("Shadow Near Plane").Format = "%.3f";
        F("Shadow Near Plane").VisibleIfField = "Type"; F("Shadow Near Plane").VisibleIfValue = 2;
        F("Shadow Near Plane").VisibleIfNot = true;
        F("Culling Mask").EditorHidden = true;
        for (const char* b : { "Bounds", "Bounds Center", "Bounds Size", "Bounds Fade", "Bounds Fade -", "Bounds Fade +" }) {
            F(b).VisibleIfField = "Type"; F(b).VisibleIfValue = 2; F(b).VisibleIfNot = true;
        }
        Register<LightComponent>(std::move(m));
    }

    Register<LODGroupComponent>({
        "LOD Group", ICON_FA_LAYER_GROUP,
        "Swaps between simpler versions of an object as it gets smaller on screen.\n"
        "Its children are the levels in order: the first child is LOD 0 (full detail), the second\n"
        "LOD 1, and so on (up to 4). Below the last level's threshold the object isn't drawn.",
        "Rendering",
        {
            { "LOD 0", T::Float, TARTARUS_REFLECT_FIELD(LODGroupComponent, Lod0), 0.005f,
              "The first child is drawn while the object is at least this tall on screen\n"
              "(fraction of the view height, e.g. 0.6 = 60%).", 0.0f, 1.0f },
            { "LOD 1", T::Float, TARTARUS_REFLECT_FIELD(LODGroupComponent, Lod1), 0.005f,
              "The second child is drawn from here down to the LOD 2 threshold.", 0.0f, 1.0f },
            { "LOD 2", T::Float, TARTARUS_REFLECT_FIELD(LODGroupComponent, Lod2), 0.005f,
              "The third child is drawn from here down to the LOD 3 threshold.", 0.0f, 1.0f },
            { "LOD 3", T::Float, TARTARUS_REFLECT_FIELD(LODGroupComponent, Lod3), 0.001f,
              "The fourth child is drawn from here down; smaller than this, nothing is drawn.", 0.0f, 1.0f },
            { "Size", T::Float, TARTARUS_REFLECT_FIELD(LODGroupComponent, Size), 0.05f,
              "World-space size used to work out the height on screen, in metres.\n"
              "0 = automatic (the size of the first child's meshes).", 0.0f, 10000.0f },
        },
    });

    // #185 PR 4 — Rigidbody. Plain reflected fields; the shape comes from the sibling
    // ColliderComponent (hand-written, PR 2) and PhysicsWorld reads both on Play-enter.
    {
        ReflectComponent m;
        m.Name = "Rigidbody"; m.Icon = ICON_FA_WEIGHT_HANGING; m.Category = "Physics";
        m.Tooltip =
            "Simulates this collider as a dynamic PhysX body while playing - it falls, tumbles and "
            "gets pushed around, and its pose is written back every frame. Needs a Collider for its "
            "shape. Play -> Stop restores the authored pose.";
        m.Fields = {
            { "Mass", T::Float, TARTARUS_REFLECT_FIELD(RigidbodyComponent, Mass), 0.05f,
              "Body mass in kg. Ignored while Kinematic.", 0.001f, 1000.0f },
            { "Use Gravity", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, UseGravity), 0.0f,
              "When off the body still collides but doesn't fall." },
            { "Is Kinematic", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, IsKinematic), 0.0f,
              "Driven from this object's Transform each frame (e.g. a moving platform) "
              "instead of by forces - pushes other bodies, isn't pushed back." },
            { "Initial Velocity", T::Vec3, TARTARUS_REFLECT_FIELD(RigidbodyComponent, InitialVelocity), 0.1f,
              "Linear velocity (units/sec) applied once, the moment Play starts." },
            { "Linear Damping", T::Float, TARTARUS_REFLECT_FIELD(RigidbodyComponent, LinearDamping), 0.01f,
              "Per-second bleed of linear velocity. 0 = drifts forever.", 0.0f, 10.0f },
            { "Angular Damping", T::Float, TARTARUS_REFLECT_FIELD(RigidbodyComponent, AngularDamping), 0.01f,
              "Per-second bleed of spin.", 0.0f, 10.0f },
            { "Continuous Collision", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, ContinuousCollision), 0.0f,
              "Swept collision so a fast small body can't tunnel a thin wall (#185). Costs a little." },
            { "Freeze Position X", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, FreezePositionX), 0.0f,
              "Lock linear motion along world X." },
            { "Freeze Position Y", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, FreezePositionY), 0.0f,
              "Lock linear motion along world Y." },
            { "Freeze Position Z", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, FreezePositionZ), 0.0f,
              "Lock linear motion along world Z." },
            { "Freeze Rotation X", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, FreezeRotationX), 0.0f,
              "Lock rotation about world X." },
            { "Freeze Rotation Y", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, FreezeRotationY), 0.0f,
              "Lock rotation about world Y." },
            { "Freeze Rotation Z", T::Bool, TARTARUS_REFLECT_FIELD(RigidbodyComponent, FreezeRotationZ), 0.0f,
              "Lock rotation about world Z." },
            { "Interpolate", T::Enum, TARTARUS_REFLECT_FIELD(RigidbodyComponent, Interpolation), 0.0f,
              "Physics steps at a fixed rate (60 Hz by default); this smooths motion between steps on\n"
              "faster displays. Interpolate: smooth, one step behind. Extrapolate: predicted from\n"
              "velocity, no lag but can overshoot. None: snaps to each step (judders above 60 FPS)." },
        };
        auto F = [&](const char* name) -> ReflectField& {
            for (auto& f : m.Fields) if (std::strcmp(f.Name, name) == 0) return f;
            return m.Fields[0];
        };
        for (const char* g : { "Freeze Position X", "Freeze Position Y", "Freeze Position Z",
                               "Freeze Rotation X", "Freeze Rotation Y", "Freeze Rotation Z" })
            F(g).Group = "Constraints";
        F("Interpolate").EnumLabels = "None\0Interpolate\0Extrapolate\0"; // #168
        F("Interpolate").EnumCount = 3;
        Register<RigidbodyComponent>(std::move(m));
    }

    // PR14 (#333) — Reflection Probe. Registered with the generic reflection path so the
    // Add Component menu, Inspector, and SceneSerializer all work for free.
    {
        ReflectComponent m;
        m.Name = "Grass Area"; m.Icon = ICON_FA_SEEDLING; m.Category = "Rendering";
        m.Tooltip = "Procedural grass over a rectangle on this object's plane: scattered, culled and thinned on the GPU every frame, swaying in the wind, lit by the scene.";
        using G = GrassAreaComponent;
        m.Fields = {
            { "Size X", T::Float, TARTARUS_REFLECT_FIELD(G, SizeX), 0.1f, "Metres along the object's local X.", 0.5f, 1000.0f },
            { "Size Z", T::Float, TARTARUS_REFLECT_FIELD(G, SizeZ), 0.1f, "Metres along the object's local Z.", 0.5f, 1000.0f },
            { "Density", T::Float, TARTARUS_REFLECT_FIELD(G, Density), 5.0f, "Blades per square metre up close.", 1.0f, 2000.0f },
            { "Height", T::Float, TARTARUS_REFLECT_FIELD(G, Height), 0.01f, "Average blade height, metres.", 0.02f, 3.0f },
            { "Height Variation", T::Float, TARTARUS_REFLECT_FIELD(G, HeightVariation), 0.01f, "Blade-to-blade height spread, +- share of Height.", 0.0f, 0.95f },
            { "Width", T::Float, TARTARUS_REFLECT_FIELD(G, Width), 0.001f, "Blade width at the root, metres.", 0.002f, 0.3f },
            { "Bend", T::Float, TARTARUS_REFLECT_FIELD(G, Bend), 0.01f, "Natural lean of the blades: 0 upright.", 0.0f, 1.0f },
            { "Base Color", T::Color, TARTARUS_REFLECT_FIELD(G, BaseColor), 0.0f, "Colour at the roots." },
            { "Tip Color", T::Color, TARTARUS_REFLECT_FIELD(G, TipColor), 0.0f, "Colour at the tips." },
            { "Dry Color", T::Color, TARTARUS_REFLECT_FIELD(G, DryColor), 0.0f, "Colour of the dry patches (Patchiness)." },
            { "Color Variation", T::Float, TARTARUS_REFLECT_FIELD(G, ColorVariation), 0.01f, "Blade-to-blade brightness spread.", 0.0f, 1.0f },
            { "Patchiness", T::Float, TARTARUS_REFLECT_FIELD(G, Patchiness), 0.01f, "0: an even lawn. 1: clumps, thin spots and dry patches.", 0.0f, 1.0f },
            { "Wind Strength", T::Float, TARTARUS_REFLECT_FIELD(G, WindStrength), 0.01f, "How far gusts push the blades over.", 0.0f, 2.0f },
            { "Wind Speed", T::Float, TARTARUS_REFLECT_FIELD(G, WindSpeed), 0.01f, "How fast gusts roll across the field.", 0.0f, 5.0f },
            { "Near Distance", T::Float, TARTARUS_REFLECT_FIELD(G, NearDistance), 0.5f, "Full density and curved blades within this many metres.", 1.0f, 200.0f },
            { "Draw Distance", T::Float, TARTARUS_REFLECT_FIELD(G, DrawDistance), 0.5f, "No grass beyond this many metres: thinned and shortened toward it.", 2.0f, 500.0f },
            { "Edge Fade", T::Float, TARTARUS_REFLECT_FIELD(G, EdgeFade), 0.05f, "Metres over which the field thins out at its edges.", 0.0f, 20.0f },
            { "Seed", T::Int, TARTARUS_REFLECT_FIELD(G, Seed), 1.0f, "Random seed for the scatter." },
            { "Receive Shadows", T::Bool, TARTARUS_REFLECT_FIELD(G, ReceiveShadows), 0.0f, "Darkened by the sun's and lamps' shadows." },
            { "Follow Terrain", T::Bool, TARTARUS_REFLECT_FIELD(G, FollowTerrain), 0.0f, "Root the blades on the scene's Terrain instead of this object's flat plane." },
            { "Map Res X", T::Int, TARTARUS_REFLECT_FIELD(G, MapResX), 1.0f, "Density mask samples along X (0: no mask).", 0.0f, 8192.0f },
            { "Map Res Z", T::Int, TARTARUS_REFLECT_FIELD(G, MapResZ), 1.0f, "Density mask samples along Z (0: no mask).", 0.0f, 8192.0f },
            { "Density Map", T::String, TARTARUS_REFLECT_FIELD(G, DensityMap), 0.0f, "Base64 8-bit density mask." },
        };
        m.Fields.back().EditorHidden = true;
        Register<GrassAreaComponent>(std::move(m));
    }

    {
        ReflectComponent m;
        m.Name = "Terrain"; m.Icon = ICON_FA_MOUNTAIN; m.Category = "Rendering";
        m.Tooltip = "A height-grid terrain, centred on this object: drawn with this object's material slots and collided\n"
                    "with through a Mesh collider. The heights come from a tool (e.g. tools/scenes/build_forest.py).";
        using G = TerrainComponent;
        m.Fields = {
            { "Size X", T::Float, TARTARUS_REFLECT_FIELD(G, SizeX), 0.5f, "Metres along local X.", 1.0f, 10000.0f },
            { "Size Z", T::Float, TARTARUS_REFLECT_FIELD(G, SizeZ), 0.5f, "Metres along local Z.", 1.0f, 10000.0f },
            { "Res X", T::Int, TARTARUS_REFLECT_FIELD(G, ResX), 1.0f, "Height samples along X.", 2.0f, 4097.0f },
            { "Res Z", T::Int, TARTARUS_REFLECT_FIELD(G, ResZ), 1.0f, "Height samples along Z.", 2.0f, 4097.0f },
            { "Height Min", T::Float, TARTARUS_REFLECT_FIELD(G, HeightMin), 0.01f, "Height of a 0 sample, metres." },
            { "Height Max", T::Float, TARTARUS_REFLECT_FIELD(G, HeightMax), 0.01f, "Height of a 65535 sample, metres." },
            { "UV Tile", T::Float, TARTARUS_REFLECT_FIELD(G, UVTile), 0.05f, "Metres per texture repeat.", 0.05f, 1000.0f },
            { "Heights", T::String, TARTARUS_REFLECT_FIELD(G, Heights), 0.0f, "Base64 16-bit samples." },
        };
        m.Fields.back().EditorHidden = true;
        Register<TerrainComponent>(std::move(m));
    }

    Register<ReflectionProbeComponent>({
        "Reflection Probe", ICON_FA_CIRCLE_HALF_STROKE,
        "Defines a box volume for parallax-corrected environment reflections. "
        "Place inside rooms or near reflective surfaces; the 2 nearest probes "
        "blend per draw call. No probes → global sky IBL fallback.",
        "Rendering",
        {
            { "Size", T::Vec3, TARTARUS_REFLECT_FIELD(ReflectionProbeComponent, Size), 0.1f,
              "Full extents of the box capture volume in world units.\n"
              "The parallax correction clips reflection rays to this box boundary.", 0.0f, 0.0f },
            { "Importance", T::Float, TARTARUS_REFLECT_FIELD(ReflectionProbeComponent, Importance), 0.05f,
              "Blend weight priority. Higher wins 2-probe selection when many probes overlap.", 0.0f, 10.0f },
            { "Capture Scene", T::Bool, TARTARUS_REFLECT_FIELD(ReflectionProbeComponent, CaptureScene), 0.0f,
              "Render the room around the probe into its own cubemap (once at scene load and when the probe moves),\n"
              "so metal and glossy surfaces reflect the room. Off = the sky reflection, parallax-corrected.", 0.0f, 0.0f },
        },
    });

    {
        using G = GIVolumeComponent;
        ReflectComponent m;
        m.Name = "GI Volume"; m.Icon = ICON_FA_CUBES; m.Category = "Rendering";
        m.Tooltip = "Baked bounce light for a room: a box of probes that --bake-gi fills once per light circuit (and the\n"
                    "Outside). Each circuit's bounce follows its switch at runtime, with no re-bake. Size it to the room,\n"
                    "padded a few cm into the walls like a light's Bounds.";
        m.Fields = {
            { "Size", T::Vec3, TARTARUS_REFLECT_FIELD(G, Size), 0.05f, "Full extents of the box, metres (x the scale).", 0.0f, 0.0f },
            { "Spacing", T::Float, TARTARUS_REFLECT_FIELD(G, Spacing), 0.05f, "Metres between probes. Re-bake after changing it.", 0.1f, 4.0f },
            { "Fade", T::Float, TARTARUS_REFLECT_FIELD(G, Fade), 0.01f, "Metres over which the light fades out at the box faces.", 0.0f, 4.0f },
            { "Fade Min", T::Vec3, TARTARUS_REFLECT_FIELD(G, FadeMin), 0.01f,
              "Per face, in the box's own axes: the fade of the -x, -y and -z faces. 0 = use Fade. A wider one blends two volumes\n"
              "that share an open space (a wall between them leaks the neighbour's light through it: keep those at Fade).", 0.0f, 4.0f },
            { "Fade Max", T::Vec3, TARTARUS_REFLECT_FIELD(G, FadeMax), 0.01f, "Per face: the fade of the +x, +y and +z faces. 0 = use Fade.", 0.0f, 4.0f },
            { "Intensity", T::Float, TARTARUS_REFLECT_FIELD(G, Intensity), 0.01f, "Scales the baked light.", 0.0f, 16.0f },
            { "Circuits", T::String, TARTARUS_REFLECT_FIELD(G, Circuits), 0.0f,
              "Light circuits to bake a layer each for, ';'-separated. Each layer shows while its circuit is on." },
            { "Outside", T::Bool, TARTARUS_REFLECT_FIELD(G, Outside), 0.0f,
              "Also bake the moon, sun and sky through the windows (always on). With it, the volume replaces the\n"
              "sky's ambient inside its box.", 0.0f, 0.0f },
            { "Bake File", T::String, TARTARUS_REFLECT_FIELD(G, BakeFile), 0.0f, "The .gi file --bake-gi wrote (project-relative)." },
        };
        Register<GIVolumeComponent>(std::move(m));
    }

    // Clustered decals (docs/DECALS.md). The .decal asset holds the look; these are per-placement
    // overrides. The Inspector's extras (EditorLayer_Decals.cpp) add the preview, atlas-frame grid,
    // Edit Asset and Fit to Surface; the box gizmo edits Size, never the Transform's scale.
    {
        ReflectComponent m;
        m.Name = "Decal"; m.Icon = ICON_FA_STAMP; m.Category = "Rendering";
        m.Tooltip = "Projects a .decal (graffiti, grime, stains, signage, paint) onto whatever surfaces its box\n"
                    "touches, along the object's -Z. Blue +Z points out of the surface. Drag a .decal from the\n"
                    "Asset Browser onto a surface to place one.";
        m.Fields = {
            { "Asset", T::AssetRef, TARTARUS_REFLECT_FIELD(DecalComponent, AssetPath), 0.0f,
              "The .decal to project: textures, which channels it writes, fades and paint response.\n"
              "Edit it by selecting it in the Asset Browser (or Edit Asset below)." },
            { "Size", T::Vec3, TARTARUS_REFLECT_FIELD(DecalComponent, Size), 0.01f,
              "Projection box in metres: width, height and depth along -Z. Depth is how far the\n"
              "decal reaches into and out of the surface; keep it shallow so it doesn't bleed onto\n"
              "nearby walls. The Scale gizmo edits this.", 0.001f, 100.0f },
            { "Tint", T::Color, TARTARUS_REFLECT_FIELD(DecalComponent, Tint), 0.0f,
              "Multiplies the asset's colour. White keeps it as authored." },
            { "Opacity", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, Opacity), 0.01f,
              "Overall strength, multiplying every channel.", 0.0f, 1.0f },
            { "Albedo", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, AlbedoOp), 0.01f,
              "Colour strength, on top of the asset's own albedo opacity.", 0.0f, 1.0f },
            { "Normal", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, NormalOp), 0.01f,
              "Surface-relief strength, on top of the asset's normal opacity.", 0.0f, 1.0f },
            { "Roughness", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, RoughnessOp), 0.01f,
              "How much the decal replaces the surface's roughness (wet stains, glossy paint).", 0.0f, 1.0f },
            { "Metal", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, MetalOp), 0.01f,
              "How much the decal replaces the surface's metalness (chipped paint showing bare steel).", 0.0f, 1.0f },
            { "AO", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, AOOp), 0.01f,
              "How much the decal darkens ambient light in its cavities.", 0.0f, 1.0f },
            { "Emissive", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, EmissiveOp), 0.01f,
              "Glow strength (neon paint, screens). With the asset's UV Paint on it glows only under UV light.", 0.0f, 1.0f },
            { "Sort Order", T::Int, TARTARUS_REFLECT_FIELD(DecalComponent, SortOrder), 0.1f,
              "Overlapping decals draw lowest first; higher sits on top. Ties keep a stable order.", -1000.0f, 1000.0f },
            { "Layer Mask", T::Int, TARTARUS_REFLECT_FIELD(DecalComponent, LayerMask), 0.0f,
              "Which object layers receive it, one bit per layer. -1 = every layer." },
            { "Affect Static", T::Bool, TARTARUS_REFLECT_FIELD(DecalComponent, AffectStatic), 0.0f,
              "Project onto static scenery (walls, floors, props that never move)." },
            { "Affect Dynamic", T::Bool, TARTARUS_REFLECT_FIELD(DecalComponent, AffectDynamic), 0.0f,
              "Project onto moving objects and characters that pass through the box." },
            { "Seed", T::Int, TARTARUS_REFLECT_FIELD(DecalComponent, Seed), 1.0f,
              "Drives the jitter below and, with Frame at -1, which atlas frame shows. The same seed\n"
              "always gives the same look." },
            { "Frame", T::Int, TARTARUS_REFLECT_FIELD(DecalComponent, Frame), 0.1f,
              "Atlas frame to show (left to right, top to bottom). -1 picks one from Seed.", -1.0f, 4095.0f },
            { "Rotation Jitter", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, RotationJitter), 0.5f,
              "Random spin about the projection axis, up to this many degrees either way.", 0.0f, 180.0f },
            { "Scale Jitter", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, ScaleJitter), 0.01f,
              "Random size change, up to this fraction either way (0.2 = 80% to 120%).", 0.0f, 0.9f },
            { "Random Flip", T::Bool, TARTARUS_REFLECT_FIELD(DecalComponent, RandomFlip), 0.0f,
              "Mirror horizontally on half of the seeds. Leave off for text and signage." },
            { "Fade", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, Fade), 0.01f,
              "Washes the colour out toward the surface, added to the asset's and the scene's Decal Grading.", 0.0f, 1.0f },
            { "Bleach", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, Bleach), 0.01f,
              "Sun bleaching: desaturates and lightens.", 0.0f, 1.0f },
            { "Peel", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, Peel), 0.01f,
              "Paint flaking off in patches, showing the surface underneath.", 0.0f, 1.0f },
            { "Buff", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, Buff), 0.01f,
              "Scrubbed-off look: a smeared ghost of the mark that someone tried to clean.", 0.0f, 1.0f },
            { "Substrate", T::Enum, TARTARUS_REFLECT_FIELD(DecalComponent, SubstrateMode), 0.0f,
              "The material that shows where the paint is gone (concrete under peeling paint).\n"
              "Auto: the receiving surface's substrate, else the asset's. Asset: always the asset's.\n"
              "Custom: the maps below. Off: none, just the decal's own colour and relief.\n"
              "Preset: a .substrate file (assets/Decals/Substrates)." },
            { "Substrate Preset", T::String, TARTARUS_REFLECT_FIELD(DecalComponent, SubPreset), 0.0f,
              "The .substrate preset to show (Preset): SB_Wall_Concrete, SB_Floor_Concrete, SB_Dark_Wooden_Planks." },
            { "Substrate Albedo", T::AssetRef, TARTARUS_REFLECT_FIELD(DecalComponent, SubAlbedo), 0.0f,
              "Colour map of the exposed material. Its maps take one slot of the decal texture budget." },
            { "Substrate Normal", T::AssetRef, TARTARUS_REFLECT_FIELD(DecalComponent, SubNormal), 0.0f,
              "Optional normal map (OpenGL, green up)." },
            { "Substrate Roughness", T::AssetRef, TARTARUS_REFLECT_FIELD(DecalComponent, SubRoughness), 0.0f,
              "Optional greyscale roughness map, remapped to Rough Min..Max. Empty = Rough Max everywhere." },
            { "Substrate AO", T::AssetRef, TARTARUS_REFLECT_FIELD(DecalComponent, SubAO), 0.0f,
              "Optional greyscale ambient-occlusion map." },
            { "Substrate Tiling", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubTiling), 0.01f,
              "Metres per repeat, laid out in world space so neighbouring decals line up.", 0.05f, 50.0f },
            { "Substrate Tint", T::Color, TARTARUS_REFLECT_FIELD(DecalComponent, SubTint), 0.0f,
              "Multiplies the substrate's colour." },
            { "Substrate Strength", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubStrength), 0.01f,
              "How fully the substrate replaces the paint's own look where it shows.", 0.0f, 1.0f },
            { "Substrate Rough Min", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubRoughMin), 0.01f,
              "Roughness where the roughness map is black.", 0.0f, 1.0f },
            { "Substrate Rough Max", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubRoughMax), 0.01f,
              "Roughness where the roughness map is white (everywhere, without a map).", 0.0f, 1.0f },
            { "Substrate Mirror", T::Bool, TARTARUS_REFLECT_FIELD(DecalComponent, SubMirror), 0.0f,
              "Mirror every other repeat: hides the seams of a sheet that doesn't tile by itself." },
            { "Substrate Crop X0", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubCropX0), 0.005f,
              "The part of the image that repeats, left edge (0..1).", 0.0f, 1.0f },
            { "Substrate Crop Y0", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubCropY0), 0.005f,
              "Top edge (0..1, down the image).", 0.0f, 1.0f },
            { "Substrate Crop X1", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubCropX1), 0.005f,
              "Right edge.", 0.0f, 1.0f },
            { "Substrate Crop Y1", T::Float, TARTARUS_REFLECT_FIELD(DecalComponent, SubCropY1), 0.005f,
              "Bottom edge.", 0.0f, 1.0f },
        };
        auto F = [&](const char* name) -> ReflectField& {
            for (auto& f : m.Fields) if (std::strcmp(f.Name, name) == 0) return f;
            return m.Fields[0];
        };
        F("Asset").AssetKind = ReflectAssetKind::Decal;
        for (const char* s : {"Opacity", "Albedo", "Normal", "Roughness", "Metal", "AO", "Emissive",
                              "Scale Jitter", "Fade", "Bleach", "Peel", "Buff"})
            F(s).Slider = true;
        F("Rotation Jitter").Slider = true;
        F("Rotation Jitter").Format = "%.0f deg";
        for (const char* s : {"Albedo", "Normal", "Roughness", "Metal", "AO", "Emissive"}) F(s).Group = "Channels";
        for (const char* s : {"Sort Order", "Layer Mask", "Affect Static", "Affect Dynamic"}) F(s).Group = "Receivers";
        for (const char* s : {"Seed", "Frame", "Rotation Jitter", "Scale Jitter", "Random Flip"}) F(s).Group = "Variation";
        for (const char* s : {"Fade", "Bleach", "Peel", "Buff"}) F(s).Group = "Weathering";
        F("Substrate").EnumLabels = "Auto\0Asset\0Custom\0Off\0Preset\0";
        F("Substrate").EnumCount = 5;
        for (const char* s : {"Substrate Albedo", "Substrate Normal", "Substrate Roughness", "Substrate AO"})
            F(s).AssetKind = ReflectAssetKind::Texture;
        for (const char* s : {"Substrate Strength", "Substrate Rough Min", "Substrate Rough Max", "Substrate Crop X0",
                              "Substrate Crop Y0", "Substrate Crop X1", "Substrate Crop Y1"})
            F(s).Slider = true;
        for (const char* s : {"Substrate", "Substrate Albedo", "Substrate Normal", "Substrate Roughness", "Substrate AO",
                              "Substrate Tiling", "Substrate Tint", "Substrate Strength", "Substrate Rough Min",
                              "Substrate Rough Max", "Substrate Mirror", "Substrate Crop X0", "Substrate Crop Y0",
                              "Substrate Crop X1", "Substrate Crop Y1"}) {
            F(s).Group = "Substrate";
            if (std::strcmp(s, "Substrate") != 0) {
                F(s).VisibleIfField = "Substrate";
                F(s).VisibleIfValue = 2; // Custom
            }
        }
        F("Substrate Preset").Group = "Substrate";
        F("Substrate Preset").VisibleIfField = "Substrate";
        F("Substrate Preset").VisibleIfValue = 4; // Preset
        m.Buttons.push_back({"Randomize Seed", ICON_FA_DICE,
                             "A new random seed: a different rotation, scale, flip and atlas frame within the jitter set above.",
                             0, [](World&, entt::entity, void* c, int) {
                                 static std::mt19937 rng{std::random_device{}()};
                                 static_cast<DecalComponent*>(c)->Seed = (int)(rng() & 0x7FFFFFFF);
                             }});
        Register<DecalComponent>(std::move(m));
    }

    // Scene-wide decal grade: one slider ages every decal in the level at once.
    {
        ReflectComponent m;
        m.Name = "Decal Grading"; m.Icon = ICON_FA_HOURGLASS_HALF; m.Category = "Rendering";
        m.Tooltip = "How abandoned this place looks: ages and wears every decal in the scene on top of each\n"
                    "decal's own weathering. Add one to any object; the first in the scene is used.";
        m.Fields = {
            { "Age", T::Float, TARTARUS_REFLECT_FIELD(DecalGradingComponent, Age), 0.01f,
              "0 = fresh. Higher fades colours and sun-bleaches them.", 0.0f, 1.0f },
            { "Wear", T::Float, TARTARUS_REFLECT_FIELD(DecalGradingComponent, Wear), 0.01f,
              "0 = intact. Higher peels, scrubs and chips paint and graffiti.", 0.0f, 1.0f },
        };
        for (ReflectField& f : m.Fields) f.Slider = true;
        Register<DecalGradingComponent>(std::move(m));
    }

    // Phase 4 (#6) item 1 — Collider. Registered for the generic Inspector/Add-Component path
    // only: GenericSerialize stays false because a dedicated hand-written pass in
    // SceneSerializer.cpp already reads/writes it under a "collider" JSON key predating this
    // reflection layer (issue #185 PR 2) — flipping GenericSerialize on would have the generic
    // per-component pass write it a second time under a different key, corrupting saved scenes
    // with no benefit (Inspector genericization works directly against the live struct, entirely
    // independent of how it's persisted). HalfExtents is EditorHidden: it means something
    // different per Shape (three half-extents for Box, just .x as a radius for Sphere, .x/.y as
    // radius/half-height for Capsule, unused for Convex Hull/Mesh) — a single ReflectField can't
    // relabel/reshape itself like that, so the per-shape size row stays hand-coded in
    // DrawReflectedComponentExtra("Collider", Bottom), same escape hatch Light's Kelvin bar uses.
    {
        ReflectComponent m;
        m.Name = "Collider"; m.Icon = ICON_FA_CUBE; m.Category = "Physics";
        static const char* kCombineLabels = "Average\0Minimum\0Multiply\0Maximum\0";
        m.Tooltip = "Blocks movement and is hit by raycasts. While playing this drives a PhysX actor:\n"
                    "static on its own, dynamic/kinematic with a sibling Rigidbody. The shape below\n"
                    "picks its geometry.";
        m.GenericSerialize = false;
        m.Key = "collider"; // matches the hand-written SceneSerializer JSON key (#185 PR 2) — see ReflectComponent::Key
        m.Fields = {
            { "Shape", T::Enum, TARTARUS_REFLECT_FIELD(ColliderComponent, Kind), 0.0f,
              "Box / Sphere / Capsule are analytic primitives sized by the fields below.\n"
              "Convex Hull / Mesh cook a shape from this object's mesh + scale:\n"
              "Convex Hull works on any body; Mesh (triangle mesh) is static / kinematic only\n"
              "(a dynamic Mesh collider falls back to a convex hull)." },
            { "Is Trigger", T::Bool, TARTARUS_REFLECT_FIELD(ColliderComponent, IsTrigger), 0.0f,
              "A trigger reports enter / stay / exit overlaps to gameplay\nbut doesn't block movement." },
            { "Center", T::Vec3, TARTARUS_REFLECT_FIELD(ColliderComponent, Center), 0.05f,
              "Shape offset from the object's origin, local space." },
            { "Bounciness", T::Float, TARTARUS_REFLECT_FIELD(ColliderComponent, Bounciness), 0.0f,
              "Restitution: 0 stops dead, 1 loses no energy on a bounce.", 0.0f, 1.0f },
            { "Friction", T::Float, TARTARUS_REFLECT_FIELD(ColliderComponent, Friction), 0.0f,
              "Dynamic friction: how much a sliding contact is slowed. 0 = ice.", 0.0f, 2.0f },
            { "Static Friction", T::Float, TARTARUS_REFLECT_FIELD(ColliderComponent, StaticFriction), 0.0f,
              "How hard it is to start sliding. Usually equal to or a little above Friction.", 0.0f, 2.0f },
            { "Friction Combine", T::Enum, TARTARUS_REFLECT_FIELD(ColliderComponent, FrictionCombine), 0.0f,
              "How this collider's friction combines with the one it touches.\n"
              "If the two differ, the later mode in the list wins (Maximum beats everything)." },
            { "Bounce Combine", T::Enum, TARTARUS_REFLECT_FIELD(ColliderComponent, BounceCombine), 0.0f,
              "How this collider's bounciness combines with the one it touches (same rule)." },
            { "HalfExtents", T::Vec3, TARTARUS_REFLECT_FIELD(ColliderComponent, HalfExtents), 0.05f },
        };
        auto F = [&](const char* name) -> ReflectField& {
            for (auto& f : m.Fields) if (std::strcmp(f.Name, name) == 0) return f;
            return m.Fields[0];
        };
        F("Shape").EnumLabels = "Box\0Sphere\0Capsule\0Convex Hull\0Mesh\0"; F("Shape").EnumCount = 5;
        F("Bounciness").Slider = true; F("Bounciness").Format = "%.2f";
        F("Friction").Slider = true; F("Friction").Format = "%.2f";
        F("Static Friction").Slider = true; F("Static Friction").Format = "%.2f";
        F("Friction Combine").EnumLabels = kCombineLabels; F("Friction Combine").EnumCount = 4;
        F("Bounce Combine").EnumLabels = kCombineLabels; F("Bounce Combine").EnumCount = 4;
        F("HalfExtents").EditorHidden = true;
        Register<ColliderComponent>(std::move(m));
    }

    // #315 — Mesh Renderer. Registered so the component-registration guard rail counts it and
    // its Icon/Category live here, but BOTH generic paths are opted out: RenderableComponent
    // holds model and material-list handles into the World's RenderAssetTable (no reflectable fields), its scene form is the box "color/size"
    // or model "path" + "material" written by dedicated code in SceneSerializer, and its add
    // stashes/restores the mesh via DetachedMeshComponent using the editor-only AssetLibrary.
    // The Inspector section (mesh picker, primitive popup, drag-drop, ping, animation controls,
    // the level-geometry Color row) stays hand-coded in EditorLayer_Inspector.cpp, permanently —
    // settled #6 item 3, not a deferred follow-up: ModelId names a live per-entity Model, not an
    // AssetRef-shaped path, so genericising it would mean rewriting RenderableComponent's storage,
    // not just its Inspector widget. (ComponentRegistry can't depend on src/Editor's AssetLibrary
    // either, so a new reflected field type for it would carry no drawable metadata anyway.)
    {
        ReflectComponent m;
        m.Name = "Mesh Renderer"; m.Icon = ICON_FA_DRAW_POLYGON; m.Category = "Rendering";
        m.Tooltip = "The mesh this object draws, and its material color/texture options.";
        m.GenericSerialize = false;
        m.GenericInspector = false;
        Register<RenderableComponent>(std::move(m));
    }
}

} // namespace ComponentRegistry
