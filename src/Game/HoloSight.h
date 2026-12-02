#pragma once
// Holographic sight reticles (HoloSight.shader). A HoloSightComponent goes on the entity that draws the sight's
// window glass (its material on HoloSight.shader); it sets the reticle's brightness step and the sight line the
// reticle is collimated along. HoloSight::Update hands both to the renderer each frame as a HoloSightDrawState.
#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <string>

class World;

struct HoloSightComponent {
    bool Enabled = true;      // off: no reticle (the glass still draws)
    int Setting = 10;         // the selected brightness step, 1..Steps (1 = the dimmest)
    int Steps = 12;           // brightness steps, spaced evenly in stops from Min to Max Brightness
    int NightVisionSteps = 4; // the dimmest steps are for night vision (too faint to see by eye at night)
    float MinBrightness = 0.0005f; // reticle radiance at step 1 (linear HDR, as the scene's lights)
    float MaxBrightness = 30.0f;   // at the top step: holds against a sunlit sky
    // The sight line: the Aim Point's local Z axis (relative to this object, as an Optic Attachment's references).
    // Empty: the enclosing Optic Attachment's Aim Point, the frame the view is aligned to when aiming down the sights.
    std::string AimPoint;
    // Which way along its Z the Aim Point looks downrange. The weapon prefabs' aim points sit parallel to the bore
    // with the gun's own axes (+Z toward the muzzle), so +Z; -Z for one authored camera-style.
    enum class Facing { PlusZ = 0, MinusZ = 1 };
    int AimFacing = (int)Facing::PlusZ;
};

// Runtime only, never saved: what HoloSight.shader reads for this entity's draws (SceneViewPass::PerDraw).
struct HoloSightDrawState {
    glm::vec3 Axis{0.0f, 0.0f, 1.0f}; // the sight line in this entity's model space
    bool HasAxis = false;             // false: the material's own Sight Line
    float Brightness = 0.0f;          // the reticle's radiance (0 when the component is off)
};

namespace HoloSight {

int ClampSetting(const HoloSightComponent& c, int setting);
// The reticle radiance of a step (1..Steps): log-spaced, so each press is the same number of stops.
float SettingBrightness(const HoloSightComponent& c, int setting);
bool IsNightVisionSetting(const HoloSightComponent& c, int setting);

// The object whose Z axis is the sight line: the component's Aim Point, else the enclosing Optic Attachment's.
entt::entity AimPoint(const World& world, entt::entity e, const HoloSightComponent& c);
// The sight line in `e`'s model space, from its Aim Point (or the enclosing Optic Attachment's) and its Aim Facing.
// False when neither resolves.
bool ResolveAxis(const World& world, entt::entity e, const HoloSightComponent& c, glm::vec3& axisModel);

// Whether a sight belongs to the local player's own weapon: the first-person gun and its world copy
// (FirstPersonPresentation tags every entity of both).
bool PlayerOwned(const World& world, entt::entity e);

// Every frame (editing too): resolves each sight's line and brightness into its HoloSightDrawState, and keeps the
// player's sights on the step they last chose (a weapon switch builds them afresh from the prefab).
void Update(World& world);

// The ReticleBrightness action: steps every sight on the player's weapons by `delta`. Returns the new step (0 when
// the player has no holographic sight).
int StepPlayerSights(World& world, int delta);
int PlayerSetting(); // 0 until the player first steps one
void ResetPlayerSetting();

} // namespace HoloSight
