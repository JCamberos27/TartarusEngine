#include "LightGather.h"
#include "PointShadowMap.h"
#include "SkyAtmosphere.h"
#include "SpotShadowMap.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>

#include "Camera.h"
#include "Components.h"
#include "LightBuffer.h"
#include "LightProfiles.h"
#include "World.h"

namespace {
const entt::entity kTorchSlotKey = static_cast<entt::entity>(0xFFFFFFF0u); // the flashlight's own key (not an entity)

// A point / spot light's IES profile (Light > Profile), or nullptr: none, or it failed to load (logged once).
const LightProfiles::Info* ProfileOf(const LightComponent& lc) {
    if (lc.Kind == LightComponent::Type::Directional || lc.Profile.empty()) return nullptr;
    return LightProfiles::Get(lc.Profile);
}

// The brightness the light is packed with: Intensity, or - for a profile that brings its own - the measured
// peak candela x the scene's Photometric Scale, Intensity dimming it.
float EffectiveIntensity(const World& world, const LightComponent& lc, const LightProfiles::Info* profile) {
    if (profile && lc.ProfileBrightness) return lc.Intensity * profile->PeakCandela * std::max(world.Render.PhotometricScale, 0.0f);
    return lc.Intensity;
}

// A spot's cone half-angle in degrees: Spot Angle, or with a profile the profile's own lit extent (it replaces
// the cone; a spot can't reach past 89, so a fixture that also lights upward belongs on a point light).
float SpotHalfAngleDeg(const LightComponent& lc, const LightProfiles::Info* profile) {
    return profile ? std::clamp(profile->CutoffDeg, 1.0f, 89.0f) : lc.SpotAngleDegrees;
}

// The light's Bounds box (authored in its parent's space) into world space, on the light just added.
void BoundLight(LightBuffer& buffer, World& world, entt::entity e, const LightComponent& lc) {
    glm::mat4 parent(1.0f);
    if (const auto* h = world.Registry.try_get<HierarchyComponent>(e); h && h->Parent != entt::null)
        parent = world.GetCachedWorldTransform(h->Parent);
    glm::mat3 axes;
    glm::vec3 half;
    for (int i = 0; i < 3; ++i) {
        const glm::vec3 col(parent[i]);
        const float s = glm::length(col);
        axes[i] = s > 1e-8f ? col / s : glm::vec3(i == 0, i == 1, i == 2);
        half[i] = 0.5f * std::abs(lc.BoundsSize[i]) * (s > 1e-8f ? s : 1.0f);
    }
    buffer.BoundLast(axes, glm::vec3(parent * glm::vec4(lc.BoundsCenter, 1.0f)), half, lc.BoundsFade, lc.BoundsFadeNeg,
                     lc.BoundsFadePos);
}
}

namespace {
LightGather::SlotHolders::const_iterator FindSlot(const LightGather::SlotHolders& holders, entt::entity e) {
    return std::find_if(holders.begin(), holders.end(), [e](const auto& h) { return h.first == e; });
}
} // namespace

// The scene's GI Volumes as rooms (ShadowSlotScoring::Rooms), ranked against the view's position.
void LightGather::GatherRooms(World& world, const glm::vec3& viewPos) {
    m_Rooms.Clear();
    for (auto [e, tc, gv] : world.Registry.view<const TransformComponent, const GIVolumeComponent>().each()) {
        if (world.Registry.any_of<InactiveTag, DeactivatedTag>(e)) continue;
        static const std::string kUnnamed;
        const auto* name = world.Registry.try_get<NameComponent>(e);
        m_Rooms.Add(name ? name->Name : kUnnamed, GI::Box::FromTransform(world.GetCachedWorldTransform(e), gv.Size));
    }
    m_Rooms.Classify(viewPos);
}

// #110 - shadow slots go to the most important shadowed spot / point lights, not the first ones in registry order
// (which let a far light keep its shadow while one right next to the camera lost it, and reshuffled slots whenever any
// entity was created). Score ~ brightness reaching the viewer: intensity * range^2 over the squared distance from the
// camera to the light's sphere of influence (inside it = full score). Last frame's holders get a 25% bonus, so
// near-ties don't flicker. Slots are then kept per light: handing them out in registry order every frame shifted
// every later light to another layer whenever one light gained or lost its shadow, and redrew all their caches.
// GI Phase 1 - room-aware: lamps in the view's room (a GI Volume group) and the rooms touching it score first
// (ShadowSlotScoring), and a slot changing hands fades the old shadow out and the new one in (FadingSlots).
void LightGather::AssignShadowSlots(const LightGatherInputs& in, FrameLights& out) {
    namespace S = ShadowSlotScoring;
    World& world = *in.world;
    m_LightXforms.clear();
    std::vector<std::uint32_t>& chosenSpots = m_ChosenSpots;
    std::vector<std::uint32_t>& chosenPoints = m_ChosenPoints;
    chosenSpots.clear();
    chosenPoints.clear();
    // The player's flashlight takes the first spot shadow; the scene's spots share the rest.
    const int sceneSpotShadowBudget = std::max(out.SpotBudget - (in.torch ? 1 : 0), 0);
    const glm::vec3 viewPos = in.viewCam->Position;
    const float tanHalfFov = std::tan(glm::radians(in.viewCam->Fov) * 0.5f);
    // A new scene: its entity ids are not the old scene's lights - drop every holder, and the hysteresis set with them.
    const bool sceneLoaded = world.SceneLoads != m_SceneLoads;
    if (sceneLoaded) {
        m_SceneLoads = world.SceneLoads;
        m_SpotSlots.Reset();
        m_PointSlots.Reset();
        m_PrevShadowed.clear();
    }
    // A cut: nothing on screen continues from last frame, so there is nothing to fade from. Another view camera (Play start / stop), or a move faster than anyone walks or flies
    // (a teleport; a hitch at walking speed moves the view far but slowly, and isn't one).
    const float moved = glm::length(viewPos - m_LastViewPos);
    const bool cut = in.viewCam != m_LastViewCam ||
                     moved > std::max(kCutDistance, kCutSpeed * std::max(in.dt, 0.0f));
    m_LastViewCam = in.viewCam;
    m_LastViewPos = viewPos;
    if (sceneLoaded || cut) m_Rooms.Reset(); // no sticky room across a cut
    GatherRooms(world, viewPos);
    out.ShadowRoom = m_Rooms.ViewRoom;
    std::vector<std::pair<float, entt::entity>>& spots = m_SpotCandidates;
    std::vector<std::pair<float, entt::entity>>& points = m_PointCandidates;
    spots.clear();
    points.clear();
    m_SpotLit.clear();
    m_PointLit.clear();
    for (auto e : world.Registry.view<TransformComponent, LightComponent>()) {
        const auto& lc = world.Registry.get<LightComponent>(e);
        // (Scored on the intensity now: holding a flickering light's shadow through its bright peaks - a TV
        // across the living room - cost the main pass ~1.3 ms in Floor3. Its slot, and so its cache, waits for it.)
        if (!lc.Shadow.Enabled || !world.Render.ShadowsEnabled || lc.Kind == LightComponent::Type::Directional ||
            lc.Intensity <= 0.0f || glm::dot(lc.Color, lc.Color) <= 0.0f || world.Registry.all_of<InactiveTag>(e) || (in.suppressed && in.suppressed(e)))
            continue;
        // Lit (before the distance cull): what FadingSlots tells an arriving light by.
        (lc.Kind == LightComponent::Type::Spot ? m_SpotLit : m_PointLit).push_back(entt::to_integral(e));
        const glm::mat4 lightXform = world.ComposeWorldTransform(e);
        m_LightXforms.emplace_back(e, lightXform);
        const glm::vec3 lpos = glm::vec3(lightXform[3]);
        const float lightDist = glm::length(lpos - viewPos);
        if (LightBuffer::DistanceFade(lc.Range, lightDist, tanHalfFov) <= 0.0f) continue;
        const bool held = std::binary_search(m_PrevShadowed.begin(), m_PrevShadowed.end(), e);
        const float score = S::Score(EffectiveIntensity(world, lc, ProfileOf(lc)), lc.Range, lightDist, m_Rooms.TierAt(lpos), held);
        (lc.Kind == LightComponent::Type::Spot ? spots : points).emplace_back(score, e);
    }
    auto take = [&](std::vector<std::pair<float, entt::entity>>& v, size_t n, std::vector<std::uint32_t>& chosen,
                    std::vector<std::uint32_t>& keys) {
        // Ties (equal scores) fall back to the entity id, so the order never depends on the registry's.
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });
        keys.clear();
        for (size_t i = 0; i < v.size(); ++i) {
            const std::uint32_t k = entt::to_integral(v[i].second);
            keys.push_back(k);
            if (i < n) chosen.push_back(k);
        }
        std::sort(keys.begin(), keys.end());
    };
    take(spots, (size_t)sceneSpotShadowBudget, chosenSpots, m_SpotKeys);
    take(points, (size_t)out.PointBudget, chosenPoints, m_PointKeys);
    const bool torchWants = in.torch && world.Render.ShadowsEnabled && out.SpotBudget > 0;
    const std::uint32_t torchKey = entt::to_integral(kTorchSlotKey);
    if (torchWants) {
        chosenSpots.insert(chosenSpots.begin(), torchKey);
        m_SpotKeys.insert(std::lower_bound(m_SpotKeys.begin(), m_SpotKeys.end(), torchKey), torchKey);
        m_SpotLit.push_back(torchKey);
    }
    std::sort(m_SpotLit.begin(), m_SpotLit.end());
    std::sort(m_PointLit.begin(), m_PointLit.end());
    const bool snap = in.snapShadowFades || !m_Gathered || sceneLoaded || cut;
    m_Gathered = true;
    const float dt = std::clamp(in.dt, 0.0f, 0.1f); // a hitch doesn't skip a whole fade
    out.SlotChanges = m_SpotSlots.StepLit(chosenSpots, m_SpotKeys, m_SpotLit, out.SpotBudget, in.frame + 1, dt, snap,
                                       torchWants ? torchKey : S::FadingSlots<1>::kNone);
    out.SlotChanges += m_PointSlots.StepLit(chosenPoints, m_PointKeys, m_PointLit, out.PointBudget, in.frame + 1, dt, snap);

    // This frame's holders - fading ones too - are next frame's hysteresis set and the slot maps Gather reads.
    m_SpotSlotOf.clear();
    m_PointSlotOf.clear();
    m_PrevShadowed.clear();
    for (int i = 0; i < ShadowLimits::kMaxSpots; ++i) {
        out.SpotWeight[i] = 0.0f;
        if (m_SpotSlots.Owner[i] == S::FadingSlots<1>::kNone) continue;
        const entt::entity e = static_cast<entt::entity>(m_SpotSlots.Owner[i]);
        m_SpotSlotOf.emplace_back(e, i);
        out.SpotWeight[i] = m_SpotSlots.Weight[i];
        if (e != kTorchSlotKey) m_PrevShadowed.push_back(e);
    }
    for (int i = 0; i < ShadowLimits::kMaxPoints; ++i) {
        out.PointWeight[i] = 0.0f;
        if (m_PointSlots.Owner[i] == S::FadingSlots<1>::kNone) continue;
        const entt::entity e = static_cast<entt::entity>(m_PointSlots.Owner[i]);
        m_PointSlotOf.emplace_back(e, i);
        out.PointWeight[i] = m_PointSlots.Weight[i];
        m_PrevShadowed.push_back(e);
    }
    std::sort(m_PrevShadowed.begin(), m_PrevShadowed.end());
    // Candidates that didn't get a slot, for the Inspector's over-budget warning.
    out.OverBudget.clear();
    for (const auto* v : {&spots, &points})
        for (const auto& [score, e] : *v)
            if (!std::binary_search(m_PrevShadowed.begin(), m_PrevShadowed.end(), e)) out.OverBudget.push_back(e);
    std::sort(out.OverBudget.begin(), out.OverBudget.end());
    out.OverBudget.erase(std::unique(out.OverBudget.begin(), out.OverBudget.end()), out.OverBudget.end());
}

void LightGather::Gather(const LightGatherInputs& in, FrameLights& out) {
    World& world = *in.world;
    LightBuffer& lightBuffer = *in.lights;
    SkyAtmosphere& skyAtmosphere = *in.atmosphere;
    out.SunDir = in.defaultSunDir;
    lightBuffer.Clear();

    // Per-scene budgets (Lighting > Shadows), clamped to the shader's array ceilings.
    out.SpotBudget = std::clamp(world.Render.MaxSpotShadows, 0, SpotShadowMap::kMaxSpots);
    out.PointBudget = std::clamp(world.Render.MaxPointShadows, 0, PointShadowMap::kMaxPoints);
    AssignShadowSlots(in, out);

    const Camera& lightViewCam = *in.viewCam;
    const float lightTanHalfFov = std::tan(glm::radians(lightViewCam.Fov) * 0.5f);

    if (const TorchLight* torch = in.torch) { // first in after Clear(): its two spots always fit
        const glm::vec3 pos = torch->Position, aim = torch->Aim;
        // A measured beam: one spot, its cone the profile's lit extent (the hotspot, corona and spill all in it).
        const LightProfiles::Info* beam = torch->Profile.empty() ? nullptr : LightProfiles::Get(torch->Profile);
        const float beamHalfDeg = beam ? std::clamp(beam->CutoffDeg, 1.0f, 80.0f) : torch->SpillOuterDeg;
        int slot = -1;
        if (const auto it = FindSlot(m_SpotSlotOf, kTorchSlotKey); it != m_SpotSlotOf.end()) {
            slot = out.TorchShadowSlot = it->second;
            out.SpotLive[slot] = true;
            out.SpotCount = std::max(out.SpotCount, slot + 1);
            const glm::vec3 up = std::abs(aim.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
            const float fov = glm::radians(std::min(beamHalfDeg * 2.0f + 4.0f, 175.0f));
            out.SpotFar[slot] = torch->HotRange;
            out.SpotPos[slot] = pos;
            out.SpotHalfTan[slot] = std::tan(0.5f * fov);
            out.SpotBias[slot] = 1.0f;
            out.SpotNormalBias[slot] = 1.0f;
            out.SpotSoftness[slot] = 1.5f;
            out.SpotVP[slot] = MakePerspective(glm::degrees(fov), 1.0f, torch->ShadowNear, out.SpotFar[slot]) *
                               glm::lookAt(pos, pos + aim, up);
        }
        if (beam) {
            const float cosOuter = std::cos(glm::radians(beamHalfDeg));
            const float intensity = beam->PeakCandela * std::max(world.Render.PhotometricScale, 0.0f) * torch->ProfileLevel;
            lightBuffer.AddSpot(pos, aim, torch->Color, intensity, torch->HotRange, cosOuter, cosOuter, slot, 0u);
            const glm::vec3 side = std::abs(aim.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::normalize(glm::cross(glm::vec3(0, 1, 0), aim));
            lightBuffer.ProfileLast(beam->Layer, aim, side, beam->SourceRadius);
        } else {
            // Both cones share the one shadow map (it spans the spill), so the spill's shadows match the hotspot's.
            lightBuffer.AddSpot(pos, aim, torch->Color, torch->HotIntensity, torch->HotRange,
                                std::cos(glm::radians(torch->HotOuterDeg)), std::cos(glm::radians(torch->HotInnerDeg)), slot, 0u);
            lightBuffer.AddSpot(pos, aim, torch->Color, torch->SpillIntensity, torch->SpillRange,
                                std::cos(glm::radians(torch->SpillOuterDeg)), std::cos(glm::radians(torch->SpillInnerDeg)), slot, 0u);
        }
    }
    size_t xformAt = 0; // m_LightXforms is in this view's order and a subset of it
    for (auto e : world.Registry.view<TransformComponent, LightComponent>()) {
        if (world.Registry.all_of<InactiveTag>(e)) continue;
        // Lights panel solo/mute is an editing aid only - Play renders every light (#140).
        if (in.suppressed && in.suppressed(e)) continue;
        const auto& lc = world.Registry.get<LightComponent>(e);
        // A dark point or spot light (a scripted flash between flashes) adds nothing, but every fragment in its
        // range would still shade it. (A directional keeps its slot: it decides the cascade pass.)
        if (lc.Kind != LightComponent::Type::Directional &&
            (lc.Intensity <= 0.0f || glm::dot(lc.Color, lc.Color) <= 0.0f)) continue;
        if (lightBuffer.Count() >= LightBuffer::kMaxLights) { lightBuffer.MarkOverflowed(); break; } // one that would draw
        glm::mat4 m;
        if (xformAt < m_LightXforms.size() && m_LightXforms[xformAt].first == e) m = m_LightXforms[xformAt++].second;
        else m = world.ComposeWorldTransform(e);
        glm::vec3 pos = glm::vec3(m[3]);
        glm::vec3 aim = glm::normalize(glm::vec3(m * glm::vec4(0, 0, -1, 0)));
        // A point/spot light too small on screen to show fades out, then drops out (DistanceFade).
        const LightProfiles::Info* profile = ProfileOf(lc);
        float localIntensity = EffectiveIntensity(world, lc, profile);
        if (lc.Kind != LightComponent::Type::Directional) {
            const float fade = LightBuffer::DistanceFade(lc.Range, glm::length(pos - lightViewCam.Position), lightTanHalfFov);
            if (fade <= 0.0f) continue;
            localIntensity *= fade;
        }
        if (lc.Kind == LightComponent::Type::Directional) {
            glm::vec3 dirColor = lc.Color;
            float dirIntensity = lc.Intensity;
            // Physical sky: the first lit directional takes the resolved direction and the atmosphere-filtered colour.
            if (in.physicalSky && !out.SkyResolved && lc.Intensity > 0.0f) {
                out.Sky = skyAtmosphere.ResolveLighting(world.Render.Sky, aim, lc.Color * lc.Intensity,
                                                        lc.AngularSizeDegrees, in.skyCameraPos);
                out.SkyResolved = true;
                aim = -out.Sky.LightDir;
                dirColor = out.Sky.LightRadiance;
                dirIntensity = 1.0f;
            }
            // Only the first lit directional drives the cascade pass - it alone samples it.
            lightBuffer.AddDirectional(aim, dirColor, dirIntensity, !out.HaveDirectional && lc.Intensity > 0.0f,
                                       ~(std::uint32_t)lc.CullingMask, lc.VolumetricIntensity); // #203
            // A zero-intensity sun contributes no light, so it must not drive the cascaded shadow pass either - it's
            // the way a scene opts out of having a directional at all while still suppressing SceneSerializer's
            // synthesised fallback sun (which keys off a Directional existing, not its intensity).
            if (lc.Intensity > 0.0f) {
                if (!out.HaveDirectional) {
                    out.SunDir = aim;
                    out.SunAngularDeg = lc.AngularSizeDegrees;
                    out.SunCastShadows = lc.Shadow.Enabled;
                    out.SunShadowBias = lc.Shadow.Bias;
                    out.SunShadowNormalBias = lc.Shadow.NormalBias;
                    out.SunShadowSoftness = lc.Shadow.Softness;
                }
                out.HaveDirectional = true;
            }
        } else if (lc.Kind == LightComponent::Type::Spot) {
            const float halfAngle = SpotHalfAngleDeg(lc, profile);
            float cosOuter = cosf(glm::radians(halfAngle));
            float cosInner = cosf(glm::radians(halfAngle * 0.9f));
            // -2: casts shadows but holds no map this frame (past the slots). Unshadowed on screen like -1; Live GI's
            // voxels still shadow it (VoxelLightCull), so the bounce doesn't change as lights take and lose slots.
            int slot = lc.Shadow.Enabled ? -2 : -1;
            if (const auto it = FindSlot(m_SpotSlotOf, e); it != m_SpotSlotOf.end()) {
                slot = it->second;
                out.SpotLive[slot] = true;
                out.SpotCount = std::max(out.SpotCount, slot + 1);
                glm::vec3 up = std::abs(aim.y) > 0.99f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
                float fov = glm::radians(std::min(halfAngle * 2.0f + 4.0f, 175.0f));
                float nearP = std::max(lc.Shadow.NearPlane, 1e-3f);
                out.SpotFar[slot] = std::max(lc.Range, 0.2f);
                out.SpotPos[slot] = pos;
                out.SpotHalfTan[slot] = std::tan(0.5f * fov);
                out.SpotBias[slot] = lc.Shadow.Bias;
                out.SpotNormalBias[slot] = lc.Shadow.NormalBias;
                out.SpotSoftness[slot] = lc.Shadow.Softness;
                // #202 - MakePerspective takes degrees; `fov` above is already radians.
                out.SpotVP[slot] = MakePerspective(glm::degrees(fov), 1.0f, nearP, out.SpotFar[slot]) *
                                   glm::lookAt(pos, pos + aim, up);
            }
            lightBuffer.AddSpot(pos, aim, lc.Color, localIntensity, lc.Range, cosOuter, cosInner, slot,
                                ~(std::uint32_t)lc.CullingMask, lc.VolumetricIntensity); // #203
            if (profile) lightBuffer.ProfileLast(profile->Layer, aim, glm::vec3(m * glm::vec4(1, 0, 0, 0)), profile->SourceRadius);
            if (lc.BoundsEnabled) BoundLight(lightBuffer, world, e, lc);
        } else {
            int slot = lc.Shadow.Enabled ? -2 : -1; // -2: see the spot case above
            if (const auto it = FindSlot(m_PointSlotOf, e); it != m_PointSlotOf.end()) {
                slot = it->second;
                out.PointLive[slot] = true;
                out.PointCount = std::max(out.PointCount, slot + 1);
                out.PointPos[slot] = pos;
                out.PointFar[slot] = std::max(lc.Range, 0.2f);
                out.PointNear[slot] = std::max(lc.Shadow.NearPlane, 1e-3f);
                out.PointBias[slot] = lc.Shadow.Bias;
                out.PointNormalBias[slot] = lc.Shadow.NormalBias;
                out.PointSoftness[slot] = lc.Shadow.Softness;
            }
            lightBuffer.AddPoint(pos, lc.Color, localIntensity, lc.Range, slot, ~(std::uint32_t)lc.CullingMask,
                                 lc.VolumetricIntensity); // #203
            if (profile) lightBuffer.ProfileLast(profile->Layer, aim, glm::vec3(m * glm::vec4(1, 0, 0, 0)), profile->SourceRadius);
            if (lc.BoundsEnabled) BoundLight(lightBuffer, world, e, lc);
        }
    }
    // Prefab Mode has a render-only sun when the prefab owns no directional light. There is no helper entity to
    // select, parent or accidentally save into the asset. An authored directional (even disabled) takes precedence.
    if (in.prefabMode) {
        bool prefabOwnsSun = false;
        for (auto [e, light] : world.Registry.view<const LightComponent>().each())
            if (light.Kind == LightComponent::Type::Directional) { prefabOwnsSun = true; break; }
        if (!prefabOwnsSun && lightBuffer.Count() < LightBuffer::kMaxLights) {
            const glm::vec3 previewSunColor(1.0f, 0.96f, 0.9f);
            glm::vec3 radiance = previewSunColor * 5.0f;
            out.SunDir = glm::normalize(glm::vec3(-0.4f, -0.8f, -0.3f));
            if (in.physicalSky) {
                out.Sky = skyAtmosphere.ResolveLighting(world.Render.Sky, out.SunDir, radiance, out.SunAngularDeg, in.skyCameraPos);
                out.SkyResolved = true;
                out.SunDir = -out.Sky.LightDir;
                radiance = out.Sky.LightRadiance;
            }
            lightBuffer.AddDirectional(out.SunDir, radiance, 1.0f, true);
            out.HaveDirectional = true;
            out.SunCastShadows = true;
        }
    }
    // Ordinary scenes without lights remain intentionally unlit.
    lightBuffer.SortLocalNearestFirst(lightViewCam.Position); // the per-cluster cap keeps the near ones
    lightBuffer.Upload();
    out.LightCount = lightBuffer.Count();
}
